#include "core/math/half_float.h"
#include "fixtures/recorded_resource_state_checks.h"
#include "renderer/gi/ddgi_renderer.h"
#include "rhi/backends/metal/metal_backend_objects.h"
#include "rhi/backends/metal/metal_device.h"
#include "rhi/backends/metal/metal_native_resources.h"
#include "rhi/gpu_extensions.h"
#include "tests/fixtures/postprocess_fixture.h"

#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>

namespace {
// The full atlas contains unchecked/inactive cells. Validate distance moments
// against the actual completed classification, rather than treating zeros as hits.
void verifyCompletedProbeDistances(arp::rhi::GpuDevice& device,
    const arp::renderer::DdgiRenderer& renderer,
    std::uint32_t frame,
    int writeIndex)
{
    using namespace arp;
    using namespace rhi;
    constexpr std::uint32_t tile = renderer::DdgiRenderer::kDistancePhysicalTexels;
    constexpr std::uint32_t width = 2u * tile, height = 4u * tile;
    constexpr std::uint32_t pitch = width * 8u;
    static_assert(pitch % kTextureUploadRowPitchAlignment == 0u);
    std::array<renderer::ProbeState, 8> states{};
    core::pmr::String diagnostic;
    auto state = renderer.probeStateBuffer(writeIndex);
    assert(rhi_metal::readMetalRhiNativeBuffer(rhi_metal::metalRhiNativePayloadFor(*state),
        states.data(),
        sizeof(states),
        0u,
        sizeof(states),
        diagnostic));
    auto texture = renderer.probeDepthMoments(writeIndex);
    auto readback = device
                        .createBuffer({"DdgiClassifiedDistanceReadback",
                            pitch * height,
                            ResourceUsage::CopyDst,
                            MemoryUsage::GpuToCpu,
                            ResourceState::CopyDst})
                        .takeValue();
    CommandEncoderDesc recording{"DdgiClassifiedDistanceReadback"};
    recording.maxResourceOwners = 4u; // Two payload/allocation pairs.
    auto encoder = device.createCommandEncoder(recording).takeValue();
    const auto before = texture->state();
    encoder->transition(*texture, before, ResourceState::CopySrc).status().requireSuccess();
    auto pass = encoder->beginTransferPass({"DdgiClassifiedDistanceReadback"});
    pass.value()
        ->copyTextureToBuffer({texture->id(),
            readback->id(),
            defaultTextureSubresourceRange(texture->desc()),
            0u,
            pitch,
            height,
            texture->desc().extent})
        .status()
        .requireSuccess();
    pass.value()->end().status().requireSuccess();
    encoder->transition(*texture, ResourceState::CopySrc, before).status().requireSuccess();
    auto commands = encoder->finish();
    auto submitted = device.queue().submit(*commands.value());
    assert(submitted.accepted() && submitted.completion());
    submitted.completion()->wait().requireSuccess();
    std::array<std::uint16_t, width * height * 4u> pixels{};
    assert(rhi_metal::readMetalRhiNativeBuffer(rhi_metal::metalRhiNativePayloadFor(*readback),
        pixels.data(),
        sizeof(pixels),
        0u,
        sizeof(pixels),
        diagnostic));
    unsigned active = 0u, finiteHits = 0u, inactiveZeroTexels = 0u;
    for (unsigned probe = 0u; probe < states.size(); ++probe) {
        const bool enabled = states[probe].classification == 1u;
        active += enabled;
        const unsigned baseX = (probe % 2u) * tile, baseY = (probe / 2u) * tile;
        for (unsigned y = 1u; y + 1u < tile; ++y)
            for (unsigned x = 1u; x + 1u < tile; ++x) {
                const auto offset = ((baseY + y) * width + baseX + x) * 4u;
                const float distance = core::halfToFloat(pixels[offset]);
                const float squared = core::halfToFloat(pixels[offset + 1u]);
                assert(std::isfinite(distance) && std::isfinite(squared));
                if (enabled) {
                    assert(distance > 0.f && distance <= 8.f && squared > 0.f && squared <= 64.f);
                    finiteHits += distance < 8.f;
                } else {
                    assert(distance == 0.f && squared == 0.f);
                    ++inactiveZeroTexels;
                }
            }
    }
    assert(active > 0u && finiteHits > 0u);
    std::cout << "DDGI classified frame=" << frame << " active=" << active
              << " hitTexels=" << finiteHits << " inactiveZeroTexels=" << inactiveZeroTexels
              << '\n';
}
} // namespace

