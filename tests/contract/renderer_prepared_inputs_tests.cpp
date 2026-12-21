#include "core/io/http_file_backend.h"
#include "renderer/materials/texture_upload.h"
#include "renderer/postprocess/display_transfer_renderer.h"
#include "renderer/postprocess/fxaa_renderer.h"
#include "renderer/postprocess/ssao_renderer.h"
#include "renderer/postprocess/taa_renderer.h"
#include "renderer/scene_2d_renderer.h"
#include "rhi/backends/null/null_backend.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/renderer_shader_sources.h"
#include "tests/fixtures/submission_outcome_queue.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {
using namespace arp;
using Preparation = renderer::ShaderPackagePreparationDesc;
constexpr rhi::Extent2D extent{32, 24};
constexpr auto format = rhi::TextureFormat::Rgba8Unorm;

void atlasRowPacking()
{
    std::array<std::uint8_t, 4u * 3u * 4u> atlas{};
    for (std::size_t i = 0; i < atlas.size(); ++i)
        atlas[i] = static_cast<std::uint8_t>(i + 1u);
    const auto before = atlas;
    constexpr auto pitch = rhi::kTextureUploadRowPitchAlignment;
    // Borrow x=1,y=1,width=2,height=2, retaining the full source atlas stride.
    const auto packed = renderer::packRgba8TextureRows(
        atlas.data() + 20u, atlas.size() - 20u, 2u, 2u, 2u * pitch, 16u);
    assert(packed.success() && packed.bytesPerRow == pitch && packed.pixels.size() == 2u * pitch);
    for (std::size_t row = 0; row < 2u; ++row) {
        for (std::size_t column = 0; column < pitch; ++column) {
            const auto expected = column < 8u ? atlas[20u + row * 16u + column] : 0u;
            assert(packed.pixels[row * pitch + column] == expected);
        }
    }
    assert(atlas == before);
    assert(!renderer::packRgba8TextureRows(atlas.data() + 20u, 23u, 2u, 2u, 2u * pitch, 16u)
            .success());
    assert(
        !renderer::packRgba8TextureRows(atlas.data() + 20u, 28u, 2u, 2u, 2u * pitch, 7u).success());
    assert(!renderer::packRgba8TextureRows(atlas.data() + 20u, 28u, 2u, 2u, 2u * pitch - 1u, 16u)
            .success());
    assert(
        !renderer::packRgba8TextureRows(atlas.data(), atlas.size(), 2u, 2u, 2u * pitch).success());
}

