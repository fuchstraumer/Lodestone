#pragma once
#ifndef LODESTONE_SLANG_MODULE_CONTEXT_HPP
#define LODESTONE_SLANG_MODULE_CONTEXT_HPP
#include "CookerErrors.hpp"
#include "SlangCompilerTypes.hpp"
#include "Diagnostics.hpp"
#include "compile/RawLibrary.hpp"
#include "compile/ShimLinkSource.hpp"
#include "compile/SlangCompiler.hpp"
#include "model/BufferLayout.hpp"
#include "target/TargetProfile.hpp"
#include "slang.h"
#include "slang-com-ptr.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <string>
#include <vector>

namespace lodestone
{

struct StructStringAttribute
{
    std::string StructName;
    std::string Argument;
};

/** @brief One thread's Slang sessions and loaded modules. */
class SlangModuleContext
{
public:
    SlangModuleContext() = default;
    ~SlangModuleContext() = default;
    SlangModuleContext(const SlangModuleContext&) = delete;
    SlangModuleContext& operator=(const SlangModuleContext&) = delete;

    /** @brief Creates the session of one environment from a global session. The global session belongs to the
      * calling thread, and a thread must not share it. The context keeps a reference to it. */
    [[nodiscard]] CookError Initialize(const SlangCompilerCreateInfo& create_info,
                                       slang::IGlobalSession* global_session,
                                       SessionRole role,
                                       DiagnosticSink& sink);
    [[nodiscard]] CookError RunBootstrap();
    [[nodiscard]] CookResult<std::vector<RawAxisDeclaration>> BuildDeclaredAxes() const;
    /** @brief Sorted module-scope variable names, including `__include` fragments. Filters the symbol table's derived
      * constants, since a line scanner cannot tell scopes apart. */
    [[nodiscard]] std::vector<std::string> BuildModuleScopeVariableNames() const;
    /** @brief Sorted module-scope struct names, including `__include` fragments. Confirms what the symbol table read. */
    [[nodiscard]] std::vector<std::string> BuildModuleScopeStructNames() const;
    [[nodiscard]] std::vector<StructStringAttribute> BuildStructStringAttributes(std::string_view attribute_name) const;
    [[nodiscard]] std::optional<std::string> FindTypeDeclaringModule(std::string_view type_name) const;
    /** @brief Reads the shape of a type that the module can see, for the layout calculator. Reports an error when the type
      * has no buffer layout. */
    [[nodiscard]] CookResult<LayoutNode> ReadTypeLayoutNode(std::string_view type_name, const ShaderLocation& where) const;
    [[nodiscard]] CookError LoadShimLinkModule(std::string_view source);
    [[nodiscard]] slang::IModule* ShimLinkModule() const noexcept;
    [[nodiscard]] CookError LoadShimFormatModules(std::span<const ShimFormatLinkSource> sources);
    /** @brief Loads the builtin that overrides Slang's heap lowering, for the lowerings that need one. */
    [[nodiscard]] CookError LoadHeapLoweringModule();
    /** @brief Null when the profile uses Slang's default heap lowering. */
    [[nodiscard]] slang::IModule* HeapLoweringModule() const noexcept;
    /** @brief Null when no extern names the axis. */
    [[nodiscard]] slang::IModule* ShimFormatLinkModule(std::string_view axis_name, uint32_t case_ordinal) const noexcept;
    [[nodiscard]] slang::IGlobalSession* GlobalSession() const noexcept;
    [[nodiscard]] slang::ISession* Session() const noexcept;
    [[nodiscard]] const std::vector<slang::IComponentType*>& BaseComponents() const noexcept;
    [[nodiscard]] size_t EntryPointCount() const noexcept;
    [[nodiscard]] const std::vector<std::string>& EntryPointNames() const noexcept;
    [[nodiscard]] std::string_view ModuleName() const noexcept;
    [[nodiscard]] const std::vector<std::string>& ModuleSourceStrings() const noexcept;
    /** @brief Parallel to `ModuleSourceStrings()`. Builtins appear by search path. */
    [[nodiscard]] const std::vector<std::string>& ModuleSourcePaths() const noexcept;
    [[nodiscard]] std::vector<std::string_view> ModuleSourceStringViews() const;
    /** @brief The file paths for the depfile, excluding embedded builtins. */
    [[nodiscard]] const std::vector<std::string>& DependencyFilePaths() const noexcept;
    /** @brief The form of the profile's buffers. Only the Pointer form permits a pointer member. */
    [[nodiscard]] AccessModel BufferForm() const noexcept;
    [[nodiscard]] TargetLanguage Language() const noexcept;
    /** @brief True when session compiled two different forms of the module
      * The delivered form is the one that uses the flags input by user/invocation. */
    [[nodiscard]] bool CompilesDeliveredForm() const noexcept;

    /** @brief Returns every loaded module, serialized in dependency order. */
    [[nodiscard]] std::vector<SerializedModule> SerializeModules() const;

