#pragma once

#include "rhi/frontend/command/recording_lifecycle.h"
#include "rhi/frontend/descriptor/descriptor_resource_validation.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/frontend/descriptor/descriptor_validation.h"

#include <array>

namespace arp::rhi {

// Shared, bounded recording observations. Native callers preflight capacity,
// perform native binding, then commit the observation in the same serialized call.
class BoundDescriptorSlots final {
    struct ResourceInspection {
        template <class Object> ValidationResult operator()(const Object& object) const
        {
            return validateDescriptorResources(
                object, DescriptorContentRequirement::WrittenElements);
        }
    };

public:
    static constexpr std::uint32_t kMaxTrackedSlots = 32u;

    BoundDescriptorSlots() = default;

    explicit BoundDescriptorSlots(const RecordingLifecycle& lifecycle) noexcept
        : lifecycle_(&lifecycle)
    {}

    explicit BoundDescriptorSlots(CommandValidationMode mode) noexcept : mode_(mode) {}

    // Execution reuses only successful immutable metadata checks. Resource
    // liveness, arena validity and content revisions are checked on every use.
    template <class Inspect = ResourceInspection>
    ValidationResult validateForExecution(const PipelineLayout* layout,
        const ShaderReflectionDesc* reflection,
        ShaderStage stages,
        Inspect inspect = {}) const
    {
        return consume(layout, reflection, stages, inspect, [&](bool incremental) {
            if (!layout || !reflection)
                return validateComplete(layout, reflection, stages, inspect);
            return validateMetadataComplete(
                layout->desc(), *reflection, stages, inspect, incremental);
        });
    }

    template <class Inspect = ResourceInspection>
    ValidationResult validateForExecution(const PipelineLayoutDesc& layout,
        const ShaderReflectionDesc& reflection,
        ShaderStage stages,
        Inspect inspect = {}) const
    {
        return consume(&layout, &reflection, stages, inspect, [&](bool incremental) {
            return validateMetadataComplete(layout, reflection, stages, inspect, incremental);
        });
    }

    template <class Inspect = ResourceInspection>
    ValidationResult validateForExecution(const DescriptorConsumptionContract& contract,
        ShaderStage stages,
        Inspect inspect = {}) const
    {
        return consume(&contract, nullptr, stages, inspect, [&](bool incremental) {
            return validateContractComplete(contract, stages, inspect, incremental);
        });
    }

    ValidationResult validateSetLayout(
        const PipelineLayout* layout, std::uint32_t set, const DescriptorSet& descriptor) const
    {
        const auto mode = lifecycle_ ? lifecycle_->validationMode() : mode_;
        if (mode == CommandValidationMode::Runtime) {
            for (const auto& checked : layoutChecks_)
                if (layout && checked.set == set && checked.layout == layout
                    && checked.descriptor == &descriptor && checked.layoutLifetime.isCurrent()
                    && checked.descriptorLifetime.isCurrent())
                    return {true, {}};
        }
        auto result = validateDescriptorSetLayoutBinding(layout, set, descriptor);
        if (result.success && mode == CommandValidationMode::Runtime) {
            // Fixed recording storage; eviction only changes hit rate. Both
            // lifetime tickets reject address reuse. Content remains dynamic.
            layoutChecks_[nextLayoutCheck_] = {
                set, layout, &descriptor, layout->lifetimeTicket(), descriptor.lifetimeTicket()};
            nextLayoutCheck_ = (nextLayoutCheck_ + 1u) % kMaxTrackedSlots;
        }
        return result;
    }

