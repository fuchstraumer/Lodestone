#include "CookerErrors.hpp"
#include "Diagnostics.hpp"
#include "model/ShaderDataSchema.hpp"
#include "ShaderLibraryTypes.hpp"
#include "target/TargetProfile.hpp"
#include "TestHarness.hpp"
#include "target/WgslValidator.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

// `MainCS` uses every resource: Tint reports only used bindings.

using lodestone::BindingComparison;
using lodestone::BindingMismatch;
using lodestone::BindingMismatchKind;
using lodestone::BindingKind;
using lodestone::CookResult;
using lodestone::EmittedCodeFacts;
using lodestone::ReflectedBinding;
using lodestone::ResourceAccess;
using lodestone::ResourceShape;
using lodestone::SamplerTexturePlacement;
using lodestone::TargetProfile;
using lodestone::TextureFormat;
using lodestone::WgslValidator;

namespace
{

// Written the way Slang emits it, mangled suffixes included. `MainCS` reads or writes every
// resource, so Tint's inspector reports all eight in the used set.
constexpr std::string_view k_Wgsl = R"(
struct IfftParams_Std140_0 {
    count_0 : u32,
};

@group(0) @binding(0) var<uniform> IfftParams_0 : IfftParams_Std140_0;

@group(0) @binding(1) var<storage, read> InputSpectrum_0 : array<vec4<f32>>;

@group(0) @binding(2) var<storage, read_write> OutputSpectrum_0 : array<vec4<f32>>;

@group(1) @binding(0) var HeightTexture_0 : texture_2d<f32>;

@group(1) @binding(1) var LinearSampler_0 : sampler;

@group(2) @binding(0) var<storage> DefaultAccess_0 : array<u32>;

@group(2) @binding(1) var ShadowedTexture_0 : texture_depth_2d_array;
@group(3) @binding(2) var ShadowSampler_0 : sampler_comparison;

@compute @workgroup_size(64, 1, 1)
fn MainCS(@builtin(global_invocation_id) id : vec3<u32>)
{
    let idx = id.x;
    let uv = vec2<f32>(f32(idx), 0.0);
    let params = f32(IfftParams_0.count_0);
    let inSample = InputSpectrum_0[idx];
    let height = textureSampleLevel(HeightTexture_0, LinearSampler_0, uv, 0.0);
    let shadow = textureSampleCompareLevel(ShadowedTexture_0, ShadowSampler_0, uv, 0i, 0.5);
    let raw = f32(DefaultAccess_0[idx]);
    OutputSpectrum_0[idx] = inSample + vec4<f32>(params + height.x + shadow + raw, 0.0, 0.0, 0.0);
}
)";

// One storage texture, so that the format has a row of its own. WGSL spells the format of every storage texture.
constexpr std::string_view k_WgslStorageTexture = R"(
@group(0) @binding(0) var OutVolume_0 : texture_storage_3d<r32float, read_write>;

@compute @workgroup_size(4, 4, 4)
fn MainCS(@builtin(global_invocation_id) id : vec3<u32>)
{
    textureStore(OutVolume_0, id, vec4<f32>(1.0, 0.0, 0.0, 0.0));
}
)";

ReflectedBinding MakeReflected(std::string_view name,
                               uint32_t group,
                               uint32_t binding,
                               BindingKind kind,
                               ResourceShape shape,
                               ResourceAccess access)
{
    ReflectedBinding reflected;
    reflected.Name = std::string{ name };
    reflected.Placement = lodestone::BoundPlacement{ .Group = group, .Binding = binding };
    reflected.Kind = kind;
    reflected.Shape = shape;
    reflected.Access = access;
    return reflected;
}

ResourceShape MakeTextureShape(ResourceShape baseShape, bool isArray, bool isShadow)
{
    if (isArray)
    {
        baseShape |= ResourceShape::ArrayFlag;
    }

    if (isShadow)
    {
        baseShape |= ResourceShape::ShadowFlag;
    }

    return baseShape;
}

