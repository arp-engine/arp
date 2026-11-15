#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/transfer/transfer_index_buffer_upload.h"
#include "rhi/frontend/transfer/transfer_index_range_copy.h"
#include "rhi/semantics/index_range_copy.h"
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

namespace {
constexpr IndexRangeCopyBudget budget{1u, 4u, 16u, 64u, 1024u, 8u, 65536u, 65536u, 65536u};

auto quota()
{
    return core::makeShared<core::CpuMemoryQuota>(65536u);
}

void expect(const char* actual, const char* expected)
{
    if (!actual || std::strcmp(actual, expected)) {
        std::fprintf(stderr, "expected %s, got %s\n", expected, actual ? actual : "success");
        std::abort();
    }
}

core::SharedPtr<GpuBuffer> source(
    GpuDevice& device, bool copySource = true, IndexFormat format = IndexFormat::Uint32)
{
    const std::array<std::uint8_t, 24> bytes{
        0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 4, 0, 0, 0, 5, 0, 0, 0};
    auto r = device.uploadIndexBuffer(
        {bytes, format, 6u, copySource}, {1u, 1024u, 65536u, 8u, 64u, 65536u}, quota());
    assert(r && r.value().submission.success);
    return core::shareUnique(std::move(r).takeValue().buffer);
}

void contentAndOwnership()
{
    auto device = createNullDevice();
    auto a = source(*device), b = source(*device);
    std::array<IndexRangeCopyRange, 3> ranges{{{a, 3, 3}, {b, 0, 3}, {a, 1, 2}}};
    auto content = quota(), preparation = quota();
    auto r = device->copyIndexRanges({ranges, 8u, true}, budget, content, preparation);
    if (!r)
        std::fprintf(stderr, "range copy: %s\n", r.status().diagnosticId());
    assert(r && r.value().state == IndexRangeCopyState::Submitted && r.value().submission
        && r.value().submission->success);
    assert(preparation->liveBytes() == 0u && content->liveBytes() > 0u);
    assert(a->state() == ResourceState::ShaderRead && b->state() == ResourceState::ShaderRead);
    auto result = std::move(r).takeValue();
    assert(result.buffer->hostWritesSealed() && result.buffer->gpuWritesSealed()
        && result.buffer->gpuTransferWritesSealed());
    auto observed = *result.buffer->initializedIndexContent();
    ranges = {};
    a.reset();
    b.reset();
    result.buffer.reset();
    constexpr std::array<std::uint32_t, 8> expected{3, 4, 5, 0, 1, 2, 1, 2};
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        IndexDrawRange row;
        assert(!observed.analyze(IndexFormat::Uint32, 0, i, 1, 0, row));
        assert(row.firstVertex == expected[i] && row.vertexCount == 1u);
    }
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
}