    ValidationResult validateSetBinding(
        const PipelineLayout* layout, std::uint32_t set, const DescriptorSet& descriptor) const
    {
        if (!layout)
            return {false, "pipeline must be bound before descriptor set"};
        if (descriptor.hasOriginalFiniteContent())
            return {false, "RHI-ORIGINAL-FINITE-WRITE-EMISSION-CLOSED"};
        if (!descriptor.isCurrentAllocation())
            return {false, "descriptor set bind rejected after descriptor arena reset"};
        auto result = validateSetLayout(layout, set, descriptor);
        return result.success
            ? validateDescriptorResources(descriptor, DescriptorContentRequirement::WrittenElements)
            : result;
    }

    ValidationResult validateSetCapacity(std::uint32_t set) const
    {
        return setCount_ < kMaxTrackedSlots || findSet(set)
            ? ValidationResult{true, {}}
            : ValidationResult{false,
                  "RHI-DESCRIPTOR-TRACKING-CAPACITY: descriptor set tracking capacity exhausted"};
    }

    ValidationResult validateTableCapacity(std::uint32_t set) const
    {
        return tableCount_ < kMaxTrackedSlots || findTable(set)
            ? ValidationResult{true, {}}
            : ValidationResult{false,
                  "RHI-DESCRIPTOR-TRACKING-CAPACITY: descriptor table tracking capacity exhausted"};
    }

    template <class Inspect = ResourceInspection>
    ValidationResult validateLiveBindings(Inspect inspect = {}) const
    {
        for (std::uint32_t i = 0; i < setCount_; ++i) {
            const auto* object = sets_[i].descriptorSet.get();
            if (!object)
                return {false, "RHI-DESCRIPTOR-OBJECT-NOT-LIVE: set consumed"};
            const auto result = inspect(*object);
            if (!result.success)
                return result;
            if (object->contentRevision() != sets_[i].revision)
                return {false, "RHI-DESCRIPTOR-CONTENT-CHANGED: rebind set before consumption"};
        }
        for (std::uint32_t i = 0; i < tableCount_; ++i) {
            const auto* object = tables_[i].descriptorTable.get();
            if (!object)
                return {false, "RHI-DESCRIPTOR-OBJECT-NOT-LIVE: table consumed"};
            const auto result = inspect(*object);
            if (!result.success)
                return result;
            if (object->contentRevision() != tables_[i].revision)
                return {false, "RHI-DESCRIPTOR-CONTENT-CHANGED: rebind table before consumption"};
        }
        return {true, {}};
    }

    // Command-context checks are distinct from descriptor metadata/liveness.
    // The backend supplies its existing journal and checks current access once;
    // this traversal owns no resources and creates no alternate binding table.
    template <class Inspect> const char* resourceUseDiagnostic(Inspect inspect) const
    {
        for (std::uint32_t i = 0u; i < setCount_; ++i) {
            const auto* object = sets_[i].descriptorSet.get();
            if (!object)
                return "RHI-DESCRIPTOR-OBJECT-NOT-LIVE: set consumed";
            if (const auto* id = inspect(*object))
                return id;
        }
        for (std::uint32_t i = 0u; i < tableCount_; ++i) {
            const auto* object = tables_[i].descriptorTable.get();
            if (!object)
                return "RHI-DESCRIPTOR-OBJECT-NOT-LIVE: table consumed";
            if (const auto* id = inspect(*object))
                return id;
        }
        return nullptr;
    }

    void reset()
    {
        resetBindings();
        layoutChecks_ = {};
        nextLayoutCheck_ = 0u;
    }

    // A compatible switch keeps ordinary sets, but the new shader may read
    // additional bindings even when it shares exactly the same pipeline layout.
    bool preserveSetsForPipeline() noexcept
    {
        if (tableCount_ != 0)
            return false;
        layout_ = nullptr;
        reflection_ = nullptr;
        complete_ = false;
        return true;
    }

    // A pipeline change clears native bindings, not immutable correspondence
    // facts. Cache entries retain weak lifetime tickets for both objects.
    void resetBindings()
    {
        validatedSetsOnly_ = false;
        complete_ = false;
        for (std::uint32_t i = 0; i < setCount_; ++i)
            sets_[i] = {};
        for (std::uint32_t i = 0; i < tableCount_; ++i)
            tables_[i] = {};
        setCount_ = 0;
        tableCount_ = 0;
    }

