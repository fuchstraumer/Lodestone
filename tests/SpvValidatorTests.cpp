#include "CookerErrors.hpp"
#include "Diagnostics.hpp"
#include "model/ShaderDataSchema.hpp"
#include "ShaderLibraryTypes.hpp"
#include "target/SpvValidator.hpp"
#include "target/TargetProfile.hpp"
#include "TestHarness.hpp"

#include "spirv-tools/libspirv.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Slang's own output for `ShadeCS` in EntryPointParams.slang, as assembly. Each row changes one fact.

using lodestone::BindingComparison;
using lodestone::BindingMismatchKind;
using lodestone::BindingKind;
using lodestone::CookError;
using lodestone::CookResult;
using lodestone::EmittedCodeFacts;
using lodestone::ReflectedBinding;
using lodestone::ResourceAccess;
using lodestone::ResourceShape;
using lodestone::SamplerTexturePlacement;
using lodestone::SpvValidator;
using lodestone::TextureFormat;

namespace
{

// The interface list contains a builtin (gl_GlobalInvocationID), which has no DescriptorSet. The validator must
// skip it, not read it as set 0 binding 0.
constexpr std::string_view k_ShadeCs = R"(
               OpCapability Shader
               OpExtension "SPV_KHR_storage_buffer_storage_class"
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %ShadeCS "main" %Output %entryPointParams_albedoMap %entryPointParams_albedoSampler %gl_GlobalInvocationID
               OpExecutionMode %ShadeCS LocalSize 64 1 1
               OpSource Slang 1
               OpName %uv "uv"
               OpName %RWStructuredBuffer "RWStructuredBuffer"
               OpMemberName %RWStructuredBuffer 0 "__member0"
               OpName %Output "Output"
               OpName %entryPointParams_albedoMap "entryPointParams.albedoMap"
               OpName %entryPointParams_albedoSampler "entryPointParams.albedoSampler"
               OpName %__sampled "__sampled"
               OpName %ShadeCS "ShadeCS"
               OpDecorate %gl_GlobalInvocationID BuiltIn GlobalInvocationId
               OpDecorate %_ptr_StorageBuffer_v4float ArrayStride 16
               OpDecorate %_runtimearr_v4float ArrayStride 16
               OpDecorate %RWStructuredBuffer Block
               OpMemberDecorate %RWStructuredBuffer 0 Offset 0
               OpDecorate %Output Binding 0
               OpDecorate %Output DescriptorSet 0
               OpDecorate %entryPointParams_albedoMap Binding 1
               OpDecorate %entryPointParams_albedoMap DescriptorSet 0
               OpDecorate %entryPointParams_albedoSampler Binding 2
               OpDecorate %entryPointParams_albedoSampler DescriptorSet 0
       %void = OpTypeVoid
          %3 = OpTypeFunction %void
       %uint = OpTypeInt 32 0
     %v3uint = OpTypeVector %uint 3
%_ptr_Input_v3uint = OpTypePointer Input %v3uint
     %v2uint = OpTypeVector %uint 2
      %float = OpTypeFloat 32
    %v2float = OpTypeVector %float 2
%float_0_00390625 = OpConstant %float 0.00390625
        %int = OpTypeInt 32 1
      %int_0 = OpConstant %int 0
    %v4float = OpTypeVector %float 4
%_ptr_StorageBuffer_v4float = OpTypePointer StorageBuffer %v4float
%_runtimearr_v4float = OpTypeRuntimeArray %v4float
%RWStructuredBuffer = OpTypeStruct %_runtimearr_v4float
%_ptr_StorageBuffer_RWStructuredBuffer = OpTypePointer StorageBuffer %RWStructuredBuffer
         %28 = OpTypeImage %float 2D 2 0 0 1 Unknown
%_ptr_UniformConstant_28 = OpTypePointer UniformConstant %28
         %32 = OpTypeSampler
%_ptr_UniformConstant_32 = OpTypePointer UniformConstant %32
         %36 = OpTypeSampledImage %28
    %float_0 = OpConstant %float 0
%gl_GlobalInvocationID = OpVariable %_ptr_Input_v3uint Input
     %Output = OpVariable %_ptr_StorageBuffer_RWStructuredBuffer StorageBuffer
%entryPointParams_albedoMap = OpVariable %_ptr_UniformConstant_28 UniformConstant
%entryPointParams_albedoSampler = OpVariable %_ptr_UniformConstant_32 UniformConstant
    %ShadeCS = OpFunction %void None %3
          %4 = OpLabel
          %7 = OpLoad %v3uint %gl_GlobalInvocationID
         %11 = OpVectorShuffle %v2uint %7 %7 0 1
         %14 = OpConvertUToF %v2float %11
         %uv = OpVectorTimesScalar %v2float %14 %float_0_00390625
         %17 = OpLoad %v3uint %gl_GlobalInvocationID
         %18 = OpCompositeExtract %uint %17 0
         %23 = OpAccessChain %_ptr_StorageBuffer_v4float %Output %int_0 %18
         %29 = OpLoad %28 %entryPointParams_albedoMap
         %33 = OpLoad %32 %entryPointParams_albedoSampler
         %37 = OpSampledImage %36 %29 %33
  %__sampled = OpImageSampleExplicitLod %v4float %37 %uv Lod %float_0
         %40 = OpCopyObject %v4float %__sampled
               OpStore %23 %40
               OpReturn
               OpFunctionEnd
)";

// Slang's own output for EntryPointConstantsTooLarge.slang: the entry point constants as a push constant block of
// two float4x4 and a float4. The block covers 64 + 64 + 16 = 144 bytes.
constexpr std::string_view k_LargeCs = R"(
               OpCapability Shader
               OpExtension "SPV_KHR_storage_buffer_storage_class"
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %LargeCS "main" %Output %entryPointParams %gl_GlobalInvocationID
               OpExecutionMode %LargeCS LocalSize 64 1 1
               OpSource Slang 1
               OpName %RWStructuredBuffer "RWStructuredBuffer"
               OpMemberName %RWStructuredBuffer 0 "__member0"
               OpName %Output "Output"
               OpName %EntryPointParams_std430 "EntryPointParams_std430"
               OpMemberName %EntryPointParams_std430 0 "view"
               OpMemberName %EntryPointParams_std430 1 "projection"
               OpMemberName %EntryPointParams_std430 2 "tint"
               OpName %entryPointParams "entryPointParams"
               OpName %LargeCS "LargeCS"
               OpDecorate %gl_GlobalInvocationID BuiltIn GlobalInvocationId
               OpDecorate %_ptr_StorageBuffer_v4float ArrayStride 16
               OpDecorate %_runtimearr_v4float ArrayStride 16
               OpDecorate %RWStructuredBuffer Block
               OpMemberDecorate %RWStructuredBuffer 0 Offset 0
               OpDecorate %Output Binding 0
               OpDecorate %Output DescriptorSet 0
               OpDecorate %EntryPointParams_std430 Block
               OpMemberDecorate %EntryPointParams_std430 0 Offset 0
               OpMemberDecorate %EntryPointParams_std430 0 RowMajor
               OpMemberDecorate %EntryPointParams_std430 0 MatrixStride 16
               OpMemberDecorate %EntryPointParams_std430 1 Offset 64
               OpMemberDecorate %EntryPointParams_std430 1 RowMajor
               OpMemberDecorate %EntryPointParams_std430 1 MatrixStride 16
               OpMemberDecorate %EntryPointParams_std430 2 Offset 128
       %void = OpTypeVoid
          %3 = OpTypeFunction %void
       %uint = OpTypeInt 32 0
     %v3uint = OpTypeVector %uint 3
%_ptr_Input_v3uint = OpTypePointer Input %v3uint
        %int = OpTypeInt 32 1
      %int_0 = OpConstant %int 0
      %float = OpTypeFloat 32
    %v4float = OpTypeVector %float 4
%_ptr_StorageBuffer_v4float = OpTypePointer StorageBuffer %v4float
%_runtimearr_v4float = OpTypeRuntimeArray %v4float
%RWStructuredBuffer = OpTypeStruct %_runtimearr_v4float
%_ptr_StorageBuffer_RWStructuredBuffer = OpTypePointer StorageBuffer %RWStructuredBuffer
%mat4v4float = OpTypeMatrix %v4float 4
%EntryPointParams_std430 = OpTypeStruct %mat4v4float %mat4v4float %v4float
%_ptr_PushConstant_EntryPointParams_std430 = OpTypePointer PushConstant %EntryPointParams_std430
%_ptr_PushConstant_mat4v4float = OpTypePointer PushConstant %mat4v4float
      %int_2 = OpConstant %int 2
%_ptr_PushConstant_v4float = OpTypePointer PushConstant %v4float
      %int_1 = OpConstant %int 1
%gl_GlobalInvocationID = OpVariable %_ptr_Input_v3uint Input
     %Output = OpVariable %_ptr_StorageBuffer_RWStructuredBuffer StorageBuffer
