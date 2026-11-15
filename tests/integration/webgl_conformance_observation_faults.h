#pragma once

#include "core/diagnostics/diagnostic_error.h"
#include "rhi/conformance/sampled_workload.h"
#include "rhi/frontend/command/ordered_graphics_execution.h"

#include <GLES2/gl2.h>
#include <algorithm>

namespace arp::rhi::webgl::test {
EM_JS(void, conformanceObservationSource, (const char* source), {
    // clang-format off
    Module.conformanceRejectionSource = UTF8ToString(source);
    // clang-format on
});
EM_JS(int, conformanceObservationFault, (), {
    // clang-format off
    return Number(new URLSearchParams(location.search).get('conformanceFault') || 0);
    // clang-format on
});

EM_JS(int, conformanceLoseOriginalContext, (), {
    // clang-format off
    const gl = GL.currentContext.GLctx;
    const extension = gl.getExtension('WEBGL_lose_context');
    if (!extension) return 0;
    extension.loseContext();
    return gl.isContextLost() ? 1 : 0;
    // clang-format on
});

// Intentional fixture mutations, confined to negative integration tests.
class ConformanceObservationFaults final {
public:
    struct ObservationBudget {
        std::uint32_t contractVersion = 0, maxFrames = 0;
        bool prototypeOptIn = false;
        std::uint64_t maxOutputBytes = 0, maxCpuMetadataBytes = 0;
    };
    // These checks belong to the test oracle. They compare the authored fixture
    // with the actual workload inputs and never authorize backend execution.
    static const char* validateFrame(const ConformanceSampledWorkload& expected,
        const ConformanceSampledWorkload& recorded,
        const RenderPipeline& pipeline,
        const RenderPipelineDesc& definition,
        std::size_t index)
    {
        const auto& frame = expected.frames()[index];
        const auto& actual = recorded.frames()[index];
        if (pipeline.shaderReflection().sourceSha256 != expected.shaderSourceSha256())
            return "RHI-CONFORMANCE-ORIGINAL-SHADER";
        if (definition.colorTargets.size() != 1 || definition.colorTargets[0].blendEnabled
            || definition.colorTargets[0].writeMask != ColorWriteMask::All)
            return "RHI-CONFORMANCE-ORIGINAL-PIPELINE";
        if (expected.vertices() != recorded.vertices())
            return "RHI-CONFORMANCE-ORIGINAL-VERTICES";
        if (frame.sourceA != actual.sourceA || frame.sourceB != actual.sourceB)
            return "RHI-CONFORMANCE-ORIGINAL-CLEAR";
        if (frame.uniforms != actual.uniforms)
            return "RHI-CONFORMANCE-ORIGINAL-UNIFORM-SNAPSHOT";
        if (frame.draws.size() != actual.draws.size())
            return "RHI-CONFORMANCE-ORIGINAL-PASS-DRAW-COUNT";
        for (std::size_t i = 0; i < frame.draws.size(); ++i) {
            const auto& draw = frame.draws[i];
            const auto& value = actual.draws[i];
            if (draw.indexed != value.indexed || draw.target != value.target)
                return "RHI-CONFORMANCE-ORIGINAL-DRAW";
            if (draw.push != value.push)
                return "RHI-CONFORMANCE-ORIGINAL-UNIFORM-SNAPSHOT";
            if (draw.sourceA != value.sourceA || draw.sourceB != value.sourceB)
                return "RHI-CONFORMANCE-ORIGINAL-SAMPLED-IDENTITY";
            if (draw.indexed && expected.indices() != recorded.indices())
                return "RHI-CONFORMANCE-ORIGINAL-INDICES";
        }
        return nullptr;
    }

    static core::pmr::String recorderSource(core::StringView source)
    {
        core::pmr::String result(source, &core::defaultCpuMemoryResource());
        switch (conformanceObservationFault()) {
        case 1:
            replace(result, "sourceA: [32,", "sourceA: [33,");
            break;
        case 2:
            replace(result, "push: [0,", "push: [0.125,");
            break;
        case 3:
            replace(result, "indexed: false", "indexed: true");
            break;
        case 4:
            replace(result, "vertices: [-4,", "vertices: [-3,");
            break;
        case 6:
            replace(result, "indices: [0, 1, 2]", "indices: [0, 2, 1]");
            break;
        case 7:
            replace(result, "sourceA: SourceA", "sourceA: SourceB");
            replace(result, "sourceB: SourceB", "sourceB: SourceA");
            break;
        case 9:
            replace(result, "uniforms: [1,", "uniforms: [0.5,");
            break;
        default:
            break;
        }
        return result;
    }

    static core::pmr::String issuerSource(core::StringView source)
    {
        core::pmr::String result(source, &core::defaultCpuMemoryResource());
        if (conformanceObservationFault() == 16)
            replace(result, "shaderSourceSha256: 7", "shaderSourceSha256: 8");
        if (conformanceObservationFault() == 5)
            replace(result, "expected: [32,", "expected: [33,");
        return result;
    }

