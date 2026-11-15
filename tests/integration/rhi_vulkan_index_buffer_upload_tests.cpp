#include "rhi/backends/vulkan/vulkan_backend_objects.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/transfer/transfer_index_buffer_upload.h"
#include "rhi/frontend/transfer/transfer_index_range_copy.h"
#include "tests/fixtures/renderdoc_capture.h"
#include "tests/fixtures/vulkan_heap_owner_fixture.h"
#include "tests/fixtures/vulkan_transfer_fixture.h"

#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>

using namespace arp;
using namespace arp::rhi;
using namespace arp::rhi_vulkan;

namespace {
constexpr IndexBufferUploadBudget budget{1u, 4096u, 65536u, 4u, 1024u, 65536u};

void upload(GpuDevice& device, IndexFormat format, bool gated = true)
{
    auto quota = core::makeShared<core::CpuMemoryQuota>(budget.maxContentCpuBytes);
    const std::array<std::uint8_t, 12u> wide{2, 0, 0, 0, 6, 0, 0, 0, 4, 0, 0, 0};
    const std::array<std::uint8_t, 8u> narrow{2, 0, 6, 0, 4, 0, 1, 0};
    const core::ArrayView<std::uint8_t> expected = format == IndexFormat::Uint32
        ? core::ArrayView<std::uint8_t>{wide}
        : core::ArrayView<std::uint8_t>{narrow};
    auto gate = gated ? core::makeUnique<tests::VulkanTransferGate>(device) : nullptr;
    auto result = [&] {
        std::array<std::uint8_t, 12u> source{};
        std::copy(expected.begin(), expected.end(), source.begin());
        auto uploaded = device.uploadIndexBuffer(
            {{source.data(), expected.size()}, format, 4u, true}, budget, quota);
        source.fill(255u);
        return uploaded;
    }();
    const bool accepted = result && result.value().submission.success;
    const bool pending = accepted
        && result.value().submission.completion()->poll().state == GpuCompletionState::Pending;
    const bool native =
        accepted && result.value().submission.completion()->kind() == GpuCompletionKind::Native;
    bool refused = accepted && result.value().buffer->initializedIndexContent().has_value();
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    if (gated && refused)
        for (unsigned i = 0u; i < 30u; ++i) {
            const auto* id = result.value().buffer->initializedIndexContent()->diagnostic();
            refused = id && std::strcmp(id, "RHI-INDEX-CONTENT-UPLOAD-PENDING") == 0 && refused;
        }
    const bool noHotAllocation = core::defaultCpuAllocator().stats().allocationCount == allocations;
    if (gate)
        gate->release();
    if (!accepted)
        std::fprintf(stderr,
            "upload failure: %s\n",
            result ? result.value().submission.status().diagnosticId()
                   : result.status().diagnosticId());
    tests::drainTransferFixture(device);
    assert(accepted && native && noHotAllocation);
    if (gated)
        assert(pending && refused);
    auto uploaded = std::move(result).takeValue();
    assert(uploaded.buffer->desc().memory == MemoryUsage::GpuOnly);
    assert(uploaded.buffer->hostWritesSealed() && uploaded.buffer->gpuTransferWritesSealed());
    IndexDrawRange range;
    assert(!uploaded.buffer->initializedIndexContent()->analyze(format, 0u, 0u, 3u, -2, range));
    assert(range.firstVertex == 0u && range.vertexCount == 5u);
    tests::verifyTransferFixtureBytes(device, *uploaded.buffer, expected);
    uploaded.buffer.reset();
    assert(!quota->liveBytes());
    std::printf(
        "native index upload: format=%u bytes=%zu gated=%d, no hot allocation, source destroyed, exact GPU readback PASS\n",
        unsigned(format),
        expected.size(),
        gated);
}

void dropWhilePending(GpuDevice& device)
{
    tests::VulkanTransferGate gate(device);
    std::weak_ptr<VulkanRhiNativeResourcePayload> observed;
    std::shared_ptr<const GpuCompletion> completion;
    bool accepted = false, pending = false;
    {
        const std::array<std::uint8_t, 12u> bytes{0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0};
        auto result = device.uploadIndexBuffer({bytes, IndexFormat::Uint32, 3u, false},
            budget,
            core::makeShared<core::CpuMemoryQuota>(budget.maxContentCpuBytes));
        accepted = result && result.value().submission.success;
        if (accepted) {
            completion = result.value().submission.completion();
            pending = !completion->completed();
            observed = vulkanRhiNativePayload(*result.value().buffer);
        }
    }
    const bool retained = !observed.expired();
    gate.release();
    tests::drainTransferFixture(device);
    assert(accepted && pending && retained && completion->completed() && observed.expired());
    std::puts(
        "native index upload: dropped destination/result/command wrappers while pending; native retention and completion retirement PASS");
}

void pendingRangeSource(GpuDevice& device)
{
    tests::VulkanTransferGate gate(device);
    const std::array<std::uint8_t, 12> bytes{0, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0};
    auto uploaded = device.uploadIndexBuffer({bytes, IndexFormat::Uint32, 3u, true},
        budget,
        core::makeShared<core::CpuMemoryQuota>(budget.maxContentCpuBytes));
    const bool accepted = uploaded && uploaded.value().submission.success;
    bool deferred = false;
    core::SharedPtr<GpuBuffer> source;
    if (accepted) {
        source = core::shareUnique(std::move(uploaded).takeValue().buffer);
        const std::array<IndexRangeCopyRange, 1> ranges{{{source, 0u, 3u}}};
        const IndexRangeCopyBudget limits{1u, 1u, 1u, 3u, 12u, 4u, 65536u, 65536u, 65536u};
        const auto count = device.queue().submitCount();
        auto copied = device.copyIndexRanges({ranges, 3u, false},
            limits,
            core::makeShared<core::CpuMemoryQuota>(limits.maxContentCpuBytes),
            core::makeShared<core::CpuMemoryQuota>(limits.maxPreparationCpuBytes));
        deferred = copied && copied.value().state == IndexRangeCopyState::PendingSources
            && !copied.value().buffer && !copied.value().submission
            && device.queue().submitCount() == count;
    }
    gate.release();
    tests::drainTransferFixture(device);
    assert(accepted && deferred && !source->initializedIndexContent()->diagnostic());
    std::puts("native range copy: Pending source produces no allocation/submission candidate PASS");
}

void rangeCopy(GpuDevice& device, bool gated, bool drop)
{
    const IndexRangeCopyBudget limits{1u, 2u, 3u, 16u, 1024u, 8u, 65536u, 65536u, 65536u};
    const std::array<std::uint32_t, 6> a{0, 1, 2, 3, 4, 5};
    const std::array<std::uint32_t, 3> b{6, 7, 8};
    const auto uploadSource = [&](const auto& values) {
        auto r = device.uploadIndexBuffer(
            {{reinterpret_cast<const std::uint8_t*>(values.data()), sizeof(values)},
                IndexFormat::Uint32,
                6u,
                true},
            budget,
            core::makeShared<core::CpuMemoryQuota>(budget.maxContentCpuBytes));
        assert(r && r.value().submission.success);
        return core::shareUnique(std::move(r).takeValue().buffer);
    };
    auto first = uploadSource(a), second = uploadSource(b);
    tests::drainTransferFixture(device);
    auto gate = gated ? core::makeUnique<tests::VulkanTransferGate>(device) : nullptr;
    std::array<IndexRangeCopyRange, 3> ranges{{{first, 3, 3}, {second, 0, 3}, {first, 0, 3}}};
    std::weak_ptr<VulkanRhiNativeResourcePayload> oldSource = vulkanRhiNativePayload(*first);
    auto r = device.copyIndexRanges({ranges, 9u, true},
        limits,
        core::makeShared<core::CpuMemoryQuota>(limits.maxContentCpuBytes),
        core::makeShared<core::CpuMemoryQuota>(limits.maxPreparationCpuBytes));
    const bool accepted = r && r.value().submission && r.value().submission->success;
    const bool pending =
        accepted && r.value().submission->completion()->poll().state == GpuCompletionState::Pending;
    bool analysisClosed = accepted;
    if (gated && accepted) {
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (unsigned i = 0; i < 30; ++i) {
            const auto* id = r.value().buffer->initializedIndexContent()->diagnostic();
            analysisClosed &= id && std::strcmp(id, "RHI-INDEX-CONTENT-UPLOAD-PENDING") == 0;
        }
        analysisClosed &= allocations == core::defaultCpuAllocator().stats().allocationCount;
    }
    if (!accepted)
        std::fprintf(stderr,
            "range copy failed: %s\n",
            r ? r.value().submission->status().diagnosticId() : r.status().diagnosticId());
    auto copied = accepted ? std::move(r).takeValue() : IndexRangeCopy{};
    std::shared_ptr<const GpuCompletion> completion;
    std::weak_ptr<VulkanRhiNativeResourcePayload> oldDestination;
    if (accepted) {
        completion = copied.submission->completion();
        oldDestination = vulkanRhiNativePayload(*copied.buffer);
        if (drop)
            copied.buffer.reset();
    }
    ranges = {};
    first.reset();
    second.reset();
    const bool retained = !oldSource.expired() && !oldDestination.expired();
    if (gate)
        gate->release();
    tests::drainTransferFixture(device);
    assert(accepted && completion->completed() && completion->kind() == GpuCompletionKind::Native);
    if (gated)
        assert(pending && analysisClosed && retained);
    assert(oldSource.expired());
    if (drop)
        assert(oldDestination.expired());
    else {
        constexpr std::array<std::uint32_t, 9> expected{3, 4, 5, 6, 7, 8, 0, 1, 2};
        for (std::size_t i = 0; i < expected.size(); ++i) {
            IndexDrawRange row;
            assert(!copied.buffer->initializedIndexContent()->analyze(
                IndexFormat::Uint32, 0, i, 1, 0, row));
            assert(row.firstVertex == expected[i] && row.vertexCount == 1u);
        }
        tests::verifyTransferFixtureBytes(device,
            *copied.buffer,
            {reinterpret_cast<const std::uint8_t*>(expected.data()), sizeof(expected)});
    }
    std::puts(
        "native range copy: exact ordered GPU indices, Pending observations, source destruction and retirement PASS");
}
} // namespace

