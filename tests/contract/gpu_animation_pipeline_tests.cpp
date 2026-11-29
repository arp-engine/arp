#include "renderer/animation/gpu_animation_pipelines.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/resource/resource_device_validation.h"
#include "rhi/gpu_device.h"

#if defined(ARP_GPU_ANIMATION_VULKAN_PIPELINE_TEST)
#include "tests/fixtures/vulkan_heap_owner_fixture.h"
#endif

#include <iostream>
#include <stdexcept>

namespace {
using namespace arp;

void check(bool value, const char* message)
{
    if (!value)
        throw std::runtime_error(message);
}

} // namespace

int main(int argc, char** argv)
{
    try {
        check(argc == 3 || argc == 4, "Expected two GPU animation entry publications");
        constexpr std::uint64_t bytes = 4u << 20;
        core::pmr::String diagnostic{&core::defaultCpuMemoryResource()};
        std::array<core::SharedPtr<const rhi::OriginalSingleEntryPipelineInput>, 2> inputs;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const auto artifact = shader::SingleEntryShaderArtifact::load(argv[i + 1],
                {bytes, bytes * 4, bytes, 8},
                core::makeShared<core::CpuMemoryQuota>(bytes),
                diagnostic);
            check(bool(artifact), diagnostic.c_str());
            inputs[i] = rhi::OriginalSingleEntryPipelineInput::prepare(
                artifact, {1, bytes}, core::makeShared<core::CpuMemoryQuota>(bytes), diagnostic);
            check(bool(inputs[i]), diagnostic.c_str());
        }
        check(!renderer::GpuAnimationPipelines::validateInputs(inputs),
            "Actual original animation publications refused");
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0; i < 1000; ++i)
            check(!renderer::GpuAnimationPipelines::validateInputs(inputs), "Repeated validation");
        check(allocations == core::defaultCpuAllocator().stats().allocationCount,
            "Immutable ABI validation allocated");
        auto invalid = inputs;
        std::swap(invalid[0], invalid[1]);
        check(renderer::GpuAnimationPipelines::validateInputs(invalid), "Swapped kernels accepted");
        invalid = inputs;
        invalid[0] = {inputs[0]->quota(), inputs[0].get()};
        check(renderer::GpuAnimationPipelines::validateInputs(invalid),
            "Forged input owner accepted");
        invalid[0].reset();
        check(renderer::GpuAnimationPipelines::validateInputs(invalid), "Missing input accepted");

        auto device = rhi::createNullDevice();
        renderer::GpuAnimationPipelineCreateContext context{*device};
        context.inputs = inputs;
        context.creation = {1, true, bytes * 4, 256, bytes, bytes};
        context.wrapper = {2, true, bytes};
        context.maxCpuPreparationBytes = bytes;
        context.preparationQuota = core::makeShared<core::CpuMemoryQuota>(bytes);
        for (auto& quotas : context.quotas) {
            quotas.owner = core::makeShared<core::CpuMemoryQuota>(bytes);
            quotas.native = core::makeShared<core::CpuMemoryQuota>(bytes);
            quotas.wrapper = core::makeShared<core::CpuMemoryQuota>(bytes);
        }
