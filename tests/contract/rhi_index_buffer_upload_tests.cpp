#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/transfer/transfer_index_buffer_upload.h"
#include "rhi/semantics/index_buffer_upload.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"
#include "tests/fixtures/null_submission_outcome.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string_view>

using namespace arp;
using namespace arp::rhi;

static_assert(!std::is_default_constructible_v<GpuBuffer::InitializedIndexContent>);
static_assert(!std::is_constructible_v<GpuBuffer::InitializedIndexContent,
    std::shared_ptr<const IndexInputConsumptionContract>,
    std::shared_ptr<const GpuBufferWriteSealState>,
    std::uint64_t,
    std::uint64_t,
    std::shared_ptr<const GpuCompletion>>);

namespace {
IndexBufferUploadBudget budget()
{
    return {1u, 4096u, 65536u, 4u, 1024u, 65536u};
}

struct Source {
    std::array<std::uint8_t, 12u> bytes{2, 0, 0, 0, 6, 0, 0, 0, 4, 0, 0, 0};

    IndexBufferUploadDesc desc() const
    {
        return {{bytes.data(), bytes.size()}, IndexFormat::Uint32, 3u, true};
    }
};

void expect(const char* actual, const char* expected)
{
    if (!actual || std::strcmp(actual, expected)) {
        std::fprintf(stderr, "expected %s, got %s\n", expected, actual ? actual : "success");
        std::abort();
    }
}

void negatives()
{
    auto device = createNullDevice();
    Source source;
    auto quota = core::makeShared<core::CpuMemoryQuota>(65536u);
    const auto originalSubmitCount = device->queue().submitCount();
    const auto reject = [&](const auto& desc, const auto& b, const auto& q, const char* id) {
        auto result = device->uploadIndexBuffer(desc, b, q);
        assert(!result && device->queue().submitCount() == originalSubmitCount);
        expect(result.status().diagnosticId(), id);
        assert(!quota->liveBytes());
    };
    auto b = budget();
    b.contractVersion = 0;
    reject(source.desc(), b, quota, "RHI-INDEX-UPLOAD-VERSION");
    b = budget();
    b.maxBufferBytes = 11u;
    reject(source.desc(), b, quota, "RHI-INDEX-UPLOAD-PAYLOAD-CAPACITY");
    b = budget();
    b.maxCopyCommands = 2u;
    reject(source.desc(), b, quota, "RHI-INDEX-UPLOAD-COPY-CAPACITY");
    b = budget();
    b.maxCopyBytes = 3u;
    reject(source.desc(), b, quota, "RHI-INDEX-UPLOAD-COPY-ALIGNMENT");
    b = budget();
    b.maxCopyCommands = UINT32_MAX;
    reject(source.desc(), b, quota, "RHI-INDEX-UPLOAD-BUDGET");
    b = budget();
    b.maxRecordingCpuBytes = 0u;
    reject(source.desc(), b, quota, "RHI-INDEX-UPLOAD-BUDGET");
    reject(source.desc(),
        budget(),
        std::shared_ptr<core::CpuMemoryQuota>{},
        "RHI-INDEX-UPLOAD-CONTENT-QUOTA");
    auto desc = source.desc();
    desc.format = static_cast<IndexFormat>(255);
    reject(desc, budget(), quota, "RHI-INDEX-INPUT-FORMAT-UNKNOWN");
    desc = source.desc();
    desc.littleEndianBytes = {};
    reject(desc, budget(), quota, "RHI-INDEX-UPLOAD-SOURCE");
    desc = source.desc();
    desc.maxAnalysisIndices = 0u;
    reject(desc, budget(), quota, "RHI-INDEX-INPUT-ANALYSIS-CAPACITY");
    desc = source.desc();
    desc.littleEndianBytes = {source.bytes.data(), 6u};
    reject(desc, budget(), quota, "RHI-INDEX-UPLOAD-COPY-ALIGNMENT");
    b = budget();
    b.maxContentCpuBytes = 1u;
    auto tiny = core::makeShared<core::CpuMemoryQuota>(1u);
    reject(source.desc(), b, tiny, "RHI-INDEX-UPLOAD-CPU-ALLOCATION");
    assert(!tiny->liveBytes());
    tests::CapabilityOverrideDevice disabled(*device, [](DeviceCapabilities& caps) {
        caps.memory.deviceLocal = false;
    });
    auto refused = disabled.uploadIndexBuffer(source.desc(), budget(), quota);
    assert(!refused);
    expect(refused.status().diagnosticId(), "RHI-INDEX-UPLOAD-EXECUTION-UNAVAILABLE");
    assert(!quota->liveBytes());
}

void ownership()
{
    auto device = createNullDevice();
    auto quota = core::makeShared<core::CpuMemoryQuota>(65536u);
    auto uploaded = [&] {
        Source source;
        auto result = device->uploadIndexBuffer(source.desc(), budget(), quota);
        if (!result)
            std::fprintf(stderr, "upload failed: %s\n", result.status().diagnosticId());
        assert(result);
        source.bytes.fill(0u);
        return std::move(result).takeValue();
    }();
    assert(uploaded.submission.success && uploaded.submission.completion()->completed());
    assert(uploaded.submission.completion()->kind() == GpuCompletionKind::Validator);
    assert(uploaded.buffer->desc().memory == MemoryUsage::GpuOnly);
    assert(uploaded.buffer->hostWritesSealed() && uploaded.buffer->gpuWritesSealed()
        && uploaded.buffer->gpuTransferWritesSealed());
    assert(uploaded.buffer->initializedIndexContent());
    auto observed = *uploaded.buffer->initializedIndexContent();
    IndexDrawRange range;
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(!observed.analyze(IndexFormat::Uint32, 0u, 0u, 3u, -2, range));
    assert(range.firstVertex == 0u && range.vertexCount == 5u);
    expect(observed.analyze(IndexFormat::Uint16, 0u, 0u, 3u, 0, range), "RHI-INDEX-CONTENT-FORMAT");
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    Source changed;
    expect(device->writeBuffer(*uploaded.buffer, changed.bytes.data(), changed.bytes.size())
               .diagnosticId(),
        "RHI-BUFFER-HOST-WRITES-SEALED");
    assert(quota->liveBytes());
    uploaded.buffer.reset();
    // A copied observation owns its immutable CPU bytes after the wrapper dies.
    assert(!observed.analyze(IndexFormat::Uint32, 0u, 0u, 3u, 0, range));
    assert(range.firstVertex == 2u && range.vertexCount == 5u);
}

void submissionOutcomes()
{
    auto inner = createNullDevice();
    tests::CapabilityOverrideDevice device(*inner, nullptr);
    tests::OutcomeQueue queue;
    device.overrideQueue(&queue);
    Source source;
    auto quota = core::makeShared<core::CpuMemoryQuota>(65536u);
    queue.reject = true;
    auto rejected = device.uploadIndexBuffer(source.desc(), budget(), quota);
    assert(!rejected && !quota->liveBytes());
    expect(rejected.status().diagnosticId(), "TEST-INDEX-UPLOAD-REJECTED");
    queue.reject = false;
    queue.acceptedError = true;
    {
        auto error = device.uploadIndexBuffer(source.desc(), budget(), quota);
        assert(error && error.value().submission.accepted() && !error.value().submission.success);
        assert(error.value().submission.completion() == queue.completion);
        assert(!error.value().buffer->initializedIndexContent() && !quota->liveBytes());
    }
    queue.acceptedError = false;
    queue.completion->mode = GpuCompletionKind::Prototype;
    {
        auto wrong = device.uploadIndexBuffer(source.desc(), budget(), quota);
        assert(wrong && wrong.value().submission.accepted() && !wrong.value().submission.success);
        expect(
            wrong.value().submission.status().diagnosticId(), "RHI-INDEX-UPLOAD-COMPLETION-KIND");
        assert(wrong.value().submission.completion() == queue.completion
            && !wrong.value().buffer->initializedIndexContent());
    }
    queue.completion->mode = GpuCompletionKind::Validator;
    {
        auto pending = device.uploadIndexBuffer(source.desc(), budget(), quota);
        assert(pending && pending.value().submission.success);
        auto content = *pending.value().buffer->initializedIndexContent();
        IndexDrawRange range;
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (int i = 0; i < 30; ++i) {
            expect(content.analyze(IndexFormat::Uint32, 0, 0, 3, 0, range),
                "RHI-INDEX-CONTENT-UPLOAD-PENDING");
            assert(!range.vertexCount);
        }
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        queue.completion->state = GpuCompletionState::Completed;
        assert(!content.analyze(IndexFormat::Uint32, 0, 0, 3, 0, range));
        assert(range.firstVertex == 2u && range.vertexCount == 5u);
        queue.completion->state = GpuCompletionState::Failed;
        expect(content.diagnostic(), "RHI-INDEX-CONTENT-UPLOAD-FAILED");
    }
    assert(!quota->liveBytes());
    device.failCommandEncoderCreation(true);
    const auto submissions = queue.submitCount();
    auto noEncoder = device.uploadIndexBuffer(source.desc(), budget(), quota);
    assert(!noEncoder && queue.submitCount() == submissions && !quota->liveBytes());
}

void exactContentBudget()
{
    auto device = createNullDevice();
    Source source;
    auto large = core::makeShared<core::CpuMemoryQuota>(65536u);
    std::uint64_t required = 0u;
    {
        auto measured = device->uploadIndexBuffer(source.desc(), budget(), large);
        assert(measured && measured.value().submission.success);
        required = large->liveBytes();
        assert(required);
    }
    assert(!large->liveBytes());
    for (auto bytes : {required, required - 1u, std::uint64_t{1u}}) {
        auto b = budget();
        b.maxContentCpuBytes = bytes;
        auto quota = core::makeShared<core::CpuMemoryQuota>(bytes);
        const auto count = device->queue().submitCount();
        {
            auto result = device->uploadIndexBuffer(source.desc(), b, quota);
            if (bytes == required) {
                assert(
                    result && result.value().submission.success && quota->liveBytes() == required);
            } else {
                assert(!result && count == device->queue().submitCount());
                expect(result.status().diagnosticId(), "RHI-INDEX-UPLOAD-CPU-ALLOCATION");
            }
        }
        assert(!quota->liveBytes());
    }
}

void lowerings()
{
    using C = semantics::IndexBufferUploadContract;
    const auto null = C::lowering(Backend::Null);
    assert(null.available && null.completion == GpuCompletionKind::Validator);
    for (auto backend : {Backend::Vulkan, Backend::Metal}) {
        const auto native = C::lowering(backend);
        assert(native.available && native.completion == GpuCompletionKind::Native);
    }
    assert(!C::lowering(Backend::WebGPU).available);
    assert(!C::lowering(Backend::WebGL).available);
    assert(!C::lowering(static_cast<Backend>(255)).available);
}
} // namespace

int main(int argc, char** argv)
{
    lowerings();
    negatives();
    ownership();
    submissionOutcomes();
    exactContentBudget();
    if (argc == 2 && std::string_view(argv[1]) == "--null-hidden-frame") {
        auto device = createNullDevice();
        const auto report = test::NullHiddenFrameFixture::run(*device);
        assert(report.success && report.submittedFrameCount >= 2u);
    }
    std::puts(
        "index upload: owned content, budgets, sealed device-local intent and Null lowering PASS");
}
