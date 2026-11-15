#include "../fixtures/capability_override_device.h"
#include "../fixtures/pool_reuse_result_fixture.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/command/compute_dispatch_validation_preparation.h"
#include "rhi/frontend/device/device_runtime.h"
#include "rhi/frontend/pipeline/pipeline_graphics_input.h"
#include "rhi/frontend/pipeline/pipeline_single_entry_input.h"
#include "rhi/frontend/query/query_creation.h"
#include "rhi/frontend/resource/resource_device_validation.h"
#include "rhi/frontend/resource/resource_loss_validation.h"
#include "rhi/frontend/transfer/cold_texture_initialization.h"

#include <array>
#include <atomic>
#include <cassert>
#include <optional>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

namespace {
using namespace arp;
using namespace arp::rhi;

template <class T, class = void> struct HasPublicHeapExecutor : std::false_type {};

template <class T>
struct HasPublicHeapExecutor<T,
    std::void_t<decltype(std::declval<T&>().executeMemoryHeapCreation(
        1024u, 256u, MemoryUsage::Transient))>> : std::true_type {};

static_assert(!HasPublicHeapExecutor<GpuDevice>::value);
using OriginalQueryFactorySignature = Result<std::shared_ptr<QueryPool>> (GpuDevice::*)(
    std::shared_ptr<const QueryPoolInputSnapshot>,
    const OriginalQueryPoolCreationBudget&,
    std::shared_ptr<core::CpuMemoryQuota>);
static_assert(
    std::is_same_v<decltype(&GpuDevice::createOriginalQueryPool), OriginalQueryFactorySignature>);
using QueryFactorySignature = Result<core::UniquePtr<QueryPool>> (GpuDevice::*)(
    const QueryPoolDesc&);
static_assert(std::is_same_v<decltype(&GpuDevice::createQueryPool), QueryFactorySignature>);
using SamplerFactorySignature = Result<core::UniquePtr<GpuSampler>> (GpuDevice::*)(
    const SamplerDesc&);
static_assert(std::is_same_v<decltype(&GpuDevice::createSampler), SamplerFactorySignature>);

template <class T, class = void> struct HasPublicSamplerExecutor : std::false_type {};

template <class T>
struct HasPublicSamplerExecutor<T,
    std::void_t<decltype(std::declval<T&>().executeSamplerCreation(SamplerDesc{}))>>
    : std::true_type {};

static_assert(!HasPublicSamplerExecutor<GpuDevice>::value);
static_assert(std::is_same_v<decltype(&QueryPool::reset), Status (QueryPool::*)()>);
static_assert(std::is_same_v<decltype(&DescriptorArena::reset), Status (DescriptorArena::*)()>);
static_assert(std::is_same_v<decltype(&QueryPool::executionStatus),
    Result<QueryExecutionStatus> (QueryPool::*)() const>);

template <class T, class = void> struct HasPublicQueryObservationExecutor : std::false_type {};

template <class T>
struct HasPublicQueryObservationExecutor<T,
    std::void_t<decltype(std::declval<const T&>().executeStatusObservation())>> : std::true_type {};

static_assert(!HasPublicQueryObservationExecutor<QueryPool>::value);

template <class T, class = void> struct HasPublicQueryResetExecutor : std::false_type {};

template <class T>
struct HasPublicQueryResetExecutor<T, std::void_t<decltype(std::declval<T&>().executeReset())>>
    : std::true_type {};

static_assert(!HasPublicQueryResetExecutor<QueryPool>::value);

template <class T, class = void> struct HasPublicQueryExecutor : std::false_type {};

template <class T>
struct HasPublicQueryExecutor<T,
    std::void_t<decltype(std::declval<T&>().executeQueryPoolCreation(
        std::declval<const QueryPoolDesc&>()))>> : std::true_type {};

static_assert(!HasPublicQueryExecutor<GpuDevice>::value);

template <class T, class = void> struct HasPublicPoolReuseExecutor : std::false_type {};

template <class T>
struct HasPublicPoolReuseExecutor<T,
    std::void_t<decltype(std::declval<T&>().executeTexturePoolReuse(std::declval<GpuTexture&>())),
        decltype(std::declval<T&>().executeBufferPoolReuse(std::declval<GpuBuffer&>()))>>
    : std::true_type {};

static_assert(!HasPublicPoolReuseExecutor<GpuDevice>::value);

template <class T, class = void> struct HasPublicBufferWriteExecutor : std::false_type {};

template <class T>
struct HasPublicBufferWriteExecutor<T,
    std::void_t<decltype(std::declval<T&>().executeBufferWrite(
        std::declval<GpuBuffer&>(), nullptr, 0u, 0u))>> : std::true_type {};

static_assert(!HasPublicBufferWriteExecutor<GpuDevice>::value);
static_assert(std::is_same_v<decltype(&GpuDevice::writeBuffer),
    Status (GpuDevice::*)(GpuBuffer&, const void*, std::uint64_t, std::uint64_t)>);

// Signature checks expose protected methods only to unevaluated test code.
// No receiver is constructed, callback installed or native success fabricated.
class LossBindingSignatureDevice : public tests::CapabilityOverrideDevice {
public:
    using GpuDevice::bindOriginalDeviceNativeLoss;
    using GpuDevice::bindOriginalDeviceNativeResultLoss;
    using GpuDevice::bindOriginalObservedNativeLoss;
};

using LossBindingResult = Result<std::shared_ptr<OriginalDeviceNativeLossBinding>>;
using LossReceiver = const OriginalDeviceNativeLossReceiver&;
using LossQuota = std::shared_ptr<core::CpuMemoryQuota>;
static_assert(std::is_same_v<decltype(&LossBindingSignatureDevice::bindOriginalDeviceNativeLoss),
    LossBindingResult (GpuDevice::*)(
        LossReceiver, const OriginalDeviceNativeLossBudget&, LossQuota)>);
static_assert(
    std::is_same_v<decltype(&LossBindingSignatureDevice::bindOriginalDeviceNativeResultLoss),
        LossBindingResult (GpuDevice::*)(
            LossReceiver, const OriginalDeviceNativeResultLossBudget&, LossQuota)>);
static_assert(std::is_same_v<decltype(&LossBindingSignatureDevice::bindOriginalObservedNativeLoss),
    LossBindingResult (GpuDevice::*)(LossReceiver,
        const OriginalDeviceNativeLossBudget&,
        const OriginalDeviceNativeLossObserverRequest&,
        LossQuota)>);

template <class T, class = void> struct HasPublicLossBindingExecutor : std::false_type {};

template <class T>
struct HasPublicLossBindingExecutor<T,
    std::void_t<decltype(&T::bindOriginalDeviceNativeLoss),
        decltype(&T::bindOriginalDeviceNativeResultLoss),
        decltype(&T::bindOriginalObservedNativeLoss)>> : std::true_type {};

static_assert(!HasPublicLossBindingExecutor<GpuDevice>::value);

struct Observation final {
    std::atomic<unsigned> failures{0};
    std::atomic<unsigned> destroyed{0};
    std::atomic<std::uint64_t> generation{0};
};

class Observer final : public DiagnosticSink {
public:
    explicit Observer(std::shared_ptr<Observation> state,
        DiagnosticOperation operation = DiagnosticOperation::ResourceCreation)
        : state_(std::move(state)), operation_(operation)
    {}

    ~Observer() override { ++state_->destroyed; }

