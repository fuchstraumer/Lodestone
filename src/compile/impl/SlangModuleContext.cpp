#include "SlangModuleContext.hpp"
#include "SlangCompilerTypes.hpp"
#include "CookerErrors.hpp"
#include "Diagnostics.hpp"
#include "EmbeddedFileSystem.hpp"
#include "compile/EmbeddedBuiltinModules.hpp"
#include "compile/ShimLinkSource.hpp"
#include "compile/SlangCompiler.hpp"
#include "slang-com-ptr.h"
#include "slang.h"
#include "target/TargetProfile.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <mutex>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace lodestone
{

namespace
{
    std::string BuildCachedModulePath(std::string_view cache_directory, std::string_view module_name);

    /** Returns `<Slang build tag>-<configuration>`, with path-unsafe characters replaced. */
    std::string BuildCacheFolderName(std::string_view slang_build_tag);

    /** Writes through a temporary file and a rename: Slang reads the cache folder as a search path, so readers must
     * never see a partial file. */
    CookError WriteFileAtomically(const std::filesystem::path& path, std::span<const std::byte> bytes);

    /** Returns the IR module version that this Slang writes, or 0 when the probe module cannot be built. */
    SlangInt ProbeModuleVersion(slang::IGlobalSession* global_session);

    /** Returns the text of the cache stamp for this Slang: the build tag and the IR module version. Empty when the
     * version is unknown. Computed once for the process, because the Slang build cannot change under it. */
    const std::string& CurrentCacheStamp(slang::IGlobalSession* global_session);

    /** Deletes every module file of the cache folder when its stamp differs from the stamp of this Slang, and then writes
     * the stamp. The folder name holds the build tag, but a Slang tree that was not reconfigured keeps its old tag
     * while its IR module version changes. Slang rejects the stale file at the root load with E00131, so we remove it
     * beforehand, and the module is compiled from source and written again. */
    void DiscardStaleModules(slang::IGlobalSession* global_session,
                             const std::filesystem::path& cache_path,
                             DiagnosticSink& sink);

    // only `__include` fragments are walked into: their declarations are still at module scope
    void VisitModuleScopeDecls(slang::DeclReflection* reflection,
                               slang::DeclReflection::Kind kind,
                               const std::function<void(slang::DeclReflection*)>& visit);

    void VisitLoadedModuleScopeDecls(slang::ISession* session,
                                     slang::DeclReflection::Kind kind,
                                     const std::function<void(slang::DeclReflection*)>& visit);

    std::vector<std::string> BuildModuleScopeNames(slang::ISession* session, slang::DeclReflection::Kind kind);
}

// slang::createGlobalSession serializes the per-thread startup, which is a lock convoy when every thread creates a
// session. Creating one without the core module and loading the embedded core module skips that. It helps a release
// cook and hurts a Debug cook.
constexpr bool k_UseSlangWorkaround = true;

// the builtin module in builtins/ that exports `getDescriptorFromHandle` with the per-descriptor-type lowering
constexpr std::string_view k_HeapTypedModuleName = "LodestoneHeapTyped";

CookError CreateGlobalSession(Slang::ComPtr<slang::IGlobalSession>& global_session)
{
    if (k_UseSlangWorkaround)
    {
        const SlangResult created = slang_createGlobalSessionWithoutCoreModule(SLANG_API_VERSION, global_session.writeRef());
        if (SLANG_FAILED(created))
        {
            return CookError::GlobalSessionCreationFailed;
        }

        if (ISlangBlob* coreModuleBlob = slang_getEmbeddedCoreModule())
        {
            const SlangResult loaded = global_session->loadCoreModule(coreModuleBlob->getBufferPointer(), coreModuleBlob->getBufferSize());
            if (SLANG_FAILED(loaded))
            {
                return CookError::SlangCoreModuleLoadFailed;
            }
        }
        else
        {
            const SlangResult built = global_session->compileCoreModule(0);
            if (SLANG_FAILED(built))
            {
                return CookError::SlangCoreModuleBuildFailed;
            }
        }

        return CookError::Success;
    }

    if (SLANG_FAILED(slang::createGlobalSession(global_session.writeRef())))
    {
        return CookError::GlobalSessionCreationFailed;
    }

    return CookError::Success;
}

CookError SlangModuleContext::Initialize(const SlangCompilerCreateInfo& create_info,
                                         slang::IGlobalSession* global_session,
                                         SessionRole role,
                                         DiagnosticSink& sink)
{
    diagnosticSink = &sink;
    globalSession = global_session;
    bufferForm = create_info.Forms.Buffer;
    language = create_info.Language;
    heapLowering = create_info.HeapLowering;
    compilesDeliveredForm = !AreBaseFlags(create_info.OptimizationLevel, create_info.DebugLevel);

    const std::vector<slang::CompilerOptionEntry> compileOptions =
        MakeCompilerOptions(create_info.OptimizationLevel, create_info.DebugLevel, role);

    const std::filesystem::path canonicalModulePath = std::filesystem::canonical(create_info.ModulePath);
    const std::string sourceDirectory = canonicalModulePath.parent_path().string();
    // shared modules sit one level above the per-stage directory
    const std::string sharedDirectory = canonicalModulePath.parent_path().parent_path().string();
    // one folder per Slang build and configuration: Slang rejects another IR version (E00131) or worse
    const std::filesystem::path cachePath =
        create_info.ModuleCacheDirectory / BuildCacheFolderName(globalSession->getBuildTagString());

    std::error_code cacheError;
    std::filesystem::create_directories(cachePath, cacheError);
    if (cacheError)
    {
        return ReportError(sink,
                           CookError::DirectoryCouldNotBeCreated,
                           std::format("cannot create the module cache folder '{}': {}",
                                       cachePath.string(),
                                       cacheError.message()));
    }
    cacheDirectory = cachePath.string();
    DiscardStaleModules(globalSession, cachePath, sink);

    // The include directories come before the module cache. An import that only the cache can find is a module that an
    // earlier module of this cook wrote there: it loads in this session, and it cannot be serialized for the workers.
    std::vector<std::string> includePaths;
    includePaths.reserve(create_info.IncludeDirectories.size());
    for (const std::filesystem::path& includeDirectory : create_info.IncludeDirectories)
    {
        includePaths.push_back(std::filesystem::canonical(includeDirectory).string());
    }

    std::vector<const char*> searchPaths{ sourceDirectory.c_str(), sharedDirectory.c_str() };
    for (const std::string& includePath : includePaths)
    {
        searchPaths.push_back(includePath.c_str());
    }
    searchPaths.push_back(cacheDirectory.c_str());
    searchPaths.push_back(EmbeddedFileSystem::k_BuiltinSearchPath.data());

    slang::TargetDesc target{};
    target.format = ToSlangCompileTarget(create_info.Language);
    // a session option would not do: Linkage::addTarget overwrites it with this field
    target.floatingPointMode = ToSlangFloatingPointMode(create_info.FloatingPointMode);
    // with no index, the heap takes the next free set, which can differ between the variants of one module
    std::vector<slang::CompilerOptionEntry> deliveredOptions;
    if (create_info.DescriptorHeapSet.has_value())
    {
        slang::CompilerOptionEntry heapSet{};
        heapSet.name = slang::CompilerOptionName::BindlessSpaceIndex;
        heapSet.value.kind = slang::CompilerOptionValueKind::Int;
        heapSet.value.intValue0 = static_cast<int32_t>(*create_info.DescriptorHeapSet);
        deliveredOptions.push_back(heapSet);
    }

    if (!create_info.SlangProfileName.empty())
    {
        const std::string profileName(create_info.SlangProfileName);
        target.profile = globalSession->findProfile(profileName.c_str());
        if (target.profile == SLANG_PROFILE_UNKNOWN)
        {
            return ReportError(sink,
                               CookError::SessionCreationFailed,
                               std::format("Slang has no profile named '{}'", create_info.SlangProfileName));
        }
    }

    // a target's options override the session's, so the base target restates the base flags
    std::vector<slang::CompilerOptionEntry> baseOptions = deliveredOptions;
    if (compilesDeliveredForm)
    {
        baseOptions.append_range(MakeFlagOptions(k_BaseOptimizationLevel, k_BaseDebugLevel));
    }

    std::array<slang::TargetDesc, 2u> targets{ target, target };
    slang::TargetDesc& baseTarget = targets[static_cast<size_t>(k_BaseTargetIndex)];
    slang::TargetDesc& deliveredTarget = targets[static_cast<size_t>(k_DeliveredTargetIndex)];
    baseTarget.compilerOptionEntries = baseOptions.data();
    baseTarget.compilerOptionEntryCount = static_cast<uint32_t>(baseOptions.size());
    deliveredTarget.compilerOptionEntries = deliveredOptions.data();
    deliveredTarget.compilerOptionEntryCount = static_cast<uint32_t>(deliveredOptions.size());

    slang::SessionDesc sessionDesc{};
    sessionDesc.targets = targets.data();
    sessionDesc.targetCount = compilesDeliveredForm ? 2 : 1;
    sessionDesc.searchPaths = searchPaths.data();
    sessionDesc.searchPathCount = static_cast<SlangInt>(searchPaths.size());
    sessionDesc.fileSystem = &GetEmbeddedFileSystem();
    sessionDesc.compilerOptionEntries = compileOptions.data();
    sessionDesc.compilerOptionEntryCount = static_cast<uint32_t>(compileOptions.size());
    
    if (SLANG_FAILED(globalSession->createSession(sessionDesc, session.writeRef())))
    {
        return CookError::SessionCreationFailed;
    }

    moduleName = canonicalModulePath.stem().string();
    loadRootFromSource = create_info.WorkersLoadRootFromSource;

    return CookError::Success;
}

CookError SlangModuleContext::RunBootstrap()
{
    CookError bootstrapResult = loadRootModule();
    if (bootstrapResult != CookError::Success)
    {
        return bootstrapResult;
    }

    bootstrapResult = readDependencySourceStrings();
    if (bootstrapResult != CookError::Success)
    {
        return bootstrapResult;
    }

    bootstrapResult = enumerateEntryPoints();
    if (bootstrapResult != CookError::Success)
    {
        return bootstrapResult;
    }

    bootstrapResult = buildSlangComponents();
    if (bootstrapResult != CookError::Success)
    {
        return bootstrapResult;
    }

    return bootstrapResult;
}


CookError SlangModuleContext::LoadShimLinkModule(std::string_view source)
{
    if (source.empty())
    {
        return CookError::Success;
    }

    // one module for the whole context: the implementations follow the profile, which never changes between variants
    const std::string name = std::format("LodestoneShimLinks_{}", moduleName);
    const std::string path = name + ".slang";
    const std::string sourceText{ source };
    Slang::ComPtr<slang::IBlob> diagnosticsBlob;
    shimLinkModule = session->loadModuleFromSourceString(name.c_str(), path.c_str(), sourceText.c_str(), diagnosticsBlob.writeRef());
    ReportDiagnostics(*diagnosticSink, "SlangModuleContext::LoadShimLinkModule", diagnosticsBlob);
    return shimLinkModule != nullptr ? CookError::Success : CookError::ModuleLoadFailed;
}

slang::IModule* SlangModuleContext::ShimLinkModule() const noexcept
{
    return shimLinkModule;
}

std::vector<std::string> SlangModuleContext::BuildModuleScopeVariableNames() const
{
    return BuildModuleScopeNames(session, slang::DeclReflection::Kind::Variable);
}

std::vector<std::string> SlangModuleContext::BuildModuleScopeStructNames() const
{
    return BuildModuleScopeNames(session, slang::DeclReflection::Kind::Struct);
}

std::vector<StructStringAttribute> SlangModuleContext::BuildStructStringAttributes(std::string_view attribute_name) const
{
    const std::string attributeName{ attribute_name };
    std::vector<StructStringAttribute> found;
    auto vistorFn = [&](slang::DeclReflection* decl)
    {
        slang::TypeReflection* type = decl->getType();
        const char* name = decl->getName();
        slang::UserAttribute* attribute =
            type != nullptr ? type->findUserAttributeByName(attributeName.c_str()) : nullptr;
        if (attribute == nullptr || name == nullptr)
        {
            return;
        }

        size_t length = 0u;
        const char* text = attribute->getArgumentValueString(0u, &length);
        found.push_back(
            StructStringAttribute
            {
            .StructName = name,
            .Argument = text != nullptr ? std::string{ text, length } : std::string{}
            });
    };

    VisitLoadedModuleScopeDecls(session,
                                slang::DeclReflection::Kind::Struct,
                                vistorFn);

    return found;
}

CookError SlangModuleContext::LoadShimFormatModules(std::span<const ShimFormatLinkSource> sources)
{
    for (const ShimFormatLinkSource& source : sources)
    {
        const std::string name = std::format("LodestoneShimLinks_{}_{}_{}", moduleName, source.AxisName, source.CaseOrdinal);
        const std::string path = name + ".slang";
        Slang::ComPtr<slang::IBlob> diagnosticsBlob;
        slang::IModule* module =
            session->loadModuleFromSourceString(name.c_str(), path.c_str(), source.Source.c_str(), diagnosticsBlob.writeRef());
        ReportDiagnostics(*diagnosticSink, "SlangModuleContext::LoadShimFormatModules", diagnosticsBlob);
        if (module == nullptr)
        {
            return CookError::ModuleLoadFailed;
        }

        shimFormatModules.push_back(ShimFormatModule{ .AxisName = source.AxisName, .CaseOrdinal = source.CaseOrdinal, .Module = module });
    }
    return CookError::Success;
}

CookError SlangModuleContext::LoadHeapLoweringModule()
{
    if (heapLowering != manifest::DescriptorHeapLowering::PerDescriptorType)
    {
        return CookError::Success;
    }

    Slang::ComPtr<slang::IBlob> diagnosticsBlob;
    heapLoweringModule = session->loadModule(k_HeapTypedModuleName.data(), diagnosticsBlob.writeRef());
    ReportDiagnostics(*diagnosticSink, "SlangModuleContext::LoadHeapLoweringModule", diagnosticsBlob);
    return heapLoweringModule != nullptr ? CookError::Success : CookError::ModuleLoadFailed;
}

slang::IModule* SlangModuleContext::HeapLoweringModule() const noexcept
{
    return heapLoweringModule;
}

slang::IModule* SlangModuleContext::ShimFormatLinkModule(std::string_view axis_name, uint32_t case_ordinal) const noexcept
{
    const auto found = std::ranges::find_if(shimFormatModules,
                                            [&](const ShimFormatModule& module)
                                            { return module.CaseOrdinal == case_ordinal && module.AxisName == axis_name; });
    return found != shimFormatModules.end() ? found->Module : nullptr;
}


slang::IGlobalSession* SlangModuleContext::GlobalSession() const noexcept
{
    return globalSession;
}

slang::ISession* SlangModuleContext::Session() const noexcept
{
    return session;
}

const std::vector<slang::IComponentType*>& SlangModuleContext::BaseComponents() const noexcept
{
    return baseComponents;
}

size_t SlangModuleContext::EntryPointCount() const noexcept
{
    return entryPointNames.size();
}

const std::vector<std::string>& SlangModuleContext::EntryPointNames() const noexcept
{
    return entryPointNames;
}

std::string_view SlangModuleContext::ModuleName() const noexcept
{
    return moduleName;
}

const std::vector<std::string>& SlangModuleContext::ModuleSourceStrings() const noexcept
{
    return moduleSourceStrings;
}

const std::vector<std::string>& SlangModuleContext::ModuleSourcePaths() const noexcept
{
    return moduleSourcePaths;
}

const std::vector<std::string>& SlangModuleContext::DependencyFilePaths() const noexcept
{
    return dependencyFilePaths;
}

std::vector<std::string_view> SlangModuleContext::ModuleSourceStringViews() const
{
    return moduleSourceStrings |
           std::views::transform(
               [](const std::string& str)
               {
                   return std::string_view(str);
               }) |
           std::ranges::to<std::vector<std::string_view>>();
}

AccessModel SlangModuleContext::BufferForm() const noexcept
{
    return bufferForm;
}

TargetLanguage SlangModuleContext::Language() const noexcept
{
    return language;
}

bool SlangModuleContext::CompilesDeliveredForm() const noexcept
{
    return compilesDeliveredForm;
}

double SlangModuleContext::RootLoadMilliseconds() const noexcept
{
    return rootLoadMs;
}

std::vector<SerializedModule> SlangModuleContext::SerializeModules() const
{
    const auto moduleCount = static_cast<int64_t>(session->getLoadedModuleCount());
    std::vector<SerializedModule> serializedModules;
    serializedModules.reserve(static_cast<size_t>(moduleCount));
    for (int64_t i = 0; i < moduleCount; ++i)
    {
        
        slang::IModule* module = session->getLoadedModule(i);
        const char* moduleNameStr = module->getName();
        if (moduleNameStr != nullptr && moduleNameStr == moduleName)
        {
            continue;
        }

        Slang::ComPtr<slang::IBlob> blob;
        const SlangResult result = module->serialize(blob.writeRef());
        const std::string modulePath = BuildCachedModulePath(cacheDirectory, moduleNameStr);
        serializedModules.emplace_back(moduleNameStr, modulePath, result < 0 ? nullptr : blob);
    }
    return serializedModules;
}

SerializedModule SlangModuleContext::SerializeRootModule() const
{
    Slang::ComPtr<slang::IBlob> blob;
    const SlangResult result = rootModule->serialize(blob.writeRef());

    // the path of the source, so that diagnostics and dependency paths of a worker stay meaningful
    return SerializedModule{ moduleName, rootModule->getFilePath(), result < 0 ? nullptr : blob };
}

CookError WriteModuleCache(std::span<const SerializedModule> serialized_modules, DiagnosticSink& sink)
{
    CookError result = CookError::Success;
    for (const SerializedModule& serializedModule : serialized_modules)
    {
        if (serializedModule.Blob == nullptr)
        {
            continue;
        }

        const std::span<const std::byte> bytes(static_cast<const std::byte*>(serializedModule.Blob->getBufferPointer()),
                                               serializedModule.Blob->getBufferSize());
        if (WriteFileAtomically(serializedModule.Path, bytes) != CookError::Success)
        {
            ReportWarning(sink,
                          std::format("cannot replace the module cache file '{}', which another cook may be reading. "
                                      "The old file stays, and the next cook may recompile this module",
                                      serializedModule.Path));
            result = CookError::FileWriteFailed;
        }
    }
    return result;
}

CookError SlangModuleContext::RunWorkerSetup(std::span<const SerializedModule> serialized_modules,
                                             const SerializedModule& root_module)
{
    CookError error = primeSessionFromCache(serialized_modules);
    if (error != CookError::Success)
    {
        return error;
    }

    const std::chrono::steady_clock::time_point rootStart = std::chrono::steady_clock::now();
    const bool rootFromIr = !loadRootFromSource && root_module.Blob != nullptr;
    error = rootFromIr ? loadRootModuleFromIr(root_module) : loadRootModule();
    rootLoadMs = std::chrono::duration<double, std::milli>{ std::chrono::steady_clock::now() - rootStart }.count();
    if (error != CookError::Success)
    {
        return error;
    }

    error = enumerateEntryPoints();
    if (error != CookError::Success)
    {
        return error;
    }

    error = buildSlangComponents();
    if (error != CookError::Success)
    {
        return error;
    }

    return error;
}

CookError SlangModuleContext::primeSessionFromCache(std::span<const SerializedModule> serialized_modules)
{
    for (const SerializedModule& serializedModule : serialized_modules)
    {

        if (serializedModule.Blob == nullptr || serializedModule.Name == moduleName)
        {
            continue;
        }

        Slang::ComPtr<slang::IBlob> diagnosticsBlob;
        const slang::IModule* module = session->loadModuleFromIRBlob(serializedModule.Name.c_str(),
                                                                     serializedModule.Path.c_str(),
                                                                     serializedModule.Blob,
                                                                     diagnosticsBlob.writeRef());

        ReportDiagnostics(*diagnosticSink, "SlangModuleContext::loadSerializedModules", diagnosticsBlob);
        if (module == nullptr)
        {
            static_cast<void>(ReportError(*diagnosticSink,
                                          CookError::ModuleLoadFailed,
                        std::format("a worker cannot load the module '{}'. Slang gives no reason. If the module was found "
                                    "only in the module cache, pass the folder of its source with --include-dir",
                                    serializedModule.Name)));
            return CookError::ModuleLoadFailed;
        }
    }

    return CookError::Success;
}

CookError SlangModuleContext::loadRootModuleFromIr(const SerializedModule& root_module)
{
    Slang::ComPtr<slang::IBlob> diagnosticsBlob;
    rootModule = session->loadModuleFromIRBlob(root_module.Name.c_str(),
                                               root_module.Path.c_str(),
                                               root_module.Blob,
                                               diagnosticsBlob.writeRef());
    ReportDiagnostics(*diagnosticSink, "SlangModuleContext::loadRootModuleFromIr", diagnosticsBlob);
    if (rootModule == nullptr)
    {
        return CookError::ModuleLoadFailed;
    }
    return CookError::Success;
}

CookError SlangModuleContext::loadRootModule()
{
    Slang::ComPtr<slang::IBlob> diagnosticsBlob;
    rootModule = session->loadModule(moduleName.c_str(), diagnosticsBlob.writeRef());
    ReportDiagnostics(*diagnosticSink, "SlangModuleContext::loadRootModule", diagnosticsBlob);
    if (rootModule == nullptr)
    {
        return CookError::ModuleLoadFailed;
    }
    return CookError::Success;
}


CookError SlangModuleContext::readDependencySourceStrings()
{
    const SlangInt32 dependencyCount = rootModule->getDependencyFileCount();
    moduleSourceStrings.reserve(static_cast<size_t>(dependencyCount));
    moduleSourcePaths.reserve(static_cast<size_t>(dependencyCount));

    for (SlangInt32 i = 0; i < dependencyCount; ++i)
    {
        const char* dependencyPath = rootModule->getDependencyFilePath(i);
        if (dependencyPath == nullptr)
        {
            continue;
        }

        const EmbeddedBuiltinModule* builtin = FindEmbeddedBuiltin(dependencyPath);
        if (builtin != nullptr)
        {
            //NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
            moduleSourceStrings.emplace_back(reinterpret_cast<const char*>(builtin->Source), builtin->SourceSize);
            moduleSourcePaths.emplace_back(dependencyPath);
            continue;
        }

        std::ifstream file(dependencyPath, std::ios::binary);
        if (!file)
        {
            return ReportError(*diagnosticSink,
                               CookError::FailedToLoadModuleDependencySource,
                               std::format("module {} depends on '{}', and that file cannot be read",
                                           moduleName,
                                           dependencyPath));
        }

        moduleSourceStrings.emplace_back(std::istreambuf_iterator<char>(file),
                                         std::istreambuf_iterator<char>());
        moduleSourcePaths.emplace_back(dependencyPath);
        dependencyFilePaths.emplace_back(dependencyPath);
    }

    return CookError::Success;
}

CookError SlangModuleContext::enumerateEntryPoints()
{
    const SlangInt32 entryPointCount = rootModule->getDefinedEntryPointCount();
    entryPointNames.clear();
    entryPoints.clear();
    entryPointNames.reserve(static_cast<size_t>(entryPointCount));

    for (SlangInt32 i = 0; i < entryPointCount; ++i)
    {
        Slang::ComPtr<slang::IEntryPoint> entryPoint;
        if (SLANG_FAILED(rootModule->getDefinedEntryPoint(i, entryPoint.writeRef())))
        {
            return CookError::EntryPointEnumerationFailed;
        }

        entryPointNames.emplace_back(entryPoint->getFunctionReflection()->getName());
        entryPoints.push_back(entryPoint);
    }

    return CookError::Success;
}

CookError SlangModuleContext::buildSlangComponents()
{
    baseComponents.clear();
    baseComponents.reserve(8u + static_cast<size_t>(rootModule->getDefinedEntryPointCount()));
    baseComponents.push_back(rootModule);
    for (const auto& entryPoint : entryPoints)
    {
        baseComponents.push_back(entryPoint.get());
    }

    return CookError::Success;
}


namespace
{
    std::string BuildCachedModulePath(std::string_view cache_directory, std::string_view module_name)
    {
        std::string result{ cache_directory };
        result += "/";
        result += module_name;
        result += ".slang-module";
        return result;
    }

    std::string BuildCacheFolderName(std::string_view slang_build_tag)
    {
        std::string name = std::format("{}-{}", slang_build_tag, LODESTONE_BUILD_CONFIG);
        for (char& character : name)
        {
            const bool isAlNum = std::isalnum(static_cast<unsigned char>(character)) != 0;
            const bool allowed = isAlNum ||
                                 character == '.' ||
                                 character == '-';
            if (!allowed)
            {
                character = '_';
            }
        }
        return name;
    }

    SlangInt ProbeModuleVersion(slang::IGlobalSession* global_session)
    {
        Slang::ComPtr<slang::ISession> probeSession;
        const slang::SessionDesc probeDesc{};
        if (SLANG_FAILED(global_session->createSession(probeDesc, probeSession.writeRef())))
        {
            return 0;
        }

        Slang::ComPtr<slang::IBlob> diagnosticsBlob;
        slang::IModule* probeModule = probeSession->loadModuleFromSourceString("lodestone_cache_probe",
                                                                               "lodestone_cache_probe.slang",
                                                                               "module lodestone_cache_probe;\n",
                                                                               diagnosticsBlob.writeRef());
        Slang::ComPtr<slang::IBlob> serialized;
        if (probeModule == nullptr || SLANG_FAILED(probeModule->serialize(serialized.writeRef())))
        {
            return 0;
        }

        SlangInt version = 0;
        const char* compilerVersion = nullptr;
        const char* name = nullptr;
        if (SLANG_FAILED(probeSession->loadModuleInfoFromIRBlob(serialized, version, compilerVersion, name)))
        {
            return 0;
        }

        return version;
    }

    const std::string& CurrentCacheStamp(slang::IGlobalSession* global_session)
    {
        static std::once_flag computed;
        static std::string stamp;
        std::call_once(computed,
                       [global_session]()
                       {
                           const SlangInt version = ProbeModuleVersion(global_session);
                           if (version != 0)
                           {
                               stamp = std::format("{} ir{}\n", global_session->getBuildTagString(), version);
                           }
                       });

        return stamp;
    }

    void DiscardStaleModules(slang::IGlobalSession* global_session,
                             const std::filesystem::path& cache_path,
                             DiagnosticSink& sink)
    {
        const std::string& stamp = CurrentCacheStamp(global_session);
        if (stamp.empty())
        {
            return;
        }

        const std::filesystem::path stampPath = cache_path / "lodestone-cache-stamp.txt";
        // the stream closes at the end of the block, because Windows cannot replace a file that is open
        std::string storedStamp;
        {
            std::ifstream stampFile(stampPath, std::ios::binary);
            storedStamp.assign(std::istreambuf_iterator<char>{ stampFile }, std::istreambuf_iterator<char>{});
        }

        if (storedStamp == stamp)
        {
            return;
        }

        uint32_t removedCount = 0u;
        uint32_t keptCount = 0u;
        std::error_code listError;
        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cache_path, listError })
        {
            if (entry.path().extension() != ".slang-module")
            {
                continue;
            }

            std::error_code removeError;
            std::filesystem::remove(entry.path(), removeError);
            ++(removeError ? keptCount : removedCount);
        }

        // a file that another cook holds open stays, and the next cook tries again
        if (keptCount > 0u || listError)
        {
            ReportWarning(sink,
                          std::format("cannot delete every module of the cache folder '{}' that an earlier Slang build wrote. "
                                      "Delete the folder by hand if the cook fails with E00131",
                                      cache_path.string()));
            return;
        }

        const CookError written = WriteFileAtomically(stampPath, std::as_bytes(std::span{ stamp }));
        if (written != CookError::Success)
        {
            ReportWarning(sink, std::format("cannot write the cache stamp '{}'", stampPath.string()));
        }

        if (removedCount > 0u)
        {
            ReportInfo(sink,
                       std::format("the module cache folder '{}' held {} module(s) of another Slang build. They are deleted, "
                                   "and the cook compiles them again",
                                   cache_path.string(),
                                   removedCount));
        }
    }

    CookError WriteFileAtomically(const std::filesystem::path& path, std::span<const std::byte> bytes)
    {
        std::random_device random;
        std::filesystem::path temporaryPath = path;
        temporaryPath += std::format(".{:08x}{:08x}.tmp", random(), random());
        {
            std::ofstream stream(temporaryPath, std::ios::binary | std::ios::trunc);
            stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!stream)
            {
                std::error_code ignored;
                std::filesystem::remove(temporaryPath, ignored);
                return CookError::FileWriteFailed;
            }
        }

        std::error_code renameError;
        std::filesystem::rename(temporaryPath, path, renameError);
        if (renameError)
        {
            // on Windows an open reader blocks the replace, which costs one cache miss
            std::error_code ignored;
            std::filesystem::remove(temporaryPath, ignored);
            return CookError::FileWriteFailed;
        }
        return CookError::Success;
    }

    // NOLINTBEGIN(misc-no-recursion)
    void VisitModuleScopeDecls(slang::DeclReflection* reflection,
                               slang::DeclReflection::Kind kind,
                               const std::function<void(slang::DeclReflection*)>& visit)
    {
        const unsigned int childCount = reflection->getChildrenCount();
        for (unsigned int i = 0u; i < childCount; ++i)
        {
            slang::DeclReflection* child = reflection->getChild(i);
            if (child == nullptr)
            {
                continue;
            }

            if (child->getKind() == kind)
            {
                visit(child);
            }
            else if (child->getKind() == slang::DeclReflection::Kind::Unsupported && child->getChildrenCount() > 0u)
            {
                VisitModuleScopeDecls(child, kind, visit);
            }
        }
    }
    // NOLINTEND(misc-no-recursion)

    void VisitLoadedModuleScopeDecls(slang::ISession* session,
                                     slang::DeclReflection::Kind kind,
                                     const std::function<void(slang::DeclReflection*)>& visit)
    {
        const int64_t loadedModuleCount = static_cast<int64_t>(session->getLoadedModuleCount());
        for (int64_t i = 0; i < loadedModuleCount; ++i)
        {
            slang::DeclReflection* moduleReflection = session->getLoadedModule(i)->getModuleReflection();
            if (moduleReflection != nullptr)
            {
                VisitModuleScopeDecls(moduleReflection, kind, visit);
            }
        }
    }

    std::vector<std::string> BuildModuleScopeNames(slang::ISession* session, slang::DeclReflection::Kind kind)
    {
        std::vector<std::string> names;

        auto scopeNameVisitor = [&](slang::DeclReflection* decl)
        {
            const char* name = decl->getName();
            if (name != nullptr)
            {
                names.emplace_back(name);
            }
        };

        VisitLoadedModuleScopeDecls(session,
                                    kind,
                                    scopeNameVisitor);

        std::ranges::sort(names);
        const auto [duplicatesBegin, duplicatesEnd] = std::ranges::unique(names);
        names.erase(duplicatesBegin, duplicatesEnd);
        return names;
    }
}

} // namespace lodestone
