#include "rhi/backends/webgpu/webgpu_backend_objects.h"
#include "rhi/backends/webgpu/webgpu_native_cold_texture.h"
#include "rhi/backends/webgpu/webgpu_native_completion_receipt.h"
#include "rhi/backends/webgpu/webgpu_native_payloads.h"
#include "rhi/backends/webgpu/webgpu_query_pool.h"
#include "rhi/frontend/resource/resource_device_validation.h"
#include "rhi/frontend/transfer/cold_texture_initialization.h"
#include "tests/fixtures/cpu_quota_factory_fixture.h"
#include "tests/fixtures/pool_reuse_result_fixture.h"
#include "tests/fixtures/pool_reuse_state_fixture.h"
#include "tests/fixtures/webgpu_original_device_fixture.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <exception>
#include <string_view>

using namespace arp;

namespace {
struct Diagnostics final {
    std::atomic<unsigned> failures{0}, losses{0}, destroyed{0}, preparationFailures{0},
        cleanupFailures{0};
    std::atomic<std::uint64_t> generation{0};
};

class BrowserObserver final : public rhi::DiagnosticSink {
public:
    explicit BrowserObserver(std::shared_ptr<Diagnostics> state) : state_(std::move(state)) {}

    ~BrowserObserver() override { ++state_->destroyed; }

    void observe(const rhi::DiagnosticEvent& event) const noexcept override
    {
        assert(!event.status.ok());
        state_->generation = event.deviceGeneration;
        if (event.operation == rhi::DiagnosticOperation::Retirement) {
            if (event.status.diagnosticIdView() == "RHI-DEVICE-LOST")
                ++state_->losses;
            else {
                assert(event.status.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LOSS-RETIRED");
                ++state_->cleanupFailures;
            }
        } else if (event.operation == rhi::DiagnosticOperation::Preparation) {
            ++state_->preparationFailures;
        } else {
            assert(event.operation == rhi::DiagnosticOperation::ResourceCreation
                || event.operation == rhi::DiagnosticOperation::Transfer);
            ++state_->failures;
        }
    }

private:
    const std::shared_ptr<Diagnostics> state_;
};

void verifyOrdinaryQueryCreation(rhi::GpuDevice& device, const Diagnostics& diagnostics)
{
    using namespace rhi;
    QueryPoolDesc desc{"Browser.Query", QueryType::Timestamp, 2u};
    const auto notifications = diagnostics.failures.load();
    // Missing-payload validator only, even when running inside a real browser.
    // This proves explicit refusal/report ownership, never native query support.
    rhi_webgpu::WebGpuRhiQueryPool missing({}, desc);
    const auto observationAllocations = core::defaultCpuAllocator().stats().allocationCount;
    auto retainedObservation = Status::success();
    for (unsigned attempt = 0; attempt < 10000u; ++attempt) {
        const auto observation = missing.executionStatus();
        assert(!observation);
        retainedObservation = observation.status();
        assert(std::string_view(retainedObservation.diagnosticId())
            == "RHI-WEBGPU-QUERY-POOL-PAYLOAD-MISSING");
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == observationAllocations);
    assert(diagnostics.failures == notifications);
    std::puts("QueryObservationResult/1 browser: missing-payload validator refusal hot0");
    auto initial = device.createQueryPool(desc);
    if (!device.capabilities().features.timestampQueries) {
        assert(!initial
            && std::string_view(initial.status().diagnosticId())
                == "RHI-WEBGPU-TIMESTAMP-QUERY-UNAVAILABLE");
        assert(diagnostics.failures == notifications + 1u);
        std::puts("QueryCreationResult/1 browser: explicit timestamp refusal");
        return;
    }
    assert(initial && diagnostics.failures == notifications);
    auto owner = std::move(initial).takeValue();
    const auto* native = rhi_webgpu::asWebGpuRhiQueryPool(*owner);
    assert(native && native->nativeQuerySet() && owner->count() == 2u);
    {
        const auto observation = owner->executionStatus();
        assert(observation && observation.value().state == QueryExecutionState::NotRecorded);
    }
    {
        auto quota = core::makeShared<core::CpuMemoryQuota>(0u);
        core::CpuMemoryQuotaScope scope(quota);
        const auto observation = owner->executionStatus();
        assert(!observation
            && std::string_view(observation.status().diagnosticId())
                == "RHI-QUERY-OBSERVATION-CPU-ALLOCATION");
    }
    {
        const auto observation = owner->executionStatus();
        assert(observation && observation.value().state == QueryExecutionState::NotRecorded);
    }
    owner.reset();
    EM_ASM({
        // clang-format off
        const device = Module.preinitializedWebGPUDevice;
        Module.queryCreationCalls = 0;
        Module.queryOriginalCreate = device.createQuerySet;
        device.createQuerySet = function(desc) {
            ++Module.queryCreationCalls;
            return Module.queryOriginalCreate.call(this, desc);
        };
        // clang-format on
    });
    auto quota = core::makeShared<core::CpuMemoryQuota>(64u * 1024u);
    const auto factory = [&] {
        core::CpuMemoryQuotaScope scope(quota);
        return device.createQueryPool(desc);
    };
    const auto required = test::CpuQuotaFactoryFixture(quota).measureRetained(factory);
    {
        core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - required);
        auto exact = factory();
        assert(exact && diagnostics.failures == notifications);
    }
    assert(!quota->liveBytes());
    const auto nativeCreationCount = [] {
        return EM_ASM_INT({
            // clang-format off
            return Module.queryCreationCalls;
            // clang-format on
        });
    };
    const auto nativeCalls = nativeCreationCount();
    for (const auto available : {required - 1u, std::uint64_t{0u}}) {
        core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - available);
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        auto failed = factory();
        assert(!failed
            && std::string_view(failed.status().diagnosticId()) == "RHI-QUERY-POOL-CPU-ALLOCATION");
        assert(nativeCreationCount() == nativeCalls);
        if (available == 0u)
            assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    }
    assert(!quota->liveBytes() && diagnostics.failures == notifications + 2u);
    EM_ASM({
        // clang-format off
        Module.preinitializedWebGPUDevice.createQuerySet = Module.queryOriginalCreate;
        // clang-format on
    });
    std::printf(
        "QueryCreationResult/1 browser: native owner, exact budget %llu, short/zero CPU before native passed\n",
        static_cast<unsigned long long>(required));
}
} // namespace