    void observe(const DiagnosticEvent& event) const noexcept override
    {
        assert(!event.status.ok());
        assert(event.deviceGeneration);
        assert(event.operation == operation_);
        state_->generation.store(event.deviceGeneration);
        ++state_->failures;
    }

private:
    const std::shared_ptr<Observation> state_;
    const DiagnosticOperation operation_;
};

void callbackLeaseCustody()
{
    auto state = core::makeShared<Observation>();
    auto observer = core::makeShared<Observer>(state);
    std::weak_ptr<const DiagnosticSink> weak = observer;
    std::shared_ptr<const DeviceDiagnosticChannel> callback;
    std::uint64_t generation = 0;
    {
        DeviceRuntime runtime(observer);
        runtime.publish(DeviceCapabilities{});
        generation = runtime.availability().generation;
        callback = runtime.diagnosticLease();
        observer.reset();
        assert(!weak.expired());
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        callback->report(Status::success(), DiagnosticOperation::ResourceCreation);
        assert(state->failures == 0);
        for (unsigned i = 0; i < 10000; ++i)
            callback->report(
                Status::failure("RHI-TEST-ASYNC-FAILURE"), DiagnosticOperation::ResourceCreation);
        assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    }
    // Models the diagnostic lease only, not native completion or detachment.
    assert(!weak.expired() && state->destroyed == 0);
    std::thread delivery([callback] {
        callback->report(
            Status::failure("RHI-TEST-ASYNC-FAILURE"), DiagnosticOperation::ResourceCreation);
    });
    delivery.join();
    assert(state->failures == 10001 && state->generation == generation);
    callback.reset();
    assert(weak.expired() && state->destroyed == 1);
    DeviceRuntime disabled;
    assert(!disabled.diagnosticLease());
}

void recordingPublicationObservation()
{
    auto state = core::makeShared<Observation>();
    auto observer = core::makeShared<Observer>(state, DiagnosticOperation::Recording);
    std::weak_ptr<const DiagnosticSink> weak = observer;
    core::UniquePtr<CommandEncoder> retained;
    std::uint64_t generation = 0u;
    {
        auto device = createNullDevice(observer);
        generation = device->availability().generation;
        observer.reset();
        retained = device->createCommandEncoder({"RecordingDiagnosticLease"}).takeValue();
        auto first = retained->beginComputePass({});
        assert(first && state->failures == 0u);
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        const auto nested = retained->beginTransferPass({});
        assert(!nested && state->failures == 1u && state->generation == generation);
        const auto open = retained->finish();
        assert(!open && state->failures == 2u);
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        first.value()->end().status().requireSuccess();
        auto finished = retained->finish();
        assert(finished && state->failures == 2u);
        auto foreignState = core::makeShared<Observation>();
        auto foreignObserver =
            core::makeShared<Observer>(foreignState, DiagnosticOperation::Recording);
        auto foreign = createNullDevice(foreignObserver);
        bool rejected = false;
        try {
            DeviceRuntime::bindRecording(*retained, *foreign);
        } catch (const core::DiagnosticError& error) {
            rejected = std::string_view(error.what()) == "RHI-RECORDING-FOREIGN-DIAGNOSTIC-CHANNEL";
        }
        assert(rejected && state->failures == 2u);
        auto secondary = device->createSecondaryCommandEncoder({}).takeValue();
        auto secondaryCommands = secondary->finish();
        assert(secondaryCommands && state->failures == 2u);
        assert(!secondary->finish() && state->failures == 3u);
        auto bundle = device->createRenderBundleEncoder({}).takeValue();
        auto bundleCommands = bundle->finish();
        assert(bundleCommands && state->failures == 3u);
        assert(!bundle->finish() && state->failures == 4u);
    }
    assert(!weak.expired() && state->destroyed == 0u);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    const auto repeated = retained->finish();
    assert(!repeated && state->failures == 5u && state->generation == generation);
    assert(repeated.status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    retained.reset();
    assert(weak.expired() && state->destroyed == 1u);
}

void recordingAllocationObservation()
{
    auto state = core::makeShared<Observation>();
    auto observer = core::makeShared<Observer>(state, DiagnosticOperation::Recording);
    auto device = createNullDevice(observer);
    auto encoder = device->createCommandEncoder({"RecordingAllocationObservation"}).takeValue();
    auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
    std::optional<Result<core::UniquePtr<ComputePassEncoder>>> retained;
    {
        core::CpuMemoryQuotaScope pressure(quota);
        retained.emplace(encoder->beginComputePass({}));
    }
    assert(!*retained && state->failures == 1u);
    assert(retained->status().diagnosticIdView() == "RHI-RECORDING-CPU-ALLOCATION");
    auto retry = encoder->beginComputePass({});
    assert(retry && state->failures == 1u);
    retry.value()->end().status().requireSuccess();
    {
        core::CpuMemoryQuotaScope pressure(quota);
        const auto failed = encoder->finish();
        assert(!failed && state->failures == 2u);
        assert(failed.status().diagnosticIdView() == "RHI-RECORDING-CPU-ALLOCATION");
    }
    assert(!encoder->finish() && state->failures == 3u);
    assert(retained->status().diagnosticIdView() == "RHI-RECORDING-CPU-ALLOCATION");
}

void factoryObservation()
{
    auto state = core::makeShared<Observation>();
    auto observer = core::makeShared<Observer>(state);
    auto device = createNullDevice(observer);
    const auto generation = device->availability().generation;
    observer.reset();
    auto otherState = core::makeShared<Observation>();
    auto otherDevice = createNullDevice(core::makeShared<Observer>(otherState));
    assert(otherDevice->availability().generation != generation);
    TextureDesc desc{"DiagnosticTexture",
        {1, 1, 1},
        TextureFormat::Rgba8Unorm,
        TextureUsage::Sampled | TextureUsage::CopyDst,
        MemoryUsage::GpuOnly,
        ResourceState::Undefined};
    std::array<std::uint8_t, 256> bytes{};
    auto valid =
        ColdTextureInitializationFactory::create(*device, desc, {1, 256, bytes.size(), bytes});
    assert(valid && state->failures == 0);
    auto texture = std::move(valid).takeValue();
    device->retireOriginalDeviceLifetime();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    auto failed =
        ColdTextureInitializationFactory::create(*device, desc, {1, 256, bytes.size(), bytes});
    assert(!failed && std::string_view(failed.status().diagnosticId()) == "RHI-DEVICE-RETIRED");
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    assert(state->failures == 1 && state->generation == generation);
    assert(otherState->failures == 0 && otherDevice->availability().active());
    otherDevice.reset();
    assert(otherState->destroyed == 1);
    texture.reset();
    device.reset();
    assert(state->destroyed == 1);
}

// Negative backend behavior only. This fixture grants no native execution.
class RejectedHeapPayloadDevice final : public tests::CapabilityOverrideDevice {
public:
    RejectedHeapPayloadDevice(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink)
        : CapabilityOverrideDevice(inner, nullptr, std::move(sink))
    {}

    bool publishNull = false;

private:
    Result<core::UniquePtr<GpuMemoryHeap>> executeMemoryHeapCreation(
        std::uint64_t, std::uint64_t, MemoryUsage) override
    {
        if (publishNull)
            return Result<core::UniquePtr<GpuMemoryHeap>>::success({});
        throw std::bad_alloc();
    }
};

// Exercise publication rejection through the real facade. No successful fake
// heap or native payload is introduced by this fixture.
void descriptorPublicationResults()
{
    using ArenaResult = Result<core::UniquePtr<DescriptorArena>>;
    using SetResult = Result<core::UniquePtr<DescriptorSet>>;
    using TableResult = Result<core::UniquePtr<DescriptorTable>>;
    static_assert(std::is_same_v<decltype(&GpuDevice::createOriginalDescriptorArena),
        ArenaResult (GpuDevice::*)(const DescriptorArenaDesc&)>);
    static_assert(std::is_same_v<decltype(&GpuDevice::allocateOriginalDescriptorSet),
        SetResult (GpuDevice::*)(
            const std::shared_ptr<DescriptorArena>&, const DescriptorSetDesc&)>);
    static_assert(std::is_same_v<decltype(&GpuDevice::allocateOriginalDescriptorTable),
        TableResult (GpuDevice::*)(
            const std::shared_ptr<DescriptorArena>&, const DescriptorTableDesc&)>);

    class RejectedArenaDevice final : public tests::CapabilityOverrideDevice {
    public:
        RejectedArenaDevice(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink)
            : CapabilityOverrideDevice(inner, nullptr, std::move(sink))
        {}

        unsigned calls = 0u;
        bool throwAllocation = false;

        Result<core::UniquePtr<DescriptorArena>> executeDescriptorArenaCreation(
            const DescriptorArenaDesc&) override
        {
            ++calls;
            if (throwAllocation)
                throw std::bad_alloc();
            return Result<core::UniquePtr<DescriptorArena>>::failure(
                "RHI-ORIGINAL-DESCRIPTOR-FACTORY-FAILED");
        }
    };

    auto inner = createNullDevice();
    auto state = core::makeShared<Observation>();
    auto domain = core::makeShared<core::CpuMemoryQuota>(65536u);
    auto metadata = core::makeShared<core::CpuMemoryQuota>(65536u);
    auto retained = [&] {
        RejectedArenaDevice device(*inner, core::makeShared<Observer>(state));
        auto missing = device.createOriginalDescriptorArena({});
        auto missingSet = device.allocateOriginalDescriptorSet({}, {});
        auto missingTable = device.allocateOriginalDescriptorTable({}, {});
        assert(!missing && !missingSet && !missingTable);
        assert(missing.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-UNPREPARED");
        assert(missingSet.status().diagnosticIdView() == missing.status().diagnosticIdView()
            && missingTable.status().diagnosticIdView() == missing.status().diagnosticIdView());
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 10000u; ++i) {
            auto result = device.allocateOriginalDescriptorSet({}, {});
            assert(!result
                && result.status().diagnosticIdView() == missing.status().diagnosticIdView());
        }
        assert(!device.calls && state->failures == 10003u);
        assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
        assert(device.prepareOriginalDeviceLifetime({1u, true, 1u, 2u, 65536u}, domain));
        OriginalResourceRegistrationBudget budget;
        budget.contractVersion = 3u;
        budget.prototypeOptIn = true;
        budget.maxDescriptorArenas = 1u;
        budget.maxDescriptorSets = 1u;
        budget.maxDescriptorTables = 1u;
        budget.maxRetainedOwners = 11u;
        budget.maxCpuMetadataBytes = 65536u;
        assert(device.prepareOriginalResourceRegistration(budget, metadata));
        const auto baseline = metadata->liveBytes();
        auto rejected = device.createOriginalDescriptorArena({"Rejected", 1u, 1u});
        assert(!rejected
            && rejected.status().diagnosticIdView() == "RHI-ORIGINAL-DESCRIPTOR-FACTORY-FAILED");
        assert(
            device.calls == 1u && state->failures == 10004u && metadata->liveBytes() == baseline);
        device.throwAllocation = true;
        auto allocation = device.createOriginalDescriptorArena({"Rejected", 1u, 1u});
        assert(!allocation
            && allocation.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-ALLOCATION");
        assert(
            device.calls == 2u && state->failures == 10005u && metadata->liveBytes() == baseline);
        device.retireOriginalDeviceLifetime();
        auto retired = device.createOriginalDescriptorArena({});
        assert(!retired
            && retired.status().diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-RETIRED");
        assert(device.calls == 2u && state->failures == 10006u);
        assert(missing.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-UNPREPARED");
        return rejected;
    }();
    inner.reset();
    assert(state->destroyed == 1u && !domain->liveBytes() && !metadata->liveBytes());
    assert(!retained
        && retained.status().diagnosticIdView() == "RHI-ORIGINAL-DESCRIPTOR-FACTORY-FAILED");
}

void registeredPipelinePublicationResults()
{
    using ComputeResult = Result<core::UniquePtr<ComputePipeline>>;
    using GraphicsResult = Result<core::UniquePtr<RenderPipeline>>;
    static_assert(
        std::is_same_v<decltype(std::declval<GpuDevice&>().createOriginalComputePipeline({}, {})),
            ComputeResult>);
    static_assert(
        std::is_same_v<decltype(std::declval<GpuDevice&>().createOriginalRenderPipeline({}, {})),
            GraphicsResult>);
    static_assert(
        std::is_same_v<decltype(std::declval<GpuDevice&>().createOriginalArtifactComputePipeline(
                           {}, {}, {})),
            ComputeResult>);
    static_assert(
        std::is_same_v<decltype(std::declval<GpuDevice&>().createOriginalArtifactGraphicsPipeline(
                           {}, {}, {})),
            GraphicsResult>);
    static_assert(std::is_same_v<decltype(std::declval<GpuDevice&>()
                                         .createOriginalTableExpansionComputePipeline({}, {}, {})),
        ComputeResult>);
    static_assert(std::is_same_v<decltype(std::declval<GpuDevice&>()
                                         .createOriginalTableExpansionGraphicsPipeline({}, {}, {})),
        GraphicsResult>);
    auto state = core::makeShared<Observation>();
    auto device =
        createNullDevice(core::makeShared<Observer>(state, DiagnosticOperation::PipelineCreation));
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    auto retained = device->createOriginalComputePipeline({}, {});
    assert(!retained
        && retained.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-UNPREPARED");
    for (unsigned i = 0u; i < 1000u; ++i) {
        auto compute = device->createOriginalComputePipeline({}, {});
        auto graphics = device->createOriginalRenderPipeline({}, {});
        auto artifactCompute =
            device->createOriginalArtifactComputePipeline({}, {1u, true, 65536u}, {});
        auto artifactGraphics =
            device->createOriginalArtifactGraphicsPipeline({}, {1u, true, 65536u}, {});
        auto tableCompute =
            device->createOriginalTableExpansionComputePipeline({}, {1u, true, 65536u}, {});
        auto tableGraphics =
            device->createOriginalTableExpansionGraphicsPipeline({}, {1u, true, 65536u}, {});
        for (const auto* status : std::array{&compute.status(),
                 &graphics.status(),
                 &artifactCompute.status(),
                 &artifactGraphics.status(),
                 &tableCompute.status(),
                 &tableGraphics.status()})
            assert(!status->ok()
                && status->diagnosticIdView() == retained.status().diagnosticIdView());
    }
    assert(state->failures == 6001u);
    // Sharing propagates the exact operation failure and does not report it a
    // second time, allocate a control block, or replace the original diagnostic.
    auto shared = OriginalRegisteredPipeline::shareAcceptedOriginal(std::move(retained));
    assert(!shared && shared.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-UNPREPARED");
    assert(state->failures == 6001u
        && allocations == core::defaultCpuAllocator().stats().allocationCount);
    device.reset();
    assert(state->destroyed == 1u
        && shared.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-UNPREPARED");
    auto contextFailure =
        ComputeResult::failure(Status::failure("RHI-ACCEPTED-COMPUTE-FACTORY-WRAPPER-SEAL",
            {{DiagnosticContextField::DeviceGeneration, 7u}}));
    auto propagated = OriginalRegisteredPipeline::shareAcceptedOriginal(std::move(contextFailure));
    assert(!propagated && propagated.status().contextCount() == 1u
        && propagated.status().context()[0].value == 7u);
}

void layoutPublicationResults()
{
    using Signature =
        Result<core::UniquePtr<PipelineLayout>> (GpuDevice::*)(const PipelineLayoutDesc&);
    static_assert(std::is_same_v<decltype(&GpuDevice::createOriginalPipelineLayout), Signature>);

    class LayoutExecutor final : public tests::CapabilityOverrideDevice {
    public:
        LayoutExecutor(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink)
            : CapabilityOverrideDevice(inner, nullptr, std::move(sink)), inner_(inner)
        {}

        unsigned calls = 0u;
        bool throwAllocation = false;
        bool publishCandidate = false;
        bool lost = false;

        Result<core::UniquePtr<PipelineLayout>> executePipelineLayoutCreation(
            const PipelineLayoutDesc& desc) override
        {
            ++calls;
            if (throwAllocation)
                throw std::bad_alloc();
            return publishCandidate ? inner_.createPipelineLayout(desc)
                                    : Result<core::UniquePtr<PipelineLayout>>::failure(
                                          "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
        }

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        GpuDevice& inner_;
    };

    auto inner = createNullDevice();
    auto state = core::makeShared<Observation>();
    auto domain = core::makeShared<core::CpuMemoryQuota>(65536u);
    auto metadata = core::makeShared<core::CpuMemoryQuota>(65536u);
    auto retained = [&] {
        LayoutExecutor device(
            *inner, core::makeShared<Observer>(state, DiagnosticOperation::PipelineCreation));
        auto missing = device.createOriginalPipelineLayout({});
        assert(!missing
            && missing.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-UNPREPARED");
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 10000u; ++i) {
            const auto failure = device.createOriginalPipelineLayout({});
            assert(!failure
                && failure.status().diagnosticIdView() == missing.status().diagnosticIdView());
        }
        assert(!device.calls && state->failures == 10001u);
        assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
        assert(device.prepareOriginalDeviceLifetime({1u, true, 1u, 2u, 65536u}, domain));
        OriginalResourceRegistrationBudget budget;
        budget.contractVersion = 2u;
        budget.prototypeOptIn = true;
        budget.maxPipelineLayouts = 1u;
        budget.maxRetainedOwners = 5u;
        budget.maxCpuMetadataBytes = 65536u;
        assert(device.prepareOriginalResourceRegistration(budget, metadata));
        const auto baseline = metadata->liveBytes();
        auto refused = device.createOriginalPipelineLayout({});
        assert(!refused
            && refused.status().diagnosticIdView() == "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
        assert(
            device.calls == 1u && state->failures == 10002u && metadata->liveBytes() == baseline);
        device.throwAllocation = true;
        auto allocation = device.createOriginalPipelineLayout({});
        assert(!allocation
            && allocation.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-ALLOCATION");
        assert(
            device.calls == 2u && state->failures == 10003u && metadata->liveBytes() == baseline);
        device.throwAllocation = false;
        device.publishCandidate = true;
        auto first = device.createOriginalPipelineLayout({}).takeValue();
        const auto generation = first->originalResourceRegistration().generation();
        const auto charged = metadata->liveBytes();
        const auto capacityAllocations = core::defaultCpuAllocator().stats().allocationCount;
        auto capacity = device.createOriginalPipelineLayout({});
        assert(!capacity
            && capacity.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-KIND-CAPACITY");
        assert(device.calls == 3u && state->failures == 10004u && metadata->liveBytes() == charged);
        assert(capacityAllocations == core::defaultCpuAllocator().stats().allocationCount);
        first.reset();
        assert(metadata->liveBytes() == baseline);
        auto second = device.createOriginalPipelineLayout({}).takeValue();
        assert(second->originalResourceRegistration().generation() > generation);
        assert(device.calls == 4u && state->failures == 10004u);
        second.reset();
        device.lost = true;
        auto lost = device.createOriginalPipelineLayout({});
        assert(!lost && lost.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        assert(lost.status().contextCount() == 1u
            && lost.status().context()[0].field == DiagnosticContextField::DeviceGeneration
            && lost.status().context()[0].value == device.availability().generation);
        assert(
            device.calls == 4u && state->failures == 10005u && metadata->liveBytes() == baseline);
        device.lost = false;
        const auto terminal = device.createOriginalPipelineLayout({});
        assert(!terminal && terminal.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        assert(
            device.calls == 4u && state->failures == 10006u && metadata->liveBytes() == baseline);
        assert(capacity.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-KIND-CAPACITY");
        assert(refused.status().diagnosticIdView() == "RHI-ORIGINAL-PIPELINE-FACTORY-FAILED");
        return lost;
    }();
    inner.reset();
    assert(state->destroyed == 1u && !domain->liveBytes() && !metadata->liveBytes());
    assert(!retained && retained.status().diagnosticIdView() == "RHI-DEVICE-LOST");
    assert(retained.status().contextCount() == 1u);
}

void heapPublicationFailureCustody()
{
    class RejectedPublication final : public tests::CapabilityOverrideDevice {
    public:
        RejectedPublication(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink)
            : CapabilityOverrideDevice(inner, nullptr, std::move(sink))
        {}

        unsigned calls = 0u;
        bool throwAllocation = false;

    private:
        Result<core::UniquePtr<GpuMemoryHeap>> executeMemoryHeapCreation(
            std::uint64_t sizeBytes, std::uint64_t, MemoryUsage) override
        {
            return createOriginalMemoryHeap([&]() -> Result<core::UniquePtr<GpuMemoryHeap>> {
                ++calls;
                if (throwAllocation)
                    throw std::bad_alloc();
                const char diagnostic[] = "RHI-TEST-HEAP-CANDIDATE-REFUSED";
                return Result<core::UniquePtr<GpuMemoryHeap>>::failure(Status::failure(
                    diagnostic, {{DiagnosticContextField::RequestedBytes, sizeBytes}}));
            });
        }
    };

    auto inner = createNullDevice();
    auto state = core::makeShared<Observation>();
    auto retained = [&] {
        RejectedPublication device(*inner, core::makeShared<Observer>(state));
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        auto first = device.createMemoryHeap(4096u, 256u, MemoryUsage::Transient);
        for (unsigned i = 0u; i < 10000u; ++i) {
            const auto failure = device.createMemoryHeap(4096u, 256u, MemoryUsage::Transient);
            assert(!failure
                && failure.status().diagnosticIdView() == "RHI-TEST-HEAP-CANDIDATE-REFUSED");
            assert(failure.status().contextCount() == 1u
                && failure.status().context()[0].field == DiagnosticContextField::RequestedBytes
                && failure.status().context()[0].value == 4096u);
        }
        assert(device.calls == 10001u && state->failures == 10001u);
        device.throwAllocation = true;
        const auto allocation = device.createMemoryHeap(4096u, 256u, MemoryUsage::Transient);
        assert(!allocation
            && allocation.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-ALLOCATION");
        assert(device.calls == 10002u && state->failures == 10002u);
        device.retireOriginalDeviceLifetime();
        const auto retired = device.createMemoryHeap(4096u, 256u, MemoryUsage::Transient);
        assert(!retired && retired.status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
        assert(device.calls == 10002u && state->failures == 10003u);
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        return first;
    }();
    inner.reset();
    assert(!retained && retained.status().diagnosticIdView() == "RHI-TEST-HEAP-CANDIDATE-REFUSED");
    assert(retained.status().contextCount() == 1u && retained.status().context()[0].value == 4096u);
}

void heapBackendFailures()
{
    auto inner = createNullDevice();
    auto state = core::makeShared<Observation>();
    RejectedHeapPayloadDevice device(*inner, core::makeShared<Observer>(state));
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    auto failed = device.createMemoryHeap(4096, 256, MemoryUsage::Transient);
    assert(!failed
        && std::string_view(failed.status().diagnosticId()) == "RHI-MEMORY-HEAP-CPU-ALLOCATION");
    assert(failed.status().contextCount() == 1);
    assert(failed.status().context()[0].field == DiagnosticContextField::RequestedBytes);
    assert(failed.status().context()[0].value == 4096);
    assert(state->failures == 1 && !inner->memoryStats().allocatedBytes);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    device.publishNull = true;
    bool invariantRejected = false;
    try {
        auto forbidden = device.createMemoryHeap(4096, 256, MemoryUsage::Transient);
        (void)forbidden;
    } catch (const core::DiagnosticError& error) {
        invariantRejected =
            std::string_view(error.what()) == "RHI-MEMORY-HEAP-SUCCESS-OWNER-REQUIRED";
    }
    assert(invariantRejected && state->failures == 1 && !inner->memoryStats().allocatedBytes);
}

void heapFactoryObservation()
{
    auto state = core::makeShared<Observation>();
    auto device = createNullDevice(core::makeShared<Observer>(state));
    const auto generation = device->availability().generation;
    auto failed = device->createMemoryHeap(1024, 0, MemoryUsage::Transient);
    assert(!failed && state->failures == 1);
    assert(std::string_view(failed.status().diagnosticId()) == "RHI-HEAP-ALIGNMENT-INVALID");
    auto valid = device->createMemoryHeap(1024, 256, MemoryUsage::Transient);
    assert(valid && state->failures == 1 && !valid.status().diagnosticId());
    auto heap = std::move(valid).takeValue();
    assert(heap && !heap->supportsAliasing());
    // A later success cannot overwrite a previous operation's owned failure.
    assert(std::string_view(failed.status().diagnosticId()) == "RHI-HEAP-ALIGNMENT-INVALID");
    heap.reset();
    assert(!device->memoryStats().allocatedBytes);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 10000; ++i) {
        auto invalid = device->createMemoryHeap(1024, 0, MemoryUsage::Transient);
        assert(!invalid
            && std::string_view(invalid.status().diagnosticId()) == "RHI-HEAP-ALIGNMENT-INVALID");
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(state->failures == 10001);
    device->retireOriginalDeviceLifetime();
    auto retired = device->createMemoryHeap(1024, 256, MemoryUsage::Transient);
    assert(!retired && std::string_view(retired.status().diagnosticId()) == "RHI-DEVICE-RETIRED");
    assert(retired.status().contextCount() == 1);
    assert(retired.status().context()[0].field == DiagnosticContextField::DeviceGeneration);
    assert(retired.status().context()[0].value == generation);
    assert(state->generation == generation && state->failures == 10002);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

// Default candidate executors only refuse; this cannot validate native payloads.
void queryCandidateFailureCustody()
{
    class UnavailableCandidateDevice final : public tests::CapabilityOverrideDevice {
    public:
        UnavailableCandidateDevice(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink)
            : CapabilityOverrideDevice(inner, nullptr, std::move(sink))
        {}

        using GpuDevice::createOriginalQueryPoolCandidate;
    };

    using Signature = Result<std::shared_ptr<QueryPool>> (GpuDevice::*)(
        std::shared_ptr<const QueryPoolInputSnapshot>,
        const OriginalQueryPoolCreationBudget&,
        std::shared_ptr<core::CpuMemoryQuota>);
    static_assert(
        std::is_same_v<decltype(&UnavailableCandidateDevice::createOriginalQueryPoolCandidate),
            Signature>);
    auto inner = createNullDevice();
    auto state = core::makeShared<Observation>();
    auto sink = core::makeShared<Observer>(state);
    auto retained = [&] {
        UnavailableCandidateDevice device(*inner, sink);
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 10000u; ++i) {
            const auto result = device.createOriginalQueryPoolCandidate({}, {}, {});
            assert(!result
                && std::string_view(result.status().diagnosticId())
                    == "RHI-ORIGINAL-QUERY-FACTORY-UNAVAILABLE");
        }
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        assert(!state->failures);
        return device.createOriginalQueryPoolCandidate({}, {}, {});
    }();
    inner.reset();
    assert(!retained && !state->failures
        && std::string_view(retained.status().diagnosticId())
            == "RHI-ORIGINAL-QUERY-FACTORY-UNAVAILABLE");
}

void queryFactoryObservation()
{
    auto state = core::makeShared<Observation>();
    auto device = createNullDevice(core::makeShared<Observer>(state));
    auto other = createNullDevice();
    const auto generation = device->availability().generation;
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    // The original query profile cannot be created without its registry. A
    // validator factory failure must neither publish an owner nor allocate.
    auto original = device->createOriginalQueryPool({}, {}, {});
    assert(!original && original.status().contextCount() == 0);
    assert(std::string_view(original.status().diagnosticId())
        == "RHI-ORIGINAL-QUERY-REGISTRATION-REQUIRED");
    for (unsigned i = 0; i < 10000; ++i) {
        auto result = device->createOriginalQueryPool({}, {}, {});
        assert(!result
            && std::string_view(result.status().diagnosticId())
                == "RHI-ORIGINAL-QUERY-REGISTRATION-REQUIRED");
    }
    assert(state->failures == 10001 && state->generation == generation);
    auto unobserved = other->createOriginalQueryPool({}, {}, {});
    assert(!unobserved
        && std::string_view(unobserved.status().diagnosticId())
            == original.status().diagnosticId());
    assert(state->failures == 10001);
    device->retireOriginalDeviceLifetime();
    auto retired = device->createOriginalQueryPool({}, {}, {});
    assert(!retired && std::string_view(retired.status().diagnosticId()) == "RHI-DEVICE-RETIRED");
    assert(retired.status().contextCount() == 1);
    assert(retired.status().context()[0].field == DiagnosticContextField::DeviceGeneration);
    assert(retired.status().context()[0].value == generation);
    assert(state->failures == 10002);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    device.reset();
    assert(state->destroyed == 1);
    // Failure identity is owned by the result, independent of later operations
    // and destruction of the factory/observer that reported it.
    assert(std::string_view(original.status().diagnosticId())
        == "RHI-ORIGINAL-QUERY-REGISTRATION-REQUIRED");
}

// Fault injection proves the shared facade admission/reporting boundary, not
// the existence of any native query payload or capability.
class RejectedQueryPayloadDevice final : public tests::CapabilityOverrideDevice {
public:
    RejectedQueryPayloadDevice(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink)
        : CapabilityOverrideDevice(inner, nullptr, std::move(sink))
    {}

    unsigned dispatchCount = 0;
    bool publishNull = false;

private:
    Result<core::UniquePtr<QueryPool>> executeQueryPoolCreation(const QueryPoolDesc&) override
    {
        ++dispatchCount;
        if (publishNull)
            return Result<core::UniquePtr<QueryPool>>::success({});
        throw std::bad_alloc();
    }
};

void ordinarySamplerFactoryObservation()
{
    class FailedSamplerDevice final : public tests::CapabilityOverrideDevice {
    public:
        FailedSamplerDevice(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink)
            : CapabilityOverrideDevice(inner, nullptr, std::move(sink))
        {}

        unsigned calls = 0u;
        bool allocationFailure = false;
        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        Result<core::UniquePtr<GpuSampler>> executeSamplerCreation(const SamplerDesc&) override
        {
            ++calls;
            if (allocationFailure)
                throw std::bad_alloc();
            return Result<core::UniquePtr<GpuSampler>>::failure("RHI-TEST-SAMPLER-PAYLOAD");
        }
    };

    auto state = core::makeShared<Observation>();
    auto inner = createNullDevice(core::makeShared<Observer>(state));
    auto created = inner->createSampler({});
    assert(created && created.value() && state->failures == 0u);
    auto owner = std::move(created).takeValue();
    assert(owner->id().isValid());
    assert(owner->originalResourceRegistration().diagnostic()); // No implicit opt-in.
    owner.reset();
    auto failure = Status::success();
    {
        FailedSamplerDevice device(*inner, core::makeShared<Observer>(state));
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 1000u; ++i) {
            auto result = device.createSampler({});
            assert(!result && result.status().diagnosticIdView() == "RHI-TEST-SAMPLER-PAYLOAD");
            assert(result.status().contextCount() == 1u);
            failure = result.status();
        }
        assert(device.calls == 1000u && state->failures == 1000u);
        device.allocationFailure = true;
        auto exhausted = device.createSampler({});
        assert(!exhausted
            && exhausted.status().diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-ALLOCATION");
        device.lost = true;
        auto lost = device.createSampler({});
        assert(!lost && lost.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        device.lost = false;
        auto stillLost = device.createSampler({});
        assert(!stillLost && stillLost.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        assert(device.calls == 1001u && state->failures == 1003u);
        assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    }
    assert(failure.diagnosticIdView() == "RHI-TEST-SAMPLER-PAYLOAD");
    const auto generation = inner->availability().generation;
    inner->retireOriginalDeviceLifetime();
    auto retired = inner->createSampler({});
    assert(!retired && retired.status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
    assert(retired.status().context()[0].value == generation);
    assert(state->failures == 1004u);
}

void ordinaryQueryFactoryObservation()
{
    auto state = core::makeShared<Observation>();
    auto device = createNullDevice(core::makeShared<Observer>(state));
    auto unobservedDevice = createNullDevice();
    QueryPoolDesc desc;
    desc.count = 2u;
    const auto generation = device->availability().generation;
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    auto first = device->createQueryPool(desc);
    assert(
        !first && std::string_view(first.status().diagnosticId()) == "RHI-NULL-QUERY-UNAVAILABLE");
    for (unsigned i = 0; i < 10000; ++i) {
        auto result = device->createQueryPool(desc);
        assert(!result && result.status().contextCount() == 0);
        assert(std::string_view(result.status().diagnosticId()) == first.status().diagnosticId());
    }
    auto unobserved = unobservedDevice->createQueryPool(desc);
    assert(!unobserved
        && std::string_view(unobserved.status().diagnosticId()) == first.status().diagnosticId());
    assert(state->failures == 10001 && state->generation == generation);
    device->retireOriginalDeviceLifetime();
    auto retired = device->createQueryPool(desc);
    assert(!retired && std::string_view(retired.status().diagnosticId()) == "RHI-DEVICE-RETIRED");
    assert(retired.status().contextCount() == 1);
    assert(retired.status().context()[0].field == DiagnosticContextField::DeviceGeneration);
    assert(retired.status().context()[0].value == generation);
    assert(state->failures == 10002);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    device.reset();
    assert(std::string_view(first.status().diagnosticId()) == "RHI-NULL-QUERY-UNAVAILABLE");

    auto failureState = core::makeShared<Observation>();
    RejectedQueryPayloadDevice failure(*unobservedDevice, core::makeShared<Observer>(failureState));
    auto badAlloc = failure.createQueryPool(desc);
    assert(!badAlloc && failure.dispatchCount == 1 && failureState->failures == 1);
    assert(std::string_view(badAlloc.status().diagnosticId()) == "RHI-QUERY-POOL-CPU-ALLOCATION");
    failure.publishNull = true;
    bool invariantRejected = false;
    try {
        auto forbidden = failure.createQueryPool(desc);
        (void)forbidden;
    } catch (const core::DiagnosticError& error) {
        invariantRejected =
            std::string_view(error.what()) == "RHI-QUERY-POOL-SUCCESS-OWNER-REQUIRED";
    }
    assert(invariantRejected && failure.dispatchCount == 2 && failureState->failures == 1);
    failure.retireOriginalDeviceLifetime();
    auto inactive = failure.createQueryPool(desc);
    assert(!inactive && failure.dispatchCount == 2 && failureState->failures == 2);
}

// A validator fixture exercises the unavailable base contract only. It does
// not stand in for a native query owner or establish completion semantics.
void unavailableQueryResetStatus()
{
    class UnavailableQuery final : public QueryPool {
    public:
        std::uint32_t count() const override { return 2u; }

        QueryType type() const override { return QueryType::Timestamp; }
    };

    auto retained = Status::success();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    {
        UnavailableQuery query;
        retained = query.reset();
        for (unsigned i = 0; i < 10000u; ++i) {
            const auto status = query.reset();
            assert(!status
                && std::string_view(status.diagnosticId())
                    == "RHI query-pool reset is unavailable");
        }
    }
    assert(!retained
        && std::string_view(retained.diagnosticId()) == "RHI query-pool reset is unavailable");
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

// Fault injection establishes reporting and state preservation only, never
// native support. Actual pending payload custody is exercised by Vulkan tests.
void queryObservationResults()
{
    class ValidatorQuery final : public QueryPool {
    public:
        std::uint32_t count() const override { return 2u; }

        QueryType type() const override { return QueryType::Timestamp; }
    };

    class ObservationQuery final : public QueryPool {
    public:
        std::uint32_t count() const override { return 2u; }

        QueryType type() const override { return QueryType::Timestamp; }

        bool exhaustCpu = false;
        bool rejectReset = false;
        unsigned resetCalls = 0u;
        QueryExecutionState observed = QueryExecutionState::Pending;

    private:
        Status executeReset() override
        {
            ++resetCalls;
            if (exhaustCpu)
                throw std::bad_alloc();
            if (rejectReset)
                return Status::failure("RHI-TEST-QUERY-RESET-REFUSED",
                    {{DiagnosticContextField::ResourceIdentity, 42u}});
            observed = QueryExecutionState::NotRecorded;
            return Status::success();
        }

        Result<QueryExecutionStatus> executeStatusObservation() const override
        {
            if (exhaustCpu)
                throw std::bad_alloc();
            QueryExecutionStatus status;
            status.state = observed;
            status.count = count();
            return Result<QueryExecutionStatus>::success(std::move(status));
        }
    };

    auto retained = Status::success();
    auto retainedReset = Status::success();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    {
        ValidatorQuery validator;
        for (unsigned i = 0; i < 10000u; ++i) {
            const auto result = validator.executionStatus();
            assert(!result);
            retained = result.status();
        }
        assert(std::string_view(retained.diagnosticId())
            == "RHI query-pool execution status is not exposed by this backend");
        ObservationQuery query;
        query.exhaustCpu = true;
        for (unsigned i = 0; i < 10000u; ++i) {
            const auto result = query.executionStatus();
            assert(!result);
            retained = result.status();
            assert(std::string_view(retained.diagnosticId())
                == "RHI-QUERY-OBSERVATION-CPU-ALLOCATION");
        }
        query.exhaustCpu = false;
        for (const auto state : {QueryExecutionState::NotRecorded,
                 QueryExecutionState::Recorded,
                 QueryExecutionState::Pending,
                 QueryExecutionState::Available,
                 QueryExecutionState::DiagnosticFailure}) {
            query.observed = state;
            const auto result = query.executionStatus();
            assert(result && result.value().state == state && result.value().count == 2u);
        }
        query.observed = QueryExecutionState::Available;
        query.exhaustCpu = true;
        const auto exhausted = query.reset();
        assert(!exhausted && exhausted.diagnosticIdView() == "RHI-QUERY-RESET-CPU-ALLOCATION"
            && query.observed == QueryExecutionState::Available);
        query.exhaustCpu = false;
        query.rejectReset = true;
        retainedReset = query.reset();
        assert(!retainedReset && retainedReset.diagnosticIdView() == "RHI-TEST-QUERY-RESET-REFUSED"
            && retainedReset.contextCount() == 1u
            && retainedReset.context()[0].field == DiagnosticContextField::ResourceIdentity
            && retainedReset.context()[0].value == 42u
            && query.observed == QueryExecutionState::Available);
        query.rejectReset = false;
        assert(query.reset() && query.resetCalls == 3u
            && query.executionStatus().takeValue().state == QueryExecutionState::NotRecorded);
    }
    assert(std::string_view(retained.diagnosticId()) == "RHI-QUERY-OBSERVATION-CPU-ALLOCATION");
    assert(retainedReset.diagnosticIdView() == "RHI-TEST-QUERY-RESET-REFUSED"
        && retainedReset.contextCount() == 1u && retainedReset.context()[0].value == 42u);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

// Tests shared admission under actual CPU quota exhaustion. No native work or
// completion is synthesized; the executor must fail before state mutation.
void poolReuseAdmissionResults()
{
    class AdmissionProbe final : public tests::CapabilityOverrideDevice {
    public:
        explicit AdmissionProbe(GpuDevice& inner) : CapabilityOverrideDevice(inner, nullptr) {}

        unsigned calls = 0u;
        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        Status executeTexturePoolReuse(GpuTexture&) override { return exhaust(); }

        Status executeBufferPoolReuse(GpuBuffer&) override { return exhaust(); }

        Status exhaust()
        {
            ++calls;
            core::pmr::Vector<std::byte> bytes;
            bytes.resize(1u);
            return Status::failure("RHI-TEST-POOL-QUOTA-NOT-EXHAUSTED");
        }
    };

    auto inner = createNullDevice();
    auto texture = inner
                       ->createTexture({"PoolAdmission",
                           {1u, 1u, 1u},
                           TextureFormat::Rgba8Unorm,
                           TextureUsage::CopyDst,
                           MemoryUsage::GpuOnly,
                           ResourceState::Undefined})
                       .takeValue();
    auto buffer = inner
                      ->createBuffer({"PoolAdmission",
                          256u,
                          ResourceUsage::CopyDst,
                          MemoryUsage::GpuOnly,
                          ResourceState::Undefined})
                      .takeValue();
    assert(texture && buffer);
    AdmissionProbe exhausted(*inner);
    AdmissionProbe lost(*inner);
    AdmissionProbe retired(*inner);
    lost.lost = true;
    retired.retireOriginalDeviceLifetime();
    auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
    core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes());
    assert(pressure.charged());
    auto retained = Status::success();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    {
        core::CpuMemoryQuotaScope scope(quota);
        for (unsigned i = 0u; i < 10000u; ++i) {
            const auto textureFailure = exhausted.prepareTextureForPoolReuse(*texture);
            retained = exhausted.prepareBufferForPoolReuse(*buffer);
            assert(!textureFailure
                && std::string_view(textureFailure.diagnosticId())
                    == "RHI-POOL-REUSE-TEXTURE-CPU-ALLOCATION");
            assert(!retained
                && std::string_view(retained.diagnosticId())
                    == "RHI-POOL-REUSE-BUFFER-CPU-ALLOCATION");
            assert(retained.contextCount() == 1u
                && retained.context()[0].field == DiagnosticContextField::ResourceIdentity
                && retained.context()[0].value == buffer->id().value);
            for (auto* terminal : {&lost, &retired}) {
                const auto a = terminal->prepareTextureForPoolReuse(*texture);
                const auto b = terminal->prepareBufferForPoolReuse(*buffer);
                const auto state = terminal->availability();
                assert(!a && !b && std::string_view(a.diagnosticId()) == state.diagnosticId
                    && std::string_view(b.diagnosticId()) == state.diagnosticId);
                assert(a.contextCount() == 2u && b.contextCount() == 2u);
                assert(a.context()[0].field == DiagnosticContextField::DeviceGeneration
                    && a.context()[0].value == state.generation);
            }
        }
    }
    assert(exhausted.calls == 20000u && lost.calls == 0u && retired.calls == 0u);
    assert(texture->state() == ResourceState::Undefined
        && buffer->state() == ResourceState::Undefined);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(std::string_view(retained.diagnosticId()) == "RHI-POOL-REUSE-BUFFER-CPU-ALLOCATION");
}

class BufferWriteProbe final : public tests::CapabilityOverrideDevice {
public:
    using CapabilityOverrideDevice::CapabilityOverrideDevice;
    unsigned calls = 0u;
    bool lost = false;

private:
    bool backendDeviceLost() const noexcept override { return lost; }

    Status executeBufferWrite(GpuBuffer&, const void*, std::uint64_t, std::uint64_t) override
    {
        ++calls;
        throw std::bad_alloc();
    }
};

void bufferWriteResults()
{
    auto state = core::makeShared<Observation>();
    auto device =
        createNullDevice(core::makeShared<Observer>(state, DiagnosticOperation::Transfer));
    auto peer = createNullDevice();
    const BufferDesc desc{
        "BufferWrite", 16u, ResourceUsage::CopyDst, MemoryUsage::CpuToGpu, ResourceState::CopyDst};
    auto buffer = device->createBuffer(desc).takeValue();
    auto foreign = peer->createBuffer(desc).takeValue();
    assert(buffer && foreign);
    tests::PoolReuseResultFixture::CopiedBuffer copied(*buffer);
    assert(copied.id() == buffer->id());
    const std::array<unsigned, 4u> bytes{1u, 2u, 3u, 4u};
    auto retained = device->writeBuffer(*buffer, nullptr, sizeof(bytes));
    assert(!retained && retained.diagnosticIdView() == "Null RHI buffer write desc is invalid");
    assert(device->writeBuffer(*buffer, bytes.data(), sizeof(bytes)));
    assert(device->writeBuffer(copied, bytes.data(), sizeof(bytes)).diagnosticIdView()
        == "RHI-NULL-BUFFER-WRITE-ORIGINAL-OWNER");
    for (const auto offset : {UINT64_MAX, UINT64_MAX - 3u, std::uint64_t{17u}}) {
        const auto failed = device->writeBuffer(*buffer, bytes.data(), sizeof(bytes), offset);
        assert(!failed && failed.diagnosticIdView() == "Null RHI buffer write desc is invalid");
    }
    const auto wrong = device->writeBuffer(*foreign, bytes.data(), sizeof(bytes));
    assert(!wrong && wrong.diagnosticIdView() == "RHI-NULL-BUFFER-WRITE-ORIGINAL-OWNER");
    assert(wrong.contextCount() == 3u);
    assert(wrong.context()[0].field == DiagnosticContextField::DeviceGeneration
        && wrong.context()[0].value == device->availability().generation);
    assert(wrong.context()[1].field == DiagnosticContextField::ResourceIdentity
        && wrong.context()[1].value == foreign->id().value);
    buffer->sealHostWrites();
    assert(device->writeBuffer(*buffer, bytes.data(), sizeof(bytes)).diagnosticIdView()
        == "RHI-BUFFER-HOST-WRITES-SEALED");

    // The Result owns the ID even if the injection's borrowed source changes.
    {
        tests::CapabilityOverrideDevice injected(*peer, nullptr);
        std::array<char, 32u> transient{"RHI-TEST-WRITE-TRANSIENT"};
        injected.failBufferWritesWithDiagnostic(desc.label, true, transient.data());
        retained = injected.writeBuffer(*foreign, bytes.data(), sizeof(bytes));
        transient.fill('x');
        assert(!retained && retained.diagnosticIdView() == "RHI-TEST-WRITE-TRANSIENT");
        assert(injected.injectedBufferWriteFailures() == 1u);
        assert(injected.bufferWriteAttempts() == 1u);
        injected.failBufferWrites(desc.label, false);
        assert(injected.writeBuffer(*foreign, bytes.data(), sizeof(bytes)).diagnosticIdView()
            == "TEST-BUFFER-UPLOAD-FAILED");

        BufferWriteProbe exhausted(*peer, nullptr);
        BufferWriteProbe lost(*peer, nullptr);
        BufferWriteProbe retired(*peer, nullptr);
        lost.lost = true;
        retired.retireOriginalDeviceLifetime();
        const auto failures = state->failures.load();
        auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
        core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes());
        assert(pressure.charged());
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        {
            core::CpuMemoryQuotaScope scope(quota);
            for (unsigned i = 0u; i < 10000u; ++i) {
                assert(!device->writeBuffer(*foreign, bytes.data(), sizeof(bytes)));
                assert(
                    exhausted.writeBuffer(*foreign, bytes.data(), sizeof(bytes)).diagnosticIdView()
                    == "RHI-BUFFER-WRITE-CPU-ALLOCATION");
                assert(lost.writeBuffer(*foreign, bytes.data(), sizeof(bytes)).diagnosticIdView()
                    == "RHI-DEVICE-LOST");
                assert(retired.writeBuffer(*foreign, bytes.data(), sizeof(bytes)).diagnosticIdView()
                    == "RHI-DEVICE-RETIRED");
                assert(peer->writeBuffer(*foreign, bytes.data(), sizeof(bytes)));
            }
            Status::success().requireSuccess();
        }
        assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
        assert(state->failures == failures + 10000u && exhausted.calls == 10000u);
        assert(!lost.calls && !retired.calls);
    }
    foreign.reset();
    buffer.reset();
    peer.reset();
    device.reset();
    assert(retained.diagnosticIdView() == "RHI-TEST-WRITE-TRANSIENT");
    assert(state->destroyed == 1u);
}

void devicePreparationResults()
{
    using LifetimeBudget = OriginalDeviceLifetimeBudget;
    using Quota = std::shared_ptr<core::CpuMemoryQuota>;
    static_assert(std::is_same_v<decltype(&GpuDevice::prepareOriginalDeviceLifetime),
        Status (GpuDevice::*)(const LifetimeBudget&, Quota)>);
    static_assert(std::is_same_v<decltype(&GpuDevice::detachOriginalDeviceNativeLoss),
        Status (GpuDevice::*)() noexcept>);
    static_assert(std::is_same_v<decltype(&GpuDevice::prepareOriginalResourceRegistration),
        Status (GpuDevice::*)(const OriginalResourceRegistrationBudget&, Quota)>);
    static_assert(std::is_same_v<decltype(&GpuDevice::prepareOriginalDeviceNativeResultLoss),
        Status (GpuDevice::*)(const OriginalDeviceNativeResultLossBudget&, Quota)>);
    constexpr std::uint64_t bytes = 65536u;
    const LifetimeBudget lifetime{1u, true, 1u, 2u, bytes};
    const OriginalResourceRegistrationBudget registration{1u, true, 1u, 0u, 0u, 5u, bytes};
    auto domainQuota = core::makeShared<core::CpuMemoryQuota>(bytes);
    auto registryQuota = core::makeShared<core::CpuMemoryQuota>(bytes);
    auto state = core::makeShared<Observation>();
    auto device =
        createNullDevice(core::makeShared<Observer>(state, DiagnosticOperation::Preparation));
    auto retained = device->prepareOriginalDeviceLifetime(lifetime, {});
    assert(!retained && retained.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-QUOTA");
    assert(retained.contextCount() == 1u
        && retained.context()[0].field == DiagnosticContextField::DeviceGeneration
        && retained.context()[0].value == device->availability().generation);
    assert(state->failures == 1u);
    {
        core::CpuMemoryQuotaLease pressure(domainQuota, bytes);
        assert(pressure.charged());
        retained = device->prepareOriginalDeviceLifetime(lifetime, domainQuota);
        assert(retained.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-ALLOCATION");
        assert(device->originalDeviceLifetimeTicket().diagnostic());
    }
    assert(device->prepareOriginalDeviceLifetime(lifetime, domainQuota));
    const auto lifetimeBytes = domainQuota->liveBytes();
    {
        core::CpuMemoryQuotaLease pressure(registryQuota, bytes);
        assert(pressure.charged());
        const auto failed =
            device->prepareOriginalResourceRegistration(registration, registryQuota);
        assert(failed.diagnosticIdView() == "RHI-ORIGINAL-REGISTRATION-ALLOCATION");
    }
    assert(device->prepareOriginalResourceRegistration(registration, registryQuota));
    const auto registryBytes = registryQuota->liveBytes();
    const auto failures = state->failures.load();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    {
        core::CpuMemoryQuotaLease lifetimePressure(domainQuota, bytes - lifetimeBytes);
        core::CpuMemoryQuotaLease registryPressure(registryQuota, bytes - registryBytes);
        assert(lifetimePressure.charged() && registryPressure.charged());
        core::CpuMemoryQuotaScope scope(registryQuota);
        auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        for (unsigned i = 0u; i < 10000u; ++i) {
            assert(device->prepareOriginalDeviceLifetime(lifetime, domainQuota).diagnosticIdView()
                == "RHI-ORIGINAL-DEVICE-LIFETIME-ALREADY-PREPARED");
            assert(device->prepareOriginalResourceRegistration(registration, registryQuota)
                       .diagnosticIdView()
                == "RHI-ORIGINAL-REGISTRATION-ALREADY-PREPARED");
            assert(device
                       ->prepareOriginalDeviceNativeResultLoss(
                           {1u, true, 1u, 2u, bytes}, registryQuota)
                       .diagnosticIdView()
                == "RHI-ORIGINAL-RESULT-LOSS-NULL-VALIDATOR-ONLY");
        }
        std::pmr::set_default_resource(previous);
    }
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    assert(state->failures == failures + 30000u);
    assert(
        domainQuota->liveBytes() == lifetimeBytes && registryQuota->liveBytes() == registryBytes);
    device.reset();
    assert(retained.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-ALLOCATION");
    assert(state->destroyed == 1u && !domainQuota->liveBytes() && !registryQuota->liveBytes());

    // Negative-only proxy: no loss callback payload is manufactured by this fixture.
    class LossProbe final : public tests::CapabilityOverrideDevice {
    public:
        explicit LossProbe(GpuDevice& inner) : CapabilityOverrideDevice(inner, nullptr) {}

        bool lost = false;
        mutable unsigned availabilityChecks = 0u;

    private:
        bool backendDeviceLost() const noexcept override
        {
            ++availabilityChecks;
            return lost;
        }
    };

    auto inner = createNullDevice();
    LossProbe beforeLifetime(*inner);
    beforeLifetime.lost = true;
    const auto refused = beforeLifetime.prepareOriginalDeviceLifetime(lifetime, {});
    assert(refused.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-QUOTA");
    assert(beforeLifetime.availabilityChecks == 0u);
    assert(beforeLifetime.prepareOriginalDeviceLifetime(lifetime, domainQuota).diagnosticIdView()
        == "RHI-DEVICE-LOST");
    assert(beforeLifetime.availabilityChecks == 1u);
    LossProbe beforeRegistry(*inner);
    assert(beforeRegistry.prepareOriginalDeviceLifetime(lifetime, domainQuota));
    beforeRegistry.lost = true;
    assert(beforeRegistry.prepareOriginalResourceRegistration(registration, registryQuota)
               .diagnosticIdView()
        == "RHI-DEVICE-LOST");
    assert(!registryQuota->liveBytes());
    auto detachedState = core::makeShared<Observation>();
    auto cleanup = createNullDevice(
        core::makeShared<Observer>(detachedState, DiagnosticOperation::Retirement));
    cleanup->retireOriginalDeviceLifetime();
    const auto unprepared = cleanup->detachOriginalDeviceNativeLoss();
    assert(unprepared.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LOSS-UNPREPARED");
    assert(detachedState->failures == 1u);
    cleanup.reset();
    assert(unprepared.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LOSS-UNPREPARED");
}

void dispatchPreparationResults()
{
    using Output = Result<std::shared_ptr<OriginalComputeDispatchValidation>>;
    static_assert(std::is_same_v<decltype(&GpuDevice::prepareOriginalComputeDispatchValidation),
        Output (GpuDevice::*)(const ComputeDispatchValidationRequest&,
            const ComputeDispatchValidationSessionBudget&,
            ComputeDispatchValidationSessionQuotas)>);
    ComputeDispatchValidationRequest request{
        1u, true, {8u, 8u, 1u}, {1u, 1u, 1u}, {256u, 1u, 1u, 64u, 64u, 1u, 1u}};
    const ComputeDispatchValidationSessionBudget budget{
        1u, true, 1u, 65536u, 256u, 4096u, 8192u, 65536u, 65536u, 65536u, 4096u};
    assert(!ComputeDispatchValidationSessionContract::inspect(request, budget));
    auto state = core::makeShared<Observation>();
    auto device =
        createNullDevice(core::makeShared<Observer>(state, DiagnosticOperation::Preparation));
    const auto generation = device->availability().generation;
    auto failure = device->prepareOriginalComputeDispatchValidation(request, budget, {});
    assert(!failure
        && failure.status().diagnosticIdView() == "RHI-DISPATCH-VALIDATION-VALIDATOR-ONLY");
    assert(state->failures == 1u && state->generation == generation);
    assert(
        failure.status().contextCount() == 1u && failure.status().context()[0].value == generation);
    auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    {
        core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes());
        assert(pressure.charged());
        core::CpuMemoryQuotaScope scope(quota);
        auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        request.prototypeOptIn = false;
        for (unsigned i = 0u; i < 10000u; ++i) {
            const auto rejected =
                device->prepareOriginalComputeDispatchValidation(request, budget, {});
            assert(!rejected
                && rejected.status().diagnosticIdView() == "RHI-DISPATCH-VALIDATION-OPT-IN");
        }
        std::pmr::set_default_resource(previous);
    }
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    assert(state->failures == 10001u);
    device.reset();
    assert(state->destroyed == 1u);
    assert(!failure
        && failure.status().diagnosticIdView() == "RHI-DISPATCH-VALIDATION-VALIDATOR-ONLY");
}

void dispatchAdmissionResults()
{
    using Reservation = Result<std::shared_ptr<const ComputeDispatchValidationReservation>>;
    static_assert(std::is_same_v<decltype(&GpuDevice::reserveOriginalComputeDispatchValidation),
        Reservation (GpuDevice::*)(const ComputeDispatchValidationRequest&,
            const ComputeDispatchValidationSessionBudget&,
            std::shared_ptr<core::CpuMemoryQuota>)>);

    // Negative backend selection only; no native source or completion is fabricated.
    class AdmissionProbe final : public tests::CapabilityOverrideDevice {
    public:
        AdmissionProbe(
            GpuDevice& inner, Backend selected, std::shared_ptr<const DiagnosticSink> sink)
            : CapabilityOverrideDevice(inner, nullptr, std::move(sink)), selected_(selected)
        {}

        Backend backend() const override { return selected_; }

    private:
        const Backend selected_;
    };

    const ComputeDispatchValidationRequest request{
        1u, true, {8u, 8u, 1u}, {1u, 1u, 1u}, {256u, 1u, 1u, 64u, 64u, 1u, 1u}};
    const ComputeDispatchValidationSessionBudget budget{
        1u, true, 1u, 65536u, 256u, 4096u, 8192u, 65536u, 65536u, 65536u, 4096u};

    struct Case {
        Backend backend;
        const char* diagnostic;
    };

    auto inner = createNullDevice();
    for (const auto& entry : {Case{Backend::Null, "RHI-DISPATCH-VALIDATION-VALIDATOR-ONLY"},
             Case{Backend::Vulkan, "RHI-DISPATCH-VALIDATION-QUERIED-LIMITS"},
             Case{Backend::WebGPU, "RHI-DISPATCH-VALIDATION-QUERIED-LIMITS"},
             Case{Backend::Metal, "RHI-ORIGINAL-DEVICE-LOSS-DOMAIN-UNPREPARED"},
             Case{Backend::WebGL, "RHI-DISPATCH-VALIDATION-UNSUPPORTED"}}) {
        auto state = core::makeShared<Observation>();
        auto device = core::makeUnique<AdmissionProbe>(*inner,
            entry.backend,
            core::makeShared<Observer>(state, DiagnosticOperation::Preparation));
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        auto reserved = device->reserveOriginalComputeDispatchValidation(request, budget, {});
        assert(!reserved && reserved.status().diagnosticIdView() == entry.diagnostic);
        auto prepared = device->prepareOriginalComputeDispatchValidation(request, budget, {});
        assert(!prepared && prepared.status().diagnosticIdView() == entry.diagnostic);
        const auto domain = device->issueOriginalComputeDispatchDomain({}, {1u, true, 65536u}, {});
        assert(!domain && domain.status().diagnosticIdView() == "RHI-DISPATCH-PREPARATION-OWNER");
        assert(state->failures == 3u);
        assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
        device.reset();
        assert(state->destroyed == 1u);
        assert(reserved.status().diagnosticIdView() == entry.diagnostic);
        assert(prepared.status().diagnosticIdView() == entry.diagnostic);
    }
}

void contentFactoryResults()
{
    static_assert(std::is_same_v<decltype(&GpuDevice::queryOriginalContentTextureAllocation),
        Result<std::uint64_t> (GpuDevice::*)(const TextureDesc&, std::uint32_t)>);
    static_assert(std::is_same_v<decltype(&GpuDevice::createOriginalContentTexture),
        Result<core::UniquePtr<GpuTexture>> (GpuDevice::*)(const TextureDesc&,
            const OriginalTextureContentCreationBudget&,
            std::shared_ptr<core::CpuMemoryQuota>)>);
    auto state = core::makeShared<Observation>();
    auto device = createNullDevice(core::makeShared<Observer>(state));
    TextureDesc desc;
    desc.extent = {2u, 2u, 1u};
    desc.format = TextureFormat::Rgba8Unorm;
    desc.usage = TextureUsage::RenderAttachment;
    auto quota = core::makeShared<core::CpuMemoryQuota>(65536u);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    auto query = device->queryOriginalContentTextureAllocation(desc, 4u);
    assert(!query
        && query.status().diagnosticIdView()
            == "RHI-CANONICAL-CONTENT-CREATION-NULL-VALIDATOR-ONLY");
    desc.usage = TextureUsage::CopyDst;
    desc.initialState = ResourceState::CopyDst;
    auto creation =
        device->createOriginalContentTexture(desc, {1u, true, 1u, 1u, 16u, 1u, 65536u}, quota);
    assert(!creation
        && creation.status().diagnosticIdView()
            == "RHI-CANONICAL-CONTENT-CREATION-NULL-VALIDATOR-ONLY");
    assert(state->failures == 2u && !quota->liveBytes());
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    device.reset();
    assert(state->destroyed == 1u && query.status().contextCount() == 1u);
    assert(creation.status().diagnosticIdView()
        == "RHI-CANONICAL-CONTENT-CREATION-NULL-VALIDATOR-ONLY");

    // Deliberately broken test executor: zero cannot masquerade as a native size.
    class ZeroRequirement final : public tests::CapabilityOverrideDevice {
    public:
        using CapabilityOverrideDevice::CapabilityOverrideDevice;

        Backend backend() const override { return Backend::Vulkan; }

        bool lost = false;
        unsigned calls = 0u;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        Result<std::uint64_t> queryOriginalContentTextureAllocationPayload(
            const TextureDesc&) override
        {
            ++calls;
            return Result<std::uint64_t>::success(0u);
        }
    };

    auto inner = createNullDevice();
    state = core::makeShared<Observation>();
    ZeroRequirement broken(*inner, nullptr, core::makeShared<Observer>(state));
    desc.usage = TextureUsage::RenderAttachment;
    desc.initialState = ResourceState::Undefined;
    const auto zero = broken.queryOriginalContentTextureAllocation(desc, 4u);
    assert(!zero
        && zero.status().diagnosticIdView()
            == "RHI-CANONICAL-CONTENT-CREATION-NATIVE-PAYLOAD-MISSING");
    assert(state->failures == 1u);
    assert(broken.calls == 1u);
    broken.lost = true;
    const auto lost = broken.queryOriginalContentTextureAllocation(desc, 4u);
    assert(!lost && lost.status().diagnosticIdView() == broken.availability().diagnosticId);
    assert(broken.calls == 1u && state->failures == 2u);
    ZeroRequirement retired(*inner, nullptr);
    retired.retireOriginalDeviceLifetime();
    const auto terminal = retired.queryOriginalContentTextureAllocation(desc, 4u);
    assert(
        !terminal && terminal.status().diagnosticIdView() == retired.availability().diagnosticId);
    assert(!retired.calls);
}

void nativeLossObservationResults()
{
    static_assert(
        std::is_same_v<decltype(std::declval<const GpuDevice&>().observeOriginalDeviceNativeLoss()),
            Result<OriginalDeviceNativeLossObservation>>);
    auto state = core::makeShared<Observation>();
    auto device = createNullDevice(core::makeShared<Observer>(state, DiagnosticOperation::Query));
    const auto generation = device->availability().generation;
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    const auto missing = device->observeOriginalDeviceNativeLoss();
    assert(!missing
        && missing.status().diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LOSS-DOMAIN-UNPREPARED");
    assert(missing.status().contextCount() == 1u
        && missing.status().context()[0].field == DiagnosticContextField::DeviceGeneration
        && missing.status().context()[0].value == generation);
    for (unsigned i = 0u; i < 10000u; ++i) {
        const auto result = device->observeOriginalDeviceNativeLoss();
        assert(
            !result && result.status().diagnosticIdView() == missing.status().diagnosticIdView());
    }
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    auto quota = core::makeShared<core::CpuMemoryQuota>(65536u);
    assert(device->prepareOriginalDeviceLifetime({1u, true, 1u, 2u, 65536u}, quota));
    const auto unarmed = device->observeOriginalDeviceNativeLoss();
    assert(
        !unarmed && unarmed.status().diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LOSS-UNPREPARED");
    device->retireOriginalDeviceLifetime();
    const auto retired = device->observeOriginalDeviceNativeLoss();
    assert(
        !retired && retired.status().diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-RETIRED");
    assert(!state->failures);
    device.reset();
    assert(state->destroyed == 1u && !quota->liveBytes());
    assert(missing.status().diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LOSS-DOMAIN-UNPREPARED"
        && unarmed.status().diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LOSS-UNPREPARED"
        && retired.status().diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-RETIRED");
}

void synchronousPipelineResults()
{
    auto state = core::makeShared<Observation>();
    auto device =
        createNullDevice(core::makeShared<Observer>(state, DiagnosticOperation::PipelineCreation));
    const OriginalSynchronousComputeCreationBudget computeBudget{
        1u, true, 64u, 32u, 65536u, 65536u};
    const OriginalSynchronousGraphicsCreationBudget graphicsBudget{
        1u, true, 64u, 32u, 65536u, 65536u};
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    auto compute =
        device->createOriginalSynchronousComputeCreation({}, {}, {}, computeBudget, {}, {});
    auto graphics =
        device->createOriginalSynchronousGraphicsCreation({}, {}, {}, graphicsBudget, {}, {});
    assert(!compute
        && compute.status().diagnosticIdView() == "RHI-SYNC-COMPUTE-CREATION-NULL-VALIDATOR-ONLY");
    assert(!graphics
        && graphics.status().diagnosticIdView()
            == "RHI-SYNC-GRAPHICS-CREATION-NULL-VALIDATOR-ONLY");
    assert(state->failures == 2u);
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    device.reset();
    assert(state->destroyed == 1u);
    assert(compute.status().contextCount() == 1u && graphics.status().contextCount() == 1u);
    assert(compute.status().diagnosticIdView() == "RHI-SYNC-COMPUTE-CREATION-NULL-VALIDATOR-ONLY");
}

void synchronousPipelineAvailabilityResults()
{
    class RejectingExecutor final : public tests::CapabilityOverrideDevice {
    public:
        using CapabilityOverrideDevice::CapabilityOverrideDevice;
        unsigned calls = 0u;
        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        Result<std::shared_ptr<const OriginalComputePipelineCreation>>
        executeOriginalSynchronousComputeCreation(
            const std::shared_ptr<const OriginalSingleEntryPipelineInput>&,
            const std::shared_ptr<PipelineLayout>&,
            const ComputePipelineDesc&,
            const OriginalSynchronousComputeCreationBudget&,
            const std::shared_ptr<core::CpuMemoryQuota>&,
            const std::shared_ptr<core::CpuMemoryQuota>&) override
        {
            ++calls;
            throw std::bad_alloc();
        }

        Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>
        executeOriginalSynchronousGraphicsCreation(
            const std::shared_ptr<const OriginalGraphicsPipelineInput>&,
            const std::shared_ptr<PipelineLayout>&,
            const RenderPipelineDesc&,
            const OriginalSynchronousGraphicsCreationBudget&,
            const std::shared_ptr<core::CpuMemoryQuota>&,
            const std::shared_ptr<core::CpuMemoryQuota>&) override
        {
            ++calls;
            throw std::bad_alloc();
        }
    };

    auto inner = createNullDevice();
    auto state = core::makeShared<Observation>();
    RejectingExecutor executor(
        *inner, nullptr, core::makeShared<Observer>(state, DiagnosticOperation::PipelineCreation));
    const OriginalSynchronousComputeCreationBudget computeBudget{
        1u, true, 64u, 32u, 65536u, 65536u};
    const OriginalSynchronousGraphicsCreationBudget graphicsBudget{
        1u, true, 64u, 32u, 65536u, 65536u};
    const auto& snapshot = executor.capabilities();
    const auto activeCompute =
        executor.createOriginalSynchronousComputeCreation({}, {}, {}, computeBudget, {}, {});
    const auto activeGraphics =
        executor.createOriginalSynchronousGraphicsCreation({}, {}, {}, graphicsBudget, {}, {});
    assert(!activeCompute
        && activeCompute.status().diagnosticIdView() == "RHI-SYNC-COMPUTE-CREATION-ALLOCATION");
    assert(!activeGraphics
        && activeGraphics.status().diagnosticIdView() == "RHI-SYNC-GRAPHICS-CREATION-ALLOCATION");
    assert(executor.calls == 2u && state->failures == 2u);
    executor.lost = true;
    const auto lostCompute =
        executor.createOriginalSynchronousComputeCreation({}, {}, {}, computeBudget, {}, {});
    const auto lostGraphics =
        executor.createOriginalSynchronousGraphicsCreation({}, {}, {}, graphicsBudget, {}, {});
    assert(!lostCompute && !lostGraphics && executor.calls == 2u && state->failures == 4u);
    assert(lostCompute.status().diagnosticIdView() == executor.availability().diagnosticId
        && lostGraphics.status().diagnosticIdView() == executor.availability().diagnosticId);
    assert(&snapshot == &executor.capabilities());
    auto invalid = computeBudget;
    invalid.prototypeOptIn = false;
    const auto profile =
        executor.createOriginalSynchronousComputeCreation({}, {}, {}, invalid, {}, {});
    assert(!profile && profile.status().diagnosticIdView() == "RHI-SYNC-COMPUTE-CREATION-OPT-IN");
    RejectingExecutor retired(*inner, nullptr);
    retired.retireOriginalDeviceLifetime();
    const auto terminal =
        retired.createOriginalSynchronousGraphicsCreation({}, {}, {}, graphicsBudget, {}, {});
    assert(!terminal && !retired.calls
        && terminal.status().diagnosticIdView() == retired.availability().diagnosticId);
}

void backendFailureContextCustody()
{
    // Failure injection only: no native success or execution authority is issued.
    const auto failure = Status::failure("RHI-TEST-OPERATION-CONTEXT",
        {{DiagnosticContextField::RequestedBytes, 4096u},
            {DiagnosticContextField::AvailableBytes, 1024u},
            {DiagnosticContextField::ResourceIdentity, 37u},
            {DiagnosticContextField::DeviceGeneration, 11u}});
    const auto verify = [&](const Status& status) {
        assert(status.diagnosticIdView() == failure.diagnosticIdView());
        assert(status.contextCount() == failure.contextCount());
        for (std::size_t i = 0u; i < failure.contextCount(); ++i) {
            assert(status.context()[i].field == failure.context()[i].field);
            assert(status.context()[i].value == failure.context()[i].value);
        }
    };

    class ContextSink final : public DiagnosticSink {
    public:
        mutable unsigned calls = 0u;
        mutable Status last = Status::success();

        void observe(const DiagnosticEvent& event) const noexcept override
        {
            assert(event.deviceGeneration);
            last = event.status;
            ++calls;
        }
    };

    class ContextExecutor final : public tests::CapabilityOverrideDevice {
    public:
        ContextExecutor(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink, Status status)
            : CapabilityOverrideDevice(inner, nullptr, std::move(sink)), failure_(status)
        {}

        Backend backend() const override { return Backend::Vulkan; }

        enum class Mode { Failure, Allocation, MissingOwner };
        Mode mode = Mode::Failure;
        unsigned ordinaryCalls = 0u;
        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        Result<core::UniquePtr<GpuBuffer>> executeBufferCreation(const BufferDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuBuffer>>::success({});
            return Result<core::UniquePtr<GpuBuffer>>::failure(failure_);
        }

        Result<core::UniquePtr<GpuBufferView>> executeBufferViewCreation(
            const GpuBuffer&, const BufferViewDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuBufferView>>::success({});
            return Result<core::UniquePtr<GpuBufferView>>::failure(failure_);
        }

        Result<core::UniquePtr<GpuTexture>> executeTextureCreation(const TextureDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuTexture>>::success({});
            return Result<core::UniquePtr<GpuTexture>>::failure(failure_);
        }

        Result<core::UniquePtr<GpuTextureView>> executeTextureViewCreation(
            const GpuTexture&, const TextureViewDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuTextureView>>::success({});
            return Result<core::UniquePtr<GpuTextureView>>::failure(failure_);
        }

        Result<core::UniquePtr<GpuTexture>> executePlacedTextureCreation(
            const TextureDesc&, const GpuMemoryHeap&, std::uint64_t) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuTexture>>::success({});
            return Result<core::UniquePtr<GpuTexture>>::failure(failure_);
        }

        Result<core::UniquePtr<PipelineLayout>> executePipelineLayoutCreation(
            const PipelineLayoutDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<PipelineLayout>>::success({});
            return Result<core::UniquePtr<PipelineLayout>>::failure(failure_);
        }

        Result<core::UniquePtr<RenderPipeline>> executeRenderPipelineCreation(
            const RenderPipelineDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<RenderPipeline>>::success({});
            return Result<core::UniquePtr<RenderPipeline>>::failure(failure_);
        }

        Result<core::UniquePtr<ComputePipeline>> executeComputePipelineCreation(
            const ComputePipelineDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<ComputePipeline>>::success({});
            return Result<core::UniquePtr<ComputePipeline>>::failure(failure_);
        }

        Result<core::UniquePtr<DescriptorArena>> executeDescriptorArenaCreation(
            const DescriptorArenaDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<DescriptorArena>>::success({});
            return Result<core::UniquePtr<DescriptorArena>>::failure(failure_);
        }

        Result<core::UniquePtr<CommandEncoder>> executeCommandEncoderCreation(
            const CommandEncoderDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<CommandEncoder>>::success({});
            return Result<core::UniquePtr<CommandEncoder>>::failure(failure_);
        }

        Result<core::UniquePtr<SecondaryCommandEncoder>> executeSecondaryCommandEncoderCreation(
            const SecondaryCommandEncoderDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<SecondaryCommandEncoder>>::success({});
            return Result<core::UniquePtr<SecondaryCommandEncoder>>::failure(failure_);
        }

        Result<core::UniquePtr<RenderBundleEncoder>> executeRenderBundleEncoderCreation(
            const RenderBundleDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<RenderBundleEncoder>>::success({});
            return Result<core::UniquePtr<RenderBundleEncoder>>::failure(failure_);
        }

        Result<core::UniquePtr<Swapchain>> executeSwapchainCreation(const SwapchainDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<Swapchain>>::success({});
            return Result<core::UniquePtr<Swapchain>>::failure(failure_);
        }

        Result<core::UniquePtr<GpuFence>> executeFenceCreation() override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuFence>>::success({});
            return Result<core::UniquePtr<GpuFence>>::failure(failure_);
        }

        Result<core::UniquePtr<GpuSemaphore>> executeSemaphoreCreation() override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuSemaphore>>::success({});
            return Result<core::UniquePtr<GpuSemaphore>>::failure(failure_);
        }

        Result<core::UniquePtr<GpuTimelineSemaphore>> executeTimelineSemaphoreCreation(
            std::uint64_t) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuTimelineSemaphore>>::success({});
            return Result<core::UniquePtr<GpuTimelineSemaphore>>::failure(failure_);
        }

        Result<core::UniquePtr<GpuSampler>> executeSamplerCreation(const SamplerDesc&) override
        {
            ++ordinaryCalls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::MissingOwner)
                return Result<core::UniquePtr<GpuSampler>>::success({});
            return Result<core::UniquePtr<GpuSampler>>::failure(failure_);
        }

        Status executeBufferWrite(GpuBuffer&, const void*, std::uint64_t, std::uint64_t) override
        {
            return failure_;
        }

        Result<std::uint64_t> queryOriginalContentTextureAllocationPayload(
            const TextureDesc&) override
        {
            return Result<std::uint64_t>::failure(failure_);
        }

        Result<std::shared_ptr<const OriginalComputePipelineCreation>>
        executeOriginalSynchronousComputeCreation(
            const std::shared_ptr<const OriginalSingleEntryPipelineInput>&,
            const std::shared_ptr<PipelineLayout>&,
            const ComputePipelineDesc&,
            const OriginalSynchronousComputeCreationBudget&,
            const std::shared_ptr<core::CpuMemoryQuota>&,
            const std::shared_ptr<core::CpuMemoryQuota>&) override
        {
            return Result<std::shared_ptr<const OriginalComputePipelineCreation>>::failure(
                failure_);
        }

        Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>
        executeOriginalSynchronousGraphicsCreation(
            const std::shared_ptr<const OriginalGraphicsPipelineInput>&,
            const std::shared_ptr<PipelineLayout>&,
            const RenderPipelineDesc&,
            const OriginalSynchronousGraphicsCreationBudget&,
            const std::shared_ptr<core::CpuMemoryQuota>&,
            const std::shared_ptr<core::CpuMemoryQuota>&) override
        {
            return Result<std::shared_ptr<const OriginalGraphicsPipelineCreation>>::failure(
                failure_);
        }

        const Status failure_;
    };

    auto inner = createNullDevice();
    auto buffer = inner
                      ->createBuffer({"ContextCustody",
                          4u,
                          ResourceUsage::CopyDst,
                          MemoryUsage::CpuToGpu,
                          ResourceState::CopyDst})
                      .takeValue();
    assert(buffer);
    auto textureOwner = inner
                            ->createTexture({"ContextParent",
                                {2u, 2u, 1u},
                                TextureFormat::Rgba8Unorm,
                                TextureUsage::Sampled,
                                MemoryUsage::GpuOnly,
                                ResourceState::ShaderRead})
                            .takeValue();
    auto heap = inner->createMemoryHeap(4096u, 256u, MemoryUsage::Transient).takeValue();
    auto sink = core::makeShared<ContextSink>();
    auto retained = Status::success();
    {
        ContextExecutor device(*inner, sink, failure);
        TextureDesc texture;
        texture.extent = {2u, 2u, 1u};
        texture.format = TextureFormat::Rgba8Unorm;
        texture.usage = TextureUsage::RenderAttachment;
        const OriginalSynchronousComputeCreationBudget compute{1u, true, 64u, 32u, 65536u, 65536u};
        const OriginalSynchronousGraphicsCreationBudget graphics{
            1u, true, 64u, 32u, 65536u, 65536u};
        const auto exerciseOn = [&](ContextExecutor& device, auto&& inspect) {
            inspect(device.createBuffer({}));
            inspect(device.createBufferView(*buffer, {}));
            inspect(device.createTexture({}));
            inspect(device.createTextureView(*textureOwner, {}));
            inspect(device.createPlacedTexture({}, *heap, 0u));
            inspect(device.createPipelineLayout({}));
            inspect(device.createRenderPipeline({}));
            inspect(device.createComputePipeline({}));
            inspect(device.createDescriptorArena({}));
            inspect(device.createCommandEncoder({}));
            inspect(device.createSecondaryCommandEncoder({}));
            inspect(device.createRenderBundleEncoder({}));
            inspect(device.createSwapchain({}));
            inspect(device.createFence());
            inspect(device.createSemaphore());
            inspect(device.createTimelineSemaphore());
            inspect(device.createSampler({}));
        };
        const auto exerciseOrdinary = [&](auto&& inspect) {
            exerciseOn(device, inspect);
        };
        ContextExecutor retired(*inner, nullptr, failure);
        retired.retireOriginalDeviceLifetime();
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0u; i < 1000u; ++i) {
            verify(device.createOriginalSynchronousComputeCreation({}, {}, {}, compute, {}, {})
                    .status());
            verify(device.createOriginalSynchronousGraphicsCreation({}, {}, {}, graphics, {}, {})
                    .status());
            verify(device.queryOriginalContentTextureAllocation(texture, 4u).status());
            exerciseOrdinary([&](auto result) {
                verify(result.status());
            });
            retained = device.writeBuffer(*buffer, nullptr, 0u);
            verify(retained);
            verify(sink->last);
        }
        assert(sink->calls == 21000u && device.ordinaryCalls == 17000u);
        device.mode = ContextExecutor::Mode::Allocation;
        exerciseOrdinary([&](auto result) {
            assert(!result);
            const auto id = result.status().diagnosticIdView();
            assert(id == "RHI-ORIGINAL-REGISTRATION-ALLOCATION"
                || id == "RHI-OBJECT-CREATION-CPU-ALLOCATION");
            assert(result.status().contextCount() == 1u);
        });
        assert(sink->calls == 21017u && device.ordinaryCalls == 17017u);
        assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
        // Fatal invariant exceptions are cold policy, separate from recoverable Results.
        device.mode = ContextExecutor::Mode::MissingOwner;
        {
            const auto missing = device.createBuffer({});
            assert(!missing
                && missing.status().diagnosticIdView()
                    == "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        }
        {
            const auto missing = device.createBufferView(*buffer, {});
            assert(!missing
                && missing.status().diagnosticIdView()
                    == "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        }
        {
            const auto missing = device.createTexture({});
            assert(!missing
                && missing.status().diagnosticIdView()
                    == "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        }
        {
            const auto missing = device.createTextureView(*textureOwner, {});
            assert(!missing
                && missing.status().diagnosticIdView()
                    == "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        }
        {
            const auto missing = device.createPlacedTexture({}, *heap, 0u);
            assert(!missing
                && missing.status().diagnosticIdView()
                    == "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createPipelineLayout({});
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createRenderPipeline({});
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createComputePipeline({});
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createDescriptorArena({});
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createCommandEncoder({});
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createSecondaryCommandEncoder({});
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createRenderBundleEncoder({});
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createSwapchain({});
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createFence();
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createSemaphore();
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            bool rejected = false;
            try {
                auto missing = device.createTimelineSemaphore();
                (void)missing;
            } catch (const core::DiagnosticError& error) {
                rejected =
                    std::string_view(error.what()) == "RHI-OBJECT-CREATION-SUCCESS-OWNER-REQUIRED";
            }
            assert(rejected);
        }
        {
            const auto missing = device.createSampler({});
            assert(!missing
                && missing.status().diagnosticIdView()
                    == "RHI-ORIGINAL-REGISTRATION-CANDIDATE-MISSING");
        }
        assert(sink->calls == 21023u && device.ordinaryCalls == 17034u);
        const auto terminalAllocations = core::defaultCpuAllocator().stats().allocationCount;
        device.lost = true;
        exerciseOrdinary([&](auto result) {
            assert(!result && result.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        });
        device.lost = false;
        exerciseOrdinary([&](auto result) {
            assert(!result && result.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        });
        assert(sink->calls == 21057u && device.ordinaryCalls == 17034u);
        exerciseOn(retired, [&](auto result) {
            assert(!result && result.status().diagnosticIdView() == "RHI-DEVICE-RETIRED");
            assert(result.status().contextCount() == 1u
                && result.status().context()[0].value == retired.availability().generation);
        });
        assert(!retired.ordinaryCalls);
        // The failure is still owned after subsequent operations and terminal loss.
        verify(retained);
        assert(terminalAllocations == core::defaultCpuAllocator().stats().allocationCount);
    }
    verify(retained);
    assert(sink->last.diagnosticIdView() == "RHI-DEVICE-LOST");
}

void placementQueryResults()
{
    class QueryExecutor final : public tests::CapabilityOverrideDevice {
    public:
        explicit QueryExecutor(GpuDevice& inner, std::shared_ptr<const DiagnosticSink> sink = {})
            : CapabilityOverrideDevice(inner, nullptr, std::move(sink))
        {}

        enum class Mode { Failure, Allocation, Invalid, Success, LossDuringSuccess };
        Mode mode = Mode::Failure;
        unsigned calls = 0u;
        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        Result<TexturePlacementRequirements> executeTexturePlacementQuery(
            const TextureDesc&) override
        {
            ++calls;
            if (mode == Mode::Allocation)
                throw std::bad_alloc();
            if (mode == Mode::Failure) {
                const char id[] = "RHI-TEST-PLACEMENT-REFUSED";
                return Result<TexturePlacementRequirements>::failure(Status::failure(id,
                    {{DiagnosticContextField::RequestedBytes, 8192u},
                        {DiagnosticContextField::AvailableBytes, 4096u}}));
            }
            if (mode == Mode::Invalid)
                return Result<TexturePlacementRequirements>::success({});
            lost = mode == Mode::LossDuringSuccess;
            return Result<TexturePlacementRequirements>::success({8192u, 256u});
        }
    };

    auto inner = createNullDevice();
    auto state = core::makeShared<Observation>();
    QueryExecutor device(*inner, core::makeShared<Observer>(state, DiagnosticOperation::Query));
    QueryExecutor retired(*inner);
    retired.retireOriginalDeviceLifetime();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    const auto retained = device.queryTexturePlacementRequirements({});
    for (unsigned i = 0; i < 1000u; ++i) {
        const auto result = device.queryTexturePlacementRequirements({});
        assert(!result && result.status().diagnosticIdView() == "RHI-TEST-PLACEMENT-REFUSED");
        assert(result.status().contextCount() == 2u && result.status().context()[0].value == 8192u
            && result.status().context()[1].value == 4096u);
    }
    device.mode = QueryExecutor::Mode::Allocation;
    const auto allocation = device.queryTexturePlacementRequirements({});
    assert(!allocation
        && allocation.status().diagnosticIdView() == "RHI-TEXTURE-PLACEMENT-QUERY-CPU-ALLOCATION");
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    device.mode = QueryExecutor::Mode::Invalid;
    bool fatal = false;
    try {
        auto result = device.queryTexturePlacementRequirements({});
        (void)result;
    } catch (const core::DiagnosticError& error) {
        fatal =
            std::string_view(error.what()) == "RHI-TEXTURE-PLACEMENT-QUERY-SUCCESS-REQUIREMENTS";
    }
    assert(fatal && state->failures == 1002u);
    const auto terminalAllocations = core::defaultCpuAllocator().stats().allocationCount;
    device.mode = QueryExecutor::Mode::Success;
    auto valid = device.queryTexturePlacementRequirements({});
    assert(valid && valid.value().sizeBytes == 8192u && valid.value().alignmentBytes == 256u);
    device.mode = QueryExecutor::Mode::LossDuringSuccess;
    const auto loss = device.queryTexturePlacementRequirements({});
    assert(!loss && loss.status().diagnosticIdView() == "RHI-DEVICE-LOST");
    const auto backendCalls = device.calls;
    device.lost = false;
    assert(!device.queryTexturePlacementRequirements({}) && device.calls == backendCalls);
    const auto terminal = retired.queryTexturePlacementRequirements({});
    assert(!terminal && terminal.status().diagnosticIdView() == "RHI-DEVICE-RETIRED"
        && !retired.calls);
    assert(!retained && retained.status().diagnosticIdView() == "RHI-TEST-PLACEMENT-REFUSED"
        && retained.status().contextCount() == 2u);
    assert(terminalAllocations == core::defaultCpuAllocator().stats().allocationCount);
}

void ordinaryPublicationLoss()
{
    // Validator-only candidate: its destruction proves failed publication
    // releases custody; it makes no native query or completion claim.
    class PublicationQuery final : public QueryPool {
    public:
        explicit PublicationQuery(unsigned& destroyed) : destroyed_(destroyed) {}

        ~PublicationQuery() override { ++destroyed_; }

        std::uint32_t count() const override { return 2u; }

        QueryType type() const override { return QueryType::Timestamp; }

    private:
        unsigned& destroyed_;
    };

    class PublicationExecutor final : public tests::CapabilityOverrideDevice {
    public:
        explicit PublicationExecutor(GpuDevice& inner)
            : CapabilityOverrideDevice(inner, nullptr), inner_(inner)
        {}

        bool lost = false;
        unsigned calls = 0u;
        unsigned destroyedQueries = 0u;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        Result<core::UniquePtr<QueryPool>> executeQueryPoolCreation(const QueryPoolDesc&) override
        {
            ++calls;
            auto candidate = core::makeUnique<PublicationQuery>(destroyedQueries);
            lost = true;
            return Result<core::UniquePtr<QueryPool>>::success(std::move(candidate));
        }

        Result<core::UniquePtr<GpuBuffer>> executeBufferCreation(const BufferDesc& desc) override
        {
            ++calls;
            auto candidate = inner_.createBuffer(desc);
            assert(candidate);
            lost = true;
            return candidate;
        }

        Result<core::UniquePtr<PipelineLayout>> executePipelineLayoutCreation(
            const PipelineLayoutDesc& desc) override
        {
            ++calls;
            auto candidate = inner_.createPipelineLayout(desc);
            assert(candidate);
            lost = true;
            return candidate;
        }

        GpuDevice& inner_;
    };

    auto inner = createNullDevice();
    const auto baseline = inner->memoryStats().allocatedBytes;
    PublicationExecutor resource(*inner), object(*inner), query(*inner);
    const auto rejectedResource = resource.createBuffer({"PublicationLoss",
        4u,
        ResourceUsage::CopyDst,
        MemoryUsage::CpuToGpu,
        ResourceState::CopyDst});
    assert(!rejectedResource && rejectedResource.status().diagnosticIdView() == "RHI-DEVICE-LOST");
    assert(inner->memoryStats().allocatedBytes == baseline);
    const auto rejectedObject = object.createPipelineLayout({});
    assert(!rejectedObject && rejectedObject.status().diagnosticIdView() == "RHI-DEVICE-LOST");
    const auto rejectedQuery = query.createQueryPool({});
    assert(!rejectedQuery && rejectedQuery.status().diagnosticIdView() == "RHI-DEVICE-LOST");
    assert(query.destroyedQueries == 1u);
    resource.lost = object.lost = query.lost = false;
    assert(!resource.createBuffer({}) && !object.createPipelineLayout({})
        && !query.createQueryPool({}));
    assert(resource.calls == 1u && object.calls == 1u && query.calls == 1u
        && query.destroyedQueries == 1u);
}

template <class T, class = void> struct HasPublicDispatchReservationExecutor : std::false_type {};

template <class T>
struct HasPublicDispatchReservationExecutor<T,
    std::void_t<decltype(std::declval<T&>().reserveOriginalComputeDispatchValidationImpl(
        std::declval<const ComputeDispatchValidationRequest&>(),
        std::declval<const ComputeDispatchValidationSessionBudget&>(),
        std::declval<std::shared_ptr<core::CpuMemoryQuota>>()))>> : std::true_type {};

static_assert(!HasPublicDispatchReservationExecutor<GpuDevice>::value);
} // namespace

int main()
{
    nativeLossObservationResults();
    contentFactoryResults();
    synchronousPipelineResults();
    synchronousPipelineAvailabilityResults();
    backendFailureContextCustody();
    placementQueryResults();
    ordinaryPublicationLoss();
    callbackLeaseCustody();
    recordingPublicationObservation();
    recordingAllocationObservation();
    factoryObservation();
    heapFactoryObservation();
    heapBackendFailures();
    heapPublicationFailureCustody();
    descriptorPublicationResults();
    layoutPublicationResults();
    registeredPipelinePublicationResults();
    queryCandidateFailureCustody();
    queryFactoryObservation();
    ordinarySamplerFactoryObservation();
    ordinaryQueryFactoryObservation();
    unavailableQueryResetStatus();
    queryObservationResults();
    poolReuseAdmissionResults();
    bufferWriteResults();
    devicePreparationResults();
    dispatchPreparationResults();
    dispatchAdmissionResults();
}
