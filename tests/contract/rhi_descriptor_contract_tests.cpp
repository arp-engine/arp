#include "../fixtures/depth_stencil_attachment_input_fixture.h"
#include "../fixtures/descriptor_buffer_binding_range_fixture.h"
#include "../fixtures/descriptor_slot_shape_fixture.h"
#include "../fixtures/descriptor_whole_buffer_binding_fixture.h"
#include "../fixtures/original_descriptor_buffer_binding_fixture.h"
#include "../fixtures/render_pass_arguments_fixture.h"
#include "core/memory/cpu_allocator.h"
#include "core/runtime/creation_receipt_lifecycle.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/command/command_attachment_validation.h"
#include "rhi/frontend/descriptor/descriptor_bound_descriptor_slots.h"
#include "rhi/frontend/descriptor/descriptor_buffer_write_validation.h"
#include "rhi/frontend/descriptor/descriptor_resource_validation.h"
#include "rhi/frontend/descriptor/descriptor_set_validation.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/gpu_resources.h"

#include <cassert>
#include <memory>
#include <optional>

namespace {
class CountingDescriptorSet final : public arp::rhi::DescriptorSet {
public:
    explicit CountingDescriptorSet(const char* name = "")
    {
        layout_.name = name;
        layout_.bindings.push_back(
            {0u, arp::rhi::DescriptorType::UniformBuffer, arp::rhi::ShaderStage::Vertex});
    }

    const arp::rhi::DescriptorSetAllocation& allocation() const override { return allocation_; }

    const arp::rhi::DescriptorLayoutDesc& layout() const override
    {
        ++layoutReads;
        return layout_;
    }

    bool isCurrentAllocation() const override
    {
        ++arenaChecks;
        return live;
    }

    bool hasWrittenBinding(std::uint32_t) const override
    {
        ++writtenChecks;
        return written;
    }

    bool hasWrittenBindingElement(std::uint32_t, std::uint32_t) const override { return written; }

    arp::rhi::ValidationResult validateBinding(std::uint32_t binding) const override
    {
        ++bindingChecks;
        return written ? validateBindingElement(binding, 0u)
                       : arp::rhi::ValidationResult{false, "COUNTING-DESCRIPTOR-NOT-WRITTEN"};
    }

    arp::rhi::ValidationResult validateBindingElement(std::uint32_t, std::uint32_t) const override
    {
        ++elementChecks;
        return resourceLive ? arp::rhi::ValidationResult{true, {}}
                            : arp::rhi::ValidationResult{false, "COUNTING-RESOURCE-NOT-LIVE"};
    }

    arp::rhi::DescriptorSetStats stats() const override { return {}; }

    mutable unsigned layoutReads = 0u;
    mutable unsigned arenaChecks = 0u, elementChecks = 0u, bindingChecks = 0u, writtenChecks = 0u;
    bool live = true, written = true, resourceLive = true;

private:
    arp::rhi::ValidationResult writeImpl(const arp::rhi::DescriptorBindingWrite&) override
    {
        return {true, {}};
    }

    arp::rhi::DescriptorSetAllocation allocation_{true};
    arp::rhi::DescriptorLayoutDesc layout_;
};

// Layout correspondence never walks runtime content. The full binding gate
// still observes arena/resource liveness on every call.
void layout_binding_preserves_runtime_validation()
{
    using namespace arp::rhi;
    auto device = createNullDevice();
    CountingDescriptorSet set("Counting");
    PipelineLayoutDesc desc;
    desc.descriptorSets = {{4u, set.layout().name}};
    desc.descriptorLayouts = {set.layout()};
    auto layout = device->createPipelineLayout(desc).takeValue();
    assert(layout);
    assert(validateDescriptorSetLayoutBinding(layout.get(), 4u, set).success);
    assert(!set.arenaChecks && !set.bindingChecks && !set.elementChecks && !set.writtenChecks);
    assert(!validateDescriptorSetLayoutBinding(nullptr, 4u, set).success);
    assert(!validateDescriptorSetLayoutBinding(layout.get(), 0u, set).success);
    const auto before = arp::core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned repeat = 0u; repeat < 64u; ++repeat)
        assert(validateDescriptorSetBinding(layout.get(), 4u, set).success);
    assert(set.elementChecks == 64u);
    assert(arp::core::defaultCpuAllocator().stats().allocationCount == before);
    set.resourceLive = false;
    assert(!validateDescriptorSetBinding(layout.get(), 4u, set).success);
    set.resourceLive = true;
    set.live = false;
    assert(!validateDescriptorSetBinding(layout.get(), 4u, set).success);
    set.live = true;
    // Generic coverage deliberately remains distinct from ExactOriginal.
    desc.descriptorLayouts[0].bindings[0].arrayCount = 2u;
    layout = device->createPipelineLayout(desc).takeValue();
    assert(layout && validateDescriptorSetLayoutBinding(layout.get(), 4u, set).success);
    assert(!validateExactDescriptorSetLayout(desc.descriptorLayouts[0], set).success);
    desc.descriptorLayouts[0].bindings[0].type = DescriptorType::StorageBuffer;
    layout = device->createPipelineLayout(desc).takeValue();
    assert(layout && !validateDescriptorSetLayoutBinding(layout.get(), 4u, set).success);
    desc.descriptorLayouts[0] = set.layout();
    desc.descriptorSets[0].layoutName = desc.descriptorLayouts[0].name = "Other";
    layout = device->createPipelineLayout(desc).takeValue();
    assert(layout && !validateDescriptorSetLayoutBinding(layout.get(), 4u, set).success);
}

// Rejection-only metadata fixture: counts immutable desc traversals and permits
// destruction/reconstruction at exactly the same address. No native success.
class CountingPipelineLayout final : public arp::rhi::PipelineLayout {
public:
    explicit CountingPipelineLayout(const arp::rhi::DescriptorLayoutDesc& set)
    {
        value.descriptorLayouts = {set};
        value.descriptorSets = {{4u, set.name}};
    }

    const arp::rhi::PipelineLayoutDesc& desc() const override
    {
        ++reads;
        return value;
    }

    std::uint32_t descriptorSetCount() const override { return 1u; }

    std::uint32_t descriptorTableCount() const override { return 0u; }

    std::uint32_t pushConstantByteCount() const override { return 0u; }

    bool backendFallbacksHiddenFromUpperLayer() const override { return true; }

    bool nativeHandleExposedToUpperLayer() const override { return false; }

    mutable unsigned reads = 0u;
    arp::rhi::PipelineLayoutDesc value;
};