void graphAtlasRowRequests()
{
    auto device = rhi::createNullDevice();
    tests::SubmissionOutcomeQueue queue(device->queue());
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.overrideQueue(&queue);
    constexpr auto pitch = rhi::kTextureUploadRowPitchAlignment;
    std::array<std::uint8_t, 3 * 5 * 4> pixels{};
    auto packed = renderer::packRgba8TextureRows(pixels.data(), pixels.size(), 3, 5, 5 * pitch);
    assert(packed.success());
    auto narrow = renderer::packRgba8TextureRows(pixels.data(), 2 * 5 * 4, 2, 5, 5 * pitch);
    assert(narrow.success() && narrow.pixels.size() == packed.pixels.size());
    {
        auto candidate = core::shareUnique(device
                ->createTexture({"PaddedParticle",
                    {3, 4, 1},
                    rhi::TextureFormat::Rgba8Unorm,
                    rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                    rhi::MemoryUsage::GpuOnly,
                    rhi::ResourceState::Undefined})
                .takeValue());
        const auto attempts = queue.attempts;
        const auto upload = [&](std::uint32_t rows) {
            return renderer::uploadTextureRgba8Graph(
                observed, candidate, packed.pixels, 3, 4, pitch, rows);
        };
        assert(upload(3).diagnostics == "RGBA8-GRAPH-LAYOUT");
        assert(upload(4).diagnostics == "RGBA8-GRAPH-LAYOUT");
        assert(queue.attempts == attempts);
        assert(upload(5).success && candidate->state() == rhi::ResourceState::ShaderRead);
        assert(queue.attempts == attempts + 1);
    }
    for (const auto format : {rhi::TextureFormat::Rgba8Unorm, rhi::TextureFormat::Rgba8UnormSrgb}) {
        for (const auto rows : {0u, 1u, 2u, 5u, 6u}) {
            auto candidate = core::shareUnique(device
                    ->createTexture({"GraphRows",
                        {3, 5, 1},
                        format,
                        rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                        rhi::MemoryUsage::GpuOnly,
                        rhi::ResourceState::Undefined})
                    .takeValue());
            core::SharedPtr<const rhi::GpuCompletion> completion;
            const auto attempts = queue.attempts;
            const auto mismatch =
                renderer::uploadTextureRgba8Graph(observed, candidate, narrow, &completion, rows);
            assert(!mismatch.success && mismatch.diagnostics == "RGBA8-GRAPH-LAYOUT");
            assert(!completion && queue.attempts == attempts);
            packed.pixels.pop_back();
            assert(
                !renderer::uploadTextureRgba8Graph(observed, candidate, packed, &completion, rows)
                    .success);
            assert(!completion && queue.attempts == attempts);
            packed.pixels.push_back(0);
            queue.reject = true;
            const auto rejected =
                renderer::uploadTextureRgba8Graph(observed, candidate, packed, &completion, rows);
            assert(!rejected.success && rejected.diagnostics == "test-submit-rejected");
            assert(!completion && candidate->state() == rhi::ResourceState::Undefined);
            queue.reject = false;
            queue.failAfterAcceptance = rows == 2;
            const auto uploaded =
                renderer::uploadTextureRgba8Graph(observed, candidate, packed, &completion, rows);
            assert(uploaded.success != queue.failAfterAcceptance);
            if (queue.failAfterAcceptance)
                assert(uploaded.diagnostics == "test-post-submit-report-failed");
            assert(completion && completion->completed());
            assert(candidate->state() == rhi::ResourceState::ShaderRead);
            assert(queue.lastCommandCount == 4u + (rows && rows < 5u ? 1u + 4u / rows : 1u));
            queue.failAfterAcceptance = false;
        }
    }
}