int main(int argc, char** argv)
{
    tests::VulkanHeadlessRuntime native;
    if (!native.runtime() || !native.runtime()->valid()
        || !native.runtime()->timelineSemaphoreEnabled())
        return 77;
    auto device = tests::VulkanHeapOwnerFixture::makeDevice(native.runtime());
    tests::RenderDocCaptureScope capture;
    // RenderDoc may synchronize queue submits during capture. Pending/lifetime
    // gates are proven in the ordinary native run, not by this capture mode.
    const bool transferCapture = argc == 2 && std::strcmp(argv[1], "--capture-transfer") == 0;
    const bool rangeCapture = argc == 2 && std::strcmp(argv[1], "--capture-range-copy") == 0;
    assert(argc == 1 || transferCapture || rangeCapture);
    if (!rangeCapture) {
        upload(*device, IndexFormat::Uint16, !transferCapture);
        upload(*device, IndexFormat::Uint32, !transferCapture);
    }
    if (!transferCapture && !rangeCapture)
        dropWhilePending(*device);
    if (!transferCapture) {
        if (!rangeCapture)
            pendingRangeSource(*device);
        rangeCopy(*device, !rangeCapture, false);
        if (!rangeCapture)
            rangeCopy(*device, true, true);
    }
    capture.end();
}
