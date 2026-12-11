#include "TestHarness.hpp"

#include "CookerErrors.hpp"
#include "Diagnostics.hpp"
#include "driver/CookerDriver.hpp"
#include "driver/CookerOptions.hpp"
#include "emit/OutputSink.hpp"

#include <filesystem>
#include <string_view>
#include <system_error>

namespace
{

using namespace lodestone;

CookerOptions MakeOptions(const std::filesystem::path& module_path, const std::filesystem::path& cache_directory,
                          std::string_view target_name);

} // namespace

int main(int argc, char** argv)
{
    const std::filesystem::path assetDirectory{ argc > 1 ? argv[1] : LODESTONE_TEST_ASSET_DIR };
    const std::filesystem::path cacheDirectory =
        std::filesystem::temp_directory_path() / "LodestoneModuleCacheSharedTest";
    std::error_code removeError;
    std::filesystem::remove_all(cacheDirectory, removeError);

    tests::TestRunner runner{ "ModuleCacheShared" };

    const std::filesystem::path sceneModule = assetDirectory / "shading" / "scene" / "McSceneDeferred.slang";
    const std::filesystem::path oceanModule =
        assetDirectory / "shading" / "ocean" / "deferred" / "McOceanDeferred.slang";

    for (const std::string_view targetName : { "spirv", "wgsl" })
    {
        runner.BeginSection("a cook that reads a module from the cache works when the search paths miss its source");
        std::filesystem::remove_all(cacheDirectory, removeError);

        MemoryOutputSink sceneSink;
        RecordingDiagnosticSink sceneDiagnostics;
        const CookResult<CookStatistics> scene =
            RunCook(MakeOptions(sceneModule, cacheDirectory, targetName), sceneSink, sceneDiagnostics);
        runner.CheckOk(scene, "the first cook finds McAtmosphere through its parent folder and writes it to the cache");

        MemoryOutputSink oceanSink;
        RecordingDiagnosticSink oceanDiagnostics;
        const CookResult<CookStatistics> ocean =
            RunCook(MakeOptions(oceanModule, cacheDirectory, targetName), oceanSink, oceanDiagnostics);
        runner.CheckOk(ocean, "the second cook loads McAtmosphere from the cache and its workers load it too");
    }

    std::filesystem::remove_all(cacheDirectory, removeError);

    return runner.Report();
}

namespace
{

CookerOptions MakeOptions(const std::filesystem::path& module_path, const std::filesystem::path& cache_directory,
                          std::string_view target_name)
{
    CookerOptions options;
    options.ModulePaths.push_back(module_path);
    options.TargetNames.emplace_back(target_name);
    options.OutputPath = "ModuleCacheShared";
    options.ModuleCacheDirectory = cache_directory;

    return options;
}

} // namespace