void explicitAtlasRowRequests()
{
    auto device = rhi::createNullDevice();
    tests::SubmissionOutcomeQueue queue(device->queue());
    tests::CapabilityOverrideDevice observed(*device, nullptr);
    observed.overrideQueue(&queue);
    std::array<std::uint8_t, 5u * rhi::kTextureUploadRowPitchAlignment> pixels{};
    {
        auto candidate = device
                             ->createTexture({"RecordedRows",
                                 {3u, 5u, 1u},
                                 format,
                                 rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                                 rhi::MemoryUsage::GpuOnly,
                                 rhi::ResourceState::Undefined})
                             .takeValue();
        const auto attempts = queue.attempts;
        auto recorded = renderer::recordTextureRgba8Upload(observed,
            *candidate,
            pixels.data(),
            3u,
            5u,
            rhi::kTextureUploadRowPitchAlignment,
            5u,
            0u,
            2u);
        assert(recorded && queue.attempts == attempts);
        assert(recorded.value()->commandCount() == 7u);
        // state() exposes the provisional recording view while this exact
        // command owns its state journal. Rejection preserves it for retry.
        assert(candidate->state() == rhi::ResourceState::ShaderRead);
        queue.reject = true;
        const auto rejected = observed.queue().submit(*recorded.value());
        assert(!rejected.accepted() && !rejected.completion());
        assert(candidate->state() == rhi::ResourceState::ShaderRead);
        queue.reject = false;
        const auto accepted = observed.queue().submit(*recorded.value());
        assert(accepted.success && accepted.completion()->completed());
        assert(candidate->state() == rhi::ResourceState::ShaderRead);
    }
    for (const auto rows : {0u, 1u, 2u, 5u, 6u}) {
        auto candidate = device
                             ->createTexture({"ExplicitRowRequests",
                                 {3u, 5u, 1u},
                                 format,
                                 rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                                 rhi::MemoryUsage::GpuOnly,
                                 rhi::ResourceState::Undefined})
                             .takeValue();
        core::SharedPtr<const rhi::GpuCompletion> completion;
        const auto uploaded = renderer::uploadTextureRgba8(observed,
            *candidate,
            pixels.data(),
            3u,
            5u,
            rhi::kTextureUploadRowPitchAlignment,
            5u,
            &completion,
            0u,
            rows);
        assert(uploaded.success && completion && completion->completed());
        assert(queue.lastCommandCount == 4u + (rows && rows < 5u ? 1u + 4u / rows : 1u));
    }
    auto candidate = device
                         ->createTexture({"InvalidRowSource",
                             {3u, 5u, 1u},
                             format,
                             rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                             rhi::MemoryUsage::GpuOnly,
                             rhi::ResourceState::Undefined})
                         .takeValue();
    const auto calls = queue.attempts;
    assert(!renderer::uploadTextureRgba8(observed,
        *candidate,
        pixels.data(),
        3u,
        5u,
        rhi::kTextureUploadRowPitchAlignment,
        4u,
        nullptr,
        0u,
        2u)
            .success);
    assert(queue.attempts == calls && candidate->state() == rhi::ResourceState::Undefined);
    for (const bool accepted : {false, true}) {
        queue.reject = !accepted;
        queue.failAfterAcceptance = accepted;
        const auto before = device->queue().submitCount();
        core::SharedPtr<const rhi::GpuCompletion> completion;
        const auto failed = renderer::uploadTextureRgba8(observed,
            *candidate,
            pixels.data(),
            3u,
            5u,
            rhi::kTextureUploadRowPitchAlignment,
            5u,
            &completion,
            0u,
            2u);
        assert(!failed.success);
        assert(failed.diagnostics
            == (accepted ? "test-post-submit-report-failed" : "test-submit-rejected"));
        assert(device->queue().submitCount() == before + unsigned(accepted));
        assert(bool(completion) == accepted);
        assert(candidate->state()
            == (accepted ? rhi::ResourceState::ShaderRead : rhi::ResourceState::Undefined));
        if (completion)
            assert(
                completion->kind() == rhi::GpuCompletionKind::Validator && completion->completed());
    }
}

class RejectSource final : public shader::ShaderArtifactSource {
public:
    shader::ShaderArtifactSourceResult read(
        const std::filesystem::path&, std::uint64_t) const override
    {
        ++reads;
        return {{}, "PREPARED-INPUT-UNEXPECTED-READ"};
    }

    mutable unsigned reads = 0;
};

void unchanged(rhi::GpuDevice& device, const rhi::MemoryStats& before)
{
    const auto after = device.memoryStats();
    assert(before.liveResourceCount == after.liveResourceCount
        && before.allocatedBytes == after.allocatedBytes);
}

template <class Fn> void rejectVariants(const Preparation& source, Fn test)
{
    test(Preparation{});
    auto invalid = source;
    invalid.prepared.reset();
    test(invalid);
    invalid = source;
    invalid.publication.clear();
    test(invalid);
    invalid = source;
    invalid.publication = "other/wrong.artifact-set.yaml";
    test(invalid);
    invalid = source;
    invalid.prepared = core::SharedPtr<const shader::GeneratedShaderArtifactSet>(
        source.prepared.get(), [](const auto*) {});
    test(invalid);
    invalid = source;
    RejectSource reject;
    invalid.budget.source = &reject;
    test(invalid);
    assert(!reject.reads);
}

core::UniquePtr<rhi::GpuTexture> texture(
    rhi::GpuDevice& device, const char* label, rhi::TextureFormat f)
{
    return device
        .createTexture({label,
            {extent.width, extent.height, 1},
            f,
            rhi::TextureUsage::Sampled | rhi::TextureUsage::RenderAttachment,
            rhi::MemoryUsage::GpuOnly,
            f == rhi::TextureFormat::D32Float ? rhi::ResourceState::DepthAttachment
                                              : rhi::ResourceState::ColorAttachment})
        .takeValue();
}