    ValidationResult bindSet(std::uint32_t set,
        const DescriptorSet& descriptorSet,
        const std::uint32_t* dynamicOffsets,
        std::uint32_t dynamicOffsetCount)
    {
        if (auto* binding = findSet(set)) {
            // get() checks the old epoch before comparing addresses: a new object
            // at the same address must never inherit the old completeness result.
            if (binding->descriptorSet.get() == &descriptorSet
                && binding->revision == descriptorSet.contentRevision())
                return {true, ""};
            complete_ = false;
            binding->complete = false;
            binding->descriptorSet = {&descriptorSet, descriptorSet.lifetimeTicket()};
            binding->revision = descriptorSet.contentRevision();
            return {true, ""};
        }
        complete_ = false;
        if (setCount_ >= kMaxTrackedSlots) {
            return {false, "descriptor set tracking capacity exhausted"};
        }
        sets_[setCount_] = {
            set, {&descriptorSet, descriptorSet.lifetimeTicket()}, descriptorSet.contentRevision()};
        ++setCount_;
        return {true, ""};
    }

    ValidationResult bindTable(std::uint32_t set, const DescriptorTable& descriptorTable)
    {
        if (auto* binding = findTable(set)) {
            // get() checks the old epoch before comparing addresses: a new object
            // at the same address must never inherit the old completeness result.
            if (binding->descriptorTable.get() == &descriptorTable
                && binding->revision == descriptorTable.contentRevision())
                return {true, ""};
            complete_ = false;
            binding->complete = false;
            binding->descriptorTable = {&descriptorTable, descriptorTable.lifetimeTicket()};
            binding->revision = descriptorTable.contentRevision();
            return {true, ""};
        }
        complete_ = false;
        if (tableCount_ >= kMaxTrackedSlots) {
            return {false, "descriptor table tracking capacity exhausted"};
        }
        tables_[tableCount_] = {set,
            {&descriptorTable, descriptorTable.lifetimeTicket()},
            descriptorTable.contentRevision()};
        ++tableCount_;
        return {true, ""};
    }

    template <class Inspect = ResourceInspection>
    ValidationResult validateComplete(const PipelineLayout* pipelineLayout,
        const ShaderReflectionDesc* shaderReflection,
        ShaderStage requiredStages,
        Inspect inspect = {}) const
    {
        // The metadata overload below performs the full live traversal once.
        // On missing metadata keep the existing liveness-first diagnostic order.
        if (!pipelineLayout || !shaderReflection) {
            const auto live = validateLiveBindings(inspect);
            if (!live.success)
                return live;
        }
        if (!pipelineLayout) {
            return {false, "pipeline must be bound before descriptor completeness validation"};
        }
        if (!shaderReflection) {
            return {false,
                "pipeline shader reflection is required for descriptor completeness validation"};
        }

        return validateComplete(pipelineLayout->desc(), *shaderReflection, requiredStages, inspect);
    }

    // Prepared backend bindings own immutable L2 metadata rather than a raw
    // public pipeline wrapper. Share the same completeness/liveness algorithm.
    template <class Inspect = ResourceInspection>
    ValidationResult validateComplete(const PipelineLayoutDesc& layout,
        const ShaderReflectionDesc& shaderReflection,
        ShaderStage requiredStages,
        Inspect inspect = {}) const
    {
        return validateMetadataComplete(layout, shaderReflection, requiredStages, inspect, false);
    }

