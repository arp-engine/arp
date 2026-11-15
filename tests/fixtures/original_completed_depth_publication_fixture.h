#pragma once
#include "completed_depth_texture_source_fixture.h"
#include "original_command_upload_stream_builder_fixture.h"
#include "rhi/backends/webgpu/webgpu_canonical_issuer_preparation.h"
#include "rhi/frontend/bindless/bindless_snapshot.h"
#include "rhi/gpu_extensions.h"
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
#include "webgpu_async_wait_fixture.h"
#include "webgpu_completed_depth_texel_readback_fixture.h"
#include "webgpu_original_device_fixture.h"
#endif

namespace arp::test {
// Reuses OrderedCopyAttachment/1's resource-only clear vocabulary on Registry9.
// Ordinary descriptors consume authentic completed cells through the original journal.
class OriginalCompletedDepthPublicationFixture final {
    static constexpr std::uint64_t bytes = 65536u;

    static void require(const char* id)
    {
        if (id)
            std::fprintf(stderr, "public depth initializer: %s\n", id);
        assert(!id);
    }

public:
    static void verify()
    {
#if defined(ARP_RHI_WEBGPU_NATIVE_PAYLOADS_HAS_NATIVE)
        using namespace rhi;
        using namespace rhi_webgpu;
        using K = CommandUsageKind;
        using Sources = OriginalCommandResourceSources;
        using Root = OriginalCommandStateTransaction;
        using Admission = WebGpuCanonicalColdAdmission;
        using Issuer = WebGpuCanonicalIssuerPreparation;
        std::array<std::shared_ptr<core::CpuMemoryQuota>, 9u> q;
        for (auto& quota : q)
            quota = core::makeShared<core::CpuMemoryQuota>(bytes);
        const auto run = [&] {
            auto device = createWebGpuRhiDevice(
                WebGpuOriginalDeviceFixture::describe(
                    "public depth initializer", 20u, kL2AtomicPushConstantLimitBytes, bytes))
                              .takeValue();
            assert(device);
            require(device->prepareOriginalDeviceLifetime({1u, true, 1u, 2u, bytes}, q[0])
                    .diagnosticId());
            require(device->prepareOriginalDeviceNativeLoss({{1u, true, 1u, 1u, bytes}, 1u}, q[1])
                    .diagnosticId());
            const char* id = nullptr;
            auto loss = device->observeOriginalDeviceNativeLoss();
            loss.status().requireSuccess();
            assert(loss);
            OriginalResourceRegistrationBudget registry{9u, true, 0u, 1u, 3u, 32u, bytes};
            registry.maxDescriptorArenas = registry.maxDescriptorSets = 1u;
            require(device
                    ->prepareOriginalDescriptorNativeLossRegistration(
                        {3u, true}, registry, q[2], loss.value())
                    .diagnosticId());
            TextureDesc desc;
            desc.label = "completed depth";
            desc.extent = {2u, 2u, 1u};
            desc.mipLevelCount = 2u;
            desc.format = TextureFormat::D32Float;
            desc.usage =
                TextureUsage::Sampled | TextureUsage::RenderAttachment | TextureUsage::CopySrc;
            core::UniquePtr<GpuTexture> texture;
            {
                core::CpuMemoryQuotaScope allocation(q[3]);
                texture = device
                              ->createOriginalContentTexture(
                                  desc, {2u, true, 1u, 1u, 20u, 4u, bytes, 2u}, q[4])
                              .takeValue();
            }
            require(id);
            assert(texture);
            auto parent = OriginalCommandTextureLease::prepareOriginal(
                texture, {1u, true, 2u, bytes}, q[5], id);
            require(id);
            assert(parent);
            std::array<std::shared_ptr<const OriginalCommandTextureViewSource>, 3u> views;
            for (std::uint32_t i = 0u; i < views.size(); ++i) {
                TextureViewDesc vd;
                vd.format = desc.format;
                vd.aspect = TextureAspect::Depth;
                vd.usage = i == 2u ? TextureUsage::Sampled : TextureUsage::RenderAttachment;
                vd.baseMipLevel = i == 2u ? 0u : i;
                vd.mipLevelCount = i == 2u ? 2u : 1u;
                core::UniquePtr<GpuTextureView> view;
                {
                    core::CpuMemoryQuotaScope allocation(q[3]);
                    view = device->createTextureView(*parent->originalObject(), vd).takeValue();
                }
                assert(view);
                auto lease = OriginalCommandTextureViewLease::prepareOriginal(
                    view, {1u, true, 2u, bytes}, q[5], id);
                require(id);
                views[i] = OriginalCommandTextureViewSource::prepareOriginal(
                    lease, parent, {1u, true, 5u, bytes}, q[5], id);
                require(id);
                assert(views[i]);
            }
            const std::array<Sources::Source, 4u> retained{parent, views[0], views[1], views[2]};
            OriginalCommandAdmissionBudget authored;
            authored.contractVersion = 1u;
            authored.prototypeOptIn = true;
            authored.maxCommands = 6u;
            authored.maxReferences = 3u;
            authored.maxInputDescriptors = 3u;
            authored.maxGraphOwners = 128u;
            authored.maxStateObservations = 3u;
            authored.maxTextureRanges = 3u;
            authored.maxStateTransactions = 1u;
            authored.maxPassAttachmentReferences = 2u;
            authored.maxNativePayloadObjects = 4u;
            constexpr auto lifecycle = Admission::selectedRequirements().capacity;
            authored.maxPendingSubmissions = lifecycle.pendingSubmissions;
            authored.maxCallbackTickets = lifecycle.callbackTickets;
            authored.maxCallbackRegistrations = lifecycle.callbackRegistrations;
            authored.maxSourceOwners[static_cast<std::size_t>(CommandReferenceDomain::Texture)] =
                1u;
            authored
                .maxSourceOwners[static_cast<std::size_t>(CommandReferenceDomain::TextureView)] =
                3u;
            authored.maxCpuBytes.fill(bytes);
            auto sources =
                Sources::prepareOriginal(retained.data(), retained.size(), authored, q[5], id);
            require(id);
            assert(sources);
            const auto clearOriginalMips = [&](std::uint32_t mode,
                                               const std::shared_ptr<
                                                   const OriginalCompletedDepthTextureSource>&
                                                   readProof = {}) {
                const bool update = mode == 1u;
                const bool readOnly = mode == 2u || mode == 3u;
                std::array<CommandUsage, 6u> commands{{{K::TextureBarrier, 0u, 1u},
                    {K::BeginRenderPass, 1u, 1u},
                    {K::EndRenderPass, 2u, 0u},
                    {K::BeginRenderPass, 2u, 1u},
                    {K::EndRenderPass, 3u, 0u},
                    {K::Finish, 3u, 0u}}};
                // A later write touches mip0 only. Mip1 must keep its independently
                // completed generation; a whole uniform expectation cannot replace it.
                const std::size_t commandCount = readOnly ? 2u : update ? 4u : commands.size();
                const std::size_t referenceCount = readOnly ? 1u : update ? 2u : 3u;
                if (readOnly)
                    commands[1] = {K::Finish, 1u, 0u};
                if (update)
                    commands[3] = {K::Finish, 2u, 0u};
                const std::array<OriginalCommandUsage::Reference, 3u> refs{{{0u}, {1u}, {2u}}};
                core::pmr::Vector<CommandVariableArguments::Input> fields;
                for (std::size_t i = 0u; i < commandCount; ++i)
                    fields.push_back({*CommandScalarArguments::capture(
                        commands[i].kind, CommandScalarArguments::None{})});
                ResourceBarrierDesc barrier{parent->resource(),
                    {0u, 2u, 0u, 1u, TextureAspect::Depth},
                    update || readOnly ? ResourceState::DepthAttachment : ResourceState::Undefined,
                    readOnly ? ResourceState::CopySrc : ResourceState::DepthAttachment};
                barrier.sourceStages =
                    update || readOnly ? PipelineStage::DepthStencil : PipelineStage::TopOfPipe;
                barrier.sourceAccess = update || readOnly
                    ? (ResourceAccess::DepthStencilRead | ResourceAccess::DepthStencilWrite)
                    : ResourceAccess::None;
                // OrderedCopyAttachment/1 permits exact transfer/attachment scopes.
                // Exercise a genuine read-only transition within that existing domain;
                // this fixture grants no shader-state lowering or shader consumption.
                barrier.destinationStages =
                    readOnly ? PipelineStage::Transfer : PipelineStage::DepthStencil;
                barrier.destinationAccess = readOnly
                    ? ResourceAccess::TransferRead
                    : ResourceAccess::DepthStencilRead | ResourceAccess::DepthStencilWrite;
                core::pmr::Vector<OriginalCommandInputs::OriginalDescriptor> records;
                records.push_back(
                    {0u, *ResourceDependencyArguments::capture(K::TextureBarrier, barrier)});
                for (std::uint32_t i = 0u; i < (readOnly ? 0u : update ? 1u : 2u); ++i) {
                    RenderPassDesc pass;
                    pass.hasDepthStencilAttachment = true;
                    auto& depth = pass.depthStencilAttachment;
                    depth.target = views[i]->resource();
                    depth.format = desc.format;
                    depth.depthLoadOp = LoadOp::Clear;
                    depth.depthStoreOp = StoreOp::Store;
                    depth.stencilLoadOp = LoadOp::DontCare;
                    depth.stencilStoreOp = StoreOp::DontCare;
                    depth.depthClearValue = (i + 1u) * (update ? 0.125f : 0.25f);
                    auto frozen = RenderPassArguments::prepareOriginal(
                        pass, {1u, true, 0u, 0u, 0u, 0u, 0u, bytes}, q[6], id);
                    require(id);
                    assert(frozen);
                    records.push_back({1u + 2u * i, frozen});
                }
                auto inputs = OriginalCommandUploadStreamBuilderFixture::prepareRetained(sources,
                    commands.data(),
                    commandCount,
                    refs.data(),
                    referenceCount,
                    fields.data(),
                    records.data(),
                    records.size(),
                    {},
                    q[6],
                    id);
                require(id);
                assert(inputs);
                std::uint32_t owners = 0u, registrations = 0u;
                require(Sources::registeredOwnerUnion(
                    sources, inputs->retainedOwnerCount() + 1u, 128u, 128u, owners, registrations));
                OriginalCommandStateAdmissionBudget state{
                    1u, true, 1u, registrations, 3u, 3u, owners, bytes};
                auto graph = OriginalCommandResourceStates::prepareOriginal(
                    inputs, *device, state, q[7], id);
                require(id);
                assert(graph);
                state.maxRetainedOwners += 2u;
                auto root = Root::prepareOriginalOwnership(graph, *device, state, q[8], id);
                require(id);
                assert(root);
                const OriginalCommandStateSequenceBudget sequence{1u, true, 6u, 0u, 16u, 16u};
                OriginalTextureContentPlanBudget content{2u, true, 1u, 0u, 2u, 4u, 60u, 4096u};
                require(root->materializeOriginalPrototypePlan(sequence, content));
                const auto verifyReadProof = [&] {
                    assert(readProof);
                    require(OriginalCompletedDepthTextureSource::validateOriginal(readProof));
                    require(WebGpuCanonicalNativeClosure::validateCompletedDepthTextureInput(
                        {readProof,
                            ResourceState::ShaderRead,
                            PipelineStage::ComputeShader,
                            ResourceAccess::ShaderRead},
                        views[2],
                        {1u,
                            true,
                            2u,
                            20u,
                            OriginalCompletedDepthTextureSource::completeRetainedOwnerCount}));
                    require(root->validate());
                };
                if (mode == 3u) {
                    require(root->applyOriginalPrototypePlan());
                    assert(root->status() == Root::Status::Pending && !root->journalEmpty());
                    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
                    verifyReadProof();
                    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
                    assert(!parent->originalObject()->observeOriginalCommittedState(
                        barrier.textureSubresources));
                    require(root->abandonOriginalPendingOwnership());
                    assert(root->status() == Root::Status::Abandoned && root->journalEmpty());
                    require(OriginalCompletedDepthTextureSource::validateOriginal(readProof));
                    return;
                }
                auto closure = WebGpuCanonicalNativeClosure::prepareOriginalLossBound(
                    root, *device, {1u, true, 4u, 4u, 128u, 20u, bytes}, loss.value(), id);
                require(id);
                assert(closure);
                OriginalCommandNativeColdBudget cold{
                    2u, true, 6u, 1u, 1u, 2u, 3u, 3u, 1u, 1u, 1u, 128u, bytes, 0u, 2u};
                Admission::Requirements required;
                require(Admission::deriveRequirements(root, cold, required));
                auto submission = core::makeShared<core::CpuMemoryQuota>(bytes),
                     callback = core::makeShared<core::CpuMemoryQuota>(bytes);
                auto seal = OriginalCommandRecordingSeal::prepareOriginal(root,
                    *device,
                    {1u, true, 1u, 8u, 8u, 128u, 128u, 128u, bytes, bytes, bytes},
                    submission,
                    callback,
                    id);
                require(id);
                assert(seal);
                auto reservation = OriginalCommandLifecycleReservation::prepareOriginal(
                    seal, required.capacity, id);
                require(id);
                assert(reservation);
                auto admission = Admission::prepareOriginal(closure, reservation, cold, id);
                require(id);
                assert(admission);
                auto command = WebGpuCanonicalColdCommand::prepareOriginal(
                    admission, {1u, true, 1u, 128u, bytes}, id);
                require(id);
                assert(command);
                auto custody = WebGpuCanonicalCallbackCustody::prepareOriginal(
                    command, {1u, true, 1u, 8u, 128u, bytes, bytes}, id);
                require(id);
                assert(custody);
                OriginalCommandCopyPassLoweringBudget loweringBudget{
                    2u, true, 0u, 0u, 128u, bytes, 2u};
                auto lowering =
                    WebGpuCanonicalCopyPassLowering::prepareOriginal(custody, loweringBudget, id);
                require(id);
                assert(lowering);
                auto issuer =
                    Issuer::prepareOriginal(lowering, {1u, true, 1u, 1u, 128u, bytes, bytes}, id);
                require(id);
                assert(issuer);
                require(Issuer::recordOriginal(issuer, {1u, true}));
                assert(WebGpuAsyncWaitFixture::until([&] {
                    return issuer->hasOriginalRecordedCommand();
                }));
                if (readOnly) {
                    assert(root->status() == Root::Status::Pending);
                    verifyReadProof();
                    assert(!parent->originalObject()->observeOriginalCommittedState(
                        barrier.textureSubresources));
                }
                require(Issuer::submitOriginal(issuer, {1u, true}));
                assert(WebGpuAsyncWaitFixture::until([&] {
                    return !custody->pendingOriginalRecords();
                }));
                assert(issuer->hasOriginalCompletedSubmission()
                    && root->status() == Root::Status::Committed && root->journalEmpty());
                if (readOnly) {
                    verifyReadProof();
                    const auto state = parent->originalObject()->observeOriginalCommittedState(
                        barrier.textureSubresources);
                    assert(state && state->state() == ResourceState::CopySrc);
                }
            };
            CompletedDepthTextureSourceFixture::verify(views[2], false);
            clearOriginalMips(false);
            CompletedDepthTextureSourceFixture::verify(views[2], true);
            auto completed = OriginalCompletedDepthTextureSource::prepareOriginal(
                views[2], {1u, true, 2u, bytes, 6u}, q[5], id);
            require(id);
            assert(completed);
            auto arena = core::shareUnique(
                device->createOriginalDescriptorArena({"depth publication", 1u, 1u}).takeValue());
            assert(arena);
            DescriptorLayoutDesc layout;
            layout.name = "depth publication";
            layout.bindings.push_back(
                {0u, DescriptorType::SampledTexture, ShaderStage::Fragment, 1u});
            layout.bindings[0].depthTexture = true;
            layout.bindings[0].textureViewDimensionConstrained = true;
            layout.bindings[0].textureViewDimension = TextureViewDimension::Texture2D;
            auto set = device->allocateOriginalDescriptorSet(arena, {"depth publication", layout})
                           .takeValue();
            assert(set);
            DescriptorBindingWrite write;
            write.type = DescriptorType::SampledTexture;
            write.resourceKind = DescriptorResourceKind::TextureView;
            write.resource = views[2]->resource();
            write.resourceState = ResourceState::ShaderRead;
            const auto revision = set->contentRevision();
            const auto ordinary = set->write(write);
            assert(!ordinary.success && ordinary.diagnostics == "RHI-TEXTURE-CONTENT-EXCLUSIVE-USE"
                && set->contentRevision() == revision && !set->hasWrittenBinding(0u));
            const auto published = set->writeOriginalCompletedTexture(
                *device, write, completed, {3u, true, 1u, 1u, 6u});
            if (!published.success)
                std::fprintf(
                    stderr, "public depth descriptor: %s\n", published.diagnostics.c_str());
            assert(published.success && set->contentRevision() == revision + 1u
                && set->hasWrittenBinding(0u));
            const auto replacement = set->write(write);
            assert(!replacement.success && set->contentRevision() == revision + 1u);
            assert(set->validateBinding(0u).success);
            std::weak_ptr<const OriginalCompletedDepthTextureSource> retiredProof = completed;
            const auto firstGeneration = completed->cells().front().contentGeneration();
            const auto untouchedGeneration = completed->cells().back().contentGeneration();
            clearOriginalMips(true);
            assert(OriginalCompletedDepthTextureSource::validateOriginal(completed));
            assert(!set->validateBinding(0u).success);
            const auto stale = set->writeOriginalCompletedTexture(
                *device, write, completed, {3u, true, 1u, 1u, 6u});
            assert(!stale.success && set->contentRevision() == revision + 1u);
            auto fresh = OriginalCompletedDepthTextureSource::prepareOriginal(
                views[2], {1u, true, 2u, bytes, 6u}, q[5], id);
            require(id);
            assert(fresh && fresh->cells().front().contentGeneration() > firstGeneration);
            assert(fresh->cells().back().contentGeneration() == untouchedGeneration);
            const auto republished =
                set->writeOriginalCompletedTexture(*device, write, fresh, {3u, true, 1u, 1u, 6u});
            assert(republished.success && set->contentRevision() == revision + 2u);
            completed.reset();
            assert(retiredProof.expired());
            const auto generation0 = fresh->cells().front().contentGeneration();
            const auto generation1 = fresh->cells().back().contentGeneration();
            clearOriginalMips(3u, fresh);
            clearOriginalMips(2u, fresh);
            require(fresh->validate());
            assert(fresh->cells().front().contentGeneration() == generation0
                && fresh->cells().back().contentGeneration() == generation1);
            set.reset();
            std::puts(
                "COMPLETED_DEPTH_PUBLIC_UPDATE3_OK ordinary-publication stale-refused mixed-generations");
            std::puts(
                "COMPLETED_DEPTH_PUBLIC_DESCRIPTOR3_OK genuine-clear retained-proof no-shader-execution");
        };
        run();
        for (const auto& quota : q)
            assert(!quota->liveBytes());
#endif
    }
};
} // namespace arp::test