renderer::RenderFrameContext frame(rhi::GpuTexture& target)
{
    renderer::RenderFrameContext result;
    result.frame.success = true;
    result.colorTexture = &target;
    result.colorTarget.extent = extent;
    result.colorTarget.format = target.desc().format;
    result.colorTarget.finalState = rhi::ResourceState::ColorAttachment;
    return result;
}

template <class Renderer, class Desc>
void checkCreate(
    rhi::GpuDevice& device, Renderer& renderer, const Desc& desc, const Preparation& preparation)
{
    rejectVariants(preparation, [&](const auto& invalid) {
        const auto before = device.memoryStats();
        assert(!renderer.create(desc, invalid).success && !renderer.graphicsPipeline());
        unchanged(device, before);
    });
    const auto result = renderer.create(desc, preparation);
    if (!result.success)
        std::fprintf(stderr, "prepared create: %s\n", result.diagnostics.c_str());
    assert(result.success && renderer.graphicsPipeline());
    auto* pipeline = renderer.graphicsPipeline();
    assert(pipeline->shaderReflection().sourceSha256
        == preparation.prepared->module().reflection.sourceSha256);
    // Rejected preparation also cannot reset a live renderer.
    const auto before = device.memoryStats();
    assert(
        !renderer.create(desc, Preparation{}).success && renderer.graphicsPipeline() == pipeline);
    unchanged(device, before);
}

template <class Renderer, class Desc>
void checkFactoryFailures(rhi::GpuDevice& device,
    const Desc& desc,
    const Preparation& preparation,
    std::initializer_list<const char*> labels)
{
    for (const auto* label : labels) {
        tests::CapabilityOverrideDevice proxy(device, nullptr);
        Renderer renderer(proxy);
        const auto before = device.memoryStats();
        proxy.failObjectCreation(label);
        const auto failed = renderer.create(desc, preparation);
        assert(!failed.success && failed.diagnostics == "TEST-OBJECT-CREATE-FAILED");
        assert(!renderer.graphicsPipeline() && proxy.objectCreationsAfterFailure() == 0u);
        unchanged(device, before);
        proxy.failObjectCreation({});
        assert(renderer.create(desc, preparation).success && renderer.graphicsPipeline());
    }
}

void factoryFailures(const renderer_source_fixture::Inputs& inputs)
{
    auto device = rhi::createNullDevice();
    checkFactoryFailures<renderer::FxaaRenderer>(*device,
        renderer::FxaaRendererDesc{"fxaa.slang", format, extent},
        inputs[0],
        {"FxaaRhiPipeline", "FxaaDescriptorArena", "FxaaLinearClamp"});
    checkFactoryFailures<renderer::TaaRenderer>(*device,
        renderer::TaaRendererDesc{"wocc_taa.slang", format, extent},
        inputs[1],
        {"TaaRhiPipeline", "TaaDescriptorArena", "TaaHistoryMomentsB"});
    checkFactoryFailures<renderer::SsaoRenderer>(*device,
        renderer::SsaoRendererDesc{"ssao.slang", rhi::TextureFormat::R8Unorm, extent},
        inputs[2],
        {"SsaoRhiPipeline", "SsaoDescriptorArena"});
    assert(device->memoryStats().allocatedBytes == 0u);
}

void displayTransferFailures(const Preparation& preparation)
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice proxy(*device, nullptr);
    renderer::DisplayTransferRenderer transfer;
    const auto create = [&] {
        transfer.create(proxy,
            "display_transfer.slang",
            format,
            extent,
            2u,
            rhi::semantics::TextureUvYTransform::Identity,
            preparation);
    };
    const auto rejects = [&](auto&& operation) {
        bool rejected = false;
        try {
            operation();
        } catch (const core::DiagnosticError& error) {
            rejected = std::string_view(error.what()) == "TEST-OBJECT-CREATE-FAILED";
        }
        assert(rejected && proxy.objectCreationsAfterFailure() == 0u);
    };
    for (const auto* label :
        {"DisplayTransfer", "DisplayTransfer.NearestClamp", "DisplayTransfer.LinearScene"}) {
        const auto before = device->memoryStats();
        proxy.failObjectCreation(label);
        rejects(create);
        unchanged(*device, before);
    }
    proxy.failObjectCreation({});
    create(); // The same object must permit retry after a failed initialization.
    const auto first = transfer.linearTarget(0u);
    const auto second = transfer.linearTarget(1u);
    for (const auto* label : {"DisplayTransfer", "DisplayTransfer.LinearScene"}) {
        const auto before = device->memoryStats();
        proxy.failObjectCreation(label);
        rejects([&] {
            transfer.resize({64u, 48u});
        });
        assert(transfer.linearTarget(0u) == first && transfer.linearTarget(1u) == second);
        unchanged(*device, before);
    }
    proxy.failObjectCreation({});
    transfer.resize({64u, 48u});
    assert(transfer.linearTarget(0u) != first && transfer.linearTarget(1u) != second);
}

