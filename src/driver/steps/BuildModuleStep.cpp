#include "driver/steps/BuildModuleStep.hpp"
#include "CookerErrors.hpp"
#include "Diagnostics.hpp"
#include "ShaderLibraryTypes.hpp"
#include "VulkanCapabilityTable.hpp"
#include "compile/RawLibrary.hpp"
#include "compile/SlangCompiler.hpp"
#include "driver/CookerOptions.hpp"
#include "driver/CookerSteps.hpp"
#include "driver/ParallelFor.hpp"
#include "emit/StageDump.hpp"
#include "model/CookedLibrary.hpp"
#include "model/ContentHash.hpp"
#include "model/DeliveredForm.hpp"
#include "model/ResolveStage.hpp"
#include "model/ShaderDataSchema.hpp"
#include "permute/PermutationAssignment.hpp"
#include "permute/PermutationSpace.hpp"
#include "magic_enum/magic_enum.hpp"
#include "target/TargetProfile.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace lodestone
{

namespace
{
    /** One form that the read pass compares with the reflection of its variant. */
    struct FormRead
    {
        const CompiledVariant* Variant{ nullptr };
        const CompiledEntryPoint* EntryPoint{ nullptr };
        EntryPointCode* Form{ nullptr };
        std::string_view FormName;
    };

    /** What one form read produced: the comparison outcome, and every record that the read and the comparison reported. */
    struct FormReadResult
    {
        CookResult<bool> Matched{ true };
        RecordingDiagnosticSink Diagnostics;
    };

    /** The forms of one environment that have the same code bytes. A hash picks the bucket, and a byte comparison decides. */
    struct CodeGroup
    {
        std::span<const std::byte> Code;
        std::vector<int32_t> Forms;
    };

    // lists the forms that the validator reads, variant by variant. `out_first_form` gets the index of the first form
    // of each variant, and one more entry at the end
    std::vector<FormRead> ListFormReads(std::span<CompiledVariant> variants, std::vector<int32_t>& out_first_form);
    // the groups are sorted with the largest code first, so the longest reads start first
    std::vector<CodeGroup> GroupFormsByCode(std::span<const FormRead> reads);
    // reads each distinct code once, in parallel. Each form then compares its group's read with its own reflection
    void ReadCodeGroups(const TargetProfile& target,
                        bool validate,
                        bool multithread,
                        std::span<const FormRead> reads,
                        std::span<const CodeGroup> groups,
                        std::span<FormReadResult> results);
    void ReadCodeGroup(const TargetProfile& target,
                       bool validate,
                       std::span<const FormRead> reads,
                       const CodeGroup& group,
                       std::span<FormReadResult> results);
    // reports the records of the forms of one variant in order, and stops at the first error. Returns the number of
    // entry points with a reflection mismatch
    CookResult<uint32_t> TakeVariantReads(const CompiledVariant& variant,
                                          std::span<const FormReadResult> results,
                                          DiagnosticSink& diagnostics);
    // compares one form with the read of its code. Returns false for a reflection mismatch, which it reports
    CookResult<bool> CompareParsedForm(const TargetProfile& target,
                                       bool validate,
                                       const ParsedEmittedCode& parsed,
                                       const FormRead& read,
                                       DiagnosticSink& diagnostics);
    void RecordVariantStatistics(const CompiledVariant& variant, CookStatistics& statistics);
    void ReportEntryPointReflection(const CompiledVariant& variant,
                                    size_t entry_point_index,
                                    DiagnosticSink& diagnostics);
    void ReportVariantIfRequested(const CookerOptions& options,
                                  const CompiledVariant& variant,
                                  DiagnosticSink& diagnostics);
    // maps placement pairs to positions in the used bindings. Pairs that do not resolve fail, since a dropped pair
    // would hide a sampler constraint
    CookError ResolveSamplerTexturePairs(const CompiledVariant& variant,
                                         const CompiledEntryPoint& entry_point,
                                         EntryPointCode& form,
                                         std::span<const SamplerTexturePlacement> placements,
                                         DiagnosticSink& diagnostics);
    // a vertex input that the code reads must be in reflection with the same type. A reflected input that the code does
    // not read is fine, since an optimizer can remove an input
    std::vector<BindingMismatch> CompareVertexInputs(std::span<const EmittedVertexInput> emitted,
                                                     std::span<const ReflectedVertexInput> reflected);
    // no block in the code means Slang removed unread data. A block that reflection does not state, or that covers
    // more bytes, is a mismatch
    CookError ReconcileEntryPointConstants(const TargetProfile& target,
                                           std::span<const ReflectedBinding> bindings,
                                           const CompiledEntryPoint& entry_point,
                                           EntryPointCode& form,
                                           std::optional<uint32_t> push_constant_extent,
                                           DiagnosticSink& diagnostics);
    // the code decides which bindings an entry point uses: an optimizer removes bindings after Slang's metadata
    // marks them used. Removes each bound binding the code does not declare, and each value stored in it
    void KeepDeclaredBindings(std::span<const ReflectedBinding> bindings,
                              EntryPointCode& form,
                              std::span<const std::pair<uint32_t, uint32_t>> declared_placements);
    CookError ApplyEmittedCodeFacts(const TargetProfile& target,
                                    const CompiledVariant& variant,
                                    const CompiledEntryPoint& entry_point,
                                    EntryPointCode& form,
                                    const EmittedCodeFacts& facts,
                                    DiagnosticSink& diagnostics);
    // a storage texture with no [format] has no reflected format, and the code states one: WGSL always, and SPIR-V
    // unless the image is written with no format
    std::vector<CodeStorageFormat> ReadStorageFormatsFromCode(std::span<const ReflectedBinding> bindings,
                                                              std::span<const uint32_t> used_binding_indices,
                                                              std::span<const EmittedStorageFormat> declared);
    // moves the formats that the forms read into the bindings of the variant. Two forms that state different formats
    // for one binding fail
    CookError ResolveStorageFormatsFromCode(CompiledVariant& variant, DiagnosticSink& diagnostics);
    // warns once for each (entry point, binding) when the SPIR-V code needs a without-format capability because a
    // storage texture has no format. reported holds the messages of earlier variants of the module
    void ReportStorageTexturesWithoutFormat(const CompiledVariant& variant,
                                            std::string_view module_name,
                                            std::set<std::string>& reported,
                                            DiagnosticSink& diagnostics);
    void ReportUnreferencedBindings(const CompiledVariant& variant, DiagnosticSink& diagnostics);
    [[nodiscard]] CookError RecordFootprintDeclarations(InternedModule& interned_module,
                                                        const RawVariant& raw,
                                                        const DerivedConstantTable& derived_constants,
                                                        DiagnosticSink& sink)
    {
        if (interned_module.Space == nullptr)
        {
            return CookError::Success;
        }

        std::vector<FootprintAxisDeclaration>& declarations = interned_module.FootprintDeclarations;
        for (const RawSizeAttribute& attribute : raw.SizeAttributes)
        {
            const RawBinding& binding = raw.Bindings[attribute.BindingIndex];
            const auto position = std::ranges::lower_bound(declarations,
                                                           std::tie(binding.ScopeName, binding.Name),
                                                           std::less{},
                                                           [](const FootprintAxisDeclaration& entry)
                                                           { return std::tie(entry.ScopeName, entry.Name); });
            if (position != declarations.end() && position->ScopeName == binding.ScopeName &&
                position->Name == binding.Name)
            {
                continue;
            }

            CookResult<std::vector<uint32_t>> axes = CollectDeclaredFootprintAxes(raw,
                                                                                 attribute.BindingIndex,
                                                                                 interned_module.Space->Axes(),
                                                                                 derived_constants,
                                                                                 sink);
            if (!axes)
            {
                return axes.error();
            }

            declarations.insert(position,
                                FootprintAxisDeclaration{ .ScopeName = binding.ScopeName,
                                                          .Name = binding.Name,
                                                          .Axes = std::move(axes.value()) });
        }

        return CookError::Success;
    }

    [[nodiscard]] CookResult<CookStatistics> CompileModuleVariants(const SharedCookState& shared_state,
                                                                   const TargetProfile& target,
                                                                   SlangCompiler& compiler,
                                                                   const VariantSet& variant_set,
                                                                   InternedModule& interned_module,
                                                                   RawModule& raw_module,
                                                                   const DerivedConstantTable& derived_constants,
                                                                   std::vector<CompiledVariant>& out_module_variants,
                                                                   PhaseTimings& phase_timings);
    // names the module file, the target, and the variant, as the record that caused the failure can name none
    [[nodiscard]] CookError ReportVariantFailure(const SharedCookState& shared_state,
                                                 const TargetProfile& target,
                                                 std::string_view module_name,
                                                 const VariantDescriptor& variant,
                                                 CookError error);

}

CookResult<BuiltModule> BuildModuleStep::operator()(const SharedCookState& shared_state,
                                                    const std::string_view& module_name,
                                                    const std::string_view& target_name,
                                                    SlangCompiler* compiler,
                                                    const PermutationSpace& space,
                                                    const VariantSet& variants) const
{
    PhaseTimings localTimings{};
    InternedModule internedModule;

    if (!shared_state.Options.DedupeEnabled)
    {
        internedModule.DisableDedupe();
    }

    internedModule.Name = module_name;
    internedModule.Space = &space;
    internedModule.SpaceSize = variants.SpaceSize;
    internedModule.VariantKeys = variants.Variants |
                                 std::views::transform(&VariantDescriptor::Key) |
                                 std::ranges::to<std::vector>();

    std::vector<CompiledVariant> compiledVariants;
    compiledVariants.reserve(variants.Variants.size());

    const std::chrono::steady_clock::time_point rawStart = std::chrono::steady_clock::now();
    CookResult<RawModule> rawModuleResult = compiler->PrepareRawModule(space);
    const std::chrono::steady_clock::time_point rawEnd = std::chrono::steady_clock::now();
    if (!rawModuleResult)
    {
        return std::unexpected(rawModuleResult.error());
    }
    const std::chrono::duration<double, std::milli> rawElapsed = rawEnd - rawStart;
    localTimings.Stage3_CompileMs += rawElapsed.count();

    RawModule rawModule{ std::move(*rawModuleResult) };
    CookResult<TargetProfile> targetProfileResult = FindTargetProfile(target_name);
    if (!targetProfileResult)
    {
        // this should not happen, since bootstrap looks it up too, but I've been wrong before
        return std::unexpected(targetProfileResult.error());
    }

    const std::chrono::steady_clock::time_point dConstStart = std::chrono::steady_clock::now();
    const CookResult<DerivedConstantTable> derivedConstants =
        MakeDerivedConstantTable(rawModule.DerivedConstants, space.Axes(), rawModule.ExternDefaults, *shared_state.Diagnostics);
    const std::chrono::steady_clock::time_point dConstEnd = std::chrono::steady_clock::now();
    if (!derivedConstants)
    {
        const std::string errStr = std::format("module '{}' failed: {}", module_name, ToString(derivedConstants.error()));
        return std::unexpected(ReportError(*shared_state.Diagnostics, derivedConstants.error(), errStr));
    }
    const std::chrono::duration<double, std::milli> dConstElapsed = dConstEnd - dConstStart;
    localTimings.Stage4_ResolveMs += dConstElapsed.count();

    CookResult<CookStatistics> compileVariantsResult = CompileModuleVariants(shared_state,
                                                                             *targetProfileResult,
                                                                             *compiler,
                                                                             variants,
                                                                             internedModule,
                                                                             rawModule,
                                                                             derivedConstants.value(),
                                                                             compiledVariants,
                                                                             localTimings);

    if (!compileVariantsResult)
    {
        return std::unexpected(compileVariantsResult.error());
    }

    // dump rawModule, not rawModuleResult: the move above empties it
    std::optional<std::string> rawModuleDump = std::nullopt;
    if (IsStageDumpRequested(shared_state.Options, StageDumpKind::Raw))
    {
        rawModuleDump = DumpRawModule(rawModule);
    }

    std::optional<std::string> resolvedModuleDump = std::nullopt;
    if (IsStageDumpRequested(shared_state.Options, StageDumpKind::Resolved))
    {
        resolvedModuleDump = DumpResolvedModule(module_name, compiledVariants);
    }

    std::optional<std::string> internedModuleDump = std::nullopt;
    if (IsStageDumpRequested(shared_state.Options, StageDumpKind::Interned))
    {
        internedModuleDump = DumpInternedModule(internedModule);
    }

    AddPhaseTimings(localTimings);

    return BuiltModule{
        .Module = std::move(internedModule),
        .CompiledVariants = std::move(compiledVariants),
        .RawModuleDump = std::move(rawModuleDump),
        .ResolvedModuleDump = std::move(resolvedModuleDump),
        .InternedModuleDump = std::move(internedModuleDump),
        .Statistics = *compileVariantsResult
    };
}

namespace
{

    void RecordVariantStatistics(const CompiledVariant& variant, CookStatistics& statistics)
    {
        std::atomic_ref<uint32_t> variantsCompiledRef(statistics.VariantsCompiled);
        std::atomic_ref<uint32_t> entryPointsCompiledRef(statistics.EntryPointsCompiled);
        std::atomic_ref<size_t> totalSourceBytesRef(statistics.TotalSourceBytes);

        ++variantsCompiledRef;
        entryPointsCompiledRef += static_cast<uint32_t>(variant.EntryPoints.size());

        for (const CompiledEntryPoint& entryPoint : variant.EntryPoints)
        {
            totalSourceBytesRef += entryPoint.Delivered.Code.size();
        }
    }

    void ReportEntryPointReflection(const CompiledVariant& variant,
                                    size_t entry_point_index,
                                    DiagnosticSink& diagnostics)
    {
        const CompiledEntryPoint& entryPoint = variant.EntryPoints[entry_point_index];
        const std::string entryPointInfoStr = std::format("  {}{} [{}] workgroup {}x{}x{}",
                                                          entryPoint.Name,
                                                          entryPoint.VariantSuffix,
                                                          ToString(entryPoint.Reflection.Stage),
                                                          entryPoint.Reflection.Workgroup.X,
                                                          entryPoint.Reflection.Workgroup.Y,
                                                          entryPoint.Reflection.Workgroup.Z);
        ReportInfo(diagnostics, entryPointInfoStr);

        for (const ResolvedBindingView& resolved : BuildEntryPointLayoutView(variant, entry_point_index))
        {
            const std::string bindingInfoStr = std::format("    {}{}",
                                                           DescribeBinding(*resolved.Resource),
                                                           DescribeFootprint(*resolved.Footprint));
            ReportInfo(diagnostics, bindingInfoStr);

            const std::string members = DescribeUniformMembers(*resolved.Resource);
            if (!members.empty())
            {
                ReportInfo(diagnostics, members);
            }
        }

        const std::string raster = DescribeRasterState(entryPoint.Reflection.Raster);
        if (!raster.empty())
        {
            ReportInfo(diagnostics, raster);
        }
    }

    void ReportVariantIfRequested(const CookerOptions& options,
                                  const CompiledVariant& variant,
                                  DiagnosticSink& diagnostics)
    {
        if (!options.ReportReflection)
        {
            return;
        }

        ReportInfo(diagnostics, std::format("variant [{}]", variant.VariantDescription));
        for (size_t i = 0u; i < variant.EntryPoints.size(); ++i)
        {
            ReportEntryPointReflection(variant, i, diagnostics);
        }
    }

    std::vector<FormRead> ListFormReads(std::span<CompiledVariant> variants, std::vector<int32_t>& out_first_form)
    {
        std::vector<FormRead> reads;
        out_first_form.reserve(variants.size() + 1u);
        for (CompiledVariant& variant : variants)
        {
            out_first_form.push_back(static_cast<int32_t>(reads.size()));
            for (CompiledEntryPoint& entryPoint : variant.EntryPoints)
            {
                reads.push_back(FormRead{ .Variant = &variant,
                                          .EntryPoint = &entryPoint,
                                          .Form = &entryPoint.Delivered,
                                          .FormName = "delivered" });
                if (entryPoint.Base.has_value())
                {
                    reads.push_back(FormRead{ .Variant = &variant,
                                              .EntryPoint = &entryPoint,
                                              .Form = &*entryPoint.Base,
                                              .FormName = "base" });
                }
            }
        }
        out_first_form.push_back(static_cast<int32_t>(reads.size()));

        return reads;
    }

    std::vector<CodeGroup> GroupFormsByCode(std::span<const FormRead> reads)
    {
        std::vector<CodeGroup> groups;
        std::unordered_map<ContentHashValue, std::vector<size_t>> buckets;
        buckets.reserve(reads.size());

        for (auto&& [formIndex, read] : std::views::enumerate(reads))
        {
            const std::span<const std::byte> code = read.Form->Code;
            std::vector<size_t>& bucket = buckets[HashBytes(code)];
            const auto match = std::ranges::find_if(bucket,
                                                    [&groups, code](size_t group_index)
                                                    { return std::ranges::equal(groups[group_index].Code, code); });
            if (match != bucket.end())
            {
                groups[*match].Forms.push_back(static_cast<int32_t>(formIndex));
                continue;
            }

            bucket.push_back(groups.size());
            groups.push_back(CodeGroup{ .Code = code, .Forms = { static_cast<int32_t>(formIndex) } });
        }

        std::ranges::stable_sort(groups, std::greater{}, [](const CodeGroup& group) { return group.Code.size(); });

        return groups;
    }

    void ReadCodeGroups(const TargetProfile& target,
                        bool validate,
                        bool multithread,
                        std::span<const FormRead> reads,
                        std::span<const CodeGroup> groups,
                        std::span<FormReadResult> results)
    {
        auto readGroup = [&](int32_t group_index)
        {
            ReadCodeGroup(target, validate, reads, groups[static_cast<size_t>(group_index)], results);
        };

        ParallelFor(static_cast<int32_t>(groups.size()), multithread, readGroup);
    }

    void ReadCodeGroup(const TargetProfile& target,
                       bool validate,
                       std::span<const FormRead> reads,
                       const CodeGroup& group,
                       std::span<FormReadResult> results)
    {
        RecordingDiagnosticSink parseSink;
        const CookResult<std::unique_ptr<const ParsedEmittedCode>> parsed =
            target.Validator->ParseEmittedCode(group.Code, validate, parseSink);
        const RecordingDiagnosticSink& parseRecords = parseSink;

        for (const int32_t formIndex : group.Forms)
        {
            FormReadResult& result = results[static_cast<size_t>(formIndex)];
            for (const Diagnostic& record : parseRecords.Records())
            {
                result.Diagnostics.Report(record);
            }

            result.Matched = parsed ? CompareParsedForm(target,
                                                        validate,
                                                        **parsed,
                                                        reads[static_cast<size_t>(formIndex)],
                                                        result.Diagnostics)
                                    : CookResult<bool>{ std::unexpected(parsed.error()) };
        }
    }

    CookResult<uint32_t> TakeVariantReads(const CompiledVariant& variant,
                                          std::span<const FormReadResult> results,
                                          DiagnosticSink& diagnostics)
    {
        // a target with no validator reads nothing
        if (results.empty())
        {
            return 0u;
        }

        uint32_t mismatchCount = 0u;
        size_t position = 0u;
        for (const CompiledEntryPoint& entryPoint : variant.EntryPoints)
        {
            const size_t formCount = entryPoint.Base.has_value() ? 2u : 1u;
            bool matched = true;
            for (const FormReadResult& result : results.subspan(position, formCount))
            {
                for (const Diagnostic& record : result.Diagnostics.Records())
                {
                    diagnostics.Report(record);
                }

                if (!result.Matched)
                {
                    return std::unexpected(result.Matched.error());
                }
                matched = matched && *result.Matched;
            }

            position += formCount;
            mismatchCount += matched ? 0u : 1u;
        }

        return mismatchCount;
    }

    CookResult<bool> CompareParsedForm(const TargetProfile& target,
                                       bool validate,
                                       const ParsedEmittedCode& parsed,
                                       const FormRead& read,
                                       DiagnosticSink& diagnostics)
    {
        const CompiledVariant& variant = *read.Variant;
        const CompiledEntryPoint& entry_point = *read.EntryPoint;
        EntryPointCode& form = *read.Form;

        if (!validate)
        {
            KeepDeclaredBindings(variant.Bindings, form, parsed.Facts.DeclaredPlacements);
            const CookError applied = ApplyEmittedCodeFacts(target, variant, entry_point, form, parsed.Facts, diagnostics);
            if (applied != CookError::Success)
            {
                return std::unexpected(applied);
            }

            return true;
        }

        auto extractBinding = [&variant](const uint32_t binding_index) -> const ReflectedBinding*
        {
            return &variant.Bindings[binding_index];
        };

        std::vector<const ReflectedBinding*> used = form.UsedBindingIndices |
                                                    std::views::transform(extractBinding) |
                                                    std::ranges::to<std::vector>();

        BindingComparison comparison = target.Validator->CompareEmittedCode(parsed, used, diagnostics);

        // a reflected binding that the code does not declare is unused, and leaves the visibility below
        std::erase_if(comparison.Mismatches, [](const BindingMismatch& mismatch)
        {
            return mismatch.Kind == BindingMismatchKind::ReflectedOnly;
        });

        comparison.Mismatches.append_range(
            CompareVertexInputs(comparison.Emitted.VertexInputs, entry_point.Reflection.Raster.VertexInputs));
        comparison.Mismatches.append_range(
            CompareWorkgroupSize(comparison.Emitted.Workgroup, entry_point.Reflection.Workgroup));

        if (!comparison.Matches())
        {
            std::string warningStr = std::format("REFLECTION MISMATCH in {}{} ({}) for target {}, {} form:",
                                                 entry_point.Name,
                                                 entry_point.VariantSuffix,
                                                 variant.VariantDescription,
                                                 target.Name,
                                                 read.FormName);
            for (const BindingMismatch& mismatch : comparison.Mismatches)
            {
                warningStr += '\n';
                warningStr += FormatBindingMismatch(mismatch);
            }

            ReportWarning(diagnostics, warningStr);

            return false;
        }

        KeepDeclaredBindings(variant.Bindings, form, comparison.Emitted.DeclaredPlacements);

        const CookError applied = ApplyEmittedCodeFacts(target, variant, entry_point, form, comparison.Emitted, diagnostics);
        if (applied != CookError::Success)
        {
            return std::unexpected(applied);
        }

        return true;
    }

    std::vector<BindingMismatch> CompareVertexInputs(std::span<const EmittedVertexInput> emitted,
                                                     std::span<const ReflectedVertexInput> reflected)
    {
        auto typeText = [](VertexScalarType scalar_type, uint32_t component_count)
        {
            return std::format("{}x{}", ToString(scalar_type), component_count);
        };

        std::vector<BindingMismatch> mismatches;
        for (const EmittedVertexInput& input : emitted)
        {
            const auto match = std::ranges::find(reflected, input.Location, [](const ReflectedVertexInput& entry)
                                                 { return entry.Data.Location; });
            const bool found = match != reflected.end();
            const bool agrees = found && input.ScalarType != VertexScalarType::Invalid &&
                                match->Data.ScalarType == input.ScalarType &&
                                match->Data.ComponentCount == input.ComponentCount;
            if (agrees)
            {
                continue;
            }

            mismatches.push_back(BindingMismatch{
                .Kind = BindingMismatchKind::VertexInput,
                .Binding = input.Location,
                .Emitted = typeText(input.ScalarType, input.ComponentCount),
                .Reflected = found ? typeText(match->Data.ScalarType, match->Data.ComponentCount) : std::string{} });
        }

        return mismatches;
    }

    void KeepDeclaredBindings(std::span<const ReflectedBinding> bindings,
                              EntryPointCode& form,
                              std::span<const std::pair<uint32_t, uint32_t>> declared_placements)
    {
        std::vector<uint32_t>& used = form.UsedBindingIndices;
        EntryPointConstants& constants = form.Constants;
        const std::optional<uint32_t> constantsBuffer =
            constants.Delivery == EntryPointConstantsDelivery::UniformBuffer ? std::optional{ used[constants.Binding] }
                                                                             : std::nullopt;

        auto isDeclared = [declared_placements](uint32_t group, uint32_t binding)
        {
            return std::ranges::find(declared_placements, std::pair{ group, binding }) != declared_placements.end();
        };

        auto erasePredicate = [&](uint32_t binding_index)
        {
            const ResourcePlacement& placement = bindings[binding_index].Placement;

            if (const BoundPlacement* bound = GetBoundPlacement(placement))
            {
                return !isDeclared(bound->Group, bound->Binding);
            }

            const StoredValuePlacement* stored = GetStoredValuePlacement(placement);

            return stored != nullptr &&
                   stored->Container == StoredValueContainer::UniformBuffer &&
                   !isDeclared(stored->Block.Group, stored->Block.Binding);
        };

        std::erase_if(used, erasePredicate);

        if (!constantsBuffer)
        {
            return;
        }

        // the constants name their buffer by position, so a removal before it moves it
        const auto position = std::ranges::find(used, *constantsBuffer);
        if (position == used.end())
        {
            constants = EntryPointConstants{};
            return;
        }
        constants.Binding = static_cast<uint32_t>(std::distance(used.begin(), position));
    }

    /** Drops the names the profile's Vulkan version enables alone, such as `Shader`. */
    std::vector<std::string> WithoutGuaranteedCapabilities(const TargetProfile& target,
                                                           std::span<const std::string> names)
    {
        std::vector<std::string> kept;
        kept.reserve(names.size());
        for (const std::string& name : names)
        {
            const std::optional<vulkan::CapabilityEntry> entry =
                target.VulkanApiVersion == 0u ? std::nullopt : vulkan::FindCapability(name);
            const bool guaranteed =
                entry && entry->CoreVersion != 0u && entry->CoreVersion <= target.VulkanApiVersion;
            if (!guaranteed)
            {
                kept.push_back(name);
            }
        }
        return kept;
    }

    CookError ApplyEmittedCodeFacts(const TargetProfile& target,
                                    const CompiledVariant& variant,
                                    const CompiledEntryPoint& entry_point,
                                    EntryPointCode& form,
                                    const EmittedCodeFacts& facts,
                                    DiagnosticSink& diagnostics)
    {
        if (!facts.EntryPointName.empty() && facts.EntryPointName != entry_point.Name)
        {
            return ReportError(diagnostics,
                               CookError::ReflectionMismatch,
                               std::format("{}{} for target {}: the code names its entry point '{}'",
                                           entry_point.Name,
                                           entry_point.VariantSuffix,
                                           target.Name,
                                           facts.EntryPointName));
        }

        form.CodeFacts = SourceCodeFacts{
            .CapabilityNames = WithoutGuaranteedCapabilities(target, facts.CapabilityNames),
            .WorkgroupMemoryBytes = facts.WorkgroupMemoryBytes
        };

        // the code decides the size: reflection reports 0 for an expression of link-time constants
        if (facts.Workgroup.has_value())
        {
            form.Workgroup = *facts.Workgroup;
        }

        form.CodeStorageFormats = ReadStorageFormatsFromCode(variant.Bindings, form.UsedBindingIndices, facts.StorageFormats);

        const CookError resolved = ResolveSamplerTexturePairs(variant,
                                                              entry_point,
                                                              form,
                                                              facts.SamplerTexturePairs,
                                                              diagnostics);
        if (resolved != CookError::Success)
        {
            return resolved;
        }

        return ReconcileEntryPointConstants(target, variant.Bindings, entry_point, form, facts.PushConstantExtent, diagnostics);
    }

    std::vector<CodeStorageFormat> ReadStorageFormatsFromCode(std::span<const ReflectedBinding> bindings,
                                                              std::span<const uint32_t> used_binding_indices,
                                                              std::span<const EmittedStorageFormat> declared)
    {
        std::vector<CodeStorageFormat> formats;
        for (const uint32_t bindingIndex : used_binding_indices)
        {
            const ReflectedBinding& binding = bindings[bindingIndex];
            const BoundPlacement* placement = GetBoundPlacement(binding.Placement);
            if (binding.Kind != BindingKind::StorageTexture || binding.StorageFormat != TextureFormat::Invalid ||
                placement == nullptr)
            {
                continue;
            }

            const auto found = std::ranges::find_if(declared,
                                                    [placement](const EmittedStorageFormat& entry)
                                                    { return entry.Group == placement->Group && entry.Binding == placement->Binding; });
            if (found != declared.end())
            {
                formats.push_back(CodeStorageFormat{ .BindingIndex = bindingIndex, .Format = found->Format });
            }
        }

        return formats;
    }

    CookError ResolveStorageFormatsFromCode(CompiledVariant& variant, DiagnosticSink& diagnostics)
    {
        for (CompiledEntryPoint& entryPoint : variant.EntryPoints)
        {
            for (EntryPointCode* form : { &entryPoint.Delivered, entryPoint.Base.has_value() ? &*entryPoint.Base : nullptr })
            {
                if (form == nullptr)
                {
                    continue;
                }

                for (const CodeStorageFormat& stated : form->CodeStorageFormats)
                {
                    ReflectedBinding& binding = variant.Bindings[stated.BindingIndex];
                    if (binding.StorageFormat != TextureFormat::Invalid && binding.StorageFormat != stated.Format)
                    {
                        return ReportError(diagnostics,
                                           CookError::ReflectionMismatch,
                                           std::format("{}{} [{}]: {}.{} is a storage texture with no [format], and the code "
                                                       "of two entry points states {} and {}",
                                                       entryPoint.Name,
                                                       entryPoint.VariantSuffix,
                                                       variant.VariantDescription,
                                                       binding.ScopeName,
                                                       binding.Name,
                                                       magic_enum::enum_name(binding.StorageFormat),
                                                       magic_enum::enum_name(stated.Format)));
                    }

                    binding.StorageFormat = stated.Format;
                }

                form->CodeStorageFormats.clear();
            }
        }

        return CookError::Success;
    }

    void ReportStorageTexturesWithoutFormat(const CompiledVariant& variant,
                                            std::string_view module_name,
                                            std::set<std::string>& reported,
                                            DiagnosticSink& diagnostics)
    {
        for (const CompiledEntryPoint& entryPoint : variant.EntryPoints)
        {
            const std::vector<std::string>& capabilities = entryPoint.Delivered.CodeFacts.CapabilityNames;
            const bool needsWithoutFormat = std::ranges::contains(capabilities, "StorageImageReadWithoutFormat") ||
                                            std::ranges::contains(capabilities, "StorageImageWriteWithoutFormat");
            if (!needsWithoutFormat)
            {
                continue;
            }

            for (const uint32_t bindingIndex : entryPoint.Delivered.UsedBindingIndices)
            {
                const ReflectedBinding& binding = variant.Bindings[bindingIndex];
                if (binding.Kind != BindingKind::StorageTexture || binding.StorageFormat != TextureFormat::Invalid)
                {
                    continue;
                }

                std::string message =
                    std::format("{}: entry point {} needs the capabilities StorageImageReadWithoutFormat or "
                                "StorageImageWriteWithoutFormat, because the storage texture {} has no format. "
                                "Add [format(...)] to the texture to remove the need",
                                module_name,
                                entryPoint.Name,
                                DescribeBinding(binding));
                if (reported.insert(message).second)
                {
                    ReportWarning(diagnostics, std::move(message));
                }
            }
        }
    }

    CookError ReconcileEntryPointConstants(const TargetProfile& target,
                                           std::span<const ReflectedBinding> bindings,
                                           const CompiledEntryPoint& entry_point,
                                           EntryPointCode& form,
                                           std::optional<uint32_t> push_constant_extent,
                                           DiagnosticSink& diagnostics)
    {
        EntryPointConstants& constants = form.Constants;
        const bool reflected = constants.Delivery == EntryPointConstantsDelivery::PushConstant;
        if (!push_constant_extent)
        {
            if (reflected)
            {
                constants = EntryPointConstants{};
                auto erasePredicate = [&](uint32_t binding_index)
                {
                    const StoredValuePlacement* stored = GetStoredValuePlacement(bindings[binding_index].Placement);
                    return stored != nullptr && stored->Container == StoredValueContainer::PushConstants;
                };

                // a value stored in push constants that the code removed is not visible either
                std::erase_if(form.UsedBindingIndices, erasePredicate);
            }

            return CookError::Success;
        }

        if (!reflected || *push_constant_extent > constants.ByteSize)
        {
            const std::string errStr = std::format(
                "REFLECTION MISMATCH in {}{} for target {}: the code declares a push constant block of {} bytes, "
                "and reflection states {}",
                entry_point.Name,
                entry_point.VariantSuffix,
                target.Name,
                *push_constant_extent,
                reflected ? std::format("{} bytes", constants.ByteSize) : std::string{ "none" });
            return ReportError(diagnostics, CookError::ReflectionMismatch, errStr);
        }

        if (constants.ByteSize > target.MaxPushConstantBytes)
        {
            const std::string errStr = std::format(
                "entry point {}{} for target {} has a push constant block of {} bytes, and every device of the "
                "target supports only {}. Move part of the data into a buffer",
                entry_point.Name,
                entry_point.VariantSuffix,
                target.Name,
                constants.ByteSize,
                target.MaxPushConstantBytes);
            return ReportError(diagnostics, CookError::EntryPointConstantsTooLarge, errStr);
        }

        return CookError::Success;
    }

    CookError ResolveSamplerTexturePairs(const CompiledVariant& variant,
                                         const CompiledEntryPoint& entry_point,
                                         EntryPointCode& form,
                                         std::span<const SamplerTexturePlacement> placements,
                                         DiagnosticSink& diagnostics)
    {
        const std::vector<uint32_t>& used = form.UsedBindingIndices;

        // `None` names a bound binding. Any other container names the handle stored at the offset in that container
        auto matches = [](const ReflectedBinding& candidate,
                          StoredValueContainer container,
                          uint32_t group,
                          uint32_t binding,
                          uint32_t offset)
        {
            if (container == StoredValueContainer::None)
            {
                const BoundPlacement* bound = GetBoundPlacement(candidate.Placement);
                return bound != nullptr && bound->Group == group && bound->Binding == binding;
            }

            const StoredValuePlacement* stored = GetStoredValuePlacement(candidate.Placement);
            return stored != nullptr && stored->Container == container && stored->Block.Group == group &&
                   stored->Block.Binding == binding && stored->ByteOffset == offset;
        };

        auto findPosition = [&](StoredValueContainer container,
                                uint32_t group,
                                uint32_t binding,
                                uint32_t offset,
                                BindingKind kind) -> std::optional<uint32_t>
        {
            for (size_t position = 0u; position < used.size(); ++position)
            {
                const ReflectedBinding& candidate = variant.Bindings[used[position]];
                if (matches(candidate, container, group, binding, offset))
                {
                    return candidate.Kind == kind ? std::optional<uint32_t>{ static_cast<uint32_t>(position) }
                                                  : std::nullopt;
                }
            }

            return std::nullopt;
        };

        std::vector<SamplerTexturePair> pairs;
        pairs.reserve(placements.size());
        for (const SamplerTexturePlacement& placement : placements)
        {
            const std::optional<uint32_t> texture = findPosition(placement.TextureContainer,
                                                                 placement.TextureGroup,
                                                                 placement.TextureBinding,
                                                                 placement.TextureOffset,
                                                                 BindingKind::Texture);
            const std::optional<uint32_t> sampler = findPosition(placement.SamplerContainer,
                                                                 placement.SamplerGroup,
                                                                 placement.SamplerBinding,
                                                                 placement.SamplerOffset,
                                                                 BindingKind::Sampler);

            if (!texture || !sampler)
            {
                const std::string errStr =
                    std::format("{}{} ({}): the emitted code samples the texture at ({}, {}) with the sampler at "
                                "({}, {}), and reflection has no used {} at that placement",
                                entry_point.Name,
                                entry_point.VariantSuffix,
                                variant.VariantDescription,
                                placement.TextureGroup,
                                placement.TextureBinding,
                                placement.SamplerGroup,
                                placement.SamplerBinding,
                                !texture ? "texture" : "sampler");
                return ReportError(diagnostics, CookError::ReflectionSamplerPairUnresolved, errStr);
            }
            
            pairs.push_back(SamplerTexturePair{ .Texture = *texture, .Sampler = *sampler });
        }

        std::ranges::sort(pairs);

        const auto duplicates = std::ranges::unique(pairs);
        pairs.erase(duplicates.begin(), duplicates.end());
        
        form.SamplerTexturePairs = std::move(pairs);

        return CookError::Success;
    }

    void ReportUnreferencedBindings(const CompiledVariant& variant, DiagnosticSink& diagnostics)
    {
        std::vector<uint8_t> used(variant.Bindings.size(), uint8_t{ 0 });
        for (const CompiledEntryPoint& entryPoint : variant.EntryPoints)
        {
            for (const auto& bindingIndex : entryPoint.Delivered.UsedBindingIndices)
            {
                used[bindingIndex] = static_cast<uint8_t>(true);
            }
        }

        for (const auto [index, isUsed] : std::views::enumerate(used))
        {
            if (!static_cast<bool>(isUsed))
            {
                ReportWarning(diagnostics,
                              std::format("unreferenced binding in [{}]: {} is declared but no entrypoint reads it",
                                variant.VariantDescription,
                                DescribeBinding(variant.Bindings[static_cast<size_t>(index)])));
            }
        }
    }

    [[nodiscard]] CookResult<CookStatistics> CompileModuleVariants(const SharedCookState& shared_state,
                                                                   const TargetProfile& target,
                                                                   SlangCompiler& compiler,
                                                                   const VariantSet& variant_set,
                                                                   InternedModule& interned_module,
                                                                   RawModule& raw_module,
                                                                   const DerivedConstantTable& derived_constants,
                                                                   std::vector<CompiledVariant>& out_module_variants,
                                                                   PhaseTimings& phase_timings)
    {
        const bool keepRawVariants = IsStageDumpRequested(shared_state.Options, StageDumpKind::Raw);
        const bool reportReflection = shared_state.Options.ReportReflection;
        CookStatistics localStats{};

        const std::chrono::steady_clock::time_point compileStart = std::chrono::steady_clock::now();
        auto compileResultsList = compiler.Compile(variant_set.Variants, *shared_state.Diagnostics);
        const std::chrono::steady_clock::time_point compileEnd = std::chrono::steady_clock::now();
        const std::chrono::duration<double, std::milli> compileElapsed = compileEnd - compileStart;
        phase_timings.Stage3_CompileMs += compileElapsed.count();

        // the reflection report shows a variant before the code reads change its bindings, so it is written here and
        // reported with the variant below
        std::vector<RecordingDiagnosticSink> reflectionReports(reportReflection ? variant_set.Variants.size() : 0u);
        std::set<std::string> formatWarnings;

        for (auto&& [idx, result] : std::views::enumerate(compileResultsList))
        {
            const auto& currVariant = variant_set.Variants[static_cast<size_t>(idx)];
            if (!result)
            {
                return std::unexpected(ReportVariantFailure(shared_state,
                                                                target,
                                                                raw_module.Name,
                                                                currVariant,
                                                                result.error()));
            }

            const std::chrono::steady_clock::time_point resolveStart = std::chrono::steady_clock::now();

            const RawVariant& currRawVariant = result.value();
            CookResult<ResolveContext> contextResult = MakeResolveContext(currVariant.Canonical,
                                                                          raw_module.ExternDefaults,
                                                                          derived_constants,
                                                                          currRawVariant,
                                                                          *shared_state.Diagnostics);
            if (!contextResult)
            {
                return std::unexpected(ReportVariantFailure(shared_state,
                                                                  target,
                                                                  raw_module.Name,
                                                                  currVariant,
                                                                  contextResult.error()));
            }

            CookResult<CompiledVariant> variantResult = ResolveVariant(currRawVariant, contextResult.value(), *shared_state.Diagnostics);
            if (!variantResult)
            {
                return std::unexpected(ReportVariantFailure(shared_state,
                                                                  target,
                                                                  raw_module.Name,
                                                                  currVariant,
                                                                  variantResult.error()));
            }

            const CookError declarationError = RecordFootprintDeclarations(interned_module,
                                                                           currRawVariant,
                                                                           derived_constants,
                                                                           *shared_state.Diagnostics);
            if (declarationError != CookError::Success)
            {
                return std::unexpected(declarationError);
            }

            const std::chrono::steady_clock::time_point resolveEnd = std::chrono::steady_clock::now();
            const std::chrono::duration<double, std::milli> resolveElapsed = resolveEnd - resolveStart;
            phase_timings.Stage4_ResolveMs += resolveElapsed.count();

            if (keepRawVariants)
            {
                raw_module.Variants.emplace_back(std::move(*result));
            }

            if (reportReflection)
            {
                ReportVariantIfRequested(shared_state.Options, *variantResult, reflectionReports[static_cast<size_t>(idx)]);
            }

            out_module_variants.emplace_back(std::move(*variantResult));
        }

        // a target with no validator reads nothing, and fails here only when the cook asks for the comparison
        const bool validate = shared_state.Options.ValidateAgainstEmittedText;
        if (target.Validator == nullptr && validate)
        {
            return std::unexpected(CookError::TargetValidatorUnavailable);
        }

        std::vector<int32_t> firstFormOfVariant;
        std::vector<FormRead> formReads;
        std::vector<FormReadResult> formResults;
        if (target.Validator != nullptr)
        {
            const std::chrono::steady_clock::time_point readStart = std::chrono::steady_clock::now();

            formReads = ListFormReads(out_module_variants, firstFormOfVariant);
            const std::vector<CodeGroup> codeGroups = GroupFormsByCode(formReads);
            formResults = std::vector<FormReadResult>(formReads.size());
            ReadCodeGroups(target,
                           validate,
                           shared_state.Options.MultithreadEntryPointCodegen,
                           formReads,
                           codeGroups,
                           formResults);

            const std::chrono::steady_clock::time_point readEnd = std::chrono::steady_clock::now();
            const double readMs = std::chrono::duration<double, std::milli>{ readEnd - readStart }.count();
            phase_timings.CodeReadMs += readMs;
            phase_timings.Validate_EmittedCodeMs += readMs;
            phase_timings.CodeReadForms += static_cast<uint32_t>(formReads.size());
            phase_timings.CodeReadUnique += static_cast<uint32_t>(codeGroups.size());
            phase_timings.CodeReadRepeats += static_cast<uint32_t>(formReads.size() - codeGroups.size());
        }

        for (auto&& [idx, variant] : std::views::enumerate(out_module_variants))
        {
            const auto& currVariant = variant_set.Variants[static_cast<size_t>(idx)];
            RecordVariantStatistics(variant, localStats);
            if (reportReflection)
            {
                for (const Diagnostic& record : std::as_const(reflectionReports[static_cast<size_t>(idx)]).Records())
                {
                    shared_state.Diagnostics->Report(record);
                }
            }

            const std::chrono::steady_clock::time_point validateStart = std::chrono::steady_clock::now();

            std::span<const FormReadResult> variantResults;
            if (target.Validator != nullptr)
            {
                const auto firstForm = static_cast<size_t>(firstFormOfVariant[static_cast<size_t>(idx)]);
                const auto endForm = static_cast<size_t>(firstFormOfVariant[static_cast<size_t>(idx) + 1u]);
                variantResults = std::span<const FormReadResult>{ formResults }.subspan(firstForm, endForm - firstForm);
            }

            const CookResult<uint32_t> mismatches = TakeVariantReads(variant, variantResults, *shared_state.Diagnostics);
            if (!mismatches)
            {
                return std::unexpected(mismatches.error());
            }

            const CookError formatsResolved = ResolveStorageFormatsFromCode(variant, *shared_state.Diagnostics);
            if (formatsResolved != CookError::Success)
            {
                return std::unexpected(formatsResolved);
            }

            ReportStorageTexturesWithoutFormat(variant, raw_module.Name, formatWarnings, *shared_state.Diagnostics);
            std::atomic_ref<uint32_t> mismatchesRef(localStats.ReflectionMismatches);
            mismatchesRef += *mismatches;

            // a form with a mismatch has no facts to compare, and the mismatch fails the cook already
            if (*mismatches == 0u)
            {
                const CookError deliveredError = VerifyDeliveredForm(variant, target.Name, *shared_state.Diagnostics);
                if (deliveredError != CookError::Success)
                {
                    return std::unexpected(deliveredError);
                }
            }

            const std::chrono::steady_clock::time_point validateEnd = std::chrono::steady_clock::now();
            const std::chrono::duration<double, std::milli> validateElapsed = validateEnd - validateStart;
            phase_timings.Validate_EmittedCodeMs += validateElapsed.count();

            if (reportReflection)
            {
                ReportUnreferencedBindings(variant, *shared_state.Diagnostics);
            }

            const std::chrono::steady_clock::time_point internStart = std::chrono::steady_clock::now();

            if (interned_module.EntryPoints.empty())
            {
                interned_module.EntryPoints.reserve(variant.EntryPoints.size());
                for (const CompiledEntryPoint& entryPoint : variant.EntryPoints)
                {
                    LibraryEntryPoint& libraryEntryPoint =
                        interned_module.EntryPoints.emplace_back(entryPoint.Name, entryPoint.Reflection.Stage);
                    const auto numThreads =
                        std::ranges::find(raw_module.NumThreads, entryPoint.Name, &RawNumThreadsText::EntryPoint);
                    if (numThreads != raw_module.NumThreads.end())
                    {
                        libraryEntryPoint.WorkgroupExpressions = numThreads->Arguments;
                    }
                }
            }

            const CookError appendResult =
                AppendVariantToModule(interned_module, variant, currVariant, *shared_state.Diagnostics);
            if (appendResult != CookError::Success)
            {
                return std::unexpected(appendResult);
            }

            const std::chrono::steady_clock::time_point internEnd = std::chrono::steady_clock::now();
            const std::chrono::duration<double, std::milli> internElapsed = internEnd - internStart;
            phase_timings.Stage6_InternMs += internElapsed.count();
        }

        return localStats;
    }

    CookError ReportVariantFailure(const SharedCookState& shared_state,
                                   const TargetProfile& target,
                                   std::string_view module_name,
                                   const VariantDescriptor& variant,
                                   CookError error)
    {
        // module names are the stems of the module paths, in the same order
        const auto nameIter = std::ranges::find(shared_state.AllModuleNames, module_name);
        const size_t moduleIndex = static_cast<size_t>(std::distance(shared_state.AllModuleNames.begin(), nameIter));
        const std::string modulePath = shared_state.Options.ModulePaths[moduleIndex].generic_string();

        const std::string assignment = DescribeAssignment(variant.Canonical);
        return ReportError(*shared_state.Diagnostics,
                           error,
                           ShaderLocation{ .File = modulePath },
                           std::format("module '{}' for target '{}' failed in variant [{}]: {}",
                                       module_name,
                                       target.Name,
                                       assignment.empty() ? std::string_view{ "no axes" } : std::string_view{ assignment },
                                       ToString(error)));
    }
}

}
