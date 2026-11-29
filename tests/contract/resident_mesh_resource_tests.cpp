#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/null_hidden_frame_fixture.h"
#include "tests/fixtures/null_submission_outcome.h"
#include "tests/fixtures/resident_mesh_source.h"

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace arp;
using namespace arp::renderer;
static_assert(!std::is_default_constructible_v<ResidentMeshResource>);
static_assert(!std::is_copy_constructible_v<ResidentMeshResource>);
static_assert(std::is_const_v<ResidentMeshResource::Owner::element_type>);

namespace {
void expect(const char* actual, const char* expected)
{
    if (!actual || std::strcmp(actual, expected)) {
        std::fprintf(stderr, "expected %s; got %s\n", expected, actual ? actual : "success");
        std::abort();
    }
}

void ownership()
{
    auto device = rhi::createNullDevice();
    const auto budget = tests::residentMeshBudget();
    auto metadata = core::makeShared<core::CpuMemoryQuota>(budget.maxMetadataBytes);
    auto content = core::makeShared<core::CpuMemoryQuota>(budget.maxIndexContentBytes);
    auto created = [&] {
        auto source = tests::residentMeshSource();
        auto result = ResidentMeshResource::create(*device, source, 19u, budget, metadata, content);
        if (!result)
            std::fprintf(stderr, "resource: %s\n", result.status().diagnosticId());
        assert(result);
        source.vertices.clear();
        source.indices.assign(100u, 255u);
        source.submeshes[0].materialSlot = 99u;
        source.sourceRanges.clear();
        return std::move(result).takeValue();
    }();
    assert(created->readiness() && created->sourceGeneration() == 19u);
    assert(created->vertexUploadCompletion() && created->indexUploadCompletion());
    assert(created->vertexUploadCompletion()->kind() == rhi::GpuCompletionKind::Validator);
    const auto& mesh = created->mesh();
    assert(mesh.vertexCount() == 3u && mesh.indexCount() == 3u && mesh.submeshCount() == 1u);
    assert(mesh.submesh(0u).materialSlot == 7u && mesh.sourceRanges().size() == 1u);
    assert(mesh.sourceRangesVersion() == assets::kMeshSourceRangesVersion);
    assert(mesh.submeshBounds()[0].valid);
    assert(mesh.sourceRanges()[0].bounds.min[0] == -0.75f);
    for (const auto* buffer : {&mesh.vertexBuffer(), &mesh.indexBuffer()}) {
        assert(buffer->desc().memory == rhi::MemoryUsage::GpuOnly);
        assert(buffer->hostWritesSealed() && buffer->gpuTransferWritesSealed()
            && buffer->gpuWritesSealed());
    }
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    rhi::IndexDrawRange range;
    for (unsigned frame = 0u; frame < 30u; ++frame) {
        assert(created->readiness());
        assert(!mesh.indexBuffer().initializedIndexContent()->analyze(
            rhi::IndexFormat::Uint32, 0u, 0u, 3u, 0, range));
        assert(range.firstVertex == 0u && range.vertexCount == 3u);
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(metadata->liveBytes() && content->liveBytes());
    auto frame = created;
    created.reset();
    assert(frame->readiness() && frame->mesh().validForIndexedDraw());
    frame.reset();
    assert(!metadata->liveBytes() && !content->liveBytes());
}

void negatives()
{
    auto device = rhi::createNullDevice();
    auto source = tests::residentMeshSource();
    const auto original = device->queue().submitCount();
    auto b = tests::residentMeshBudget();
    const auto reject = [&](const ResidentMeshBudget& budget, const char* diagnostic) {
        auto result = tests::residentMeshCreate(*device, source, budget);
        assert(!result && device->queue().submitCount() == original);
        expect(result.status().diagnosticId(), diagnostic);
    };
    b.contractVersion = 0u;
    reject(b, "RESIDENT-MESH-VERSION-OR-GENERATION");
    b = tests::residentMeshBudget();
    b.maxStagingBytes = 1u;
    reject(b, "RESIDENT-MESH-PAYLOAD-CAPACITY");
    b = tests::residentMeshBudget();
    b.maxVertices = 2u;
    reject(b, "RESIDENT-MESH-GEOMETRY-CAPACITY");
    b = tests::residentMeshBudget();
    b.maxSourceRanges = 0u;
    reject(b, "RESIDENT-MESH-GEOMETRY-CAPACITY");
    b = tests::residentMeshBudget();
    b.maxCopyCommands = 1u;
    reject(b, "RESIDENT-MESH-COPY-CAPACITY");
    b = tests::residentMeshBudget();
    b.maxMetadataBytes = 1u;
    reject(b, "RESIDENT-MESH-CPU-CAPACITY");
    source.indices[1] = 3u;
    reject(tests::residentMeshBudget(), "RESIDENT-MESH-INDEX");
    source = tests::residentMeshSource();
    source.submeshes[0].firstIndex = UINT32_MAX;
    reject(tests::residentMeshBudget(), "RESIDENT-MESH-SECTION");
    source = tests::residentMeshSource();
    source.sourceRanges[0].bounds.min[0] = 0.f;
    reject(tests::residentMeshBudget(), "MESH-SOURCE-RANGES-BOUNDS-NOT-CONSERVATIVE");

    source = tests::residentMeshSource();
    tests::CapabilityOverrideDevice disabled(*device, [](rhi::DeviceCapabilities& caps) {
        caps.memory.deviceLocal = false;
    });
    auto failed = tests::residentMeshCreate(disabled, source, tests::residentMeshBudget());
    assert(!failed && device->queue().submitCount() == original);
    expect(failed.status().diagnosticId(), "RESIDENT-MESH-EXECUTION-UNAVAILABLE");
    auto previous =
        tests::residentMeshCreate(*device, source, tests::residentMeshBudget()).takeValue();
    const auto identity = previous.get();
    tests::CapabilityOverrideDevice noEncoder(*device, nullptr);
    noEncoder.failCommandEncoderCreation(true);
    failed = tests::residentMeshCreate(noEncoder, source, tests::residentMeshBudget());
    if (failed)
        previous = std::move(failed).takeValue();
    assert(previous.get() == identity && previous->readiness());
}

void encodedCapture()
{
    auto device = rhi::createNullDevice();
    auto source = tests::residentMeshSource();
    auto vertices = tests::residentEncodedVertices(source);
    const auto stream = tests::residentEncodedStream(vertices);
    const auto budget = tests::residentMeshBudget();
    ResidentMeshUploadCpuTimings timings;
    ResidentMeshUploadReceipts receipts;
    const auto create = [&](const ResidentMeshVertexStream& candidate,
                            const ResidentMeshBudget& limits) {
        return ResidentMeshResource::createEncoded(*device,
            source,
            candidate,
            27u,
            limits,
            core::makeShared<core::CpuMemoryQuota>(limits.maxMetadataBytes),
            core::makeShared<core::CpuMemoryQuota>(limits.maxIndexContentBytes),
            &receipts,
            &timings);
    };
    const auto before = device->queue().submitCount();
    const auto reject = [&](const ResidentMeshVertexStream& candidate, const char* diagnostic) {
        auto result = create(candidate, budget);
        assert(!result && device->queue().submitCount() == before);
        expect(result.status().diagnosticId(), diagnostic);
    };
    for (unsigned malformed = 0; malformed < 7u; ++malformed) {
        auto candidate = stream;
        switch (malformed) {
        case 0:
            candidate.contractVersion = 0u;
            break;
        case 1:
            candidate.strideBytes = 0u;
            break;
        case 2:
            candidate.strideBytes = 23u;
            break;
        case 3:
            candidate.positionOffsetBytes = 3u;
            break;
        case 4:
            candidate.positionOffsetBytes = 16u;
            break;
        case 5:
            candidate.positionOffsetBytes = UINT32_MAX - 3u;
            break;
        case 6:
            candidate.strideBytes = 8u;
            break;
        }
        reject(candidate, "RESIDENT-MESH-VERTEX-LAYOUT");
    }
    auto candidate = stream;
    candidate.bytes = {stream.bytes.data(), stream.bytes.size() - 1u};
    reject(candidate, "RESIDENT-MESH-VERTEX-SIZE");
    candidate.bytes = {};
    reject(candidate, "RESIDENT-MESH-VERTEX-SIZE");
    vertices[1].position[0] = 5.f;
    reject(stream, "RESIDENT-MESH-VERTEX-POSITION");
    vertices = tests::residentEncodedVertices(source);
    auto insufficient = budget;
    insufficient.maxStagingBytes = stream.bytes.size(); // indices must fit as well
    auto failed = create(tests::residentEncodedStream(vertices), insufficient);
    assert(!failed && device->queue().submitCount() == before);
    assert(!receipts.vertices && !receipts.indices && !timings.vertices.submitNs
        && !timings.indices.submitNs);
    expect(failed.status().diagnosticId(), "RESIDENT-MESH-PAYLOAD-CAPACITY");
    auto result = create(tests::residentEncodedStream(vertices), budget);
    assert(result);
    auto owner = std::move(result).takeValue();
    assert(device->queue().submitCount() == before + 2u);
    assert(receipts.vertices == owner->vertexUploadCompletion()
        && receipts.indices == owner->indexUploadCompletion());
    assert(timings.vertices.prepareNs + timings.vertices.createBuffersNs + timings.vertices.recordNs
        > 0u);
    assert(timings.indices.prepareNs + timings.indices.createBuffersNs + timings.indices.recordNs
        > 0u);
    vertices.clear();
    source = {};
    assert(owner->readiness() && owner->sourceGeneration() == 27u);
    assert(owner->vertexStrideBytes() == 24u && owner->positionOffsetBytes() == 8u);
    assert(owner->mesh().vertexBuffer().desc().sizeBytes == 72u);
    assert(owner->destinationBytes() == 84u && owner->mesh().submesh(0).materialSlot == 7u);
    const std::uint32_t overwrite = 0u;
    assert(!device->writeBuffer(owner->mesh().vertexBuffer(), &overwrite, sizeof(overwrite)));
}

void exactMetadata()
{
    auto device = rhi::createNullDevice();
    auto source = tests::residentMeshSource();
    auto budget = tests::residentMeshBudget();
    auto quota = core::makeShared<core::CpuMemoryQuota>(budget.maxMetadataBytes);
    std::uint64_t required = 0u;
    {
        auto measured = ResidentMeshResource::create(*device,
            source,
            1u,
            budget,
            quota,
            core::makeShared<core::CpuMemoryQuota>(budget.maxIndexContentBytes));
        assert(measured);
        required = quota->liveBytes();
    }
    assert(!quota->liveBytes());
    for (auto bytes : {required, required - 1u}) {
        budget.maxMetadataBytes = bytes;
        quota = core::makeShared<core::CpuMemoryQuota>(bytes);
        {
            auto result = ResidentMeshResource::create(*device,
                source,
                1u,
                budget,
                quota,
                core::makeShared<core::CpuMemoryQuota>(budget.maxIndexContentBytes));
            assert(bool(result) == (bytes == required));
        }
        assert(!quota->liveBytes());
    }
}

void submissionOutcomes()
{
    const auto source = tests::residentMeshSource();
    const auto budget = tests::residentMeshBudget();
    auto inner = rhi::createNullDevice();
    for (auto failureAt : {1u, 2u})
        for (bool acceptedError : {false, true}) {
            tests::CapabilityOverrideDevice device(*inner, nullptr);
            tests::OutcomeQueue queue;
            if (acceptedError)
                queue.acceptedErrorAt = failureAt;
            else
                queue.rejectAt = failureAt;
            device.overrideQueue(&queue);
            auto metadata = core::makeShared<core::CpuMemoryQuota>(budget.maxMetadataBytes);
            auto content = core::makeShared<core::CpuMemoryQuota>(budget.maxIndexContentBytes);
            ResidentMeshUploadReceipts receipts;
            auto result = ResidentMeshResource::create(
                device, source, 1u, budget, metadata, content, &receipts);
            assert(!result && queue.submitCount() == failureAt);
            assert(bool(receipts.vertices) == (failureAt == 2u || acceptedError));
            assert(bool(receipts.indices) == (failureAt == 2u && acceptedError));
            if (receipts.vertices)
                assert(receipts.vertices == queue.completion);
            expect(result.status().diagnosticId(),
                acceptedError ? "TEST-INDEX-UPLOAD-ACCEPTED-ERROR" : "TEST-INDEX-UPLOAD-REJECTED");
            assert(!metadata->liveBytes() && !content->liveBytes());
        }
    tests::CapabilityOverrideDevice device(*inner, nullptr);
    tests::OutcomeQueue queue;
    queue.secondCompletion = core::makeShared<tests::ObservedCompletion>();
    device.overrideQueue(&queue);
    auto owner = tests::residentMeshCreate(device, source, budget).takeValue();
    assert(owner->vertexUploadCompletion() == queue.completion);
    assert(owner->indexUploadCompletion() == queue.secondCompletion);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    expect(owner->readiness().diagnosticId(), "RESIDENT-MESH-UPLOAD-PENDING");
    assert(owner->completionState() == rhi::GpuCompletionState::Pending);
    queue.completion->state = rhi::GpuCompletionState::Completed;
    expect(owner->readiness().diagnosticId(), "RESIDENT-MESH-UPLOAD-PENDING");
    queue.secondCompletion->state = rhi::GpuCompletionState::Completed;
    assert(owner->readiness());
    assert(owner->completionState() == rhi::GpuCompletionState::Completed);
    queue.completion->state = rhi::GpuCompletionState::Pending;
    expect(owner->readiness().diagnosticId(), "RESIDENT-MESH-UPLOAD-PENDING");
    queue.secondCompletion->state = rhi::GpuCompletionState::Failed;
    expect(owner->readiness().diagnosticId(), "RESIDENT-MESH-UPLOAD-FAILED");
    assert(owner->completionState() == rhi::GpuCompletionState::Failed);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

void combinedSubmission()
{
    const auto source = tests::residentMeshSource();
    auto budget = tests::residentMeshBudget();
    budget.combineUploads = true;
    auto inner = rhi::createNullDevice();
    auto owner = tests::residentMeshCreate(*inner, source, budget).takeValue();
    assert(inner->queue().submitCount() == 1u);
    assert(owner->readiness());
    assert(owner->vertexUploadCompletion() == owner->indexUploadCompletion());
    assert(owner->mesh().vertexBuffer().gpuTransferWritesSealed());

    for (const auto state :
        {rhi::SubmissionDisposition::Rejected, rhi::SubmissionDisposition::Accepted}) {
        tests::CapabilityOverrideDevice device(*inner, nullptr);
        tests::OutcomeQueue queue;
        if (state == rhi::SubmissionDisposition::Accepted)
            queue.acceptedErrorAt = 1u;
        else
            queue.rejectAt = 1u;
        device.overrideQueue(&queue);
        auto metadata = core::makeShared<core::CpuMemoryQuota>(budget.maxMetadataBytes);
        auto content = core::makeShared<core::CpuMemoryQuota>(budget.maxIndexContentBytes);
        ResidentMeshUploadReceipts receipts;
        auto result =
            ResidentMeshResource::create(device, source, 1u, budget, metadata, content, &receipts);
        assert(!result && queue.submitCount() == 1u);
        assert(receipts.vertices == receipts.indices);
        assert(bool(receipts.indices) == (state == rhi::SubmissionDisposition::Accepted));
        if (receipts.indices)
            assert(receipts.indices == queue.completion);
        assert(!metadata->liveBytes() && !content->liveBytes());
    }

    tests::CapabilityOverrideDevice device(*inner, nullptr);
    tests::OutcomeQueue queue;
    device.overrideQueue(&queue);
    owner = tests::residentMeshCreate(device, source, budget).takeValue();
    const auto& content = *owner->mesh().indexBuffer().initializedIndexContent();
    rhi::IndexDrawRange range;
    expect(content.analyze(rhi::IndexFormat::Uint32, 0, 0, 3, 0, range),
        "RHI-INDEX-CONTENT-UPLOAD-PENDING");
    expect(owner->readiness().diagnosticId(), "RESIDENT-MESH-UPLOAD-PENDING");
    queue.completion->state = rhi::GpuCompletionState::Completed;
    assert(owner->readiness());
    assert(!content.analyze(rhi::IndexFormat::Uint32, 0, 0, 3, 0, range));
    assert(range.firstVertex == 0u && range.vertexCount == 3u);
}
} // namespace

int main(int argc, char** argv)
{
    ownership();
    negatives();
    encodedCapture();
    exactMetadata();
    submissionOutcomes();
    combinedSubmission();
    if (argc == 2 && std::strcmp(argv[1], "--null-hidden-frame") == 0) {
        auto device = rhi::createNullDevice();
        const auto owner = tests::residentMeshCreate(
            *device, tests::residentMeshSource(), tests::residentMeshBudget())
                               .takeValue();
        assert(owner->readiness());
        assert(test::NullHiddenFrameFixture::run(*device).success);
    }
    std::puts("resident mesh: immutable owners, copied metadata/content, bounds and budgets PASS");
}