void descriptorWriteRecovery(const renderer_source_fixture::Inputs& inputs)
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice proxy(*device, nullptr);
    proxy.observeDescriptorWrites();
    auto original = texture(*device, "Recovery.Color", format);
    auto replacement = texture(*device, "Recovery.Replacement", format);
    auto output = texture(*device, "Recovery.Output", format);
    auto depth = texture(*device, "Recovery.Depth", rhi::TextureFormat::D32Float);
    auto replacementDepth =
        texture(*device, "Recovery.ReplacementDepth", rhi::TextureFormat::D32Float);
    auto velocity = texture(*device, "Recovery.Velocity", rhi::TextureFormat::Rg16Float);
    auto reactive = texture(*device, "Recovery.Reactive", rhi::TextureFormat::R8Unorm);
    auto moments = texture(*device, "Recovery.Moments", rhi::TextureFormat::Rg16Float);
    auto ao = texture(*device, "Recovery.Ao", rhi::TextureFormat::R8Unorm);
    const auto check = [&](auto&& draw, std::uint32_t bindingCount) {
        proxy.failDescriptorWrites();
        assert(draw(false).success);
        const auto allBindings = (std::uint64_t{1u} << bindingCount) - 1u;
        assert(proxy.descriptorWriteMask() == allBindings);
        for (std::uint32_t binding = 0u; binding < bindingCount; ++binding) {
            proxy.failDescriptorWrites(binding);
            const auto submitted = device->queue().submitCount();
            const auto before = device->memoryStats();
            const auto failed = draw(true);
            assert(!failed.success && failed.diagnostics == "TEST-DESCRIPTOR-WRITE-FAILED");
            assert(device->queue().submitCount() == submitted);
            assert(proxy.descriptorWriteMask() == (std::uint64_t{1u} << binding) - 1u);
            unchanged(*device, before);
            // Restore the exact original texture signature, after a prefix of
            // replacement writes. A stale cache hit would skip this full rewrite.
            proxy.failDescriptorWrites();
            assert(draw(false).success);
            assert(proxy.descriptorWriteMask() == allBindings);
        }
        proxy.failDescriptorWrites();
        assert(draw(false).success && proxy.descriptorWriteMask() == 0u);
    };
    {
        renderer::FxaaRenderer fxaa(proxy);
        assert(fxaa.create({"fxaa.slang", format, extent}, inputs[0]).success);
        check(
            [&](bool replace) {
                return fxaa.drawFrame(frame(*output), replace ? *replacement : *original);
            },
            2u);
    }
    {
        renderer::SsaoRenderer ssao(proxy);
        assert(ssao.create({"ssao.slang", rhi::TextureFormat::R8Unorm, extent}, inputs[2]).success);
        check(
            [&](bool replace) {
                return ssao.drawFrame(frame(*ao), replace ? *replacementDepth : *depth);
            },
            1u);
    }
    {
        renderer::TaaRenderer taa(proxy);
        assert(taa.create({"wocc_taa.slang", format, extent}, inputs[1]).success);
        check(
            [&](bool replace) {
                return taa.drawFrame(frame(*output),
                    replace ? *replacement : *original,
                    *velocity,
                    *depth,
                    *reactive,
                    *moments);
            },
            8u);
    }
}

