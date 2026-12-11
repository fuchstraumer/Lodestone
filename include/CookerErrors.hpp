#pragma once
#ifndef LODESTONE_ERRORS_HPP
#define LODESTONE_ERRORS_HPP
#include <cstdint>
#include <expected>
#include <string_view>

namespace lodestone
{

//NOLINTNEXTLINE(performance-enum-size)
enum class CookError : uint16_t
{
    Invalid = 0,
    Success = 1,
    GlobalSessionCreationFailed = 10,
    SessionCreationFailed = 11,
    ModuleLoadFailed = 12,
    EntryPointEnumerationFailed = 13,
    VariantModuleCreationFailed = 14,
    CompositeCreationFailed = 15,
    LinkFailed = 16,
    CodeGenerationFailed = 17,
    CompilerNotInitialized = 18,
    CompilerGlobalSessionCreationFailed = 19,
    FailedToLoadModuleDependencySource = 20,
    VariantNotCompiled = 21,
    TargetProfileNotFound = 22,
    WorkerSetupFailed = 23, // no worker could prepare its Slang session, so no variant of the batch compiled

    ReflectionUnavailable = 40,
    ReflectionMismatch = 41,
    ReflectionSizeUnresolved = 42,
    AttributeExpressionParseFailed = 43,
    AttributeExpressionUnknownSymbol = 44,
    AttributeExpressionDivideByZero = 45,
    AttributeExpressionOutOfRange = 46,
    PointerTypeNotSupported = 47, // tried to use pointer placements w unsupported target
    ReflectionCouldNotFindBufferElementLayout = 48,
    ReflectionUnsupportedBindingKind = 49,
    ReflectionSamplerPairUnresolved = 50, // a sampler and texture pair in the emitted code does not resolve to two used bindings
    SamplerPairsTargetMismatch = 51, // two profiles of one variant read different sampler and texture pairs
    EntryPointConstantsTooLarge = 52, // an entry point's push constant block is larger than its profile guarantees
    SourceFactsTargetMismatch = 53, // two profiles of one variant read different workgroup memory or portable capabilities
    CapabilityAxisInert = 54, // an axis of kind capability changes no capability name of any entry point
    CapabilityAxisInverted = 55, // the off value of a boolean capability axis needs a name that its on value does not
    ShimExternNotReflected = 56, // the source declares an extern struct of a shim interface that reflection does not find
    ShimFormUnavailable = 57, // the shim table has no implementation for the profile of the cook
    ShimExternInvalid = 58, // the type arguments of a shim extern are not plain type names, or do not match the interface
    CapabilityAxisNotNested = 59, // the capability names of an integer or enum capability axis do not grow with its declared values

    NoModulesSpecified = 60,
    NoOutputSpecified = 61,
    UnknownArgument = 62,
    MalformedArgument = 63,
    UnknownTargetProfile = 64,
    NoTargetSpecified = 65,
    HostNamespaceMissing = 66, // `--host-types` has no `--host-namespace`, or `--host-namespace` has no `--host-types`
    HostNamespaceInvalid = 67, // `--host-namespace` is not a C++ identifier or a `::` path of identifiers
    FloatingPointModeInvalid = 68, // `--fp-mode` is not `fast`, `default`, or `precise`
    OutputNameInvalid = 69, // `--output-name` is empty, is `.` or `..`, or contains `/`, `\`, or `:`

    PermutationSpaceNotFound = 80,
    PermutationValueNotInAxis = 81,
    PermutationAxisNotDeclared = 82,
    PermutationVariantIndexCollision = 83,
    PermutationConstraintForwardReference = 84,
    PermutationConstraintUnknownSymbol = 85,
    PermutationConstraintInvalidExpression = 86,
    PermutationConstraintEmptyRequireExpression = 87,
    PermutationVariantBudgetExceeded = 88,
    PermutationKeySpaceTooLarge = 89, // the key space for permutations exceeds the allowed limit (log2(i) < 64 (bits))

