#include "core/diagnostics/diagnostic_error.h"
#include "renderer/ui/gui_atlas_update_commands.h"
#include "rhi/backends/null/dummy_sync.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/backends/webgpu/webgpu_command_batch.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/transfer/transfer_index_buffer_upload.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/owned_transfer_command_batch.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string_view>

#if defined(__EMSCRIPTEN__)
#include "tests/fixtures/webgpu_async_wait_fixture.h"
#include "tests/fixtures/webgpu_original_device_fixture.h"

#include <emscripten.h>
#include <utility>

// External native byte observation only; this fixture grants no L2 content or
// command authority and uses the real browser queue and map completion.
EM_ASYNC_JS(int,
    observePrototypeTransferBytes,
    (std::uintptr_t handle, const std::uint8_t* expectedBytes, std::uint32_t bytes),
    {
        // clang-format off
        const device = Module.preinitializedWebGPUDevice;
        const source = WebGPU.getJsObject(handle);
        const expected = HEAPU8.slice(expectedBytes, expectedBytes + bytes);
        const readback = device.createBuffer({size: bytes,
            usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
        try {
            const encoder = device.createCommandEncoder();
            encoder.copyBufferToBuffer(source, 0, readback, 0, bytes);
            device.queue.submit([encoder.finish()]);
            await readback.mapAsync(GPUMapMode.READ);
            const actual = new Uint8Array(readback.getMappedRange());
            return actual.every((value, index) => value === expected[index]) ? 1 : 0;
        } finally {
            readback.unmap();
            readback.destroy();
        }
        // clang-format on
    });
#endif

#if defined(__EMSCRIPTEN__)
// Real native readback: untouched texels must stay zero and the uploaded region
// must preserve its nonzero origin after caller pixels and wrapper disappear.
EM_ASYNC_JS(int, observePrototypeAtlasRegion, (std::uintptr_t handle), {
    // clang-format off
    const device = Module.preinitializedWebGPUDevice;
    const texture = WebGPU.getJsObject(handle);
    const readback = device.createBuffer({size: 2048,
        usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
    try {
        const encoder = device.createCommandEncoder();
        encoder.copyTextureToBuffer({texture}, {buffer: readback, bytesPerRow: 256, rowsPerImage: 8},
            {width: 8, height: 8, depthOrArrayLayers: 1});
        device.queue.submit([encoder.finish()]);
        await readback.mapAsync(GPUMapMode.READ);
        const pixels = new Uint8Array(readback.getMappedRange());
        for (let y = 0; y < 8; ++y) for (let x = 0; x < 8; ++x) {
            const inside = x >= 3 && x < 5 && y >= 4 && y < 6;
            for (let c = 0; c < 4; ++c)
                if (pixels[y * 256 + x * 4 + c] !== (inside ? [17, 83, 149, 255][c] : 0)) return 0;
        }
        return 1;
    } finally { readback.unmap(); readback.destroy(); }
    // clang-format on
});
#endif

using namespace arp;

int main()
{
    using Owned = rhi::OwnedGraphicsCommandBatchContract;
    const rhi::OwnedGraphicsCommandBatchBudget ownedBudget{
        1u, 16u, 1024u * 1024u, 32u, 1024u * 1024u};
    assert(!Owned::validate(ownedBudget));
    rhi::OwnedGraphicsCommandBatchCapabilities ownedCaps;
    for (auto backend : {rhi::Backend::Null,
             rhi::Backend::Vulkan,
             rhi::Backend::Metal,
             rhi::Backend::WebGPU,
             rhi::Backend::WebGL})
        assert(!Owned::lowering(backend, ownedBudget, ownedCaps).executable);
    ownedCaps = {1u, rhi::CapabilityMode::Native, true, true, true, true, true, true};
    assert(Owned::lowering(rhi::Backend::WebGPU, ownedBudget, ownedCaps).executable);
    auto copyBudget = ownedBudget;
    copyBudget.contractVersion = Owned::bufferCopyVersion;
    assert(!Owned::lowering(rhi::Backend::WebGPU, copyBudget, ownedCaps).executable);
    ownedCaps.bufferCopies = true;
    assert(Owned::lowering(rhi::Backend::WebGPU, copyBudget, ownedCaps).executable);
    for (auto backend :
        {rhi::Backend::Null, rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGL}) {
        assert(!Owned::lowering(backend, ownedBudget, ownedCaps).executable);
        assert(!Owned::lowering(backend, copyBudget, ownedCaps).executable);
    }
    {
        using Domain = rhi::semantics::CommandBatchDomain;
        using Barrier = rhi::semantics::CommandBatchBarrierLowering;
        rhi::ResourceBarrierDesc dependency{};
        dependency.resource = {1u};
        dependency.before = rhi::ResourceState::ShaderWrite;
        dependency.after = rhi::ResourceState::CopySrc;
        dependency.sourceStages = rhi::PipelineStage::ComputeShader;
        dependency.destinationStages = rhi::PipelineStage::Transfer;
        dependency.sourceAccess = rhi::ResourceAccess::ShaderWrite;
        dependency.destinationAccess = rhi::ResourceAccess::TransferRead;
        assert(Barrier::transition(dependency, false, Domain::Graphics));
        assert(Barrier::transition(dependency, true, Domain::GraphicsBufferCopy));
        assert(!Barrier::transition(dependency, false, Domain::GraphicsBufferCopy));
    }
    for (unsigned i = 0; i < 7u; ++i) {
        auto missing = ownedCaps;
        if (i == 0)
            missing.ownedRecordingPayload = false;
        if (i == 1)
            missing.immutableDescriptorCapture = false;
        if (i == 2)
            missing.initializedIndexValidation = false;
        if (i == 3)
            missing.nonblockingFinishSubmit = false;
        if (i == 4)
            missing.nativeCompletion = false;
        if (i == 5)
            missing.acquiredImageLeaseValidation = false;
        if (i == 6)
            missing.contractVersion = 0;
        assert(!Owned::lowering(rhi::Backend::WebGPU, ownedBudget, missing).executable);
    }
    for (unsigned i = 0; i < 5u; ++i) {
        auto bad = ownedBudget;
        if (i == 0)
            bad.contractVersion = 0;
        if (i == 1)
            bad.maxCommands = 0;
        if (i == 2)
            bad.maxCpuBytes = 0;
        if (i == 3)
            bad.maxResourceReferences = 0;
        if (i == 4)
            bad.maxRetainedResourceBytes = 0;
        assert(Owned::validate(bad));
    }
    {
        auto null = rhi::createNullDevice();
        rhi::CommandEncoderDesc desc{"OwnedDefaultRefusal"};
        desc.ownedBatch = ownedBudget;
        const auto refused = null->createCommandEncoder(desc);
        assert(!refused && refused.status().diagnosticIdView() == "RHI-OWNED-BATCH-UNAVAILABLE");
        desc.maxResourceOwners = 1;
        assert(std::string_view(Owned::profileDiagnostic(desc)) == "RHI-OWNED-BATCH-PROFILE");
    }
    assert(!rhi_webgpu::WebGpuCommandBatch::fixedStorageFits(1u, 1u));
    assert(rhi_webgpu::WebGpuCommandBatch::fixedStorageFits(8u, 1048576u));
#if defined(__EMSCRIPTEN__)
    assert(!rhi_webgpu::WebGpuCommandBatch::fixedStorageFits(UINT32_MAX, UINT64_MAX));
#endif
    using Transfer = rhi::OwnedTransferCommandBatchContract;
    rhi::OwnedTransferCommandBatchBudget owningTransfer{
        1u, rhi::OwnedTransferBatchDomain::BufferCopy, 8u, 1024u * 1024u, 16u, 4096u};
    rhi::OwnedTransferCommandBatchCapabilities transferCaps{
        1u, rhi::CapabilityMode::Native, true, true, true, true, true, true};
    for (auto domain : {rhi::OwnedTransferBatchDomain::BufferCopy,
             rhi::OwnedTransferBatchDomain::TextureRegionUpload}) {
        auto b = owningTransfer;
        b.domain = domain;
        assert(!Transfer::validate(b));
        for (auto backend : {rhi::Backend::Null,
                 rhi::Backend::Vulkan,
                 rhi::Backend::Metal,
                 rhi::Backend::WebGPU,
                 rhi::Backend::WebGL}) {
            assert(!Transfer::lowering(backend, b, {}).executable);
            assert(Transfer::lowering(backend, b, transferCaps).executable
                == (backend == rhi::Backend::WebGPU));
        }
        for (unsigned i = 0; i < 6u; ++i) {
            auto invalid = b;
            if (i == 0)
                invalid.contractVersion = 0;
            if (i == 1)
                invalid.domain = static_cast<rhi::OwnedTransferBatchDomain>(255u);
            if (i == 2)
                invalid.maxCommands = 0;
            if (i == 3)
                invalid.maxCpuBytes = 0;
            if (i == 4)
                invalid.maxResourceReferences = 0;
            if (i == 5)
                invalid.maxRetainedResourceBytes = 0;
            assert(Transfer::validate(invalid));
        }
        for (unsigned i = 0; i < 7u; ++i) {
            auto missing = transferCaps;
            if (i == 0)
                missing.contractVersion = 0;
            if (i == 1)
                missing.mode = rhi::CapabilityMode::DiagnosticFailure;
            if (i == 2)
                missing.ownedRecordingPayload = false;
            if (i == 3)
                missing.nonblockingFinishSubmit = false;
            if (i == 4)
                missing.nativeCompletion = false;
            if (i == 5)
                missing.resourceIdentityAndSealValidation = false;
            if (i == 6) {
                missing.bufferCopies = false;
                missing.ownedTextureStaging = false;
            }
            assert(!Transfer::lowering(rhi::Backend::WebGPU, b, missing).executable);
        }
    }
    {
        rhi::CommandEncoderDesc d{"OwnedTransferDefaultRefusal"};
        d.ownedTransferBatch = owningTransfer;
        auto null = rhi::createNullDevice();
        const auto denied = null->createCommandEncoder(d);
        assert(!denied && denied.status().diagnosticIdView() == "RHI-OWNED-TRANSFER-UNAVAILABLE");
        d.ownedBatch = ownedBudget;
        assert(Transfer::profileDiagnostic(d) && Owned::profileDiagnostic(d));
    }
    // Domain adapters reject invalid combinations before any GPU allocation.
    {
        rhi::OwnedTransferCommandBatchBudget b{
            1u, rhi::OwnedTransferBatchDomain::TextureRegionUpload, 5u, 1048576u, 4u, 4096u};
        rhi::CommandEncoderDesc commands;
        assert(!renderer::detail::configureGuiAtlasUpdateCommands(commands, 1u, false, {}, b));
        assert(commands.ownedTransferBatch && !commands.prototypeBatch);
        b.maxResourceReferences = 3u;
        assert(std::string_view(
                   renderer::detail::configureGuiAtlasUpdateCommands(commands, 1u, false, {}, b))
            == "GUI-ATLAS-OWNED-BUDGET");
        b.maxResourceReferences = 4u;
        b.domain = rhi::OwnedTransferBatchDomain::BufferCopy;
        assert(std::string_view(
                   renderer::detail::configureGuiAtlasUpdateCommands(commands, 1u, false, {}, b))
            == "GUI-ATLAS-OWNED-DOMAIN");
    }
    using Contract = rhi::PrototypeCommandBatchContract;
    rhi::PrototypeCommandBatchBudget budget{3u, true, 4, 1024 * 1024, 1024, 1000000000};
    assert(!Contract::validate(budget));
    for (auto backend :
        {rhi::Backend::Null, rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGPU})
        assert(!Contract::lowering(backend, budget, {}).executable);
    auto bad = budget;
    bad.contractVersion = 1;
    assert(Contract::validate(bad));
    bad = budget;
    bad.optIn = false;
    assert(Contract::validate(bad));
    for (int i = 0; i != 5; ++i) {
        bad = budget;
        if (i == 0)
            bad.maxCommands = 0;
        if (i == 1)
            bad.maxCpuBytes = 0;
        if (i == 2)
            bad.maxRetainedGpuBytes = 0;
        if (i == 3)
            bad.timeoutNanoseconds = 0;
        if (i == 4)
            bad.timeoutNanoseconds = UINT64_MAX;
        assert(Contract::validate(bad));
    }
    auto device = rhi::createNullDevice();
    auto desc = rhi::CommandEncoderDesc{"PrototypeProfileNegative"};
    desc.prototypeBatch = budget;
    const auto unsupported = device->createCommandEncoder(desc);
    assert(!unsupported
        && unsupported.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-UNSUPPORTED");
    desc.prototypeBatch.reset();
    auto encoder = device->createCommandEncoder(desc).takeValue();
    assert(encoder);
    auto commands = encoder->finish();
    assert(commands);

    using Batch = rhi_webgpu::WebGpuCommandBatch;
    const auto rejects = [](auto&& operation, std::string_view diagnostic) {
        bool threw = false;
        try {
            operation();
        } catch (const core::DiagnosticError& error) {
            threw = true;
            assert(std::string_view(error.what()) == diagnostic);
        }
        assert(threw);
    };
    {
        auto state = core::makeShared<Batch::Completion>();
        assert(state->poll().state == rhi::GpuCompletionState::Pending);
        assert(state->wait().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-NOT-SUBMITTED");
        state->accepted = true;
#if defined(__EMSCRIPTEN__)
        // Explicit value-only callback fixture, never native execution evidence.
        emscripten_async_call(
            [](void* value) {
                auto& completion = *static_cast<Batch::Completion*>(value);
                completion.nativeSuccess = completion.terminal = true;
            },
            state.get(),
            1);
        assert(state->wait().ok() && state->completed());
#else
        assert(state->wait().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-NATIVE-UNAVAILABLE");
#endif
        auto failed = core::makeShared<Batch::Completion>();
        failed->accepted = failed->terminal = true;
        failed->diagnostic = "RHI-PROTOTYPE-BATCH-DEADLINE";
        assert(!failed->completed());
        assert(failed->poll().state == rhi::GpuCompletionState::Failed);
        assert(failed->wait().diagnosticIdView() == failed->diagnostic);
    }
    auto quota = core::makeShared<core::CpuMemoryQuota>(budget.maxCpuBytes);
    auto registry = core::makeShared<rhi_webgpu::WebGpuRhiResourceRegistry>();
    core::pmr::String diagnostic;
    for (auto operation : {Batch::Op::ComputeBegin,
             Batch::Op::RenderBegin,
             Batch::Op::TextureBarrier,
             Batch::Op::BufferCopy}) {
        auto transfer = budget;
        transfer.contractVersion = 4u;
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(transfer, quota, registry);
        assert(!batch.capture(
            operation,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(diagnostic == "RHI-PROTOTYPE-BATCH-TRANSFER-DOMAIN");
    }
    {
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(budget, quota, registry);
        assert(!batch.completion()->completed());
        assert(batch.capture(
            Batch::Op::ComputeBegin,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(!batch.capture(
            Batch::Op::Draw,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(batch.diagnostic());
        assert(!batch.capture(
            Batch::Op::ComputeEnd,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(!batch.completion()->completed());
    }
    {
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(budget, quota, registry);
        for (int i = 0; i != 4; ++i)
            assert(batch.capture(
                Batch::Op::Marker,
                [](auto&) {
                    return true;
                },
                diagnostic));
        assert(!batch.capture(
            Batch::Op::Marker,
            [](auto&) {
                return true;
            },
            diagnostic));
    }
    {
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(budget, quota, registry);
        assert(!batch.capture(
            Batch::Op::PopDebug,
            [](auto&) {
                return true;
            },
            diagnostic));
    }
    {
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(budget, quota, registry);
        assert(batch.capture(
            Batch::Op::ComputeBegin,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(!batch.capture(
            Batch::Op::RenderBegin,
            [](auto&) {
                return true;
            },
            diagnostic));
    }
    {
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(budget, quota, registry);
        assert(!batch.capture(
            Batch::Op::TextureBarrier,
            [&](auto& record) {
                return batch.resource(record, {42}, nullptr, true, diagnostic);
            },
            diagnostic));
    }
    {
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(budget, quota, registry);
        assert(batch.capture(
            Batch::Op::ComputeBegin,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(!batch.capture(
            Batch::Op::ComputePipeline,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(diagnostic == "RHI-PROTOTYPE-BATCH-PIPELINE-OWNER-OR-ORDER");
    }
    {
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(budget, quota, registry);
        assert(!batch.capture(
            Batch::Op::Marker,
            [&](auto& r) {
                r.label.resize(budget.maxCpuBytes + 1);
                return true;
            },
            diagnostic));
        assert(diagnostic == "RHI-PROTOTYPE-BATCH-CPU-BUDGET");
        assert(!batch.capture(
            Batch::Op::Marker,
            [](auto&) {
                return true;
            },
            diagnostic));
    }
    // Captured pass compatibility rejects before deferred native replay.
    // These are value/grammar fixtures, not native execution evidence.
    for (int mismatch = 0; mismatch < 4; ++mismatch) {
        core::CpuMemoryQuotaScope scope(quota);
        Batch batch(budget, quota, registry);
        auto color = core::makeShared<rhi_webgpu::WebGpuNativeTexturePayload>();
        color->rhiFormat = rhi::TextureFormat::Rgba8Unorm;
        color->sampleCount = 1u;
        assert(batch.capture(
            Batch::Op::RenderBegin,
            [&](auto& record) {
                record.colors.push_back(color);
                record.render.colorAttachments.push_back(
                    {"Compatibility.Color", {}, rhi::TextureFormat::Rgba8Unorm});
                return true;
            },
            diagnostic));
        auto pipeline = core::makeShared<rhi_webgpu::WebGpuNativeRenderPipelinePayload>();
        pipeline->colorFormats.push_back(
            mismatch == 1 ? rhi::TextureFormat::Bgra8Unorm : rhi::TextureFormat::Rgba8Unorm);
        if (mismatch == 2)
            pipeline->sampleCount = 4u;
        if (mismatch == 3)
            pipeline->depthStencilFormat = rhi::TextureFormat::D32Float;
        const auto bind = [&] {
            return batch.capture(
                Batch::Op::GraphicsPipeline,
                [&](auto& record) {
                    record.graphics = pipeline;
                    return true;
                },
                diagnostic);
        };
        assert(bind() == (mismatch == 0));
        if (mismatch == 0)
            assert(bind()); // A repeated compatible bind remains legal.
        else
            assert(diagnostic == "RHI-WEBGPU-PIPELINE-RENDER-PASS-ATTACHMENT-MISMATCH");
    }
    // Synthetic grammar/geometry fixtures only, not native execution evidence.
    for (int mode = 0; mode != 5; ++mode) {
        auto geometryBudget = budget;
        geometryBudget.maxCommands = 16;
        geometryBudget.contractVersion = mode == 0 ? 2 : 3;
        auto geometryQuota = core::makeShared<core::CpuMemoryQuota>(geometryBudget.maxCpuBytes);
        core::CpuMemoryQuotaScope scope(geometryQuota);
        Batch batch(geometryBudget, geometryQuota, registry);
        assert(batch.capture(
            Batch::Op::RenderBegin,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(batch.capture(
            Batch::Op::GraphicsPipeline,
            [](auto& r) {
                r.graphics = core::makeShared<rhi_webgpu::WebGpuNativeRenderPipelinePayload>();
                return true;
            },
            diagnostic));
        auto indices = core::makeShared<rhi_webgpu::WebGpuNativeBufferPayload>(
            arp::rhi::ResourceState::Undefined);
        indices->sizeBytes = 12;
        const auto bound = batch.capture(
            Batch::Op::IndexBuffer,
            [&](auto& r) {
                r.buffer = indices;
                r.indexFormat = rhi::IndexFormat::Uint32;
                return true;
            },
            diagnostic);
        if (mode == 0) {
            assert(!bound);
            continue;
        }
        assert(bound);
        if (mode == 4) {
            assert(batch.capture(
                Batch::Op::RenderEnd,
                [](auto&) {
                    return true;
                },
                diagnostic));
            assert(batch.capture(
                Batch::Op::RenderBegin,
                [](auto&) {
                    return true;
                },
                diagnostic));
            assert(batch.capture(
                Batch::Op::GraphicsPipeline,
                [](auto& r) {
                    r.graphics = core::makeShared<rhi_webgpu::WebGpuNativeRenderPipelinePayload>();
                    return true;
                },
                diagnostic));
        }
        const auto drawn = batch.capture(
            Batch::Op::DrawIndexed,
            [&](auto& r) {
                r.args = {mode == 2 ? UINT32_MAX : 3u, 1, mode == 3 ? UINT32_MAX : 0u, 0};
                return true;
            },
            diagnostic);
        assert(drawn == (mode == 1));
    }
    // Bounded captured-record range validation only; no native fetch is proven.
    // Exact extents include attribute width, stride, binding offset and first.
    for (int fault = 0; fault != 8; ++fault) {
        auto ranges = budget;
        ranges.contractVersion = 3u;
        ranges.maxCommands = 16u;
        auto rangeQuota = core::makeShared<core::CpuMemoryQuota>(ranges.maxCpuBytes);
        core::CpuMemoryQuotaScope scope(rangeQuota);
        Batch batch(ranges, rangeQuota, registry);
        auto pipeline = core::makeShared<rhi_webgpu::WebGpuNativeRenderPipelinePayload>();
        pipeline->vertexInputStreams.push_back(
            {3u, 20u, rhi::VertexInputRate::Vertex, 0u, 1u, 16u});
        pipeline->vertexInputStreams.push_back(
            {7u, 24u, rhi::VertexInputRate::Instance, 0u, 1u, 8u});
        const auto begin = [&] {
            assert(batch.capture(
                Batch::Op::RenderBegin,
                [](auto&) {
                    return true;
                },
                diagnostic));
            assert(batch.capture(
                Batch::Op::GraphicsPipeline,
                [&](auto& record) {
                    record.graphics = pipeline;
                    return true;
                },
                diagnostic));
        };
        begin();
        const auto bind = [&](std::uint32_t slot, std::uint64_t bytes, std::uint64_t offset) {
            assert(batch.capture(
                Batch::Op::VertexBuffer,
                [&](auto& record) {
                    record.args[0] = slot;
                    record.offsetBytes = offset;
                    record.buffer = core::makeShared<rhi_webgpu::WebGpuNativeBufferPayload>(
                        arp::rhi::ResourceState::Undefined);
                    record.buffer->sizeBytes = bytes;
                    return true;
                },
                diagnostic));
        };
        if (fault != 3)
            bind(3u, fault == 1 ? 79u : 80u, 4u);
        bind(7u, fault == 2 || fault == 5 ? 87u : 88u, 8u);
        if (fault == 4) {
            assert(batch.capture(
                Batch::Op::RenderEnd,
                [](auto&) {
                    return true;
                },
                diagnostic));
            begin(); // Previous-pass geometry cannot satisfy this pass.
        }
        if (fault == 5)
            assert(batch.capture(
                Batch::Op::IndexBuffer,
                [](auto& record) {
                    record.buffer = core::makeShared<rhi_webgpu::WebGpuNativeBufferPayload>(
                        arp::rhi::ResourceState::Undefined);
                    record.buffer->sizeBytes = 12u;
                    record.indexFormat = rhi::IndexFormat::Uint32;
                    return true;
                },
                diagnostic));
        diagnostic.reserve(std::string_view{"RHI-WEBGPU-INDEX-CONTENT-SOURCE-MISSING"}.size());
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        const auto draw = [&] {
            return batch.capture(
                fault == 5 ? Batch::Op::DrawIndexed : Batch::Op::Draw,
                [&](auto& record) {
                    record.args = {3u,
                        2u,
                        fault == 6       ? UINT32_MAX
                            : fault == 5 ? 0u
                                         : 1u,
                        fault == 7 ? UINT32_MAX : 2u};
                    return true;
                },
                diagnostic);
        };
        assert(draw() == (fault == 0));
        if (fault == 0)
            assert(draw()); // Legal repeated draws keep their stream bindings.
        else
            assert(diagnostic
                == (fault == 5                     ? "RHI-WEBGPU-INDEX-CONTENT-SOURCE-MISSING"
                        : fault == 3 || fault == 4 ? "RHI-VERTEX-INPUT-BINDING-MISSING"
                                                   : "RHI-VERTEX-INPUT-FETCH-RANGE"));
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    }
    // CPU record validation only. The real initialized observation is issued
    // by Null; these payload extents prove no native WebGPU fetch or completion.
    for (bool consumed : {false, true}) {
        const std::array<std::uint16_t, 4u> values{2u, 0u, 1u, 2u};
        auto source = device
                          ->createBuffer({"BatchOrdinaryContent",
                              sizeof(values),
                              rhi::ResourceUsage::IndexBuffer | rhi::ResourceUsage::CopyDst,
                              rhi::MemoryUsage::CpuToGpu,
                              rhi::ResourceState::ShaderRead})
                          .takeValue();
        assert(device->writeIndexBuffer(
            *source, values.data(), sizeof(values), rhi::IndexFormat::Uint16, values.size()));
        auto ranges = budget;
        ranges.contractVersion = 3u;
        ranges.maxCommands = 8u;
        auto rangeQuota = core::makeShared<core::CpuMemoryQuota>(ranges.maxCpuBytes);
        core::CpuMemoryQuotaScope scope(rangeQuota);
        Batch batch(ranges, rangeQuota, registry);
        assert(batch.capture(
            Batch::Op::RenderBegin,
            [](auto&) {
                return true;
            },
            diagnostic));
        assert(batch.capture(
            Batch::Op::GraphicsPipeline,
            [](auto& record) {
                record.graphics = core::makeShared<rhi_webgpu::WebGpuNativeRenderPipelinePayload>();
                record.graphics->vertexInputStreams.push_back(
                    {0u, 16u, rhi::VertexInputRate::Vertex, 0u, 1u, 4u});
                return true;
            },
            diagnostic));
        assert(batch.capture(
            Batch::Op::VertexBuffer,
            [](auto& record) {
                record.args[0] = 0u;
                record.buffer = core::makeShared<rhi_webgpu::WebGpuNativeBufferPayload>(
                    rhi::ResourceState::ShaderRead);
                record.buffer->sizeBytes = 36u;
                return true;
            },
            diagnostic));
        assert(batch.capture(
            Batch::Op::IndexBuffer,
            [&](auto& record) {
                record.buffer = core::makeShared<rhi_webgpu::WebGpuNativeBufferPayload>(
                    rhi::ResourceState::ShaderRead);
                record.buffer->sizeBytes = sizeof(values);
                record.indexFormat = rhi::IndexFormat::Uint16;
                record.ordinaryIndexContent = source->initializedIndexContent();
                return true;
            },
            diagnostic));
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        if (consumed)
            assert(batch.capture(
                Batch::Op::DrawIndexed,
                [](auto& record) {
                    record.args = {3u, 1u, 0u, 0u};
                    return true;
                },
                diagnostic));
        assert(batch.validateLeases(diagnostic));
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        assert(device->writeIndexBuffer(
            *source, values.data(), sizeof(values), rhi::IndexFormat::Uint16, values.size()));
        diagnostic.reserve(std::string_view("RHI-INDEX-CONTENT-STALE").size());
        const auto beforeRecheck = core::defaultCpuAllocator().stats().allocationCount;
        assert(batch.validateLeases(diagnostic) == !consumed);
        if (consumed)
            assert(diagnostic == "RHI-INDEX-CONTENT-STALE");
        assert(core::defaultCpuAllocator().stats().allocationCount == beforeRecheck);
    }
    // Owned values exercise the shared validator only; they never grant native authority.
    for (auto op : {Batch::Op::BufferCopy, Batch::Op::TextureUpload}) {
        auto q = core::makeShared<core::CpuMemoryQuota>(ownedBudget.maxCpuBytes);
        core::CpuMemoryQuotaScope scope(q);
        Batch b(ownedBudget, q, registry);
        assert(b.owned() && b.nonblocking() && b.domain() == Batch::Domain::Graphics);
        assert(!b.capture(
            op,
            [](auto&) {
                return true;
            },
            diagnostic));
    }
#if defined(__EMSCRIPTEN__)
    auto native = rhi_webgpu::createWebGpuRhiDevice(
        test::WebGpuOriginalDeviceFixture::describe(
            "PrototypeBatchNativeLifecycle", 16 * 1024 * 1024, 4096, 1024 * 1024))
                      .takeValue();
    assert(native);
    const auto nativeCaps = native->capabilities();
    assert(nativeCaps.prototypeCommandBatch.contractVersion == Contract::version);
    assert(nativeCaps.prototypeCommandBatch.mode == rhi::PrototypeCommandBatchMode::Prototype);
    assert(!nativeCaps.features.nativeSync && !nativeCaps.commandRetention.boundedRecordingPayload);
    assert(Contract::lowering(rhi::Backend::WebGPU, budget, nativeCaps.prototypeCommandBatch)
            .executable);
    // /4 is a separate cold transfer language. Earlier versions and ordinary
    // reservations remain closed; real bytes and content require native drain.
    for (const bool owningTransfer : {false, true}) {
        const rhi::PrototypeCommandBatchBudget transfer{
            4u, true, 6u, 1024u * 1024u, 1024u, 1000000000u};
        const rhi::OwnedTransferCommandBatchBudget ownedTransfer{
            1u, rhi::OwnedTransferBatchDomain::BufferCopy, 6u, transfer.maxCpuBytes, 7u, 1024u};
        if (owningTransfer) {
            assert(Transfer::lowering(
                rhi::Backend::WebGPU, ownedTransfer, nativeCaps.ownedTransferCommandBatch)
                    .executable);
            EM_ASM({
                // clang-format off
                const q=Module.preinitializedWebGPUDevice.queue;
                Module.arpTransferQueueDone=q.onSubmittedWorkDone;
                q.onSubmittedWorkDone=function() {
                    return Module.arpTransferQueueDone.call(this)
                        .then(() => new Promise(resolve => setTimeout(resolve, 50)));
                };
                // clang-format on
            });
        }
        const auto configure = [&](rhi::CommandEncoderDesc& desc) {
            if (owningTransfer)
                desc.ownedTransferBatch = ownedTransfer;
            else
                desc.prototypeBatch = transfer;
        };
        for (const auto version : {2u, 3u}) {
            rhi::CommandEncoderDesc earlier{"OldTransferRefusal"};
            earlier.prototypeBatch = transfer;
            earlier.prototypeBatch->contractVersion = version;
            auto e = native->createCommandEncoder(earlier).takeValue();
            assert(!e->beginTransferPass({"OldTransferRefusal"}));
            assert(!e->finish());
        }
        {
            rhi::CommandEncoderDesc onlyTransfer{"TransferDomain"};
            configure(onlyTransfer);
            auto e = native->createCommandEncoder(onlyTransfer).takeValue();
            assert(!e->beginComputePass({"ForbiddenCompute"}));
            assert(!e->finish());
        }
        std::array<std::uint32_t, 6> values{0u, 1u, 2u, 2u, 1u, 3u};
        const auto expected = values;
        rhi::IndexBufferUploadBudget upload{
            1u, sizeof(values), 1024u * 1024u, 8u, 3u, transfer.maxCpuBytes, transfer};
        if (owningTransfer) {
            upload.prototypeBatch.reset();
            upload.ownedTransferBatch = ownedTransfer;
        }
        const auto before = native->queue().submitCount();
        auto insufficient = upload;
        if (owningTransfer)
            insufficient.ownedTransferBatch->maxCommands = 5u;
        else
            insufficient.prototypeBatch->maxCommands = 5u;
        auto denied = native->uploadIndexBuffer(
            {{reinterpret_cast<const std::uint8_t*>(values.data()), sizeof(values)},
                rhi::IndexFormat::Uint32,
                values.size(),
                true},
            insufficient,
            core::makeShared<core::CpuMemoryQuota>(upload.maxContentCpuBytes));
        assert(!denied
            && denied.status().diagnosticIdView()
                == (owningTransfer ? "RHI-BUFFER-UPLOAD-OWNED-BUDGET"
                                   : "RHI-BUFFER-UPLOAD-PROTOTYPE-BUDGET"));
        assert(native->queue().submitCount() == before);
        auto created = native->uploadIndexBuffer(
            {{reinterpret_cast<const std::uint8_t*>(values.data()), sizeof(values)},
                rhi::IndexFormat::Uint32,
                values.size(),
                true},
            upload,
            core::makeShared<core::CpuMemoryQuota>(upload.maxContentCpuBytes));
        if (!created)
            std::fprintf(stderr, "prototype index upload: %s\n", created.status().diagnosticId());
        assert(created);
        auto uploaded = std::move(created).takeValue();
        assert(uploaded.submission.accepted() && uploaded.submission.success
            && uploaded.submission.completion()->kind() == rhi::GpuCompletionKind::Native
            && uploaded.submission.completion()->completed() == !owningTransfer);
        std::fill(values.begin(), values.end(), UINT32_MAX);
        if (owningTransfer) {
            assert(uploaded.buffer->initializedIndexContent()->diagnostic());
            assert(test::WebGpuAsyncWaitFixture::until([&] {
                return uploaded.submission.completion()->completed();
            }));
        }
        std::fill(values.begin(), values.end(), UINT32_MAX);
        assert(uploaded.buffer->hostWritesSealed() && uploaded.buffer->gpuWritesSealed()
            && uploaded.buffer->gpuTransferWritesSealed());
        const auto content = uploaded.buffer->initializedIndexContent();
        assert(content && !content->diagnostic());
        rhi::IndexInputConsumptionContract::DrawRange range;
        assert(!content->analyze(rhi::IndexFormat::Uint32, 0u, 0u, 6u, 0, range));
        assert(range.firstVertex == 0u && range.vertexCount == 4u);
        auto payload = rhi_webgpu::webGpuNativePayloadFor(*uploaded.buffer);
        assert(payload
            && observePrototypeTransferBytes(reinterpret_cast<std::uintptr_t>(payload->buffer),
                   reinterpret_cast<const std::uint8_t*>(expected.data()),
                   sizeof(expected))
                == 1);

        // Source wrapper and bytes can disappear before finish. The original
        // observation pins native allocation + write seal through queue drain.
        for (const bool sealDestination : {false, true}) {
            auto source = native
                              ->createBuffer({"TransferSource",
                                  sizeof(expected),
                                  rhi::ResourceUsage::CopySrc | rhi::ResourceUsage::CopyDst,
                                  rhi::MemoryUsage::CpuToGpu,
                                  rhi::ResourceState::CopySrc})
                              .takeValue();
            auto destination = native
                                   ->createBuffer({"TransferDestination",
                                       sizeof(expected),
                                       rhi::ResourceUsage::CopyDst | rhi::ResourceUsage::CopySrc,
                                       rhi::MemoryUsage::GpuOnly,
                                       rhi::ResourceState::CopyDst})
                                   .takeValue();
            assert(native->writeBuffer(*source, expected.data(), sizeof(expected)));
            source->sealWrites();
            std::weak_ptr<rhi_webgpu::WebGpuNativeBufferPayload> sourceOwner =
                rhi_webgpu::webGpuNativePayloadFor(*source);
            rhi::CommandEncoderDesc recording{"OwningTransfer"};
            configure(recording);
            auto e = native->createCommandEncoder(recording).takeValue();
            auto p = e->beginTransferPass({"OwningTransfer"}).takeValue();
            assert(
                p->copyBufferToBuffer({source->id(), destination->id(), 0u, 0u, sizeof(expected)}));
            assert(p->end());
            p.reset();
            source.reset();
            assert(!sourceOwner.expired());
            auto c = e->finish();
            assert(c);
            if (sealDestination)
                destination->sealWrites();
            const auto count = native->queue().submitCount();
            const auto submitted = native->queue().submit(*c.value());
            assert(submitted.accepted() == !sealDestination && submitted.ok() == !sealDestination);
            assert(native->queue().submitCount() == count + (sealDestination ? 0u : 1u));
            if (owningTransfer && !sealDestination) {
                assert(!native->queue().submit(*c.value()).accepted());
                assert(!submitted.completion()->completed());
                std::move(c).takeValue().reset();
                e.reset();
                assert(!sourceOwner.expired());
                assert(test::WebGpuAsyncWaitFixture::until([&] {
                    return submitted.completion()->completed();
                }));
            }
            if (!sealDestination) {
                auto copied = rhi_webgpu::webGpuNativePayloadFor(*destination);
                assert(
                    observePrototypeTransferBytes(reinterpret_cast<std::uintptr_t>(copied->buffer),
                        reinterpret_cast<const std::uint8_t*>(expected.data()),
                        sizeof(expected))
                    == 1);
            }
            if (!owningTransfer || sealDestination)
                std::move(c).takeValue().reset();
            e.reset();
            assert(test::WebGpuAsyncWaitFixture::until([&] {
                return sourceOwner.expired();
            }));
        }
        if (owningTransfer) {
            for (unsigned failure = 0u; failure < 4u; ++failure) {
                rhi::CommandEncoderDesc limited{"OwnedTransferNegative"};
                limited.ownedTransferBatch = ownedTransfer;
                if (failure < 2u) {
                    if (failure == 0u)
                        limited.ownedTransferBatch->maxCpuBytes = 1u;
                    else
                        limited.ownedTransferBatch->maxCommands = UINT32_MAX;
                    const auto rejected = native->createCommandEncoder(limited);
                    assert(!rejected
                        && rejected.status().diagnosticIdView() == "RHI-OWNED-TRANSFER-CPU-BUDGET");
                    continue;
                }
                if (failure == 2u)
                    limited.ownedTransferBatch->maxResourceReferences = 1u;
                else
                    limited.ownedTransferBatch->maxRetainedResourceBytes = 1u;
                auto source = native
                                  ->createBuffer({"TransferBudgetSource",
                                      16u,
                                      rhi::ResourceUsage::CopySrc | rhi::ResourceUsage::CopyDst,
                                      rhi::MemoryUsage::CpuToGpu,
                                      rhi::ResourceState::CopySrc})
                                  .takeValue();
                auto destination = native
                                       ->createBuffer({"TransferBudgetDestination",
                                           16u,
                                           rhi::ResourceUsage::CopyDst,
                                           rhi::MemoryUsage::GpuOnly,
                                           rhi::ResourceState::CopyDst})
                                       .takeValue();
                auto encoder = native->createCommandEncoder(limited).takeValue();
                auto pass = encoder->beginTransferPass({"BudgetCopy"}).takeValue();
                const auto copied =
                    pass->copyBufferToBuffer({source->id(), destination->id(), 0u, 0u, 16u});
                assert(!copied
                    && copied.status().diagnosticIdView()
                        == (failure == 2u ? "RHI-OWNED-BATCH-RESOURCE-REFERENCES"
                                          : "RHI-OWNED-BATCH-RESOURCE-BYTES"));
                assert(!encoder->finish());
            }
            rhi::CommandEncoderDesc cancelDesc{"TransferCancellation"};
            cancelDesc.ownedTransferBatch = ownedTransfer;
            auto abandoned = native->createCommandEncoder(cancelDesc).takeValue();
            abandoned->insertDebugMarker("TransferCancel");
            auto unsubmitted = abandoned->finish().takeValue();
            unsubmitted.reset();
            abandoned.reset();
            EM_ASM({
                // clang-format off
                Module.preinitializedWebGPUDevice.queue.onSubmittedWorkDone=Module.arpTransferQueueDone;
                delete Module.arpTransferQueueDone;
                // clang-format on
            });
        }
        std::cout << (owningTransfer
                ? "OwnedTransferCommandBatch/1 buffer pending bytes lifetime seal budgets passed\n"
                : "PrototypeCommandBatch/4 owning index upload bytes lifetime seal budgets passed\n");
    }
    for (const bool owningTransfer : {false, true}) {
        const rhi::PrototypeCommandBatchBudget ownedAtlas{
            5u, true, 5u, 1024u * 1024u, 4096u, 1000000000u};
        const std::optional<rhi::OwnedTransferCommandBatchBudget> transferAtlas = owningTransfer
            ? std::optional<rhi::OwnedTransferCommandBatchBudget>{{1u,
                  rhi::OwnedTransferBatchDomain::TextureRegionUpload,
                  5u,
                  ownedAtlas.maxCpuBytes,
                  4u,
                  4096u}}
            : std::nullopt;
        if (owningTransfer) {
            EM_ASM({
                // clang-format off
                const q=Module.preinitializedWebGPUDevice.queue;
                Module.arpAtlasQueueDone=q.onSubmittedWorkDone;
                q.onSubmittedWorkDone=function() {
                    return Module.arpAtlasQueueDone.call(this)
                        .then(() => new Promise(resolve => setTimeout(resolve, 50)));
                };
                // clang-format on
            });
        }
        rhi::TextureDesc textureDesc;
        textureDesc.label = "PrototypeAtlas";
        textureDesc.extent = {8u, 8u, 1u};
        textureDesc.format = rhi::TextureFormat::Rgba8Unorm;
        textureDesc.usage =
            rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst | rhi::TextureUsage::CopySrc;
        textureDesc.initialState = rhi::ResourceState::ShaderRead;
        auto texture = native->createTexture(textureDesc).takeValue();
        auto payload = rhi_webgpu::webGpuNativePayloadFor(*texture);
        assert(payload);
        std::weak_ptr<rhi_webgpu::WebGpuNativeTexturePayload> lifetime = payload;
        std::array<std::uint8_t, 512u> pixels{};
        const std::array<std::uint8_t, 4u> color{17u, 83u, 149u, 255u};
        for (std::size_t y = 0; y < 2u; ++y)
            for (std::size_t x = 0; x < 2u; ++x)
                std::memcpy(pixels.data() + y * 256u + x * 4u, color.data(), color.size());
        rhi::UploadTextureDesc update;
        update.destinationTexture = texture->id();
        update.extent = {2u, 2u, 1u};
        update.destinationOffset = {3u, 4u, 0u};
        update.format = textureDesc.format;
        update.bytesPerRow = 256u;
        update.rowsPerImage = 2u;
        update.pixelData = pixels.data();
        update.pixelDataSize = pixels.size();
        const auto record = [&](std::uint32_t version) {
            rhi::CommandEncoderDesc desc{"OwnedAtlas"};
            if (version == 5u) {
                assert(!renderer::detail::configureGuiAtlasUpdateCommands(desc,
                    1u,
                    native->capabilities().explicitFeatures.ordinaryResourceOwnerReservation,
                    owningTransfer ? std::nullopt
                                   : std::optional<rhi::PrototypeCommandBatchBudget>{ownedAtlas},
                    transferAtlas));
                assert(!desc.maxResourceOwners && !desc.maxDescriptorStorageBytes
                    && !desc.maxStagingUploads && !desc.maxStagingUploadMetadataBytes
                    && !desc.maxRecordedCommandCount);
            } else {
                desc.prototypeBatch = ownedAtlas;
                desc.prototypeBatch->contractVersion = version;
            }
            return native->createCommandEncoder(desc).takeValue();
        };
        // /4 must continue rejecting texture updates without queue work.
        {
            auto e = record(4u);
            auto pass = e->beginTransferPass({"ForbiddenAtlas"}).takeValue();
            assert(!pass->uploadTexture(update));
            assert(!e->finish());
        }
        if (owningTransfer) {
            // Texture edges are charged on both transitions and every upload;
            // legacy /5 retains its distinct-resource accounting contract.
            for (bool byteLimit : {false, true}) {
                rhi::CommandEncoderDesc limited{"TextureReferenceBudget"};
                limited.ownedTransferBatch = transferAtlas;
                if (byteLimit)
                    limited.ownedTransferBatch->maxRetainedResourceBytes = 1u;
                else
                    limited.ownedTransferBatch->maxResourceReferences = 1u;
                auto encoder = native->createCommandEncoder(limited).takeValue();
                const auto first = encoder->transition(
                    *texture, {}, rhi::ResourceState::ShaderRead, rhi::ResourceState::CopyDst);
                if (byteLimit)
                    assert(!first
                        && first.status().diagnosticIdView() == "RHI-OWNED-BATCH-RESOURCE-BYTES");
                else {
                    assert(first);
                    auto transfer = encoder->beginTransferPass({"TextureBudget"}).takeValue();
                    const auto uploaded = transfer->uploadTexture(update);
                    assert(!uploaded
                        && uploaded.status().diagnosticIdView()
                            == "RHI-OWNED-BATCH-RESOURCE-REFERENCES");
                }
                assert(!encoder->finish());
            }
        }
        const auto before = native->queue().submitCount();
        auto e = record(5u);
        assert(e->transition(
            *texture, {}, rhi::ResourceState::ShaderRead, rhi::ResourceState::CopyDst));
        auto pass = e->beginTransferPass({"OwnedAtlas"}).takeValue();
        assert(pass->uploadTexture(update));
        std::fill(pixels.begin(), pixels.end(), 0u);
        assert(pass->end());
        pass.reset();
        assert(e->transition(
            *texture, {}, rhi::ResourceState::CopyDst, rhi::ResourceState::ShaderRead));
        texture.reset();
        assert(!lifetime.expired());
        auto command = e->finish();
        if (!command)
            std::fprintf(stderr, "atlas finish: %s\n", command.status().diagnosticId());
        assert(command && native->queue().submitCount() == before);
        const auto result = native->queue().submit(*command.value());
        if (!result.ok())
            std::fprintf(stderr, "atlas submit: %s\n", result.status().diagnosticId());
        assert(result.ok() && !result.completion()->completed());
        const auto nativeTexture = reinterpret_cast<std::uintptr_t>(payload->texture);
        if (owningTransfer) {
            assert(!native->queue().submit(*command.value()).accepted());
            payload.reset();
            std::move(command).takeValue().reset();
            e.reset();
            assert(!lifetime.expired());
            EM_ASM({
                // clang-format off
                Module.preinitializedWebGPUDevice.queue.onSubmittedWorkDone=Module.arpAtlasQueueDone;
                delete Module.arpAtlasQueueDone;
                // clang-format on
            });
        }
        assert(observePrototypeAtlasRegion(nativeTexture) == 1);
        assert(test::WebGpuAsyncWaitFixture::until([&] {
            return result.completion()->completed();
        }));
        payload.reset();
        if (!owningTransfer)
            std::move(command).takeValue().reset();
        e.reset();
        assert(test::WebGpuAsyncWaitFixture::until([&] {
            return lifetime.expired();
        }));
        std::cout << (owningTransfer
                ? "OwnedTransferCommandBatch/1 texture pending region bytes lifetime passed\n"
                : "PrototypeCommandBatch/5 owning atlas region bytes lifetime passed\n");
    }
    rhi::CommandEncoderDesc profile{"PrototypeBatchNativeLifecycle"};
    profile.prototypeBatch = budget;
    // Exercise public encoder admission as well as the frozen-stream validator.
    // The /3 dependency mapping must not open the ordinary or /2 geometry gate.
    for (const auto version : {2u, 3u}) {
        auto geometryProfile = profile;
        geometryProfile.prototypeBatch->contractVersion = version;
        auto vertices = native
                            ->createBuffer({"PrototypeGeometryDependency",
                                16,
                                rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::IndexBuffer,
                                rhi::MemoryUsage::GpuOnly,
                                rhi::ResourceState::Undefined})
                            .takeValue();
        assert(vertices);
        auto e = native->createCommandEncoder(geometryProfile).takeValue();
        assert(e);
        rhi::ResourceBarrierDesc transition;
        transition.resource = vertices->id();
        transition.before = rhi::ResourceState::Undefined;
        transition.after = rhi::ResourceState::ShaderRead;
        transition.sourceStages = rhi::PipelineStage::TopOfPipe;
        transition.destinationStages = rhi::PipelineStage::VertexInput;
        transition.destinationAccess =
            rhi::ResourceAccess::VertexAttributeRead | rhi::ResourceAccess::IndexRead;
        const auto transitioned = e->transition(*vertices, transition);
        if (version == 2) {
            assert(!transitioned.ok()
                && transitioned.status().diagnosticIdView()
                    == "RHI-GEOMETRY-ACCESS-WEBGPU-DEPENDENCY-UNPROVEN");
            assert(!e->finish());
            continue;
        }
        assert(transitioned.ok());
        const auto dependency = e->memoryBarrier(*vertices,
            {vertices->id(),
                rhi::PipelineStage::VertexInput,
                rhi::PipelineStage::VertexInput,
                rhi::ResourceAccess::VertexAttributeRead,
                rhi::ResourceAccess::IndexRead});
        assert(dependency.ok());
        auto c = e->finish();
        assert(c && rhi_webgpu::webGpuNativePayloadFor(*c.value())->commandBatchCompletion());
        const auto submitted = native->queue().submit(*c.value());
        assert(submitted.success && submitted.accepted()
            && rhi_webgpu::webGpuNativePayloadFor(*c.value())
                ->commandBatchCompletion()
                ->completed());
    }
    // Each command uses a genuine native encoder and real scope/queue receipts.
    // Dropping a finished, unsubmitted buffer must drain scopes without work.
    {
        auto e = native->createCommandEncoder(profile).takeValue();
        assert(e);
        e->insertDebugMarker("discard original");
        auto c = e->finish();
        assert(c
            && !rhi_webgpu::webGpuNativePayloadFor(*c.value())
                ->commandBatchCompletion()
                ->completed());
        std::move(c).takeValue().reset();
        e.reset();
        emscripten_sleep(0);
    }
    {
        auto e = native->createCommandEncoder(profile).takeValue();
        assert(e);
        for (int i = 0; i != 5; ++i)
            e->insertDebugMarker("bounded");
        assert(!e->finish());
    }
    {
        auto e = native->createCommandEncoder(profile).takeValue();
        assert(e);
        auto p = rhi_webgpu::webGpuNativePayloadFor(*e);
        assert(p);
        assert(p->preparedRecordingDiagnostic()); // unsupported raw recording poisons the batch
        e->insertDebugMarker("must stay rejected");
        assert(!e->finish());
    }
    {
        auto e = native->createCommandEncoder(profile).takeValue();
        assert(e);
        e->insertDebugMarker("native one shot");
        auto c = e->finish();
        assert(c);
        auto completion = rhi_webgpu::webGpuNativePayloadFor(*c.value())->commandBatchCompletion();
        assert(completion && !completion->completed());
        const auto beforeSubmit = native->queue().submitCount();
        rejects(
            [&] {
                completion->wait().requireSuccess();
            },
            "RHI-PROTOTYPE-BATCH-NOT-SUBMITTED");
        rhi::DummyFence hostFence;
        auto rejected = native->queue().submit(
            *c.value(), &hostFence); // host fence cannot authorize completion
        assert(!rejected.success && !rejected.accepted() && !completion->completed());
        assert(native->queue().submitCount() == beforeSubmit);
        auto submitted = native->queue().submit(*c.value());
        if (!submitted.success || !submitted.accepted())
            std::fprintf(stderr,
                "prototype submit: accepted=%d diagnostic=%s\n",
                int(submitted.accepted()),
                submitted.status().diagnosticId());
        assert(submitted.success && submitted.accepted());
        assert(submitted.completion() == completion);
        completion->wait().requireSuccess();
        assert(completion->completed());
        assert(native->queue().submitCount() == beforeSubmit + 1u);
        static_assert(!std::is_base_of_v<rhi::GpuFence, rhi::GpuCompletion>);
        auto duplicate = native->queue().submit(*c.value());
        assert(!duplicate.success && !duplicate.accepted());
        assert(native->queue().submitCount() == beforeSubmit + 1u);
    }
    {
        auto tiny = profile;
        tiny.prototypeBatch->maxRetainedGpuBytes = 1;
        auto buffer = native
                          ->createBuffer({"PrototypeGpuQuota",
                              16,
                              rhi::ResourceUsage::StorageBuffer,
                              rhi::MemoryUsage::GpuOnly})
                          .takeValue();
        assert(buffer);
        auto e = native->createCommandEncoder(tiny).takeValue();
        assert(e);
        rhi::ResourceBarrierDesc barrier;
        barrier.resource = buffer->id();
        barrier.before = rhi::ResourceState::Undefined;
        barrier.after = rhi::ResourceState::ShaderRead;
        barrier.sourceStages = rhi::PipelineStage::TopOfPipe;
        barrier.destinationStages = rhi::PipelineStage::ComputeShader;
        barrier.destinationAccess = rhi::ResourceAccess::ShaderRead;
        const auto denied = e->transition(*buffer, barrier);
        assert(
            !denied.ok() && denied.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-GPU-BUDGET");
        assert(!e->finish());
    }
    {
        auto timed = profile;
        timed.prototypeBatch->timeoutNanoseconds = 1;
        // Delay delivery of the genuine native queue promise. A 1 ns authored
        // deadline alone is not deterministic with the browser clock precision.
        EM_ASM({
            // clang-format off
            const q = Module.preinitializedWebGPUDevice.queue;
            Module.arpOriginalQueueDone = q.onSubmittedWorkDone;
            q.onSubmittedWorkDone = function() {
                return Module.arpOriginalQueueDone.call(this)
                    .then(() => new Promise(resolve => setTimeout(resolve, 50)));
            };
            // clang-format on
        });
        auto e = native->createCommandEncoder(timed).takeValue();
        assert(e);
        e->insertDebugMarker("accepted native work with authored immediate deadline");
        auto c = e->finish();
        assert(c);
        auto completion = rhi_webgpu::webGpuNativePayloadFor(*c.value())->commandBatchCompletion();
        const auto beforeSubmit = native->queue().submitCount();
        const auto submitted = native->queue().submit(*c.value());
        assert(!submitted.success && submitted.accepted()
            && submitted.diagnostics == "RHI-PROTOTYPE-BATCH-DEADLINE");
        assert(native->queue().submitCount() == beforeSubmit + 1u);
        EM_ASM({
            // clang-format off
            Module.preinitializedWebGPUDevice.queue.onSubmittedWorkDone = Module.arpOriginalQueueDone;
            delete Module.arpOriginalQueueDone;
            // clang-format on
        });
        rejects(
            [&] {
                completion->wait().requireSuccess();
            },
            "RHI-PROTOTYPE-BATCH-DEADLINE");
        std::move(c).takeValue().reset();
        e.reset();
        emscripten_sleep(100);
        assert(!completion->completed()); // callbacks cannot convert terminal failure to success
    }
    {
        auto swapchain =
            native->createSwapchain({"#canvas", {64, 64}, rhi::TextureFormat::Bgra8Unorm, 2})
                .takeValue();
        assert(swapchain);
        auto canvasProfile = profile;
        canvasProfile.prototypeBatch->maxRetainedGpuBytes = 1024 * 1024;
        // Actual acquired images, including expiry at capture, finish, and submit.
        for (int mode = 0; mode != 5; ++mode) {
            emscripten_sleep(0);
            const auto frame = swapchain->acquireNextFrame();
            assert(frame.success);
            auto image = swapchain->acquiredImage(frame);
            assert(image.success && image.texture);
            auto e = native->createCommandEncoder(canvasProfile).takeValue();
            assert(e);
            rhi::ResourceBarrierDesc barrier;
            barrier.resource = image.texture->id();
            assert(image.texture->state() == rhi::ResourceState::Undefined);
            barrier.before = image.texture->state();
            barrier.after = rhi::ResourceState::ColorAttachment;
            barrier.sourceStages = rhi::PipelineStage::TopOfPipe;
            barrier.sourceAccess = rhi::ResourceAccess::None;
            barrier.destinationStages = rhi::PipelineStage::ColorAttachmentOutput;
            barrier.destinationAccess = rhi::ResourceAccess::ColorAttachmentWrite;
            if (mode == 0)
                emscripten_sleep(0);
            const auto recorded = e->transition(*image.texture, barrier);
            if (mode == 0) {
                assert(!recorded.ok()
                    && recorded.status().diagnosticIdView()
                        == "RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED");
                assert(!e->finish());
            } else {
                assert(recorded.ok());
                if (mode == 1)
                    emscripten_sleep(0);
                auto c = e->finish();
                if (mode == 1) {
                    assert(!c);
                } else {
                    assert(c);
                    if (mode == 2)
                        emscripten_sleep(0);
                    if (mode >= 3) {
                        // Resize/surface changes already require explicit frame discard at L2.
                        assert(!swapchain->resize({32, 32}).success);
                        assert(swapchain->discardFrame(frame).success);
                        if (mode == 3)
                            assert(swapchain->resize({64, 64}).success);
                        if (mode == 4)
                            assert(swapchain->setSurfaceAvailable(false).success);
                    }
                    const auto before = native->queue().submitCount();
                    auto completion =
                        rhi_webgpu::webGpuNativePayloadFor(*c.value())->commandBatchCompletion();
                    const auto denied = native->queue().submit(*c.value());
                    assert(!denied.success && !denied.accepted()
                        && denied.diagnostics == "RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED");
                    assert(native->queue().submitCount() == before && !completion->completed());
                    rejects(
                        [&] {
                            completion->wait().requireSuccess();
                        },
                        "RHI-PROTOTYPE-BATCH-ACQUIRED-IMAGE-EXPIRED");
                }
            }
            if (mode < 3)
                assert(swapchain->discardFrame(frame).success);
            if (mode == 4)
                assert(swapchain->setSurfaceAvailable(true).success);
        }
    }
    {
        assert(nativeCaps.ownedGraphicsCommandBatch.mode == rhi::CapabilityMode::Native);
        assert(
            Owned::lowering(rhi::Backend::WebGPU, ownedBudget, nativeCaps.ownedGraphicsCommandBatch)
                .executable);
        rhi::CommandEncoderDesc own{"OwnedGraphicsNativeLifecycle"};
        own.ownedBatch = ownedBudget;
        {
            auto copyDesc = own;
            copyDesc.ownedBatch = copyBudget;
            assert(Owned::lowering(
                       rhi::Backend::WebGPU, copyBudget, nativeCaps.ownedGraphicsCommandBatch)
                       .executable);
            constexpr std::array<std::uint32_t, 4> values{3u, 1u, 4u, 2u};
            auto source = native->createBuffer({"GraphicsCopySource",
                sizeof(values),
                rhi::ResourceUsage::StorageBuffer | rhi::ResourceUsage::CopySrc
                    | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::CpuToGpu,
                rhi::ResourceState::ShaderRead}).takeValue();
            auto destination = native->createBuffer({"GraphicsCopyDestination",
                sizeof(values),
                rhi::ResourceUsage::UniformBuffer | rhi::ResourceUsage::CopySrc
                    | rhi::ResourceUsage::CopyDst,
                rhi::MemoryUsage::GpuOnly,
                rhi::ResourceState::CopyDst}).takeValue();
            assert(native->writeBuffer(*source, values.data(), sizeof(values)));
            auto v1 = native->createCommandEncoder(own).takeValue();
            assert(!v1->beginTransferPass({"GraphicsV1RejectsCopy"}));
            auto encoder = native->createCommandEncoder(copyDesc).takeValue();
            assert(encoder->transition(*source,
                {source->id(), {}, rhi::ResourceState::ShaderRead, rhi::ResourceState::CopySrc,
                    rhi::PipelineStage::ComputeShader, rhi::PipelineStage::Transfer,
                    rhi::ResourceAccess::ShaderRead, rhi::ResourceAccess::TransferRead}));
            auto transfer = encoder->beginTransferPass({"GraphicsV2BufferCopy"}).takeValue();
            assert(transfer->copyBufferToBuffer(
                {source->id(), destination->id(), 0u, 0u, sizeof(values)}));
            assert(transfer->end());
            assert(encoder->transition(*destination,
                {destination->id(), {}, rhi::ResourceState::CopyDst, rhi::ResourceState::ShaderRead,
                    rhi::PipelineStage::Transfer, rhi::PipelineStage::VertexShader,
                    rhi::ResourceAccess::TransferWrite, rhi::ResourceAccess::ShaderRead}));
            auto commands = encoder->finish().takeValue();
            const auto submitted = native->queue().submit(*commands);
            assert(submitted.accepted() && submitted.success);
            assert(test::WebGpuAsyncWaitFixture::until(
                [&] { return submitted.completion()->completed(); }));
            auto copied = rhi_webgpu::webGpuNativePayloadFor(*destination);
            assert(observePrototypeTransferBytes(reinterpret_cast<std::uintptr_t>(copied->buffer),
                       reinterpret_cast<const std::uint8_t*>(values.data()),
                       sizeof(values)) == 1);
        }
        for (bool impossibleCount : {false, true}) {
            auto insufficient = own;
            insufficient.ownedBatch->maxCommands =
                impossibleCount ? UINT32_MAX : ownedBudget.maxCommands;
            insufficient.ownedBatch->maxCpuBytes = impossibleCount ? ownedBudget.maxCpuBytes : 1u;
            const auto before = native->queue().submitCount();
            const auto denied = native->createCommandEncoder(insufficient);
            assert(!denied && denied.status().diagnosticIdView() == "RHI-OWNED-BATCH-CPU-BUDGET");
            assert(native->queue().submitCount() == before);
        }

        // Delay genuine delivery without fabricating success or completion.
        EM_ASM({
            // clang-format off
            const q=Module.preinitializedWebGPUDevice.queue;
            Module.arpOwnedOriginalQueueDone=q.onSubmittedWorkDone;
            q.onSubmittedWorkDone=function() {
                return Module.arpOwnedOriginalQueueDone.call(this)
                    .then(() => new Promise(resolve => setTimeout(resolve, 50)));
            };
            // clang-format on
        });
        auto buffer = native
                          ->createBuffer({"OwnedPendingResource",
                              16u,
                              rhi::ResourceUsage::StorageBuffer,
                              rhi::MemoryUsage::GpuOnly,
                              rhi::ResourceState::Undefined})
                          .takeValue();
        const auto transitionOwned = [](rhi::CommandEncoder& encoder, rhi::GpuBuffer& input) {
            rhi::ResourceBarrierDesc barrier;
            barrier.resource = input.id();
            barrier.before = rhi::ResourceState::Undefined;
            barrier.after = rhi::ResourceState::ShaderRead;
            barrier.sourceStages = rhi::PipelineStage::TopOfPipe;
            barrier.sourceAccess = rhi::ResourceAccess::None;
            barrier.destinationStages = rhi::PipelineStage::ComputeShader;
            barrier.destinationAccess = rhi::ResourceAccess::ShaderRead;
            return encoder.transition(input, barrier);
        };
        auto owner = rhi_webgpu::webGpuNativePayloadFor(*buffer);
        std::weak_ptr<rhi_webgpu::WebGpuNativeBufferPayload> lifetime = owner;
        auto e = native->createCommandEncoder(own).takeValue();
        assert(e);
        assert(transitionOwned(*e, *buffer));
        auto c = e->finish();
        assert(c);
        buffer.reset();
        owner.reset();
        const auto before = native->queue().submitCount();
        auto submitted = native->queue().submit(*c.value());
        assert(submitted.accepted() && submitted.success
            && submitted.completion()->kind() == rhi::GpuCompletionKind::Native);
        assert(native->queue().submitCount() == before + 1u);
        for (unsigned i = 0; i < 30u; ++i) {
            assert(submitted.completion()->poll().state == rhi::GpuCompletionState::Pending);
            assert(!lifetime.expired());
        }
        assert(!native->queue().submit(*c.value()).accepted());
        std::move(c).takeValue().reset();
        e.reset();
        assert(!lifetime.expired());
        EM_ASM({
            // clang-format off
            Module.preinitializedWebGPUDevice.queue.onSubmittedWorkDone=Module.arpOwnedOriginalQueueDone;
            delete Module.arpOwnedOriginalQueueDone;
            // clang-format on
        });
        assert(test::WebGpuAsyncWaitFixture::until([&] {
            return submitted.completion()->completed();
        }));
        assert(test::WebGpuAsyncWaitFixture::until([&] {
            return lifetime.expired();
        }));
        for (bool byteLimit : {false, true}) {
            auto limited = own;
            limited.ownedBatch->maxResourceReferences = byteLimit ? 32u : 1u;
            limited.ownedBatch->maxRetainedResourceBytes =
                byteLimit ? 1u : ownedBudget.maxRetainedResourceBytes;
            auto b = native
                         ->createBuffer({"OwnedBudget",
                             16u,
                             rhi::ResourceUsage::StorageBuffer,
                             rhi::MemoryUsage::GpuOnly,
                             rhi::ResourceState::Undefined})
                         .takeValue();
            auto encoder = native->createCommandEncoder(limited).takeValue();
            const auto first = transitionOwned(*encoder, *b);
            if (byteLimit)
                assert(!first
                    && first.status().diagnosticIdView() == "RHI-OWNED-BATCH-RESOURCE-BYTES");
            else {
                assert(first);
                const auto second = encoder->memoryBarrier(*b,
                    {b->id(),
                        rhi::PipelineStage::ComputeShader,
                        rhi::PipelineStage::ComputeShader,
                        rhi::ResourceAccess::ShaderRead,
                        rhi::ResourceAccess::ShaderRead});
                assert(!second
                    && second.status().diagnosticIdView() == "RHI-OWNED-BATCH-RESOURCE-REFERENCES");
            }
            assert(!encoder->finish());
        }
        // A finished, unsubmitted owned batch cancels without waiting for callbacks.
        auto abandoned = native->createCommandEncoder(own).takeValue();
        abandoned->insertDebugMarker("OwnedCancel");
        auto unsubmitted = abandoned->finish();
        assert(unsubmitted);
        std::move(unsubmitted).takeValue().reset();
        abandoned.reset();
        emscripten_sleep(0);
        std::cout
            << "OwnedGraphicsCommandBatch/1 native pending ownership budgets cancellation oneShot passed\n";
    }
    // Both transfer domains quarantine uncertain native work until physical loss.
    std::weak_ptr<rhi_webgpu::WebGpuNativeBufferPayload> uncertainBuffer;
    std::weak_ptr<rhi_webgpu::WebGpuNativeTexturePayload> uncertainTexture;
    std::array<core::SharedPtr<const rhi::GpuCompletion>, 2> uncertainCompletions;
    for (unsigned domain = 0u; domain < 2u; ++domain) {
        rhi::CommandEncoderDesc recording{"OwnedTransferUncertain"};
        recording.ownedTransferBatch = rhi::OwnedTransferCommandBatchBudget{1u,
            domain == 0u ? rhi::OwnedTransferBatchDomain::BufferCopy
                         : rhi::OwnedTransferBatchDomain::TextureRegionUpload,
            8u,
            1048576u,
            8u,
            4096u};
        auto encoder = native->createCommandEncoder(recording).takeValue();
        auto pass = encoder->beginTransferPass({"UncertainTransfer"}).takeValue();
        if (domain == 0u) {
            auto source = native
                              ->createBuffer({"UncertainTransferSource",
                                  16u,
                                  rhi::ResourceUsage::CopySrc | rhi::ResourceUsage::CopyDst,
                                  rhi::MemoryUsage::CpuToGpu,
                                  rhi::ResourceState::CopySrc})
                              .takeValue();
            auto destination = native
                                   ->createBuffer({"UncertainTransferDestination",
                                       16u,
                                       rhi::ResourceUsage::CopyDst,
                                       rhi::MemoryUsage::GpuOnly,
                                       rhi::ResourceState::CopyDst})
                                   .takeValue();
            const std::array<std::uint32_t, 4> values{1u, 2u, 3u, 4u};
            assert(native->writeBuffer(*source, values.data(), sizeof(values)));
            source->sealWrites();
            uncertainBuffer = rhi_webgpu::webGpuNativePayloadFor(*source);
            assert(pass->copyBufferToBuffer({source->id(), destination->id(), 0u, 0u, 16u}));
        } else {
            rhi::TextureDesc desc;
            desc.label = "UncertainTransferTexture";
            desc.extent = {1u, 1u, 1u};
            desc.format = rhi::TextureFormat::Rgba8Unorm;
            desc.usage = rhi::TextureUsage::CopyDst | rhi::TextureUsage::Sampled;
            desc.initialState = rhi::ResourceState::CopyDst;
            auto texture = native->createTexture(desc).takeValue();
            uncertainTexture = rhi_webgpu::webGpuNativePayloadFor(*texture);
            std::array<std::uint8_t, 256> pixels{};
            rhi::UploadTextureDesc update;
            update.destinationTexture = texture->id();
            update.extent = {1u, 1u, 1u};
            update.format = desc.format;
            update.bytesPerRow = 256u;
            update.rowsPerImage = 1u;
            update.pixelData = pixels.data();
            update.pixelDataSize = pixels.size();
            assert(pass->uploadTexture(update));
        }
        assert(pass->end());
        pass.reset();
        auto command = encoder->finish().takeValue();
        EM_ASM({
            // clang-format off
            const q=Module.preinitializedWebGPUDevice.queue;
            Module.arpTransferSubmit=q.submit;
            q.submit=function(commands){
                Module.arpTransferSubmit.call(this,commands);
                throw Error('Transfer fixture: unknown effects after actual submission');
            };
            // clang-format on
        });
        const auto submitted = native->queue().submit(*command);
        assert(submitted.accepted() && !submitted.ok() && submitted.completion());
        assert(
            submitted.status().diagnosticIdView() == "RHI-PROTOTYPE-BATCH-QUEUE-INVOKE-UNCERTAIN");
        uncertainCompletions[domain] = submitted.completion();
        command.reset();
        encoder.reset();
        EM_ASM({
            // clang-format off
            Module.preinitializedWebGPUDevice.queue.submit=Module.arpTransferSubmit;
            delete Module.arpTransferSubmit;
            // clang-format on
        });
        emscripten_sleep(16);
        assert(domain == 0u ? !uncertainBuffer.expired() : !uncertainTexture.expired());
    }
    // Genuine device loss rejects new execution and retires original callbacks.
    {
        auto e = native->createCommandEncoder(profile).takeValue();
        assert(e);
        e->insertDebugMarker("device loss");
        auto c = e->finish();
        assert(c);
        auto completion = rhi_webgpu::webGpuNativePayloadFor(*c.value())->commandBatchCompletion();
        EM_ASM({
            // clang-format off
            Module.preinitializedWebGPUDevice.destroy();
            // clang-format on
        });
        // Observe the genuine device-lost promise before testing loss admission.
        for (int i = 0; i != 1000 && !rhi_webgpu::webGpuNativeDeviceLost(); ++i)
            emscripten_sleep(1);
        assert(rhi_webgpu::webGpuNativeDeviceLost());
        assert(test::WebGpuAsyncWaitFixture::until([&] {
            return uncertainBuffer.expired() && uncertainTexture.expired();
        }));
        for (const auto& receipt : uncertainCompletions)
            assert(receipt->poll().state == rhi::GpuCompletionState::Failed);
        std::cout
            << "OwnedTransferCommandBatch/1 uncertain buffer texture physical loss custody passed\n";
        auto rejected = native->queue().submit(*c.value());
        assert(!rejected.success && !rejected.accepted() && !completion->completed());
        assert(rejected.status().diagnosticIdView() == "RHI-DEVICE-LOST");
        assert(native->availability().state == rhi::DeviceAvailabilityState::Lost);
        // The immutable capability snapshot cannot grant admission after loss.
        rejects(
            [&] {
                completion->wait().requireSuccess();
            },
            "RHI-PROTOTYPE-BATCH-DEVICE-LOST");
    }
    std::cout
        << "PrototypeCommandBatch/2 native capability discard capacity unsupported fence deadline lease oneShot deviceLoss passed\n";
#endif
    std::cout << "PrototypeCommandBatch/2 contract and default-path negatives passed\n";
}