ResourceShape MakeBufferShape(bool is_structured)
{
    return is_structured ? ResourceShape::StructuredBuffer : ResourceShape::ByteAddressBuffer;
}

// the workgroup variables of SpvValidatorTest's k_WorkgroupCs, also 144 bytes
constexpr std::string_view k_WgslWorkgroup = R"(
enable f16;

struct S
{
    a : f32,
    b : vec3<f32>,
}

var<workgroup> g_vec3 : array<vec3<f32>, 4>;
var<workgroup> g_struct : S;
var<workgroup> g_floats : array<f32, 3>;
var<workgroup> g_half : array<vec4<f16>, 3>;

@compute @workgroup_size(64)
fn MainCS(@builtin(local_invocation_index) index : u32)
{
    g_vec3[index % 4u] = vec3<f32>(1.0);
    g_struct.a = 1.0;
    g_floats[index % 3u] = 1.0;
    g_half[index % 3u] = vec4<f16>(1.0h);
}
)";

std::vector<ReflectedBinding> MakeAgreeingReflection()
{
    std::vector<ReflectedBinding> reflected;
    reflected.push_back(MakeReflected("IfftParams", 0u, 0u, BindingKind::UniformBuffer,
                                      ResourceShape::Invalid, ResourceAccess::ReadOnly));
    // A float4 storage array is a raw buffer, not a structured one. The distinction does not reach
    // the WGSL kind either way; see the orthogonality section below.
    reflected.push_back(MakeReflected("InputSpectrum", 0u, 1u, BindingKind::StorageBuffer,
                                      MakeBufferShape(false), ResourceAccess::ReadOnly));
    reflected.push_back(MakeReflected("OutputSpectrum", 0u, 2u, BindingKind::StorageBuffer,
                                      MakeBufferShape(false), ResourceAccess::ReadWrite));
    reflected.push_back(MakeReflected("HeightTexture", 1u, 0u, BindingKind::Texture,
                                      MakeTextureShape(ResourceShape::Texture2D, false, false),
                                      ResourceAccess::ReadOnly));
    reflected.push_back(MakeReflected("LinearSampler", 1u, 1u, BindingKind::Sampler,
                                      ResourceShape::Invalid, ResourceAccess::ReadOnly));
    reflected.push_back(MakeReflected("DefaultAccess", 2u, 0u, BindingKind::StorageBuffer,
                                      MakeBufferShape(false), ResourceAccess::ReadOnly));
    // A depth texture: base shape plus the shadow and array flags. The shadow flag is what makes
    // the reflected kind resolve to Tint's `kDepthTexture`.
    reflected.push_back(MakeReflected("ShadowedTexture", 2u, 1u, BindingKind::Texture,
                                      MakeTextureShape(ResourceShape::Texture2D, true, true),
                                      ResourceAccess::ReadOnly));
    ReflectedBinding shadowSampler = MakeReflected("ShadowSampler", 3u, 2u, BindingKind::Sampler,
                                                   ResourceShape::Invalid, ResourceAccess::ReadOnly);
    // A comparison sampler is a reflection fact the CPU consumes. Tint's inspector reports every
    // sampler as `kSampler`, comparison or not, so the validator cannot and does not cross-check it.
    shadowSampler.IsComparisonSampler = true;
    reflected.push_back(shadowSampler);
    return reflected;
}

std::vector<const ReflectedBinding*> PointersTo(const std::vector<ReflectedBinding>& reflected)
{
    std::vector<const ReflectedBinding*> pointers;
    pointers.reserve(reflected.size());
    for (const ReflectedBinding& binding : reflected)
    {
        pointers.push_back(&binding);
    }

    return pointers;
}

/** The kind of each mismatch, in order, or nothing when the comparison did not run. */
std::vector<BindingMismatchKind> KindsOf(const CookResult<BindingComparison>& comparison)
{
    std::vector<BindingMismatchKind> kinds;
    if (comparison.has_value())
    {
        for (const BindingMismatch& mismatch : comparison->Mismatches)
        {
            kinds.push_back(mismatch.Kind);
        }
    }
    return kinds;
}

} // namespace

