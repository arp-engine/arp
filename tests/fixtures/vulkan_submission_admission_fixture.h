#pragma once
#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_native_commands.h"
#include "vulkan_headless_runtime.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>

namespace arp::tests {
// Real pending submissions exhaust the exact runtime's bounded retirement
// slots. No resolver callback mutates published dispatch or submits work.
class VulkanSubmissionAdmissionFixture final {
public:
    explicit VulkanSubmissionAdmissionFixture(rhi::GpuDevice& device)
        : VulkanSubmissionAdmissionFixture(runtimeOf(device))
    {}

    explicit VulkanSubmissionAdmissionFixture(
        const std::shared_ptr<rhi_vulkan::VulkanRhiRuntime>& runtime)
        : runtime_(runtime)
    {
        using namespace rhi_vulkan;
        retireCompletedVulkanRhiSubmittedCommands(*runtime_);
        assert(std::all_of(runtime_->commandDomain().submitted.begin(),
            runtime_->commandDomain().submitted.end(),
            [](const auto& owner) {
                return !owner;
            }));
        core::pmr::String diagnostic;
        VulkanRhiNativeResourceAllocator resources(runtime_);
        gate_ = VulkanRhiTimelineSemaphorePayload::create(runtime_, 0u, diagnostic);
        assert(gate_);
        for (auto& command : commands_) {
            command = createVulkanRhiNativeCommandPayload(resources, diagnostic);
            assert(command && command->end(diagnostic));
            assert(command->submit({gate_, 1u}, diagnostic));
        }
    }

    ~VulkanSubmissionAdmissionFixture()
    {
        assert(gate_->hostSignal(1u) == VK_SUCCESS);
        assert(vkQueueWaitIdle(runtime_->graphicsQueue()) == VK_SUCCESS);
        rhi_vulkan::retireCompletedVulkanRhiSubmittedCommands(*runtime_);
        assert(std::all_of(runtime_->commandDomain().submitted.begin(),
            runtime_->commandDomain().submitted.end(),
            [](const auto& owner) {
                return !owner;
            }));
    }

    static void verifyColdMissingEntrypoints()
    {
        using namespace rhi_vulkan;
        // One cold proof per executable; every root retains its own runtime's
        // capacity refusal and Pending/resource-custody assertions separately.
        static bool verified = false;
        if (verified)
            return;
        missing_ = "vkQueueSubmit";
        VulkanHeadlessRuntime queue(false, resolve);
        missing_ = nullptr;
        assert(queue.runtime() && !queue.runtime()->getDeviceProcAddr("vkQueueSubmit"));
        core::pmr::String diagnostic;
        VulkanRhiNativeResourceAllocator resources(queue.runtime());
        auto command = createVulkanRhiNativeCommandPayload(resources, diagnostic);
        assert(command && command->end(diagnostic));
        bool accepted = true;
        assert(!command->submit({}, diagnostic, &accepted) && !accepted
            && diagnostic == "Vulkan RHI native queue submit missing Vulkan entrypoints");
        assert(std::all_of(queue.runtime()->commandDomain().submitted.begin(),
            queue.runtime()->commandDomain().submitted.end(),
            [](const auto& owner) {
                return !owner;
            }));
        missing_ = "vkDeviceWaitIdle";
        VulkanHeadlessRuntime idle(false, resolve);
        missing_ = nullptr;
        assert(idle.runtime());
        const auto* id = waitIdleAndRetireVulkanRhiSubmittedCommands(idle.runtime());
        assert(id && std::strcmp(id, "RHI-VULKAN-IDLE-COMPLETION-ENTRYPOINT") == 0);
        verified = true;
    }

private:
    static std::shared_ptr<rhi_vulkan::VulkanRhiRuntime> runtimeOf(rhi::GpuDevice& device)
    {
        auto encoder = device.createCommandEncoder({"SubmissionAdmissionObservation"}).takeValue();
        assert(encoder);
        auto payload = rhi_vulkan::vulkanRhiCommandPayload(*encoder);
        assert(payload);
        return payload->runtime();
    }

    static PFN_vkVoidFunction VKAPI_CALL resolve(VkDevice device, const char* name)
    {
        return missing_ && std::strcmp(missing_, name) == 0 ? nullptr
                                                            : vkGetDeviceProcAddr(device, name);
    }

    inline static const char* missing_ = nullptr;
    std::shared_ptr<rhi_vulkan::VulkanRhiRuntime> runtime_;
    std::shared_ptr<rhi_vulkan::VulkanRhiTimelineSemaphorePayload> gate_;
    std::array<std::shared_ptr<rhi_vulkan::VulkanRhiNativeCommandPayload>,
        rhi_vulkan::kVulkanMaxAsyncSubmittedCommands>
        commands_;
};
} // namespace arp::tests