// Native readback fixture only. Its extra CopySrc usage is not accepted by the
// public factory and grants no original-command recording authority.
EM_ASYNC_JS(int, readColdPixels, (uintptr_t texturePtr, uint32_t layer, uint32_t red), {
    // clang-format off
    const device = Module.preinitializedWebGPUDevice;
    const texture = WebGPU.getJsObject(texturePtr);
    const output = device.createBuffer({size:512, usage:GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
    try {
        const encoder = device.createCommandEncoder();
        encoder.copyTextureToBuffer({texture,origin:[0,0,layer]}, {buffer:output, bytesPerRow:256, rowsPerImage:2}, [2,2,1]);
        device.queue.submit([encoder.finish()]);
        await output.mapAsync(GPUMapMode.READ);
        const bytes = new Uint8Array(output.getMappedRange());
        const actual = Array.from(bytes.slice(0,8)).concat(Array.from(bytes.slice(256,264)));
        const expected = [red,0,0,255,0,255,0,255,0,0,255,255,128,64,32,255];
        out('Cold texture native pixels: '+JSON.stringify(actual));
        return actual.every((v,i) => v===expected[i]) ? 1 : 0;
    } finally {output.unmap();output.destroy();}
    // clang-format on
});

// Native test readback observes actual queue writes; it is not an RHI
// completion credential and adds no production execution path.
EM_ASYNC_JS(int, readWrittenWords, (uintptr_t bufferPtr), {
    // clang-format off
    const device = Module.preinitializedWebGPUDevice;
    const source = WebGPU.getJsObject(bufferPtr);
    const output = device.createBuffer({size:16, usage:GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
    try {
        const encoder = device.createCommandEncoder();
        encoder.copyBufferToBuffer(source,0,output,0,16);
        device.queue.submit([encoder.finish()]);
        await output.mapAsync(GPUMapMode.READ);
        const actual = Array.from(new Uint32Array(output.getMappedRange()));
        out('Ordinary buffer native words: '+JSON.stringify(actual));
        return actual.every((v,i) => v===i+1) ? 1 : 0;
    } finally {output.unmap();output.destroy();}
    // clang-format on
});

void verifyOrdinaryBufferWrite(
    rhi::GpuDevice& device, rhi::GpuDevice& foreign, const Diagnostics& diagnostics)
{
    using namespace rhi;
    const BufferDesc desc{"Browser.BufferWrite",
        16u,
        ResourceUsage::CopySrc | ResourceUsage::CopyDst,
        MemoryUsage::CpuToGpu,
        ResourceState::CopySrc};
    auto buffer = device.createBuffer(desc).takeValue();
    auto peer = foreign.createBuffer(desc).takeValue();
    auto noCopyDst = desc;
    noCopyDst.usage = ResourceUsage::CopySrc;
    auto unsupported = device.createBuffer(noCopyDst).takeValue();
    assert(buffer && peer && unsupported);
    const std::array<unsigned, 4u> words{1u, 2u, 3u, 4u};
    assert(device.writeBuffer(*buffer, words.data(), sizeof(words)));
    auto retained = device.writeBuffer(*peer, words.data(), sizeof(words));
    tests::PoolReuseResultFixture::CopiedBuffer copied(*buffer);
    assert(copied.id() == buffer->id());
    assert(device.writeBuffer(copied, words.data(), sizeof(words)).diagnosticIdView()
        == "RHI-WEBGPU-BUFFER-WRITE-DEVICE-MISMATCH");
    assert(!retained && retained.diagnosticIdView() == "RHI-WEBGPU-BUFFER-WRITE-DEVICE-MISMATCH");
    assert(device.writeBuffer(*buffer, words.data(), sizeof(words), UINT64_MAX).diagnosticIdView()
        == "WebGPU RHI buffer write desc is invalid");
    assert(device.writeBuffer(*buffer, words.data(), 3u).diagnosticIdView()
        == "WebGPU RHI buffer write offset and size must be 4-byte aligned");
    assert(device.writeBuffer(*unsupported, words.data(), sizeof(words)).diagnosticIdView()
        == "WebGPU RHI buffer write requires CopyDst usage");
    const auto native = rhi_webgpu::webGpuNativePayloadFor(*buffer);
    assert(native && readWrittenWords(reinterpret_cast<std::uintptr_t>(native->buffer)));
    buffer->sealHostWrites();
    auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
    core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes());
    assert(pressure.charged());
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    const auto failures = diagnostics.failures.load();
    {
        core::CpuMemoryQuotaScope scope(quota);
        for (unsigned i = 0u; i < 10000u; ++i)
            assert(device.writeBuffer(*buffer, words.data(), sizeof(words)).diagnosticIdView()
                == "RHI-BUFFER-HOST-WRITES-SEALED");
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(diagnostics.failures == failures + 10000u);
    buffer.reset();
    peer.reset();
    assert(retained.diagnosticIdView() == "RHI-WEBGPU-BUFFER-WRITE-DEVICE-MISMATCH");
    std::puts(
        "OrdinaryBufferWriteResult/1 browser: native words, foreign, range, alignment, usage, seal hot0");
}

EM_ASYNC_JS(int, replaceNativeDevice, (), {
    // clang-format off
    Module.coldSavedDevice = Module.preinitializedWebGPUDevice;
    const adapter = await navigator.gpu.requestAdapter();
    if (!adapter) throw new Error('replacement fixture adapter unavailable');
    Module.coldReplacementDevice = await adapter.requestDevice();
    Module.preinitializedWebGPUDevice = Module.coldReplacementDevice;
    return Module.coldReplacementDevice !== Module.coldSavedDevice;
    // clang-format on
});

int runColdTextureBrowser()
{
    using Factory = rhi::ColdTextureInitializationFactory;
    using Receipt = rhi_webgpu::WebGpuNativeCompletionReceipt;
    auto diagnostics = core::makeShared<Diagnostics>();
    auto observer = core::makeShared<BrowserObserver>(diagnostics);
    std::weak_ptr<const rhi::DiagnosticSink> weakObserver = observer;
    auto deviceDesc = test::WebGpuOriginalDeviceFixture::describe(
        "ColdTextureBrowser", 16 * 1024 * 1024, 4096, 1024 * 1024);
    // This fixture explicitly opts in only when bootstrap actually enabled
    // timestamp-query on its real device. The restricted URL omits enablement.
    deviceDesc.runtimeProfile.optionalFeatures.timestampQuery =
        rhi_webgpu::webGpuNativeTimestampQuerySupported();
    auto queryContract =
        rhi::semantics::buildWebGpuRuntimeCapabilityContract(deviceDesc.runtimeProfile);
    assert(queryContract.success);
    deviceDesc.capabilityContract = std::move(queryContract.contract);
    deviceDesc.diagnosticSink = observer;
    auto device = rhi_webgpu::createWebGpuRhiDevice(deviceDesc).takeValue();
    deviceDesc.diagnosticSink.reset();
    observer.reset();
    assert(!weakObserver.expired());
    assert(device);
    const auto heapAllocations = core::defaultCpuAllocator().stats().allocationCount;
    auto unavailableHeap = device->createMemoryHeap(1024, 256, rhi::MemoryUsage::Transient);
    assert(!unavailableHeap
        && std::string_view(unavailableHeap.status().diagnosticId())
            == "RHI-WEBGPU-HEAP-PLACEMENT-UNAVAILABLE");
    assert(!device->capabilities().features.transientAliasing && diagnostics->failures == 1);
    assert(core::defaultCpuAllocator().stats().allocationCount == heapAllocations);
    verifyOrdinaryQueryCreation(*device, *diagnostics);
    {
        auto foreignDesc = deviceDesc;
        foreignDesc.diagnosticSink.reset();
        auto foreign = rhi_webgpu::createWebGpuRhiDevice(foreignDesc).takeValue();
        assert(foreign);
        verifyOrdinaryBufferWrite(*device, *foreign, *diagnostics);
        tests::PoolReuseResultFixture::verify(*device, *foreign);
        tests::PoolReuseStateFixture::verify(
            *device,
            [](rhi::GpuBuffer& buffer,
                rhi::ResourceState before,
                rhi::ResourceState after,
                core::MutationJournal* journal) {
                return rhi_webgpu::transitionWebGpuRhiBuffer(
                    buffer, {buffer.id(), {}, before, after}, journal);
            },
            [](rhi::GpuTexture& texture,
                const rhi::TextureSubresourceRange& range,
                rhi::ResourceState before,
                rhi::ResourceState after,
                core::MutationJournal* journal) {
                return rhi_webgpu::transitionWebGpuRhiTexture(
                    texture, {texture.id(), range, before, after}, journal);
            });
        std::puts("PoolReuseResult/1 browser: native ownership and copied-ID refusal hot0");
        std::puts(
            "PoolReuseStateAdmission/1 browser: pending Undefined and nonuniform refusal hot0");
    }
    rhi::TextureDesc desc{"ColdTextureBrowser",
        {2, 2, 1},
        rhi::TextureFormat::Rgba8Unorm,
        rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined};
    std::array<std::uint8_t, 512> bytes{};
    const std::array<std::uint8_t, 8> first{255, 0, 0, 255, 0, 255, 0, 255};
    const std::array<std::uint8_t, 8> second{0, 0, 255, 255, 128, 64, 32, 255};
    std::copy(first.begin(), first.end(), bytes.begin());
    std::copy(second.begin(), second.end(), bytes.begin() + 256);
    rhi::ColdTextureInitialization input{1, 256, bytes.size(), bytes};
    // A genuine browser device replacement permanently invalidates only the
    // observed facade. Restoring the source cannot revive its generation.
    {
        auto replaced = rhi_webgpu::createWebGpuRhiDevice(
            test::WebGpuOriginalDeviceFixture::describe(
                "ReplacedColdTextureBrowser", 16 * 1024 * 1024, 4096, 1024 * 1024))
                            .takeValue();
        assert(replaced && replaced->availability().active());
        const auto* oldSnapshot = &replaced->capabilities();
        const auto oldGeneration = replaced->availability().generation;
        assert(replaceNativeDevice());
        assert(replaced->availability().state == rhi::DeviceAvailabilityState::Lost);
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        auto rejected = Factory::create(*replaced, desc, input);
        assert(
            !rejected && std::string_view(rejected.status().diagnosticId()) == "RHI-DEVICE-LOST");
        assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
        assert(&replaced->capabilities() == oldSnapshot);
        assert(replaced->availability().generation == oldGeneration);
        EM_ASM({
            // clang-format off
            Module.preinitializedWebGPUDevice = Module.coldSavedDevice;
            Module.coldReplacementDevice.destroy();
            delete Module.coldReplacementDevice;
            delete Module.coldSavedDevice;
            // clang-format on
        });
        assert(replaced->availability().state == rhi::DeviceAvailabilityState::Lost);
        assert(device->availability().active());
        assert(device->availability().generation != oldGeneration);
    }
    EM_ASM({
        // clang-format off
        const promise = Module.preinitializedWebGPUDevice.lost;
        const originalThen = promise.then;
        Module.coldLossListenerCount = 0;
        promise.then = function(...args) {
            ++Module.coldLossListenerCount;
            return originalThen.apply(this,args);
        };
        // clang-format on
    });
    auto initialized = Factory::create(*device, desc, input);
    if (!initialized)
        std::fprintf(stderr, "%s\n", initialized.status().diagnosticId());
    assert(initialized);
    auto texture = std::move(initialized).takeValue();
    assert(texture && texture->state() == rhi::ResourceState::ShaderRead);
    // Cold initialization publishes sampled content; it does not authorize
    // ordinary command-recorded updates to that content.
    {
        auto encoder =
            device->createCommandEncoder({"ColdTexture.OrdinaryUpdateRefused"}).takeValue();
        const auto rejected = encoder->transition(
            *texture, {}, rhi::ResourceState::ShaderRead, rhi::ResourceState::CopyDst);
        assert(!rejected.ok()
            && rejected.status().diagnosticIdView()
                == "RHI-WEBGPU-COMMAND-RECORDING-USAGE-UNPROVEN");
        assert(texture->state() == rhi::ResourceState::ShaderRead);
    }
    const auto* snapshot = &device->capabilities();
    const auto generation = device->availability().generation;
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 10000; ++i) {
        assert(&device->capabilities() == snapshot);
        assert(device->availability().active());
    }
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    const auto nativeDevice = emscripten_webgpu_get_device();
    assert(nativeDevice);
    // Only the readback fixture supplies an existing CopySrc payload. It still
    // executes the production transaction; no extra native upload path exists.
    const auto initializeReadback = [](rhi_webgpu::WebGpuNativeTexturePayload& payload,
                                        const rhi::ColdTextureInitialization& source) {
        return rhi_webgpu::createAndInitializeWebGpuColdTexture(
            source,
            &payload,
            +[](void* context,
                 rhi_webgpu::WebGpuNativeTexturePayload*& original) noexcept -> const char* {
                original = static_cast<rhi_webgpu::WebGpuNativeTexturePayload*>(context);
                return nullptr;
            });
    };
    {
        rhi_webgpu::WebGpuNativeTexturePayload payload{desc};
        auto native = WGPU_TEXTURE_DESCRIPTOR_INIT;
        native.dimension = WGPUTextureDimension_2D;
        native.size = {2, 2, 1};
        native.format = WGPUTextureFormat_RGBA8Unorm;
        native.usage =
            WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc | WGPUTextureUsage_TextureBinding;
        native.mipLevelCount = native.sampleCount = 1;
        payload.texture = wgpuDeviceCreateTexture(nativeDevice, &native);
        payload.ownerDevice = nativeDevice;
        payload.extent = desc.extent;
        assert(!initializeReadback(payload, input));
        assert(readColdPixels(reinterpret_cast<std::uintptr_t>(payload.texture), 0, 255));
    }
    {
        auto arrayDesc = desc;
        arrayDesc.format = rhi::TextureFormat::Rgba8UnormSrgb;
        arrayDesc.arrayLayerCount = 2;
        std::array<std::uint8_t, 1024> layers{};
        std::copy(bytes.begin(), bytes.end(), layers.begin());
        std::copy(bytes.begin(), bytes.end(), layers.begin() + 512);
        layers[0] = 17;
        layers[512] = 33;
        rhi::ColdTextureInitialization arrayInput{2, 256, layers.size(), layers};
        auto arrayResult = Factory::create(*device, arrayDesc, arrayInput);
        assert(arrayResult);
        auto arrayTexture = std::move(arrayResult).takeValue();
        assert(arrayTexture && arrayTexture->state() == rhi::ResourceState::ShaderRead);
        rhi_webgpu::WebGpuNativeTexturePayload payload{arrayDesc};
        auto native = WGPU_TEXTURE_DESCRIPTOR_INIT;
        native.dimension = WGPUTextureDimension_2D;
        native.size = {2, 2, 2};
        native.format = WGPUTextureFormat_RGBA8UnormSrgb;
        native.usage =
            WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc | WGPUTextureUsage_TextureBinding;
        native.mipLevelCount = native.sampleCount = 1;
        payload.texture = wgpuDeviceCreateTexture(nativeDevice, &native);
        payload.ownerDevice = nativeDevice;
        payload.extent = arrayDesc.extent;
        payload.arrayLayerCount = 2;
        assert(!initializeReadback(payload, arrayInput));
        assert(readColdPixels(reinterpret_cast<std::uintptr_t>(payload.texture), 0, 17));
        assert(readColdPixels(reinterpret_cast<std::uintptr_t>(payload.texture), 1, 33));
        std::puts("Cold texture v2 sRGB and distinct array-layer pixels passed");
    }
    // A competing operation cannot issue work while a genuine transaction owns
    // the shared native scope stack, and refusal does not poison a later retry.
    EM_ASM({
        // clang-format off
        const device = Module.preinitializedWebGPUDevice;
        Module.coldOriginalCreate = device.createTexture;
        Module.coldCreationCount = 0;
        device.createTexture = function(desc) {
            ++Module.coldCreationCount;
            return Module.coldOriginalCreate.call(this,desc);
        };
        // clang-format on
    });
    assert(Receipt::claimScopeTransaction(nativeDevice, &input));
    auto refused = Factory::create(*device, desc, input);
    assert(!refused
        && std::string_view(refused.status().diagnosticId()) == "RHI-COLD-TEXTURE-SCOPE-BUSY");
    assert(EM_ASM_INT({
        // clang-format off
 return Module.coldCreationCount;
        // clang-format on
    }) == 0);
    assert(Receipt::releaseScopeTransaction(nativeDevice, &input));
    EM_ASM({
        // clang-format off
 Module.preinitializedWebGPUDevice.createTexture = Module.coldOriginalCreate;
        // clang-format on
    });
    initialized = Factory::create(*device, desc, input);
    assert(initialized);
    texture = std::move(initialized).takeValue();
    // Creation itself is also inside the three scopes; an invalid native image
    // cannot leak an uncaptured error or publish an apparently ready wrapper.
    EM_ASM({
        // clang-format off
        const device = Module.preinitializedWebGPUDevice;
        device.createTexture = function(desc) {
            return Module.coldOriginalCreate.call(this, {...desc, size:[0,2,1]});
        };
        // clang-format on
    });
    refused = Factory::create(*device, desc, input);
    assert(!refused
        && std::string_view(refused.status().diagnosticId())
            == "RHI-COLD-TEXTURE-NATIVE-VALIDATION");
    EM_ASM({
        // clang-format off
 Module.preinitializedWebGPUDevice.createTexture = Module.coldOriginalCreate;
        // clang-format on
    });
    // Force a real validation error at the native queue API. No successful
    // completion or resource is fabricated by this negative fixture.
    EM_ASM({
        // clang-format off
        const queue = Module.preinitializedWebGPUDevice.queue;
        Module.coldOriginalWrite = queue.writeTexture;
        queue.writeTexture = function(destination,...args) {
            destination.texture.destroy();
            return Module.coldOriginalWrite.call(this,destination,...args);
        };
        // clang-format on
    });
    refused = Factory::create(*device, desc, input);
    assert(!refused
        && std::string_view(refused.status().diagnosticId())
            == "RHI-COLD-TEXTURE-NATIVE-VALIDATION");
    EM_ASM({
        // clang-format off
 Module.preinitializedWebGPUDevice.queue.writeTexture = Module.coldOriginalWrite;
        // clang-format on
    });
    initialized = Factory::create(*device, desc, input);
    assert(initialized);
    texture = std::move(initialized).takeValue();
    // Independently budget the original native loss callback. Its diagnostic
    // lease must retain the fixed observer through physical callback delivery.
    constexpr std::uint64_t lossMetadataBytes = 65536u;
    auto lifetimeQuota = core::makeShared<core::CpuMemoryQuota>(lossMetadataBytes);
    auto lossQuota = core::makeShared<core::CpuMemoryQuota>(lossMetadataBytes);
    assert(
        device->prepareOriginalDeviceLifetime({1u, true, 1u, 2u, lossMetadataBytes}, lifetimeQuota)
            .ok());
    assert(device
            ->prepareOriginalDeviceNativeLoss(
                {{1u, true, 1u, 1u, lossMetadataBytes}, 1u}, lossQuota)
            .ok());
    auto lostWriteProbe = device
                              ->createBuffer({"Lost.BufferWrite",
                                  4u,
                                  rhi::ResourceUsage::CopyDst,
                                  rhi::MemoryUsage::CpuToGpu,
                                  rhi::ResourceState::CopyDst})
                              .takeValue();
    assert(lostWriteProbe);
    // Throw after a real write. Unknown effects must retain the factory frame
    // until physical loss, even when the real queue/scopes have already drained.
    EM_ASM({
        // clang-format off
        const device = Module.preinitializedWebGPUDevice;
        device.queue.writeTexture = function(...args) {
            Module.coldOriginalWrite.apply(this,args);
            setTimeout(() => device.destroy(),100);
            throw Error('cold fixture unknown native effects');
        };
        // clang-format on
    });
    refused = Factory::create(*device, desc, input);
    assert(!refused
        && std::string_view(refused.status().diagnosticId()) == "RHI-COLD-TEXTURE-DEVICE-LOST");
    assert(rhi_webgpu::webGpuNativeDeviceLost());
    assert(&device->capabilities() == snapshot);
    assert(device->availability().generation == generation);
    assert(device->availability().state == rhi::DeviceAvailabilityState::Lost);
    const auto lostAllocations = core::defaultCpuAllocator().stats().allocationCount;
    auto lost = Factory::create(*device, desc, input);
    assert(!lost && std::string_view(lost.status().diagnosticId()) == "RHI-DEVICE-LOST");
    assert(lost.status().contextCount() == 1);
    assert(lost.status().context()[0].value == generation);
    assert(lostAllocations == core::defaultCpuAllocator().stats().allocationCount);
    const auto queryFailures = diagnostics->failures.load();
    auto lostQuery = device->createQueryPool({"Lost.Query", rhi::QueryType::Timestamp, 2u});
    assert(!lostQuery && std::string_view(lostQuery.status().diagnosticId()) == "RHI-DEVICE-LOST");
    assert(lostQuery.status().contextCount() == 1u
        && lostQuery.status().context()[0].value == generation);
    assert(diagnostics->failures == queryFailures + 1u
        && core::defaultCpuAllocator().stats().allocationCount == lostAllocations);
    const unsigned word = 1u;
    const auto lostWrite = device->writeBuffer(*lostWriteProbe, &word, sizeof(word));
    assert(!lostWrite && lostWrite.diagnosticIdView() == "RHI-DEVICE-LOST");
    assert(lostWrite.contextCount() == 3u && lostWrite.context()[0].value == generation);
    assert(diagnostics->failures == queryFailures + 2u
        && core::defaultCpuAllocator().stats().allocationCount == lostAllocations);
    std::puts("OrdinaryBufferWriteResult/1 browser: physical loss refuses cached device hot0");
    const auto preparationNotifications = diagnostics->preparationFailures.load();
    const auto cleanupNotifications = diagnostics->cleanupFailures.load();
    const rhi::OriginalResourceRegistrationBudget registration{
        1u, true, 1u, 0u, 0u, 5u, lossMetadataBytes};
    auto lostPreparation = rhi::Status::success();
    {
        core::CpuMemoryQuotaLease lifetimePressure(
            lifetimeQuota, lifetimeQuota->limitBytes() - lifetimeQuota->liveBytes());
        core::CpuMemoryQuotaLease subscriptionPressure(
            lossQuota, lossQuota->limitBytes() - lossQuota->liveBytes());
        assert(lifetimePressure.charged() && subscriptionPressure.charged());
        auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        for (unsigned i = 0u; i < 10000u; ++i) {
            lostPreparation = device->prepareOriginalResourceRegistration(registration, lossQuota);
            assert(
                lostPreparation.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-NATIVE-LOST");
            assert(lostPreparation.contextCount() == 1u
                && lostPreparation.context()[0].value == generation);
        }
        // Callback delivery has already retired its native borrow. Cleanup still
        // reaches the binding's precise refusal instead of a generic Lost gate.
        const auto cleanup = device->detachOriginalDeviceNativeLoss();
        assert(cleanup.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LOSS-RETIRED");
        std::pmr::set_default_resource(previous);
    }
    assert(diagnostics->preparationFailures == preparationNotifications + 10000u);
    assert(diagnostics->cleanupFailures == cleanupNotifications + 1u);
    assert(core::defaultCpuAllocator().stats().allocationCount == lostAllocations);
    std::puts(
        "DevicePreparationResult/1 browser: real callback subscription, lost registration hot0, cleanup diagnostic");
    // One shared cold-transaction listener plus the explicitly budgeted loss join.
    assert(EM_ASM_INT({
        // clang-format off
 return Module.coldLossListenerCount;
        // clang-format on
    }) == 2);
    assert(diagnostics->losses == 1 && diagnostics->failures >= 1);
    assert(diagnostics->generation == generation);
    wgpuDeviceRelease(nativeDevice);
    texture.reset();
    lostWriteProbe.reset();
    device.reset();
    assert(lossQuota->liveBytes() == 0 && lifetimeQuota->liveBytes() == 0);
    assert(lostPreparation.diagnosticIdView() == "RHI-ORIGINAL-DEVICE-LIFETIME-NATIVE-LOST");
    assert(weakObserver.expired() && diagnostics->destroyed == 1);
    std::puts(
        "IMBA web runtime: cold texture factory, GPU pixels, overlap, validation and physical loss passed");
    return 0;
}

int main()
{
    try {
        return runColdTextureBrowser();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "COLD-TEXTURE-BROWSER-EXCEPTION: %s\n", error.what());
        return 1;
    }
}