int main()
{
    lodestone::tests::TestRunner runner{ "WgslValidatorTests" };

    const WgslValidator validator;
    lodestone::StderrDiagnosticSink sink;

    runner.BeginSection("agreeing reflection passes the cross-check");
    const std::vector<ReflectedBinding> agreeing = MakeAgreeingReflection();
    std::vector<const ReflectedBinding*> agreeingPointers = PointersTo(agreeing);
    const CookResult<BindingComparison> match = validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), agreeingPointers, sink);
    runner.CheckOk(match, "valid WGSL and agreeing reflection produce a result, not an error");
    runner.Check(match.has_value() && match->Matches(), "reflection that agrees with the emitted text passes");
    runner.Check(match.has_value() && match->Mismatches.empty(), "a passing comparison records nothing");

    runner.BeginSection("the sampler and texture pairs come from Tint");
    const std::vector<SamplerTexturePlacement> expectedPairs
    {
        SamplerTexturePlacement{ .TextureGroup = 1u, .TextureBinding = 0u, .SamplerGroup = 1u, .SamplerBinding = 1u },
        SamplerTexturePlacement{ .TextureGroup = 2u, .TextureBinding = 1u, .SamplerGroup = 3u, .SamplerBinding = 2u },
    };
    auto sortedPairs = [](std::vector<SamplerTexturePlacement> pairs)
    {
        std::ranges::sort(pairs, {}, [](const SamplerTexturePlacement& pair) {
            return std::tie(pair.TextureGroup, pair.TextureBinding, pair.SamplerGroup, pair.SamplerBinding);
        });
        return pairs;
    };
    if (runner.CheckOk(match,
                       "the validate path reads each texture with the sampler it is sampled with, a comparison sampler too"))
    {
        runner.CheckEqual(sortedPairs(match->Emitted.SamplerTexturePairs), expectedPairs,
                          "the validate path reads each texture with the sampler it is sampled with, a comparison sampler too");
    }
    const CookResult<EmittedCodeFacts> readFacts =
        validator.ReadEmittedCodeFacts(std::as_bytes(std::span{ k_Wgsl }), sink);
    if (runner.CheckOk(readFacts, "the read path gives the same pairs, and compares nothing"))
    {
        runner.CheckEqual(sortedPairs(readFacts->SamplerTexturePairs), expectedPairs,
                          "the read path gives the same pairs, and compares nothing");
    }

    runner.BeginSection("the capability names and the workgroup memory come from Tint");
    runner.Check(readFacts.has_value() && readFacts->CapabilityNames.empty() && readFacts->WorkgroupMemoryBytes == 0u,
                 "WGSL with no enable directive and no workgroup variable needs nothing");
    runner.Check(match.has_value() && match->Emitted.CapabilityNames.empty(),
                 "the validate path reads the same names as the read path");
    const CookResult<EmittedCodeFacts> workgroupFacts =
        validator.ReadEmittedCodeFacts(std::as_bytes(std::span{ k_WgslWorkgroup }), sink);
    runner.CheckOk(workgroupFacts, "the read path reads the workgroup WGSL");
    if (runner.CheckOk(workgroupFacts, "each enable directive reads back as a name"))
    {
        runner.CheckEqual(workgroupFacts->CapabilityNames, std::vector<std::string>{ "f16" },
                          "each enable directive reads back as a name");
    }
    if (runner.CheckOk(workgroupFacts,
                       "the workgroup memory is Dawn's sum, and equals the SPIR-V reader's sum for the same variables"))
    {
        runner.CheckEqual(workgroupFacts->WorkgroupMemoryBytes, 144u,
                          "the workgroup memory is Dawn's sum, and equals the SPIR-V reader's sum for the same variables");
    }

    runner.BeginSection("the workgroup size is the workgroup_size of the compute entry point");
    const auto sizeOf = [&](std::string_view text) -> std::array<uint32_t, 3u>
    {
        const CookResult<EmittedCodeFacts> facts = validator.ReadEmittedCodeFacts(std::as_bytes(std::span{ text }), sink);
        if (!facts.has_value() || !facts->Workgroup.has_value())
        {
            return {};
        }

        return { facts->Workgroup->X, facts->Workgroup->Y, facts->Workgroup->Z };
    };
    runner.CheckEqual(sizeOf(k_Wgsl), (std::array<uint32_t, 3u>{ 64u, 1u, 1u }), "workgroup_size(64, 1, 1)");
    runner.CheckEqual(sizeOf(k_WgslStorageTexture), (std::array<uint32_t, 3u>{ 4u, 4u, 4u }), "workgroup_size(4, 4, 4)");
    runner.CheckEqual(sizeOf(k_WgslWorkgroup), (std::array<uint32_t, 3u>{ 64u, 1u, 1u }), "a size with one dimension has 1 for the rest");
    runner.Check(match.has_value() && match->Emitted.Workgroup.has_value() && match->Emitted.Workgroup->X == 64u,
                 "the validate path reads the same size as the read path");

    runner.BeginSection("a kind mismatch fails the cross-check");
    // A uniform block that reflection calls a storage buffer still emits valid WGSL. WebGPU rejects
    // the bind group layout at run time, so this cross-check is the only place the error is findable.
    std::vector<ReflectedBinding> wrongKind = MakeAgreeingReflection();
    wrongKind[0].Kind = BindingKind::StorageBuffer;
    std::vector<const ReflectedBinding*> wrongKindPointers = PointersTo(wrongKind);
    const CookResult<BindingComparison> kindMismatch =
        validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), wrongKindPointers, sink);
    runner.Check(kindMismatch.has_value() && !kindMismatch->Matches(),
                 "a uniform declared as a storage buffer fails");
    runner.CheckEqual(KindsOf(kindMismatch), std::vector{ BindingMismatchKind::Kind },
                 "a failing comparison names the field that disagreed");

    runner.BeginSection("an access mismatch fails the cross-check");
    // `OutputSpectrum` is `read_write` in the WGSL, so reflection calling it read-only makes the
    // reflected kind resolve to `kReadOnlyStorageBuffer` against Tint's `kStorageBuffer`.
    std::vector<ReflectedBinding> wrongAccess = MakeAgreeingReflection();
    wrongAccess[2].Access = ResourceAccess::ReadOnly;
    std::vector<const ReflectedBinding*> wrongAccessPointers = PointersTo(wrongAccess);
    const CookResult<BindingComparison> accessMismatch =
        validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), wrongAccessPointers, sink);
    runner.Check(accessMismatch.has_value() && !accessMismatch->Matches(),
                 "a read-write storage buffer reflected as read-only fails");
    runner.CheckEqual(KindsOf(accessMismatch), std::vector{ BindingMismatchKind::Kind }, "the record names the field that differs");

    runner.BeginSection("a reflected kind with no WGSL form is a kind mismatch");
    // WGSL has no combined texture sampler, so the expected Tint type does not exist. The record must still print.
    std::vector<ReflectedBinding> noWgslForm = MakeAgreeingReflection();
    noWgslForm[0].Kind = BindingKind::CombinedTextureSampler;
    std::vector<const ReflectedBinding*> noWgslFormPointers = PointersTo(noWgslForm);
    const CookResult<BindingComparison> noFormMismatch =
        validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), noWgslFormPointers, sink);
    runner.CheckEqual(KindsOf(noFormMismatch), std::vector{ BindingMismatchKind::Kind },
                      "a combined texture sampler against a WGSL uniform fails as a kind mismatch");
    if (noFormMismatch.has_value() && !noFormMismatch->Mismatches.empty())
    {
        runner.Check(noFormMismatch->Mismatches.front().Reflected.contains("(no WGSL form)"),
                     "the record says that the reflected kind has no WGSL form");
    }

    runner.BeginSection("the shadow flag distinguishes a depth texture");
    // `ShadowedTexture` is a `texture_depth_2d_array`. Dropping the shadow flag makes the reflected
    // kind resolve to a plain sampled texture, which disagrees with Tint's `kDepthTexture`.
    std::vector<ReflectedBinding> notDepth = MakeAgreeingReflection();
    notDepth[6].Shape = MakeTextureShape(ResourceShape::Texture2D, true, false);
    std::vector<const ReflectedBinding*> notDepthPointers = PointersTo(notDepth);
    const CookResult<BindingComparison> depthMismatch =
        validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), notDepthPointers, sink);
    runner.Check(depthMismatch.has_value() && !depthMismatch->Matches(),
                 "a depth texture reflected without the shadow flag fails");
    runner.CheckEqual(KindsOf(depthMismatch), std::vector{ BindingMismatchKind::Kind }, "the record names the field that differs");

    runner.BeginSection("storage-buffer shape is orthogonal to the wgsl kind");
    // WGSL has no structured/raw distinction, so the shape does not change the kind
    std::vector<ReflectedBinding> structured = MakeAgreeingReflection();
    structured[1].Shape = MakeBufferShape(true);
    std::vector<const ReflectedBinding*> structuredPointers = PointersTo(structured);
    const CookResult<BindingComparison> structuredResult =
        validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), structuredPointers, sink);
    runner.Check(structuredResult.has_value() && structuredResult->Matches(),
                 "a storage buffer reflected as structured still matches, because the shape is not a wgsl kind");

    runner.BeginSection("the storage texture format is compared");
    // Slang 77e59ba7c reflects `RWTexture3D<float>` with no `[format]` as Invalid while the WGSL says r32float. The code
    // decides then, and the facts state the format. Each row changes only the reflected format.
    const auto validateStorageFormat = [&](TextureFormat format)
    {
        std::vector<ReflectedBinding> storage{ MakeReflected("OutVolume", 0u, 0u, BindingKind::StorageTexture,
                                                             ResourceShape::Texture3D, ResourceAccess::ReadWrite) };
        storage[0].StorageFormat = format;
        std::vector<const ReflectedBinding*> storagePointers = PointersTo(storage);
        return validator.ValidateEntryPoint(std::as_bytes(std::span{ k_WgslStorageTexture }), storagePointers, sink);
    };
    const CookResult<BindingComparison> formatMatch = validateStorageFormat(TextureFormat::R32Float);
    runner.Check(formatMatch.has_value() && formatMatch->Matches(), "a storage texture with the format of the wgsl matches");
    const CookResult<BindingComparison> formatInvalid = validateStorageFormat(TextureFormat::Invalid);
    runner.Check(formatInvalid.has_value() && formatInvalid->Matches(),
                 "a storage texture that reflection reads with no format matches, because the code decides");
    runner.Check(formatInvalid.has_value() && formatInvalid->Emitted.StorageFormats.size() == 1u &&
                     formatInvalid->Emitted.StorageFormats[0].Format == TextureFormat::R32Float,
                 "the facts state the format of the code for that texture");
    const CookResult<BindingComparison> formatOther = validateStorageFormat(TextureFormat::RGBA32Float);
    runner.Check(formatOther.has_value() && !formatOther->Matches(),
                 "a storage texture that reflection reads with another format fails");
    runner.CheckEqual(KindsOf(formatOther), std::vector{ BindingMismatchKind::StorageFormat }, "the record names the field that differs");

    runner.BeginSection("a name mismatch fails the cross-check");
    std::vector<ReflectedBinding> wrongName = MakeAgreeingReflection();
    wrongName[1].Name = "SomeOtherBuffer";
    std::vector<const ReflectedBinding*> wrongNamePointers = PointersTo(wrongName);
    const CookResult<BindingComparison> nameMismatch =
        validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), wrongNamePointers, sink);
    runner.Check(nameMismatch.has_value() && !nameMismatch->Matches(),
                 "a binding whose name disagrees fails");
    runner.CheckEqual(KindsOf(nameMismatch), std::vector{ BindingMismatchKind::Name }, "the record names the field that differs");

    runner.BeginSection("a binding that only one side knows fails the cross-check");
    std::vector<ReflectedBinding> missing = MakeAgreeingReflection();
    missing.pop_back();
    std::vector<const ReflectedBinding*> missingPointers = PointersTo(missing);
    const CookResult<BindingComparison> missingBinding =
        validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), missingPointers, sink);
    runner.Check(missingBinding.has_value() && !missingBinding->Matches(),
                 "a wgsl declaration with no reflection record fails");
    runner.CheckEqual(KindsOf(missingBinding), std::vector{ BindingMismatchKind::EmittedOnly }, "the record names the field that differs");

    std::vector<ReflectedBinding> extra = MakeAgreeingReflection();
    extra.push_back(MakeReflected("GhostBuffer", 4u, 0u, BindingKind::StorageBuffer,
                                  MakeBufferShape(false), ResourceAccess::ReadOnly));
    std::vector<const ReflectedBinding*> extraPointers = PointersTo(extra);
    const CookResult<BindingComparison> extraBinding =
        validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), extraPointers, sink);
    runner.Check(extraBinding.has_value() && !extraBinding->Matches(),
                 "a reflection record the wgsl never declares fails");
    runner.CheckEqual(KindsOf(extraBinding), std::vector{ BindingMismatchKind::ReflectedOnly }, "the record names the field that differs");

    runner.BeginSection("invalid wgsl is a parse error, not a mismatch");
    // A parse failure is a different outcome from a mismatch: the validator returns an error, not a
    // `BindingComparison`. The sink prints the Tint diagnostics on purpose.
    constexpr std::string_view k_Broken = "this is not valid wgsl @group";
    const CookResult<BindingComparison> broken = validator.ValidateEntryPoint(std::as_bytes(std::span{ k_Broken }), agreeingPointers, sink);
    runner.Check(!broken.has_value(), "source Tint cannot parse produces an error");
    runner.CheckError(broken, lodestone::CookError::TargetValidationEntryPointParseFailed,
                      "the error names the parse failure");

    runner.BeginSection("the target profile supplies a working validator");
    const CookResult<TargetProfile> wgslProfile = lodestone::FindTargetProfile("wgsl");
    runner.CheckOk(wgslProfile, "the build has a wgsl profile");
    if (runner.CheckOk(wgslProfile, "wgsl places a resource by group and binding"))
    {
        runner.CheckEqual(lodestone::SingleForm(wgslProfile->Forms), lodestone::AccessModel::Bound,
                          "wgsl places a resource by group and binding");
    }
    runner.Check(wgslProfile.has_value() && wgslProfile->Validator != nullptr,
                 "wgsl can read its own output, so it supplies a validator");
    runner.Check(!lodestone::FindTargetProfile("hlsl"),
                 "a target this build does not have resolves to nothing");

    if (wgslProfile.has_value() && wgslProfile->Validator != nullptr)
    {
        const CookResult<BindingComparison> throughProfile =
            wgslProfile->Validator->ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), agreeingPointers, sink);
        runner.Check(throughProfile.has_value() && match.has_value() &&
                         throughProfile->Matches() == match->Matches(),
                     "the profile validator agrees with a direct one on output that matches");

        const CookResult<BindingComparison> mismatchThroughProfile =
            wgslProfile->Validator->ValidateEntryPoint(std::as_bytes(std::span{ k_Wgsl }), extraPointers, sink);
        runner.Check(mismatchThroughProfile.has_value() && extraBinding.has_value() &&
                         mismatchThroughProfile->Matches() == extraBinding->Matches() &&
                         mismatchThroughProfile->Mismatches == extraBinding->Mismatches,
                     "the profile validator agrees with a direct one on output that does not, report included");
    }

    return runner.Report();
}
