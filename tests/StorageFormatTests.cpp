#include "TestHarness.hpp"
#include "target/TargetProfile.hpp"

#include "CookerErrors.hpp"
#include "Diagnostics.hpp"
#include "ResourceFlags.hpp"
#include "ShaderManifest.hpp"
#include "ShaderManifestIndex.hpp"
#include "VariantKey.hpp"
#include "compile/RawLibrary.hpp"
#include "compile/CompilePool.hpp"
#include "compile/SlangCompiler.hpp"
#include "driver/CookerDriver.hpp"
#include "driver/CookerOptions.hpp"
#include "emit/ArtifactNames.hpp"
#include "emit/OutputSink.hpp"
#include "emit/ShaderManifestEmitter.hpp"
#include "target/StorageFormatTable.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <expected>
#include <filesystem>
#include <optional>
#include <format>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using namespace lodestone;

constexpr uint32_t k_OpTypeImage = 25u;

/** The `ImageFormat` operand of OpTypeImage for each case, from the SPIR-V specification. */
std::optional<uint32_t> SpirvImageFormatOf(std::string_view enum_case)
{
    constexpr std::array<std::pair<std::string_view, uint32_t>, 6u> k_Formats
    {
        std::pair<std::string_view, uint32_t>{ "Rgba32Float", 1u },
        std::pair<std::string_view, uint32_t>{ "Rgba16Float", 2u },
        std::pair<std::string_view, uint32_t>{ "R32Float", 3u },
        std::pair<std::string_view, uint32_t>{ "Rgba8Unorm", 4u },
        std::pair<std::string_view, uint32_t>{ "Rgba8Snorm", 5u },
        std::pair<std::string_view, uint32_t>{ "Rg32Float", 6u },
    };
    const auto found = std::ranges::find(k_Formats, enum_case, &std::pair<std::string_view, uint32_t>::first);

    return found != k_Formats.end() ? std::optional<uint32_t>{ found->second } : std::nullopt;
}

/** The cases of `StorageFormat`, as the enum axis of the shim module reads them through reflection. */
std::vector<std::string> ReadEnumCases(const std::filesystem::path& module_path, const std::filesystem::path& cache_directory)
{
    RecordingDiagnosticSink sink;
    CompilePool pool{ false };
    SlangCompiler compiler;
    SlangCompilerCreateInfo createInfo;
    createInfo.ModulePath = module_path;
    createInfo.ModuleCacheDirectory = cache_directory;
    createInfo.ExpectedBatchSize = 1u;
    createInfo.Language = TargetLanguage::Spirv;
    createInfo.SlangProfileName = "spirv_1_5";
    createInfo.Forms = ShimForms{ .Buffer = AccessModel::Bound,
                                  .Texture = AccessModel::Bound,
                                  .Sampler = AccessModel::Bound,
                                  .StorageTexture = AccessModel::Bound };
    if (compiler.Initialize(pool, createInfo, sink) != CookError::Success)
    {
        return {};
    }

    const CookResult<std::vector<RawAxisDeclaration>> axes = compiler.BuildAxisDeclarations();
    std::vector<std::string> cases;
    if (axes.has_value() && axes->size() == 1u)
    {
        for (const RawEnumCase& enumCase : (*axes)[0].EnumCases)
        {
            cases.push_back(enumCase.Name);
        }
    }
    return cases;
}

} // namespace