%entryPointParams = OpVariable %_ptr_PushConstant_EntryPointParams_std430 PushConstant
    %LargeCS = OpFunction %void None %3
          %4 = OpLabel
          %7 = OpLoad %v3uint %gl_GlobalInvocationID
         %10 = OpCompositeExtract %uint %7 0
         %16 = OpAccessChain %_ptr_StorageBuffer_v4float %Output %int_0 %10
         %26 = OpAccessChain %_ptr_PushConstant_mat4v4float %entryPointParams %int_0
         %27 = OpLoad %mat4v4float %26
         %30 = OpAccessChain %_ptr_PushConstant_v4float %entryPointParams %int_2
         %31 = OpLoad %v4float %30
         %32 = OpVectorTimesMatrix %v4float %31 %27
         %34 = OpAccessChain %_ptr_PushConstant_mat4v4float %entryPointParams %int_1
         %35 = OpLoad %mat4v4float %34
         %36 = OpVectorTimesMatrix %v4float %32 %35
               OpStore %16 %36
               OpReturn
               OpFunctionEnd
)";

/** The text with one piece replaced. The piece must occur once, or the row would edit something else. */
std::string Replace(std::string_view text, std::string_view from, std::string_view to)
{
    std::string result{ text };
    const size_t at = result.find(from);
    if ((at != std::string::npos) && (result.find(from, at + 1u) == std::string::npos))
    {
        result.replace(at, from.size(), to);
        return result;
    }

    return {};
}

/** Assembles SPIR-V text into the bytes a cook stores. Empty when the text does not assemble. */
std::vector<std::byte> Assemble(std::string_view text)
{
    spv_context context = spvContextCreate(SPV_ENV_VULKAN_1_2);
    spv_binary binary = nullptr;
    spv_diagnostic diagnostic = nullptr;
    const spv_result_t assembled = spvTextToBinary(context, text.data(), text.size(), &binary, &diagnostic);
    std::vector<std::byte> bytes;
    if ((assembled == SPV_SUCCESS) && (binary != nullptr))
    {
        bytes.resize(binary->wordCount * sizeof(uint32_t));
        std::memcpy(bytes.data(), binary->code, bytes.size());
    }

    spvBinaryDestroy(binary);
    spvDiagnosticDestroy(diagnostic);
    spvContextDestroy(context);
    return bytes;
}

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

// One storage image with a declared format, so that the format has a row of its own. Sampled 2 is a storage image.
constexpr std::string_view k_StorageImageCs = R"(
               OpCapability Shader
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %WriteCS "main" %OutVolume
               OpExecutionMode %WriteCS LocalSize 4 4 4
               OpName %OutVolume "OutVolume"
               OpDecorate %OutVolume DescriptorSet 0
               OpDecorate %OutVolume Binding 0
       %void = OpTypeVoid
     %fnVoid = OpTypeFunction %void
      %float = OpTypeFloat 32
       %uint = OpTypeInt 32 0
     %v3uint = OpTypeVector %uint 3
    %v4float = OpTypeVector %float 4
      %image = OpTypeImage %float 3D 0 0 0 2 R32f
   %ptrImage = OpTypePointer UniformConstant %image
  %OutVolume = OpVariable %ptrImage UniformConstant
     %uint_0 = OpConstant %uint 0
    %float_0 = OpConstant %float 0
    %float_1 = OpConstant %float 1
      %coord = OpConstantComposite %v3uint %uint_0 %uint_0 %uint_0
      %texel = OpConstantComposite %v4float %float_1 %float_0 %float_0 %float_0
    %WriteCS = OpFunction %void None %fnVoid
      %entry = OpLabel
     %loaded = OpLoad %image %OutVolume
               OpImageWrite %loaded %coord %texel
               OpReturn
               OpFunctionEnd
)";

// workgroup variables that pad differently: 64 + 32 + 16 + 32 = 144, as in WgslValidatorTest
constexpr std::string_view k_WorkgroupCs = R"(
               OpCapability Shader
               OpCapability Float16
               OpCapability StorageUniform16
               OpExtension "SPV_KHR_16bit_storage"
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %MainCS "MainCS" %g_vec3 %g_struct %g_floats %g_half
               OpExecutionMode %MainCS LocalSize 64 1 1
               OpName %g_vec3 "g_vec3"
               OpName %g_struct "g_struct"
               OpName %g_floats "g_floats"
               OpName %g_half "g_half"
       %void = OpTypeVoid
     %fnVoid = OpTypeFunction %void
      %float = OpTypeFloat 32
       %half = OpTypeFloat 16
       %uint = OpTypeInt 32 0
     %uint_3 = OpConstant %uint 3
     %uint_4 = OpConstant %uint 4
    %v3float = OpTypeVector %float 3
     %v4half = OpTypeVector %half 4
    %arrVec3 = OpTypeArray %v3float %uint_4
    %structS = OpTypeStruct %float %v3float
   %arrFloat = OpTypeArray %float %uint_3
   %arrHalf4 = OpTypeArray %v4half %uint_3
    %ptrVec3 = OpTypePointer Workgroup %arrVec3
  %ptrStruct = OpTypePointer Workgroup %structS
   %ptrFloat = OpTypePointer Workgroup %arrFloat
    %ptrHalf = OpTypePointer Workgroup %arrHalf4
     %g_vec3 = OpVariable %ptrVec3 Workgroup
   %g_struct = OpVariable %ptrStruct Workgroup
   %g_floats = OpVariable %ptrFloat Workgroup
     %g_half = OpVariable %ptrHalf Workgroup
     %MainCS = OpFunction %void None %fnVoid
      %entry = OpLabel
               OpReturn
               OpFunctionEnd
)";

// An array of four storage images (a binding array), written through a constant index. Replacing `%uint_0` in the access
// chain with `%index` makes it a dynamic index. The runtime array form is an unbounded array.
constexpr std::string_view k_ImageArrayCs = R"(
               OpCapability Shader
               OpCapability RuntimeDescriptorArray
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %WriteCS "main" %Levels %Index
               OpExecutionMode %WriteCS LocalSize 4 4 4
               OpName %Levels "Levels"
               OpDecorate %Levels DescriptorSet 0
               OpDecorate %Levels Binding 3
       %void = OpTypeVoid
     %fnVoid = OpTypeFunction %void
      %float = OpTypeFloat 32
       %uint = OpTypeInt 32 0
     %v3uint = OpTypeVector %uint 3
    %v4float = OpTypeVector %float 4
      %image = OpTypeImage %float 3D 0 0 0 2 R32f
     %uint_4 = OpConstant %uint 4
      %array = OpTypeArray %image %uint_4
   %ptrArray = OpTypePointer UniformConstant %array
   %ptrImage = OpTypePointer UniformConstant %image
     %Levels = OpVariable %ptrArray UniformConstant
 %ptrPrivate = OpTypePointer Private %uint
      %Index = OpVariable %ptrPrivate Private
     %uint_0 = OpConstant %uint 0
    %float_0 = OpConstant %float 0
    %float_1 = OpConstant %float 1
      %coord = OpConstantComposite %v3uint %uint_0 %uint_0 %uint_0
      %texel = OpConstantComposite %v4float %float_1 %float_0 %float_0 %float_0
    %WriteCS = OpFunction %void None %fnVoid
      %entry = OpLabel
      %index = OpLoad %uint %Index
    %element = OpAccessChain %ptrImage %Levels %uint_0
     %loaded = OpLoad %image %element
               OpImageWrite %loaded %coord %texel
               OpReturn
               OpFunctionEnd
)";

