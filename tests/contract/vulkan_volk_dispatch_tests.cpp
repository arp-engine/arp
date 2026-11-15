#include "rhi/backends/vulkan/vulkan_runtime.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
unsigned instanceQueries = 0, deviceQueries = 0;
bool resolvingAllowed = true;

VKAPI_ATTR void VKAPI_CALL drawFirst(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t)
{}

VKAPI_ATTR void VKAPI_CALL drawSecond(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t)
{}

VKAPI_ATTR void VKAPI_CALL destroyInstance(VkInstance, const VkAllocationCallbacks*)
{}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL instanceResolver(VkInstance, const char* name)
{
    assert(resolvingAllowed);
    ++instanceQueries;
    return std::strcmp(name, "vkDestroyInstance") == 0
        ? reinterpret_cast<PFN_vkVoidFunction>(&destroyInstance)
        : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL deviceResolver(VkDevice device, const char* name)
{
    assert(resolvingAllowed);
    ++deviceQueries;
    return std::strcmp(name, "vkCmdDraw") == 0
        ? reinterpret_cast<PFN_vkVoidFunction>(
              reinterpret_cast<std::uintptr_t>(device) == 1 ? &drawFirst : &drawSecond)
        : nullptr;
}
} // namespace

int main()
{
    using namespace arp::rhi_vulkan;
    // Dispatch construction itself must not initialize a system loader.
    assert(!VulkanRhiRuntime::instanceResolver());
    VulkanInstanceDispatch emptyInstance;
    VulkanDeviceDispatch emptyDevice;
    assert(!emptyInstance.find("vkDestroyInstance") && !emptyDevice.find("vkCmdDraw"));
    assert(!emptyDevice.find(nullptr) && !emptyDevice.find("vkUnknown"));
    VulkanInstanceDispatch instance(reinterpret_cast<VkInstance>(1), &instanceResolver);
    VulkanDeviceDispatch first(reinterpret_cast<VkDevice>(1), &deviceResolver);
    VulkanDeviceDispatch second(reinterpret_cast<VkDevice>(2), &deviceResolver);
    assert(instanceQueries && deviceQueries);
    const auto loadedInstanceQueries = instanceQueries, loadedDeviceQueries = deviceQueries;
    resolvingAllowed = false;
    for (unsigned i = 0; i != 1000; ++i) {
        assert(instance.find("vkDestroyInstance")
            == reinterpret_cast<PFN_vkVoidFunction>(&destroyInstance));
        assert(first.find("vkCmdDraw") == reinterpret_cast<PFN_vkVoidFunction>(&drawFirst));
        assert(second.find("vkCmdDraw") == reinterpret_cast<PFN_vkVoidFunction>(&drawSecond));
        assert(!first.find("vkCmdDrawIndexed") && !instance.find("vkGetPhysicalDeviceFeatures2"));
        assert(!first.find("vkUnknown") && !instance.find(nullptr));
    }
    assert(instanceQueries == loadedInstanceQueries && deviceQueries == loadedDeviceQueries);
    assert(!VulkanRhiRuntime::instanceResolver());
    std::puts("VulkanVolkInitialization/1: immutable per-owner dispatch PASS");
}
