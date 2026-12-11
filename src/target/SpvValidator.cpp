#include "target/SpvValidator.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestFormat.hpp"
#include "target/TargetProfile.hpp"
#include "target/TargetUtils.hpp"
#include "CookerErrors.hpp"
#include "Diagnostics.hpp"
#include "model/ShaderDataSchema.hpp"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <spirv-tools/libspirv.h>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#include <magic_enum/magic_enum.hpp>
#include "impl/SpvModuleReader.hpp"

namespace lodestone
{

using spirv::CollectDeclaredBindings;
using spirv::CollectEmittedCodeFacts;
using spirv::DeclaredBinding;
using spirv::ParseModule;
using spirv::ParseState;
using spirv::BlockMember;
using spirv::CollectDevicePointerMembers;
using spirv::FindContainerStruct;
using spirv::FindMemberAtOffset;
using spirv::IsDevicePointerType;
using spirv::IsHandleType;
using spirv::StoredValueLocation;

namespace
{
    BindingComparison CompareBindings(std::span<const DeclaredBinding> declared,
                                      std::span<const ReflectedBinding*> reflected,
                                      DiagnosticSink& sink);
    std::vector<BindingMismatch> CompareDescriptorHeap(std::span<const DeclaredBinding> heap,
                                                       std::span<const ReflectedBinding*> reflected,
                                                       uint32_t heap_set,
                                                       manifest::DescriptorHeapLowering heap_lowering);
    // compares the offset of each stored value with the member of its container that starts there
    std::vector<BindingMismatch> CompareStoredValues(const ParseState& parse_state,
                                                     std::span<const ReflectedBinding*> reflected);
    // finds each device pointer that the code stores in a block and the manifest does not record
    std::vector<BindingMismatch> CompareDevicePointers(std::span<const StoredValueLocation> device_pointers,
                                                       std::span<const ReflectedBinding*> bound,
                                                       std::span<const ReflectedBinding*> stored);

    /** What one read of SPIR-V keeps for its comparisons. `State` owns the names that the declared bindings point to,
     * so an object of this type must never move. */
    struct SpvParsedCode final : ParsedEmittedCode
    {
        ParseState State;
        // sorted by group and binding, without the descriptor heap
        std::vector<DeclaredBinding> Declared;
        std::vector<DeclaredBinding> HeapBindings;
        std::vector<StoredValueLocation> DevicePointers;
    };

    void SplitDeclaredBindings(SpvParsedCode& parsed, std::optional<uint32_t> descriptor_heap_set);
}

SpvValidator::SpvValidator(std::optional<uint32_t> descriptor_heap_set, manifest::DescriptorHeapLowering heap_lowering)
    : context{ spvContextCreate(SPV_ENV_VULKAN_1_2) },
      descriptorHeapSet{ descriptor_heap_set },
      heapLowering{ heap_lowering }
{
}

SpvValidator::~SpvValidator()
{
    if (context != nullptr)
    {
        spvContextDestroy(context);
        context = nullptr;
    }
}

CookResult<std::unique_ptr<const ParsedEmittedCode>> SpvValidator::parseEmittedCode(std::span<const std::byte> source_code,
                                                                                     bool validate,
                                                                                     DiagnosticSink& sink) const
{
    auto parsed = std::make_unique<SpvParsedCode>();
    ParseState& state = parsed->State;
    const CookError parseError = ParseModule(context, source_code, validate, state, sink);
    if (parseError != CookError::Success)
    {
        return std::unexpected(parseError);
    }
    state.DescriptorHeapSet = descriptorHeapSet;

    if (validate)
    {
        SplitDeclaredBindings(*parsed, descriptorHeapSet);
        parsed->DevicePointers = CollectDevicePointerMembers(state);
    }

    CookResult<EmittedCodeFacts> facts = CollectEmittedCodeFacts(state, sink);
    if (!facts)
    {
        return std::unexpected(facts.error());
    }
    parsed->Facts = std::move(*facts);

    return std::unique_ptr<const ParsedEmittedCode>{ std::move(parsed) };
}

BindingComparison SpvValidator::compareEmittedCode(const ParsedEmittedCode& parsed,
                                                   std::span<const ReflectedBinding*> bound,
                                                   std::span<const ReflectedBinding*> stored,
                                                   DiagnosticSink& sink) const
{
    const auto& code = static_cast<const SpvParsedCode&>(parsed);

    // the descriptor heap is not in reflection, so its variables are compared with the heap lowering instead
    std::vector<BindingMismatch> heapMismatches;
    if (descriptorHeapSet.has_value())
    {
        heapMismatches = CompareDescriptorHeap(code.HeapBindings, bound, *descriptorHeapSet, heapLowering);
    }

    BindingComparison comparison = CompareBindings(code.Declared, bound, sink);
    comparison.Mismatches.append_range(std::move(heapMismatches));
    comparison.Mismatches.append_range(CompareStoredValues(code.State, stored));
    comparison.Mismatches.append_range(CompareDevicePointers(code.DevicePointers, bound, stored));
    comparison.Emitted = code.Facts;

    return comparison;
}

namespace
{

