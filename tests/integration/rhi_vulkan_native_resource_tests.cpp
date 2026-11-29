#include "core/memory/cpu_allocator.h"
#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/backends/vulkan/vulkan_device.h"
#include "rhi/backends/vulkan/vulkan_native_commands.h"
#include "rhi/backends/vulkan/vulkan_resource_registry.h"
#include "rhi/backends/vulkan/vulkan_runtime.h"
#include "rhi/frontend/pipeline/pipeline_state_copy.h"
#include "rhi/semantics/vulkan_device_capability_query.h"
#include "tests/fixtures/descriptor_liveness_contract.h"
#include "tests/fixtures/device_idle_failure_fixture.h"
#include "tests/fixtures/generated_shader_package_fixture.h"
#include "tests/fixtures/recorded_resource_state_checks.h"
#include "tests/fixtures/resource_identity_contract.h"
#include "tests/fixtures/sampled_depth_descriptor_contract.h"
#include "tests/fixtures/vulkan_headless_runtime.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace {

void verifyRegistryOwnerRetirement()
{
    using namespace arp;
    using namespace arp::rhi_vulkan;

    class NodeMemory final : public std::pmr::memory_resource {
    public:
        std::size_t bytes = 0;
        bool fail = false;

    private:
        void* do_allocate(std::size_t size, std::size_t alignment) override
        {
            if (fail)
                throw std::bad_alloc();
            auto* result = core::defaultCpuMemoryResource().allocate(size, alignment);
            bytes += size;
            return result;
        }

        void do_deallocate(void* pointer, std::size_t size, std::size_t alignment) override
        {
            assert(bytes >= size);
            bytes -= size;
            core::defaultCpuMemoryResource().deallocate(pointer, size, alignment);
        }

        bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override
        {
            return this == &other;
        }
    } memory;

    const auto registry = core::makeShared<VulkanRhiResourceRegistry>(&memory);
    // Native retention must not retain public IDs or registry nodes. No future
    // registration/sweep is allowed to be necessary for exact CPU retirement.
    const auto native = core::makeShared<VulkanRhiNativeResourcePayload>();
    rhi::BufferDesc desc;
    desc.sizeBytes = 64u;
    for (std::uint64_t id = 1; id <= 256; ++id) {
        auto buffer = createVulkanRhiBuffer({id}, desc, {}, native, registry);
        registry->registerResource({id}, native);
        registry->registerBufferObject({id}, *buffer);
        const auto nodeBytes = memory.bytes;
        assert(nodeBytes > 0u);
        registry->registerResource({id}, native);
        assert(memory.bytes == nodeBytes);
        assert(registry->bufferObjectMatches(*buffer));
        if (id == 1u) {
            const auto other = core::makeShared<VulkanRhiNativeResourcePayload>();
            const std::shared_ptr<VulkanRhiNativeResourcePayload> wrongOwner(other, native.get());
            const std::shared_ptr<VulkanRhiNativeResourcePayload> wrongAddress(native, other.get());
            VulkanRhiResourceRegistry::DrawReadScope scope;
            const auto observed = scope.observeRetained(*registry, {id}, native, false);
            assert(observed.buffer == buffer.get() && observed.resource == native.get());
            assert(!scope.observeRetained(*registry, {id}, wrongOwner, false).resource);
            assert(!scope.observeRetained(*registry, {id}, wrongAddress, false).resource);
        }
        buffer.reset();
        assert(memory.bytes == 0u);
        assert(!registry->observeResource({id}).resource);
        VulkanRhiResourceRegistry::DrawReadScope scope;
        assert(!scope.observeRetained(*registry, {id}, native, false).resource);
    }
    const auto failedRegistration = [&] {
        auto buffer = createVulkanRhiBuffer({512u}, desc, {}, native, registry);
        registry->registerResource(buffer->id(), native);
    };
    memory.fail = true;
    bool rejected = false;
    try {
        failedRegistration();
    } catch (const std::bad_alloc&) {
        rejected = true;
    }
    memory.fail = false;
    assert(rejected && memory.bytes == 0u);
    assert(!registry->payload({512u}));
    assert(native.use_count() == 1u);
}

// Exercise the real Vulkan descriptor consumer in both modes. Synthetic native
// storage establishes CPU contract evidence only; the graphics smoke is separate.
void verifyPreparedDescriptorConsumption(arp::rhi::GpuDevice& device)
{
    using namespace arp::rhi;
    for (auto mode : {CommandValidationMode::Runtime, CommandValidationMode::Full}) {
        auto arena = device.createDescriptorArena({"PreparedDescriptor", 3u, 3u}).takeValue();
        DescriptorLayoutDesc layout;
        layout.name = "PreparedDescriptor";
        layout.bindings.push_back({0u, DescriptorType::UniformBuffer, ShaderStage::Vertex});
        auto set = arena->allocateDescriptorSet({"PreparedDescriptor", layout}).takeValue();
        auto buffer = device
                          .createBuffer({"PreparedDescriptor",
                              256u,
                              ResourceUsage::UniformBuffer | ResourceUsage::CopyDst,
                              MemoryUsage::CpuToGpu,
                              ResourceState::ShaderRead})
                          .takeValue();
        assert(set && buffer);
        const DescriptorBindingWrite write{
            0u, DescriptorType::UniformBuffer, buffer->id(), DescriptorResourceKind::Buffer};
        assert(set->write(write).success);
        const auto consume = [&] {
            const char* state = nullptr;
            arp::rhi_vulkan::VulkanRhiResourceRegistry::DrawReadScope drawRead;
            for (unsigned slot = 0; slot < 2; ++slot) {
                const auto live = arp::rhi_vulkan::validateVulkanDescriptorConsumption(
                    *set, nullptr, state, mode, &drawRead);
                if (!live.success || state)
                    return false;
            }
            return true;
        };
        assert(consume());
        {
            auto encoder = device.createCommandEncoder({"PreparedWrongState"}).takeValue();
            assert(encoder->transition(*buffer, buffer->state(), ResourceState::CopyDst).ok());
            // Bind only checks resource validity. Consumption must also reject
            // the incompatible access and uncommitted foreign recording journal.
            assert(arp::rhi_vulkan::validateVulkanDescriptorBinding(*set, mode).success);
            assert(!consume());
        }
        assert(consume());
        buffer.reset(); // retained native storage cannot revive the public ID
        assert(!arp::rhi_vulkan::validateVulkanDescriptorBinding(*set, mode).success);
        assert(!consume());

        TextureDesc textureDesc{"PreparedTexture",
            {4u, 4u, 1u},
            TextureFormat::Rgba8Unorm,
            TextureUsage::Sampled,
            MemoryUsage::GpuOnly,
            ResourceState::ShaderRead};
        auto texture = device.createTexture(textureDesc).takeValue();
        assert(texture);
        TextureViewDesc viewDesc;
        viewDesc.format = textureDesc.format;
        viewDesc.usage = TextureUsage::Sampled;
        auto view = device.createTextureView(*texture, viewDesc).takeValue();
        DescriptorLayoutDesc imageLayout;
        imageLayout.name = "PreparedImage";
        imageLayout.bindings.push_back({0u, DescriptorType::SampledTexture, ShaderStage::Fragment});
        auto image = arena->allocateDescriptorSet({"PreparedImage", imageLayout}).takeValue();
        assert(image && view);
        assert(image
                ->write({0u,
                    DescriptorType::SampledTexture,
                    view->id(),
                    DescriptorResourceKind::TextureView})
                .success);
        const char* imageState = nullptr;
        const auto consumeImage = [&] {
            imageState = nullptr;
            arp::rhi_vulkan::VulkanRhiResourceRegistry::DrawReadScope drawRead;
            return arp::rhi_vulkan::validateVulkanDescriptorConsumption(
                *image, nullptr, imageState, mode, &drawRead);
        };
        assert(arp::rhi_vulkan::validateVulkanDescriptorBinding(*image, mode).success);
        // Fresh VkImages start Undefined: a prepared static shape never grants
        // shader access to an image whose content/state has not been established.
        assert(consumeImage().success);
        assert(imageState && std::string_view(imageState) == "RHI-VULKAN-DESCRIPTOR-TEXTURE-STATE");
        texture.reset();
        const auto orphan = consumeImage();
        assert(!orphan.success && orphan.diagnostics.find("RHI-DESCRIPTOR-PARENT-NOT-LIVE") == 0u);
        arena->reset();
        const auto stale = consumeImage();
        assert(!stale.success && stale.diagnostics.find("RHI-DESCRIPTOR-ALLOCATION-STALE") == 0u);
    }
}

// Missing-native candidate is rejection-only; it cannot simulate a successful
// backend pipeline. A failed bind must not publish its different layout.
class MissingNativeComputePipeline final : public arp::rhi::ComputePipeline {
public:
    explicit MissingNativeComputePipeline(const arp::rhi::PipelineLayout* layout) : layout_(layout)
    {}

    const arp::rhi::PipelineLayout* layout() const override { return layout_; }

    const arp::rhi::PipelineValidationReport& validationReport() const override { return report_; }

    const arp::rhi::ShaderReflectionDesc& shaderReflection() const override { return reflection_; }

    arp::rhi::ShaderSourceLanguage shaderSourceLanguage() const override
    {
        return arp::rhi::ShaderSourceLanguage::Slang;
    }

    bool backendFallbacksHiddenFromUpperLayer() const override { return true; }

    bool nativeHandleExposedToUpperLayer() const override { return false; }

private:
    const arp::rhi::PipelineLayout* layout_;
    arp::rhi::PipelineValidationReport report_;
    arp::rhi::ShaderReflectionDesc reflection_;
};