    LibraryRoundTripFailed = 90,
    CookNotDeterministic = 91,
    ModulePolicyViolated = 92,
    ManifestVariantWorkgroupSizeMismatch = 93,
    ManifestVariantSourceCodeMismatch = 94,
    ManifestMissingVariant = 95,
    ManifestVariantMissingEntryPoint = 96,
    ManifestVariantResourceVisibilityMismatch = 97,
    ManifestVariantResourceResolveOutOfRange = 98,
    ManifestVariantResourceBindingMismatch = 99,
    ManifestVertexInputMismatch = 100,
    ManifestColorTargetMismatch = 101,
    ManifestRasterStateMismatch = 102,
    ManifestAxisTooManyValues = 103, // a module axis holds more values than the 32-bit value mask can name
    ManifestModuleShapeMismatch = 104, // two profiles of one module disagree on its entry points or axes
    ManifestVariantKeyMismatch = 105, // a key decodes through the module axes to a different assignment
    ManifestDuplicateVariantKey = 106,
    ManifestVariantAxisMaskMismatch = 107,
    ManifestAxisDefaultMismatch = 108, // a module axis default reads back as a different value than the space declares
    ManifestAxisRelevanceMismatch = 109, // the axis relevance derived from the written manifest differs from the stored mask

    ManifestShaderLayoutVariantIndicesInvalid = 110,
    ManifestShaderLayoutVisiblityIndexInvalid = 111,
    ManifestShaderLayoutResourceListIndexInvalid = 112,
    ManifestSamplerPairMismatch = 113, // an entry point's sampler and texture pairs read back differently than the cook produced
    ManifestEntryPointConstantsMismatch = 114, // an entry point's constants read back differently than the cook produced
    ManifestFootprintAxesMismatch = 115, // a resource's footprint axes read back differently than the cook measured
    ManifestSourceFactsMismatch = 116, // a source's capabilities or workgroup memory read back differently than the cook read them

    OutputPathInvalid = 120,
    OutputPathTooLong = 121,
    OutputFileOpenFailed = 122,
    OutputWriteFailed = 123,
    ArtifactAlreadyWritten = 124,

    PolicyAxisNotDeclared = 130,
    PolicyValueNotInAxis = 131,
    PolicyCookIfInvalid = 132,
    PolicyDocumentLoadFailed = 133,
    PolicyInertAxisNotInertWhenCooked = 134,
    PolicyUnknownTargetName = 135,
    PolicyKeyConflict = 136, // two policy files set the same key
    PolicyAxisNotInterface = 137, // axes.<AXIS> names an axis the module does not declare, or an axis that is not an interface axis
    PolicyInterfaceTypeInvalid = 138, // a type from axes.<AXIS>.Types does not link or does not conform to the interface
    PolicyInterfaceTypeNameMismatch = 139, // Slang's name for a policy type differs from the policy string

    AxisDefaultMissing = 140, // the axis declaration has no initializer
    AxisDefaultUnreadable = 141, // the initializer could not be evaluated or resolved to a value
    AxisDefaultNotDeclared = 142, // the initializer is not one of the values the axis declares
    AxisDefaultMismatch = 143, // the source text and Slang reflection disagree on the initializer
    AxisDefaultAmbiguous = 144, // the module's sources declare the axis with two different initializers
    AxisKindUnknown = 145, // `ls_axis_kind` spells no axis kind

    DerivedConstantShadowsSymbol = 150, // a derived constant has the name of an axis or an extern constant
    DerivedConstantAmbiguous = 151, // two declarations of one name have different expressions
    DerivedConstantCycle = 152, // a derived constant reaches itself through the constants its expression uses
    DerivedConstantUnreadable = 153, // a derived constant that a size attribute reaches does not parse or evaluate

    ResourceRoleUnknown = 160, // a role name is not in the role table, or the attribute is empty
    ResourceRoleKindMismatch = 161, // a role is on a resource that is not a structured or raw storage buffer
    ResourceRoleStrideMismatch = 162, // the element stride, or the element count, does not fit the role
    ResourceRoleNeedsElementCount = 163, // a 4-byte stride needs `[ls_element_count]` to check an indirect role
    ResourceTagInvalid = 164, // a tag holds a character outside letters, digits, and `_.:-`, or the attribute is empty

    FootprintAxisUndeclared = 170, // an axis changes a resource's footprint, and no size attribute of it names that axis

