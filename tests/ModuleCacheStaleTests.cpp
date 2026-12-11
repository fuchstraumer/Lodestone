#include "TestHarness.hpp"

#include "CookerErrors.hpp"
#include "Diagnostics.hpp"
#include "driver/CookerDriver.hpp"
#include "driver/CookerOptions.hpp"
#include "emit/OutputSink.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using namespace lodestone;

constexpr std::string_view k_StampFileName = "lodestone-cache-stamp.txt";

std::vector<std::byte> ReadBytes(const std::filesystem::path& path);
void WriteBytes(const std::filesystem::path& path, const std::vector<std::byte>& bytes);
std::string ReadText(const std::filesystem::path& path);
std::optional<std::filesystem::path> FindSingleCacheFolder(const std::filesystem::path& cache_directory);

/** Returns the position of the first 8-byte little-endian value in the bytes, which is how a module stores its IR version. */
std::optional<size_t> FindVersionField(const std::vector<std::byte>& bytes, uint64_t version);

CookerOptions MakeOptions(const std::filesystem::path& asset_directory, const std::filesystem::path& cache_directory);

} // namespace

int main(int argc, char** argv)
{
    const std::filesystem::path assetDirectory{ argc > 1 ? argv[1] : LODESTONE_TEST_ASSET_DIR };
    const std::filesystem::path cacheDirectory = std::filesystem::temp_directory_path() / "LodestoneModuleCacheStaleTest";
    std::error_code removeError;
    std::filesystem::remove_all(cacheDirectory, removeError);

    tests::TestRunner runner{ "ModuleCacheStale" };

    runner.BeginSection("a first cook fills the cache folder and writes the stamp of this Slang build");
    MemoryOutputSink firstSink;
    RecordingDiagnosticSink firstDiagnostics;
    const CookResult<CookStatistics> first = RunCook(MakeOptions(assetDirectory, cacheDirectory), firstSink, firstDiagnostics);
    runner.CheckOk(first, "the first cook succeeds");

    const std::optional<std::filesystem::path> folder = FindSingleCacheFolder(cacheDirectory);
    if (!runner.Check(folder.has_value(), "the cache directory has one folder for this build"))
    {
        return runner.Report();
    }

    const std::filesystem::path modulePath = *folder / "CmShared.slang-module";
    const std::filesystem::path stampPath = *folder / k_StampFileName;
    const std::string stamp = ReadText(stampPath);
    const std::vector<std::byte> goodModule = ReadBytes(modulePath);
    runner.Check(!stamp.empty() && !goodModule.empty(), "the first cook wrote the stamp and the module CmShared");

    runner.BeginSection("a module of another IR version under an old stamp is a cache miss");
    const size_t versionMarker = stamp.rfind(" ir");
    const uint64_t irVersion = versionMarker == std::string::npos ? 0u : std::stoull(stamp.substr(versionMarker + 3u));
    const std::optional<size_t> versionField = FindVersionField(goodModule, irVersion);
    if (runner.Check(versionField.has_value(), "the module stores the IR version of the stamp"))
    {
        std::vector<std::byte> staleModule = goodModule;
        staleModule[*versionField] = static_cast<std::byte>(irVersion - 10u);
        WriteBytes(modulePath, staleModule);
        WriteBytes(stampPath, std::vector<std::byte>{ std::byte{ 'o' }, std::byte{ 'l' }, std::byte{ 'd' } });

        MemoryOutputSink secondSink;
        RecordingDiagnosticSink secondDiagnostics;
        const CookResult<CookStatistics> second = RunCook(MakeOptions(assetDirectory, cacheDirectory), secondSink, secondDiagnostics);
        runner.CheckOk(second, "the cook succeeds with the stale module in the folder");
        runner.Check(std::ranges::none_of(secondDiagnostics.Records(),
                                          [](const Diagnostic& record) { return record.Code == "E00131"; }),
                     "Slang never reads the stale module, so it reports no E00131");
        runner.CheckEqual(ReadText(stampPath), stamp, "the cook writes the stamp again");
        runner.Check(ReadBytes(modulePath) == goodModule, "the module is compiled again and written again");
    }

    runner.BeginSection("a module that is not a module at all is a cache miss");
    WriteBytes(modulePath, std::vector<std::byte>(64u, std::byte{ 0x5a }));
    WriteBytes(stampPath, std::vector<std::byte>{ std::byte{ 'x' } });
    MemoryOutputSink thirdSink;
    RecordingDiagnosticSink thirdDiagnostics;
    const CookResult<CookStatistics> third = RunCook(MakeOptions(assetDirectory, cacheDirectory), thirdSink, thirdDiagnostics);
    runner.CheckOk(third, "the cook succeeds with a corrupt module in the folder");
    runner.Check(ReadBytes(modulePath) == goodModule, "the corrupt module is replaced");

    std::filesystem::remove_all(cacheDirectory, removeError);

    return runner.Report();
}

namespace
{

std::vector<std::byte> ReadBytes(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::vector<char> characters{ std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
    std::vector<std::byte> bytes(characters.size());
    std::memcpy(bytes.data(), characters.data(), characters.size());

    return bytes;
}

void WriteBytes(const std::filesystem::path& path, const std::vector<std::byte>& bytes)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::string ReadText(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);

    return std::string{ std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
}

std::optional<std::filesystem::path> FindSingleCacheFolder(const std::filesystem::path& cache_directory)
{
    std::vector<std::filesystem::path> folders;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cache_directory })
    {
        if (entry.is_directory())
        {
            folders.push_back(entry.path());
        }
    }

    return folders.size() == 1u ? std::optional<std::filesystem::path>{ folders.front() } : std::nullopt;
}

std::optional<size_t> FindVersionField(const std::vector<std::byte>& bytes, uint64_t version)
{
    std::byte field[sizeof(uint64_t)];
    std::memcpy(field, &version, sizeof(field));
    const auto found = std::ranges::search(bytes, field);

    return found.empty() ? std::nullopt : std::optional<size_t>{ static_cast<size_t>(found.begin() - bytes.begin()) };
}

CookerOptions MakeOptions(const std::filesystem::path& asset_directory, const std::filesystem::path& cache_directory)
{
    CookerOptions options;
    options.ModulePaths.push_back(asset_directory / "lib" / "CmShared.slang");
    options.ModulePaths.push_back(asset_directory / "app" / "CmKernel.slang");
    options.IncludeDirectories.push_back(asset_directory / "lib");
    options.TargetNames.emplace_back("spirv");
    options.OutputPath = "ModuleCacheStale";
    options.ModuleCacheDirectory = cache_directory;

    return options;
}

} // namespace