void binding_layout_cache_is_identity_bound()
{
    using namespace arp::rhi;
    for (const auto mode : {CommandValidationMode::Runtime, CommandValidationMode::Full}) {
        std::optional<CountingDescriptorSet> set(std::in_place, "Counting");
        std::optional<CountingPipelineLayout> layout(std::in_place, set->layout());
        BoundDescriptorSlots slots(mode);
        assert(slots.validateSetLayout(&*layout, 4u, *set).success);
        const auto reads = layout->reads;
        const auto setReads = set->layoutReads;
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 1000u; ++i)
            assert(slots.validateSetLayout(&*layout, 4u, *set).success);
        assert(layout->reads == reads + (mode == CommandValidationMode::Full ? 1000u : 0u));
        assert(mode == CommandValidationMode::Full || set->layoutReads == setReads);
        assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
        assert(!slots.validateSetLayout(nullptr, 4u, *set).success);
        assert(!slots.validateSetLayout(&*layout, 0u, *set).success);
        // Necessary resource/arena checks still run on cache hits.
        assert(slots.validateSetBinding(&*layout, 4u, *set).success);
        set->resourceLive = false;
        assert(!slots.validateSetBinding(&*layout, 4u, *set).success);
        set->resourceLive = true;
        set->live = false;
        assert(!slots.validateSetBinding(&*layout, 4u, *set).success);
        set->live = true;
        assert(set->write({}).success);
        assert(slots.validateSetBinding(&*layout, 4u, *set).success);
        // Reused addresses must not inherit a successful static correspondence.
        const auto* address = &*set;
        set.reset();
        set.emplace("Other");
        assert(&*set == address && !slots.validateSetLayout(&*layout, 4u, *set).success);
        const auto* layoutAddress = &*layout;
        layout.reset();
        layout.emplace(set->layout());
        assert(&*layout == layoutAddress && slots.validateSetLayout(&*layout, 4u, *set).success);
        assert(layout->reads == 1u);
        slots.resetBindings();
        assert(slots.validateSetLayout(&*layout, 4u, *set).success);
        assert(layout->reads == (mode == CommandValidationMode::Full ? 2u : 1u));
        slots.reset();
        assert(slots.validateSetLayout(&*layout, 4u, *set).success);
        assert(layout->reads == (mode == CommandValidationMode::Full ? 3u : 2u));
    }
}

void contextual_descriptor_consumption()
{
    using namespace arp::rhi;
    for (auto mode : {CommandValidationMode::Runtime, CommandValidationMode::Full}) {
        CountingDescriptorSet set;
        BoundDescriptorSlots slots(mode);
        PipelineLayoutDesc layout;
        layout.descriptorSets.push_back({0u, "Required"});
        ShaderReflectionDesc reflection;
        ShaderReflectionBinding required;
        required.set = required.binding = 0u;
        required.stages = ShaderStage::Vertex;
        reflection.descriptorBindings.push_back(required);
        assert(slots.bindSet(0u, set, nullptr, 0u).success);
        unsigned visits = 0u;
        auto inspect = [&](const auto& object) {
            ++visits;
            return validateDescriptorResources(
                object, DescriptorContentRequirement::WrittenElements);
        };
        for (unsigned i = 1u; i <= 10u; ++i) {
            assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex, inspect)
                    .success);
            assert(visits == i && set.elementChecks == i);
        }
        set.resourceLive = false;
        assert(
            !slots.validateForExecution(layout, reflection, ShaderStage::Vertex, inspect).success);
        set.resourceLive = true;
        assert(set.write({}).success);
        assert(
            !slots.validateForExecution(layout, reflection, ShaderStage::Vertex, inspect).success);
        assert(slots.bindSet(0u, set, nullptr, 0u).success);
        assert(
            slots.validateForExecution(layout, reflection, ShaderStage::Vertex, inspect).success);
        set.live = false;
        assert(
            !slots.validateForExecution(layout, reflection, ShaderStage::Vertex, inspect).success);
    }
}