void postprocessRecordingReservations(const renderer_source_fixture::Inputs& inputs)
{
    auto device = rhi::createNullDevice();
    tests::CapabilityOverrideDevice proxy(*device, nullptr);
    auto color = texture(*device, "Bounded.Color", format);
    auto output = texture(*device, "Bounded.Output", format);
    auto depth = texture(*device, "Bounded.Depth", rhi::TextureFormat::D32Float);
    auto velocity = texture(*device, "Bounded.Velocity", rhi::TextureFormat::Rg16Float);
    auto reactive = texture(*device, "Bounded.Reactive", rhi::TextureFormat::R8Unorm);
    auto moments = texture(*device, "Bounded.Moments", rhi::TextureFormat::Rg16Float);
    auto ao = texture(*device, "Bounded.Ao", rhi::TextureFormat::R8Unorm);
    const auto check = [&](auto&& draw, rhi::GpuTexture& target) {
        const auto beforeColor = color->state();
        const auto beforeDepth = depth->state();
        const auto beforeTarget = target.state();
        const auto submitted = device->queue().submitCount();
        proxy.limitCommandRecording(0u, {});
        const auto commands = draw();
        assert(!commands.success && commands.diagnostics == "RHI-RECORDING-COMMAND-CAPACITY");
        proxy.limitCommandRecording({}, 0u);
        const auto owners = draw();
        assert(!owners.success && owners.diagnostics == "RHI-RECORDING-RESOURCE-OWNER-CAPACITY");
        assert(device->queue().submitCount() == submitted);
        assert(color->state() == beforeColor && depth->state() == beforeDepth
            && target.state() == beforeTarget);
        proxy.limitCommandRecording({}, {});
        assert(draw().success && device->queue().submitCount() == submitted + 1u);
    };
    {
        renderer::FxaaRenderer fxaa(proxy);
        assert(fxaa.create({"fxaa.slang", format, extent}, inputs[0]).success);
        check(
            [&] {
                return fxaa.drawFrame(frame(*output), *color);
            },
            *output);
    }
    {
        renderer::SsaoRenderer ssao(proxy);
        assert(ssao.create({"ssao.slang", rhi::TextureFormat::R8Unorm, extent}, inputs[2]).success);
        check(
            [&] {
                return ssao.drawFrame(frame(*ao), *depth);
            },
            *ao);
    }
    {
        renderer::TaaRenderer taa(proxy);
        assert(taa.create({"wocc_taa.slang", format, extent}, inputs[1]).success);
        check(
            [&] {
                return taa.drawFrame(
                    frame(*output), *color, *velocity, *depth, *reactive, *moments);
            },
            *output);
    }
}

