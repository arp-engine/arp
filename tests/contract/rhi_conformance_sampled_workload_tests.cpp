#include "core/hash/sha256.h"
#include "core/io/file_io.h"
#include "rhi/conformance/sampled_workload.h"
#include "rhi/frontend/command/command_encoder_base.h"
#include "rhi/frontend/command/prototype_command_batch_validation.h"
#include "rhi/frontend/model/resource_access_scope.h"
#include "rhi/semantics/command_lowering.h"

#include <cassert>
#include <cstring>

namespace {
using namespace arp::rhi;

// Test workload expectations only. Legal public commands need not match these
// exact draws, scopes or dynamic states and are not rejected by this oracle.
class SampledWorkloadExpectations final {
public:
    static bool imageScopes(const ResourceBarrierDesc& desc) noexcept
    {
        for (const auto& scope :
            {semantics::ResourceAccessScope{desc.before, desc.sourceStages, desc.sourceAccess},
                semantics::ResourceAccessScope{
                    desc.after, desc.destinationStages, desc.destinationAccess}}) {
            if (scope.state == ResourceState::Undefined) {
                if (scope.stages != PipelineStage::TopOfPipe
                    || scope.access != ResourceAccess::None)
                    return false;
                continue;
            }
            if (semantics::validateResourceAccessScope(scope))
                return false;
            switch (scope.state) {
            case ResourceState::ColorAttachment:
                if ((scope.access & ResourceAccess::ColorAttachmentWrite) == ResourceAccess::None)
                    return false;
                break;
            case ResourceState::ShaderRead:
                if ((scope.stages & PipelineStage::FragmentShader) == PipelineStage::None)
                    return false;
                break;
            case ResourceState::Present:
                break;
            default:
                return false;
            }
        }
        return true;
    }

    static bool viewport(const ViewportState& v, Extent2D extent) noexcept
    {
        return v.x == 0 && v.y == 0 && v.width == extent.width && v.height == extent.height
            && v.minDepth == 0 && v.maxDepth == 1;
    }

    static bool scissor(const ScissorState& s, Extent2D extent) noexcept
    {
        return s.x == 0 && s.y == 0 && s.width == extent.width && s.height == extent.height;
    }

    static bool push(const ConformanceSampledDraw& draw,
        ShaderStage stages,
        std::uint32_t offset,
        std::uint32_t size,
        const void* bytes) noexcept
    {
        return stages == (ShaderStage::Vertex | ShaderStage::Fragment) && !offset
            && size == sizeof(draw.push) && bytes && !std::memcmp(bytes, draw.push.data(), size);
    }

    static bool draw(const ConformanceSampledDraw& draw,
        bool indexed,
        std::uint32_t count,
        std::uint32_t instances,
        std::uint32_t first,
        std::int32_t offset,
        std::uint32_t firstInstance,
        std::uint32_t bindings) noexcept
    {
        return indexed == draw.indexed && count == 3 && instances == 1 && !first && !offset
            && !firstInstance && bindings == (indexed ? 127u : 63u);
    }
};
} // namespace