    static ObservationBudget request()
    {
        ObservationBudget r{1, 3, true, 4096 * 4 * 3, 256 * 1024};
        switch (conformanceObservationFault()) {
        case 10:
            r.prototypeOptIn = false;
            break;
        case 11:
            r.maxOutputBytes = 1;
            break;
        case 12:
            r.maxCpuMetadataBytes = 1;
            break;
        case 13:
            r.maxFrames = 1;
            break;
        default:
            break;
        }
        return r;
    }

private:
    static void replace(core::pmr::String& source, core::StringView from, core::StringView to)
    {
        const auto offset = source.find(from);
        if (offset == core::pmr::String::npos)
            throw core::DiagnosticError("CONFORMANCE-FAULT-MUTATION-NOT-APPLIED");
        source.replace(offset, from.size(), to);
    }
};

// External, cold test observation of the real browser drawing buffer. There is
// no sealed native receipt or completion claim. The production execution is
// observed through its existing quota/lifetime gate, including after retirement.
class ConformanceCanvasObservation final {
public:
    template <class Workload>
    ConformanceCanvasObservation(std::shared_ptr<OriginalOrderedGraphicsExecution> execution,
        const Workload& workload,
        ConformanceObservationFaults::ObservationBudget request,
        std::shared_ptr<core::CpuMemoryQuota> quota)
        : execution_(std::move(execution)), quota_(std::move(quota)), request_(request),
          frameCount_(workload.frames().size())
    {
        conformanceObservationSource("TestObservationAdmission");
        if (request_.contractVersion != 1 || !request_.prototypeOptIn)
            throw core::DiagnosticError("RHI-CONFORMANCE-ORIGINAL-OPT-IN");
        if (!request_.maxFrames || !request_.maxOutputBytes || !request_.maxCpuMetadataBytes)
            throw core::DiagnosticError("RHI-CONFORMANCE-ORIGINAL-BUDGET");
        if (const auto* id = execution_->metadataQuotaDiagnostic(quota_))
            throw core::DiagnosticError(id);
        if (quota_->limitBytes() != request_.maxCpuMetadataBytes)
            throw core::DiagnosticError("RHI-CONFORMANCE-ORIGINAL-QUOTA");
        if (!frameCount_ || frameCount_ > request_.maxFrames)
            throw core::DiagnosticError("RHI-CONFORMANCE-ORIGINAL-FRAME-BUDGET");
        std::uint64_t total = 0, largest = 0;
        for (const auto& frame : workload.frames()) {
            const auto pixels = std::uint64_t(frame.extent.width) * frame.extent.height;
            if (pixels > SIZE_MAX / 4 || pixels > (request_.maxOutputBytes - total) / 4)
                throw core::DiagnosticError("RHI-CONFORMANCE-ORIGINAL-OUTPUT-BUDGET");
            total += pixels * 4;
            largest = std::max(largest, pixels * 4);
        }
        try {
            core::CpuMemoryQuotaScope scope(quota_);
            pixels_.resize(static_cast<std::size_t>(largest));
        } catch (const std::bad_alloc&) {
            throw core::DiagnosticError("RHI-CONFORMANCE-ORIGINAL-CPU-ALLOCATION");
        }
    }

    const char* commandQuotaDiagnostic(const std::shared_ptr<core::CpuMemoryQuota>& quota) const
    {
        return core::SharedOwnerProjection::overlapsOwner(quota_, quota)
            ? "RHI-CONFORMANCE-ORIGINAL-QUOTA-OVERLAP"
            : nullptr;
    }

    void observe(Extent2D extent, const std::array<std::uint8_t, 4>& expected)
    {
        conformanceObservationSource("ExternalPixels");
        const auto size = std::size_t(extent.width) * extent.height * 4;
        if (next_ >= frameCount_ || size > pixels_.size())
            throw core::DiagnosticError("RHI-CONFORMANCE-ORIGINAL-FRAMES-EXHAUSTED");
        if (glGetError() != GL_NO_ERROR)
            throw core::DiagnosticError("CONFORMANCE-OBSERVATION-PRIOR-GL-ERROR");
        GLint framebuffer = 0, alignment = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
        glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, extent.width, extent.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels_.data());
        glPixelStorei(GL_PACK_ALIGNMENT, alignment);
        glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(framebuffer));
        if (glGetError() != GL_NO_ERROR)
            throw core::DiagnosticError("CONFORMANCE-OBSERVATION-GL-READBACK");
        for (std::size_t i = 0; i < size; ++i)
            if (pixels_[i] != expected[i % expected.size()])
                throw core::DiagnosticError("RHI-CONFORMANCE-ORIGINAL-OUTPUT-MISMATCH");
        ++next_;
        observedBytes_ += size;
    }

    const char* diagnostic() const noexcept
    {
        if (const auto* id = execution_->metadataQuotaDiagnostic(quota_))
            return id;
        if (quota_->limitBytes() != request_.maxCpuMetadataBytes)
            return "RHI-CONFORMANCE-ORIGINAL-QUOTA";
        return next_ == frameCount_ ? nullptr : "RHI-CONFORMANCE-ORIGINAL-INCOMPLETE";
    }

    std::size_t observedFrames() const noexcept { return next_; }
    std::size_t observedBytes() const noexcept { return observedBytes_; }

private:
    std::shared_ptr<OriginalOrderedGraphicsExecution> execution_;
    std::shared_ptr<core::CpuMemoryQuota> quota_;
    ConformanceObservationFaults::ObservationBudget request_;
    std::size_t frameCount_, next_ = 0, observedBytes_ = 0;
    core::ByteBuffer pixels_{&core::defaultCpuMemoryResource()};
};
} // namespace arp::rhi::webgl::test