    /** SPIR-V states shape for images only, and access for storage buffers, storage images, and texel buffers only. */
    bool ShapeIsStated(BindingKind kind) noexcept
    {
        return (kind == BindingKind::Texture) || (kind == BindingKind::StorageTexture);
    }

    bool AccessIsStated(BindingKind kind) noexcept
    {
        return (kind == BindingKind::StorageBuffer) || (kind == BindingKind::StorageTexture) || (kind == BindingKind::TexelBuffer);
    }

    /** SPIR-V joins scopes with dots, and reflection with underscores (todo.md has the scope question). Placement
     * already matched, so the last segment is enough. */
    std::string_view LastNameSegment(std::string_view spirv_name) noexcept
    {
        const size_t lastDot = spirv_name.rfind('.');
        return (lastDot == std::string_view::npos) ? spirv_name : spirv_name.substr(lastDot + 1u);
    }

    /** Workaround for shader-slang/slang#13895: the direct SPIR-V emitter gives an array of write-only storage images no
     * NonReadable decoration, and a single image gets one. When SlangNonReadableCanaryTest fails, delete this function,
     * its call, `DeclaredBinding::Array`, the sink parameter of `CompareBindings`, and that test. */
    bool IsSlangNonReadableArrayFault(const DeclaredBinding& declared, const ReflectedBinding& reflected) noexcept
    {
        return declared.Kind == BindingKind::StorageTexture &&
               declared.Array &&
               declared.Access == ResourceAccess::ReadWrite &&
               reflected.Access == ResourceAccess::WriteOnly;
    }

    void CompareOneBinding(const DeclaredBinding& declared,
                           const ReflectedBinding& reflected,
                           BindingComparison& comparison,
                           DiagnosticSink& sink)
    {
        const auto record = [&declared, &comparison](BindingMismatchKind kind, std::string emitted, std::string reflected_value)
        {
            comparison.Mismatches.push_back(BindingMismatch{ .Kind = kind,
                                                             .Group = declared.Group,
                                                             .Binding = declared.Binding,
                                                             .Name = std::string{ declared.Name },
                                                             .Emitted = std::move(emitted),
                                                             .Reflected = std::move(reflected_value) });
        };

        if (!declared.Unsupported.empty())
        {
            record(BindingMismatchKind::Unsupported, std::string{ declared.Unsupported }, std::string{});
            return;
        }

        const std::string_view declaredName = StripSlangNameMangling(LastNameSegment(declared.Name));
        const std::string_view reflectedName = EmittedMemberName(reflected);
        if (declaredName != reflectedName)
        {
            record(BindingMismatchKind::Name, std::string{ declaredName }, std::string{ reflectedName });
        }

        if (declared.Kind != reflected.Kind)
        {
            record(BindingMismatchKind::Kind, std::string{ ToString(declared.Kind) }, std::string{ ToString(reflected.Kind) });
            return;
        }

        if (declared.ArrayCount != reflected.ArrayCount)
        {
            record(BindingMismatchKind::ArrayCount, std::to_string(declared.ArrayCount), std::to_string(reflected.ArrayCount));
        }

        if (ShapeIsStated(declared.Kind) && (declared.Shape != reflected.Shape))
        {
            record(BindingMismatchKind::Shape, std::string{ ToString(declared.Shape) }, std::string{ ToString(reflected.Shape) });
        }

        // reflection reports no format for a texture with no [format], and the code decides then
        if ((declared.Kind == BindingKind::StorageTexture) && (reflected.StorageFormat != TextureFormat::Invalid) &&
            (declared.StorageFormat != reflected.StorageFormat))
        {
            record(BindingMismatchKind::StorageFormat,
                   std::string{ magic_enum::enum_name(declared.StorageFormat) },
                   std::string{ magic_enum::enum_name(reflected.StorageFormat) });
        }

        if (IsSlangNonReadableArrayFault(declared, reflected))
        {
            ReportWarning(sink,
                          std::format("workaround for shader-slang/slang#13895: set {} binding {} {} is an array of write-only storage "
                                      "images with no NonReadable decoration, and reflection's WriteOnly is kept",
                                      declared.Group,
                                      declared.Binding,
                                      declared.Name));
        }
        else if (AccessIsStated(declared.Kind) && (declared.Access != reflected.Access))
        {
            record(BindingMismatchKind::Access,
                   std::string{ magic_enum::enum_name(declared.Access) },
                   std::string{ magic_enum::enum_name(reflected.Access) });
        }
    }