    ShimStorageFormatMissing = 180, // a shim extern whose implementation takes a storage format has no `ls_storage_format`
    ShimStorageFormatAxisUnknown = 181, // `ls_storage_format` names no axis of the module's permutation space
    ShimStorageFormatAxisInvalid = 182, // the axis of `ls_storage_format` is not an ungated enum axis over `StorageFormat`
    ShimStoredValueUnsupported = 183, // a Handle or Pointer shim where the cooker cannot read it: an array, or a storage buffer
    ShimPointerAccessMismatch = 184, // the access of a Pointer shim's `Ptr` differs from the access of its interface
    ManifestBaseHashMismatch = 185, // an entry point instance's base hash read back differently than the cook computed it
    DeliveredFormExceedsBase = 186, // the delivered code needs a binding, pair, capability, or size that the base code does not
    ShimElementImplicitPadding = 187, // the scalar layout and the std430 layout of a shim buffer element type differ
    ShimElementTypeUnsupported = 188, // the element type of a shim buffer has no buffer layout: a resource, pointer, or unsized array
    HostTypeLayoutConflict = 189, // one host struct name and layout rule has two layouts, across variants, modules, or profiles
    HostTypeNameCollision = 190, // two names of a host header map to one C++ identifier
    HostTypeNotEmittable = 191, // a host struct has a member that no host type can mirror
    HostBindingNameCollision = 192, // two generated names of one host header namespace map to one C++ identifier
    ShimStorageFormatMismatch = 193, // the reflected image format of a storage shim differs from the format its implementation names

    SystemError = 200,
    DirectoryDoesNotExist = 201,
    DirectoryCouldNotBeCreated = 202,
    FileNotFound = 203,
    FileWriteFailed = 204,
    FromCharsFailed = 205,
    PermissionDenied = 206,
    FileAlreadyExists = 207,
    InvalidPath = 208,

    SlangErrors = 220,
    SlangCoreModuleLoadFailed = 221,
    SlangCoreModuleBuildFailed = 222,
    SlangGetAttributeValueStrFailed = 223,
    SlangGetSourceLocationFailed = 224,
    SlangGetVariableNameFailed = 225,
    SlangInvalidAttributesOnDecl = 226,
    SlangProgramLayoutNotFound = 227,
    SlangMultipleConformingInterfaces = 228,
    SlangNoConformingInterfaces = 229,
    SlangInterfaceHasResourceMember = 230,
    SlangCachedModuleWriteFailed = 231,
    SlangVaryingParameterHoldsResource = 232, // an entry point parameter that is not uniform holds a resource or a pointer
    SlangGenericInterfaceImpl = 233, // a generic type carries ls_axis_interface_impl, and the link line names no type arguments
    SlangEnumTagUnsupported = 234, // an enum axis case value has a scalar type or byte width that the decoder cannot read

    TargetValidatorUnavailable = 300,
    TargetValidationEntryPointParseFailed = 301,
    TargetValidationEntryPointInvalid = 302
};

constexpr bool operator!(CookError error) noexcept
{
    return error != CookError::Success;
}

constexpr bool IsSuccess(CookError error) noexcept
{
    return error == CookError::Success;
}

template<typename T>
using CookResult = std::expected<T, CookError>;

std::string_view ToString(CookError error) noexcept;

/** The value range that magic_enum reads names from for `CookError`. Its default is [-128, 127], and the widest error
 * is above 300. */
struct CookErrorEnumRange
{
    static constexpr int min = 0;
    static constexpr int max = 511;
    static constexpr bool is_flags = false;
};

/** magic_enum finds this declaration by argument-dependent lookup and reads its return type only, so it needs no
 * definition and no magic_enum include. It must be in this header: a specialization of `enum_range` in one source file
 * left every other file that instantiated magic_enum for `CookError` with the default range. The two instantiations
 * have one name, so the linker kept one of them, and in Debug `ToString` read the table with the default range and
 * returned an empty name for every error above 127. */
//NOLINTNEXTLINE(readability-identifier-naming)
CookErrorEnumRange magic_enum_define_range_adl(CookError error) noexcept;

} // namespace lodestone

#endif // !LODESTONE_ERRORS_HPP