void cycle(const renderer_source_fixture::Inputs& inputs, const std::filesystem::path& localRoot)
{
    auto device = rhi::createNullDevice();
    assert(device);
    {
        renderer::FxaaRenderer fxaa(*device);
        core::pmr::String diagnostic;
        Preparation stageProof;
        stageProof.publication = localRoot / "stage-proof/fxaa.artifact-set.yaml";
        stageProof.prepared = shader::GeneratedShaderArtifactSet::load(stageProof.publication,
            {renderer_source_fixture::fileBytes,
                renderer_source_fixture::totalBytes,
                renderer_source_fixture::totalBytes,
                32,
                8},
            core::makeShared<core::CpuMemoryQuota>(renderer_source_fixture::totalBytes),
            diagnostic);
        assert(stageProof.prepared);
        const auto beforeStage = device->memoryStats();
        const auto stageRejected = fxaa.create(
            {core::FilePath::utf8(localRoot / "stage-proof/fxaa.slang"), format, extent},
            stageProof);
        assert(!stageRejected.success
            && stageRejected.diagnostics == "RENDERER-PREPARED-SHADER-PUSH-ABI");
        unchanged(*device, beforeStage);
        checkCreate(
            *device, fxaa, renderer::FxaaRendererDesc{"fxaa.slang", format, extent}, inputs[0]);
        renderer::TaaRenderer taa(*device);
        checkCreate(
            *device, taa, renderer::TaaRendererDesc{"wocc_taa.slang", format, extent}, inputs[1]);
        renderer::SsaoRenderer ssao(*device);
        checkCreate(*device,
            ssao,
            renderer::SsaoRendererDesc{"ssao.slang", rhi::TextureFormat::R8Unorm, extent},
            inputs[2]);
        // A different original owner is valid in isolation but cannot satisfy
        // this renderer's module/entry/push-constant ABI.
        const auto beforeWrong = device->memoryStats();
        assert(!fxaa.create({"fxaa.slang", format, extent}, inputs[1]).success);
        unchanged(*device, beforeWrong);
        assert(taa.resizeHistory({64, 48}).success && taa.resizeHistory(extent).success);
        auto color = texture(*device, "Prepared.Color", format);
        auto output = texture(*device, "Prepared.Output", format);
        auto depth = texture(*device, "Prepared.Depth", rhi::TextureFormat::D32Float);
        auto velocity = texture(*device, "Prepared.Velocity", rhi::TextureFormat::Rg16Float);
        auto reactive = texture(*device, "Prepared.Reactive", rhi::TextureFormat::R8Unorm);
        auto moments = texture(*device, "Prepared.Moments", rhi::TextureFormat::Rg16Float);
        auto ao = texture(*device, "Prepared.Ao", rhi::TextureFormat::R8Unorm);
        assert(color && output && depth && velocity && reactive && moments && ao);
        assert(fxaa.drawFrame(frame(*output), *color).success);
        assert(ssao.drawFrame(frame(*ao), *depth).success);
        assert(
            taa.drawFrame(frame(*output), *color, *velocity, *depth, *reactive, *moments).success);
        device->waitIdle();

        renderer::DisplayTransferRenderer transfer;
        rejectVariants(inputs[3], [&](const auto& invalid) {
            const auto before = device->memoryStats();
            bool rejected = false;
            try {
                transfer.create(*device,
                    "display_transfer.slang",
                    format,
                    extent,
                    1,
                    rhi::semantics::TextureUvYTransform::Identity,
                    invalid);
            } catch (const std::exception&) {
                rejected = true;
            }
            assert(rejected);
            unchanged(*device, before);
        });
        transfer.create(*device,
            "display_transfer.slang",
            format,
            extent,
            1,
            rhi::semantics::TextureUvYTransform::Identity,
            inputs[3]);
        transfer.resize({64, 48});
        transfer.resize(extent);
        auto encoder = device->createCommandEncoder({"Prepared.DisplayTransfer"}).takeValue();
        assert(encoder);
        assert(encoder
                ->transition(*transfer.linearTarget(0),
                    rhi::ResourceState::Undefined,
                    rhi::ResourceState::ShaderRead)
                .ok());
        rhi::RenderPassDesc passDesc;
        passDesc.label = "Prepared.DisplayTransfer";
        rhi::RenderPassColorAttachmentDesc attachment;
        attachment.label = "Prepared.Output";
        attachment.target = output->id();
        attachment.format = format;
        attachment.loadOp = rhi::LoadOp::Clear;
        attachment.storeOp = rhi::StoreOp::Store;
        attachment.clearColor = {0, 0, 0, 1};
        passDesc.colorAttachments.push_back(attachment);
        auto pass = encoder->beginRenderPass(passDesc);
        assert(pass);
        transfer.record(*pass.value(), 0);
        assert(pass.value()->end().ok());
        auto commands = encoder->finish();
        assert(commands && device->queue().submit(*commands.value()).success);
        device->waitIdle();
    }
    {
        resource::ResourceManager resources;
        renderer::Scene2DRenderer sprites(*device);
        renderer::Scene2DRendererDesc desc{"scene_2d_sprites.slang", format, 16, 2, 2};
        rejectVariants(inputs[4], [&](const auto& invalid) {
            const auto before = device->memoryStats();
            assert(!sprites.create(desc, invalid).success);
            unchanged(*device, before);
        });
        const auto before = device->memoryStats();
        const auto rejected = sprites.create(desc, inputs[4]);
        assert(!rejected.success && rejected.diagnostics == "ARP-2D-NULL-VALIDATOR-ONLY");
        unchanged(*device, before);
    }
    // The real cold files are available here. Missing prepared ownership still
    // rejects instead of borrowing them. Existing cold overloads remain usable.
    {
        renderer::FxaaRenderer fxaa(*device);
        const renderer::FxaaRendererDesc desc{
            core::FilePath::utf8(localRoot / "fxaa.slang"), format, extent};
        const auto before = device->memoryStats();
        assert(!fxaa.create(desc, Preparation{}).success);
        unchanged(*device, before);
        assert(fxaa.create(desc).success);
    }
}
} // namespace