    bool MutableHeapBindingAllows(uint32_t binding, BindingKind kind) noexcept
    {
        switch (binding)
        {
        case manifest::k_MutableHeapSamplerBinding:
            return kind == BindingKind::Sampler;
        case manifest::k_MutableHeapCombinedImageSamplerBinding:
            return kind == BindingKind::CombinedTextureSampler;
        case manifest::k_MutableHeapResourceBinding:
            return kind == BindingKind::Texture || kind == BindingKind::StorageTexture || kind == BindingKind::TexelBuffer ||
                   kind == BindingKind::StorageBuffer || kind == BindingKind::UniformBuffer;
        default:
            return false;
        }
    }

    // each binding has one descriptor type, so two kinds at one binding fail here. The read and read-write views of a storage
    // buffer are one type, and a texel buffer is one kind for both of its types
    bool TypedHeapBindingAllows(uint32_t binding, BindingKind kind) noexcept
    {
        switch (binding)
        {
        case manifest::k_TypedHeapSamplerBinding:
            return kind == BindingKind::Sampler;
        case manifest::k_TypedHeapCombinedImageSamplerBinding:
            return kind == BindingKind::CombinedTextureSampler;
        case manifest::k_TypedHeapSampledImageBinding:
            return kind == BindingKind::Texture;
        case manifest::k_TypedHeapStorageImageBinding:
            return kind == BindingKind::StorageTexture;
        case manifest::k_TypedHeapUniformTexelBufferBinding:
        case manifest::k_TypedHeapStorageTexelBufferBinding:
            return kind == BindingKind::TexelBuffer;
        case manifest::k_TypedHeapUniformBufferBinding:
            return kind == BindingKind::UniformBuffer;
        case manifest::k_TypedHeapStorageBufferBinding:
            return kind == BindingKind::StorageBuffer;
        default:
            return false;
        }
    }

    bool HeapBindingAllows(manifest::DescriptorHeapLowering heap_lowering, uint32_t binding, BindingKind kind) noexcept
    {
        return heap_lowering == manifest::DescriptorHeapLowering::PerDescriptorType ? TypedHeapBindingAllows(binding, kind)
                                                                                     : MutableHeapBindingAllows(binding, kind);
    }

    std::string_view HeapLoweringName(manifest::DescriptorHeapLowering heap_lowering) noexcept
    {
        return heap_lowering == manifest::DescriptorHeapLowering::PerDescriptorType ? "per-descriptor-type" : "mutable descriptor";
    }

    std::vector<BindingMismatch> CompareStoredValues(const ParseState& parse_state,
                                                     std::span<const ReflectedBinding*> reflected)
    {
        std::vector<BindingMismatch> mismatches;
        for (const ReflectedBinding* binding : reflected)
        {
            const StoredValuePlacement* stored = GetStoredValuePlacement(binding->Placement);
            if (stored == nullptr)
            {
                continue;
            }

            // a container the code removed takes its values out of the visibility, which is no mismatch
            const StoredValueLocation container{ .Container = stored->Container,
                                                 .Group = stored->Block.Group,
                                                 .Binding = stored->Block.Binding };
            const uint32_t structType = FindContainerStruct(parse_state, container);
            if (structType == 0u)
            {
                continue;
            }

            std::string reason;
            
            const std::optional<BlockMember> member = FindMemberAtOffset(parse_state, structType, stored->ByteOffset);

            // after finding member, we need to check if:
            // 1. A member exists at the specified byte offset within the container struct
            // 2. The member's name matches the expected reflected binding name
            // 3. The member's type matches the expected kind (handle or device pointer)
            // any of these not being true indicates something is amiss, and that we can't use the shader bc CPU/GPU would disagree on the layout of the data
            const bool typeMatches = member.has_value() && (stored->Kind == PlacementKind::Handle
                                                                ? IsHandleType(parse_state, member->TypeId)
                                                                : IsDevicePointerType(parse_state, member->TypeId));
            if (!member)
            {
                reason = std::format("no member of the container starts at byte {}", stored->ByteOffset);
            }
            else if (member->Name != EmittedMemberName(*binding))
            {
                reason = std::format("the member at byte {} is named '{}'", stored->ByteOffset, member->Name);
            }
            else if (!typeMatches)
            {
                reason = std::format("the member at byte {} is not a {}",
                                     stored->ByteOffset,
                                     stored->Kind == PlacementKind::Handle ? "uint2 handle" : "PhysicalStorageBuffer pointer");
            }
            else if (stored->Kind == PlacementKind::Pointer)
            {
                // reflection ignores the data layout of a `Ptr` (shader-slang/slang#13188), so this is the second opinion.
                // A pointer that the code never indexes has no stride
                const uint32_t codeStride = parse_state.Ids[member->TypeId].ArrayStride;
                if (codeStride != 0u && codeStride != binding->ElementStride)
                {
                    reason = std::format("the code strides the pointer at byte {} by {} bytes, and the cook computed {}",
                                         stored->ByteOffset,
                                         codeStride,
                                         binding->ElementStride);
                }
            }

            if (!reason.empty())
            {
                mismatches.push_back(BindingMismatch{ .Kind = BindingMismatchKind::StoredValue,
                                                      .Group = stored->Block.Group,
                                                      .Binding = stored->Block.Binding,
                                                      .Name = binding->Name,
                                                      .Emitted = std::move(reason) });
            }
        }

        return mismatches;
    }

