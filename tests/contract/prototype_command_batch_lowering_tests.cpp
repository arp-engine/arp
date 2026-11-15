#include "rhi/frontend/command/prototype_command_batch_validation.h"
#include "rhi/semantics/buffer_upload_recording.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/index_buffer_upload.h"
#include "rhi/semantics/prototype_texture_upload.h"

#include <cassert>

using namespace arp::rhi;

int main()
{
    using Contract = PrototypeCommandBatchContract;
    PrototypeCommandBatchBudget budget{Contract::version, true, 4, 4096, 1024, 1000000000};
    PrototypeCommandBatchCapabilities caps{
        Contract::version, PrototypeCommandBatchMode::Prototype, true, true, true, true};
    for (auto backend : {Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGL}) {
        const auto denied = Contract::lowering(backend, budget, caps);
        assert(!denied.executable && denied.mode == PrototypeCommandBatchMode::DiagnosticFailure
            && denied.diagnostic);
    }
    const auto approved = Contract::lowering(Backend::WebGPU, budget, caps);
    assert(approved.executable && approved.mode == PrototypeCommandBatchMode::Prototype
        && !approved.diagnostic);
    for (int i = 0; i != 6; ++i) {
        auto missing = caps;
        if (i == 0)
            missing.contractVersion = 0;
        if (i == 1)
            missing.mode = PrototypeCommandBatchMode::DiagnosticFailure;
        if (i == 2)
            missing.boundedRecording = false;
        if (i == 3)
            missing.nativeCompletion = false;
        if (i == 4)
            missing.passBoundaryOrdering = false;
        if (i == 5)
            missing.acquiredImageLeaseValidation = false;
        assert(!Contract::lowering(Backend::WebGPU, budget, missing).executable);
    }
    for (std::uint32_t version : {0u, 1u, 6u}) {
        auto old = budget;
        old.contractVersion = version;
        assert(!Contract::lowering(Backend::WebGPU, old, caps).executable);
    }
    auto previous = budget;
    previous.contractVersion = 2;
    assert(Contract::lowering(Backend::WebGPU, previous, caps).executable);
    auto oldCaps = caps;
    oldCaps.contractVersion = 2;
    assert(!Contract::lowering(Backend::WebGPU, budget, oldCaps).executable);
    assert(Contract::lowering(Backend::WebGPU, previous, oldCaps).executable);
    previous.contractVersion = 3;
    oldCaps.contractVersion = 3;
    assert(Contract::lowering(Backend::WebGPU, previous, oldCaps).executable);
    assert(!Contract::lowering(Backend::WebGPU, budget, oldCaps).executable);
    auto implicit = budget;
    implicit.optIn = false;
    assert(!Contract::lowering(Backend::WebGPU, implicit, caps).executable);
    assert(!Contract::lowering(Backend::WebGPU, budget, {}).executable);

    RenderPassDesc pass;
    assert(!semantics::PrototypeCommandBatchPassContract::validate(pass));
    pass.subpasses.resize(2);
    assert(semantics::PrototypeCommandBatchPassContract::validate(pass));
    pass.subpasses.clear();
    pass.layeredRendering = true;
    assert(semantics::PrototypeCommandBatchPassContract::validate(pass));

    using Lowering = semantics::PrototypeCommandBatchBarrierLowering;
    ResourceBarrierDesc b;
    b.resource = {1};
    b.sourceStages = PipelineStage::TopOfPipe;
    b.after = ResourceState::ShaderWrite;
    b.destinationStages = PipelineStage::ComputeShader;
    b.destinationAccess = ResourceAccess::ShaderRead | ResourceAccess::ShaderWrite;
    assert(!Lowering::transition(b, false));
    b.before = ResourceState::ShaderWrite;
    b.sourceStages = PipelineStage::ComputeShader;
    b.sourceAccess = ResourceAccess::ShaderWrite;
    b.after = ResourceState::ShaderRead;
    b.destinationStages = PipelineStage::FragmentShader;
    b.destinationAccess = ResourceAccess::ShaderRead;
    assert(!Lowering::transition(b, false));
    auto valid = b;
    b.destinationStages = PipelineStage::ColorAttachmentOutput;
    assert(Lowering::transition(b, false));
    b = valid;
    b.before = ResourceState::CopyDst;
    b.sourceStages = PipelineStage::Transfer;
    b.sourceAccess = ResourceAccess::TransferWrite;
    assert(Lowering::transition(b, false));
    b = valid;
    b.after = b.before;
    assert(Lowering::transition(b, false));
    b = valid;
    b.after = ResourceState::Present;
    b.destinationStages = PipelineStage::Present;
    b.destinationAccess = ResourceAccess::PresentRead;
    assert(!Lowering::transition(b, true));
    assert(Lowering::transition(b, false));
    b = valid;
    b.before = ResourceState::Undefined;
    assert(Lowering::transition(b, true)); // discard cannot retain shader-write scope

    ResourceMemoryBarrierDesc m{{1},
        PipelineStage::ComputeShader,
        PipelineStage::ComputeShader,
        ResourceAccess::ShaderWrite,
        ResourceAccess::ShaderRead};
    assert(!Lowering::memory(m, ResourceState::ShaderWrite));
    assert(Lowering::memory(m, ResourceState::ShaderRead));
    m.destinationStages = PipelineStage::DrawIndirect;
    m.destinationAccess = ResourceAccess::IndirectCommandRead;
    assert(Lowering::memory(m, ResourceState::ShaderWrite));
    m.destinationStages = PipelineStage::FragmentShader;
    m.destinationAccess = ResourceAccess::ShaderRead | ResourceAccess::ColorAttachmentRead;
    assert(Lowering::memory(m, ResourceState::ShaderWrite));
    b = valid;
    b.destinationStages = PipelineStage::VertexInput;
    b.destinationAccess = ResourceAccess::VertexAttributeRead | ResourceAccess::IndexRead;
    assert(Lowering::transition(b, false, 2));
    assert(!Lowering::transition(b, false, 3));
    assert(Lowering::transition(b, true, 3));
    b.destinationAccess = ResourceAccess::TransferRead;
    assert(Lowering::transition(b, false, 3));

    b.before = ResourceState::CopyDst;
    b.after = ResourceState::ShaderRead;
    b.sourceStages = PipelineStage::Transfer;
    b.sourceAccess = ResourceAccess::TransferWrite;
    b.destinationStages = PipelineStage::VertexInput;
    b.destinationAccess = ResourceAccess::IndexRead;
    assert(!Lowering::transition(b, false, 4));
    assert(Lowering::transition(b, false, 3));
    assert(Lowering::transition(b, true, 4));
    b.destinationStages = PipelineStage::FragmentShader;
    b.destinationAccess = ResourceAccess::ShaderRead;
    assert(Lowering::transition(b, false, 4));

    // /5 preserves texture update regions and excludes /4 vertex/transfer domains.
    assert(!Lowering::transition(b, true, 5));
    assert(Lowering::transition(b, false, 5));
    b.after = ResourceState::ColorAttachment;
    b.destinationStages = PipelineStage::ColorAttachmentOutput;
    b.destinationAccess = ResourceAccess::ColorAttachmentWrite;
    assert(Lowering::transition(b, true, 5));
    TextureDesc atlas;
    atlas.extent = {8u, 8u, 1u};
    atlas.format = TextureFormat::Rgba8Unorm;
    atlas.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
    std::array<std::uint8_t, 512> pixels{};
    semantics::PrototypeTextureUploadContract::Input region;
    region.format = atlas.format;
    region.extent = {2u, 2u, 1u};
    region.destinationOffset = {3u, 4u, 0u};
    region.bytesPerRow = 256u;
    region.rowsPerImage = 2u;
    region.hasPixelData = true;
    region.pixelDataSize = pixels.size();
    using TextureUpdate = semantics::PrototypeTextureUploadContract;
    assert(!TextureUpdate::inspect(atlas, region));
    region.destinationOffset.width = 7u;
    assert(TextureUpdate::inspect(atlas, region));
    region.destinationOffset.width = 3u;
    region.bytesPerRow = 8u;
    assert(TextureUpdate::inspect(atlas, region));
    region.bytesPerRow = 256u;
    region.pixelDataSize = 256u;
    assert(TextureUpdate::inspect(atlas, region));
    region.pixelDataSize = pixels.size();
    atlas.arrayLayerCount = 2u;
    assert(TextureUpdate::inspect(atlas, region));

    using Upload = semantics::BufferUploadRecordingContract;
    std::optional<PrototypeCommandBatchBudget> transfer = budget;
    transfer->contractVersion = 4u;
    transfer->maxCommands = 4;
    assert(!Upload::inspect(Backend::WebGPU, transfer, caps, 1, 4096));
    assert(Upload::inspect(Backend::WebGPU, transfer, caps, 2, 4096));
    assert(Upload::inspect(Backend::WebGPU, transfer, caps, 1, 4095));
    assert(Upload::inspect(Backend::WebGPU, transfer, {}, 1, 4096));
    for (auto backend : {Backend::Null, Backend::Vulkan, Backend::Metal, Backend::WebGL}) {
        assert(Upload::inspect(backend, transfer, caps, 1, 4096));
        assert(
            !semantics::IndexBufferUploadContract::lowering(backend, &*transfer, caps).available);
    }
    assert(semantics::IndexBufferUploadContract::lowering(Backend::WebGPU, &*transfer, caps)
            .available);
    assert(!semantics::IndexBufferUploadContract::lowering(Backend::WebGPU).available);
    CommandEncoderDesc commands;
    Upload::configure(commands, transfer, 1);
    assert(commands.prototypeBatch && !commands.maxResourceOwners
        && !commands.maxRecordedCommandCount);
    commands = {};
    Upload::configure(commands, {}, 1);
    assert(!commands.prototypeBatch && *commands.maxResourceOwners == 2u
        && *commands.maxRecordedCommandCount == 4u);
    transfer->contractVersion = 3;
    assert(Upload::inspect(Backend::WebGPU, transfer, caps, 1, 4096));
}