std::vector<ReflectedBinding> MakeAgreeingReflection()
{
    std::vector<ReflectedBinding> reflected;
    reflected.push_back(MakeReflected("Output", 0u, 0u, BindingKind::StorageBuffer, ResourceShape::StructuredBuffer,
                                      ResourceAccess::ReadWrite));
    reflected.push_back(MakeReflected("albedoMap", 0u, 1u, BindingKind::Texture, ResourceShape::Texture2D,
                                      ResourceAccess::ReadOnly));
    reflected.push_back(MakeReflected("albedoSampler", 0u, 2u, BindingKind::Sampler, ResourceShape::Invalid,
                                      ResourceAccess::ReadOnly));
    reflected[1].ScopeName = "entryPointParams";
    reflected[2].ScopeName = "entryPointParams";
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

/** True when the comparison ran and records a mismatch of `kind`. */
bool Mismatches(const CookResult<BindingComparison>& comparison, BindingMismatchKind kind)
{
    return comparison.has_value() &&
           std::ranges::any_of(comparison->Mismatches, [kind](const lodestone::BindingMismatch& mismatch) { return mismatch.Kind == kind; });
}

// The shape of Slang's spirv-modern-mutable output for a block of two handles: the block at set 1 binding 0 holds the texture
// handle at byte 0 and the sampler handle at byte 16, and the heap variables are at set 3 binding 2 (images) and binding 0
// (samplers). A third member, `Scale`, is not a handle. The prologue ends at the function; a body supplies %texIndex and
// %samplerIndex, and the tail samples.
constexpr std::string_view k_HandlePrologue = R"(
               OpCapability Shader
               OpCapability RuntimeDescriptorArray
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %SampleCS "main" %heapImages %heapSamplers %material
               OpExecutionMode %SampleCS LocalSize 8 1 1
               OpName %HandleTexture "HandleTexture"
               OpMemberName %HandleTexture 0 "texture"
               OpName %HandleSampler "HandleSampler"
               OpMemberName %HandleSampler 0 "sampler"
               OpName %Material "Material"
               OpMemberName %Material 0 "Surface"
               OpMemberName %Material 1 "Filter"
               OpMemberName %Material 2 "Scale"
               OpName %material "material"
               OpDecorate %Material Block
               OpMemberDecorate %HandleTexture 0 Offset 0
               OpMemberDecorate %HandleSampler 0 Offset 0
               OpMemberDecorate %Material 0 Offset 0
               OpMemberDecorate %Material 1 Offset 16
               OpMemberDecorate %Material 2 Offset 32
               OpDecorate %material DescriptorSet 1
               OpDecorate %material Binding 0
               OpDecorate %heapImages DescriptorSet 3
               OpDecorate %heapImages Binding 2
               OpDecorate %heapSamplers DescriptorSet 3
               OpDecorate %heapSamplers Binding 0
       %void = OpTypeVoid
     %fnVoid = OpTypeFunction %void
       %uint = OpTypeInt 32 0
        %int = OpTypeInt 32 1
      %float = OpTypeFloat 32
     %v2uint = OpTypeVector %uint 2
    %v2float = OpTypeVector %float 2
    %v4float = OpTypeVector %float 4
      %int_0 = OpConstant %int 0
      %int_1 = OpConstant %int 1
     %uint_0 = OpConstant %uint 0
    %float_0 = OpConstant %float 0
      %coord = OpConstantComposite %v2float %float_0 %float_0
%HandleTexture = OpTypeStruct %v2uint
%HandleSampler = OpTypeStruct %v2uint
   %Material = OpTypeStruct %HandleTexture %HandleSampler %v2float
%HandleTextureLogical = OpTypeStruct %v2uint
%HandleSamplerLogical = OpTypeStruct %v2uint
%ptrMaterial = OpTypePointer Uniform %Material
%ptrTexture = OpTypePointer Uniform %HandleTexture
%ptrSampler = OpTypePointer Uniform %HandleSampler
%ptrHandle = OpTypePointer Uniform %v2uint
%ptrFnTexture = OpTypePointer Function %HandleTextureLogical
%ptrFnSampler = OpTypePointer Function %HandleSamplerLogical
%ptrFnHandle = OpTypePointer Function %v2uint
      %image = OpTypeImage %float 2D 0 0 0 1 Unknown
 %imageArray = OpTypeRuntimeArray %image
%ptrImageArray = OpTypePointer UniformConstant %imageArray
   %ptrImage = OpTypePointer UniformConstant %image
%samplerType = OpTypeSampler
%samplerArray = OpTypeRuntimeArray %samplerType
%ptrSamplerArray = OpTypePointer UniformConstant %samplerArray
%ptrSamplerType = OpTypePointer UniformConstant %samplerType
    %sampled = OpTypeSampledImage %image
   %material = OpVariable %ptrMaterial Uniform
 %heapImages = OpVariable %ptrImageArray UniformConstant
%heapSamplers = OpVariable %ptrSamplerArray UniformConstant
   %SampleCS = OpFunction %void None %fnVoid
)";

// The block members are read in place, as an optimized module does.
constexpr std::string_view k_HandleBodyDirect = R"(
      %entry = OpLabel
    %surface = OpAccessChain %ptrTexture %material %int_0
%surfaceHandle = OpAccessChain %ptrHandle %surface %int_0
%surfaceValue = OpLoad %v2uint %surfaceHandle
   %texIndex = OpCompositeExtract %uint %surfaceValue 0
     %filter = OpAccessChain %ptrSampler %material %int_1
%filterHandle = OpAccessChain %ptrHandle %filter %int_0
%filterValue = OpLoad %v2uint %filterHandle
%samplerIndex = OpCompositeExtract %uint %filterValue 0
)";

// Each wrapper is loaded whole, copied to a Function variable of the logical type, and read from there, as an unoptimized
// module does.
constexpr std::string_view k_HandleBodyCopied = R"(
      %entry = OpLabel
 %surfaceVar = OpVariable %ptrFnTexture Function
  %filterVar = OpVariable %ptrFnSampler Function
    %surface = OpAccessChain %ptrTexture %material %int_0
%surfaceLoaded = OpLoad %HandleTexture %surface
%surfaceCopy = OpCopyLogical %HandleTextureLogical %surfaceLoaded
               OpStore %surfaceVar %surfaceCopy
%surfaceHandle = OpAccessChain %ptrFnHandle %surfaceVar %int_0
%surfaceValue = OpLoad %v2uint %surfaceHandle
   %texIndex = OpCompositeExtract %uint %surfaceValue 0
     %filter = OpAccessChain %ptrSampler %material %int_1
%filterLoaded = OpLoad %HandleSampler %filter
 %filterCopy = OpCopyLogical %HandleSamplerLogical %filterLoaded
               OpStore %filterVar %filterCopy
%filterHandle = OpAccessChain %ptrFnHandle %filterVar %int_0
%filterValue = OpLoad %v2uint %filterHandle
%samplerIndex = OpCompositeExtract %uint %filterValue 0
)";

constexpr std::string_view k_HandleTail = R"(
   %imagePtr = OpAccessChain %ptrImage %heapImages %texIndex
 %samplerPtr = OpAccessChain %ptrSamplerType %heapSamplers %samplerIndex
%loadedImage = OpLoad %image %imagePtr
%loadedSampler = OpLoad %samplerType %samplerPtr
   %combined = OpSampledImage %sampled %loadedImage %loadedSampler
      %texel = OpImageSampleExplicitLod %v4float %combined %coord Lod %float_0
               OpReturn
               OpFunctionEnd
)";

std::string MakeHandleFixture(std::string_view body)
{
    std::string text{ k_HandlePrologue };
    text += body;
    text += k_HandleTail;
    return text;
}

ReflectedBinding MakeHandleValue(std::string_view name, std::string_view member, BindingKind kind, uint32_t byte_offset)
{
    ReflectedBinding reflected;
    reflected.Name = std::string{ name };
    reflected.ShimMember = std::string{ member };
    reflected.Placement = lodestone::StoredValuePlacement{ .Kind = lodestone::PlacementKind::Handle,
                                                           .Container = lodestone::StoredValueContainer::UniformBuffer,
                                                           .Block = lodestone::BoundPlacement{ .Group = 1u, .Binding = 0u },
                                                           .ByteOffset = byte_offset };
    reflected.Kind = kind;
    reflected.Access = ResourceAccess::ReadOnly;
    return reflected;
}

std::vector<ReflectedBinding> MakeHandleReflection()
{
    std::vector<ReflectedBinding> reflected;
    reflected.push_back(MakeReflected("material", 1u, 0u, BindingKind::UniformBuffer, ResourceShape::Invalid,
                                      ResourceAccess::ReadOnly));
    reflected.push_back(MakeHandleValue("Surface", "texture", BindingKind::Texture, 0u));
    reflected.push_back(MakeHandleValue("Filter", "sampler", BindingKind::Sampler, 16u));
    return reflected;
}

// Two heap variables of storage buffers at set 3 binding 7, as the per-descriptor-type lowering emits for the read and the
// read-write view of a storage buffer.
constexpr std::string_view k_StorageBufferHeapCs = R"(
               OpCapability Shader
               OpCapability RuntimeDescriptorArray
               OpExtension "SPV_KHR_storage_buffer_storage_class"
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %Main "main" %heapRead %heapWrite
               OpExecutionMode %Main LocalSize 1 1 1
               OpDecorate %data ArrayStride 16
               OpDecorate %ReadBuffer Block
               OpMemberDecorate %ReadBuffer 0 NonWritable
               OpMemberDecorate %ReadBuffer 0 Offset 0
               OpDecorate %WriteBuffer Block
               OpMemberDecorate %WriteBuffer 0 Offset 0
               OpDecorate %heapRead DescriptorSet 3
               OpDecorate %heapRead Binding 7
               OpDecorate %heapWrite DescriptorSet 3
               OpDecorate %heapWrite Binding 7
       %void = OpTypeVoid
     %fnVoid = OpTypeFunction %void
      %float = OpTypeFloat 32
    %v4float = OpTypeVector %float 4
       %data = OpTypeRuntimeArray %v4float
 %ReadBuffer = OpTypeStruct %data
%WriteBuffer = OpTypeStruct %data
%readArray = OpTypeRuntimeArray %ReadBuffer
%writeArray = OpTypeRuntimeArray %WriteBuffer
%ptrReadArray = OpTypePointer StorageBuffer %readArray
%ptrWriteArray = OpTypePointer StorageBuffer %writeArray
   %heapRead = OpVariable %ptrReadArray StorageBuffer
  %heapWrite = OpVariable %ptrWriteArray StorageBuffer
       %Main = OpFunction %void None %fnVoid
      %entry = OpLabel
               OpReturn
               OpFunctionEnd
)";