    bool UniformMemberCovers(const ReflectedUniformMember& member, uint32_t byte_offset) noexcept
    {
        const uint64_t extent = uint64_t{ member.Data.Size } * std::max(member.Data.ArrayCount, 1u);
        return member.Data.Offset <= byte_offset && byte_offset < uint64_t{ member.Data.Offset } + std::max<uint64_t>(extent, 1u);
    }

    bool PointerIsRecorded(const StoredValueLocation& pointer,
                           std::span<const ReflectedBinding*> bound,
                           std::span<const ReflectedBinding*> stored)
    {
        const bool isStored = std::ranges::any_of(stored, [&pointer](const ReflectedBinding* binding)
        {
            const StoredValuePlacement* placement = GetStoredValuePlacement(binding->Placement);
            return placement != nullptr && placement->Container == pointer.Container &&
                   placement->ByteOffset == pointer.ByteOffset &&
                   (pointer.Container == StoredValueContainer::PushConstants ||
                    (placement->Block.Group == pointer.Group && placement->Block.Binding == pointer.Binding));
        });
        if (isStored)
        {
            return true;
        }

        // an author's own `Ptr` is ordinary data, which the manifest records as a member of the uniform buffer
        return pointer.Container == StoredValueContainer::UniformBuffer &&
               std::ranges::any_of(bound, [&pointer](const ReflectedBinding* binding)
        {
            const BoundPlacement* placement = GetBoundPlacement(binding->Placement);
            return placement != nullptr && placement->Group == pointer.Group && placement->Binding == pointer.Binding &&
                   std::ranges::any_of(binding->UniformMembers, [&pointer](const ReflectedUniformMember& member)
            {
                return UniformMemberCovers(member, pointer.ByteOffset);
            });
        });
    }

    std::vector<BindingMismatch> CompareDevicePointers(std::span<const StoredValueLocation> device_pointers,
                                                       std::span<const ReflectedBinding*> bound,
                                                       std::span<const ReflectedBinding*> stored)
    {
        std::vector<BindingMismatch> mismatches;
        for (const StoredValueLocation& pointer : device_pointers)
        {
            if (PointerIsRecorded(pointer, bound, stored))
            {
                continue;
            }

            mismatches.push_back(BindingMismatch{ .Kind = BindingMismatchKind::StoredValue,
                                                  .Group = pointer.Group,
                                                  .Binding = pointer.Binding,
                                                  .Name = {},
                                                  .Emitted = std::format("the code stores a pointer at offset {}, and the manifest records nothing there",
                                                                         pointer.ByteOffset) });
        }

        return mismatches;
    }

    void SplitDeclaredBindings(SpvParsedCode& parsed, std::optional<uint32_t> descriptor_heap_set)
    {
        std::vector<DeclaredBinding> declared = CollectDeclaredBindings(parsed.State);
        std::ranges::sort(declared, {}, [](const DeclaredBinding& binding)
        {
            return std::make_tuple(binding.Group, binding.Binding);
        });

        if (descriptor_heap_set.has_value())
        {
            // `remove_if` leaves unspecified values in its tail, so the heap variables need a partition
            const auto heapRange = std::ranges::stable_partition(declared,
                                                                 [descriptor_heap_set](const DeclaredBinding& binding)
                                                                 { return binding.Group != *descriptor_heap_set; });
            parsed.HeapBindings.assign(heapRange.begin(), heapRange.end());
            declared.erase(heapRange.begin(), heapRange.end());
        }

        parsed.Declared = std::move(declared);
    }