int main(int argc, char** argv)
{
    atlasRowPacking();
    explicitAtlasRowRequests();
    graphAtlasRowRequests();
    assert(argc >= 2);
    const bool http = std::strcmp(argv[1], "--http") == 0;
    const std::filesystem::path root = http ? ARP_PREPARED_FIXTURE_DIR : argv[1];
    shader_source_fixture::Files files(
        root, renderer_source_fixture::fileBytes, renderer_source_fixture::names.size() * 32);
    for (auto name : renderer_source_fixture::names)
        assert(!std::filesystem::exists(core::pmr::String(name) + ".slang"));
    renderer_source_fixture::Inputs inputs;
    if (http) {
        assert(argc == 3);
        core::io::HttpFileBackendDesc desc;
        desc.baseUrl = argv[2];
        desc.maxInFlight = 1;
        desc.maxBytesInFlight = 2 * renderer_source_fixture::fileBytes;
        desc.maxPathBytes = 512;
        desc.maxHeaderBytes = 8192;
        desc.ioChunkBytes = 16384;
        desc.timeoutMs = 5000;
        desc.cancellationPollMs = 10;
        inputs = renderer_source_fixture::acquire(
            core::makeShared<core::io::HttpFileBackend>(std::move(desc)));
    } else {
        inputs = renderer_source_fixture::acquire(files);
    }
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        rhi::ShaderPackageDesc candidate;
        assert(renderer::detail::prepareGraphicsShaderPackage(candidate,
            "Targets",
            inputs[i].prepared->filename(shader::ShaderArtifactRole::Source),
            inputs[i].prepared->module().reflection.pushConstantSizeBytes,
            inputs[i])
                .success);
        for (const auto target : {shader::TargetBackend::SpirV,
                 shader::TargetBackend::Msl,
                 shader::TargetBackend::Wgsl}) {
            rhi::GeneratedShaderTargetInput selected;
            assert(rhi::selectGeneratedShaderPackageTarget(candidate, target, selected).success);
            assert(selected.bytes && !selected.bytes->empty());
        }
        candidate.label = "RetainedOnFailure";
        const auto result = renderer::detail::prepareGraphicsShaderPackage(candidate,
            "WrongAbi",
            inputs[i].prepared->filename(shader::ShaderArtifactRole::Source),
            inputs[i].prepared->module().reflection.pushConstantSizeBytes + 4,
            inputs[i]);
        assert(!result.success && result.diagnostics == "RENDERER-PREPARED-SHADER-PUSH-ABI");
        assert(candidate.label == "RetainedOnFailure");
    }
    factoryFailures(inputs);
    displayTransferFailures(inputs[3]);
    descriptorWriteRecovery(inputs);
    postprocessRecordingReservations(inputs);
    cycle(inputs, root);
    const auto before = core::defaultCpuAllocator().stats();
    for (unsigned i = 0; i < (!http && argc > 2 ? 20u : 1u); ++i)
        cycle(inputs, root);
    const auto after = core::defaultCpuAllocator().stats();
    std::printf("Prepared five-renderer core=%llu/%llu -> %llu/%llu\n",
        (unsigned long long)before.liveBytes,
        (unsigned long long)(before.allocationCount - before.deallocationCount),
        (unsigned long long)after.liveBytes,
        (unsigned long long)(after.allocationCount - after.deallocationCount));
    assert(before.liveBytes == after.liveBytes
        && before.allocationCount - before.deallocationCount
            == after.allocationCount - after.deallocationCount);
}