void verifySharedNativeView(arp::rhi::GpuDevice& device)
{
    using namespace arp::rhi;
    using namespace arp::rhi_vulkan;
    auto texture = device
                       .createTexture({"SharedNativeView",
                           {8u, 8u, 1u},
                           TextureFormat::Rgba8Unorm,
                           TextureUsage::Sampled,
                           MemoryUsage::GpuOnly,
                           ResourceState::ShaderRead})
                       .takeValue();
    assert(texture);
    auto view = device
                    .createTextureView(*texture,
                        {"SharedNativeView", TextureFormat::Rgba8Unorm, TextureUsage::Sampled})
                    .takeValue();
    assert(view);
    auto nativeView = vulkanRhiNativePayload(*view);
    const auto handle = nativeView->backendVulkanImageViewHandle();
    assert(handle != VK_NULL_HANDLE);
    std::weak_ptr<VulkanRhiNativeResourcePayload> retainedView = nativeView;
    DescriptorLayoutDesc layout;
    layout.name = "SharedNativeView";
    layout.bindings.push_back({0u, DescriptorType::SampledTexture, ShaderStage::Fragment});
    auto arena = device.createDescriptorArena({"SharedNativeView", 2u, 2u}).takeValue();
    assert(arena);
    auto a = arena->allocateDescriptorSet({"A", layout}).takeValue();
    auto b = arena->allocateDescriptorSet({"B", layout}).takeValue();
    assert(a && b);
    for (auto* set : {a.get(), b.get()}) {
        assert(
            set->write({0u,
                           DescriptorType::SampledTexture,
                           view->id(),
                           DescriptorResourceKind::TextureView})
                .success);
        assert(vulkanRhiNativePayload(*set)->backendVulkanDescriptorElementImageView(0u) == handle);
        assert(set->stats().writtenBindings == 1u);
    }
    nativeView.reset();
    view.reset();
    texture.reset();
    assert(!retainedView.expired());
    a.reset();
    assert(!retainedView.expired());
    b.reset();
    assert(retainedView.expired());
}

void verifyRecordedDescriptorStorage(arp::rhi::GpuDevice& device)
{
    using namespace arp::rhi;
    using namespace arp::rhi_vulkan;
    const auto baseline = device.memoryStats();
    DescriptorLayoutDesc layout;
    layout.name = "RecordedDescriptorStorage";
    layout.bindings.push_back({0u, DescriptorType::UniformBuffer, ShaderStage::Compute, 2u});
    layout.bindings.push_back({1u, DescriptorType::SampledTexture, ShaderStage::Compute});
    layout.bindings.push_back({2u, DescriptorType::Sampler, ShaderStage::Compute});
    auto arena = device.createDescriptorArena({"RecordedDescriptorStorage", 1u, 4u}).takeValue();
    auto set = arena->allocateDescriptorSet({"RecordedDescriptorStorage", layout}).takeValue();
    auto buffer = device
                      .createBuffer({"RecordedDescriptorBuffer",
                          256u,
                          ResourceUsage::UniformBuffer,
                          MemoryUsage::CpuToGpu,
                          ResourceState::ShaderRead})
                      .takeValue();
    auto arrayBuffer = device
                           .createBuffer({"RecordedArrayBuffer",
                               256u,
                               ResourceUsage::UniformBuffer,
                               MemoryUsage::CpuToGpu,
                               ResourceState::ShaderRead})
                           .takeValue();
    assert(set && buffer && arrayBuffer);
    std::weak_ptr<VulkanRhiNativeResourcePayload> observedArray =
        vulkanRhiNativePayload(*arrayBuffer);
    auto texture = device
                       .createTexture({"RecordedDescriptorTexture",
                           {8u, 8u, 1u},
                           TextureFormat::Rgba8Unorm,
                           TextureUsage::Sampled,
                           MemoryUsage::GpuOnly,
                           ResourceState::ShaderRead})
                       .takeValue();
    assert(texture);
    auto view =
        device
            .createTextureView(*texture,
                {"RecordedDescriptorView", TextureFormat::Rgba8Unorm, TextureUsage::Sampled})
            .takeValue();
    auto sampler = device.createSampler({"RecordedDescriptorSampler"}).takeValue();
    assert(view && sampler);
    std::weak_ptr<VulkanRhiNativeResourcePayload> observed = vulkanRhiNativePayload(*buffer);
    std::weak_ptr<VulkanRhiNativeResourcePayload> observedView = vulkanRhiNativePayload(*view);
    std::weak_ptr<VulkanRhiNativeResourcePayload> observedTexture =
        vulkanRhiNativePayload(*texture);
    std::weak_ptr<VulkanRhiNativeResourcePayload> observedSampler =
        vulkanRhiNativePayload(*sampler);
    assert(!observed.expired());
    assert(
        set->write(
               {0u, DescriptorType::UniformBuffer, buffer->id(), DescriptorResourceKind::Buffer})
            .success);
    DescriptorBindingWrite arrayWrite{
        0u, DescriptorType::UniformBuffer, arrayBuffer->id(), DescriptorResourceKind::Buffer};
    arrayWrite.arrayElement = 1u;
    assert(set->write(arrayWrite).success);
    assert(
        set->write({1u,
                       DescriptorType::SampledTexture,
                       view->id(),
                       DescriptorResourceKind::TextureView})
            .success);
    assert(set->write({2u, DescriptorType::Sampler, sampler->id(), DescriptorResourceKind::Sampler})
            .success);
    const auto nativeView = vulkanRhiNativePayload(*view)->backendVulkanImageViewHandle();
    auto firstStorage = vulkanRhiNativePayload(*set);
    assert(firstStorage && firstStorage->backendVulkanDescriptorElementImageView(2u) == nativeView);
    auto secondArena = device.createDescriptorArena({"SharedView", 1u, 4u}).takeValue();
    auto secondSet = secondArena->allocateDescriptorSet({"SharedView", layout}).takeValue();
    assert(secondSet
            ->write({1u,
                DescriptorType::SampledTexture,
                view->id(),
                DescriptorResourceKind::TextureView})
            .success);
    assert(vulkanRhiNativePayload(*secondSet)->backendVulkanDescriptorElementImageView(2u)
        == nativeView);
    firstStorage.reset();
    secondSet.reset();
    secondArena.reset();
    assert(set->stats().writtenBindings == 4u);
    auto encoder = device.createCommandEncoder({"RecordedDescriptorStorage"}).takeValue();
    auto pass = encoder->beginComputePass({"RecordedDescriptorStorage"});
    assert(pass && !pass.value()->bindDescriptorSet(0u, *set).ok());
    // Exercise ownership itself; no pipeline-less descriptor bind is executable.
    assert(!vulkanRhiCommandPayload(*encoder)->retainResource(vulkanRhiNativePayload(*set)));
    assert(pass.value()->end().ok());
    auto commands = encoder->finish();
    assert(commands);
    buffer.reset();
    arrayBuffer.reset();
    view.reset();
    texture.reset();
    sampler.reset();
    set.reset();
    arena.reset();
    assert(!observed.expired());
    assert(!observedArray.expired());
    assert(!observedView.expired() && !observedTexture.expired() && !observedSampler.expired());
    assert(device.memoryStats().allocatedBytes == baseline.allocatedBytes + 512u + 8u * 8u * 4u);
    std::move(pass).takeValue().reset();
    encoder.reset();
    assert(!observed.expired());
    std::move(commands).takeValue().reset(); // discard without submission; no GPU runtime claim
    assert(observed.expired());
    assert(observedArray.expired());
    assert(observedView.expired() && observedTexture.expired() && observedSampler.expired());
    assert(device.memoryStats().allocatedBytes == baseline.allocatedBytes);
    assert(device.memoryStats().liveResourceCount == baseline.liveResourceCount);

    // A changed native write must not mutate a recorded descriptor version.
    // Releasing a discarded command restores the exclusive rewrite permission.
    layout.bindings.resize(1u);
    layout.bindings[0].arrayCount = 1u;
    arena = device.createDescriptorArena({"RecordedRewrite", 1u, 1u}).takeValue();
    set = arena->allocateDescriptorSet({"RecordedRewrite", layout}).takeValue();
    auto first = device
                     .createBuffer({"RecordedFirst",
                         256u,
                         ResourceUsage::UniformBuffer,
                         MemoryUsage::CpuToGpu,
                         ResourceState::ShaderRead})
                     .takeValue();
    auto second = device
                      .createBuffer({"RecordedSecond",
                          256u,
                          ResourceUsage::UniformBuffer,
                          MemoryUsage::CpuToGpu,
                          ResourceState::ShaderRead})
                      .takeValue();
    assert(set && first && second);
    assert(
        set->write({0u, DescriptorType::UniformBuffer, first->id(), DescriptorResourceKind::Buffer})
            .success);
    encoder = device.createCommandEncoder({"RecordedRewrite"}).takeValue();
    pass = encoder->beginComputePass({"RecordedRewrite"});
    const auto bound = pass.value()->bindDescriptorSet(0u, *set);
    assert(!bound.ok());
    assert(!vulkanRhiCommandPayload(*encoder)->retainResource(vulkanRhiNativePayload(*set)));
    const auto revision = set->contentRevision();
    for (unsigned retry = 0; retry < 3u; ++retry) {
        const auto rejected = set->write(
            {0u, DescriptorType::UniformBuffer, second->id(), DescriptorResourceKind::Buffer});
        assert(!rejected.success
            && rejected.diagnostics.find("RHI-DESCRIPTOR-RECORDED-STORAGE-IN-USE") == 0u);
        assert(set->contentRevision() == revision && set->validateBinding(0u).success);
    }
    assert(encoder->recordedCommandCount() >= bound.recordedCommandCount());
    assert(pass.value()->end().ok());
    commands = encoder->finish();
    observed = vulkanRhiNativePayload(*first);
    first.reset();
    std::move(pass).takeValue().reset();
    encoder.reset();
    assert(!observed.expired());
    std::move(commands).takeValue().reset();
    assert(
        set->write(
               {0u, DescriptorType::UniformBuffer, second->id(), DescriptorResourceKind::Buffer})
            .success);
    assert(set->contentRevision() > revision && observed.expired());
    second.reset();
    set.reset();
    arena.reset();
    assert(device.memoryStats().allocatedBytes == baseline.allocatedBytes);
    assert(device.memoryStats().liveResourceCount == baseline.liveResourceCount);
    std::puts("DescriptorRecordedStorage/1 Vulkan synthetic ownership/rewrite/discard: PASS");
}

std::pmr::string readText(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    std::ostringstream stream;
    stream << file.rdbuf();
    return arp::core::toPmrString(stream.str());
}

std::filesystem::path projectRoot()
{
#if defined(ARP_SOURCE_DIR)
    return std::filesystem::path(ARP_SOURCE_DIR);
#else
    auto current = std::filesystem::current_path();
    while (!current.empty()) {
        if (std::filesystem::exists(current / "CMakeLists.txt")
            && std::filesystem::exists(current / "src" / "rhi")) {
            return current;
        }
        const auto parent = current.parent_path();
        if (parent == current) {
            break;
        }
        current = parent;
    }
    return std::filesystem::current_path();
#endif
}