void execution_caches_only_fixed_completeness()
{
    using namespace arp::rhi;
    CountingDescriptorSet set;
    PipelineLayoutDesc layout;
    layout.descriptorSets.push_back({0u, "Required"});
    ShaderReflectionDesc reflection;
    ShaderReflectionBinding requirement;
    requirement.binding = 0u;
    requirement.set = 0u;
    requirement.stages = ShaderStage::Vertex;
    reflection.descriptorBindings.push_back(requirement);
    BoundDescriptorSlots runtime(CommandValidationMode::Runtime);
    assert(runtime.bindSet(0u, set, nullptr, 0u).success);
    assert(runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    const auto writes = set.writtenChecks;
    const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0u; i != 1000u; ++i) {
        const std::uint32_t offset = i;
        assert(runtime.bindSet(0u, set, &offset, 1u).success);
        assert(runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    }
    assert(set.writtenChecks == writes);
    assert(set.elementChecks == 1001u);
    assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
    // A fixed-fact cache never suppresses a destroyed resource or arena.
    set.resourceLive = false;
    assert(!runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    set.resourceLive = true;
    assert(runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    set.live = false;
    assert(!runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    set.live = true;
    assert(runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    // Successful writes advance content revision; cached execution still rejects
    // consuming the old binding until explicit rebind.
    assert(set.write({}).success);
    const auto stale = runtime.validateForExecution(layout, reflection, ShaderStage::Vertex);
    assert(!stale.success && stale.diagnostics.find("CONTENT-CHANGED") != std::pmr::string::npos);
    assert(runtime.bindSet(0u, set, nullptr, 0u).success);
    assert(runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    const auto rebound = set.writtenChecks;
    assert(rebound > writes);
    // Stage and pipeline metadata changes never inherit another result.
    assert(runtime.validateForExecution(layout, reflection, ShaderStage::Fragment).success);
    assert(runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    assert(set.writtenChecks > rebound);
    // A switch can retain sets even when its shader requires another slot.
    assert(runtime.preserveSetsForPipeline());
    auto switchedLayout = layout;
    switchedLayout.descriptorSets.push_back({1u, "Secondary"});
    auto switchedReflection = reflection;
    requirement.set = 1u;
    switchedReflection.descriptorBindings.push_back(requirement);
    assert(!runtime.validateForExecution(switchedLayout, switchedReflection, ShaderStage::Vertex)
            .success);
    CountingDescriptorSet secondary;
    assert(runtime.bindSet(1u, secondary, nullptr, 0u).success);
    assert(runtime.validateForExecution(switchedLayout, switchedReflection, ShaderStage::Vertex)
            .success);
    assert(runtime.preserveSetsForPipeline());
    assert(set.write({}).success);
    assert(!runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    assert(runtime.bindSet(0u, set, nullptr, 0u).success);
    PipelineLayoutDesc changed;
    assert(!runtime.validateForExecution(changed, reflection, ShaderStage::Vertex).success);
    runtime.reset();
    assert(!runtime.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    BoundDescriptorSlots full(CommandValidationMode::Full);
    assert(full.bindSet(0u, set, nullptr, 0u).success);
    assert(full.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    const auto beforeFull = set.writtenChecks;
    assert(full.bindSet(0u, set, nullptr, 0u).success);
    assert(full.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    assert(set.writtenChecks > beforeFull);
    // Explicit validation remains complete regardless of execution-cache state.
    set.written = false;
    assert(!full.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
}

// Alternating palettes/materials must not invalidate a stable camera set.
// New objects and revisions must still prove their own written requirements.
void descriptor_rebind_invalidates_only_changed_slot()
{
    using namespace arp::rhi;
    for (const auto mode : {CommandValidationMode::Runtime, CommandValidationMode::Full}) {
        CountingDescriptorSet camera, paletteA, paletteB, incomplete;
        incomplete.written = false;
        PipelineLayoutDesc layout;
        layout.descriptorSets = {{0u, "Camera"}, {1u, "Palette"}};
        ShaderReflectionDesc reflection;
        ShaderReflectionBinding binding;
        binding.stages = ShaderStage::Vertex;
        reflection.descriptorBindings.push_back(binding);
        binding.set = 1u;
        reflection.descriptorBindings.push_back(binding);
        BoundDescriptorSlots slots(mode);
        assert(slots.bindSet(0u, camera, nullptr, 0u).success);
        assert(slots.bindSet(1u, paletteA, nullptr, 0u).success);
        assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        const auto writes = camera.writtenChecks;
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 100u; ++i) {
            auto& palette = i % 2u ? paletteA : paletteB;
            assert(slots.bindSet(1u, palette, nullptr, 0u).success);
            assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        }
        assert(camera.writtenChecks == writes + (mode == CommandValidationMode::Full ? 100u : 0u));
        assert(camera.elementChecks == 101u);
        assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
        assert(slots.bindSet(1u, incomplete, nullptr, 0u).success);
        assert(!slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        assert(slots.bindSet(1u, paletteA, nullptr, 0u).success);
        assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        camera.resourceLive = false;
        assert(!slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        camera.resourceLive = true;
        assert(camera.write({}).success);
        assert(!slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        assert(slots.bindSet(0u, camera, nullptr, 0u).success);
        const auto beforeRebind = camera.writtenChecks;
        assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        assert(camera.writtenChecks > beforeRebind);
        // An explicit full check remains independent of the incremental cache.
        camera.written = false;
        assert(!slots.validateComplete(layout, reflection, ShaderStage::Vertex).success);
        camera.written = true;
        slots.resetBindings();
        assert(!slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    }
}

void descriptor_address_reuse_invalidates_completeness()
{
    using namespace arp::rhi;
    PipelineLayoutDesc layout;
    layout.descriptorSets.push_back({0u, "Required"});
    ShaderReflectionDesc reflection;
    ShaderReflectionBinding required;
    required.stages = ShaderStage::Vertex;
    reflection.descriptorBindings.push_back(required);
    std::optional<CountingDescriptorSet> object(std::in_place);
    const auto* address = &*object;
    BoundDescriptorSlots slots;
    assert(slots.bindSet(0u, *object, nullptr, 0u).success);
    assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    object.reset();
    object.emplace();
    assert(&*object == address);
    assert(slots.bindSet(0u, *object, nullptr, 0u).success);
    assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    assert(object->writtenChecks == 1u);
    object->resourceLive = false;
    assert(slots.bindSet(0u, *object, nullptr, 0u).success);
    assert(!slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
}

class CountingDescriptorTable final : public arp::rhi::DescriptorTable {
public:
    CountingDescriptorTable() { desc_.capacity = 1u; }

    const arp::rhi::DescriptorTableAllocation& allocation() const override { return allocation_; }

    const arp::rhi::DescriptorTableDesc& desc() const override { return desc_; }

    bool isCurrentAllocation() const override { return live; }

    bool hasWrittenDescriptor(std::uint32_t) const override
    {
        ++writtenChecks;
        return true;
    }

    arp::rhi::ValidationResult validateDescriptor(std::uint32_t) const override
    {
        ++resourceChecks;
        return {resourceLive, "COUNTING-TABLE-RESOURCE"};
    }

    arp::rhi::DescriptorTableStats stats() const override { return {}; }

    mutable unsigned writtenChecks = 0u, resourceChecks = 0u;
    bool live = true, resourceLive = true;

private:
    arp::rhi::ValidationResult writeImpl(const arp::rhi::DescriptorTableWrite&) override
    {
        return {true, {}};
    }

    arp::rhi::DescriptorTableAllocation allocation_{};
    arp::rhi::DescriptorTableDesc desc_{};
};

void repeated_table_binding_preserves_only_static_checks()
{
    using namespace arp::rhi;
    PipelineLayoutDesc layout;
    layout.descriptorTables.push_back({});
    ShaderReflectionDesc reflection;
    ShaderReflectionBinding required;
    required.stages = ShaderStage::Vertex;
    reflection.descriptorBindings.push_back(required);
    for (const auto mode : {CommandValidationMode::Runtime, CommandValidationMode::Full}) {
        std::optional<CountingDescriptorTable> table(std::in_place);
        BoundDescriptorSlots slots(mode);
        assert(slots.bindTable(0u, *table).success);
        assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        auto writes = table->writtenChecks;
        for (unsigned i = 0u; i < 1000u; ++i) {
            assert(slots.bindTable(0u, *table).success);
            assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        }
        // One live element query per use; only Full repeats reflection completeness.
        assert(
            table->writtenChecks == writes + (mode == CommandValidationMode::Full ? 2000u : 1000u));
        assert(table->resourceChecks == 1001u);
        assert(table->write({}).success);
        assert(slots.bindTable(0u, *table).success);
        assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        assert(table->writtenChecks > writes);
        table.reset();
        table.emplace();
        assert(slots.bindTable(0u, *table).success);
        assert(slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        assert(table->writtenChecks == 2u);
        table->resourceLive = false;
        assert(slots.bindTable(0u, *table).success);
        assert(!slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
        table->resourceLive = true;
        table->live = false;
        assert(slots.bindTable(0u, *table).success);
        assert(!slots.validateForExecution(layout, reflection, ShaderStage::Vertex).success);
    }
}

void complete_metadata_delegation_observes_live_bindings_once()
{
    using namespace arp::rhi;
    auto device = createNullDevice();
    auto layout = device->createPipelineLayout({}).takeValue();
    assert(layout);
    CountingDescriptorSet set;
    BoundDescriptorSlots bound;
    assert(bound.bindSet(0u, set, nullptr, 0u).success);
    ShaderReflectionDesc reflection;
    assert(bound.validateComplete(layout.get(), &reflection, ShaderStage::Vertex).success);
    assert(set.arenaChecks == 1u && set.elementChecks == 1u);
    assert(bound.validateComplete(layout.get(), &reflection, ShaderStage::Vertex).success);
    assert(set.arenaChecks == 2u && set.elementChecks == 2u);
    set.live = false;
    const auto stale = bound.validateComplete(nullptr, nullptr, ShaderStage::Vertex);
    assert(!stale.success && stale.diagnostics.find("ALLOCATION-STALE") != std::pmr::string::npos);
    set.live = true;
    const auto missing = bound.validateComplete(nullptr, nullptr, ShaderStage::Vertex);
    assert(!missing.success
        && missing.diagnostics.find("pipeline must be bound") != std::pmr::string::npos);
}

void required_bindings_do_not_repeat_resource_validation()
{
    using namespace arp::rhi;
    CountingDescriptorSet set;
    PipelineLayoutDesc layout;
    layout.descriptorSets.push_back({0u, "Required"});
    ShaderReflectionDesc reflection;
    ShaderReflectionBinding binding;
    binding.set = 0u;
    binding.binding = 0u;
    binding.type = DescriptorType::UniformBuffer;
    binding.stages = ShaderStage::Vertex;
    reflection.descriptorBindings.push_back(binding);
    BoundDescriptorSlots slots;
    // A missing set is a completeness error even though nothing is stale.
    assert(!slots.validateComplete(layout, reflection, ShaderStage::Vertex).success);
    assert(slots.bindSet(0u, set, nullptr, 0u).success);
    assert(slots.validateComplete(layout, reflection, ShaderStage::Vertex).success);
    assert(set.elementChecks == 1u && set.bindingChecks == 0u);
    // Liveness is dynamic: a later consumption must check the resource again.
    set.resourceLive = false;
    const auto stale = slots.validateComplete(layout, reflection, ShaderStage::Vertex);
    assert(!stale.success && stale.diagnostics == "COUNTING-RESOURCE-NOT-LIVE");
    assert(set.elementChecks == 2u && set.bindingChecks == 0u);
    set.resourceLive = true;
    set.written = false;
    const auto missing = slots.validateComplete(layout, reflection, ShaderStage::Vertex);
    assert(!missing.success && missing.diagnostics == "COUNTING-DESCRIPTOR-NOT-WRITTEN");
    assert(set.elementChecks == 2u && set.bindingChecks == 1u);
    // Only shader stages consumed by this command require their bindings.
    assert(slots.validateComplete(layout, reflection, ShaderStage::Fragment).success);
    assert(set.elementChecks == 2u && set.bindingChecks == 1u);
}
} // namespace

int main()
{
    contextual_descriptor_consumption();
    {
        using Requirement = arp::rhi::DescriptorContentRequirement;
        CountingDescriptorSet set;
        set.written = false;
        set.resourceLive = false;
        assert(set.validateResources(Requirement::WrittenElements).success && !set.elementChecks);
        assert(
            !set.validateResources(Requirement::CompleteLayout).success && set.elementChecks == 1u);
        set.live = false;
        assert(!set.validateResources(Requirement::WrittenElements).success
            && set.elementChecks == 1u);
    }
    layout_binding_preserves_runtime_validation();
    binding_layout_cache_is_identity_bound();
    execution_caches_only_fixed_completeness();
    descriptor_rebind_invalidates_only_changed_slot();
    descriptor_address_reuse_invalidates_completeness();
    repeated_table_binding_preserves_only_static_checks();
    complete_metadata_delegation_observes_live_bindings_once();
    required_bindings_do_not_repeat_resource_validation();
    arp::test::DescriptorSlotShapeFixture::verify();
    arp::test::DescriptorBufferBindingRangeFixture::verifyContract();
    {
        auto rangeDevice = arp::rhi::createNullDevice();
        assert(rangeDevice);
        arp::test::DescriptorBufferBindingRangeFixture::verifyWriteGate(*rangeDevice);
    }
    arp::test::OriginalDescriptorBufferBindingFixture::verifyContract();
    arp::test::DescriptorWholeBufferBindingFixture::verifyContract();
    arp::test::RenderPassArgumentsFixture::verifyContract();
    using namespace arp::rhi;
    {
        using C = OriginalFiniteDescriptorWriteContract;
        OriginalFiniteDescriptorWriteRequest request{
            1u, true, 2u, static_cast<std::uint32_t>(C::ownerSlots(2u)), 3u, {4096u, 4096u, 4096u}};
        assert(!C::validate(request));
        const auto saved = request;
        request.contractVersion = 2u;
        assert(C::validate(request));
        request = saved;
        request.prototypeOptIn = false;
        assert(C::validate(request));
        request = saved;
        request.maxRetainedOwnerSlots--;
        assert(C::validate(request));
        request = saved;
        request.maxCallbacks = 2u;
        assert(C::validate(request));
        request = saved;
        request.maxCpuBytes[2] = 0u;
        assert(C::validate(request));
        for (const auto backend :
            std::array{Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGPU}) {
            const auto closed = C::decide(backend);
            assert(closed.diagnostic && !closed.preparationAvailable && !closed.executionAvailable);
            const auto actual = C::decide(backend, {true, true, true, true, true});
            assert(!actual.executionAvailable
                && actual.preparationAvailable == (backend == Backend::WebGPU));
        }
        for (std::uint32_t absent = 0u; absent < 5u; ++absent) {
            C::Facts facts{absent != 0u, absent != 1u, absent != 2u, absent != 3u, absent != 4u};
            assert(!C::decide(Backend::WebGPU, facts).preparationAvailable);
        }
        using Lifecycle = arp::core::runtime::CreationReceiptLifecycle;
        Lifecycle pending(3u);
        assert(pending.begin());
        for (std::uint32_t i = 0u; i < 3u; ++i) {
            pending.observe(i, true, "scope", []() noexcept -> const char* {
                return nullptr;
            });
            assert((pending.phase() == Lifecycle::Phase::Ready) == (i == 2u));
        }
        Lifecycle rejected(3u);
        assert(rejected.begin());
        rejected.observe(0u, false, "scope", []() noexcept -> const char* {
            return nullptr;
        });
        rejected.observe(1u, true, "scope", []() noexcept -> const char* {
            return nullptr;
        });
        rejected.observe(2u, true, "scope", []() noexcept -> const char* {
            return nullptr;
        });
        assert(rejected.evidence().allReceived() && !rejected.evidence().proven()
            && rejected.phase() == Lifecycle::Phase::Rejected);
    }
    arp::test::DepthStencilAttachmentInputFixture::verifyContract();
    arp::test::DepthStencilAttachmentInputFixture::verifyLoweringSources();

    assert(semantics::validAttachmentLoadOp(LoadOp::Load)
        && semantics::validAttachmentLoadOp(LoadOp::Clear)
        && semantics::validAttachmentLoadOp(LoadOp::DontCare));
    assert(semantics::validAttachmentStoreOp(StoreOp::Store)
        && semantics::validAttachmentStoreOp(StoreOp::DontCare));
    assert(!semantics::validAttachmentLoadOp(static_cast<LoadOp>(255))
        && !semantics::validAttachmentStoreOp(static_cast<StoreOp>(255)));

    assert(
        !validateStorageTextureViewFormat(TextureFormat::Rgba16Float, TextureFormat::Rgba16Float));
    assert(!validateStorageTextureViewFormat(TextureFormat::R32Float, TextureFormat::R32Float));
    assert(std::string_view(
               validateStorageTextureViewFormat(TextureFormat::Unknown, TextureFormat::Rgba16Float))
        == "RHI-DESCRIPTOR-STORAGE-FORMAT-MISSING");
    assert(std::string_view(
               validateStorageTextureViewFormat(TextureFormat::Rgba16Float, TextureFormat::Unknown))
        == "RHI-DESCRIPTOR-STORAGE-FORMAT-MISSING");
    assert(std::string_view(validateStorageTextureViewFormat(
               TextureFormat::Rgba16Float, TextureFormat::R32Float))
        == "RHI-DESCRIPTOR-STORAGE-FORMAT-MISMATCH");

    DescriptorLayoutDesc layout;
    layout.name = "MaterialDescriptors";
    layout.bindings.push_back({0, DescriptorType::SampledTexture, ShaderStage::Fragment});
    layout.bindings.push_back({1, DescriptorType::Sampler, ShaderStage::Fragment});

    assert(validateDescriptorLayout(layout).success);

    auto unnamedLayout = layout;
    unnamedLayout.name.clear();
    const auto unnamedLayoutResult = validateDescriptorLayout(unnamedLayout);
    assert(!unnamedLayoutResult.success);
    assert(unnamedLayoutResult.diagnostics.find("name") != std::pmr::string::npos);

    auto duplicate = layout;
    duplicate.bindings.push_back({1, DescriptorType::UniformBuffer, ShaderStage::Vertex});
    assert(!validateDescriptorLayout(duplicate).success);

    PipelineLayoutDesc pipelineLayout;
    pipelineLayout.descriptorSets.push_back({0, "FrameDescriptors"});
    pipelineLayout.descriptorSets.push_back({1, "MaterialDescriptors"});
    pipelineLayout.pushConstantRanges.push_back(
        {ShaderStage::Vertex | ShaderStage::Fragment, 0, 128});

    assert(validatePipelineLayout(pipelineLayout).success);
    assert(pipelineLayout.pushConstantRanges[0].sizeBytes == 128u);

    auto overlappingPushConstants = pipelineLayout;
    overlappingPushConstants.pushConstantRanges.push_back({ShaderStage::Vertex, 64, 32});
    const auto overlappingPushConstantsResult = validatePipelineLayout(overlappingPushConstants);
    assert(!overlappingPushConstantsResult.success);
    assert(
        overlappingPushConstantsResult.diagnostics.find("push constant") != std::pmr::string::npos);
    assert(overlappingPushConstantsResult.diagnostics.find("overlap") != std::pmr::string::npos);

    auto stageSeparatedPushConstants = pipelineLayout;
    stageSeparatedPushConstants.pushConstantRanges.clear();
    stageSeparatedPushConstants.pushConstantRanges.push_back({ShaderStage::Vertex, 0, 64});
    stageSeparatedPushConstants.pushConstantRanges.push_back({ShaderStage::Fragment, 32, 64});
    assert(validatePipelineLayout(stageSeparatedPushConstants).success);

    auto overflowingPushConstants = pipelineLayout;
    overflowingPushConstants.pushConstantRanges.clear();
    overflowingPushConstants.pushConstantRanges.push_back({ShaderStage::Vertex, 0xfffffff0u, 32});
    const auto overflowingPushConstantsResult = validatePipelineLayout(overflowingPushConstants);
    assert(!overflowingPushConstantsResult.success);
    assert(
        overflowingPushConstantsResult.diagnostics.find("push constant") != std::pmr::string::npos);
    assert(overflowingPushConstantsResult.diagnostics.find("overflow") != std::pmr::string::npos);

    auto device = createNullDevice();
    arp::test::DepthStencilAttachmentInputFixture::verifyPublicGate(*device);
    {
        RenderPassDesc invalid;
        invalid.colorAttachments.emplace_back();
        invalid.colorAttachments[0].loadOp = static_cast<LoadOp>(255);
        assert(!semantics::validateRenderPassAttachmentOperations(invalid).success);
        auto command = device->createCommandEncoder({"InvalidAttachmentPolicy"}).takeValue();
        assert(command);
        assert(!command->beginRenderPass(invalid));
        invalid.colorAttachments.clear();
        invalid.hasDepthStencilAttachment = true;
        invalid.depthStencilAttachment.stencilStoreOp = static_cast<StoreOp>(255);
        assert(!semantics::validateRenderPassAttachmentOperations(invalid).success);
    }
    BufferDesc frameBufferDesc;
    frameBufferDesc.label = "FrameConstants";
    frameBufferDesc.sizeBytes = 256;
    frameBufferDesc.usage = ResourceUsage::UniformBuffer | ResourceUsage::CopyDst;
    frameBufferDesc.memory = MemoryUsage::CpuToGpu;
    auto frameBuffer = device->createBuffer(frameBufferDesc).takeValue();
    assert(frameBuffer);

    TextureDesc materialTextureDesc;
    materialTextureDesc.label = "MaterialBaseColor";
    materialTextureDesc.extent = {32, 32, 1};
    materialTextureDesc.format = TextureFormat::Bgra8Unorm;
    materialTextureDesc.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
    materialTextureDesc.memory = MemoryUsage::GpuOnly;
    auto materialTexture = device->createTexture(materialTextureDesc).takeValue();
    assert(materialTexture);

    auto materialTextureView = device
                                   ->createTextureView(*materialTexture,
                                       {"MaterialBaseColorView", TextureFormat::Bgra8Unorm})
                                   .takeValue();
    assert(materialTextureView);
    assert(materialTextureView->id().isValid());
    assert(materialTextureView->textureId().value == materialTexture->id().value);

    auto storageBuffer = device
                             ->createBuffer({
                                 "StorageRecords",
                                 256,
                                 ResourceUsage::StorageBuffer | ResourceUsage::CopyDst,
                                 MemoryUsage::GpuOnly,
                                 ResourceState::Undefined,
                             })
                             .takeValue();
    assert(storageBuffer);

    auto storageTexture = device
                              ->createTexture({
                                  "StorageImage",
                                  {16, 16, 1},
                                  TextureFormat::Bgra8Unorm,
                                  TextureUsage::Storage | TextureUsage::CopyDst,
                                  MemoryUsage::GpuOnly,
                                  ResourceState::Undefined,
                              })
                              .takeValue();
    assert(storageTexture);
    auto storageTextureView =
        device->createTextureView(*storageTexture, {"StorageImageView", TextureFormat::Bgra8Unorm})
            .takeValue();
    assert(storageTextureView);

    auto materialSampler = device
                               ->createSampler({
                                   "MaterialSampler",
                                   SamplerFilter::Linear,
                                   SamplerFilter::Linear,
                                   SamplerAddressMode::Repeat,
                                   SamplerAddressMode::Repeat,
                                   SamplerAddressMode::ClampToEdge,
                               })
                               .takeValue();
    assert(materialSampler);
    assert(materialSampler->id().isValid());

    auto arena = device->createDescriptorArena({"FrameDescriptorArena", 2, 5}).takeValue();
    assert(arena);

    DescriptorLayoutDesc frameSetLayout;
    frameSetLayout.name = "FrameDescriptors";
    frameSetLayout.bindings.push_back({0, DescriptorType::UniformBuffer, ShaderStage::Vertex});
    frameSetLayout.bindings.push_back({1, DescriptorType::SampledTexture, ShaderStage::Fragment});
    frameSetLayout.bindings.push_back({2, DescriptorType::Sampler, ShaderStage::Fragment});

    DescriptorSetDesc setDesc;
    setDesc.label = "FrameDescriptorSet";
    setDesc.layout = frameSetLayout;
    auto set = arena->allocateDescriptorSet(setDesc).takeValue();
    {
        auto quota = arp::core::makeShared<arp::core::CpuMemoryQuota>(65536u);
        const auto* diagnostic = device->diagnoseOriginalFiniteDescriptorSource(
            OriginalFiniteDescriptorSourceDiagnosticRequest{1u, true, 1u, 65536u},
            *set,
            std::shared_ptr<const ComputePipeline>{},
            0u,
            nullptr,
            0u,
            quota);
        assert(diagnostic
            && std::string_view(diagnostic) == "RHI-ORIGINAL-FINITE-WRITE-NULL-VALIDATOR-ONLY");
        OriginalCommandDescriptorSourceBudget budget{3u,
            true,
            2u,
            2u,
            OriginalCommandDescriptorSetSource::finiteExclusiveRetainedOwnerCount,
            65536u};
        budget.finitePipelineSourceIndex = 0u;
        budget.finiteFootprintContractVersion = 1u;
        budget.finiteFullBoundViewOptIn = true;
        assert(!OriginalCommandDescriptorSetSource::prepareOriginal(
            set, {}, {}, nullptr, 0u, budget, quota, *device, diagnostic));
        assert(diagnostic
            && std::string_view(diagnostic) == "RHI-ORIGINAL-FINITE-WRITE-NULL-VALIDATOR-ONLY");
    }
    assert(set);
    assert(set->allocation().success);
    assert(set->allocation().setIndex == 0u);
    assert(set->isCurrentAllocation());
    assert(set->stats().bindingCount == 3u);
    assert(set->stats().writtenBindings == 0u);
    assert(!set->hasWrittenBinding(0));
    assert(set->stats().backendFallbacksHiddenFromUpperLayer);
    assert(!set->stats().nativeHandleExposedToUpperLayer);

    const auto frameBinding = set->write({
        0,
        DescriptorType::UniformBuffer,
        frameBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(frameBinding.success);
    assert(set->stats().writtenBindings == 1u);
    assert(set->hasWrittenBinding(0));
    const auto textureBinding = set->write({
        1,
        DescriptorType::SampledTexture,
        materialTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(textureBinding.success);
    const auto samplerBinding = set->write({
        2,
        DescriptorType::Sampler,
        materialSampler->id(),
        DescriptorResourceKind::Sampler,
    });
    assert(samplerBinding.success);
    assert(set->stats().writtenBindings == 3u);
    assert(set->hasWrittenBinding(1));
    assert(set->hasWrittenBinding(2));
    assert(!set->hasWrittenBinding(3));

    {
        using namespace arp;
        PipelineLayoutDesc authored;
        authored.descriptorSets = {{4u, frameSetLayout.name}};
        authored.descriptorLayouts = {frameSetLayout};
        auto quota = core::makeShared<core::CpuMemoryQuota>(65536u);
        {
            core::CpuMemoryQuotaScope scope(quota);
            auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
            auto captured = core::makeUnique<DescriptorSetLayoutContract>(authored);
            assert(captured->valid() && captured->validate(4u, *set).success);
            assert(!captured->validate(0u, *set).success);
            authored.descriptorLayouts.clear();
            authored.descriptorSets.clear();
            assert(captured->validate(4u, *set).success);
            const auto reject = [&](auto mutate) {
                DescriptorLayoutDesc expected{core::pmr::String{&core::defaultCpuMemoryResource()},
                    core::pmr::Vector<DescriptorBindingDesc>{&core::defaultCpuMemoryResource()}};
                expected.name = captured->find(4u)->name;
                expected.bindings = captured->find(4u)->bindings;
                mutate(expected);
                const auto result = validateExactDescriptorSetLayout(expected, *set);
                assert(!result.success
                    && result.diagnostics.find("LAYOUT-CONTRACT-MISMATCH")
                        != result.diagnostics.npos);
            };
            reject([](auto& x) {
                x.name = "Other";
            });
            reject([](auto& x) {
                x.bindings.pop_back();
            });
            reject([](auto& x) {
                x.bindings[0].arrayCount = 2;
            });
            reject([](auto& x) {
                x.bindings[0].binding = 9;
            });
            reject([](auto& x) {
                x.bindings[0].type = DescriptorType::StorageBuffer;
            });
            reject([](auto& x) {
                x.bindings[0].tableBacked = true;
            });
            reject([](auto& x) {
                x.bindings[0].stages = ShaderStage::Vertex | ShaderStage::Fragment;
            });
            reject([](auto& x) {
                x.bindings[0].dynamicOffset = true;
            });
            reject([](auto& x) {
                x.bindings[1].depthTexture = true;
            });
            reject([](auto& x) {
                x.bindings[1].textureViewDimension = TextureViewDimension::TextureCube;
            });
            reject([](auto& x) {
                x.bindings[1].textureViewDimensionConstrained = true;
            });
            reject([](auto& x) {
                x.bindings[1].sampledTextureFilterable = false;
            });
            reject([](auto& x) {
                x.bindings[1].storageTextureFormat = TextureFormat::R32Float;
            });
            reject([](auto& x) {
                x.bindings[1].storageTextureAccess = StorageTextureAccess::ReadOnly;
            });
            reject([](auto& x) {
                x.bindings[2].comparisonSampler = true;
            });
            std::pmr::set_default_resource(previous);
        }
        assert(!quota->liveBytes());
        auto tiny = core::makeShared<core::CpuMemoryQuota>(1u);
        bool exhausted = false;
        try {
            core::CpuMemoryQuotaScope scope(tiny);
            auto rejected = core::makeUnique<DescriptorSetLayoutContract>(authored);
        } catch (const std::bad_alloc&) {
            exhausted = true;
        }
        assert(exhausted && !tiny->liveBytes());
    }

    const auto wrongResourceKind = set->write({
        2,
        DescriptorType::Sampler,
        materialTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(!wrongResourceKind.success);
    assert(wrongResourceKind.diagnostics.find("resource kind") != std::pmr::string::npos);

    const auto missingBinding = set->write({
        3,
        DescriptorType::UniformBuffer,
        frameBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(!missingBinding.success);
    assert(missingBinding.diagnostics.find("descriptor binding") != std::pmr::string::npos);

    auto semanticArena =
        device->createDescriptorArena({"SemanticDescriptorArena", 2, 5}).takeValue();
    assert(semanticArena);
    DescriptorLayoutDesc semanticLayout;
    semanticLayout.name = "SemanticDescriptors";
    semanticLayout.bindings.push_back({0, DescriptorType::UniformBuffer, ShaderStage::Vertex});
    semanticLayout.bindings.push_back({1, DescriptorType::StorageBuffer, ShaderStage::Compute});
    semanticLayout.bindings.push_back({2, DescriptorType::SampledTexture, ShaderStage::Fragment});
    semanticLayout.bindings.push_back({3, DescriptorType::StorageTexture, ShaderStage::Compute});
    semanticLayout.bindings.push_back(
        {4, DescriptorType::ReadOnlyStorageBuffer, ShaderStage::Compute});
    auto semanticSet = semanticArena
                           ->allocateDescriptorSet({
                               "SemanticDescriptorSet",
                               semanticLayout,
                           })
                           .takeValue();
    assert(semanticSet);

    const auto unknownResource = semanticSet->write({
        0,
        DescriptorType::UniformBuffer,
        {999999u},
        DescriptorResourceKind::Buffer,
    });
    assert(!unknownResource.success);
    assert(unknownResource.diagnostics.find("resource") != std::pmr::string::npos);

    const auto storageBufferAsUniform = semanticSet->write({
        0,
        DescriptorType::UniformBuffer,
        storageBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(!storageBufferAsUniform.success);
    assert(storageBufferAsUniform.diagnostics.find("usage") != std::pmr::string::npos);

    const auto uniformBufferAsStorage = semanticSet->write({
        1,
        DescriptorType::StorageBuffer,
        frameBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(!uniformBufferAsStorage.success);
    assert(uniformBufferAsStorage.diagnostics.find("usage") != std::pmr::string::npos);

    const auto storageTextureAsSampled = semanticSet->write({
        2,
        DescriptorType::SampledTexture,
        storageTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(!storageTextureAsSampled.success);
    assert(storageTextureAsSampled.diagnostics.find("usage") != std::pmr::string::npos);

    const auto sampledTextureAsStorage = semanticSet->write({
        3,
        DescriptorType::StorageTexture,
        materialTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(!sampledTextureAsStorage.success);
    assert(sampledTextureAsStorage.diagnostics.find("usage") != std::pmr::string::npos);

    arp::core::UniquePtr<GpuTextureView> orphanedTextureView;
    {
        auto temporaryTexture = device
                                    ->createTexture({
                                        "TemporaryTextureForView",
                                        {8, 8, 1},
                                        TextureFormat::Bgra8Unorm,
                                        TextureUsage::Sampled,
                                        MemoryUsage::GpuOnly,
                                        ResourceState::Undefined,
                                    })
                                    .takeValue();
        assert(temporaryTexture);
        orphanedTextureView = device
                                  ->createTextureView(*temporaryTexture,
                                      {"OrphanedTextureView", TextureFormat::Bgra8Unorm})
                                  .takeValue();
        assert(orphanedTextureView);
    }
    const auto orphanedTextureViewWrite = semanticSet->write({
        2,
        DescriptorType::SampledTexture,
        orphanedTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(!orphanedTextureViewWrite.success);
    assert(orphanedTextureViewWrite.diagnostics.find("parent") != std::pmr::string::npos);

    const auto storageBufferBinding = semanticSet->write({
        1,
        DescriptorType::StorageBuffer,
        storageBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(storageBufferBinding.success);
    const auto readOnlyStorageBufferBinding = semanticSet->write({
        4,
        DescriptorType::ReadOnlyStorageBuffer,
        storageBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(readOnlyStorageBufferBinding.success);
    const auto storageTextureBinding = semanticSet->write({
        3,
        DescriptorType::StorageTexture,
        storageTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(storageTextureBinding.success);

    auto cubeTexture = device
                           ->createTexture({
                               "IblCube",
                               {1, 1, 1},
                               TextureFormat::Rgba16Float,
                               TextureUsage::Sampled | TextureUsage::CopyDst,
                               MemoryUsage::GpuOnly,
                               ResourceState::Undefined,
                               1,    // mipLevelCount
                               6,    // arrayLayerCount
                               1,    // sampleCount
                               true, // cubeCompatible
                           })
                           .takeValue();
    assert(cubeTexture);
    auto cubeTextureView = device
                               ->createTextureView(*cubeTexture,
                                   {
                                       "IblCubeView",
                                       TextureFormat::Rgba16Float,
                                       TextureUsage::Sampled,
                                       TextureViewDimension::TextureCube,
                                       0,
                                       1,
                                       0,
                                       6,
                                       TextureAspect::Color,
                                   })
                               .takeValue();
    assert(cubeTextureView);
    DescriptorLayoutDesc cubeLayout;
    cubeLayout.name = "CubeDescriptors";
    cubeLayout.bindings.push_back({0, DescriptorType::SampledTexture, ShaderStage::Fragment});
    cubeLayout.bindings.back().textureViewDimensionConstrained = true;
    cubeLayout.bindings.back().textureViewDimension = TextureViewDimension::TextureCube;
    auto cubeArena = device->createDescriptorArena({"CubeDescriptorArena", 1, 1}).takeValue();
    assert(cubeArena);
    auto cubeSet = cubeArena->allocateDescriptorSet({"CubeDescriptorSet", cubeLayout}).takeValue();
    assert(cubeSet);
    const auto twoDViewForCubeBinding = cubeSet->write({
        0,
        DescriptorType::SampledTexture,
        materialTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(!twoDViewForCubeBinding.success);
    assert(twoDViewForCubeBinding.diagnostics.find("texture view dimension")
        != std::pmr::string::npos);
    const auto cubeViewForCubeBinding = cubeSet->write({
        0,
        DescriptorType::SampledTexture,
        cubeTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(cubeViewForCubeBinding.success);

    DescriptorTableDesc tableDesc;
    tableDesc.label = "MaterialTextureTable";
    tableDesc.type = DescriptorType::SampledTexture;
    tableDesc.stages = ShaderStage::Fragment;
    tableDesc.capacity = 2;

    auto unnamedTableDesc = tableDesc;
    unnamedTableDesc.label.clear();
    const auto unnamedTableAllocation = arena->allocateTable(unnamedTableDesc);
    assert(!unnamedTableAllocation.success);
    assert(unnamedTableAllocation.diagnostics.find("label") != std::pmr::string::npos);
    assert(arena->stats().allocatedSets == 1u);
    assert(arena->stats().allocatedTables == 0u);
    assert(arena->stats().allocatedDescriptors == 3u);

    auto table = arena->allocateDescriptorTable(tableDesc).takeValue();
    assert(table);
    assert(table->allocation().success);
    assert(table->allocation().tableIndex == 1u);
    assert(table->allocation().descriptorCapacity == 2u);
    assert(table->isCurrentAllocation());
    assert(table->stats().capacity == 2u);
    assert(table->stats().writtenDescriptors == 0u);
    assert(!table->hasWrittenDescriptor(0));
    assert(table->stats().backendFallbacksHiddenFromUpperLayer);
    assert(!table->stats().nativeHandleExposedToUpperLayer);

    const auto tableUnknownResource = table->write({
        0,
        DescriptorType::SampledTexture,
        {999998u},
        DescriptorResourceKind::TextureView,
    });
    assert(!tableUnknownResource.success);
    assert(tableUnknownResource.diagnostics.find("resource") != std::pmr::string::npos);

    const auto tableStorageTextureAsSampled = table->write({
        0,
        DescriptorType::SampledTexture,
        storageTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(!tableStorageTextureAsSampled.success);
    assert(tableStorageTextureAsSampled.diagnostics.find("usage") != std::pmr::string::npos);

    const auto tableWrite = table->write({
        0,
        DescriptorType::SampledTexture,
        materialTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(tableWrite.success);
    assert(table->stats().writtenDescriptors == 1u);
    assert(table->hasWrittenDescriptor(0));
    assert(!table->hasWrittenDescriptor(1));

    const auto tableWrongKind = table->write({
        1,
        DescriptorType::SampledTexture,
        materialSampler->id(),
        DescriptorResourceKind::Sampler,
    });
    assert(!tableWrongKind.success);
    assert(tableWrongKind.diagnostics.find("resource kind") != std::pmr::string::npos);

    const auto tableOutOfRange = table->write({
        2,
        DescriptorType::SampledTexture,
        materialTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(!tableOutOfRange.success);
    assert(tableOutOfRange.diagnostics.find("capacity") != std::pmr::string::npos);

    auto accountingArena = device
                               ->createDescriptorArena({
                                   "DescriptorAccountingArena",
                                   2,
                                   0xffffffffu,
                               })
                               .takeValue();
    assert(accountingArena);
    DescriptorTableDesc accountingTableDesc;
    accountingTableDesc.label = "AccountingTable";
    accountingTableDesc.type = DescriptorType::SampledTexture;
    accountingTableDesc.stages = ShaderStage::Fragment;
    accountingTableDesc.capacity = 32u;
    const auto accountingTableAllocation = accountingArena->allocateTable(accountingTableDesc);
    assert(accountingTableAllocation.success);
    assert(accountingArena->stats().allocatedDescriptors == 32u);
    auto overflowingAccountingTableDesc = accountingTableDesc;
    overflowingAccountingTableDesc.label = "OverflowingAccountingTable";
    overflowingAccountingTableDesc.capacity = 0xfffffff0u;
    const auto overflowingAccountingTableAllocation =
        accountingArena->allocateTable(overflowingAccountingTableDesc);
    assert(!overflowingAccountingTableAllocation.success);
    assert(overflowingAccountingTableAllocation.diagnostics.find("capacity")
        != std::pmr::string::npos);
    assert(accountingArena->stats().allocatedSets == 1u);
    assert(accountingArena->stats().allocatedTables == 1u);
    assert(accountingArena->stats().allocatedDescriptors == 32u);

    const auto exhaustedTable = arena->allocateDescriptorTable(tableDesc);
    assert(!exhaustedTable);
    assert(arena->stats().allocatedSets == 2u);
    assert(arena->stats().allocatedTables == 1u);
    assert(arena->stats().allocatedDescriptors == 5u);

    arena->reset();
    assert(arena->stats().allocatedSets == 0u);
    assert(arena->stats().allocatedTables == 0u);
    assert(arena->stats().allocatedDescriptors == 0u);
    assert(!set->isCurrentAllocation());
    assert(!table->isCurrentAllocation());
    assert(set->stats().writtenBindings == 0u);
    assert(table->stats().writtenDescriptors == 0u);

    const auto staleSetWrite = set->write({
        0,
        DescriptorType::UniformBuffer,
        frameBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(!staleSetWrite.success);
    assert(staleSetWrite.diagnostics.find("reset") != std::pmr::string::npos);

    const auto staleTableWrite = table->write({
        0,
        DescriptorType::SampledTexture,
        materialTextureView->id(),
        DescriptorResourceKind::TextureView,
    });
    assert(!staleTableWrite.success);
    assert(staleTableWrite.diagnostics.find("reset") != std::pmr::string::npos);

    auto recycledSet = arena->allocateDescriptorSet(setDesc).takeValue();
    assert(recycledSet);
    assert(recycledSet->allocation().success);
    assert(recycledSet->allocation().setIndex == 0u);
    const auto recycledSetWrite = recycledSet->write({
        0,
        DescriptorType::UniformBuffer,
        frameBuffer->id(),
        DescriptorResourceKind::Buffer,
    });
    assert(recycledSetWrite.success);

    // The prepared consumption projection owns just authoritative L2 set/table
    // declarations and reflection bindings under the explicit core quota.
    ShaderReflectionDesc reflection;
    reflection.descriptorBindings = {makeShaderReflectionBinding(0u, frameSetLayout.bindings[0])};
    auto quota = arp::core::makeShared<arp::core::CpuMemoryQuota>(4096u);
    {
        arp::core::CpuMemoryQuotaScope scope(quota);
        auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        DescriptorConsumptionContract contract(pipelineLayout, reflection);
        std::pmr::set_default_resource(previous);
        assert(quota->liveBytes() && contract.declaresSet(0u) && contract.declaresSet(1u)
            && !contract.declaresTable(0u) && !contract.declaresSet(2u));
        const auto matchAllocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        assert(contract.matchesBindings(reflection));
        auto& current = reflection.descriptorBindings.front();
        const auto captured = current;
        current.type = DescriptorType::ReadOnlyStorageBuffer;
        assert(!contract.matchesBindings(reflection));
        current = captured;
        current.set += 1u;
        assert(!contract.matchesBindings(reflection));
        current = captured;
        current.binding += 1u;
        assert(!contract.matchesBindings(reflection));
        current = captured;
        current.stages = ShaderStage::None;
        assert(!contract.matchesBindings(reflection));
        current = captured;
        current.arrayCount += 1u;
        assert(!contract.matchesBindings(reflection));
        current = captured;
        current.depthTexture = true;
        assert(!contract.matchesBindings(reflection));
        current = captured;
        current.subpassAttachmentIndex = 0u;
        assert(!contract.matchesBindings(reflection));
        current = captured;
        assert(contract.matchesBindings(reflection)
            && arp::core::defaultCpuAllocator().stats().allocationCount == matchAllocations);
        reflection.descriptorBindings.clear();
        assert(!contract.matchesBindings(reflection));
        BoundDescriptorSlots bound;
        assert(!bound.validateComplete(contract, ShaderStage::Vertex).success);
        assert(bound.bindSet(0u, *recycledSet, nullptr, 0u).success);
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        arp::core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - quota->liveBytes());
        assert(bound.validateComplete(contract, ShaderStage::Vertex).success);
        assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
        pressure.release();
        assert(recycledSet
                ->write({0u,
                    DescriptorType::UniformBuffer,
                    frameBuffer->id(),
                    DescriptorResourceKind::Buffer})
                .success);
        assert(!bound.validateComplete(contract, ShaderStage::Vertex).success);
        assert(bound.bindSet(0u, *recycledSet, nullptr, 0u).success);
        arena->reset();
        assert(!bound.validateComplete(contract, ShaderStage::Vertex).success);
    }
    assert(!quota->liveBytes());
    return 0;
}