int main(int argc, char** argv)
{
    const std::filesystem::path assetDirectory{ argc > 1 ? argv[1] : LODESTONE_TEST_ASSET_DIR };
    const std::filesystem::path cacheDirectory = std::filesystem::temp_directory_path() / "LodestoneStorageFormatTest";
    tests::TestRunner runner{ "StorageFormat" };

    runner.BeginSection("the table lists six formats, each once, with a texture format and a WGSL name");
    const std::span<const StorageFormatInfo> table = GetStorageFormats();
    runner.CheckEqual(table.size(), 6u, "six float formats");
    std::set<std::string_view> cases;
    std::set<TextureFormat> formats;
    bool complete = true;
    for (const StorageFormatInfo& info : table)
    {
        cases.insert(info.EnumCase);
        formats.insert(info.Format);
        complete = complete && info.Format != TextureFormat::Invalid && !info.SlangFormat.empty() && !info.TexelType.empty() && info.SlangFormatId > 0 && !info.WgslName.empty();
    }
    runner.Check(cases.size() == table.size() && formats.size() == table.size() && complete,
                 "no case or texture format repeats, and no field is empty");
    const StorageFormatInfo* snorm = FindStorageFormat("Rgba8Snorm");
    runner.Check(snorm != nullptr && snorm->Format == TextureFormat::RGBA8Snorm && FindStorageFormat("Rgba8Uint") == nullptr,
                 "a case is found by name, and an integer format is not in the table");
    runner.Check(FindStorageFormatOfImplementation("BoundWriteStorageTexture2D_Rg32Float") == FindStorageFormat("Rg32Float") &&
                     FindStorageFormatOfImplementation("BoundWriteStorageTexture2D") == nullptr &&
                     FindStorageFormatOfImplementation("BoundWriteStorageTexture2D_Rgba8Uint") == nullptr,
                 "the format of an implementation is the case after the underscore");

    runner.BeginSection("the enum in the shim module has the cases of the table, in the same order");
    const std::vector<std::string> enumCases = ReadEnumCases(assetDirectory / "StorageFormatAxis.slang", cacheDirectory);
    bool sameCases = enumCases.size() == table.size();
    for (size_t i = 0u; sameCases && i < table.size(); ++i)
    {
        sameCases = enumCases[i] == table[i].EnumCase;
    }
    runner.Check(!enumCases.empty() && sameCases, "StorageFormat and StorageFormatTable.cpp agree");

    runner.BeginSection("all three readers of a texture format give the format that the table states");
    CookerOptions options;
    options.ModulePaths.push_back(assetDirectory / "StorageFormatProbe.slang");
    options.TargetNames.emplace_back("wgsl");
    options.TargetNames.emplace_back("spirv");
    options.OutputPath = "StorageFormat";
    MemoryOutputSink sink;
    // the cook compares reflection with the emitted code of each target, so a cook that succeeds means the readers agree
    const CookResult<CookStatistics> cooked = RunCook(options, sink);
    runner.CheckOk(cooked, "a texture of each format cooks for both targets, with both cross-checks");

    const auto manifestArtifact = sink.GetArtifacts().find(MakeArtifactName(k_DefaultOutputName, k_ManifestSuffix));
    if (cooked.has_value() && manifestArtifact != sink.GetArtifacts().end())
    {
        std::vector<std::byte> bytes(manifestArtifact->second.size());
        std::memcpy(bytes.data(), manifestArtifact->second.data(), bytes.size());
        const manifest::ManifestResult<manifest::BundleView> bundle = manifest::BundleView::Open(bytes);
        for (const uint32_t profile : { 0u, 1u })
        {
            if (!bundle.has_value())
            {
                break;
            }
            const manifest::ManifestResult<manifest::EnvironmentView> environment = bundle->OpenEnvironment(profile, 0u);
            if (!environment.has_value())
            {
                runner.Check(false, "the environment opens");
                continue;
            }

            // agreement alone is not enough: two readers that both give Invalid agree too
            std::map<std::string, TextureFormat> found;
            for (const manifest::ResolvedResource resource : environment->VariantAt(0u).EntryPoint(0u).Layout())
            {
                found[std::string{ resource.Name() }] = resource.StorageFormat();
            }
            for (const StorageFormatInfo& info : table)
            {
                const auto entry = found.find(std::string{ info.EnumCase });
                runner.Check(entry != found.end() && entry->second == info.Format,
                             std::format("profile {}: {} reads back as the format of the table", profile, info.EnumCase));
            }
        }
    }

    runner.BeginSection("a storage shim extern takes the format of its axis value, in every variant");
    CookerOptions axisOptions;
    axisOptions.ModulePaths.push_back(assetDirectory / "ShimStorageAxis.slang");
    axisOptions.TargetNames.emplace_back("wgsl");
    axisOptions.TargetNames.emplace_back("spirv");
    axisOptions.OutputPath = "StorageFormatAxis";
    axisOptions.VerifyDeterministic = true;
    MemoryOutputSink axisSink;
    const CookResult<CookStatistics> axisCooked = RunCook(axisOptions, axisSink);
    runner.CheckOk(axisCooked, "every value of the format axis cooks for both targets, with both cross-checks");

    const auto axisArtifact = axisSink.GetArtifacts().find(MakeArtifactName(k_DefaultOutputName, k_ManifestSuffix));
    if (axisCooked.has_value() && axisArtifact != axisSink.GetArtifacts().end())
    {
        std::vector<std::byte> bytes(axisArtifact->second.size());
        std::memcpy(bytes.data(), axisArtifact->second.data(), bytes.size());
        const manifest::ManifestResult<manifest::BundleView> bundle = manifest::BundleView::Open(bytes);
        for (const uint32_t profile : { 0u, 1u })
        {
            const manifest::ManifestResult<manifest::EnvironmentView> environment =
                bundle.has_value() ? bundle->OpenEnvironment(profile, 0u) : std::unexpected(bundle.error());
            if (!environment.has_value())
            {
                runner.Check(false, "the environment opens");
                continue;
            }

            // only the attribute names the axis, so a pruned axis would leave one variant
            runner.CheckEqual(environment->VariantKeys().size(), table.size(),
                              std::format("profile {}: one variant for each format", profile));
            const ManifestIndex index{ environment.value() };
            for (const StorageFormatInfo& info : table)
            {
                const std::expected<VariantKey, QueryError> key =
                    index.Query().Where("LEVEL_FORMAT", AxisValueDomain::Enum, info.EnumCase).Single();
                const std::optional<uint32_t> variantIndex =
                    key.has_value() ? environment->FindVariant(*key) : std::optional<uint32_t>{};
                if (!variantIndex.has_value())
                {
                    runner.Check(false, std::format("profile {}: the variant of {} is found", profile, info.EnumCase));
                    continue;
                }

                uint32_t storageTextures = 0u;
                bool matches = true;
                for (const manifest::ResolvedResource resource : environment->VariantAt(*variantIndex).EntryPoint(0u).Layout())
                {
                    if (resource.Kind() == BindingKind::StorageTexture)
                    {
                        ++storageTextures;
                        matches = matches && resource.Access() == ResourceAccess::WriteOnly && resource.StorageFormat() == info.Format;
                    }
                }
                runner.Check(storageTextures == 1u && matches,
                             std::format("profile {}: the variant of {} writes a storage texture of its format", profile, info.EnumCase));
            }
        }
    }

    runner.BeginSection("the Handle form writes the image format of its axis value into the SPIR-V of both heap lowerings");
    CookerOptions handleOptions;
    handleOptions.ModulePaths.push_back(assetDirectory / "ShimStorageAxis.slang");
    handleOptions.TargetNames.emplace_back("spirv-modern-mutable");
    handleOptions.TargetNames.emplace_back("spirv-modern-typed");
    handleOptions.OutputPath = "StorageFormatHandle";
    MemoryOutputSink handleSink;
    const CookResult<CookStatistics> handleCooked = RunCook(handleOptions, handleSink);
    runner.CheckOk(handleCooked, "every value of the format axis cooks for both modern profiles");

    const auto handleArtifact = handleSink.GetArtifacts().find(MakeArtifactName(k_DefaultOutputName, k_ManifestSuffix));
    if (handleCooked.has_value() && handleArtifact != handleSink.GetArtifacts().end())
    {
        std::vector<std::byte> bytes(handleArtifact->second.size());
        std::memcpy(bytes.data(), handleArtifact->second.data(), bytes.size());
        const manifest::ManifestResult<manifest::BundleView> bundle = manifest::BundleView::Open(bytes);
        for (const uint32_t profile : { 0u, 1u })
        {
            const manifest::ManifestResult<manifest::EnvironmentView> environment =
                bundle.has_value() ? bundle->OpenEnvironment(profile, 0u) : std::unexpected(bundle.error());
            if (!environment.has_value())
            {
                runner.Check(false, "the environment opens");
                continue;
            }

            const ManifestIndex index{ environment.value() };
            for (const StorageFormatInfo& info : table)
            {
                const std::expected<VariantKey, QueryError> key =
                    index.Query().Where("LEVEL_FORMAT", AxisValueDomain::Enum, info.EnumCase).Single();
                const std::optional<uint32_t> variantIndex =
                    key.has_value() ? environment->FindVariant(*key) : std::optional<uint32_t>{};
                if (!variantIndex.has_value())
                {
                    runner.Check(false, std::format("profile {}: the variant of {} is found", profile, info.EnumCase));
                    continue;
                }

                const manifest::EntryPointInstanceView instance = environment->VariantAt(*variantIndex).EntryPoint(0u);
                bool layoutMatches = false;
                for (const manifest::ResolvedResource resource : instance.Layout())
                {
                    layoutMatches = layoutMatches || (resource.Kind() == BindingKind::StorageTexture &&
                                                      resource.StorageFormat() == info.Format);
                }
                runner.Check(layoutMatches,
                             std::format("profile {}: the layout of {} has a storage texture of its format", profile, info.EnumCase));

                // the id of the format in Slang's ImageFormat enum is the third type argument, so the code proves the id
                const std::span<const uint32_t> words = instance.SpirvWords();
                std::optional<uint32_t> imageFormat;
                for (size_t position = 5u; position < words.size();)
                {
                    const uint32_t instructionWords = words[position] >> 16u;
                    const bool isImageType = (words[position] & 0xFFFFu) == k_OpTypeImage && instructionWords >= 9u;
                    if (isImageType)
                    {
                        imageFormat = words[position + 8u];
                    }
                    position += instructionWords == 0u ? words.size() : instructionWords;
                }
                runner.Check(imageFormat == SpirvImageFormatOf(info.EnumCase),
                             std::format("profile {}: the image type of {} has the format of the table", profile, info.EnumCase));
            }
        }
    }

    std::filesystem::remove_all(cacheDirectory);
    return runner.Report();
}