int main()
{
    using namespace arp;
    const rhi::PrototypeCommandBatchBudget request{
        3u, true, 128u, 4u * 1024u * 1024u, 4u * 1024u * 1024u, 5000000000u};
    assert(!rhi::PrototypeCommandBatchContract::validate(request));
    auto invalidRequest = request;
    invalidRequest.maxRetainedGpuBytes = 0u;
    assert(rhi::PrototypeCommandBatchContract::validate(invalidRequest));
    invalidRequest = request;
    invalidRequest.optIn = false;
    assert(rhi::PrototypeCommandBatchContract::validate(invalidRequest));
    // Backend names never authorize execution without queried profile facts.
    for (const auto backend : {rhi::Backend::Null,
             rhi::Backend::Vulkan,
             rhi::Backend::Metal,
             rhi::Backend::WebGPU,
             rhi::Backend::WebGL})
        assert(!rhi::PrototypeCommandBatchContract::lowering(backend, request, {}).executable);
    constexpr rhi::ConformanceWorkloadBudget budget{16384, 4096, 3};
    const auto source = core::readTextFile(
        ARP_SOURCE_DIR "/tests/fixtures/rhi_conformance_sampled.yaml", budget.maxYamlBytes);
    assert(source.success);
    const char* id = nullptr;
    auto workload = rhi::ConformanceSampledWorkload::parse(source.text, budget, id);
    assert(workload && !id && workload->frames().size() == 3);
    assert(workload->sourceSha256() == core::Sha256::hexDigest(source.text));
    assert(!workload->frames()[0].indexed && workload->frames()[1].indexed);
    assert(workload->frames()[1].uniforms[16] == .5f && workload->frames()[2].uniforms[1] == .125f);
    assert(workload->vertices()[0] == -4 && workload->indices()[2] == 2);
    {
        using Command = SampledWorkloadExpectations;
        const auto& frame = workload->frames()[0];
        const auto& draw = frame.draws[0];
        assert(Command::viewport({0, 0, 64, 64, 0, 1}, frame.extent));
        assert(!Command::viewport({0, 0, 63, 64, 0, 1}, frame.extent));
        assert(Command::scissor({0, 0, 64, 64}, frame.extent));
        assert(!Command::scissor({1, 0, 64, 64}, frame.extent));
        assert(Command::push(
            draw, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, 32, draw.push.data()));
        assert(!Command::push(draw, rhi::ShaderStage::Fragment, 0, 32, draw.push.data()));
        assert(Command::draw(draw, false, 3, 1, 0, 0, 0, 63));
        assert(!Command::draw(draw, false, 3, 1, 0, 0, 0, 31));
        assert(!Command::draw(draw, true, 3, 1, 0, 0, 0, 127));
        rhi::TextureSubresourceRange range;
        range.aspect = rhi::TextureAspect::Color;
        auto barrier = rhi::makeInferredResourceBarrier(rhi::allocateGpuResourceId(),
            range,
            rhi::ResourceState::ColorAttachment,
            rhi::ResourceState::ShaderRead);
        assert(Command::imageScopes(barrier));
        barrier.destinationStages = rhi::PipelineStage::ComputeShader;
        assert(!Command::imageScopes(barrier));
        barrier.destinationStages = rhi::PipelineStage::FragmentShader;
        barrier.sourceAccess = rhi::ResourceAccess::ColorAttachmentRead;
        assert(!Command::imageScopes(barrier));
    }
    for (int mode = 0; mode < 4; ++mode) {
        auto limited = budget;
        if (mode == 0)
            limited.maxYamlBytes = source.text.size() - 1;
        if (mode == 1)
            limited.maxPixelsPerFrame = 4095;
        if (mode == 2)
            limited.maxFrames = 2;
        if (mode == 3)
            limited.maxFrames = 0;
        assert(!rhi::ConformanceSampledWorkload::parse(source.text, limited, id));
        assert(std::strcmp(id, "RHI-CONFORMANCE-WORKLOAD-BUDGET") == 0);
    }
    const auto rejected = [&](core::StringView old, core::StringView replacement) {
        auto input = source.text;
        const auto offset = input.find(old);
        assert(offset != core::pmr::String::npos);
        input.replace(offset, old.size(), replacement);
        assert(!rhi::ConformanceSampledWorkload::parse(input, budget, id) && id);
    };
    rejected("contractVersion: 1", "contractVersion: 3");
    rejected("indices: [0, 1, 2]", "indices: [0, 1, 3]");
    rejected("indices: [0, 1, 2]", "indices: [0, 0, 2]");
    rejected("indices: [0, 1, 2]", "indices: [0, 1, 2.0]");
    rejected("indices: [0, 1, 2]", "indices: [0, 1]");
    rejected("indexed: false", "indexed: 0");
    rejected("width: 64", "width: 0");
    rejected("height: 64", "height: 4294967296");
    rejected("[32, 128, 192, 255]", "[32, 128, 192, 0]");
    rejected("[32, 128, 192, 255]", "[32, 128, 192, 256]");
    rejected("vertices: [-4", "vertices: [.inf");
    rejected("vertices: [-4", "vertices: [1.0e40");
    rejected("vertices: [-4", "vertices: [1.0e-300");
    rejected("vertices: [-4", "vertices: [true");
    rejected("7f32928", "7G32928");
    rejected("sourceA: [32, 128, 192, 255]", "extra: true\n    sourceA: [32, 128, 192, 255]");
    assert(!rhi::ConformanceSampledWorkload::parse(
        source.text + "\n---\nignored: true\n", budget, id));
    // Changing the oracle changes intent identity, never vertices/uniforms/push/source clears.
    auto oracle = source.text;
    oracle.replace(oracle.find("expected: [48"), std::strlen("expected: [48"), "expected: [49");
    const auto changed = rhi::ConformanceSampledWorkload::parse(oracle, budget, id);
    assert(changed && changed->sourceSha256() != workload->sourceSha256());
    assert(changed->frames()[1].uniforms == workload->frames()[1].uniforms);
    assert(changed->frames()[1].push == workload->frames()[1].push);
    assert(changed->frames()[1].sourceA == workload->frames()[1].sourceA);
    assert(changed->frames()[1].sourceB == workload->frames()[1].sourceB);
    assert(changed->vertices() == workload->vertices());
    const auto ping = core::readTextFile(
        ARP_SOURCE_DIR "/tests/fixtures/rhi_conformance_pingpong.yaml", budget.maxYamlBytes);
    assert(ping.success);
    const rhi::ConformanceSampledWorkloadBudget pingBudget{16384, 4096, 3, 4};
    const auto chain = rhi::ConformanceSampledWorkload::parse(ping.text, pingBudget, id);
    assert(chain && !id && chain->frames().size() == 3);
    using R = rhi::ConformanceSampledResource;
    for (const auto& frame : chain->frames()) {
        assert(frame.draws.size() == 4 && frame.draws[0].target == R::PingA);
        assert(frame.draws[1].sourceA == R::PingA && frame.draws[1].target == R::PingB);
        assert(frame.draws[2].sourceA == R::PingB && frame.draws[2].target == R::PingA);
        assert(frame.draws[3].sourceA == R::PingA && frame.draws[3].target == R::Output);
        assert(frame.expected == frame.draws.back().expected);
    }
    const auto pingRejected =
        [&](core::StringView old, core::StringView replacement, const char* diagnostic) {
            auto input = ping.text;
            const auto offset = input.find(old);
            assert(offset != core::pmr::String::npos);
            input.replace(offset, old.size(), replacement);
            assert(!rhi::ConformanceSampledWorkload::parse(input, pingBudget, id));
            assert(id && std::strcmp(id, diagnostic) == 0);
        };
    constexpr auto graphError = "RHI-CONFORMANCE-WORKLOAD-RESOURCE-GRAPH";
    pingRejected("sourceA: SourceA", "sourceA: PingA", graphError);
    pingRejected("sourceA: SourceA", "sourceA: PingB", graphError);
    pingRejected("sourceA: SourceA", "sourceA: Output", graphError);
    pingRejected("sourceA: SourceA", "sourceA: Unknown", graphError);
    pingRejected("sourceA: SourceA", "sourceA: SourceB", graphError);
    pingRejected("target: PingA", "target: SourceA", graphError);
    pingRejected("target: PingA", "target: Output", graphError);
    pingRejected("target: Output", "target: PingB", graphError);
    pingRejected("target: PingB", "target: PingA", graphError);
    pingRejected("target: PingA", "target: Missing", graphError);
    pingRejected("indexed: false", "indexed: 0", "RHI-CONFORMANCE-WORKLOAD-SCHEMA");
    pingRejected(
        "target: PingA", "extra: true\n    target: PingA", "RHI-CONFORMANCE-WORKLOAD-SCHEMA");
    auto limited = pingBudget;
    limited.maxDrawsPerFrame = 3;
    assert(!rhi::ConformanceSampledWorkload::parse(ping.text, limited, id));
    assert(std::strcmp(id, "RHI-CONFORMANCE-WORKLOAD-BUDGET") == 0);
    assert(!rhi::ConformanceSampledWorkload::parse(ping.text, budget, id));
    limited.maxDrawsPerFrame = 0;
    assert(!rhi::ConformanceSampledWorkload::parse(ping.text, limited, id));
    auto changedOracle = ping.text;
    const auto expectedOffset = changedOracle.find("expected: [32, 128, 192, 255]");
    assert(expectedOffset != core::pmr::String::npos);
    changedOracle.replace(expectedOffset, std::strlen("expected: [32"), "expected: [33");
    const auto independent = rhi::ConformanceSampledWorkload::parse(changedOracle, pingBudget, id);
    assert(independent && independent->sourceSha256() != chain->sourceSha256());
    for (std::size_t f = 0; f < chain->frames().size(); ++f) {
        assert(independent->frames()[f].uniforms == chain->frames()[f].uniforms);
        for (std::size_t d = 0; d < 4; ++d) {
            const auto& a = independent->frames()[f].draws[d];
            const auto& b = chain->frames()[f].draws[d];
            assert(a.sourceA == b.sourceA && a.sourceB == b.sourceB && a.target == b.target);
            assert(a.push == b.push && a.indexed == b.indexed);
        }
    }
}