    /** @brief Serializes the root module. It is kept apart from `SerializeModules` on purpose: the module cache must
      * never receive it, because the source of the root module is the truth for every cook. */
    [[nodiscard]] SerializedModule SerializeRootModule() const;

    /** @brief Primes a worker's session from the bootstrap's serialized modules, and loads the root module from its
      * IR. The root module loads from source instead when its blob is null or the create info asks for it. */
    [[nodiscard]] CookError RunWorkerSetup(std::span<const SerializedModule> serialized_modules,
                                           const SerializedModule& root_module);

    /** @brief Milliseconds that `RunWorkerSetup` spent on the root module. */
    [[nodiscard]] double RootLoadMilliseconds() const noexcept;

private:

    [[nodiscard]] CookError primeSessionFromCache(std::span<const SerializedModule> serialized_modules);
    [[nodiscard]] CookError loadRootModule();
    [[nodiscard]] CookError loadRootModuleFromIr(const SerializedModule& root_module);
    [[nodiscard]] CookError readDependencySourceStrings();
    [[nodiscard]] CookError enumerateEntryPoints();
    // fixed: base components are added in this one place only
    [[nodiscard]] CookError buildSlangComponents();


    struct AxesBuildContext
    {
        std::vector<RawAxisDeclaration> AxisDeclarations;
        std::vector<InterfaceAxisStub> InterfaceAxisStubs;
        std::vector<InterfaceAxisImplStub> InterfaceAxisImplStubs;
    };

    [[nodiscard]] CookError collectAxesFromDecl(slang::DeclReflection* reflection,
                                                std::string_view module_name,
                                                AxesBuildContext& axes_build_context) const;
    [[nodiscard]] CookResult<std::optional<RawAxisDeclaration>> buildAxisDecl(slang::DeclReflection* reflection,
                                                                              std::string_view module_name) const;
    [[nodiscard]] CookError readEnumAxis(slang::DeclReflection* reflection,
                                         slang::VariableReflection* variable,
                                         std::string_view module_name,
                                         RawAxisDeclaration& out_axis) const;
    [[nodiscard]] CookError readStringAttribute(slang::DeclReflection* reflection,
                                                slang::VariableReflection* variable,
                                                const char* attr_name,
                                                std::string& out_value) const;
    [[nodiscard]] CookResult<std::string> extractSingleAttribute(slang::DeclReflection* decl_reflection,
                                                                 slang::Attribute* attribute,
                                                                 std::string_view attr_name) const;
    [[nodiscard]] CookError stageInterfaceStruct(slang::DeclReflection* reflection,
                                                 std::string_view module_name,
                                                 AxesBuildContext& axes_build_context) const;
    [[nodiscard]] CookError buildInterfaceAxes(AxesBuildContext& axes_build_context) const;
    [[nodiscard]] CookError rejectGenericInterfaceImpl(slang::DeclReflection* generic_reflection) const;
    [[nodiscard]] ShaderLocation locationOfDecl(slang::DeclReflection* reflection) const;
    [[nodiscard]] CookError rejectResourceMembers(slang::TypeReflection* type,
                                                  std::string_view type_name,
                                                  std::string_view module_name,
                                                  const ShaderLocation& where) const;

    std::string cacheDirectory;
    Slang::ComPtr<slang::IGlobalSession> globalSession;
    Slang::ComPtr<slang::ISession> session;
    slang::IModule* rootModule{ nullptr };
    slang::IModule* shimLinkModule{ nullptr };
    slang::IModule* heapLoweringModule{ nullptr };
    manifest::DescriptorHeapLowering heapLowering{ manifest::DescriptorHeapLowering::None };

    struct ShimFormatModule
    {
        std::string AxisName;
        uint32_t CaseOrdinal{ 0u };
        slang::IModule* Module{ nullptr };
    };
    std::vector<ShimFormatModule> shimFormatModules;
    std::vector<slang::IComponentType*> baseComponents;
    std::vector<Slang::ComPtr<slang::IEntryPoint>> entryPoints;
    std::vector<std::string> entryPointNames;
    std::string moduleName;
    std::vector<std::string> moduleSourceStrings;
    std::vector<std::string> moduleSourcePaths;
    std::vector<std::string> dependencyFilePaths;
    AccessModel bufferForm{ AccessModel::Invalid };
    TargetLanguage language{ TargetLanguage::Invalid };
    bool compilesDeliveredForm{ false };
    bool loadRootFromSource{ false };
    double rootLoadMs{ 0.0 };
    DiagnosticSink* diagnosticSink{ nullptr };
};

/** @brief Creates a global session and loads the core module into it. Call it once for each thread. */
[[nodiscard]] CookError CreateGlobalSession(Slang::ComPtr<slang::IGlobalSession>& global_session);

/** @brief Writes the bootstrap's modules to the cache, from the calling thread only. A failure is a warning: the cache
 * is an optimization. */
CookError WriteModuleCache(std::span<const SerializedModule> serialized_modules, DiagnosticSink& sink);

}

#endif // !LODESTONE_SLANG_MODULE_CONTEXT_HPP
