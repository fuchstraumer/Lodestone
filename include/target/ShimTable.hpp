#pragma once
#ifndef LODESTONE_SHIM_TABLE_HPP
#define LODESTONE_SHIM_TABLE_HPP
#include "ShaderLibraryTypes.hpp"
#include "target/TargetProfile.hpp"
#include <cstdint>
#include <span>
#include <string_view>

namespace lodestone
{

enum class ShimResourceClass : uint8_t
{
    Invalid = 0,
    Buffer,
    Texture,
    Sampler,
    StorageTexture,
};

/** @brief The resource that a Handle or Pointer implementation stands for, which reflection gives only for the Bound form.
 * The format of a storage texture comes from the name of the implementation (`ImplementationTakesFormat`). */
struct ShimResource
{
    BindingKind Kind{ BindingKind::Invalid };
    ResourceShape Shape{ ResourceShape::Invalid };
    TextureSampleType SampleType{ TextureSampleType::Invalid };
    ResourceAccess Access{ ResourceAccess::Invalid };
};

/** @brief One shim interface of `builtins/LodestoneShims.slang` and the type that implements it for each access model. An
 * empty name is a cell with no implementation yet. */
struct ShimInterface
{
    std::string_view Name;
    ShimResourceClass Class{ ShimResourceClass::Invalid };
    /** @brief The number of type arguments of the interface and of each implementation. */
    uint32_t TypeParameterCount{ 0u };
    std::string_view Bound;
    /** @brief The Bound implementation for WGSL, when it differs from `Bound`. Empty when both languages share one. */
    std::string_view BoundWgsl;
    std::string_view Handle;
    std::string_view Pointer;
    /** @brief The cooker writes one implementation for each storage format, named `<cell>_<StorageFormat case>`
     * (`BoundWriteStorageTexture2D_Rgba16Float`), into the link module, and the cells hold the part before the `_`. The
     * interface has no type argument. A format axis chooses the implementation for each variant. */
    bool ImplementationTakesFormat{ false };
    ShimResource Resource;
};

std::span<const ShimInterface> GetShimInterfaces() noexcept;

/** @brief Null when the name is not a shim interface. */
const ShimInterface* FindShimInterface(std::string_view name) noexcept;

/** @brief Empty when the cell has no implementation. */
std::string_view ShimImplName(const ShimInterface& shim_interface, AccessModel access) noexcept;

/** @brief `ShimImplName`, except that the Bound cell of `TargetLanguage::Wgsl` is `BoundWgsl` when that is not empty. */
std::string_view ShimImplName(const ShimInterface& shim_interface, AccessModel access, TargetLanguage language) noexcept;

/** @brief Null when no Handle or Pointer cell names `implementation`, such as `HandleTexture2D`. A row with
 * `ImplementationTakesFormat` also matches `<cell>_<suffix>`. */
const ShimInterface* FindShimInterfaceByImplementation(std::string_view implementation, AccessModel& out_access) noexcept;

/** @brief Null unless a row with `ImplementationTakesFormat` has a Bound cell that `implementation` starts with, followed
 * by `_`, such as `BoundWriteStorageTexture2D_Rgba16Float`. */
const ShimInterface* FindShimInterfaceByBoundFormatImplementation(std::string_view implementation) noexcept;

/** @brief The form that `forms` gives to `resource_class`. */
AccessModel ShimFormOf(const ShimForms& forms, ShimResourceClass resource_class) noexcept;

std::string_view ToString(ShimResourceClass resource_class) noexcept;

} // namespace lodestone

#endif // !LODESTONE_SHIM_TABLE_HPP