// A uniform block at set 0 binding 0 with a device pointer at byte 0, inside a nested struct, and a float4 at byte 16.
constexpr std::string_view k_PointerBlockCs = R"(
               OpCapability Shader
               OpCapability PhysicalStorageBufferAddresses
               OpExtension "SPV_KHR_physical_storage_buffer"
               OpMemoryModel PhysicalStorageBuffer64 GLSL450
               OpEntryPoint GLCompute %ReadCS "main" %geo
               OpExecutionMode %ReadCS LocalSize 8 1 1
               OpName %Item "Item"
               OpMemberName %Item 0 "value"
               OpName %Holder "Holder"
               OpMemberName %Holder 0 "buf"
               OpName %Geo "Geo"
               OpMemberName %Geo 0 "holder"
               OpMemberName %Geo 1 "tint"
               OpName %geo "geo"
               OpDecorate %Item Block
               OpMemberDecorate %Item 0 Offset 0
               OpMemberDecorate %Holder 0 Offset 0
               OpDecorate %Geo Block
               OpMemberDecorate %Geo 0 Offset 0
               OpMemberDecorate %Geo 1 Offset 16
               OpDecorate %geo DescriptorSet 0
               OpDecorate %geo Binding 0
       %void = OpTypeVoid
     %fnVoid = OpTypeFunction %void
        %int = OpTypeInt 32 1
      %float = OpTypeFloat 32
    %v4float = OpTypeVector %float 4
      %int_0 = OpConstant %int 0
       %Item = OpTypeStruct %v4float
    %ptrItem = OpTypePointer PhysicalStorageBuffer %Item
%ptrItemValue = OpTypePointer PhysicalStorageBuffer %v4float
     %Holder = OpTypeStruct %ptrItem
        %Geo = OpTypeStruct %Holder %v4float
     %ptrGeo = OpTypePointer Uniform %Geo
  %ptrBuffer = OpTypePointer Uniform %ptrItem
        %geo = OpVariable %ptrGeo Uniform
     %ReadCS = OpFunction %void None %fnVoid
      %entry = OpLabel
  %bufferPtr = OpAccessChain %ptrBuffer %geo %int_0 %int_0
     %buffer = OpLoad %ptrItem %bufferPtr
 %valuePtr = OpAccessChain %ptrItemValue %buffer %int_0
      %value = OpLoad %v4float %valuePtr Aligned 16
               OpReturn
               OpFunctionEnd
)";

ReflectedBinding MakePointerValue(std::string_view name, uint32_t byte_offset)
{
    ReflectedBinding reflected;
    reflected.Name = std::string{ name };
    reflected.Placement = lodestone::StoredValuePlacement{ .Kind = lodestone::PlacementKind::Pointer,
                                                           .Container = lodestone::StoredValueContainer::UniformBuffer,
                                                           .Block = lodestone::BoundPlacement{ .Group = 0u, .Binding = 0u },
                                                           .ByteOffset = byte_offset };
    reflected.Kind = BindingKind::StorageBuffer;
    reflected.Access = ResourceAccess::ReadOnly;
    return reflected;
}

} // namespace