    template <class Inspect = ResourceInspection>
    ValidationResult validateComplete(const DescriptorConsumptionContract& contract,
        ShaderStage stages,
        Inspect inspect = {}) const
    {
        return validateContractComplete(contract, stages, inspect, false);
    }

private:
    template <class Inspect, class Validate>
    ValidationResult consume(const void* layout,
        const void* reflection,
        ShaderStage stages,
        Inspect inspect,
        Validate validate) const
    {
        const auto mode = lifecycle_ ? lifecycle_->validationMode() : mode_;
        const bool incremental = mode == CommandValidationMode::Runtime && layout_ == layout
            && reflection_ == reflection && stages_ == stages;
        if (incremental && complete_) {
            auto result = validateLiveBindings(inspect);
            if (!result.success)
                complete_ = false;
            return result;
        }
        if (!incremental) {
            for (std::uint32_t i = 0u; i < setCount_; ++i)
                sets_[i].complete = false;
            for (std::uint32_t i = 0u; i < tableCount_; ++i)
                tables_[i].complete = false;
        }
        complete_ = false;
        auto result = validate(incremental);
        if (result.success) {
            layout_ = layout;
            reflection_ = reflection;
            stages_ = stages;
            validatedSetsOnly_ = tableCount_ == 0u;
            for (std::uint32_t i = 0u; i < setCount_; ++i)
                sets_[i].complete = true;
            for (std::uint32_t i = 0u; i < tableCount_; ++i)
                tables_[i].complete = true;
            complete_ = true;
        }
        return result;
    }

    template <class Inspect>
    ValidationResult validateMetadataComplete(const PipelineLayoutDesc& layout,
        const ShaderReflectionDesc& reflection,
        ShaderStage stages,
        Inspect inspect,
        bool incremental) const
    {
        return validateCompleteBindings(
            reflection.descriptorBindings,
            stages,
            [&](std::uint32_t set) {
                return declaresDescriptorSetSlot(layout, set);
            },
            [&](std::uint32_t set) {
                return declaresDescriptorTableSlot(layout, set);
            },
            inspect,
            incremental);
    }

    template <class Inspect>
    ValidationResult validateContractComplete(const DescriptorConsumptionContract& contract,
        ShaderStage stages,
        Inspect inspect,
        bool incremental) const
    {
        return validateCompleteBindings(
            contract.bindings(),
            stages,
            [&](std::uint32_t set) {
                return contract.declaresSet(set);
            },
            [&](std::uint32_t set) {
                return contract.declaresTable(set);
            },
            inspect,
            incremental);
    }

    template <class DeclaresSet, class DeclaresTable, class Inspect>
    ValidationResult validateCompleteBindings(
        const core::pmr::Vector<ShaderReflectionBinding>& bindings,
        ShaderStage requiredStages,
        DeclaresSet declaresSet,
        DeclaresTable declaresTable,
        Inspect inspect,
        bool incremental) const
    {
        const auto live = validateLiveBindings(inspect);
        if (!live.success)
            return live;
        // A successful check with no tables proved all required slots were sets.
        // Replacing a material changes its contents, not that pipeline fact.
        const bool knownSetsOnly = incremental && validatedSetsOnly_ && tableCount_ == 0u;
        for (const auto& binding : bindings) {
            if ((binding.stages & requiredStages) == ShaderStage::None) {
                continue;
            }
            if (!knownSetsOnly && declaresTable(binding.set)) {
                const auto* table = findTable(binding.set);
                if (!table) {
                    return {false, "descriptor table slot is not bound before draw or dispatch"};
                }
                if (incremental && table->complete)
                    continue;
                const auto* object = table->descriptorTable.get();
                if (!object)
                    return {false, "RHI-DESCRIPTOR-OBJECT-NOT-LIVE: table consumed"};
                // Written contents were validated by the live traversal. Only
                // ask the backend for its existing unwritten-slot diagnostic.
                if (!object->hasWrittenDescriptor(binding.binding))
                    return object->validateDescriptor(binding.binding);
                continue;
            }
            if (knownSetsOnly || declaresSet(binding.set)) {
                const auto* set = findSet(binding.set);
                if (!set) {
                    return {false, "descriptor set slot is not bound before draw or dispatch"};
                }
                if (incremental && set->complete)
                    continue;
                const auto* object = set->descriptorSet.get();
                if (!object)
                    return {false, "RHI-DESCRIPTOR-OBJECT-NOT-LIVE: set consumed"};
                // Preserve the existing binding-level completeness contract;
                // do not make unused layout array elements mandatory here.
                if (!object->hasWrittenBinding(binding.binding))
                    return object->validateBinding(binding.binding);
                continue;
            }
            return {
                false, "shader reflection descriptor binding is not declared by pipeline layout"};
        }
        return {true, ""};
    }

private:
    struct BoundSet {
        std::uint32_t set = 0;
        core::LifetimeObserver<const DescriptorSet> descriptorSet;
        std::uint64_t revision = 0u;
        mutable bool complete = false;
    };

