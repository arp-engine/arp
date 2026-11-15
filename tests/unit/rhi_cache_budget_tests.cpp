#include "rhi/backends/metal/metal_pipeline_archive_identity.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/memory/memory_physical_budget_ledger.h"
#include "rhi/gpu_descriptors.h"
#include "rhi/gpu_device.h"
#include "rhi/gpu_pipeline.h"

#include <cassert>

int main()
{
    {
        using Identity = arp::rhi_metal::MetalPipelineArchiveIdentity;
        const Identity::Device identity{47, 15, 1, 2};
        std::array<std::uint8_t, Identity::envelopeBytes + 5> bytes{};
        Identity::seal(bytes.data(), bytes.size(), identity);
        assert(Identity::matches({bytes.data(), bytes.size()}, identity));
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            auto changed = bytes;
            changed[i] ^= 0x80;
            assert(!Identity::matches({changed.data(), changed.size()}, identity));
        }
        for (std::size_t i = 0; i < identity.size(); ++i) {
            auto changed = identity;
            ++changed[i];
            assert(!Identity::matches({bytes.data(), bytes.size()}, changed));
        }
        assert(!Identity::matches({bytes.data(), Identity::envelopeBytes}, identity));
        assert(!Identity::matches({bytes.data(), bytes.size() - 1}, identity));
    }
    using namespace arp::rhi;
    using namespace arp::rhi::semantics;

    {
        auto sharedDevice = createNullDevice();
        PipelineCache shared(*sharedDevice);
        assert(shared.configureBudget({kCacheBudgetContractVersion, "SharedLayout", 1u}));
        PipelineLayoutDesc definition;
        definition.pushConstantRanges.push_back({ShaderStage::Vertex, 0u, 4u});
        auto lease = shared.acquireSharedPipelineLayout(definition).takeValue();
        assert(lease
            && shared.acquireSharedPipelineLayout(definition).takeValue().get() == lease.get());
        definition.pushConstantRanges[0].stages = ShaderStage::Fragment;
        assert(!shared.acquireSharedPipelineLayout(definition));
        shared.evictStale(100, 1);
        assert(shared.entryCount() == 1);
        lease.reset();
        shared.evictStale(100, 1);
        assert(shared.entryCount() == 0 && shared.acquireSharedPipelineLayout(definition));
    }

    auto device = createNullDevice();
    auto& pipelines = device->pipelineCache();
    const auto invalidBudget = pipelines.configureBudget({kCacheBudgetContractVersion, "", 1u});
    assert(
        !invalidBudget && invalidBudget.diagnosticIdView() == "RHI-PIPELINE-CACHE-BUDGET-INVALID");
    assert(
        pipelines.configureBudget({kCacheBudgetContractVersion, "CacheBudgetTest/Pipeline", 1u}));

    PipelineLayoutDesc firstLayout;
    firstLayout.pushConstantRanges.push_back({ShaderStage::Vertex, 0u, 4u});
    assert(pipelines.acquirePipelineLayout(firstLayout));
    PipelineLayoutDesc secondLayout;
    secondLayout.pushConstantRanges.push_back({ShaderStage::Fragment, 0u, 4u});
    assert(!pipelines.acquirePipelineLayout(secondLayout));
    const auto pipelineStats = pipelines.budgetStats();
    assert(pipelineStats.configured && pipelineStats.capacity == 1u && pipelineStats.current == 1u
        && pipelineStats.peak == 1u && pipelineStats.rejectionCount == 1u);
    pipelines.evictStale(2u, 1u);
    assert(pipelines.entryCount() == 0u);
    assert(pipelines.acquirePipelineLayout(secondLayout));

    auto& descriptors = device->descriptorCache();
    assert(descriptors.configureBudget(
        {kCacheBudgetContractVersion, "CacheBudgetTest/Descriptor", 4u}));
    DescriptorArenaDesc exact{"Exact", 1u, 4u};
    assert(descriptors.acquireDescriptorArena(exact));
    DescriptorArenaDesc oneShort{"OneShort", 1u, 1u};
    assert(!descriptors.acquireDescriptorArena(oneShort));
    const auto descriptorStats = descriptors.budgetStats();
    assert(descriptorStats.configured && descriptorStats.capacity == 4u
        && descriptorStats.current == 4u && descriptorStats.peak == 4u
        && descriptorStats.rejectionCount == 1u);
    descriptors.evictStale(2u, 1u);
    assert(descriptors.budgetStats().current == 0u);
    assert(descriptors.acquireDescriptorArena(oneShort));

    const auto ledger = device->physicalBudgetLedger();
    assert(ledger.valid());
    const auto& descriptorBudget = ledger.category(PhysicalBudgetCategory::Descriptor);
    assert(descriptorBudget.observed() && descriptorBudget.unit == PhysicalBudgetUnit::Descriptors
        && descriptorBudget.capacity == 4u && descriptorBudget.current == 1u);
    const auto& pipelineBudget = ledger.category(PhysicalBudgetCategory::PipelineCache);
    assert(pipelineBudget.observed() && pipelineBudget.unit == PhysicalBudgetUnit::PipelineEntries
        && pipelineBudget.capacity == 1u && pipelineBudget.current == 1u);

    // CPU ownership teardown is independent of frame/completion serials. The
    // original configuration and high-water marks survive an idempotent clear.
    const auto pipelinePeak = pipelines.budgetStats().peak;
    const auto descriptorPeak = descriptors.budgetStats().peak;
    DescriptorSetDesc setDesc;
    setDesc.layout.name = "CacheShutdown";
    setDesc.layout.bindings.push_back({0, DescriptorType::UniformBuffer, ShaderStage::Vertex});
    auto* arena = descriptors.acquireDescriptorArena(oneShort).takeValue();
    assert(arena && descriptors.acquireDescriptorSet(setDesc, arena));
    assert(descriptors.entryCount() == 2u);
    descriptors.clearForShutdown();
    pipelines.clearForShutdown();
    descriptors.clearForShutdown();
    pipelines.clearForShutdown();
    assert(!descriptors.entryCount() && !descriptors.budgetStats().current);
    assert(!pipelines.entryCount() && !pipelines.budgetStats().current);
    assert(descriptors.budgetStats().configured && pipelines.budgetStats().configured);
    assert(descriptors.budgetStats().peak == descriptorPeak
        && pipelines.budgetStats().peak == pipelinePeak);

    // A matching cached entry is never execution authority after retirement.
    auto* cachedLayout = pipelines.acquirePipelineLayout(firstLayout).takeValue();
    auto* cachedArena = descriptors.acquireDescriptorArena(oneShort).takeValue();
    assert(cachedLayout && cachedArena);
    device->retireOriginalDeviceLifetime();
    const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
    const auto layoutAfterRetirement = pipelines.acquirePipelineLayout(firstLayout);
    const auto arenaAfterRetirement = descriptors.acquireDescriptorArena(oneShort);
    const auto setAfterRetirement = descriptors.acquireDescriptorSet(setDesc, cachedArena);
    const auto leaseAfterRetirement = pipelines.acquireRenderPipelineLease({});
    const auto sharedAfterRetirement = pipelines.acquireSharedPipelineLayout(firstLayout);
    for (const auto* status : {&layoutAfterRetirement.status(),
             &arenaAfterRetirement.status(),
             &setAfterRetirement.status(),
             &leaseAfterRetirement.status(),
             &sharedAfterRetirement.status()})
        assert(!*status && status->diagnosticIdView() == "RHI-DEVICE-RETIRED"
            && status->contextCount() == 1u
            && status->context()[0].value == device->availability().generation);
    assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
}