#if defined(ARP_GPU_ANIMATION_VULKAN_PIPELINE_TEST)
        if (argc == 4) {
            check(core::StringView(argv[3]) == "--vulkan", "Unknown native validation mode");
            tests::VulkanHeadlessRuntime native;
            check(native.runtime() && native.runtime()->valid(), "Native Vulkan unavailable");
            auto gpu = tests::VulkanHeapOwnerFixture::makeDevice(native.runtime());
            auto lifetime = core::makeShared<core::CpuMemoryQuota>(bytes);
            auto registryQuota = core::makeShared<core::CpuMemoryQuota>(bytes);
            auto status = gpu->prepareOriginalDeviceLifetime({1, true, 1, 2, bytes}, lifetime);
            check(status.ok(), status.diagnosticId());
            rhi::OriginalResourceRegistrationBudget registry;
            registry.contractVersion = 5;
            registry.prototypeOptIn = true;
            registry.maxPipelineLayouts = 2;
            registry.maxComputePipelines = 2;
            registry.maxRetainedOwners = rhi::OriginalResourceRegistrationContract::fixedOwnerCount
                + 2
                    * rhi::OriginalResourceRegistrationContract::ownerCount(
                        rhi::OriginalRegisteredResourceKind::PipelineLayout, 5)
                + 2
                    * rhi::OriginalResourceRegistrationContract::ownerCount(
                        rhi::OriginalRegisteredResourceKind::ComputePipeline, 5);
            registry.maxCpuMetadataBytes = bytes;
            status = gpu->prepareOriginalResourceRegistration(registry, registryQuota);
            check(status.ok(), status.diagnosticId());
            renderer::GpuAnimationPipelineCreateContext nativeContext{*gpu};
            nativeContext.inputs = context.inputs;
            nativeContext.creation = context.creation;
            nativeContext.wrapper = context.wrapper;
            nativeContext.quotas = context.quotas;
            nativeContext.maxCpuPreparationBytes = bytes;
            nativeContext.preparationQuota = context.preparationQuota;
            renderer::GpuAnimationPipelines nativePipelines;
            // Fail the second wrapper after the first pipeline has been
            // created. No partial pair or CPU/native owner may escape.
            nativeContext.quotas[1].wrapper->setLimitBytes(bytes - 1);
            status = nativePipelines.create(nativeContext);
            check(!status && !nativePipelines.created() && !nativePipelines.sample()
                    && !nativePipelines.palette(),
                "Partial native pipeline pair published");
            for (const auto& quotas : nativeContext.quotas)
                check(!quotas.owner->liveBytes() && !quotas.native->liveBytes()
                        && !quotas.wrapper->liveBytes(),
                    "Failed native prefix leaked owners");
            check(!nativeContext.preparationQuota->liveBytes(),
                "Failed native prefix leaked scratch");
            nativeContext.quotas[1].wrapper->setLimitBytes(bytes);
            status = nativePipelines.create(nativeContext);
            check(status.ok(), status.diagnosticId());
            check(
                nativePipelines.created() && nativePipelines.sample() && nativePipelines.palette(),
                "Native animation pipeline pair missing");
            const auto retained = nativePipelines.sample();
            status = nativePipelines.create(nativeContext);
            check(!status && nativePipelines.sample() == retained,
                "Recreation changed a live native pipeline pair");
            nativePipelines.release();
            check(!nativePipelines.created(), "Native pipeline release failed");
            std::cout << "PASS public RHI native Vulkan animation pipeline creation; "
                         "original immutable inputs and quotas retained; recreation refused\n";
            return 0;
        }
#else
        check(argc == 3, "Native Vulkan pipeline test unavailable in this build");
#endif
        renderer::GpuAnimationPipelines pipelines;
        // A Null validator never grants native pipeline execution. Failed
        // preparation keeps both outputs empty and releases its allocations.
        const auto refused = pipelines.create(context);
        check(!refused && !pipelines.created() && !pipelines.sample() && !pipelines.palette(),
            "Unprepared Null device published native animation pipelines");
        check(!context.preparationQuota->liveBytes(), "Failed preparation leaked scratch");
        for (const auto& quotas : context.quotas)
            check(!quotas.owner->liveBytes() && !quotas.native->liveBytes()
                    && !quotas.wrapper->liveBytes(),
                "Failed preparation leaked pipeline owner");
        context.preparationQuota.reset();
        const auto missing = pipelines.create(context);
        check(
            !missing && missing.diagnosticIdView() == "RENDER-ANIMATION-PIPELINE-PREPARATION-QUOTA",
            "Missing preparation quota accepted");
        std::cout << "PASS original GPU animation pipeline inputs; exact entries/bindings/strides; "
                     "forged and missing owners refused; Null creation refused atomically; "
                     "immutable validation allocations=0\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