int main()
{
    using namespace arp;
    rhi_metal::MetalRhiDeviceDesc desc;
    desc.capabilityContract = rhi::semantics::nativeBackendCapabilityContract(rhi::Backend::Metal);
    desc.capabilityContract.queriedFromNativeDevice = true;
    desc.capabilityContract.queriedExtendedFeatures = true;
    // Test envelope: three 2x2x2-probe renderers during lifecycle validation,
    // 32x32 scene attachments, 64x64 terrain, BVH and hierarchy uploads. The
    // 87,408-byte terrain hierarchy is the largest initial single upload.
    desc.memoryBudgetBytes = 64u * 1024u * 1024u;
    desc.uploadStagingPageSizeBytes = 128u * 1024u;
    desc.uploadStagingMaxPageCount = 8u;
    // One awaited terrain upload; the pool also covers the declared DDGI frames.
    desc.uploadStagingMetadata = {1u, 64u * 1024u};
    auto device = rhi_metal::createMetalRhiDevice(desc).takeValue();
    assert(device);
    tests::checkRecordedResourceStates(*device);
    auto* readback = static_cast<rhi::TextureReadbackExtension*>(
        device->queryInterface(rhi::kExtensionTextureReadback));
    assert(readback);
    // The distance atlas is the largest attachment: 2 * 16 by 2 * 2 * 16,
    // RGBA16F. The fixture polls each result before scheduling the next one.
    constexpr auto atlasWidth = 2u * renderer::DdgiRenderer::kDistancePhysicalTexels;
    constexpr auto atlasHeight = 4u * renderer::DdgiRenderer::kDistancePhysicalTexels;
    const auto row = core::alignCpuAllocationOffsetUp(
        atlasWidth * rhi::bytesPerPixel(rhi::TextureFormat::Rgba16Float),
        rhi::kTextureUploadRowPitchAlignment);
    assert(row.success);
    core::pmr::String diagnostic;
    assert(readback->configureBudget({2u * row.alignedValue * atlasHeight, 1u}, diagnostic));
    const auto result = tests::postprocess::runDdgiFeatureFixtureFrames(*device,
        {32u, 32u},
        3u,
        nullptr,
        tests::postprocess::DdgiFixtureFault::None,
        verifyCompletedProbeDistances);
    if (!result.success)
        std::cerr << result.diagnostic << '\n';
    assert(result.success && result.graphPassCount == 10u);
    assert(result.ddgiReadbackAvailable && result.ddgiReadbackFrames == 3u);
    assert(result.ddgiFiniteReadbackFrames == 3u);
    for (std::size_t frame = 0u; frame != result.ddgiFrameEvidence.size(); ++frame) {
        for (std::size_t attachment = 0u; attachment != 3u; ++attachment) {
            const auto& channels = result.ddgiFrameEvidence[frame].channels[attachment];
            for (std::size_t channel = 0u; channel != 3u; ++channel) {
                const auto& stats = channels.channels[channel];
                std::cout << "DDGI baseline frame=" << frame << " attachment=" << attachment
                          << " channel=" << channel << " min=" << stats.minValue
                          << " max=" << stats.maxValue << " mean=" << stats.meanValue << '\n';
                // The authored nonzero sky illuminates unoccluded probes; the
                // triangle/terrain yields finite hit distances below maxRay=8.
                // Resolve RGB is currently zero and has a separate domain gate.
                if (attachment == 1u)
                    assert(stats.maxValue > 0.0 && stats.meanValue > 0.0);
                if (attachment == 2u && channel == 0u)
                    // Per-cell positive/hit assertions run above against native
                    // classification. Inactive startup cells must remain zero.
                    assert(stats.minValue == 0.0 && stats.maxValue <= 8.0 && stats.meanValue > 0.0);
            }
        }
    }
    unsigned lifecycleChecks = 0u;
    for (const auto& metric : result.attachmentMetrics) {
        if (metric.metric == "resize_recreate_reset" || metric.metric == "destroy_recreate_reset") {
            assert(metric.available && metric.value == 1.0f);
            ++lifecycleChecks;
        }
    }
    assert(lifecycleChecks == 2u);
    for (const auto fault : {tests::postprocess::DdgiFixtureFault::AfterHistoryCopy,
             tests::postprocess::DdgiFixtureFault::AfterResolve}) {
        std::cout << "DDGI retry fault=" << static_cast<int>(fault) << std::endl;
        const auto recovered = tests::postprocess::runDdgiFeatureFixtureFrames(
            *device, {32u, 32u}, 3u, nullptr, fault, verifyCompletedProbeDistances);
        if (!recovered.success)
            std::cerr << recovered.diagnostic << '\n';
        assert(recovered.success && recovered.ddgiRejectedFrames == 1u);
        assert(result.ddgiFrameEvidence.size() == 3u && recovered.ddgiFrameEvidence.size() == 3u);
        for (std::size_t frame = 0u; frame != 3u; ++frame) {
            const auto& expected = result.ddgiFrameEvidence[frame];
            const auto& actual = recovered.ddgiFrameEvidence[frame];
            assert(actual.newlyExposedProbes == expected.newlyExposedProbes);
            assert(actual.readSlot == expected.readSlot);
            for (std::size_t attachment = 0u; attachment != 3u; ++attachment) {
                assert(actual.hashes[attachment] == expected.hashes[attachment]);
                const auto& expectedChannels = expected.channels[attachment];
                const auto& actualChannels = actual.channels[attachment];
                assert(expectedChannels.valid && actualChannels.valid);
                assert(expectedChannels.channelCount == 4u && actualChannels.channelCount == 4u);
                for (std::size_t channel = 0u; channel != 4u; ++channel) {
                    const auto& a = actualChannels.channels[channel];
                    const auto& e = expectedChannels.channels[channel];
                    assert(a.sampleCount > 0u && a.sampleCount == e.sampleCount);
                    assert(a.finiteCount == a.sampleCount && e.finiteCount == e.sampleCount);
                    assert(a.minValue == e.minValue && a.maxValue == e.maxValue);
                    assert(a.meanValue == e.meanValue && a.centerValue == e.centerValue);
                }
            }
        }
    }
    device->waitIdle();
    std::cout << "DDGI real Metal frames=" << result.ddgiReadbackFrames
              << " submissions=" << result.submittedFrameCount
              << " liveBytes=" << device->memoryStats().allocatedBytes << '\n';
    assert(device->memoryStats().allocatedBytes == 0u);
}