int main()
{
    lodestone::tests::TestRunner runner{ "SpvValidatorTests" };

    const SpvValidator validator{ std::nullopt, lodestone::manifest::DescriptorHeapLowering::None };
    lodestone::StderrDiagnosticSink sink;
    const std::vector<std::byte> shadeCs = Assemble(k_ShadeCs);
    runner.Check(!shadeCs.empty(), "the fixture assembles");
    if (shadeCs.empty())
    {
        return runner.Report();
    }

    const std::vector<ReflectedBinding> agreeing = MakeAgreeingReflection();
    std::vector<const ReflectedBinding*> agreeingPointers = PointersTo(agreeing);

    runner.BeginSection("agreeing reflection passes the cross-check");
    const CookResult<BindingComparison> match = validator.ValidateEntryPoint(shadeCs, agreeingPointers, sink);
    runner.CheckOk(match, "valid SPIR-V and agreeing reflection produce a result, not an error");
    runner.Check(match.has_value() && match->Matches(), "reflection that agrees with the module passes");
    runner.Check(match.has_value() && match->Mismatches.empty(), "a passing comparison records nothing");
    runner.Check(match.has_value() && std::ranges::contains(match->Emitted.CapabilityNames, std::string{ "Shader" }),
                 "the capabilities of the module read back");

    // The pairs are cook output. `ShadeCS` loads the texture and the sampler, combines them with
    // OpSampledImage, and samples that, so the reader follows both loads back to their variables.
    runner.BeginSection("the sampler and texture pairs come from OpSampledImage");
    const std::vector<SamplerTexturePlacement> expectedPairs
    {
        SamplerTexturePlacement{ .TextureGroup = 0u, .TextureBinding = 1u, .SamplerGroup = 0u, .SamplerBinding = 2u },
    };
    if (runner.CheckOk(match,
                       "the validate path traces the image and the sampler of OpSampledImage to their bindings"))
    {
        runner.CheckEqual(match->Emitted.SamplerTexturePairs, expectedPairs,
                          "the validate path traces the image and the sampler of OpSampledImage to their bindings");
    }
    const CookResult<EmittedCodeFacts> readFacts = validator.ReadEmittedCodeFacts(shadeCs, sink);
    if (runner.CheckOk(readFacts, "the read path gives the same pairs, and compares nothing"))
    {
        runner.CheckEqual(readFacts->SamplerTexturePairs, expectedPairs,
                          "the read path gives the same pairs, and compares nothing");
    }

    // An image that does not come from a resource variable cannot name a binding. Dropping the pair would make
    // the sampler look unpaired, so the read fails.
    const std::string undefText = Replace(Replace(k_ShadeCs, "%37 = OpSampledImage %36 %29 %33", "%37 = OpSampledImage %36 %undefImage %33"),
                                          "    %float_0 = OpConstant %float 0",
                                          "    %float_0 = OpConstant %float 0\n%undefImage = OpUndef %28");
    const std::vector<std::byte> undefImage = Assemble(undefText);
    runner.Check(!undefImage.empty(), "the fixture with an undefined image assembles");
    const CookResult<EmittedCodeFacts> unresolved = validator.ReadEmittedCodeFacts(undefImage, sink);
    runner.CheckError(unresolved, CookError::ReflectionSamplerPairUnresolved,
                      "a sampled image that does not trace back to a variable fails with ReflectionSamplerPairUnresolved");

    runner.BeginSection("the module decides the set and the binding");
    const std::vector<std::byte> movedTexture =
        Assemble(Replace(k_ShadeCs, "%entryPointParams_albedoMap Binding 1", "%entryPointParams_albedoMap Binding 7"));
    const CookResult<BindingComparison> moved = validator.ValidateEntryPoint(movedTexture, agreeingPointers, sink);
    runner.Check(Mismatches(moved, BindingMismatchKind::EmittedOnly), "a texture at another binding than reflection states is a mismatch");

    std::vector<ReflectedBinding> missing = agreeing;
    missing.pop_back();
    std::vector<const ReflectedBinding*> missingPointers = PointersTo(missing);
    runner.Check(Mismatches(validator.ValidateEntryPoint(shadeCs, missingPointers, sink), BindingMismatchKind::EmittedOnly),
                 "a binding the module declares and reflection lacks is a mismatch");

    std::vector<ReflectedBinding> extra = agreeing;
    extra.push_back(MakeReflected("Unused", 3u, 0u, BindingKind::Sampler, ResourceShape::Invalid,
                                  ResourceAccess::ReadOnly));
    std::vector<const ReflectedBinding*> extraPointers = PointersTo(extra);
    runner.Check(Mismatches(validator.ValidateEntryPoint(shadeCs, extraPointers, sink), BindingMismatchKind::ReflectedOnly),
                 "a binding reflection states and the module lacks is a mismatch");

    runner.BeginSection("reflection decides the kind, the shape, and the access");
    std::vector<ReflectedBinding> wrongKind = agreeing;
    wrongKind[1].Kind = BindingKind::Sampler;
    std::vector<const ReflectedBinding*> wrongKindPointers = PointersTo(wrongKind);
    runner.Check(Mismatches(validator.ValidateEntryPoint(shadeCs, wrongKindPointers, sink), BindingMismatchKind::Kind),
                 "a texture that reflection calls a sampler is a mismatch");

    std::vector<ReflectedBinding> wrongAccess = agreeing;
    wrongAccess[0].Access = ResourceAccess::ReadOnly;
    std::vector<const ReflectedBinding*> wrongAccessPointers = PointersTo(wrongAccess);
    runner.Check(Mismatches(validator.ValidateEntryPoint(shadeCs, wrongAccessPointers, sink), BindingMismatchKind::Access),
                 "a read-write storage buffer that reflection calls read-only is a mismatch");

    const std::vector<std::byte> depthTexture =
        Assemble(Replace(k_ShadeCs, "OpTypeImage %float 2D 2 0 0 1", "OpTypeImage %float 2D 1 0 0 1"));
    runner.Check(Mismatches(validator.ValidateEntryPoint(depthTexture, agreeingPointers, sink), BindingMismatchKind::Shape),
                 "a depth texture (Depth 1) against a plain one is a shape mismatch");

    runner.BeginSection("the storage image format is compared");
    // Slang 77e59ba7c reflects `RWTexture3D<float>` with no `[format]` as Invalid while the target code states
    // r32float. The code decides then.
    const std::vector<std::byte> storageImage = Assemble(k_StorageImageCs);
    const auto storageReflection = [](TextureFormat format)
    {
        std::vector<ReflectedBinding> reflected{ MakeReflected("OutVolume", 0u, 0u, BindingKind::StorageTexture,
                                                               ResourceShape::Texture3D, ResourceAccess::ReadWrite) };
        reflected[0].StorageFormat = format;
        return reflected;
    };
    const std::vector<ReflectedBinding> formatAgrees = storageReflection(TextureFormat::R32Float);
    std::vector<const ReflectedBinding*> formatAgreesPointers = PointersTo(formatAgrees);
    const CookResult<BindingComparison> formatMatch = validator.ValidateEntryPoint(storageImage, formatAgreesPointers, sink);
    runner.Check(formatMatch.has_value() && formatMatch->Matches(), "a storage image with the format of the module matches");

    const std::vector<ReflectedBinding> formatMissing = storageReflection(TextureFormat::Invalid);
    std::vector<const ReflectedBinding*> formatMissingPointers = PointersTo(formatMissing);
    const CookResult<BindingComparison> formatMissingResult = validator.ValidateEntryPoint(storageImage, formatMissingPointers, sink);
    runner.Check(formatMissingResult.has_value() && formatMissingResult->Matches(),
                 "a storage image that reflection reads with no format matches, because the code decides");
    runner.Check(formatMissingResult.has_value() && formatMissingResult->Emitted.StorageFormats.size() == 1u &&
                     formatMissingResult->Emitted.StorageFormats[0].Format == TextureFormat::R32Float,
                 "the facts state the format of the code for that image");

    const std::vector<std::byte> otherFormat = Assemble(Replace(k_StorageImageCs, "2 R32f", "2 Rgba32f"));
    runner.Check(Mismatches(validator.ValidateEntryPoint(otherFormat, formatAgreesPointers, sink), BindingMismatchKind::StorageFormat),
                 "a storage image that the module declares with another format is a mismatch");

    std::vector<ReflectedBinding> wrongName = agreeing;
    wrongName[1].Name = "normalMap";
    std::vector<const ReflectedBinding*> wrongNamePointers = PointersTo(wrongName);
    runner.Check(Mismatches(validator.ValidateEntryPoint(shadeCs, wrongNamePointers, sink), BindingMismatchKind::Name),
                 "a resource of another name at the right slot is a mismatch");

    runner.BeginSection("a binding array is read, and its length is compared");
    const std::vector<std::byte> imageArray = Assemble(k_ImageArrayCs);
    runner.Check(!imageArray.empty(), "the binding array fixture assembles");
    const auto arrayReflection = [](uint32_t array_count)
    {
        std::vector<ReflectedBinding> reflected{ MakeReflected("Levels", 0u, 3u, BindingKind::StorageTexture,
                                                               ResourceShape::Texture3D, ResourceAccess::ReadWrite) };
        reflected[0].StorageFormat = TextureFormat::R32Float;
        reflected[0].ArrayCount = array_count;
        return reflected;
    };
    const std::vector<ReflectedBinding> fourLevels = arrayReflection(4u);
    std::vector<const ReflectedBinding*> fourLevelsPointers = PointersTo(fourLevels);
    const CookResult<BindingComparison> arrayMatch = validator.ValidateEntryPoint(imageArray, fourLevelsPointers, sink);
    runner.Check(arrayMatch.has_value() && arrayMatch->Matches(), "an array of four images matches reflection with four");

    const std::vector<ReflectedBinding> oneLevel = arrayReflection(1u);
    std::vector<const ReflectedBinding*> oneLevelPointers = PointersTo(oneLevel);
    runner.Check(Mismatches(validator.ValidateEntryPoint(imageArray, oneLevelPointers, sink), BindingMismatchKind::ArrayCount),
                 "an array that reflection reads as one binding is a mismatch");
    const std::vector<ReflectedBinding> threeLevels = arrayReflection(3u);
    std::vector<const ReflectedBinding*> threeLevelsPointers = PointersTo(threeLevels);
    runner.Check(Mismatches(validator.ValidateEntryPoint(imageArray, threeLevelsPointers, sink), BindingMismatchKind::ArrayCount),
                 "an array of another length is a mismatch");

    const std::vector<std::byte> unbounded =
        Assemble(Replace(k_ImageArrayCs, "OpTypeArray %image %uint_4", "OpTypeRuntimeArray %image"));
    const std::vector<ReflectedBinding> unboundedLevels = arrayReflection(0u);
    std::vector<const ReflectedBinding*> unboundedLevelsPointers = PointersTo(unboundedLevels);
    const CookResult<BindingComparison> unboundedMatch = validator.ValidateEntryPoint(unbounded, unboundedLevelsPointers, sink);
    runner.Check(unboundedMatch.has_value() && unboundedMatch->Matches(),
                 "an unbounded array matches reflection with an array count of 0");
    runner.Check(Mismatches(validator.ValidateEntryPoint(unbounded, fourLevelsPointers, sink), BindingMismatchKind::ArrayCount),
                 "an unbounded array against reflection with four is a mismatch");
    runner.Check(Mismatches(validator.ValidateEntryPoint(imageArray, unboundedLevelsPointers, sink), BindingMismatchKind::ArrayCount),
                 "an array of four against unbounded reflection is a mismatch");

    // Slang gives an array of write-only storage images no NonReadable (shader-slang/slang#13895), and a single image
    // gets one, so the validator accepts that one difference and no other
    runner.BeginSection("the missing NonReadable is accepted on an array of storage images only");
    const auto withAccess = [](std::vector<ReflectedBinding> reflected, ResourceAccess access)
    {
        reflected[0].Access = access;
        return reflected;
    };
    const std::vector<ReflectedBinding> writeOnlyLevels = withAccess(arrayReflection(4u), ResourceAccess::WriteOnly);
    std::vector<const ReflectedBinding*> writeOnlyLevelsPointers = PointersTo(writeOnlyLevels);
    const CookResult<BindingComparison> writeOnlyArray = validator.ValidateEntryPoint(imageArray, writeOnlyLevelsPointers, sink);
    runner.Check(writeOnlyArray.has_value() && writeOnlyArray->Matches(),
                 "an array with no NonReadable matches reflection that reads it as write-only");

    const std::vector<ReflectedBinding> readOnlyLevels = withAccess(arrayReflection(4u), ResourceAccess::ReadOnly);
    std::vector<const ReflectedBinding*> readOnlyLevelsPointers = PointersTo(readOnlyLevels);
    runner.Check(Mismatches(validator.ValidateEntryPoint(imageArray, readOnlyLevelsPointers, sink), BindingMismatchKind::Access),
                 "an array that reflection reads as read-only is still a mismatch");

    const std::vector<ReflectedBinding> writeOnlyVolume = withAccess(storageReflection(TextureFormat::R32Float), ResourceAccess::WriteOnly);
    std::vector<const ReflectedBinding*> writeOnlyVolumePointers = PointersTo(writeOnlyVolume);
    runner.Check(Mismatches(validator.ValidateEntryPoint(storageImage, writeOnlyVolumePointers, sink), BindingMismatchKind::Access),
                 "a single storage image with no NonReadable against write-only reflection is still a mismatch");

    runner.BeginSection("an illegal module is an error, not a mismatch");
    // Every module needs exactly one OpMemoryModel. Without it the text still assembles, and spirv-val
    // rejects it.
    const std::vector<std::byte> noMemoryModel = Assemble(Replace(k_ShadeCs, "OpMemoryModel Logical GLSL450", ""));
    runner.Check(!noMemoryModel.empty(), "the illegal fixture assembles");
    const CookResult<BindingComparison> illegal = validator.ValidateEntryPoint(noMemoryModel, agreeingPointers, sink);
    runner.CheckError(illegal, CookError::TargetValidationEntryPointInvalid,
                      "spirv-val rejects the module and the validator returns TargetValidationEntryPointInvalid");

    const std::vector<std::byte> partialWord(shadeCs.begin(), shadeCs.end() - 1);
    const CookResult<BindingComparison> partial = validator.ValidateEntryPoint(partialWord, agreeingPointers, sink);
    runner.CheckError(partial, CookError::TargetValidationEntryPointParseFailed,
                      "code that is not whole words is a parse failure");

    runner.BeginSection("the push constant extent is the end of the last member, from the decorations");
    const CookResult<EmittedCodeFacts> noPush = validator.ReadEmittedCodeFacts(shadeCs, sink);
    runner.Check(noPush.has_value() && !noPush->PushConstantExtent.has_value(),
                 "a module with no push constant variable has no extent");

    auto extentOf = [&](const std::string& text) -> std::optional<uint32_t>
    {
        const std::vector<std::byte> code = Assemble(text);
        const CookResult<EmittedCodeFacts> facts = validator.ReadEmittedCodeFacts(code, sink);
        return facts.has_value() ? facts->PushConstantExtent : std::nullopt;
    };
    const std::string large{ k_LargeCs };
    runner.CheckEqual(extentOf(large), 144u, "Slang's block of two float4x4 and a float4 covers 144 bytes");
    runner.CheckEqual(extentOf(Replace(large, "%EntryPointParams_std430 2 Offset 128", "%EntryPointParams_std430 2 Offset 200")),
                      216u,
                      "the extent reads the member offsets, so a gap before the last member counts");
    // 2 columns of float4: RowMajor 3 * 16 + 2 * 4 = 56, ColMajor 1 * 16 + 4 * 4 = 32
    const std::string twoColumns = Replace(Replace(large, "%mat4v4float = OpTypeMatrix %v4float 4", "%mat4v4float = OpTypeMatrix %v4float 2"),
                                           "%EntryPointParams_std430 2 Offset 128",
                                           "%EntryPointParams_std430 2 Offset 0");
    runner.CheckEqual(extentOf(twoColumns), 64u + 56u, "a RowMajor matrix strides its rows");
    runner.CheckEqual(extentOf(Replace(twoColumns, "%EntryPointParams_std430 1 RowMajor", "%EntryPointParams_std430 1 ColMajor")),
                      64u + 32u,
                      "a ColMajor matrix strides its columns");

    runner.BeginSection("the workgroup size is the LocalSize of the compute entry point");
    const auto sizeOf = [&](const std::string& text) -> std::optional<lodestone::WorkgroupSize>
    {
        const std::vector<std::byte> code = Assemble(text);
        const CookResult<EmittedCodeFacts> facts = validator.ReadEmittedCodeFacts(code, sink);
        return facts.has_value() ? facts->Workgroup : std::nullopt;
    };
    const auto sizeText = [](const std::optional<lodestone::WorkgroupSize>& size)
    {
        return size.has_value() ? std::array<uint32_t, 3u>{ size->X, size->Y, size->Z } : std::array<uint32_t, 3u>{};
    };
    runner.CheckEqual(sizeText(sizeOf(std::string{ k_ShadeCs })), (std::array<uint32_t, 3u>{ 64u, 1u, 1u }),
                      "LocalSize 64 1 1 reads back");
    runner.CheckEqual(sizeText(sizeOf(Replace(std::string{ k_ShadeCs }, "LocalSize 64 1 1", "LocalSize 128 2 4"))),
                      (std::array<uint32_t, 3u>{ 128u, 2u, 4u }),
                      "each dimension is its own value");

    // LocalSizeId names a constant for each dimension
    std::string byIds = Replace(std::string{ k_ShadeCs }, "OpExecutionMode %ShadeCS LocalSize 64 1 1", "OpExecutionModeId %ShadeCS LocalSizeId %size_x %size_y %size_z");
    byIds = Replace(byIds, "    %float_0 = OpConstant %float 0", R"(    %float_0 = OpConstant %float 0
     %size_x = OpConstant %uint 96
     %size_y = OpConstant %uint 2
     %size_z = OpConstant %uint 1)");
    runner.CheckEqual(sizeText(sizeOf(byIds)), (std::array<uint32_t, 3u>{ 96u, 2u, 1u }),
                      "LocalSizeId reads the value of each constant");

    runner.BeginSection("the workgroup size of the code is compared with reflection");
    const std::optional<lodestone::WorkgroupSize> codeSize = lodestone::WorkgroupSize{ .X = 64u, .Y = 1u, .Z = 1u };
    runner.Check(lodestone::CompareWorkgroupSize(codeSize, lodestone::WorkgroupSize{ .X = 64u, .Y = 1u, .Z = 1u }).empty(),
                 "equal sizes agree");
    runner.Check(lodestone::CompareWorkgroupSize(codeSize, lodestone::WorkgroupSize{ .X = 0u, .Y = 1u, .Z = 1u }).empty(),
                 "a dimension that reflection cannot fold (0) agrees with any value, and the code decides it");
    runner.Check(lodestone::CompareWorkgroupSize(codeSize, lodestone::WorkgroupSize{ .X = 0u, .Y = 0u, .Z = 0u }).empty(),
                 "reflection can fail to fold every dimension");
    runner.Check(lodestone::CompareWorkgroupSize(std::nullopt, lodestone::WorkgroupSize{ .X = 8u, .Y = 8u, .Z = 8u }).empty(),
                 "a code with no size has nothing to compare");

    const std::vector<lodestone::BindingMismatch> differs =
        lodestone::CompareWorkgroupSize(codeSize, lodestone::WorkgroupSize{ .X = 32u, .Y = 1u, .Z = 1u });
    runner.CheckEqual(differs.size(), size_t{ 1u }, "a nonzero reflected dimension that differs is one mismatch");
    if (differs.size() == 1u)
    {
        runner.CheckEqual(differs[0].Kind, BindingMismatchKind::Workgroup, "the kind is Workgroup");
        runner.CheckEqual(differs[0].Emitted, std::string{ "64x1x1" }, "the mismatch has the size in the code");
        runner.CheckEqual(differs[0].Reflected, std::string{ "32x1x1" }, "the mismatch has the size of reflection");
        runner.Check(lodestone::FormatBindingMismatch(differs[0]).contains("the code has 64x1x1 and reflection has 32x1x1"),
                     "the message names both sizes");
    }
    runner.Check(!lodestone::CompareWorkgroupSize(codeSize, lodestone::WorkgroupSize{ .X = 64u, .Y = 2u, .Z = 1u }).empty(),
                 "a differing dimension that is not the first fails too");

    runner.BeginSection("the capability names and the workgroup memory come from the module");
    const std::vector<std::byte> workgroupCs = Assemble(k_WorkgroupCs);
    runner.Check(!workgroupCs.empty(), "the workgroup fixture assembles");
    const CookResult<EmittedCodeFacts> workgroupFacts = validator.ReadEmittedCodeFacts(workgroupCs, sink);
    runner.CheckOk(workgroupFacts, "the read path reads the workgroup fixture");
    if (runner.CheckOk(workgroupFacts,
                       "each OpCapability and OpExtension reads back as a name, sorted, an alias by its primary name"))
    {
        runner.CheckEqual(workgroupFacts->CapabilityNames,
                          std::vector<std::string>{ "Float16",
                                                    "Matrix",
                                                    "SPV_KHR_16bit_storage",
                                                    "Shader",
                                                    "StorageBuffer16BitAccess",
                                                    "UniformAndStorageBuffer16BitAccess" },
                          "each OpCapability and OpExtension reads back as a name, sorted, an alias by its primary name");
    }

    runner.BeginSection("a capability adds the capabilities that it implies");
    const std::vector<std::byte> shuffleCs =
        Assemble(Replace(k_WorkgroupCs, "OpCapability Float16", "OpCapability GroupNonUniformShuffle"));
    runner.Check(!shuffleCs.empty(), "the shuffle fixture assembles");
    const CookResult<EmittedCodeFacts> shuffleFacts = validator.ReadEmittedCodeFacts(shuffleCs, sink);
    if (runner.CheckOk(shuffleFacts, "a capability implies another, directly"))
    {
        runner.Check(std::ranges::contains(shuffleFacts->CapabilityNames, "GroupNonUniform"),
                     "GroupNonUniformShuffle adds GroupNonUniform");
    }

    // AtomicStorage is not in the Vulkan table, so the closure must pass through a name that it does not add
    const std::vector<std::byte> atomicCs = Assemble(Replace(k_WorkgroupCs, "OpCapability Shader", "OpCapability AtomicStorageOps"));
    runner.Check(!atomicCs.empty(), "the atomic counter fixture assembles");
    const CookResult<EmittedCodeFacts> atomicFacts = validator.ReadEmittedCodeFacts(atomicCs, sink);
    if (runner.CheckOk(atomicFacts, "a capability implies another through a name that the table lacks"))
    {
        runner.Check(std::ranges::contains(atomicFacts->CapabilityNames, "Shader"),
                     "AtomicStorageOps implies AtomicStorage, which implies Shader");
        runner.Check(!std::ranges::contains(atomicFacts->CapabilityNames, "AtomicStorage"),
                     "a name that the table lacks is not added");
    }
    if (runner.CheckOk(workgroupFacts,
                       "each workgroup variable counts RoundUp(16, std430 size): 64 + 32 + 16 + 32 bytes"))
    {
        runner.CheckEqual(workgroupFacts->WorkgroupMemoryBytes, 144u,
                          "each workgroup variable counts RoundUp(16, std430 size): 64 + 32 + 16 + 32 bytes");
    }
    if (runner.CheckOk(noPush, "a module with no workgroup variable uses no workgroup memory"))
    {
        runner.CheckEqual(noPush->WorkgroupMemoryBytes, 0u,
                          "a module with no workgroup variable uses no workgroup memory");
    }

    runner.BeginSection("a dynamic index into a binding array states the device feature it needs");
    const CookResult<EmittedCodeFacts> constantIndex = validator.ReadEmittedCodeFacts(imageArray, sink);
    if (runner.CheckOk(constantIndex, "a constant index into the array needs no dynamic indexing feature"))
    {
        runner.CheckEqual(std::ranges::find(constantIndex->CapabilityNames, "StorageImageArrayDynamicIndexing"),
                          constantIndex->CapabilityNames.end(),
                          "a constant index into the array needs no dynamic indexing feature");
    }
    const std::vector<std::byte> dynamicArray =
        Assemble(Replace(k_ImageArrayCs, "OpAccessChain %ptrImage %Levels %uint_0", "OpAccessChain %ptrImage %Levels %index"));
    runner.Check(!dynamicArray.empty(), "the dynamic index fixture assembles");
    const CookResult<EmittedCodeFacts> dynamicIndex = validator.ReadEmittedCodeFacts(dynamicArray, sink);
    runner.Check(dynamicIndex.has_value() &&
                     std::ranges::find(dynamicIndex->CapabilityNames, "StorageImageArrayDynamicIndexing") !=
                         dynamicIndex->CapabilityNames.end(),
                 "an index that is not a constant adds StorageImageArrayDynamicIndexing, which Slang does not state");
    const std::vector<std::byte> dynamicUnbounded = Assemble(
        Replace(Replace(k_ImageArrayCs, "OpAccessChain %ptrImage %Levels %uint_0", "OpAccessChain %ptrImage %Levels %index"),
                "OpTypeArray %image %uint_4",
                "OpTypeRuntimeArray %image"));
    const CookResult<EmittedCodeFacts> dynamicUnboundedIndex = validator.ReadEmittedCodeFacts(dynamicUnbounded, sink);
    runner.Check(dynamicUnboundedIndex.has_value() &&
                     std::ranges::find(dynamicUnboundedIndex->CapabilityNames, "StorageImageArrayDynamicIndexing") !=
                         dynamicUnboundedIndex->CapabilityNames.end(),
                 "a dynamic index into an unbounded array adds the feature too");

    // reflection does not state the descriptor heap, so its variables are compared with the mutable descriptor lowering
    runner.BeginSection("the descriptor heap is compared with the heap lowering, not with reflection");
    const SpvValidator heapValidator{ 3u, lodestone::manifest::DescriptorHeapLowering::MutableDescriptor };
    const std::string heapText = Replace(Replace(Replace(k_ImageArrayCs, "%Levels DescriptorSet 0", "%Levels DescriptorSet 3"),
                                                 "%Levels Binding 3",
                                                 "%Levels Binding 2"),
                                         "OpTypeArray %image %uint_4",
                                         "OpTypeRuntimeArray %image");
    const std::vector<std::byte> heap = Assemble(heapText);
    runner.Check(!heap.empty(), "the heap fixture assembles");
    std::vector<const ReflectedBinding*> noReflection;
    const CookResult<BindingComparison> heapMatch = heapValidator.ValidateEntryPoint(heap, noReflection, sink);
    runner.Check(heapMatch.has_value() && heapMatch->Matches(),
                 "an unbounded array of storage images at binding 2 of the heap set needs no reflection");
    runner.Check(Mismatches(validator.ValidateEntryPoint(heap, noReflection, sink), BindingMismatchKind::EmittedOnly),
                 "a validator with no heap set compares the same variable with reflection, and finds none");
    const std::vector<std::byte> heapAtSamplers = Assemble(Replace(heapText, "%Levels Binding 2", "%Levels Binding 0"));
    runner.Check(Mismatches(heapValidator.ValidateEntryPoint(heapAtSamplers, noReflection, sink), BindingMismatchKind::DescriptorHeap),
                 "images at the sampler binding of the heap are a mismatch");
    const std::vector<std::byte> sizedHeap = Assemble(Replace(heapText, "OpTypeRuntimeArray %image", "OpTypeArray %image %uint_4"));
    runner.Check(Mismatches(heapValidator.ValidateEntryPoint(sizedHeap, noReflection, sink), BindingMismatchKind::DescriptorHeap),
                 "a sized array in the heap set is a mismatch");
    const std::vector<ReflectedBinding> inHeapSet{ MakeReflected("Stray", 3u, 5u, BindingKind::Sampler, ResourceShape::Invalid,
                                                                 ResourceAccess::ReadOnly) };
    std::vector<const ReflectedBinding*> inHeapSetPointers = PointersTo(inHeapSet);
    runner.Check(Mismatches(heapValidator.ValidateEntryPoint(heap, inHeapSetPointers, sink), BindingMismatchKind::DescriptorHeap),
                 "a reflected resource in the heap set is a mismatch");

    runner.BeginSection("the per-descriptor-type heap has one binding for each descriptor type");
    const SpvValidator typedValidator{ 3u, lodestone::manifest::DescriptorHeapLowering::PerDescriptorType };
    runner.Check(Mismatches(typedValidator.ValidateEntryPoint(heap, noReflection, sink), BindingMismatchKind::DescriptorHeap),
                 "storage images at the sampled image binding are a mismatch");
    const std::vector<std::byte> storageImagesAtThree = Assemble(Replace(heapText, "%Levels Binding 2", "%Levels Binding 3"));
    runner.Check(!storageImagesAtThree.empty(), "the storage image heap fixture assembles");
    const CookResult<BindingComparison> storageImageMatch = typedValidator.ValidateEntryPoint(storageImagesAtThree, noReflection, sink);
    runner.Check(storageImageMatch.has_value() && storageImageMatch->Matches(),
                 "storage images at the storage image binding match");
    runner.Check(Mismatches(heapValidator.ValidateEntryPoint(storageImagesAtThree, noReflection, sink),
                            BindingMismatchKind::DescriptorHeap),
                 "the mutable lowering has no binding 3");
    runner.Check(Mismatches(typedValidator.ValidateEntryPoint(heapAtSamplers, noReflection, sink), BindingMismatchKind::DescriptorHeap),
                 "storage images at the sampler binding are a mismatch");

    const std::vector<std::byte> storageBuffers = Assemble(std::string{ k_StorageBufferHeapCs });
    runner.Check(!storageBuffers.empty(), "the storage buffer heap fixture assembles");
    const CookResult<BindingComparison> storageBufferMatch = typedValidator.ValidateEntryPoint(storageBuffers, noReflection, sink);
    runner.CheckOk(storageBufferMatch, "the storage buffer heap fixture passes spirv-val");
    runner.Check(storageBufferMatch.has_value() && storageBufferMatch->Matches(),
                 "the read and the read-write view of a storage buffer share binding 7");
    runner.Check(Mismatches(heapValidator.ValidateEntryPoint(storageBuffers, noReflection, sink), BindingMismatchKind::DescriptorHeap),
                 "the mutable lowering has no binding 7");
    const std::vector<std::byte> storageBuffersAtTwo =
        Assemble(Replace(Replace(std::string{ k_StorageBufferHeapCs }, "%heapRead Binding 7", "%heapRead Binding 2"),
                         "%heapWrite Binding 7",
                         "%heapWrite Binding 2"));
    runner.Check(Mismatches(typedValidator.ValidateEntryPoint(storageBuffersAtTwo, noReflection, sink), BindingMismatchKind::DescriptorHeap),
                 "storage buffers at the sampled image binding are a mismatch");
    const CookResult<BindingComparison> mutableStorageBuffers = heapValidator.ValidateEntryPoint(storageBuffersAtTwo, noReflection, sink);
    runner.Check(mutableStorageBuffers.has_value() && mutableStorageBuffers->Matches(),
                 "the mutable lowering accepts storage buffers at its resource binding");

    const std::vector<std::byte> typedHandles = Assemble(MakeHandleFixture(k_HandleBodyDirect));
    std::vector<ReflectedBinding> typedHandleReflection = MakeHandleReflection();
    std::vector<const ReflectedBinding*> typedHandlePointers = PointersTo(typedHandleReflection);
    const CookResult<BindingComparison> typedHandleMatch = typedValidator.ValidateEntryPoint(typedHandles, typedHandlePointers, sink);
    runner.Check(typedHandleMatch.has_value() && typedHandleMatch->Matches(),
                 "sampled images at binding 2 and samplers at binding 0 match, with the stored values");
    if (runner.CheckOk(typedHandleMatch, "the pair is traced to the handles under the per-descriptor-type lowering"))
    {
        runner.CheckEqual(typedHandleMatch->Emitted.SamplerTexturePairs.size(), 1u,
                          "the pair is traced to the handles under the per-descriptor-type lowering");
    }

    // a storage image array and a sampled image array at one binding: one mutable descriptor array can hold both, and one
    // typed array cannot
    const std::string aliasedText =
        Replace(Replace(Replace(MakeHandleFixture(k_HandleBodyDirect),
                                "%heapImages %heapSamplers %material",
                                "%heapImages %heapSamplers %heapStorage %material"),
                        "OpDecorate %heapSamplers Binding 0",
                        "OpDecorate %heapSamplers Binding 0\n"
                        "               OpDecorate %heapStorage DescriptorSet 3\n"
                        "               OpDecorate %heapStorage Binding 2"),
                "   %material = OpVariable %ptrMaterial Uniform",
                "%storageImage = OpTypeImage %float 2D 0 0 0 2 Rgba8\n"
                "%storageArray = OpTypeRuntimeArray %storageImage\n"
                "%ptrStorageArray = OpTypePointer UniformConstant %storageArray\n"
                "   %material = OpVariable %ptrMaterial Uniform\n"
                " %heapStorage = OpVariable %ptrStorageArray UniformConstant");
    const std::vector<std::byte> aliased = Assemble(aliasedText);
    runner.Check(!aliased.empty(), "the aliased heap fixture assembles");
    const CookResult<BindingComparison> aliasedMutable = heapValidator.ValidateEntryPoint(aliased, typedHandlePointers, sink);
    runner.Check(aliasedMutable.has_value() && aliasedMutable->Matches(),
                 "the mutable lowering accepts two descriptor types at one binding");
    runner.Check(Mismatches(typedValidator.ValidateEntryPoint(aliased, typedHandlePointers, sink), BindingMismatchKind::DescriptorHeap),
                 "two descriptor types at one binding of the per-descriptor-type heap are a mismatch");

    runner.BeginSection("a handle read from a block indexes the heap, and its place is compared with reflection");
    const std::vector<std::byte> handles = Assemble(MakeHandleFixture(k_HandleBodyDirect));
    runner.Check(!handles.empty(), "the handle fixture assembles");
    const std::vector<ReflectedBinding> handleReflection = MakeHandleReflection();
    std::vector<const ReflectedBinding*> handlePointers = PointersTo(handleReflection);
    const CookResult<BindingComparison> handleMatch = heapValidator.ValidateEntryPoint(handles, handlePointers, sink);
    runner.CheckOk(handleMatch, "the handle fixture passes spirv-val");
    runner.Check(handleMatch.has_value() && handleMatch->Matches(),
                 "stored values at the offsets of the handle members match the module");
    const std::vector<SamplerTexturePlacement> handlePairs
    {
        SamplerTexturePlacement{ .TextureGroup = 1u,
                                 .TextureBinding = 0u,
                                 .SamplerGroup = 1u,
                                 .SamplerBinding = 0u,
                                 .TextureContainer = lodestone::StoredValueContainer::UniformBuffer,
                                 .SamplerContainer = lodestone::StoredValueContainer::UniformBuffer,
                                 .TextureOffset = 0u,
                                 .SamplerOffset = 16u },
    };
    if (runner.CheckOk(handleMatch, "the pair names the block and the offset of each handle"))
    {
        runner.CheckEqual(handleMatch->Emitted.SamplerTexturePairs, handlePairs,
                          "the pair names the block and the offset of each handle");
    }

    auto storedMismatch = [&](std::vector<ReflectedBinding> reflected)
    {
        std::vector<const ReflectedBinding*> pointers = PointersTo(reflected);
        return Mismatches(heapValidator.ValidateEntryPoint(handles, pointers, sink), BindingMismatchKind::StoredValue);
    };
    std::vector<ReflectedBinding> insideMember = MakeHandleReflection();
    std::get<lodestone::StoredValuePlacement>(insideMember[1].Placement).ByteOffset = 8u;
    runner.Check(storedMismatch(insideMember), "a stored value at a byte where no member starts is a mismatch");

    std::vector<ReflectedBinding> otherName = MakeHandleReflection();
    otherName[1].ShimMember = "other";
    runner.Check(storedMismatch(otherName), "a stored value of another member name than the member in the code is a mismatch");

    // the author's field name is not a member of the container struct that holds the value
    std::vector<ReflectedBinding> fieldNameOnly = MakeHandleReflection();
    fieldNameOnly[1].ShimMember.clear();
    runner.Check(storedMismatch(fieldNameOnly), "a stored value with no member name compares the field name, which is a mismatch"
                                                " here");

    std::vector<ReflectedBinding> notAHandle = MakeHandleReflection();
    notAHandle[1].ShimMember = "Scale";
    std::get<lodestone::StoredValuePlacement>(notAHandle[1].Placement).ByteOffset = 32u;
    runner.Check(storedMismatch(notAHandle), "a Handle stored value on a member that is not a uint2 is a mismatch");

    // the pointer form tests the same member against another type
    std::vector<ReflectedBinding> asPointer = MakeHandleReflection();
    std::get<lodestone::StoredValuePlacement>(asPointer[1].Placement).Kind = lodestone::PlacementKind::Pointer;
    runner.Check(storedMismatch(asPointer), "a Pointer stored value on a uint2 member is a mismatch");

    const std::vector<std::byte> constantIndexHandle =
        Assemble(Replace(MakeHandleFixture(k_HandleBodyDirect), "%heapImages %texIndex", "%heapImages %uint_0"));
    runner.Check(!constantIndexHandle.empty(), "the fixture with a constant heap index assembles");
    runner.CheckError(heapValidator.ReadEmittedCodeFacts(constantIndexHandle, sink),
                      CookError::ReflectionSamplerPairUnresolved,
                      "a heap index that is a constant and not a handle in a block fails with ReflectionSamplerPairUnresolved");
    const std::vector<std::byte> constantSamplerIndex =
        Assemble(Replace(MakeHandleFixture(k_HandleBodyDirect), "%heapSamplers %samplerIndex", "%heapSamplers %uint_0"));
    runner.CheckError(heapValidator.ReadEmittedCodeFacts(constantSamplerIndex, sink),
                      CookError::ReflectionSamplerPairUnresolved,
                      "the same holds for a sampler");

    const std::vector<std::byte> copiedHandles = Assemble(MakeHandleFixture(k_HandleBodyCopied));
    runner.Check(!copiedHandles.empty(), "the fixture with copied wrappers assembles");
    const CookResult<BindingComparison> copiedMatch = heapValidator.ValidateEntryPoint(copiedHandles, handlePointers, sink);
    runner.CheckOk(copiedMatch, "the copied fixture passes spirv-val");
    if (runner.CheckOk(copiedMatch, "a wrapper copied to a Function variable gives the same pair"))
    {
        runner.CheckEqual(copiedMatch->Emitted.SamplerTexturePairs, handlePairs,
                          "a wrapper copied to a Function variable gives the same pair");
    }

    runner.BeginSection("a device pointer in a block must be recorded as a stored value or a uniform member");
    const std::vector<std::byte> pointerBlock = Assemble(std::string{ k_PointerBlockCs });
    runner.Check(!pointerBlock.empty(), "the pointer block fixture assembles");

    auto pointerMismatches = [&](const std::vector<ReflectedBinding>& reflected)
    {
        std::vector<const ReflectedBinding*> pointers = PointersTo(reflected);
        const CookResult<BindingComparison> comparison = validator.ValidateEntryPoint(pointerBlock, pointers, sink);
        runner.CheckOk(comparison, "the pointer block fixture passes spirv-val");
        size_t count = 0u;
        if (comparison.has_value())
        {
            for (const lodestone::BindingMismatch& mismatch : comparison->Mismatches)
            {
                if (mismatch.Kind == BindingMismatchKind::StoredValue)
                {
                    ++count;
                }
            }
        }

        return count;
    };

    const std::vector<ReflectedBinding> geoOnly{ MakeReflected("geo", 0u, 0u, BindingKind::UniformBuffer,
                                                               ResourceShape::Invalid, ResourceAccess::ReadOnly) };
    runner.CheckEqual(pointerMismatches(geoOnly), 1u,
                      "a pointer in a nested struct of a block that no stored value or member records is a mismatch");

    const CookResult<BindingComparison> unrecorded = [&]
    {
        std::vector<const ReflectedBinding*> pointers = PointersTo(geoOnly);
        return validator.ValidateEntryPoint(pointerBlock, pointers, sink);
    }();
    if (unrecorded.has_value())
    {
        const auto found = std::ranges::find(unrecorded->Mismatches, BindingMismatchKind::StoredValue, &lodestone::BindingMismatch::Kind);
        runner.Check(found != unrecorded->Mismatches.end() &&
                         found->Emitted == "the code stores a pointer at offset 0, and the manifest records nothing there",
                     "the mismatch states the offset of the pointer");
    }

    std::vector<ReflectedBinding> withStored = geoOnly;
    withStored.push_back(MakePointerValue("buf", 0u));
    runner.CheckEqual(pointerMismatches(withStored), 0u, "a stored value at the offset of the pointer records it");

    std::vector<ReflectedBinding> storedElsewhere = geoOnly;
    storedElsewhere.push_back(MakePointerValue("buf", 16u));
    runner.Check(pointerMismatches(storedElsewhere) >= 1u, "a stored value at another offset does not record the pointer");

    std::vector<ReflectedBinding> withMember = geoOnly;
    withMember[0].UniformMembers.push_back(lodestone::ReflectedUniformMember{
        .Name = "buf", .Data = { .Offset = 0u, .Size = 8u, .ArrayCount = 1u } });
    runner.CheckEqual(pointerMismatches(withMember), 0u, "a uniform member at the offset records the author's own Ptr");

    runner.BeginSection("the stride of a stored pointer is compared with the ArrayStride of its type");
    const std::vector<std::byte> stridedPointer =
        Assemble(Replace(k_PointerBlockCs, "OpDecorate %Item Block", "OpDecorate %Item Block\n               OpDecorate %ptrItem ArrayStride 16"));
    runner.Check(!stridedPointer.empty(), "the fixture with an ArrayStride on the pointer type assembles");

    auto strideMismatches = [&](uint32_t cooked_stride)
    {
        ReflectedBinding stored = MakePointerValue("buf", 0u);
        stored.ElementStride = cooked_stride;
        const std::vector<ReflectedBinding> reflected{ geoOnly[0], stored };
        std::vector<const ReflectedBinding*> pointers = PointersTo(reflected);
        const CookResult<BindingComparison> comparison = validator.ValidateEntryPoint(stridedPointer, pointers, sink);
        runner.CheckOk(comparison, "the strided pointer fixture passes spirv-val");
        size_t count = 0u;
        if (comparison.has_value())
        {
            for (const lodestone::BindingMismatch& mismatch : comparison->Mismatches)
            {
                count += mismatch.Kind == BindingMismatchKind::StoredValue ? 1u : 0u;
            }
        }

        return count;
    };

    runner.CheckEqual(strideMismatches(16u), 0u, "a cooked stride equal to the ArrayStride of the code matches");
    runner.CheckEqual(strideMismatches(12u), 1u, "a cooked stride that differs from the ArrayStride of the code is a mismatch");

    // a pointer that the code never indexes has no stride to disagree with
    runner.CheckEqual(pointerMismatches(withStored), 0u, "a pointer type with no ArrayStride is not compared");

    return runner.Report();
}