void admission()
{
    auto device = createNullDevice();
    auto a = source(*device), b = source(*device);
    std::array<IndexRangeCopyRange, 2> ranges{{{a, 0, 3}, {b, 3, 3}}};
    auto content = quota(), preparation = quota();
    const auto reject = [&](IndexRangeCopyBudget limits, const char* id) {
        const auto submissions = device->queue().submitCount();
        auto r = device->copyIndexRanges({ranges, 6, true}, limits, content, preparation);
        assert(!r && device->queue().submitCount() == submissions);
        expect(r.status().diagnosticId(), id);
        assert(!content->liveBytes() && !preparation->liveBytes());
    };
    auto limits = budget;
    limits.contractVersion = 0;
    reject(limits, "RHI-INDEX-COPY-VERSION");
    limits = budget;
    limits.maxDestinationBytes = 23;
    reject(limits, "RHI-INDEX-COPY-PAYLOAD-CAPACITY");
    limits = budget;
    limits.maxSources = 1;
    reject(limits, "RHI-INDEX-COPY-SOURCE-CAPACITY");
    limits = budget;
    limits.maxRanges = 1;
    reject(limits, "RHI-INDEX-COPY-RANGE-CAPACITY");
    limits = budget;
    limits.maxCopyCommands = 3;
    reject(limits, "RHI-INDEX-COPY-COPY-CAPACITY");
    limits = budget;
    limits.maxCopyBytes = 3;
    reject(limits, "RHI-INDEX-COPY-ALIGNMENT");
    for (auto first : {std::uint64_t{6}, UINT64_MAX}) {
        ranges[0].firstIndex = first;
        reject(budget, "RHI-INDEX-COPY-RANGE");
    }
    ranges[0] = {a, 0, UINT64_MAX};
    reject(budget, "RHI-INDEX-COPY-RANGE");
    ranges[0] = {a, 0, 0};
    reject(budget, "RHI-INDEX-COPY-RANGE");
    ranges[0] = {nullptr, 0, 3};
    reject(budget, "RHI-INDEX-COPY-SOURCE");
    auto foreign = createNullDevice();
    ranges[0] = {source(*foreign), 0, 3};
    reject(budget, "RHI-INDEX-COPY-DEVICE");
    ranges[0] = {source(*device, false), 0, 3};
    reject(budget, "RHI-INDEX-COPY-IMMUTABLE-SOURCE");
    ranges[0] = {source(*device, true, IndexFormat::Uint16), 0, 3};
    // These extra source uploads change only the admission baseline below.
    auto r = device->copyIndexRanges({ranges, 6, true}, budget, content, preparation);
    assert(!r);
    expect(r.status().diagnosticId(), "RHI-INDEX-COPY-FORMAT");
}

void pendingAndFailures()
{
    auto inner = createNullDevice();
    tests::CapabilityOverrideDevice device(*inner, nullptr);
    auto completed = source(device);
    tests::OutcomeQueue queue;
    device.overrideQueue(&queue);
    auto a = source(device);
    std::array<IndexRangeCopyRange, 2> ranges{{{a, 3, 3}, {a, 0, 3}}};
    auto content = quota(), preparation = quota();
    const auto before = queue.submitCount();
    for (unsigned i = 0; i < 30; ++i) {
        auto r = device.copyIndexRanges({ranges, 6, true}, budget, content, preparation);
        assert(r && r.value().state == IndexRangeCopyState::PendingSources && !r.value().buffer
            && !r.value().submission && queue.submitCount() == before);
        assert(!content->liveBytes() && !preparation->liveBytes());
    }
    queue.completion->state = GpuCompletionState::Completed;
    auto unexecuted = device.copyIndexRanges({ranges, 6, true}, budget, content, preparation);
    assert(!unexecuted);
    expect(unexecuted.status().diagnosticId(), "RHI-INDEX-COPY-SOURCE-STATE");
    queue.completion->state = GpuCompletionState::Failed;
    auto lost = device.copyIndexRanges({ranges, 6, true}, budget, content, preparation);
    assert(!lost);
    expect(lost.status().diagnosticId(), "RHI-INDEX-CONTENT-UPLOAD-FAILED");
    a = std::move(completed);
    ranges = {{{a, 3, 3}, {a, 0, 3}}};
    queue.completion = core::makeShared<tests::ObservedCompletion>();
    auto r = device.copyIndexRanges({ranges, 6, true}, budget, content, preparation);
    if (!r)
        std::fprintf(stderr, "range copy fixture: %s\n", r.status().diagnosticId());
    assert(r && r.value().submission && r.value().submission->success);
    auto observation = *r.value().buffer->initializedIndexContent();
    expect(observation.diagnostic(), "RHI-INDEX-CONTENT-UPLOAD-PENDING");
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (unsigned i = 0; i < 30; ++i)
        expect(observation.diagnostic(), "RHI-INDEX-CONTENT-UPLOAD-PENDING");
    assert(allocations == core::defaultCpuAllocator().stats().allocationCount);
    queue.completion->state = GpuCompletionState::Completed;
    assert(!observation.diagnostic());
    queue.completion->state = GpuCompletionState::Failed;
    expect(observation.diagnostic(), "RHI-INDEX-CONTENT-UPLOAD-FAILED");
    for (unsigned mode = 0; mode < 3; ++mode) {
        queue.completion = core::makeShared<tests::ObservedCompletion>();
        queue.reject = mode == 0;
        queue.acceptedError = mode == 1;
        if (mode == 2)
            queue.completion->mode = GpuCompletionKind::Prototype;
        auto failed = device.copyIndexRanges({ranges, 6, true}, budget, quota(), quota());
        if (mode == 0) {
            assert(!failed);
            expect(failed.status().diagnosticId(), "TEST-INDEX-UPLOAD-REJECTED");
        } else {
            assert(failed && failed.value().submission->accepted()
                && !failed.value().submission->success && failed.value().buffer
                && !failed.value().buffer->initializedIndexContent());
            assert(failed.value().submission->completion() == queue.completion);
        }
        assert(a->state() == ResourceState::ShaderRead);
    }
}

