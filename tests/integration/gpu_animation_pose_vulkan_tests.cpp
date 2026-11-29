#include "tests/fixtures/gpu_animation_pose_fixture.h"
#include "tests/fixtures/renderdoc_capture.h"
#include "tests/fixtures/vulkan_headless_runtime.h"

#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>

namespace {
using namespace arp;

void vkCheck(VkResult result)
{
    if (result != VK_SUCCESS)
        throw std::runtime_error(
            "GPU animation native Vulkan operation failed: " + std::to_string(result));
}

// Native handles are confined to this shader numerical fixture. This proves
// kernel output, not public RHI dispatch admission or production retirement.
class NativePoseProbe final {
public:
    explicit NativePoseProbe(const rhi_vulkan::VulkanRhiRuntime& runtime)
        : runtime_(runtime), device_(runtime.logicalDevice())
    {}

    ~NativePoseProbe()
    {
        // Test teardown only. Native completion, never a host signal.
        vkDeviceWaitIdle(device_);
        if (fence_)
            vkDestroyFence(device_, fence_, nullptr);
        if (pool_)
            vkDestroyCommandPool(device_, pool_, nullptr);
        for (auto pipeline : pipelines_)
            if (pipeline)
                vkDestroyPipeline(device_, pipeline, nullptr);
        for (auto module : modules_)
            if (module)
                vkDestroyShaderModule(device_, module, nullptr);
        if (layout_)
            vkDestroyPipelineLayout(device_, layout_, nullptr);
        if (descriptors_)
            vkDestroyDescriptorPool(device_, descriptors_, nullptr);
        if (setLayout_)
            vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
        for (auto& buffer : buffers_) {
            if (buffer.data)
                vkUnmapMemory(device_, buffer.memory);
            if (buffer.buffer)
                vkDestroyBuffer(device_, buffer.buffer, nullptr);
            if (buffer.memory)
                vkFreeMemory(device_, buffer.memory, nullptr);
        }
    }