void assertNativeResourcesUseVma()
{
    const auto root = projectRoot();
    const auto commandContracts = readText(root / "src" / "rhi" / "gpu_commands.h");
    const auto resourceContracts = readText(root / "src" / "rhi" / "gpu_resources.h");
    const auto pipelineContracts = readText(root / "src" / "rhi" / "gpu_pipeline.h");
    const auto source =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_native_resources.cpp");
    const auto graphicsCommandSource =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_native_commands.cpp");
    const auto graphicsPassSource =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_graphics_pass.cpp");
    const auto nativeCommandSource =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_native_commands.cpp");
    const auto pipelineSource =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_native_resources.cpp");
    assert(commandContracts.find("bindVertexBuffer") != std::pmr::string::npos);
    assert(commandContracts.find("bindIndexBuffer") != std::pmr::string::npos);
    assert(commandContracts.find("PushConstantsDesc") != std::pmr::string::npos);
    assert(commandContracts.find("const void* data") != std::pmr::string::npos);
    assert(resourceContracts.find("cubeCompatible") != std::pmr::string::npos);
    assert(resourceContracts.find("TextureCube") != std::pmr::string::npos);
    assert(pipelineContracts.find("VertexAttributeDesc") != std::pmr::string::npos);
    assert(pipelineContracts.find("vertexBuffers") != std::pmr::string::npos);
    assert(source.find("allocator_->createBuffer") != std::pmr::string::npos);
    assert(source.find("allocator_->createImage") != std::pmr::string::npos);
    assert(graphicsCommandSource.find("allocator->createBuffer") != std::pmr::string::npos);
    assert(source.find("vkAllocateMemory") == std::pmr::string::npos);
    assert(source.find("vkBindBufferMemory") == std::pmr::string::npos);
    assert(source.find("vkBindImageMemory") == std::pmr::string::npos);
    assert(source.find("vkGetBufferMemoryRequirements") == std::pmr::string::npos);
    assert(source.find("vkGetImageMemoryRequirements") == std::pmr::string::npos);
    assert(source.find("vkFreeMemory") == std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkAllocateMemory") == std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkBindBufferMemory") == std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkGetBufferMemoryRequirements") == std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkMapMemory") == std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkUnmapMemory") == std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkFreeMemory") == std::pmr::string::npos);
    assert(graphicsCommandSource.find("kScratchIndexCapacityBytes") != std::pmr::string::npos);
    assert(graphicsCommandSource.find("4u * 1024u * 1024u") != std::pmr::string::npos);
    assert(graphicsCommandSource.find("kScratchIndexCapacity = 4096") == std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkCmdBindVertexBuffers") != std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkCmdBindIndexBuffer") != std::pmr::string::npos);
    assert(graphicsCommandSource.find("vkCmdPushConstants") != std::pmr::string::npos);
    assert(graphicsCommandSource.find("boundGraphicsPipelineLayout") != std::pmr::string::npos);
    assert(graphicsPassSource.find("std::uint32_t setIndex") != std::pmr::string::npos);
    assert(graphicsPassSource.find(
               "recordDescriptorSetBind(\n                *descriptorSet, setIndex")
        != std::pmr::string::npos);
    assert(
        nativeCommandSource.find(
            "recordDescriptorSetBind(\n    const VulkanRhiNativeResourcePayload& descriptorSet,\n    std::uint32_t setIndex")
        != std::pmr::string::npos);
    assert(nativeCommandSource.find("cmdBindDescriptorSets(\n        impl_->commandBuffer")
        != std::pmr::string::npos);
    assert(nativeCommandSource.find("setIndex,\n        1") != std::pmr::string::npos);
    assert(nativeCommandSource.find("bytesPerPixelForVulkanCopy") != std::pmr::string::npos);
    assert(nativeCommandSource.find("desc.bytesPerRow / texelBytes") != std::pmr::string::npos);
    assert(pipelineSource.find("VkVertexInputBindingDescription") != std::pmr::string::npos);
    assert(pipelineSource.find("VkVertexInputAttributeDescription") != std::pmr::string::npos);
    assert(pipelineSource.find("maxDescriptorSetIndex") != std::pmr::string::npos);
    assert(pipelineSource.find("for (std::uint32_t setIndex = 0") != std::pmr::string::npos);
    assert(pipelineSource.find("setSlot.set == setIndex") != std::pmr::string::npos);
}

void assertNativeDescriptorWritesTrackTextureViewsAndSamplers()
{
    const auto root = projectRoot();
    const auto nativeResources =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_native_resources.h");
    const auto descriptorSource =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_descriptors.cpp");
    const auto deviceSource =
        readText(root / "src" / "rhi" / "backends" / "vulkan" / "vulkan_device.cpp");

    assert(nativeResources.find("backendVulkanSamplerHandle") != std::pmr::string::npos);
    assert(nativeResources.find("backendVulkanTextureViewDesc") != std::pmr::string::npos);
    assert(descriptorSource.find("DescriptorResourceKind::Sampler") != std::pmr::string::npos);
    assert(descriptorSource.find("backendVulkanSamplerHandle") != std::pmr::string::npos);
    assert(descriptorSource.find("VK_IMAGE_VIEW_TYPE_CUBE") != std::pmr::string::npos);
    assert(descriptorSource.find("backendVulkanTextureViewDesc") != std::pmr::string::npos);
    assert(descriptorSource.find("viewDesc.baseMipLevel") != std::pmr::string::npos);
    assert(descriptorSource.find("viewDesc.arrayLayerCount") != std::pmr::string::npos);
    assert(descriptorSource.find("VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL")
        != std::pmr::string::npos);
    assert(descriptorSource.find("native descriptor sampler writes are not implemented")
        == std::pmr::string::npos);
    assert(deviceSource.find("resourceRegistry_->payload(texture.id())") != std::pmr::string::npos);
    assert(deviceSource.find("NativeTextureViewPayload") != std::pmr::string::npos);
    assert(deviceSource.find("resourceRegistry_->registerResource(sampler->id()")
        != std::pmr::string::npos);
}

arp::rhi::semantics::vulkan::VulkanDeviceCapabilitySnapshot
makeBackendLocalVulkanCapabilitySnapshot()
{
    arp::rhi::semantics::vulkan::VulkanDeviceCapabilitySnapshot snapshot;
    snapshot.queriedFromNativeDevice = true;
    snapshot.queriedExtendedFeatures = true;
    snapshot.maxPushConstantSizeBytes = 256;
    snapshot.supportsDescriptorIndexing = true;
    snapshot.supportsTimelineSynchronization = true;
    snapshot.supportsSecondaryCommandBuffers = true;
    snapshot.queueFamilyCount = 2;
    snapshot.hasDeviceLocalMemory = true;
    snapshot.hasHostVisibleMemory = true;
    return snapshot;
}

arp::core::UniquePtr<arp::rhi::GpuDevice> createSyntheticVulkanDevice(
    const std::pmr::string& label, std::uint64_t memoryBudgetBytes)
{
    const auto snapshot = makeBackendLocalVulkanCapabilitySnapshot();
    arp::rhi_vulkan::VulkanRhiRuntimeDesc runtimeDesc;
    runtimeDesc.label = label + "Runtime";
    runtimeDesc.enableSyntheticRuntime = true;
    runtimeDesc.nativeHandlesPrivate = true;
    runtimeDesc.queueFamilyCount = snapshot.queueFamilyCount;
    runtimeDesc.hasDeviceLocalMemory = snapshot.hasDeviceLocalMemory;
    runtimeDesc.hasHostVisibleMemory = snapshot.hasHostVisibleMemory;
    const auto runtime = arp::rhi_vulkan::createVulkanRhiRuntime(runtimeDesc).takeValue();
    assert(runtime);

    arp::rhi_vulkan::VulkanRhiDeviceDesc desc;
    desc.label = label;
    desc.capabilityContract =
        arp::rhi::semantics::vulkan::buildVulkanNativeCapabilityContract(snapshot);
    desc.memoryBudgetBytes = memoryBudgetBytes;
    desc.enableVmaAllocator = true;
    desc.runtime = runtime;
    desc.requireNativeResourceAllocation = true;
    // This synthetic fixture uploads 700 KiB at a time and verifies reuse of
    // one 1 MiB page. Declare its budget rather than relying on device defaults.
    desc.uploadStagingPageSizeBytes = 1024u * 1024u;
    desc.uploadStagingMaxPageCount = 1u;

    const auto report = arp::rhi_vulkan::describeVulkanRhiDevice(desc);
    assert(report.success);
    return arp::rhi_vulkan::createVulkanRhiDevice(desc).takeValue();
}

void assertSyntheticVulkanResourceDestructionReleasesBudget()
{
    auto device = createSyntheticVulkanDevice("RHIVulkanResourceLifetime", 512u * 1024u);
    assert(device);

    for (int frame = 0; frame < 4; ++frame) {
        {
            auto transientTexture =
                device
                    ->createTexture({
                        "FrameTransientColor",
                        {256, 256, 1},
                        arp::rhi::TextureFormat::Rgba8Unorm,
                        arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Sampled,
                        arp::rhi::MemoryUsage::Transient,
                        arp::rhi::ResourceState::Undefined,
                    })
                    .takeValue();
            auto transientBuffer = device
                                       ->createBuffer({
                                           "FrameTransientStorage",
                                           16u * 1024u,
                                           arp::rhi::ResourceUsage::StorageBuffer,
                                           arp::rhi::MemoryUsage::Transient,
                                           arp::rhi::ResourceState::Undefined,
                                       })
                                       .takeValue();
            assert(transientTexture);
            assert(transientBuffer);

            const auto liveStats = device->memoryStats();
            assert(liveStats.allocatedBytes >= ((256u * 256u * 4u) + (16u * 1024u)));
            assert(liveStats.liveResourceCount == 2u);
        }

        const auto releasedStats = device->memoryStats();
        assert(releasedStats.allocatedBytes == 0u);
        assert(releasedStats.liveResourceCount == 0u);
    }
}