    std::vector<BindingMismatch> CompareDescriptorHeap(std::span<const DeclaredBinding> heap,
                                                       std::span<const ReflectedBinding*> reflected,
                                                       uint32_t heap_set,
                                                       manifest::DescriptorHeapLowering heap_lowering)
    {
        std::vector<BindingMismatch> mismatches;
        for (const DeclaredBinding& variable : heap)
        {
            std::string reason;
            if (!variable.Array || variable.ArrayCount != 0u)
            {
                reason = "a variable in the descriptor heap set that is not an unbounded array";
            }
            else if (!HeapBindingAllows(heap_lowering, variable.Binding, variable.Kind))
            {
                reason = std::format("a heap of {} at a binding that the {} lowering gives to other kinds",
                                     ToString(variable.Kind),
                                     HeapLoweringName(heap_lowering));
            }

            if (!reason.empty())
            {
                mismatches.push_back(BindingMismatch{ .Kind = BindingMismatchKind::DescriptorHeap,
                                                      .Group = variable.Group,
                                                      .Binding = variable.Binding,
                                                      .Name = std::string{ variable.Name },
                                                      .Emitted = std::move(reason),
                                                      .Reflected = {} });
            }
        }

        for (const ReflectedBinding* binding : reflected)
        {
            if (GroupOf(*binding) == heap_set)
            {
                mismatches.push_back(BindingMismatch{ .Kind = BindingMismatchKind::DescriptorHeap,
                                                      .Group = GroupOf(*binding),
                                                      .Binding = BindingOf(*binding),
                                                      .Name = binding->Name,
                                                      .Emitted = "reflection places a resource in the descriptor heap set",
                                                      .Reflected = {} });
            }
        }

        return mismatches;
    }

    void ReportDeclaredOnly(BindingComparison& comparison, const DeclaredBinding& declared)
    {
        comparison.Mismatches.push_back(BindingMismatch{ .Kind = BindingMismatchKind::EmittedOnly,
                                                         .Group = declared.Group,
                                                         .Binding = declared.Binding,
                                                         .Name = std::string{ declared.Name },
                                                         .Emitted = {},
                                                         .Reflected = {} });
    }

    void ReportReflectedOnly(BindingComparison& comparison, const ReflectedBinding& reflected)
    {
        comparison.Mismatches.push_back(BindingMismatch{ .Kind = BindingMismatchKind::ReflectedOnly,
                                                         .Group = GroupOf(reflected),
                                                         .Binding = BindingOf(reflected),
                                                         .Name = reflected.Name,
                                                         .Emitted = {},
                                                         .Reflected = {} });
    }

    BindingComparison CompareBindings(std::span<const DeclaredBinding> declared,
                                      std::span<const ReflectedBinding*> reflected,
                                      DiagnosticSink& sink)
    {
        BindingComparison comparison;
        auto iterDeclared = declared.begin();
        auto iterReflected = reflected.begin();

        while ((iterDeclared != declared.end()) && (iterReflected != reflected.end()))
        {
            const DeclaredBinding& declaredBinding = *iterDeclared;
            const ReflectedBinding& reflectedBinding = **iterReflected;
            const auto declaredTuple = std::make_tuple(declaredBinding.Group, declaredBinding.Binding);
            const auto reflectedTuple = std::make_tuple(GroupOf(reflectedBinding), BindingOf(reflectedBinding));

            if (declaredTuple == reflectedTuple)
            {
                CompareOneBinding(declaredBinding, reflectedBinding, comparison, sink);
                ++iterDeclared;
                ++iterReflected;
            }
            else if (declaredTuple < reflectedTuple)
            {
                ReportDeclaredOnly(comparison, declaredBinding);
                ++iterDeclared;
            }
            else
            {
                ReportReflectedOnly(comparison, reflectedBinding);
                ++iterReflected;
            }
        }

        for (; iterDeclared != declared.end(); ++iterDeclared)
        {
            ReportDeclaredOnly(comparison, *iterDeclared);
        }

        for (; iterReflected != reflected.end(); ++iterReflected)
        {
            ReportReflectedOnly(comparison, **iterReflected);
        }

        return comparison;
    }
}

}
