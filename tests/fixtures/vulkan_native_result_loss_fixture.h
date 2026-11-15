#pragma once
#include "device_idle_failure_fixture.h"
#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_original_device_native_loss.h"
#include "tests/fixtures/cpu_quota_factory_fixture.h"
#include "tests/fixtures/vulkan_headless_runtime.h"

#include <cassert>
#include <cstdio>
#include <string_view>

namespace arp::test {
class VulkanNativeResultLossFixture final {
    static constexpr std::uint64_t bytes = 65536u;

    static auto quota() { return core::makeShared<core::CpuMemoryQuota>(bytes); }

    static void expect(const char* id, const char* wanted)
    {
        if (!id || std::string_view(id) != wanted)
            std::fprintf(
                stderr, "Vulkan ResultLoss actual=%s expected=%s\n", id ? id : "<none>", wanted);
        assert(id && std::string_view(id) == wanted);
    }

public:
    template <class Inject, class Restore>
    static void verify(const rhi_vulkan::VulkanRhiDeviceDesc& input, Inject inject, Restore restore)
    {
        using namespace rhi;
        using namespace rhi_vulkan;
        tests::VulkanHeadlessRuntime testNative(true, input.runtime->getDeviceProcAddr());
        assert(testNative.runtime());
        auto base = input;
        base.runtime = testNative.runtime();
        const OriginalDeviceNativeResultLossBudget budget{1u, true, 1u, 2u, bytes};
        const auto prepareDomain = [&](const auto& desc, const auto& domain) {
            auto device = createVulkanRhiDevice(desc).takeValue();
            assert(device);
            assert(device->prepareOriginalDeviceLifetime({1u, true, 1u, 2u, bytes}, domain).ok());
            return device;
        };
        auto domain = quota(), source = quota(), registry = quota(), wrappers = quota();
        auto device = prepareDomain(base, domain);
        expect(device->prepareOriginalDeviceNativeResultLoss(budget, domain).diagnosticId(),
            "RHI-ORIGINAL-DEVICE-LOSS-QUOTA-DOMAIN");
        {
            core::CpuMemoryQuotaLease pressure(source, bytes);
            assert(pressure.charged());
            expect(device->prepareOriginalDeviceNativeResultLoss(budget, source).diagnosticId(),
                "RHI-ORIGINAL-RESULT-LOSS-ALLOCATION");
            const auto missing = device->observeOriginalDeviceNativeLoss();
            assert(!missing);
            expect(missing.status().diagnosticId(), "RHI-ORIGINAL-DEVICE-LOSS-UNPREPARED");
        }
        assert(!source->liveBytes()
            && device->prepareOriginalDeviceNativeResultLoss(budget, source).ok());
        auto observation = device->observeOriginalDeviceNativeLoss();
        assert(observation && !observation.value().diagnostic()
            && !observation.value().nativeExecutionProven());
        auto duplicateDomain = quota(), duplicateSource = quota();
        auto duplicate = prepareDomain(base, duplicateDomain);
        expect(duplicate->prepareOriginalDeviceNativeResultLoss(budget, duplicateSource)
                   .diagnosticId(),
            "RHI-VULKAN-RESULT-LOSS-SOURCE-CAPACITY");
        assert(!duplicateSource->liveBytes() && !observation.value().diagnostic());
        duplicate.reset();
        assert(!duplicateDomain->liveBytes());
        assert(
            device->prepareOriginalResourceRegistration({1u, true, 1u, 1u, 1u, 9u, bytes}, registry)
                .ok());
        core::UniquePtr<GpuBuffer> buffer;
        core::UniquePtr<GpuTexture> texture;
        core::UniquePtr<GpuTextureView> view;
        {
            core::CpuMemoryQuotaScope scope(wrappers);
            BufferDesc bufferDesc;
            bufferDesc.sizeBytes = 16u;
            bufferDesc.memory = MemoryUsage::CpuToGpu;
            bufferDesc.usage = ResourceUsage::StorageBuffer;
            buffer = device->createBuffer(bufferDesc).takeValue();
            TextureDesc textureDesc;
            textureDesc.extent = {2u, 2u, 1u};
            textureDesc.format = TextureFormat::Rgba8Unorm;
            textureDesc.usage = TextureUsage::Sampled;
            textureDesc.initialState = ResourceState::Undefined;
            texture = device->createTexture(textureDesc).takeValue();
            assert(buffer && texture);
            TextureViewDesc viewDesc;
            viewDesc.format = textureDesc.format;
            viewDesc.usage = TextureUsage::Sampled;
            view = device->createTextureView(*texture, viewDesc).takeValue();
            assert(view);
        }
        assert(!device->validateOriginalResourceRegistration(*buffer)
            && !device->validateOriginalResourceRegistration(*texture)
            && !device->validateOriginalResourceRegistration(*view));
        const std::array domains{domain, source, registry, wrappers};
        source->setLimitBytes(bytes - 1u);
        expect(observation.value().diagnostic(), "RHI-ORIGINAL-RESULT-LOSS-QUOTA");
        source->setLimitBytes(bytes);
        assert(CpuQuotaFactoryFixture::verifyHotNoAllocation(domains, [&]() noexcept {
            auto copy = device->observeOriginalDeviceNativeLoss();
            if (!copy)
                return copy.status();
            if (const auto* failure = device->validateOriginalDeviceNativeLoss(copy.value()))
                return Status::failure(failure);
            if (const auto* failure = copy.value().compareOriginal(observation.value()))
                return Status::failure(failure);
            return Status::success();
        }));
        // Logical detach actually removes the weak source subscription. A new
        // facade may bind the healthy native runtime, but old observations stay
        // permanently Retired and can never observe the new logical domain.
        assert(CpuQuotaFactoryFixture::verifyHotNoAllocation(domains, [&]() noexcept {
            return device->detachOriginalDeviceNativeLoss();
        }));
        expect(observation.value().diagnostic(), "RHI-ORIGINAL-DEVICE-LIFETIME-RETIRED");
        view.reset();
        texture.reset();
        buffer.reset();
        device.reset();
        assert(!registry->liveBytes() && !wrappers->liveBytes());
        static_cast<void>(std::move(observation).takeValue());
        assert(!domain->liveBytes() && !source->liveBytes());

        // A second real VkDevice provides independent healthy source identity.
        tests::VulkanHeadlessRuntime foreign(true);
        assert(foreign.runtime());
        auto foreignDesc = base;
        foreignDesc.runtime = foreign.runtime();
        auto foreignDomain = quota(), foreignSource = quota();
        auto other = prepareDomain(foreignDesc, foreignDomain);
        assert(other->prepareOriginalDeviceNativeResultLoss(budget, foreignSource).ok());
        auto otherObservation = other->observeOriginalDeviceNativeLoss();
        assert(otherObservation);
        device = prepareDomain(base, domain);
        assert(device->prepareOriginalDeviceNativeResultLoss(budget, source).ok());
        {
            observation = device->observeOriginalDeviceNativeLoss();
            assert(observation);
        }
        expect(observation.value().compareOriginal(otherObservation.value()),
            "RHI-ORIGINAL-DEVICE-LOSS-OBSERVATION-FOREIGN");
        expect(device->validateOriginalDeviceNativeLoss(otherObservation.value()),
            "RHI-ORIGINAL-DEVICE-LOSS-OBSERVATION-FOREIGN");
        device->waitIdle();
        assert(!observation.value().diagnostic());
        // Negative VkResult injection after real driver idle. This proves the
        // result consumer and terminal identity, not actual hardware device loss.
        inject(base.runtime->logicalDevice());
        tests::DeviceIdleFailureFixture::verify(*device, "RHI-VULKAN-IDLE-COMPLETION-DEVICE-LOST");
        assert(!CpuQuotaFactoryFixture::verifyHotNoAllocation(
            std::array{domain, source, foreignDomain, foreignSource},
            [&]() noexcept -> const char* {
                expect(
                    observation.value().diagnostic(), "RHI-ORIGINAL-DEVICE-LIFETIME-NATIVE-LOST");
                assert(!otherObservation.value().diagnostic());
                return nullptr;
            }));
        restore();
        device->waitIdle();
        expect(observation.value().diagnostic(), "RHI-ORIGINAL-DEVICE-LIFETIME-NATIVE-LOST");
        device.reset();
        expect(observation.value().diagnostic(), "RHI-ORIGINAL-DEVICE-LIFETIME-NATIVE-LOST");
        static_cast<void>(std::move(observation).takeValue());
        assert(!domain->liveBytes() && !source->liveBytes());
        // A new facade cannot reopen a terminal native runtime. Admission now
        // rejects before allocating even the logical lifetime, rather than
        // reaching the backend's later subscription refusal.
        auto replacement = createVulkanRhiDevice(base).takeValue();
        assert(replacement && replacement->availability().state == DeviceAvailabilityState::Lost);
        const auto rejected =
            replacement->prepareOriginalDeviceLifetime({1u, true, 1u, 2u, bytes}, domain);
        expect(rejected.diagnosticId(), "RHI-DEVICE-LOST");
        assert(rejected.contextCount() == 1u
            && rejected.context()[0].field == DiagnosticContextField::DeviceGeneration
            && rejected.context()[0].value == replacement->availability().generation);
        expect(replacement->prepareOriginalDeviceNativeResultLoss(budget, source).diagnosticId(),
            "RHI-ORIGINAL-DEVICE-LOSS-DOMAIN-UNPREPARED");
        expect(replacement->originalDeviceLifetimeTicket().diagnostic(),
            "RHI-ORIGINAL-DEVICE-LIFETIME-EXPIRED");
        assert(!domain->liveBytes() && !source->liveBytes());
        replacement.reset();
        assert(!domain->liveBytes());
        other.reset();
        expect(otherObservation.value().diagnostic(), "RHI-ORIGINAL-DEVICE-LIFETIME-SHUTDOWN");
        static_cast<void>(std::move(otherObservation).takeValue());
        assert(!foreignDomain->liveBytes() && !foreignSource->liveBytes());
        std::puts("BINDLESS_VULKAN_NATIVE_RESULT_LOSS_SOURCE 1");
    }
};
} // namespace arp::test
