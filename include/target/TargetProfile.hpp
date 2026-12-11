#pragma once
#ifndef LODESTONE_TARGET_PROFILE_HPP
#define LODESTONE_TARGET_PROFILE_HPP
#include "CookerErrors.hpp"
#include "ResourceFlags.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestFormat.hpp"
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lodestone
{

struct ReflectedBinding;
class DiagnosticSink;

// todo-ship: unify this with "PlacementKind" in ShaderLibraryTypes.hpp eventually
enum class AccessModel : uint8_t
{
    Invalid = 0,
    Bound,
    /** A descriptor handle into a descriptor heap. Textures and samplers. */
    Handle,
    /** A buffer device address. Buffers only. */
    Pointer,
};

std::string_view ToString(AccessModel model) noexcept;

/** @brief The access model of each class of shim resource. A profile has one form for each class. */
struct ShimForms
{
    AccessModel Buffer{ AccessModel::Invalid };
    AccessModel Texture{ AccessModel::Invalid };
    AccessModel Sampler{ AccessModel::Invalid };
    AccessModel StorageTexture{ AccessModel::Invalid };
};

/** @brief The form of every class when all classes agree, and `Invalid` when they do not. */
AccessModel SingleForm(const ShimForms& forms) noexcept;

PlacementForms PlacementFormsOf(const ShimForms& forms) noexcept;

enum class TargetLanguage : uint8_t
{
    Invalid = 0,
    Wgsl,
    Spirv,
};

/** @brief A sampled pair by (group, binding), since the emitted code decides placements. */
/** @brief A side reached through a handle holds its container's group and binding, and the handle's offset. */
struct SamplerTexturePlacement
{
    uint32_t TextureGroup{ 0u };
    uint32_t TextureBinding{ 0u };
    uint32_t SamplerGroup{ 0u };
    uint32_t SamplerBinding{ 0u };
    StoredValueContainer TextureContainer{ StoredValueContainer::None };
    StoredValueContainer SamplerContainer{ StoredValueContainer::None };
    uint32_t TextureOffset{ 0u };
    uint32_t SamplerOffset{ 0u };

    friend bool operator==(const SamplerTexturePlacement&, const SamplerTexturePlacement&) = default;
};

/** @brief One vertex input that the emitted code reads. `ScalarType` is `Invalid` for a type that has no vertex scalar
 * type, such as a 64-bit integer, a pointer, or a matrix. */
struct EmittedVertexInput
{
    uint32_t Location{ 0u };
    VertexScalarType ScalarType{ VertexScalarType::Invalid };
    uint32_t ComponentCount{ 0u };

    friend bool operator==(const EmittedVertexInput&, const EmittedVertexInput&) = default;
};

/** @brief A bound storage texture that the code declares with a format. */
struct EmittedStorageFormat
{
    uint32_t Group{ 0u };
    uint32_t Binding{ 0u };
    TextureFormat Format{ TextureFormat::Invalid };
};

/** @brief Facts only the emitted code can give. Cook output, so `--no-validate` reads them too. */
struct EmittedCodeFacts
{
    std::vector<SamplerTexturePlacement> SamplerTexturePairs;
    /** No value when the code declares no block. Slang removes unread blocks, so this decides whether the entry point
     * constants exist. */
    std::optional<uint32_t> PushConstantExtent;
    /** Every bound placement the code declares. These are the bindings the entry point uses. */
    std::vector<std::pair<uint32_t, uint32_t>> DeclaredPlacements;
    /** One row for each bound storage texture that the code declares with a format. The code decides the format of a
     * texture when reflection reports none. */
    std::vector<EmittedStorageFormat> StorageFormats;
    std::string EntryPointName;
    /** Sorted and unique: `OpCapability` and `OpExtension`, or `enable` directives. */
    std::vector<std::string> CapabilityNames;
    /** Each workgroup variable counts `RoundUp(16, RoundUp(align, size))`, std430. */
    uint32_t WorkgroupMemoryBytes{ 0u };
    /** Vertex stage only. Sorted by location, with one record for each location that the code reads. */
    std::vector<EmittedVertexInput> VertexInputs;
    /** Compute stage only: the workgroup size that the code declares (`LocalSize`, or `@workgroup_size`). No value for
     * another stage. */
    std::optional<WorkgroupSize> Workgroup;
};

/** The part of one binding on which the emitted code and reflection disagree. */
enum class BindingMismatchKind : uint8_t
{
    Invalid = 0,
    /** The code declares a binding at a placement where reflection has none. */
    EmittedOnly,
    /** Reflection has a binding at a placement where the code declares none. */
    ReflectedOnly,
    /** The code declares a binding that this validator cannot compare. `Emitted` holds the reason. */
    Unsupported,
    Name,
    Kind,
    ArrayCount,
    Shape,
    StorageFormat,
    Access,
    /** The code declares a variable in the descriptor heap set that the heap lowering does not allow, or reflection places a
     * resource in that set. `Emitted` holds the reason. */
    DescriptorHeap,
    /** No member of the container starts at a stored value's offset, or that member has another name or type. `Emitted`
     * holds the reason. */
    StoredValue,
    /** The code reads a vertex input that reflection does not record, or reads it with another type. `Binding` holds
     * the location, and `Emitted` and `Reflected` hold the types as text. */
    VertexInput,
    /** Reflection reports a nonzero workgroup size, and the code declares another. `Emitted` and `Reflected` hold the
     * sizes as text. */
    Workgroup,
};

std::string_view ToString(BindingMismatchKind kind) noexcept;

/** One disagreement at one placement. `Emitted` and `Reflected` hold the value of each side as text, and both are
 * empty for `EmittedOnly` and `ReflectedOnly`. `Name` is the name in the code, or the reflected name when the code
 * declares no binding there. */
struct BindingMismatch
{
    BindingMismatchKind Kind{ BindingMismatchKind::Invalid };
    uint32_t Group{ 0u };
    uint32_t Binding{ 0u };
    std::string Name;
    std::string Emitted;
    std::string Reflected;

    bool operator==(const BindingMismatch&) const = default;
};

/** One line of the reflection mismatch warning, with no line break. */
std::string FormatBindingMismatch(const BindingMismatch& mismatch);

/** @brief Compares the workgroup size of the code with reflection, for a compute entry point. Slang reports 0 for a
 * dimension that it cannot fold, such as an expression of link-time constants, and the code then decides that dimension.
 * A nonzero reflected dimension must equal the code. Returns no mismatch when the code declares no size. */
std::vector<BindingMismatch> CompareWorkgroupSize(const std::optional<WorkgroupSize>& emitted,
                                                  const WorkgroupSize& reflected);

struct BindingComparison
{
    std::vector<BindingMismatch> Mismatches;
    EmittedCodeFacts Emitted;

    [[nodiscard]] bool Matches() const noexcept { return Mismatches.empty(); }
};

/** @brief Everything that one read of emitted code gives, before any comparison with reflection. It depends on the code
 * bytes, the profile, and the `validate` flag of the read, and on nothing else, so a read can be shared by every form with
 * the same code. A validator derives from this class to keep what its comparison needs. */
class ParsedEmittedCode
{
public:
    ParsedEmittedCode() = default;
    virtual ~ParsedEmittedCode();
    ParsedEmittedCode(const ParsedEmittedCode&) = delete;
    ParsedEmittedCode& operator=(const ParsedEmittedCode&) = delete;
    ParsedEmittedCode(ParsedEmittedCode&&) = delete;
    ParsedEmittedCode& operator=(ParsedEmittedCode&&) = delete;

    EmittedCodeFacts Facts;
};

/** @brief A second opinion on what an entry point declared. The emitted code decides placements, and reflection
 * decides sizes and types. Every function is safe to call from several threads at once, for different code. */
class ResolvedLibraryValidator
{
public:
    ResolvedLibraryValidator() = default;
    virtual ~ResolvedLibraryValidator() = default;
    ResolvedLibraryValidator(const ResolvedLibraryValidator&) = delete;
    ResolvedLibraryValidator& operator=(const ResolvedLibraryValidator&) = delete;
    ResolvedLibraryValidator(ResolvedLibraryValidator&&) = delete;
    ResolvedLibraryValidator& operator=(ResolvedLibraryValidator&&) = delete;

    /** @brief Reads the code alone. With `validate`, a target that has a validity check runs it first, and the result
     * can be compared with `CompareEmittedCode`. Without it, the result has the facts only, for `--no-validate`. */
    [[nodiscard]] CookResult<std::unique_ptr<const ParsedEmittedCode>> ParseEmittedCode(std::span<const std::byte> target_code,
                                                                                         bool validate,
                                                                                         DiagnosticSink& sink) const;
    /** @brief Splits `used` into the bound bindings, sorted, and the stored values, then compares them with a read that
     * was made with `validate`. */
    [[nodiscard]] BindingComparison CompareEmittedCode(const ParsedEmittedCode& parsed,
                                                       std::span<const ReflectedBinding*> used,
                                                       DiagnosticSink& sink) const;
    /** @brief `ParseEmittedCode` with `validate`, then `CompareEmittedCode`. */
    [[nodiscard]] CookResult<BindingComparison> ValidateEntryPoint(std::span<const std::byte> target_code,
                                                                   std::span<const ReflectedBinding*> used,
                                                                   DiagnosticSink& sink) const;
    /** @brief Reads the facts and compares nothing, for `--no-validate`. */
    [[nodiscard]] CookResult<EmittedCodeFacts> ReadEmittedCodeFacts(std::span<const std::byte> target_code,
                                                                    DiagnosticSink& sink) const;

protected:
    [[nodiscard]] virtual CookResult<std::unique_ptr<const ParsedEmittedCode>> parseEmittedCode(
        std::span<const std::byte> target_code,
        bool validate,
        DiagnosticSink& sink) const = 0;
    [[nodiscard]] virtual BindingComparison compareEmittedCode(const ParsedEmittedCode& parsed,
                                                               std::span<const ReflectedBinding*> bound,
                                                               std::span<const ReflectedBinding*> stored,
                                                               DiagnosticSink& sink) const = 0;
};

struct TargetProfile
{
    std::string_view Name;
    TargetLanguage Language{ TargetLanguage::Invalid };
    /** @brief Such as `spirv_1_5`. Empty sets no profile. */
    std::string_view SlangProfileName;
    ShimForms Forms;
    /** @brief The descriptor set of the descriptor heap that handles index. No value without a Handle form. */
    std::optional<uint32_t> DescriptorHeapSet;
    /** @brief How the heap is laid out, and which link module overrides Slang's default. `None` without a Handle form. */
    manifest::DescriptorHeapLowering HeapLowering{ manifest::DescriptorHeapLowering::None };
    /** @brief Null when this target cannot check its own output. */
    const ResolvedLibraryValidator* Validator{ nullptr };
    /** @brief The push constant bytes every device supports: 128 for Vulkan. Zero without push constants. */
    uint32_t MaxPushConstantBytes{ 0u };
    /** @brief The guaranteed Vulkan version, as `VK_MAKE_API_VERSION(0, major, minor, 0)`. Zero if not Vulkan. */
    uint32_t VulkanApiVersion{ 0u };
};

/** @brief A compiled-in table, since each target needs its own validation code. */
CookResult<TargetProfile> FindTargetProfile(std::string_view name) noexcept;

std::span<const std::string_view> GetTargetProfileNames() noexcept;

PlacementKind PlacementKindFromAccessModel(AccessModel model) noexcept;

AccessModel AccessModelFromPlacementKind(PlacementKind kind) noexcept;

ShaderCodeFormat CodeFormatFromLanguage(TargetLanguage language) noexcept;

} // namespace lodestone

#endif // !LODESTONE_TARGET_PROFILE_HPP