    void run(const renderer::GpuAnimationClip& clip,
        const tests::GpuAnimationPoseFixture& fixture,
        const char* samplePath,
        const char* palettePath)
    {
        upload(0, &fixture.batch, sizeof(fixture.batch));
        upload(1, clip.joints().data(), clip.joints().size() * sizeof(clip.joints()[0]));
        upload(2, clip.tracks().data(), clip.tracks().size() * sizeof(clip.tracks()[0]));
        upload(3, clip.keys().data(), clip.keys().size() * sizeof(clip.keys()[0]));
        upload(4, fixture.jobs.data(), fixture.jobs.size() * sizeof(fixture.jobs[0]));
        upload(5, fixture.history.data(), fixture.history.size() * sizeof(fixture.history[0]));
        upload(
            6, nullptr, (fixture.expectedLocal.size() + 4) * sizeof(renderer::GpuAnimationLocal));
        upload(7,
            nullptr,
            (fixture.expectedPalette.size() + 4) * sizeof(renderer::GpuAnimationPalette));
        std::array<VkDescriptorSetLayoutBinding, 8> bindings{};
        for (unsigned i = 0; i < bindings.size(); ++i)
            bindings[i] = {i,
                i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                1,
                VK_SHADER_STAGE_COMPUTE_BIT,
                nullptr};
        VkDescriptorSetLayoutCreateInfo setInfo{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        setInfo.bindingCount = bindings.size();
        setInfo.pBindings = bindings.data();
        vkCheck(vkCreateDescriptorSetLayout(device_, &setInfo, nullptr, &setLayout_));
        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1;
        layoutInfo.pSetLayouts = &setLayout_;
        vkCheck(vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &layout_));
        const VkDescriptorPoolSize sizes[]{
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 7}};
        VkDescriptorPoolCreateInfo descriptorInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        descriptorInfo.maxSets = 1;
        descriptorInfo.poolSizeCount = 2;
        descriptorInfo.pPoolSizes = sizes;
        vkCheck(vkCreateDescriptorPool(device_, &descriptorInfo, nullptr, &descriptors_));
        VkDescriptorSetAllocateInfo setAllocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        setAllocation.descriptorPool = descriptors_;
        setAllocation.descriptorSetCount = 1;
        setAllocation.pSetLayouts = &setLayout_;
        VkDescriptorSet set;
        vkCheck(vkAllocateDescriptorSets(device_, &setAllocation, &set));
        std::array<VkDescriptorBufferInfo, 8> bufferInfos{};
        std::array<VkWriteDescriptorSet, 8> writes{};
        for (unsigned i = 0; i < writes.size(); ++i) {
            bufferInfos[i] = {buffers_[i].buffer, 0, buffers_[i].size};
            writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = bindings[i].descriptorType;
            writes[i].pBufferInfo = &bufferInfos[i];
        }
        vkUpdateDescriptorSets(device_, writes.size(), writes.data(), 0, nullptr);
        const char* entries[]{"sampleLocalMain", "buildPaletteMain"};
        const char* paths[]{samplePath, palettePath};
        for (unsigned i = 0; i < 2; ++i) {
            // Exercise the exact separately published SPIR-V files used by
            // public pipeline inputs, as well as the combined kernel fixture.
            std::ifstream file(paths[i], std::ios::binary | std::ios::ate);
            tests::animationCheck(bool(file), "GPU animation SPIR-V missing");
            const auto size = file.tellg();
            tests::animationCheck(size > 0 && size % 4 == 0, "GPU animation SPIR-V invalid size");
            std::vector<std::uint32_t> code(std::size_t(size) / 4);
            file.seekg(0);
            file.read(reinterpret_cast<char*>(code.data()), size);
            tests::animationCheck(bool(file), "GPU animation SPIR-V short read");
            VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            moduleInfo.codeSize = std::size_t(size);
            moduleInfo.pCode = code.data();
            vkCheck(vkCreateShaderModule(device_, &moduleInfo, nullptr, &modules_[i]));
            VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            info.stage.module = modules_[i];
            info.stage.pName = entries[i];
            info.layout = layout_;
            vkCheck(vkCreateComputePipelines(
                device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipelines_[i]));
        }
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.queueFamilyIndex = runtime_.graphicsQueueFamilyIndex();
        vkCheck(vkCreateCommandPool(device_, &poolInfo, nullptr, &pool_));
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = pool_;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        VkCommandBuffer command;
        vkCheck(vkAllocateCommandBuffers(device_, &allocate, &command));
        tests::RenderDocCaptureScope capture;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkCheck(vkBeginCommandBuffer(command, &begin));
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        barrier.dstAccessMask =
            VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(command,
            VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0,
            1,
            &barrier,
            0,
            nullptr,
            0,
            nullptr);
        vkCmdBindDescriptorSets(
            command, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[0]);
        vkCmdDispatch(command, (clip.joints().size() + 63) / 64, fixture.jobs.size(), 1);
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(command,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0,
            1,
            &barrier,
            0,
            nullptr,
            0,
            nullptr);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[1]);
        vkCmdDispatch(command, (clip.joints().size() + 63) / 64, fixture.jobs.size(), 1);
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(command,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT,
            0,
            1,
            &barrier,
            0,
            nullptr,
            0,
            nullptr);
        vkCheck(vkEndCommandBuffer(command));
        VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vkCheck(vkCreateFence(device_, &fenceInfo, nullptr, &fence_));
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        vkCheck(vkQueueSubmit(runtime_.graphicsQueue(), 1, &submit, fence_));
        vkCheck(vkWaitForFences(device_, 1, &fence_, VK_TRUE, 10000000000ull));
        capture.end();
        compare(buffers_[6],
            fixture.expectedLocal.data(),
            fixture.expectedLocal.size() * sizeof(fixture.expectedLocal[0]));
        compare(buffers_[7],
            fixture.expectedPalette.data(),
            fixture.expectedPalette.size() * sizeof(fixture.expectedPalette[0]));
        std::cout << "PASS native GPU animation; jobs=" << fixture.jobs.size()
                  << "; joints=" << fixture.batch.totalJoints << "; scalars=" << scalars_
                  << "; max_abs_error=" << maxError_ << "; sentinel_guards=unchanged\n";
    }

private:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void* data = nullptr;
        VkDeviceSize size = 0;
    };

    void upload(unsigned index, const void* data, std::size_t bytes)
    {
        auto& out = buffers_[index];
        out.size = bytes;
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = bytes;
        info.usage =
            index == 0 ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        vkCheck(vkCreateBuffer(device_, &info, nullptr, &out.buffer));
        VkMemoryRequirements requirements;
        vkGetBufferMemoryRequirements(device_, out.buffer, &requirements);
        const auto& properties = runtime_.memoryProperties();
        unsigned memory = properties.memoryTypeCount;
        for (unsigned i = 0; i < properties.memoryTypeCount; ++i)
            if ((requirements.memoryTypeBits & (1u << i))
                && (properties.memoryTypes[i].propertyFlags
                       & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                           | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
                    == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                        | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                memory = i;
                break;
            }
        tests::animationCheck(memory < properties.memoryTypeCount,
            "Native test requires coherent host-visible memory");
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = memory;
        vkCheck(vkAllocateMemory(device_, &allocation, nullptr, &out.memory));
        vkCheck(vkBindBufferMemory(device_, out.buffer, out.memory, 0));
        vkCheck(vkMapMemory(device_, out.memory, 0, bytes, 0, &out.data));
        if (data)
            std::memcpy(out.data, data, bytes);
        else
            std::memset(out.data, 0xa5, bytes);
    }

    void compare(const Buffer& buffer, const void* expected, std::size_t bytes)
    {
        const auto* actual = static_cast<const float*>(buffer.data);
        const auto* golden = static_cast<const float*>(expected);
        for (std::size_t i = 0; i < bytes / sizeof(float); ++i) {
            const float error = std::abs(actual[i] - golden[i]);
            if (!std::isfinite(actual[i]) || error > .0001f * std::max(1.f, std::abs(golden[i]))) {
                std::cerr << "GPU mismatch scalar=" << i << " actual=" << actual[i]
                          << " expected=" << golden[i] << '\n';
                throw std::runtime_error("GPU animation CPU oracle mismatch");
            }
            maxError_ = std::max(maxError_, error);
            ++scalars_;
        }
        const auto* tail = static_cast<const unsigned char*>(buffer.data);
        for (std::size_t i = bytes; i < buffer.size; ++i)
            tests::animationCheck(tail[i] == 0xa5, "GPU animation output guard overwritten");
    }

    const rhi_vulkan::VulkanRhiRuntime& runtime_;
    VkDevice device_;
    std::array<Buffer, 8> buffers_{};
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptors_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::array<VkShaderModule, 2> modules_{};
    std::array<VkPipeline, 2> pipelines_{};
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    float maxError_ = 0;
    std::size_t scalars_ = 0;
};
} // namespace

int main(int argc, char** argv)
{
    try {
        tests::animationCheck(argc == 2 || argc == 3, "Expected GPU animation SPIR-V paths");
        tests::GpuAnimationPoseFixture fixture;
        const renderer::GpuAnimationClip clip(fixture.skeleton,
            core::ArrayView<animation::LocalTransform>(fixture.bind),
            fixture.clip,
            fixture.budget);
        if (const auto* diagnostic =
                clip.validateJobs(core::ArrayView<renderer::GpuAnimationJob>(fixture.jobs),
                    fixture.history.size(),
                    fixture.batch,
                    fixture.budget))
            throw std::runtime_error(diagnostic);
        tests::VulkanHeadlessRuntime runtime;
        tests::animationCheck(
            runtime.runtime() && runtime.runtime()->valid(), "Native Vulkan unavailable");
        NativePoseProbe probe(*runtime.runtime());
        probe.run(clip, fixture, argv[1], argc == 3 ? argv[2] : argv[1]);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
