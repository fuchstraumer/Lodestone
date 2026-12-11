#include "target/StorageFormatTable.hpp"
#include <algorithm>
#include <array>

namespace lodestone
{

namespace
{
    constexpr std::array<StorageFormatInfo, 6u> k_StorageFormats
    {
        StorageFormatInfo
        {
            .EnumCase = "Rgba8Unorm",
            .SlangFormat = "rgba8",
            .SlangFormatId = 10,
            .TexelType = "float4",
            .Format = TextureFormat::RGBA8Unorm,
            .WgslName = "rgba8unorm",
        },
        StorageFormatInfo
        {
            .EnumCase = "Rgba8Snorm",
            .SlangFormat = "rgba8_snorm",
            .SlangFormatId = 16,
            .TexelType = "float4",
            .Format = TextureFormat::RGBA8Snorm,
            .WgslName = "rgba8snorm",
        },
        StorageFormatInfo
        {
            .EnumCase = "Rgba16Float",
            .SlangFormat = "rgba16f",
            .SlangFormatId = 2,
            .TexelType = "float4",
            .Format = TextureFormat::RGBA16Float,
            .WgslName = "rgba16float",
        },
        StorageFormatInfo
        {
            .EnumCase = "R32Float",
            .SlangFormat = "r32f",
            .SlangFormatId = 6,
            .TexelType = "float",
            .Format = TextureFormat::R32Float,
            .WgslName = "r32float",
        },
        StorageFormatInfo
        {
            .EnumCase = "Rg32Float",
            .SlangFormat = "rg32f",
            .SlangFormatId = 3,
            .TexelType = "float2",
            .Format = TextureFormat::RG32Float,
            .WgslName = "rg32float",
        },
        StorageFormatInfo
        {
            .EnumCase = "Rgba32Float",
            .SlangFormat = "rgba32f",
            .SlangFormatId = 1,
            .TexelType = "float4",
            .Format = TextureFormat::RGBA32Float,
            .WgslName = "rgba32float",
        },
    };
}

std::span<const StorageFormatInfo> GetStorageFormats() noexcept
{
    return k_StorageFormats;
}

const StorageFormatInfo* FindStorageFormat(std::string_view enum_case) noexcept
{
    const auto found = std::ranges::find(k_StorageFormats, enum_case, &StorageFormatInfo::EnumCase);
    return found != k_StorageFormats.end() ? &*found : nullptr;
}

const StorageFormatInfo* FindStorageFormatOfImplementation(std::string_view implementation_name) noexcept
{
    const size_t separator = implementation_name.find('_');
    if (separator == std::string_view::npos)
    {
        return nullptr;
    }

    return FindStorageFormat(implementation_name.substr(separator + 1u));
}

} // namespace lodestone