    struct BoundTable {
        std::uint32_t set = 0;
        core::LifetimeObserver<const DescriptorTable> descriptorTable;
        std::uint64_t revision = 0u;
        mutable bool complete = false;
    };

    using SetArray = std::array<BoundSet, kMaxTrackedSlots>;
    using TableArray = std::array<BoundTable, kMaxTrackedSlots>;

    BoundSet* findSet(std::uint32_t set)
    {
        for (std::uint32_t index = 0; index < setCount_; ++index) {
            if (sets_[index].set == set) {
                return &sets_[index];
            }
        }
        return nullptr;
    }

    const BoundSet* findSet(std::uint32_t set) const
    {
        for (std::uint32_t index = 0; index < setCount_; ++index) {
            if (sets_[index].set == set) {
                return &sets_[index];
            }
        }
        return nullptr;
    }

    BoundTable* findTable(std::uint32_t set)
    {
        for (std::uint32_t index = 0; index < tableCount_; ++index) {
            if (tables_[index].set == set) {
                return &tables_[index];
            }
        }
        return nullptr;
    }

    const BoundTable* findTable(std::uint32_t set) const
    {
        for (std::uint32_t index = 0; index < tableCount_; ++index) {
            if (tables_[index].set == set) {
                return &tables_[index];
            }
        }
        return nullptr;
    }

    static bool declaresDescriptorSetSlot(const PipelineLayoutDesc& layout, std::uint32_t set)
    {
        for (const auto& slot : layout.descriptorSets) {
            if (slot.set == set) {
                return true;
            }
        }
        return false;
    }

    static bool declaresDescriptorTableSlot(const PipelineLayoutDesc& layout, std::uint32_t set)
    {
        for (const auto& slot : layout.descriptorTables) {
            if (slot.set == set) {
                return true;
            }
        }
        return false;
    }

    struct LayoutCheck {
        std::uint32_t set = 0u;
        // Compare inert addresses before acquiring weak epoch observations.
        // A match is accepted only after both lifetime tickets are current.
        const PipelineLayout* layout = nullptr;
        const DescriptorSet* descriptor = nullptr;
        core::LifetimeEpoch::Ticket layoutLifetime;
        core::LifetimeEpoch::Ticket descriptorLifetime;
    };

    mutable std::array<LayoutCheck, kMaxTrackedSlots> layoutChecks_{};
    mutable std::uint32_t nextLayoutCheck_ = 0u;
    SetArray sets_{};
    TableArray tables_{};
    std::uint32_t setCount_ = 0;
    std::uint32_t tableCount_ = 0;
    const RecordingLifecycle* lifecycle_ = nullptr;
    CommandValidationMode mode_ = CommandValidationMode::Runtime;
    mutable const void* layout_ = nullptr;
    mutable const void* reflection_ = nullptr;
    mutable ShaderStage stages_ = ShaderStage::None;
    mutable bool validatedSetsOnly_ = false;
    mutable bool complete_ = false;
};

} // namespace arp::rhi