void assertVulkanUploadStagingRetiresCompletedFrameSerials()
{
    auto device =
        createSyntheticVulkanDevice("RHIVulkanUploadStagingFrameSerials", 64u * 1024u * 1024u);
    assert(device);

    auto upload = device
                      ->createBuffer({
                          "FrameUploadSource",
                          700u * 1024u,
                          arp::rhi::ResourceUsage::CopySrc,
                          arp::rhi::MemoryUsage::CpuToGpu,
                          arp::rhi::ResourceState::CopySrc,
                      })
                      .takeValue();
    auto destination = device
                           ->createBuffer({
                               "FrameUploadDestination",
                               700u * 1024u,
                               arp::rhi::ResourceUsage::CopyDst,
                               arp::rhi::MemoryUsage::GpuOnly,
                               arp::rhi::ResourceState::CopyDst,
                           })
                           .takeValue();
    assert(upload);
    assert(destination);

    for (std::uint64_t frameSerial = 1; frameSerial <= 9; ++frameSerial) {
        auto encoder = device->createCommandEncoder({"FrameSerialUpload"}).takeValue();
        assert(encoder);
        auto transfer = encoder->beginTransferPass({"FrameSerialUpload"});
        assert(transfer);
        const auto uploaded = transfer.value()->uploadBuffer({
            "FrameSerialUpload",
            upload->id(),
            destination->id(),
            700u * 1024u,
            arp::rhi::StagingIntent::Upload,
            true,
            frameSerial,
        });
        assert(uploaded.ok());
        assert(transfer.value()->end().ok());
        auto commands = encoder->finish();
        assert(commands);
        assert(device->queue().submit(*commands.value()).success);
    }

    const auto nativeStats = arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device);
    assert(nativeStats.nativeUploadStagingPoolPageCount == 1u);
    assert(nativeStats.nativeUploadStagingPeakBytes <= 1024u * 1024u);
}

void assertVulkanCommandBufferRetainsStylizedRenderPassBudget()
{
    auto device =
        createSyntheticVulkanDevice("RHIVulkanStylizedRenderPassBudget", 64u * 1024u * 1024u);
    assert(device);

    auto color = device
                     ->createTexture({
                         "StylizedGraphColor",
                         {320u, 180u, 1u},
                         arp::rhi::TextureFormat::Rgba8Unorm,
                         arp::rhi::TextureUsage::RenderAttachment,
                         arp::rhi::MemoryUsage::GpuOnly,
                         arp::rhi::ResourceState::ColorAttachment,
                     })
                     .takeValue();
    assert(color);

    auto encoder = device->createCommandEncoder({"StylizedGraphRenderPassBudget"}).takeValue();
    assert(encoder);

    constexpr std::uint32_t stylizedVisiblePassBudget = 12u;
    for (std::uint32_t index = 0; index < stylizedVisiblePassBudget; ++index) {
        arp::rhi::RenderPassDesc passDesc;
        passDesc.label = "StylizedGraphPass";
        passDesc.colorAttachments.push_back({
            "StylizedGraphColor",
            color->id(),
            color->desc().format,
            arp::rhi::LoadOp::Load,
            arp::rhi::StoreOp::Store,
        });
        auto pass = encoder->beginRenderPass(passDesc);
        assert(pass);
        const auto ended = pass.value()->end();
        assert(ended.ok());
    }

    auto commands = encoder->finish();
    assert(commands);
    assert(commands.value()->commandCount() >= stylizedVisiblePassBudget * 2u);
}

void verifyNativeGraphicsBindingCommit()
{
    using namespace arp;
    using namespace rhi;
    using namespace rhi_vulkan;
    tests::VulkanHeadlessRuntime local, foreign;
    const auto makeDevice = [](const auto& runtime) {
        VulkanRhiDeviceDesc desc;
        desc.runtime = runtime;
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(runtime->physicalDevice(), &properties);
        rhi::semantics::vulkan::VulkanDeviceCapabilitySnapshot facts;
        facts.queriedFromNativeDevice = true;
        facts.maxPushConstantSizeBytes = properties.limits.maxPushConstantsSize;
        desc.capabilityContract =
            rhi::semantics::vulkan::buildVulkanNativeCapabilityContract(facts);
        desc.memoryBudgetBytes = 4u * 1024u * 1024u;
        return createVulkanRhiDevice(desc).takeValue();
    };
    auto a = makeDevice(local.runtime()), b = makeDevice(foreign.runtime());
    assert(
        a && b && !local.runtime()->syntheticRuntime() && !foreign.runtime()->syntheticRuntime());
    auto shader = rhi::test::GeneratedShaderPackageFixture::nullHiddenFrame();
    PipelineLayoutDesc layoutDesc;
    DescriptorLayoutDesc setDesc;
    setDesc.name = "Local";
    setDesc.bindings = {
        {0u, DescriptorType::UniformBuffer, ShaderStage::Vertex | ShaderStage::Fragment}};
    layoutDesc.descriptorLayouts = {setDesc};
    layoutDesc.descriptorSets = {{0u, "Local"}};
    layoutDesc.pushConstantRanges = {{ShaderStage::Vertex | ShaderStage::Fragment, 0u, 64u}};
    auto layoutA = a->createPipelineLayout(layoutDesc).takeValue();
    layoutDesc.descriptorLayouts[0].name = layoutDesc.descriptorSets[0].layoutName = "Foreign";
    auto layoutB = b->createPipelineLayout(layoutDesc).takeValue();
    RenderPipelineDesc pipelineDesc;
    pipelineDesc.layout = layoutA.get();
    pipelineDesc.shaderPackage = &shader;
    pipelineDesc.vertexShader = shader.entrypoints[0];
    pipelineDesc.fragmentShader = shader.entrypoints[1];
    pipelineDesc.colorFormat = TextureFormat::Rgba8Unorm;
    pipelineDesc.hasViewport = pipelineDesc.hasScissor = true;
    pipelineDesc.viewport = {0, 0, 8, 8, 0, 1};
    pipelineDesc.scissor = {0, 0, 8, 8};
    auto pipelineA = a->createRenderPipeline(pipelineDesc).takeValue();
    auto sibling = a->createRenderPipeline(pipelineDesc).takeValue();
    auto separateLayout = a->createPipelineLayout(layoutA->desc()).takeValue();
    pipelineDesc.layout = separateLayout.get();
    auto separate = a->createRenderPipeline(pipelineDesc).takeValue();
    pipelineDesc.layout = layoutB.get();
    auto pipelineB = b->createRenderPipeline(pipelineDesc).takeValue();
    assert(pipelineA && sibling && separate && pipelineB);
    auto color = a->createTexture({"Commit",
                                      {8u, 8u, 1u},
                                      TextureFormat::Rgba8Unorm,
                                      TextureUsage::RenderAttachment,
                                      MemoryUsage::GpuOnly,
                                      ResourceState::ColorAttachment})
                     .takeValue();
    auto buffer = a->createBuffer({"Commit",
                                      256u,
                                      ResourceUsage::UniformBuffer,
                                      MemoryUsage::CpuToGpu,
                                      ResourceState::ShaderRead})
                      .takeValue();
    auto arena = a->createDescriptorArena({"Commit", 1u, 1u}).takeValue();
    auto set = arena->allocateDescriptorSet({"Commit", setDesc}).takeValue();
    assert(
        set->write(
               {0u, DescriptorType::UniformBuffer, buffer->id(), DescriptorResourceKind::Buffer})
            .success);
    const std::array<std::uint16_t, 3> indices{0, 1, 2};
    auto index = a->createBuffer({"Commit.Index",
                                     sizeof(indices),
                                     ResourceUsage::IndexBuffer | ResourceUsage::CopyDst,
                                     MemoryUsage::CpuToGpu,
                                     ResourceState::ShaderRead})
                     .takeValue();
    assert(index
        && a->writeIndexBuffer(
            *index, indices.data(), sizeof(indices), IndexFormat::Uint16, indices.size()));
    CommandEncoderDesc encoderDesc{"Commit"};
    encoderDesc.maxResourceOwners = 8u;
    encoderDesc.maxIndexContentObservations = 1u;
    encoderDesc.maxIndexContentMetadataBytes =
        CommandEncoderDesc::indexContentMetadataBytesRequired(1u);
    auto encoder = a->createCommandEncoder(encoderDesc).takeValue();
    RenderPassDesc passDesc;
    passDesc.colorAttachments.push_back(
        {"Commit", color->id(), TextureFormat::Rgba8Unorm, LoadOp::Clear, StoreOp::Store});
    auto pass = encoder->beginRenderPass(passDesc);
    assert(pass && pass.value()->setPipeline(*pipelineA));
    assert(pass.value()->bindDescriptorSet(0u, *set));
    const auto before = encoder->recordedCommandCount();
    const auto records =
        inspectVulkanRhiNativeResourceStats(*a).nativeGraphicsPipelineBindRecordCount;
    const auto owners = vulkanRhiNativePayload(*pipelineB).use_count();
    const auto rejected = pass.value()->setPipeline(*pipelineB);
    assert(!rejected
        && rejected.status().diagnosticIdView() == "RHI-VULKAN-NATIVE-PIPELINE-DEVICE-MISMATCH"
        && encoder->recordedCommandCount() == before
        && inspectVulkanRhiNativeResourceStats(*a).nativeGraphicsPipelineBindRecordCount == records
        && vulkanRhiNativePayload(*pipelineB).use_count() == owners);
    // Native A and frontend A must still agree; B's matching shader has a
    // differently named immutable descriptor layout and cannot accept this set.
    assert(pass.value()->bindDescriptorSet(0u, *set));
    const auto binds = [&] {
        return inspectVulkanRhiNativeResourceStats(*a).nativeDescriptorBindRecordCount;
    };
    const auto firstBind = binds();
    assert(pass.value()->setPipeline(*sibling) && pass.value()->bindDescriptorSet(0u, *set));
    assert(binds() == firstBind);
    assert(pass.value()->setPipeline(*separate) && pass.value()->bindDescriptorSet(0u, *set));
    assert(binds() == firstBind + 1u);
    assert(pass.value()->bindIndexBuffer(*index, IndexFormat::Uint16));
    const std::array<float, 16> push{};
    const auto stages =
        parseShaderReflectionPushConstantStages(shader.reflection.pushConstantStages);
    assert(stages);
    for (unsigned draw = 0; draw < 2; ++draw) {
        assert(pass.value()->pushConstants(*stages, 0, sizeof(push), push.data()));
        assert(pass.value()->drawIndexed(3u, 1u, 0u, 0, 0u));
    }
    assert(pass.value()->end());
    auto command = encoder->finish();
    assert(command);
    auto native = vulkanRhiCommandPayload(*command.value());
    core::pmr::String diagnostic;
    assert(native && native->submit(diagnostic));
    assert(native->waitSubmittedFenceUntil(
        std::chrono::steady_clock::now() + std::chrono::seconds(5), diagnostic));
    retireCompletedVulkanRhiSubmittedCommands(*a);
    std::puts(
        "VULKAN_GRAPHICS_BINDING_COMMIT_OK native A / foreign B rejected / A layout preserved / actual completion");
}