void quotasAndLowering()
{
    auto device = createNullDevice();
    auto a = source(*device);
    const std::array<IndexRangeCopyRange, 1> ranges{{{a, 0, 6}}};
    for (unsigned which = 0; which < 3; ++which) {
        auto b = budget;
        auto c = quota(), p = quota();
        if (which == 0) {
            b.maxContentCpuBytes = 1;
            c = core::makeShared<core::CpuMemoryQuota>(1);
        }
        if (which == 1) {
            b.maxPreparationCpuBytes = 1;
            p = core::makeShared<core::CpuMemoryQuota>(1);
        }
        if (which == 2)
            b.maxRecordingCpuBytes = 1;
        const auto before = device->queue().submitCount();
        auto r = device->copyIndexRanges({ranges, 6, true}, b, c, p);
        assert(!r && device->queue().submitCount() == before && !c->liveBytes() && !p->liveBytes());
        expect(r.status().diagnosticId(),
            which == 2 ? "RHI-OBJECT-CREATION-CPU-ALLOCATION" : "RHI-INDEX-COPY-CPU-ALLOCATION");
        assert(a->state() == ResourceState::ShaderRead);
    }
    auto c = quota();
    auto aliased = device->copyIndexRanges({ranges, 6, true}, budget, c, c);
    assert(!aliased);
    expect(aliased.status().diagnosticId(), "RHI-INDEX-COPY-QUOTA-DOMAIN");
    for (unsigned missing = 0; missing < 2; ++missing) {
        auto result = device->copyIndexRanges(
            {ranges, 6, true}, budget, missing ? quota() : nullptr, missing ? nullptr : quota());
        assert(!result);
        expect(result.status().diagnosticId(), "RHI-INDEX-COPY-QUOTA");
    }
    const tests::CapabilityOverrideDevice::Mutator unavailable[]{[](DeviceCapabilities& caps) {
                                                                     caps.memory.deviceLocal =
                                                                         false;
                                                                 },
        [](DeviceCapabilities& caps) {
            caps.explicitFeatures.explicitBarriers = false;
        }};
    for (const auto mutate : unavailable) {
        tests::CapabilityOverrideDevice restricted(*device, mutate);
        auto content = quota(), preparation = quota();
        const auto before = device->queue().submitCount();
        auto result = restricted.copyIndexRanges({ranges, 6, true}, budget, content, preparation);
        assert(!result && before == device->queue().submitCount() && !content->liveBytes()
            && !preparation->liveBytes());
        expect(result.status().diagnosticId(), "RHI-INDEX-COPY-EXECUTION-UNAVAILABLE");
    }
    using C = semantics::IndexRangeCopyContract;
    assert(C::lowering(Backend::Null).completion == GpuCompletionKind::Validator);
    for (auto backend : {Backend::Vulkan, Backend::Metal})
        assert(C::lowering(backend).available
            && C::lowering(backend).completion == GpuCompletionKind::Native);
    for (auto backend : {Backend::WebGPU, Backend::WebGL, static_cast<Backend>(255)})
        assert(!C::lowering(backend).available);
}
} // namespace

int main(int argc, char** argv)
{
    contentAndOwnership();
    admission();
    pendingAndFailures();
    quotasAndLowering();
    if (argc == 2 && std::string_view(argv[1]) == "--null-hidden-frame") {
        auto device = createNullDevice();
        assert(test::NullHiddenFrameFixture::run(*device).success);
    }
    std::puts("owning GPU index range copy contracts PASS");
}
