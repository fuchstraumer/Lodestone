#pragma once
#ifndef LODESTONE_STORAGE_FORMAT_TABLE_HPP
#define LODESTONE_STORAGE_FORMAT_TABLE_HPP
#include "ResourceFlags.hpp"
#include <cstdint>
#include <span>
#include <string_view>

namespace lodestone
{

/** @brief One storage texture format that every target accepts. The case names are the ones of `StorageFormat` in
 * `builtins/LodestoneShims.slang`, and `StorageFormatTest` compares the two. */
struct StorageFormatInfo
{
    std::string_view EnumCase;
    /** @brief The string of Slang's `[format]` attribute, such as `rgba16f`. */
    std::string_view SlangFormat;
    /** @brief The value of the format in Slang's `ImageFormat` enum, which is the third type argument of a texture type
     * (`WTexture2D<float4, 0, 2>`). A descriptor handle cannot carry the attribute, so the Handle form uses this. */
    int32_t SlangFormatId{ 0 };
    /** @brief The texel type that the storage texture of this format stores, such as `float4`. */
    std::string_view TexelType;
    TextureFormat Format{ TextureFormat::Invalid };
    std::string_view WgslName;
};

/** @brief In the order of the cases of `StorageFormat`. */
std::span<const StorageFormatInfo> GetStorageFormats() noexcept;

/** @brief Null when the case name is not in the table. */
const StorageFormatInfo* FindStorageFormat(std::string_view enum_case) noexcept;

/** @brief Returns the row for the format that an implementation name ends with, such as `Rgba16Float` in
 * `BoundWriteStorageTexture2D_Rgba16Float`. Null when the name has no `_` or its suffix is not a case. */
const StorageFormatInfo* FindStorageFormatOfImplementation(std::string_view implementation_name) noexcept;

} // namespace lodestone

#endif // !LODESTONE_STORAGE_FORMAT_TABLE_HPP