void measureRetention()
{
    using namespace arp;
    using namespace rhi_vulkan;
    tests::VulkanHeadlessRuntime native;
    assert(native.runtime() && native.runtime()->valid());
    VulkanRhiDeviceDesc deviceDesc;
    deviceDesc.label = "RetentionMeasurement";
    deviceDesc.runtime = native.runtime();
    deviceDesc.capabilityContract.backend = rhi::Backend::Vulkan;
    deviceDesc.memoryBudgetBytes = 1024u * 1024u;
    auto device = createVulkanRhiDevice(deviceDesc).takeValue();
    for (const std::uint32_t count : {256u, 1024u, 4096u}) {
        core::pmr::Vector<std::shared_ptr<VulkanRhiNativeResourcePayload>> owners;
        owners.reserve(count);
        for (std::uint32_t i = 0u; i < count; ++i)
            owners.push_back(core::makeShared<VulkanRhiNativeResourcePayload>());
        std::sort(owners.begin(), owners.end(), [](const auto& a, const auto& b) {
            return std::less<const VulkanRhiNativeResourcePayload*>{}(a.get(), b.get());
        });
        for (unsigned order = 0u; order < 3u; ++order) {
            rhi::CommandEncoderDesc desc{"RetentionMeasurement"};
            desc.maxResourceOwners = count;
            auto encoder = device->createCommandEncoder(desc).takeValue();
            auto payload = vulkanRhiCommandPayload(*encoder);
            const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
            const auto start = std::chrono::steady_clock::now();
            for (std::uint32_t i = 0u; i < count; ++i) {
                // Odd multiplier permutes every power-of-two fixture size.
                const auto index = order == 0u ? i
                    : order == 1u              ? count - 1u - i
                                               : (i * 4051u) % count;
                assert(!payload->retainResource(owners[index]));
            }
            const auto unique = std::chrono::steady_clock::now();
            for (std::uint32_t i = 0u; i < count; ++i)
                assert(!payload->retainResource(owners.back()));
            const auto repeated = std::chrono::steady_clock::now();
            assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
            std::printf(
                "RETENTION_METADATA count=%u order=%u unique_us=%lld repeat_us=%lld allocations=0\n",
                count,
                order,
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::microseconds>(unique - start).count()),
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::microseconds>(repeated - unique)
                        .count()));
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    verifyRegistryOwnerRetirement();
    if (argc == 2 && std::string_view(argv[1]) == "--graphics-binding-commit") {
        verifyNativeGraphicsBindingCommit();
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--retention-benchmark") {
        measureRetention();
        return 0; // CPU metadata measurement, never native execution evidence.
    }
    if (argc == 2 && std::string_view(argv[1]) == "--recorded-state-synthetic") {
        auto device = createSyntheticVulkanDevice("RecordedStateSynthetic", 1024u * 1024u);
        assert(device);
        arp::tests::checkRecordedResourceStates(*device, false);
        arp::tests::DeviceIdleFailureFixture::verify(
            *device, "RHI-VULKAN-IDLE-COMPLETION-NATIVE-RUNTIME");
        // Synthetic waitIdle has no native queue. Explicitly drain its already
        // complete metadata submissions before checking retained allocations.
        arp::rhi_vulkan::retireCompletedVulkanRhiSubmittedCommands(*device);
        assert(device->memoryStats().allocatedBytes == 0u);
        return 0; // Synthetic backend metadata only; no native GPU claim.
    }
    if (argc == 2
        && (std::string_view(argv[1]) == "--resource-identity"
            || std::string_view(argv[1]) == "--descriptor-liveness")) {
        auto local = createSyntheticVulkanDevice("IdentityLocal", 1024u * 1024u);
        auto foreign = createSyntheticVulkanDevice("IdentityForeign", 1024u * 1024u);
        assert(local && foreign);
        arp::tests::verifyForeignDescriptorResources(*local, *foreign);
        if (std::string_view(argv[1]) == "--descriptor-liveness") {
            verifyPreparedDescriptorConsumption(*local);
            arp::tests::verifySampledDepthDescriptors(*local);
            verifyRecordedDescriptorStorage(*local);
            arp::tests::verifyDescriptorWrapperLiveness(*local);
            using namespace arp::rhi;
            DescriptorLayoutDesc layout;
            layout.name = "VulkanStaleBind";
            layout.bindings.push_back({0u, DescriptorType::UniformBuffer, ShaderStage::Compute});
            auto arena = local->createDescriptorArena({"VulkanStaleBind", 1u, 1u}).takeValue();
            auto set = arena->allocateDescriptorSet({"VulkanStaleBind", layout}).takeValue();
            auto buffer = local
                              ->createBuffer({"VulkanStaleBind",
                                  256u,
                                  ResourceUsage::UniformBuffer,
                                  MemoryUsage::CpuToGpu,
                                  ResourceState::ShaderRead})
                              .takeValue();
            assert(set && buffer);
            assert(
                set->write({0u,
                               DescriptorType::UniformBuffer,
                               buffer->id(),
                               DescriptorResourceKind::Buffer})
                    .success);
            auto encoder = local->createCommandEncoder({"VulkanStaleBind"}).takeValue();
            auto pass = encoder->beginComputePass({"VulkanStaleBind"});
            assert(pass);
            const auto bound = pass.value()->bindDescriptorSet(0u, *set);
            assert(!bound.ok());
            const auto count = bound.recordedCommandCount();
            BoundDescriptorSlots observers;
            assert(observers.bindSet(0u, *set, nullptr, 0u).success);
            assert(
                set->write({0u,
                               DescriptorType::UniformBuffer,
                               buffer->id(),
                               DescriptorResourceKind::Buffer})
                    .success);
            assert(
                observers.validateLiveBindings().diagnostics.find("RHI-DESCRIPTOR-CONTENT-CHANGED")
                == 0u);
            assert(observers.bindSet(0u, *set, nullptr, 0u).success);
            buffer.reset();
            // Public bind still checks resource liveness before pipeline/native.
            const auto rejected = pass.value()->bindDescriptorSet(0u, *set);
            assert(!rejected.ok() && rejected.recordedCommandCount() == count);
            assert(rejected.status().diagnosticIdView().find("RHI-DESCRIPTOR-RESOURCE-NOT-LIVE")
                == 0u);
            assert(observers.validateLiveBindings().diagnostics.find(
                       "RHI-DESCRIPTOR-RESOURCE-NOT-LIVE")
                == 0u);
            set.reset();
            assert(
                observers.validateLiveBindings().diagnostics.find("RHI-DESCRIPTOR-OBJECT-NOT-LIVE")
                == 0u);
            assert(pass.value()->end().ok());
            assert(encoder->finish());
            std::puts("DescriptorResourceLiveness/1 Vulkan synthetic metadata: PASS");
        }
        std::puts("ResourceIdentity/1 Vulkan synthetic metadata (no native GPU): PASS");
        return 0;
    }
    assertNativeResourcesUseVma();
    assertNativeDescriptorWritesTrackTextureViewsAndSamplers();
    assertSyntheticVulkanResourceDestructionReleasesBudget();
    assertVulkanUploadStagingRetiresCompletedFrameSerials();
    assertVulkanCommandBufferRetainsStylizedRenderPassBudget();

    // Synthetic native metadata is a registry contract check, not GPU evidence.
    {
        auto identityLocal = createSyntheticVulkanDevice("IdentityLocal", 1024u * 1024u);
        auto identityForeign = createSyntheticVulkanDevice("IdentityForeign", 1024u * 1024u);
        assert(identityLocal && identityForeign);
        arp::tests::verifyForeignDescriptorResources(*identityLocal, *identityForeign);
    }

    const auto snapshot = makeBackendLocalVulkanCapabilitySnapshot();
    arp::rhi_vulkan::VulkanRhiRuntimeDesc runtimeDesc;
    runtimeDesc.label = "RHIVulkanNativeResourcesRuntime";
    runtimeDesc.enableSyntheticRuntime = true;
    runtimeDesc.nativeHandlesPrivate = true;
    runtimeDesc.queueFamilyCount = snapshot.queueFamilyCount;
    runtimeDesc.hasDeviceLocalMemory = snapshot.hasDeviceLocalMemory;
    runtimeDesc.hasHostVisibleMemory = snapshot.hasHostVisibleMemory;
    const auto runtime = arp::rhi_vulkan::createVulkanRhiRuntime(runtimeDesc).takeValue();
    assert(runtime);

    arp::rhi_vulkan::VulkanRhiDeviceDesc desc;
    desc.label = "RHIVulkanNativeResources";
    desc.capabilityContract =
        arp::rhi::semantics::vulkan::buildVulkanNativeCapabilityContract(snapshot);
    desc.memoryBudgetBytes = 64u * 1024u * 1024u;
    desc.enableVmaAllocator = true;
    desc.runtime = runtime;
    desc.requireNativeResourceAllocation = true;

    const auto report = arp::rhi_vulkan::describeVulkanRhiDevice(desc);
    assert(report.success);
    assert(report.nativeResourceAllocationAvailable);
    assert(!report.nativeHandleExposedToUpperLayer);

    auto device = arp::rhi_vulkan::createVulkanRhiDevice(desc).takeValue();
    assert(device);
    verifySharedNativeView(*device);

    auto buffer = device
                      ->createBuffer({
                          "NativeVertexUpload",
                          4096,
                          arp::rhi::ResourceUsage::VertexBuffer | arp::rhi::ResourceUsage::CopySrc
                              | arp::rhi::ResourceUsage::CopyDst,
                          arp::rhi::MemoryUsage::GpuOnly,
                          arp::rhi::ResourceState::Undefined,
                      })
                      .takeValue();
    auto uploadBuffer = device
                            ->createBuffer({
                                "NativeTransferUpload",
                                4096,
                                arp::rhi::ResourceUsage::CopySrc | arp::rhi::ResourceUsage::CopyDst,
                                arp::rhi::MemoryUsage::CpuToGpu,
                                arp::rhi::ResourceState::Undefined,
                            })
                            .takeValue();
    auto readbackBuffer =
        device
            ->createBuffer({
                "NativeTransferReadback",
                4096,
                arp::rhi::ResourceUsage::CopySrc | arp::rhi::ResourceUsage::CopyDst,
                arp::rhi::MemoryUsage::GpuToCpu,
                arp::rhi::ResourceState::Undefined,
            })
            .takeValue();
    const std::array<std::uint32_t, 3> indexData{0u, 1u, 2u};
    auto indexBuffer = device
                           ->createBuffer({"NativeExplicitIndices",
                               sizeof(indexData),
                               arp::rhi::ResourceUsage::IndexBuffer,
                               arp::rhi::MemoryUsage::CpuToGpu,
                               arp::rhi::ResourceState::ShaderRead})
                           .takeValue();
    assert(indexBuffer);
    device->writeBuffer(*indexBuffer, indexData.data(), sizeof(indexData)).requireSuccess();
    auto texture =
        device
            ->createTexture({
                "NativeColorTarget",
                {64, 64, 1},
                arp::rhi::TextureFormat::Rgba8Unorm,
                arp::rhi::TextureUsage::RenderAttachment | arp::rhi::TextureUsage::Storage
                    | arp::rhi::TextureUsage::CopySrc | arp::rhi::TextureUsage::CopyDst,
                arp::rhi::MemoryUsage::GpuOnly,
                arp::rhi::ResourceState::Undefined,
            })
            .takeValue();
    assert(buffer);
    assert(uploadBuffer);
    assert(readbackBuffer);
    assert(texture);
    assert(!buffer->allocation().nativeHandleExposed);
    assert(!uploadBuffer->allocation().nativeHandleExposed);
    assert(!readbackBuffer->allocation().nativeHandleExposed);
    assert(!texture->allocation().nativeHandleExposed);
    assert(buffer->allocation().backendFallbackHiddenFromUpperLayer);
    assert(uploadBuffer->allocation().backendFallbackHiddenFromUpperLayer);
    assert(readbackBuffer->allocation().backendFallbackHiddenFromUpperLayer);
    assert(texture->allocation().backendFallbackHiddenFromUpperLayer);

    auto arena = device
                     ->createDescriptorArena({
                         "NativeDescriptorArena",
                         2,
                         8,
                     })
                     .takeValue();
    assert(arena);
    arp::rhi::DescriptorLayoutDesc descriptorLayout;
    descriptorLayout.name = "NativeResourceSet";
    descriptorLayout.bindings.push_back({
        0,
        arp::rhi::DescriptorType::UniformBuffer,
        arp::rhi::ShaderStage::Vertex,
        1,
        false,
        false,
    });
    auto descriptorSet = arena
                             ->allocateDescriptorSet({
                                 "NativeResourceSet0",
                                 descriptorLayout,
                             })
                             .takeValue();
    assert(descriptorSet);
    assert(descriptorSet->allocation().success);
    assert(!descriptorSet->stats().nativeHandleExposedToUpperLayer);

    auto renderPipelineLayout = device->createPipelineLayout({}).takeValue();
    assert(renderPipelineLayout);
    arp::rhi::ShaderPackageDesc clearShader;
    clearShader.label = "NativeClear";
    clearShader.slangModulePath = "shaders/samples/clear.slang";
    clearShader.artifacts.spirvPath = "shaders/clear.spv";
    clearShader.artifacts.mslPath = "shaders/clear.metal";
    clearShader.artifacts.reflectionPath = "shaders/clear.reflection.yaml";
    clearShader.entrypoints.push_back({
        clearShader.slangModulePath,
        "vertexMain",
        arp::rhi::ShaderStage::Vertex,
        arp::rhi::ShaderSourceLanguage::Slang,
    });
    clearShader.entrypoints.push_back({
        clearShader.slangModulePath,
        "fragmentMain",
        arp::rhi::ShaderStage::Fragment,
        arp::rhi::ShaderSourceLanguage::Slang,
    });
    arp::rhi::RenderPipelineDesc renderPipelineDesc;
    renderPipelineDesc.label = "NativeClearPipeline";
    renderPipelineDesc.layout = renderPipelineLayout.get();
    renderPipelineDesc.shaderPackage = &clearShader;
    renderPipelineDesc.vertexShader = clearShader.entrypoints[0];
    renderPipelineDesc.fragmentShader = clearShader.entrypoints[1];
    renderPipelineDesc.colorFormat = arp::rhi::TextureFormat::Rgba8Unorm;
    renderPipelineDesc.hasViewport = true;
    renderPipelineDesc.viewport = {0.0f, 0.0f, 320.0f, 180.0f, 0.0f, 1.0f};
    renderPipelineDesc.hasScissor = true;
    renderPipelineDesc.scissor = {0, 0, 320, 180};
    auto renderPipeline = device->createRenderPipeline(renderPipelineDesc).takeValue();
    assert(renderPipeline);
    assert(!renderPipeline->nativeHandleExposedToUpperLayer());
    {
        // Compatibility checks use the same real native creation transaction.
        using namespace arp::rhi;
        using arp::rhi_vulkan::vulkanRhiRenderPassPipelineDiagnostic;
        std::shared_ptr<const arp::core::pmr::Vector<VertexBufferLayoutDesc>> vertexInputs;
        std::shared_ptr<const VertexInputConsumptionContract> vertexContract;
        RenderPassDesc pass;
        pass.colorAttachments.push_back({"Compatibility.Color", {}, TextureFormat::Rgba8Unorm});
        assert(!vulkanRhiRenderPassPipelineDiagnostic(
            *renderPipeline, pass, 0u, vertexInputs, vertexContract));
        assert(std::string_view(vulkanRhiRenderPassPipelineDiagnostic(
                   *renderPipeline, pass, 1u, vertexInputs, vertexContract))
            == "RHI-VULKAN-PIPELINE-SUBPASS-INDEX-MISMATCH");
        pass.colorAttachments[0].format = TextureFormat::Bgra8Unorm;
        assert(std::string_view(vulkanRhiRenderPassPipelineDiagnostic(
                   *renderPipeline, pass, 0u, vertexInputs, vertexContract))
            == "RHI-VULKAN-PIPELINE-RENDER-PASS-COLOR-FORMAT-MISMATCH");
        pass.colorAttachments[0].format = TextureFormat::Rgba8Unorm;
        pass.hasDepthStencilAttachment = true;
        pass.depthStencilAttachment.format = TextureFormat::D32Float;
        assert(std::string_view(vulkanRhiRenderPassPipelineDiagnostic(
                   *renderPipeline, pass, 0u, vertexInputs, vertexContract))
            == "RHI-VULKAN-PIPELINE-RENDER-PASS-ATTACHMENT-MISMATCH");

        auto definition = RenderPipelineStateCopy::copy(renderPipelineDesc);
        definition.subpassIndex = 1u;
        definition.renderPassCompatibility.colorAttachmentFormats = {
            TextureFormat::Rgba8Unorm, TextureFormat::Rgba16Float};
        definition.renderPassCompatibility.subpasses.resize(2u);
        definition.renderPassCompatibility.subpasses[0].colorAttachmentIndices = {1u};
        definition.renderPassCompatibility.subpasses[1].colorAttachmentIndices = {0u};
        definition.renderPassCompatibility.subpasses[1].inputAttachmentIndices = {1u};
        auto graphPipeline = device->createRenderPipeline(definition).takeValue();
        assert(graphPipeline);
        pass.hasDepthStencilAttachment = false;
        pass.colorAttachments[0].format = TextureFormat::Rgba16Float;
        pass.colorAttachments.push_back({"Compatibility.Other", {}, TextureFormat::Rgba8Unorm});
        pass.subpasses.resize(2u);
        pass.subpasses[0].colorAttachmentIndices = {0u};
        pass.subpasses[1].colorAttachmentIndices = {1u};
        pass.subpasses[1].inputAttachmentIndices = {0u};
        // Different physical indices, same corresponding attachment formats.
        assert(!vulkanRhiRenderPassPipelineDiagnostic(
            *graphPipeline, pass, 1u, vertexInputs, vertexContract));
        pass.subpasses[1].inputAttachmentIndices = {1u};
        assert(std::string_view(vulkanRhiRenderPassPipelineDiagnostic(
                   *graphPipeline, pass, 1u, vertexInputs, vertexContract))
            == "RHI-VULKAN-PIPELINE-SUBPASS-COMPATIBILITY-MISMATCH");
    }

    arp::rhi::DescriptorLayoutDesc computeDescriptorLayout;
    computeDescriptorLayout.name = "GiProbeSet";
    computeDescriptorLayout.bindings.push_back({
        0,
        arp::rhi::DescriptorType::StorageBuffer,
        arp::rhi::ShaderStage::Compute,
        1,
        false,
        false,
    });
    computeDescriptorLayout.bindings.push_back({
        1,
        arp::rhi::DescriptorType::StorageTexture,
        arp::rhi::ShaderStage::Compute,
        1,
        false,
        false,
    });
    arp::rhi::PipelineLayoutDesc computePipelineLayoutDesc;
    computePipelineLayoutDesc.descriptorLayouts.push_back(computeDescriptorLayout);
    computePipelineLayoutDesc.descriptorSets.push_back({0, "GiProbeSet"});
    auto computePipelineLayout =
        device->createPipelineLayout(computePipelineLayoutDesc).takeValue();
    assert(computePipelineLayout);
    arp::rhi::ShaderPackageDesc computeShader;
    computeShader.label = "NativeGiProbeUpdate";
    computeShader.slangModulePath = "shaders/stylized/global_illumination.slang";
    computeShader.artifacts.spirvPath = "shaders/global_illumination.spv";
    computeShader.artifacts.mslPath = "shaders/global_illumination.metal";
    computeShader.artifacts.reflectionPath = "shaders/global_illumination.reflection.yaml";
    computeShader.entrypoints.push_back({
        computeShader.slangModulePath,
        "GiProbeUpdate",
        arp::rhi::ShaderStage::Compute,
        arp::rhi::ShaderSourceLanguage::Slang,
    });
    computeShader.reflection.descriptorBindings.push_back({
        0,
        0,
        arp::rhi::DescriptorType::StorageBuffer,
        arp::rhi::ShaderStage::Compute,
        1,
    });
    computeShader.reflection.descriptorBindings.push_back({
        0,
        1,
        arp::rhi::DescriptorType::StorageTexture,
        arp::rhi::ShaderStage::Compute,
        1,
    });
    arp::rhi::ComputePipelineDesc computePipelineDesc;
    computePipelineDesc.label = "NativeGiProbeUpdatePipeline";
    computePipelineDesc.layout = computePipelineLayout.get();
    computePipelineDesc.shaderPackage = &computeShader;
    computePipelineDesc.computeShader = computeShader.entrypoints[0];
    auto computePipeline = device->createComputePipeline(computePipelineDesc).takeValue();
    assert(computePipeline);
    assert(!computePipeline->nativeHandleExposedToUpperLayer());
    auto computeDescriptorSet = arena
                                    ->allocateDescriptorSet({
                                        "NativeGiProbeSet0",
                                        computeDescriptorLayout,
                                    })
                                    .takeValue();
    assert(computeDescriptorSet);
    assert(computeDescriptorSet
            ->write({
                0,
                arp::rhi::DescriptorType::StorageBuffer,
                buffer->id(),
                arp::rhi::DescriptorResourceKind::Buffer,
            })
            .success);
    assert(computeDescriptorSet
            ->write({
                1,
                arp::rhi::DescriptorType::StorageTexture,
                texture->id(),
                arp::rhi::DescriptorResourceKind::TextureView,
            })
            .success);

    {
        auto noOwners = device->createCommandEncoder({"NoImplicitOwnerGrowth"}).takeValue();
        const auto native = arp::rhi_vulkan::vulkanRhiCommandPayload(*noOwners);
        const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
        const auto* rejected =
            native->retainResource(arp::rhi_vulkan::vulkanRhiNativePayload(*buffer));
        assert(rejected && std::string_view(rejected) == "RHI-RECORDING-RESOURCE-OWNER-CAPACITY");
        assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
    }
    arp::rhi::CommandEncoderDesc encoderDesc{"NativeCommandFrame"};
    auto indirectArgs = device
                            ->createBuffer({"IndirectDeclarationNegatives",
                                40u,
                                arp::rhi::ResourceUsage::IndirectBuffer,
                                arp::rhi::MemoryUsage::CpuToGpu,
                                arp::rhi::ResourceState::ShaderRead})
                            .takeValue();
    const arp::tests::BufferIdentityImpostor argsImpostor(*indirectArgs);
    encoderDesc.maxVertexBufferSlots = 1u;
    // Five buffer payloads, one texture, two pipelines and two descriptor versions.
    encoderDesc.maxResourceOwners = 5u + 1u + 2u + 2u;
    auto encoder = device->createCommandEncoder(encoderDesc).takeValue();
    assert(encoder);
    auto bufferBarrier = encoder->transition(
        *buffer, arp::rhi::ResourceState::Undefined, arp::rhi::ResourceState::CopySrc);
    assert(bufferBarrier.ok());
    auto uploadBarrier = encoder->transition(
        *uploadBuffer, arp::rhi::ResourceState::Undefined, arp::rhi::ResourceState::CopySrc);
    assert(uploadBarrier.ok());
    auto readbackBarrier = encoder->transition(
        *readbackBuffer, arp::rhi::ResourceState::Undefined, arp::rhi::ResourceState::CopyDst);
    assert(readbackBarrier.ok());
    auto textureBarrier = encoder->transition(
        *texture, arp::rhi::ResourceState::Undefined, arp::rhi::ResourceState::CopyDst);
    assert(textureBarrier.ok());
    auto transferPass = encoder->beginTransferPass({"NativeTransferPass"});
    assert(transferPass);
    assert(transferPass.value()
            ->copyBufferToBuffer({
                uploadBuffer->id(),
                readbackBuffer->id(),
                0,
                128,
                128,
            })
            .ok());
    assert(!transferPass.value()
            ->copyBufferToTexture({
                uploadBuffer->id(),
                texture->id(),
                0,
                128,
                64,
                {},
                {64, 64, 1},
            })
            .ok());
    assert(transferPass.value()
            ->copyBufferToTexture({
                uploadBuffer->id(),
                texture->id(),
                0,
                256,
                64,
                {},
                {64, 64, 1},
            })
            .ok());
    assert(transferPass.value()
            ->copyTextureToBuffer({
                texture->id(),
                readbackBuffer->id(),
                {},
                0,
                256,
                64,
                {64, 64, 1},
            })
            .ok());
    assert(transferPass.value()
            ->uploadBuffer({
                "NativeUpload",
                uploadBuffer->id(),
                buffer->id(),
                256,
                arp::rhi::StagingIntent::Upload,
                true,
            })
            .ok());
    assert(transferPass.value()
            ->readbackTexture({
                "NativeReadback",
                texture->id(),
                readbackBuffer->id(),
                256,
                arp::rhi::StagingIntent::Readback,
                true,
            })
            .ok());
    assert(transferPass.value()->end().ok());
    textureBarrier = encoder->transition(
        *texture, arp::rhi::ResourceState::CopyDst, arp::rhi::ResourceState::ColorAttachment);
    assert(textureBarrier.ok());
    auto renderPass = encoder->beginRenderPass({
        "NativeColorTarget",
        "NativeRenderPass",
        {
            {
                "NativeColorAttachment",
                texture->id(),
                arp::rhi::TextureFormat::Rgba8Unorm,
                arp::rhi::LoadOp::Clear,
                arp::rhi::StoreOp::Store,
            },
        },
    });
    assert(renderPass);
    const auto noPipeline = renderPass.value()->draw(3u, 1u, 0u, 0u);
    assert(!noPipeline
        && noPipeline.status().diagnosticIdView() == "RHI-VULKAN-DRAW-REQUIRES-PIPELINE");
    assert(renderPass.value()->setPipeline(*renderPipeline).ok());
    // The native single-subpass advance is a no-op; preserve the bound state.
    assert(renderPass.value()->nextSubpass().ok());
    assert(renderPass.value()->currentSubpassIndex() == 0u);
    assert(renderPass.value()->bindVertexBuffer(0u, argsImpostor).status().diagnosticIdView()
        == "RHI-VULKAN-VERTEX-BUFFER-IDENTITY");
    assert(renderPass.value()
               ->bindIndexBuffer(argsImpostor, arp::rhi::IndexFormat::Uint32)
               .status()
               .diagnosticIdView()
        == "RHI-VULKAN-INDEX-BUFFER-IDENTITY");
    const auto wrongVertexUsage = renderPass.value()->bindVertexBuffer(0u, *uploadBuffer);
    assert(!wrongVertexUsage
        && wrongVertexUsage.status().diagnosticIdView() == "RHI-VULKAN-VERTEX-BUFFER-USAGE");
    const auto invalidVertexOffset =
        renderPass.value()->bindVertexBuffer(0u, *buffer, buffer->desc().sizeBytes);
    assert(!invalidVertexOffset
        && invalidVertexOffset.status().diagnosticIdView() == "RHI-VULKAN-VERTEX-BUFFER-OFFSET");
    const auto beforeVertexCapacity = encoder->recordedCommandCount();
    const auto vertexCapacity = renderPass.value()->bindVertexBuffer(1u, *buffer);
    assert(!vertexCapacity
        && vertexCapacity.status().diagnosticIdView() == "RHI-VULKAN-VERTEX-BUFFER-SLOT");
    assert(encoder->recordedCommandCount() == beforeVertexCapacity);
    assert(renderPass.value()->bindVertexBuffer(0u, *buffer).ok());
    const auto beforeMissingIndex = arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device);
    const auto missingIndex = renderPass.value()->drawIndexed(3, 1, 0, 0, 0);
    assert(!missingIndex
        && missingIndex.status().diagnosticIdView()
            == "RHI-VULKAN-DRAW-INDEXED-REQUIRES-INDEX-BUFFER");
    const auto missingIndirectIndex =
        renderPass.value()->drawIndexedIndirect(*indirectArgs, 0u, 1u, 20u);
    assert(!missingIndirectIndex
        && missingIndirectIndex.status().diagnosticIdView()
            == "RHI-VULKAN-DRAW-INDEXED-REQUIRES-INDEX-BUFFER");
    assert(arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device).nativeBufferCreateCount
        == beforeMissingIndex.nativeBufferCreateCount);
    assert(!renderPass.value()->bindIndexBuffer(*buffer, arp::rhi::IndexFormat::Uint32));
    assert(!renderPass.value()->bindIndexBuffer(
        *indexBuffer, static_cast<arp::rhi::IndexFormat>(255)));
    assert(!renderPass.value()->bindIndexBuffer(*indexBuffer, arp::rhi::IndexFormat::Uint32, 1u));
    assert(renderPass.value()->bindIndexBuffer(*indexBuffer, arp::rhi::IndexFormat::Uint32).ok());
    const auto beforeIndirectNegatives = encoder->recordedCommandCount();
    const auto beforeIndirectNative = arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device);
    assert(renderPass.value()
               ->drawIndexedIndirect(argsImpostor, 0u, 1u, 20u)
               .status()
               .diagnosticIdView()
        == "RHI-VULKAN-INDIRECT-BUFFER-IDENTITY");
    assert(renderPass.value()
               ->drawIndexedIndirectCount(*indirectArgs, 0u, argsImpostor, 0u, 1u, 20u)
               .status()
               .diagnosticIdView()
        == "RHI-VULKAN-INDIRECT-BUFFER-IDENTITY");
    for (auto offset : {std::uint64_t{1u}, std::uint64_t{24u}, UINT64_MAX})
        assert(renderPass.value()
                   ->drawIndexedIndirect(*indirectArgs, offset, 1u, 20u)
                   .status()
                   .diagnosticIdView()
            == "RHI-INDIRECT-SEQUENCE-RANGE-INVALID");
    assert(renderPass.value()
               ->drawIndexedIndirect(*indirectArgs, 0u, 3u, 20u)
               .status()
               .diagnosticIdView()
        == "RHI-INDIRECT-SEQUENCE-RANGE-INVALID");
    for (auto offset : {std::uint64_t{1u}, std::uint64_t{40u}, UINT64_MAX})
        assert(renderPass.value()
                   ->drawIndexedIndirectCount(*indirectArgs, 0u, *indirectArgs, offset, 1u, 20u)
                   .status()
                   .diagnosticIdView()
            == "RHI-VULKAN-INDIRECT-COUNT-RANGE");
    assert(renderPass.value()
               ->drawIndexedIndirectCount(*indirectArgs, 0u, *indexBuffer, 0u, 1u, 20u)
               .status()
               .diagnosticIdView()
        == "RHI-VULKAN-INDIRECT-COUNT-RANGE");
    // This runtime is explicitly synthetic: declarations may be inspected,
    // but neither valid records nor its statistics authorize GPU execution.
    assert(!device->capabilities().features.indirectDraw);
    assert(!device->capabilities().features.multiDrawIndirectCount);
    assert(renderPass.value()
               ->drawIndexedIndirect(*indirectArgs, 0u, 1u, 20u)
               .status()
               .diagnosticIdView()
        == "RHI-VULKAN-INDIRECT-LOWERING-UNAVAILABLE");
    assert(renderPass.value()
               ->drawIndexedIndirect(*indirectArgs, 0u, 2u, 20u)
               .status()
               .diagnosticIdView()
        == "RHI-VULKAN-INDIRECT-LOWERING-UNAVAILABLE");
    assert(renderPass.value()
               ->drawIndexedIndirectCount(*indirectArgs, 0u, *indirectArgs, 0u, 1u, 20u)
               .status()
               .diagnosticIdView()
        == "RHI-VULKAN-INDIRECT-COUNT-LOWERING-UNAVAILABLE");
    assert(encoder->recordedCommandCount() == beforeIndirectNegatives);
    assert(
        arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device).nativeCommandBufferRecordCount
        == beforeIndirectNative.nativeCommandBufferRecordCount);
    const auto outOfRange = renderPass.value()->drawIndexed(3, 1, 1, 0, 0);
    assert(
        !outOfRange && outOfRange.status().diagnosticIdView() == "RHI-VULKAN-INDEX-BUFFER-RANGE");
    assert(renderPass.value()->drawIndexed(3, 1, 0, 0, 0).ok());
    const auto beforeRepeatedDraw = encoder->recordedCommandCount();
    assert(!renderPass.value()->drawIndexed(3, 1, 0, -1000, 0));
    assert(encoder->recordedCommandCount() == beforeRepeatedDraw);
    assert(renderPass.value()->drawIndexed(3, 1, 0, 0, 0).ok());
    assert(renderPass.value()->end().ok());
    auto computePass = encoder->beginComputePass({"NativeComputePass"});
    assert(computePass);
    const auto unbound = computePass.value()->bindDescriptorSet(0u, *computeDescriptorSet);
    assert(!unbound
        && unbound.status().diagnosticIdView().find("pipeline must be bound")
            != std::string_view::npos);
    assert(computePass.value()->setPipeline(*computePipeline).ok());
    const auto beforeBinding = encoder->recordedCommandCount();
    const auto beforeNativeBinding = arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device);
    const auto undeclared = computePass.value()->bindDescriptorSet(1u, *computeDescriptorSet);
    assert(!undeclared
        && undeclared.status().diagnosticIdView().find("slot is not declared")
            != std::string_view::npos);
    const auto wrongName = computePass.value()->bindDescriptorSet(0u, *descriptorSet);
    assert(!wrongName
        && wrongName.status().diagnosticIdView().find("layout name") != std::string_view::npos);
    MissingNativeComputePipeline missing(renderPipelineLayout.get());
    assert(!computePass.value()->setPipeline(missing));
    assert(encoder->recordedCommandCount() == beforeBinding);
    assert(arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device)
               .nativeDescriptorBindRecordCount
        == beforeNativeBinding.nativeDescriptorBindRecordCount);
    assert(computePass.value()->bindDescriptorSet(0, *computeDescriptorSet).ok());
    assert(computeDescriptorSet
            ->write({0u,
                arp::rhi::DescriptorType::StorageBuffer,
                buffer->id(),
                arp::rhi::DescriptorResourceKind::Buffer})
            .success);
    const auto changed = computePass.value()->dispatch(1u, 1u, 1u);
    assert(!changed
        && changed.status().diagnosticIdView().find("RHI-DESCRIPTOR-CONTENT-CHANGED") == 0u);
    assert(computePass.value()->bindDescriptorSet(0u, *computeDescriptorSet).ok());
    assert(computePass.value()->dispatch(1, 1, 1).ok());
    computeDescriptorSet.reset();
    const auto destroyed = computePass.value()->dispatch(1u, 1u, 1u);
    assert(!destroyed
        && destroyed.status().diagnosticIdView().find("RHI-DESCRIPTOR-OBJECT-NOT-LIVE") == 0u);
    assert(computePass.value()->end().ok());
    std::puts(
        "VULKAN_BINDING_COMMIT_OK missing-pipeline layout-slot name failed-pipeline content-revision object-loss");
    auto commandBuffer = encoder->finish();
    assert(commandBuffer);
    assert(commandBuffer.value()->commandCount() >= 16u);
    const auto submitted = device->queue().submit(*commandBuffer.value());
    assert(submitted.success);
    assert(submitted.submittedCommandCount == commandBuffer.value()->commandCount());

    auto swapchain = device
                         ->createSwapchain({
                             "NativeHiddenWindowSurface",
                             {320, 180},
                             arp::rhi::TextureFormat::Bgra8Unorm,
                             2,
                         })
                         .takeValue();
    assert(swapchain);
    const auto frame = swapchain->acquireNextFrame();
    assert(frame.success);
    const auto presented = swapchain->present(frame);
    assert(presented.success);
    const auto resized = swapchain->resize({400, 240});
    assert(resized.success);
    const auto resizedFrame = swapchain->acquireNextFrame();
    assert(resizedFrame.success);
    const auto resizedPresented = swapchain->present(resizedFrame);
    assert(resizedPresented.success);

    const auto nativeStats = arp::rhi_vulkan::inspectVulkanRhiNativeResourceStats(*device);
    assert(nativeStats.runtimeConnected);
    assert(nativeStats.nativeBufferCreateCount == 4u);
    assert(nativeStats.nativeImageCreateCount == 1u);
    assert(nativeStats.nativeMemoryAllocationCount >= 2u);
    assert(nativeStats.nativeDescriptorSetLayoutCreateCount >= 1u);
    assert(nativeStats.nativeDescriptorPoolCreateCount == 2u);
    assert(nativeStats.nativeDescriptorSetAllocateCount == 2u);
    assert(nativeStats.nativeDescriptorWriteCount >= 2u);
    assert(nativeStats.nativeDescriptorBindRecordCount == 2u);
    assert(nativeStats.nativeShaderModuleCreateCount >= 2u);
    assert(nativeStats.nativePipelineLayoutCreateCount >= 2u);
    assert(nativeStats.nativeRenderPipelineCreateCount == 2u);
    assert(nativeStats.nativeComputePipelineCreateCount == 1u);
    assert(nativeStats.nativeCommandPoolCreateCount >= 1u);
    assert(nativeStats.nativeCommandBufferAllocateCount >= 1u);
    assert(nativeStats.nativeCommandBufferBeginCount >= 1u);
    assert(nativeStats.nativeCommandBufferRecordCount >= commandBuffer.value()->commandCount());
    assert(nativeStats.nativeCommandBufferEndCount >= 1u);
    assert(nativeStats.nativeQueueSubmitCount == 1u);
    assert(nativeStats.nativeBufferBarrierRecordCount >= 3u);
    assert(nativeStats.nativeImageBarrierRecordCount >= 2u);
    assert(nativeStats.nativeBufferCopyRecordCount >= 2u);
    assert(nativeStats.nativeUploadStagingSliceCount >= 1u);
    assert(nativeStats.nativeUploadStagingPoolPageCount >= 1u);
    assert(nativeStats.nativeUploadStagingPeakBytes >= 256u);
    assert(nativeStats.nativeUploadStagingPoolBounded);
    assert(nativeStats.nativeUploadStagingHandlesHidden);
    assert(nativeStats.nativeBufferToImageCopyRecordCount == 1u);
    assert(nativeStats.nativeImageToBufferCopyRecordCount >= 2u);
    assert(nativeStats.nativeRenderAttachmentViewCreateCount == 1u);
    assert(nativeStats.nativeFramebufferCreateCount == 1u);
    assert(nativeStats.nativeRenderPassBeginRecordCount == 1u);
    assert(nativeStats.nativeGraphicsPipelineBindRecordCount == 1u);
    assert(nativeStats.nativeIndexedDrawRecordCount == 2u);
    assert(nativeStats.nativeRenderPassEndRecordCount == 1u);
    assert(nativeStats.nativeComputePipelineBindRecordCount == 1u);
    assert(nativeStats.backendDispatchRecordCount == 1u);
    assert(nativeStats.nativeExecutableDispatchRecordCount == 1u);
    assert(nativeStats.nativeSwapchainCreateCount >= 2u);
    assert(nativeStats.nativeSwapchainImageCount >= 2u);
    assert(nativeStats.nativeSwapchainAcquireCount == 2u);
    assert(nativeStats.nativeSwapchainPresentCount == 2u);
    assert(nativeStats.nativeSwapchainResizeCount == 1u);
    assert(nativeStats.backendSwapchainAcquireCount == 2u);
    assert(nativeStats.backendSwapchainPresentCount == 2u);
    assert(!nativeStats.hiddenWindowRenderOutputHashCaptured);
    assert(std::string_view(nativeStats.renderOutputEvidenceDiagnostic)
        == "RHI-OUTPUT-ORIGINAL-OBSERVATION-UNAVAILABLE");
    assert(nativeStats.renderOutputHashCaptureCount == 0u);
    assert(nativeStats.deterministicRenderOutputHash == 0u);
    assert(!nativeStats.renderOutputHashIncludesNativePresent);
    assert(nativeStats.nativeHandlesHiddenFromPublicApi);

    return 0;
}
