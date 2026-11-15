#include "../fixtures/capability_override_device.h"
#include "../fixtures/cpu_quota_factory_fixture.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/transfer/cold_texture_initialization.h"
#include "rhi/gpu_device.h"

#include <array>
#include <cassert>
#include <string_view>
#include <utility>

int main()
{
    using namespace arp::rhi;
    using Contract = semantics::ColdTextureInitializationContract;
    for (auto backend :
        {Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGPU, Backend::WebGL}) {
        auto decision = Contract::lowering(backend, 1);
        if (backend == Backend::Null)
            assert(!decision.diagnostic && decision.mapping == Contract::Mapping::ValidatorOnly);
        else if (backend == Backend::WebGPU)
            assert(!decision.diagnostic && decision.mapping == Contract::Mapping::Equivalent);
        else
            assert(decision.diagnostic && decision.mapping == Contract::Mapping::DiagnosticFailure);
        assert(Contract::lowering(backend, 0).diagnostic);
        auto extended = Contract::lowering(backend, 2);
        assert(extended.mapping == decision.mapping && extended.diagnostic == decision.diagnostic);
        assert(Contract::lowering(backend, 3).diagnostic);
    }
    TextureDesc desc{"ColdTextureTest",
        {2, 2, 1},
        TextureFormat::Rgba8Unorm,
        TextureUsage::Sampled | TextureUsage::CopyDst,
        MemoryUsage::GpuOnly,
        ResourceState::Undefined};
    std::array<std::uint8_t, 512> bytes{};
    bytes[0] = 255;
    ColdTextureInitialization input{1, 256, bytes.size(), bytes};
    assert(!Contract::validate(desc, input));
    auto device = createNullDevice();
    auto initialized = ColdTextureInitializationFactory::create(*device, desc, input);
    assert(initialized && !initialized.status().diagnosticId());
    auto texture = std::move(initialized).takeValue();
    assert(texture && texture->state() == ResourceState::ShaderRead);
    assert(texture->desc().extent == desc.extent);
    // Exercise the actual Null recording publication under CPU pressure.
    // The cold factory must retain the nested failure, rather than reporting
    // an unrelated generic cold-submission diagnostic or accepting a candidate.
    {
        class RecordingObserver final : public DiagnosticSink {
        public:
            mutable Status lastRecording = Status::success();
            mutable unsigned failures = 0u;

            void observe(const DiagnosticEvent& event) const noexcept override
            {
                if (event.operation == DiagnosticOperation::Recording) {
                    lastRecording = event.status;
                    ++failures;
                }
            }
        };

        auto observer = arp::core::makeShared<RecordingObserver>();
        auto limitedDevice = createNullDevice(observer);
        {
            // Registry capacity belongs to the device, not to this operation's
            // quota. Warm it before measuring transient cold preparation.
            auto warm = ColdTextureInitializationFactory::create(*limitedDevice, desc, input);
            assert(warm);
        }
        auto quota = arp::core::makeShared<arp::core::CpuMemoryQuota>(1024u * 1024u);
        arp::core::CpuMemoryQuotaScope scope(quota);
        const auto create = [&] {
            return ColdTextureInitializationFactory::create(*limitedDevice, desc, input);
        };
        const auto peak = arp::test::CpuQuotaFactoryFixture(quota).measure(create);
        assert(peak && !quota->liveBytes());
        const auto submissions = limitedDevice->queue().submitCount();
        const auto gpu = limitedDevice->memoryStats().allocatedBytes;
        {
            arp::core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - peak + 1u);
            assert(pressure.charged());
            auto failed = create();
            assert(!failed && observer->failures == 1u);
            assert(failed.status().diagnosticIdView() == "RHI-RECORDING-CPU-ALLOCATION");
            assert(
                failed.status().diagnosticIdView() == observer->lastRecording.diagnosticIdView());
            assert(limitedDevice->queue().submitCount() == submissions);
            assert(limitedDevice->memoryStats().allocatedBytes == gpu);
        }
        assert(!quota->liveBytes());
        {
            auto retry = create();
            assert(retry && retry.value()->state() == ResourceState::ShaderRead);
            assert(limitedDevice->queue().submitCount() == submissions + 1u);
        }
        assert(!quota->liveBytes());
        assert(limitedDevice->memoryStats().allocatedBytes == gpu);
    }
    // A backend tag and forwarded factory methods do not grant cold-initialization payload authority.
    {
        arp::tests::CapabilityOverrideDevice missingPayload(*device, nullptr);
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        const auto submissions = device->queue().submitCount();
        auto refused = ColdTextureInitializationFactory::create(missingPayload, desc, input);
        assert(!refused
            && std::string_view(refused.status().diagnosticId())
                == "RHI-COLD-TEXTURE-NATIVE-PAYLOAD");
        assert(allocations == arp::core::defaultCpuAllocator().stats().allocationCount);
        assert(submissions == device->queue().submitCount());
    }
    // Fail the source freeze deterministically before any backend work is issued.
    {
        auto quota = arp::core::makeShared<arp::core::CpuMemoryQuota>(bytes.size() - 1u);
        const auto submissions = device->queue().submitCount();
        arp::core::CpuMemoryQuotaScope limited{quota};
        auto refused = ColdTextureInitializationFactory::create(*device, desc, input);
        assert(!refused);
        assert(
            std::string_view(refused.status().diagnosticId()) == "RHI-COLD-TEXTURE-CPU-ALLOCATION");
        assert(refused.status().contextCount() == 1);
        assert(refused.status().context()[0].field == DiagnosticContextField::RequestedBytes);
        assert(refused.status().context()[0].value == bytes.size());
        assert(quota->liveBytes() == 0);
        assert(submissions == device->queue().submitCount());
    }
    for (int fault = 0; fault != 8; ++fault) {
        auto shape = desc;
        auto invalid = input;
        switch (fault) {
        case 0:
            invalid.contractVersion = 0;
            break;
        case 1:
            invalid.maxSourceBytes = bytes.size() - 1;
            break;
        case 2:
            invalid.bytesPerRow = 8;
            break;
        case 3:
            invalid.pixels = {bytes.data(), bytes.size() - 1};
            break;
        case 4:
            shape.initialState = ResourceState::ShaderRead;
            break;
        case 5:
            shape.mipLevelCount = 2;
            break;
        case 6:
            shape.usage = TextureUsage::Sampled;
            break;
        case 7:
            shape.extent.width = UINT32_MAX;
            break;
        }
        assert(Contract::validate(shape, invalid));
        auto refused = ColdTextureInitializationFactory::create(*device, shape, invalid);
        assert(!refused && refused.status().diagnosticId());
    }
    assert(texture->state() == ResourceState::ShaderRead);
    auto extended = input;
    extended.contractVersion = 2;
    auto array = desc;
    array.format = TextureFormat::Rgba8UnormSrgb;
    array.arrayLayerCount = 2;
    std::array<std::uint8_t, 1024> layers{};
    extended.pixels = layers;
    extended.maxSourceBytes = layers.size();
    assert(!Contract::validate(array, extended));
    auto arrayResult = ColdTextureInitializationFactory::create(*device, array, extended);
    assert(arrayResult);
    auto arrayTexture = std::move(arrayResult).takeValue();
    assert(arrayTexture && arrayTexture->state() == ResourceState::ShaderRead);
    assert(Contract::validate(array, input));
    extended.pixels = bytes;
    assert(Contract::validate(array, extended));
    extended.pixels = layers;
    array.arrayLayerCount = UINT32_MAX;
    assert(Contract::validate(array, extended));
    // Cached capabilities cannot authorize new work after facade retirement.
    const auto* snapshot = &device->capabilities();
    device->retireOriginalDeviceLifetime();
    const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
    const auto submissions = device->queue().submitCount();
    auto retired = ColdTextureInitializationFactory::create(*device, desc, input);
    assert(!retired && std::string_view(retired.status().diagnosticId()) == "RHI-DEVICE-RETIRED");
    assert(retired.status().contextCount() == 1);
    assert(retired.status().context()[0].field == DiagnosticContextField::DeviceGeneration);
    assert(retired.status().context()[0].value == device->availability().generation);
    assert(&device->capabilities() == snapshot);
    assert(allocations == arp::core::defaultCpuAllocator().stats().allocationCount);
    assert(submissions == device->queue().submitCount());
}
