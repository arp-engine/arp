#include "../fixtures/capability_override_device.h"
#include "../fixtures/resource_identity_contract.h"
#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/command/command_draw_validation.h"
#include "rhi/frontend/command/command_retention_storage.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>

#ifdef NDEBUG
#error Index contract tests require assertions
#endif

namespace {
using namespace arp;
using Span = core::UnsignedElementSpan;
using Contract = rhi::IndexInputConsumptionContract;

Contract temporarySource()
{
    const std::array<std::uint8_t, 6> source{2, 0, 6, 0, 4, 0};
    return {source.data(),
        source.size(),
        rhi::IndexFormat::Uint16,
        Span::ByteOrder::LittleEndian,
        Contract::PrimitiveRestart::Disabled};
}

void expect(const char* actual, const char* expected)
{
    assert(actual && std::strcmp(actual, expected) == 0);
}

void preparedRangesMatchFullScans()
{
    using Mode = rhi::CommandValidationMode;
    // Odd lengths and block boundaries exercise exact partial-block scans.
    for (const auto format : {rhi::IndexFormat::Uint16, rhi::IndexFormat::Uint32}) {
        const auto width = Contract::elementBytes(format);
        core::ByteBuffer source(65u * width, 0u, &core::defaultCpuMemoryResource());
        for (std::size_t i = 0u; i != 65u; ++i) {
            const std::uint32_t value = static_cast<std::uint32_t>((i * 37u + 11u) % 101u);
            for (std::size_t j = 0u; j != width; ++j)
                source[i * width + j] = static_cast<std::uint8_t>(value >> (j * 8u));
        }
        Contract prepared(source.data(),
            source.size(),
            format,
            Span::ByteOrder::LittleEndian,
            Contract::PrimitiveRestart::Disabled);
        assert(!prepared.diagnostic() && prepared.summaryBytes() == 4u * sizeof(Span::Extrema));
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (std::uint64_t offset = 0u; offset != 4u; ++offset)
            for (std::uint64_t first = 0u; first < 65u - offset; ++first)
                for (std::uint64_t count = 1u; count <= 65u - offset - first; ++count)
                    for (const auto base : {-7, 0, 19}) {
                        Contract::DrawRange cached, scanned;
                        const auto* actual = prepared.analyzeBoundDraw(
                            offset * width, first, count, base, 65u, cached, Mode::Runtime);
                        const auto* expected = Contract::analyzeLittleEndianBytes(source.data(),
                            source.size(),
                            format,
                            offset * width,
                            first,
                            count,
                            base,
                            65u,
                            scanned);
                        assert((actual == nullptr) == (expected == nullptr));
                        if (expected)
                            expect(actual, expected);
                        assert(cached.firstIndex == scanned.firstIndex
                            && cached.indexCount == scanned.indexCount
                            && cached.firstVertex == scanned.firstVertex
                            && cached.vertexCount == scanned.vertexCount
                            && cached.baseVertex == scanned.baseVertex);
                        const auto* checked = prepared.analyzeBoundDraw(
                            offset * width, first, count, base, 65u, cached, Mode::Full);
                        assert((checked == nullptr) == (expected == nullptr));
                        if (expected)
                            expect(checked, expected);
                    }
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        Contract::DrawRange out;
        expect(
            prepared.analyzeBoundDraw(0u, 0u, 2u, 0, 1u, out), "RHI-INDEX-INPUT-ANALYSIS-CAPACITY");
        expect(
            prepared.analyzeBoundDraw(1u, 0u, 1u, 0, 65u, out), "RHI-INDEX-INPUT-BINDING-OFFSET");
        expect(prepared.analyzeBoundDraw(0u, UINT64_MAX, UINT64_MAX, 0, 65u, out),
            "CORE-UNSIGNED-SPAN-RANGE-INVALID");
    }
    for (const auto size : {64u, 127u, 128u, 129u, 257u, 4097u}) {
        core::pmr::Vector<std::uint32_t> values(size, &core::defaultCpuMemoryResource());
        for (std::size_t i = 0u; i < values.size(); ++i)
            values[i] = static_cast<std::uint32_t>((i * 631u) % 65537u);
        Contract prepared(values.data(),
            values.size() * sizeof(std::uint32_t),
            rhi::IndexFormat::Uint32,
            Span::ByteOrder::LittleEndian,
            Contract::PrimitiveRestart::Disabled);
        assert(!prepared.diagnostic());
        const auto blocks = (size + 63u) / 64u;
        assert(prepared.summaryBytes() == (blocks > 1u ? 2u * blocks * sizeof(Span::Extrema) : 0u));
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        for (std::size_t first = 0u; first < values.size(); ++first)
            for (const auto length : {1u, 2u, 63u, 64u, 65u, 127u, size}) {
                const auto count = std::min(std::size_t(length), values.size() - first);
                Contract::DrawRange cached, scanned;
                assert(!prepared.analyzeDraw(first, count, 0, cached, Mode::Full));
                assert(!Contract::analyzeLittleEndianBytes(values.data(),
                    values.size() * 4u,
                    rhi::IndexFormat::Uint32,
                    0u,
                    first,
                    count,
                    0,
                    size,
                    scanned));
                assert(cached.firstVertex == scanned.firstVertex
                    && cached.vertexCount == scanned.vertexCount);
            }
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
        auto quota = core::makeShared<core::CpuMemoryQuota>(values.size() * sizeof(std::uint32_t));
        if (blocks > 1u) {
            bool rejected = false;
            try {
                core::CpuMemoryQuotaScope scope(quota);
                Contract insufficient(values.data(),
                    values.size() * 4u,
                    rhi::IndexFormat::Uint32,
                    Span::ByteOrder::LittleEndian,
                    Contract::PrimitiveRestart::Disabled);
            } catch (const std::bad_alloc&) {
                rejected = true;
            }
            assert(rejected && !quota->liveBytes());
        }
    }
    const std::uint16_t single = 9u;
    Contract one(&single,
        sizeof(single),
        rhi::IndexFormat::Uint16,
        Span::ByteOrder::LittleEndian,
        Contract::PrimitiveRestart::Disabled);
    Contract::DrawRange out;
    assert(!one.summaryBytes() && !one.analyzeDraw(0u, 1u, -9, out) && out.vertexCount == 1u);
}

void typedSpans()
{
    // Unaligned source bytes and declared big endian are portable inputs.
    const std::array<std::uint8_t, 7> source{0xff, 0, 2, 0, 6, 0, 4};
    Span input(source.data() + 1, 6u, Span::Width::Uint16, Span::ByteOrder::BigEndian);
    Span::Extrema out;
    assert(!input.diagnostic() && input.size() == 3u);
    assert(!input.extrema(0u, 3u, out) && out.minimum == 2u && out.maximum == 6u);
    assert(!input.extrema(1u, 2u, out) && out.minimum == 4u && out.maximum == 6u);
    expect(input.extrema(1u, 3u, out), "CORE-UNSIGNED-SPAN-RANGE-INVALID");
    assert(!out.minimum && !out.maximum);
    expect(input.extrema(UINT64_MAX, 2u, out), "CORE-UNSIGNED-SPAN-RANGE-INVALID");
    expect(input.extrema(0u, 0u, out), "CORE-UNSIGNED-SPAN-RANGE-INVALID");
    core::ByteBuffer normalized{&core::defaultCpuMemoryResource()};
    assert(!input.copyLittleEndian(normalized));
    const std::array<std::uint8_t, 6> expected{2, 0, 6, 0, 4, 0};
    assert(normalized.size() == expected.size()
        && std::equal(normalized.begin(), normalized.end(), expected.begin()));
    Span roundtrip(
        normalized.data(), normalized.size(), Span::Width::Uint16, Span::ByteOrder::LittleEndian);
    assert(!roundtrip.extrema(0u, 3u, out) && out.minimum == 2u && out.maximum == 6u);
    std::uint32_t element = 0u;
    assert(roundtrip.read(1u, element) && element == 6u);
    assert(!roundtrip.read(3u, element) && !element);
    assert(!roundtrip.read(UINT64_MAX, element) && !element);
    Span invalid(source.data(), source.size(), Span::Width::Uint16, Span::ByteOrder::BigEndian);
    expect(invalid.diagnostic(), "CORE-UNSIGNED-SPAN-BYTES-INVALID");
    const auto saved = normalized;
    expect(invalid.copyLittleEndian(normalized), "CORE-UNSIGNED-SPAN-BYTES-INVALID");
    assert(saved == normalized);
    Span missing(nullptr, 6u, Span::Width::Uint16, Span::ByteOrder::BigEndian);
    expect(missing.diagnostic(), "CORE-UNSIGNED-SPAN-BYTES-INVALID");
    Span empty(source.data(), 0u, Span::Width::Uint16, Span::ByteOrder::BigEndian);
    expect(empty.diagnostic(), "CORE-UNSIGNED-SPAN-BYTES-INVALID");
    Span width(source.data(), 6u, static_cast<Span::Width>(255), Span::ByteOrder::LittleEndian);
    expect(width.diagnostic(), "CORE-UNSIGNED-SPAN-WIDTH-UNKNOWN");
    assert(!width.elementBytes());
    Span endian(source.data(), 6u, Span::Width::Uint16, static_cast<Span::ByteOrder>(255));
    expect(endian.diagnostic(), "CORE-UNSIGNED-SPAN-BYTE-ORDER-UNKNOWN");
    const std::array<std::uint8_t, 8> wide{0, 0, 0, 1, 0xff, 0xff, 0xff, 0xff};
    Span u32(wide.data(), wide.size(), Span::Width::Uint32, Span::ByteOrder::BigEndian);
    assert(!u32.extrema(0u, 2u, out) && out.minimum == 1u && out.maximum == UINT32_MAX);
}

void snapshots()
{
    auto expiredSource = temporarySource();
    Contract::DrawRange observed;
    assert(!expiredSource.analyzeDraw(0u, 3u, 0, observed) && observed.firstVertex == 2u
        && observed.vertexCount == 5u);
    auto quota = core::makeShared<core::CpuMemoryQuota>(65536u);
    std::uint64_t charge = 0;
    {
        core::CpuMemoryQuotaScope scope(quota);
        std::array<std::uint8_t, 10> source{0xff, 0xff, 0, 2, 0, 6, 0, 4, 0xff, 0xff};
        auto* previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        Contract input(source.data(),
            source.size(),
            rhi::IndexFormat::Uint16,
            Span::ByteOrder::BigEndian,
            Contract::PrimitiveRestart::Disabled);
        std::pmr::set_default_resource(previous);
        assert(!input.diagnostic() && input.elementCount() == 5u);
        charge = quota->liveBytes();
        assert(
            charge && core::inspectCpuAllocationCharge(input.bytes().data()).quota == quota.get());
        source.fill(0u);
        Contract::DrawRange range;
        assert(!input.analyzeDraw(1u, 3u, -2, range));
        assert(range.firstIndex == 1u && range.indexCount == 3u && range.firstVertex == 0u
            && range.vertexCount == 5u && range.baseVertex == -2);
        core::pmr::Vector<rhi::VertexBufferLayoutDesc> layouts{&core::defaultCpuMemoryResource()};
        layouts.push_back(
            {3u, 8u, rhi::VertexInputRate::Vertex, {{0u, 0u, rhi::VertexFormat::Float32x2}}});
        rhi::VertexInputConsumptionContract vertex(layouts);
        assert(!vertex.validateRange(3u, 40u, 0u, range.vertexCount, range.firstVertex, 1u, 0u));
        expect(vertex.validateRange(3u, 39u, 0u, range.vertexCount, range.firstVertex, 1u, 0u),
            "RHI-VERTEX-INPUT-FETCH-RANGE");
        assert(!input.analyzeDraw(2u, 1u, 7, range) && range.firstVertex == 13u
            && range.vertexCount == 1u);
        expect(input.analyzeDraw(1u, 3u, -3, range), "RHI-INDEX-INPUT-BASE-VERTEX-NEGATIVE");
        assert(!range.indexCount && !range.vertexCount);
        expect(input.analyzeDraw(4u, 2u, 0, range), "CORE-UNSIGNED-SPAN-RANGE-INVALID");
        expect(input.analyzeDraw(UINT64_MAX, UINT64_MAX, 0, range),
            "CORE-UNSIGNED-SPAN-RANGE-INVALID");
        // Restart is disabled: its usual sentinel remains an ordinary index.
        assert(!input.analyzeDraw(0u, 5u, 0, range) && range.firstVertex == 2u
            && range.vertexCount == 65534u);
        const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
        core::CpuMemoryQuotaLease pressure(quota, quota->limitBytes() - quota->liveBytes());
        previous = std::pmr::set_default_resource(std::pmr::null_memory_resource());
        for (unsigned i = 0; i < 1000u; ++i)
            assert(!input.analyzeDraw(1u, 3u, -2, range) && range.vertexCount == 5u);
        std::pmr::set_default_resource(previous);
        assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    }
    assert(!quota->liveBytes());
    const std::array<std::uint8_t, 10> source{0xff, 0xff, 0, 2, 0, 6, 0, 4, 0xff, 0xff};
    auto smaller = core::makeShared<core::CpuMemoryQuota>(charge - 1u);
    bool rejected = false;
    try {
        core::CpuMemoryQuotaScope scope(smaller);
        Contract input(source.data(),
            source.size(),
            rhi::IndexFormat::Uint16,
            Span::ByteOrder::BigEndian,
            Contract::PrimitiveRestart::Disabled);
    } catch (const std::bad_alloc&) {
        rejected = true;
    }
    assert(rejected && !smaller->liveBytes());
    Contract unknown(source.data(),
        source.size(),
        static_cast<rhi::IndexFormat>(255),
        Span::ByteOrder::BigEndian,
        Contract::PrimitiveRestart::Disabled);
    expect(unknown.diagnostic(), "RHI-INDEX-INPUT-FORMAT-UNKNOWN");
    assert(unknown.bytes().empty());
    for (auto restart :
        {Contract::PrimitiveRestart::Enabled, static_cast<Contract::PrimitiveRestart>(255)}) {
        Contract input(source.data(),
            source.size(),
            rhi::IndexFormat::Uint16,
            Span::ByteOrder::BigEndian,
            restart);
        expect(input.diagnostic(), "RHI-INDEX-INPUT-RESTART-UNSUPPORTED");
        assert(input.bytes().empty());
    }
    const std::array<std::uint8_t, 8> wide{0, 0, 0, 1, 0xff, 0xff, 0xff, 0xff};
    Contract input(wide.data(),
        wide.size(),
        rhi::IndexFormat::Uint32,
        Span::ByteOrder::BigEndian,
        Contract::PrimitiveRestart::Disabled);
    Contract::DrawRange range;
    assert(!input.analyzeDraw(1u, 1u, INT32_MAX, range)
        && range.firstVertex == std::uint64_t{UINT32_MAX} + INT32_MAX && range.vertexCount == 1u);
    assert(!input.analyzeDraw(1u, 1u, INT32_MIN, range) && range.firstVertex == INT32_MAX);
    assert(!input.analyzeDraw(0u, 2u, INT32_MAX, range) && range.vertexCount == UINT32_MAX);
    expect(input.analyzeDraw(0u, 2u, INT32_MIN, range), "RHI-INDEX-INPUT-BASE-VERTEX-NEGATIVE");
    auto moved = std::move(input);
    assert(!moved.analyzeDraw(1u, 1u, 0, range) && range.firstVertex == UINT32_MAX);
}

void borrowedInitializedBytes()
{
    const std::array<std::uint8_t, 16u> source{3, 0, 1, 0, 4, 0, 2, 0, 0, 0, 7, 0, 6, 0, 5, 0};
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    Contract::DrawRange out;
    assert(!Contract::analyzeLittleEndianBytes(
               source.data(), source.size(), rhi::IndexFormat::Uint16, 2u, 0u, 3u, -1, 3u, out)
        && out.firstVertex == 0u && out.vertexCount == 4u && out.firstIndex == 0u
        && out.indexCount == 3u);
    assert(!Contract::analyzeLittleEndianBytes(
               source.data(), source.size(), rhi::IndexFormat::Uint16, 14u, 0u, 1u, -5, 1u, out)
        && out.firstVertex == 0u && out.vertexCount == 1u);
    expect(Contract::analyzeLittleEndianBytes(
               source.data(), source.size(), rhi::IndexFormat::Uint16, 1u, 0u, 1u, 0, 8u, out),
        "RHI-INDEX-INPUT-BINDING-OFFSET");
    expect(
        Contract::analyzeLittleEndianBytes(
            source.data(), source.size(), rhi::IndexFormat::Uint16, UINT64_MAX, 0u, 1u, 0, 8u, out),
        "RHI-INDEX-INPUT-BINDING-OFFSET");
    expect(Contract::analyzeLittleEndianBytes(
               source.data(), source.size(), rhi::IndexFormat::Uint16, 14u, 0u, 2u, 0, 8u, out),
        "CORE-UNSIGNED-SPAN-RANGE-INVALID");
    expect(Contract::analyzeLittleEndianBytes(
               source.data(), source.size(), rhi::IndexFormat::Uint16, 0u, 0u, 4u, 0, 3u, out),
        "RHI-INDEX-INPUT-ANALYSIS-CAPACITY");
    expect(Contract::analyzeLittleEndianBytes(
               source.data(), source.size(), rhi::IndexFormat::Uint16, 0u, 0u, 1u, -4, 8u, out),
        "RHI-INDEX-INPUT-BASE-VERTEX-NEGATIVE");
    expect(Contract::analyzeLittleEndianBytes(
               nullptr, source.size(), rhi::IndexFormat::Uint16, 0u, 0u, 1u, 0, 8u, out),
        "CORE-UNSIGNED-SPAN-BYTES-INVALID");
    assert(!out.indexCount && !out.vertexCount
        && core::defaultCpuAllocator().stats().allocationCount == allocations);

    // A legal signed base can place the referenced vertex above UINT32_MAX.
    // Consumption must keep the analyzer's 64-bit range through stream checks.
    const std::array<std::uint8_t, 8u> large{
        0xffu, 0xffu, 0xffu, 0xffu, 0xfdu, 0xffu, 0xffu, 0xffu};
    assert(!Contract::analyzeLittleEndianBytes(
        large.data(), large.size(), rhi::IndexFormat::Uint32, 0u, 0u, 2u, INT32_MAX, 2u, out));
    const auto maximum = std::uint64_t{UINT32_MAX} + INT32_MAX;
    assert(out.firstVertex == maximum - 2u && out.vertexCount == 3u);
    const rhi::VertexInputStreamInspection stream{0u, 4u, rhi::VertexInputRate::Vertex, 0u, 1u, 4u};
    const auto exactBytes = (maximum + 1u) * stream.strideBytes;
    assert(!rhi::VertexInputValidation::validateStreamRange(
        stream, exactBytes, 0u, out.vertexCount, out.firstVertex, 1u, 0u));
    expect(rhi::VertexInputValidation::validateStreamRange(
               stream, exactBytes - 1u, 0u, out.vertexCount, out.firstVertex, 1u, 0u),
        "RHI-VERTEX-INPUT-FETCH-RANGE");
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
}

core::UniquePtr<rhi::GpuBuffer> ordinaryIndexBuffer(rhi::GpuDevice& device)
{
    rhi::BufferDesc desc;
    desc.sizeBytes = 8u;
    desc.usage = rhi::ResourceUsage::IndexBuffer | rhi::ResourceUsage::CopyDst;
    desc.memory = rhi::MemoryUsage::CpuToGpu;
    desc.initialState = rhi::ResourceState::ShaderRead;
    auto result = device.createBuffer(desc);
    assert(result);
    return std::move(result).takeValue();
}

core::UniquePtr<rhi::common::CommandRetentionStorage> retention(std::uint32_t owners)
{
    rhi::CommandRetentionBudget budget;
    budget.optIn = true;
    budget.maxResourceOwners = owners;
    budget.maxCpuMetadataBytes = 65536u;
    const char* diagnostic = nullptr;
    auto result = rhi::common::CommandRetentionStorage::prepare(
        budget, core::makeShared<core::CpuMemoryQuota>(budget.maxCpuMetadataBytes), diagnostic);
    assert(result && !diagnostic);
    return result;
}

void ordinaryInitializationAndVersions()
{
    // Genuine ordinary Null objects, without any Original/Prototype registry.
    // These assertions prove CPU intent/ownership only, never native output.
    auto device = rhi::createNullDevice();
    auto foreign = rhi::createNullDevice();
    auto buffer = ordinaryIndexBuffer(*device);
    std::array<std::uint8_t, 8u> bytes{2, 0, 6, 0, 4, 0, 1, 0};
    assert(!buffer->initializedIndexContent());
    assert(device->writeIndexBuffer(
        *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 3u));
    assert(buffer->gpuWritesSealed() && buffer->gpuTransferWritesSealed()
        && !buffer->hostWritesSealed());
    const auto saved = *buffer->initializedIndexContent();
    auto copiedFromRvalue = std::move(saved);
    assert(!saved.diagnostic() && !copiedFromRvalue.diagnostic());
    bytes.fill(0u);
    Contract::DrawRange out;
    assert(!saved.analyze(rhi::IndexFormat::Uint16, 0u, 0u, 3u, -2, out) && out.firstVertex == 0u
        && out.vertexCount == 5u);
    assert(!saved.analyze(rhi::IndexFormat::Uint16, 2u, 0u, 2u, 1, out) && out.firstVertex == 5u
        && out.vertexCount == 3u);
    expect(saved.analyze(rhi::IndexFormat::Uint32, 0u, 0u, 1u, 0, out), "RHI-INDEX-CONTENT-FORMAT");
    assert(!out.indexCount && !out.vertexCount);
    expect(saved.analyze(rhi::IndexFormat::Uint16, 0u, 0u, 4u, 0, out),
        "RHI-INDEX-INPUT-ANALYSIS-CAPACITY");
    assert(!out.indexCount && !out.vertexCount);
    auto rejected = device->writeBuffer(*buffer, bytes.data(), bytes.size(), 1u);
    expect(rejected.diagnosticId(), "RHI-INDEX-CONTENT-WRITE-RANGE");
    assert(!saved.diagnostic());
    rejected = foreign->writeIndexBuffer(
        *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 3u);
    expect(rejected.diagnosticId(), "RHI-INDEX-CONTENT-DEVICE-MISMATCH");
    rejected = foreign->writeBuffer(*buffer, bytes.data(), 2u);
    expect(rejected.diagnosticId(), "RHI-INDEX-CONTENT-DEVICE-MISMATCH");
    assert(!saved.diagnostic());
    auto quota = core::makeShared<core::CpuMemoryQuota>(1u);
    tests::BufferIdentityImpostor forged(*buffer);
    rejected =
        device->writeIndexBuffer(forged, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 3u);
    expect(rejected.diagnosticId(), "RHI-INDEX-CONTENT-DEVICE-MISMATCH");
    assert(!saved.diagnostic());
    {
        core::CpuMemoryQuotaScope exhausted(quota);
        rejected = device->writeIndexBuffer(
            *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 3u);
    }
    expect(rejected.diagnosticId(), "RHI-INDEX-CONTENT-CPU-ALLOCATION");
    assert(!quota->liveBytes() && !saved.diagnostic());
    assert(device->writeBuffer(*buffer, bytes.data(), 2u, 2u));
    expect(saved.diagnostic(), "RHI-INDEX-CONTENT-STALE");
    out.indexCount = out.vertexCount = 1u;
    expect(saved.analyze(rhi::IndexFormat::Uint16, 0u, 0u, 1u, 0, out), "RHI-INDEX-CONTENT-STALE");
    assert(!out.indexCount && !out.vertexCount);
    assert(device->writeIndexBuffer(
        *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 3u));
    const auto fresh = *buffer->initializedIndexContent();
    assert(!fresh.analyze(rhi::IndexFormat::Uint16, 0u, 0u, 3u, 0, out) && out.firstVertex == 0u
        && out.vertexCount == 1u);
    expect(saved.diagnostic(), "RHI-INDEX-CONTENT-STALE");
    buffer->sealHostWrites();
    rejected =
        device->writeIndexBuffer(*buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 3u);
    expect(rejected.diagnosticId(), "RHI-BUFFER-HOST-WRITES-SEALED");
    assert(!fresh.diagnostic());
}

void recordedVersionsAndReadPins()
{
    auto device = rhi::createNullDevice();
    auto buffer = ordinaryIndexBuffer(*device);
    const std::array<std::uint8_t, 8u> bytes{2, 0, 6, 0, 4, 0, 1, 0};
    assert(device->writeIndexBuffer(
        *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));
    const auto saved = *buffer->initializedIndexContent();
    auto first = retention(1u), second = retention(1u);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    for (int i = 0; i != 1000; ++i) {
        assert(!first->retainIndexContent(saved));
        assert(!second->retainIndexContent(saved));
    }
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(first->sealForSubmission() && second->sealForSubmission());
    assert(!first->prepareIndexContentSubmission() && first->markSubmitted());
    assert(second->markSubmitted());
    auto blocked = device->writeBuffer(*buffer, bytes.data(), 2u);
    expect(blocked.diagnosticId(), "RHI-SUBMISSION-READ-PINNED");
    assert(!saved.diagnostic());
    // Accepted storage cannot be rolled back or retired without completion.
    first->cancelIndexContentSubmission();
    assert(!first->abandonUnsubmitted() && !first->retireAfterCompletion(false));
    assert(first->retireAfterCompletion(true));
    blocked = device->writeBuffer(*buffer, bytes.data(), 2u);
    expect(blocked.diagnosticId(), "RHI-SUBMISSION-READ-PINNED");
    assert(second->retireAfterCompletion(true));
    assert(!second->retireAfterCompletion(true));
    assert(device->writeBuffer(*buffer, bytes.data(), 2u));
    expect(saved.diagnostic(), "RHI-INDEX-CONTENT-STALE");

    // A stale later entry must roll back read pins already acquired for earlier
    // entries. This simulates CPU custody; it is not a native submit receipt.
    auto other = ordinaryIndexBuffer(*device);
    assert(device->writeIndexBuffer(
        *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));
    assert(
        device->writeIndexBuffer(*other, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));
    auto partial = retention(2u);
    assert(!partial->retainIndexContent(*buffer->initializedIndexContent()));
    assert(!partial->retainIndexContent(*other->initializedIndexContent()));
    assert(device->writeBuffer(*other, bytes.data(), 2u));
    assert(partial->sealForSubmission());
    expect(partial->prepareIndexContentSubmission(), "RHI-INDEX-CONTENT-STALE");
    assert(!partial->markSubmitted());
    assert(device->writeBuffer(*buffer, bytes.data(), 2u));
    assert(partial->abandonUnsubmitted());

    assert(device->writeIndexBuffer(
        *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));
    assert(
        device->writeIndexBuffer(*other, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));
    auto capacity = retention(1u);
    assert(!capacity->retainIndexContent(*buffer->initializedIndexContent()));
    expect(capacity->retainIndexContent(*other->initializedIndexContent()),
        "RHI-COMMAND-RETENTION-OWNER-CAPACITY");
    assert(capacity->sealForSubmission());
    assert(!capacity->prepareIndexContentSubmission());
    capacity->cancelIndexContentSubmission();
    assert(device->writeBuffer(*buffer, bytes.data(), 2u));
    expect(capacity->prepareIndexContentSubmission(), "RHI-INDEX-CONTENT-STALE");
    assert(capacity->abandonUnsubmitted());
}

void ordinaryObservationReservation()
{
    // Reservation is CPU metadata, not general CommandRetention or native work.
    auto device = rhi::createNullDevice();
    rhi::CommandEncoderDesc desc;
    const char* id = nullptr;
    auto absent = rhi::common::CommandRetentionStorage::prepareIndexContents(desc, id);
    assert(!absent && !id);
    const auto allocations = core::defaultCpuAllocator().stats().allocationCount;
    assert(rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(0u) == 0u);
    const auto one = rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(1u);
    const auto two = rhi::CommandEncoderDesc::indexContentMetadataBytesRequired(2u);
    assert(one && two > one);
    assert(core::defaultCpuAllocator().stats().allocationCount == allocations);
    desc.maxIndexContentObservations = 2u;
    auto invalid = rhi::common::CommandRetentionStorage::prepareIndexContents(desc, id);
    expect(id, "RHI-INDEX-CONTENT-RETENTION-BUDGET");
    assert(!invalid && !device->createCommandEncoder(desc));
    desc.maxIndexContentMetadataBytes = two;
    auto storage = rhi::common::CommandRetentionStorage::prepareIndexContents(desc, id);
    assert(storage && !id && storage->indexContentOnly());
    assert(storage->budget().maxResourceOwners == 2u
        && storage->quota()->limitBytes() == desc.maxIndexContentMetadataBytes);
    assert(storage->quotaLiveBytes() == two);
    const std::shared_ptr<const void> owner = core::makeShared<int>(7);
    expect(storage->preflightResources(&owner, 1u), "RHI-COMMAND-RETENTION-OWNER-CAPACITY");
    auto encoder = device->createCommandEncoder(desc);
    assert(encoder);
    assert(device->capabilities().commandRetention.contractVersion == 0u);
    desc.maxIndexContentMetadataBytes = two - 1u;
    invalid = rhi::common::CommandRetentionStorage::prepareIndexContents(desc, id);
    expect(id, "RHI-COMMAND-RETENTION-PREPARATION-ALLOCATION-FAILED");
    assert(!invalid);
    desc.maxIndexContentMetadataBytes = 1u;
    invalid = rhi::common::CommandRetentionStorage::prepareIndexContents(desc, id);
    expect(id, "RHI-COMMAND-RETENTION-PREPARATION-ALLOCATION-FAILED");
    assert(!invalid && !device->createCommandEncoder(desc));
    desc.maxIndexContentObservations = 0u;
    invalid = rhi::common::CommandRetentionStorage::prepareIndexContents(desc, id);
    expect(id, "RHI-INDEX-CONTENT-RETENTION-BUDGET");
    assert(!invalid);
    desc.maxIndexContentObservations = 2u;
    desc.maxIndexContentMetadataBytes = two;
    desc.retentionBudget.emplace();
    invalid = rhi::common::CommandRetentionStorage::prepareIndexContents(desc, id);
    expect(id, "RHI-INDEX-CONTENT-RETENTION-PROFILE");
    assert(!invalid);
    desc.retentionBudget.reset();
    desc.prototypeBatch.emplace();
    invalid = rhi::common::CommandRetentionStorage::prepareIndexContents(desc, id);
    expect(id, "RHI-INDEX-CONTENT-RETENTION-PROFILE");
    assert(!invalid);
}

void executorFailureInvalidatesContent()
{
    auto inner = rhi::createNullDevice();
    tests::CapabilityOverrideDevice device(*inner, nullptr);
    rhi::BufferDesc desc;
    desc.label = "IndexWriteFailure";
    desc.sizeBytes = 8u;
    desc.usage = rhi::ResourceUsage::IndexBuffer | rhi::ResourceUsage::CopyDst;
    desc.memory = rhi::MemoryUsage::CpuToGpu;
    desc.initialState = rhi::ResourceState::ShaderRead;
    auto buffer = device.createBuffer(desc).takeValue();
    const std::array<std::uint8_t, 8u> bytes{2, 0, 6, 0, 4, 0, 1, 0};
    for (bool afterWrite : {false, true}) {
        device.failBufferWrites({});
        assert(device.writeIndexBuffer(
            *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));
        const auto saved = *buffer->initializedIndexContent();
        device.failBufferWrites(desc.label, afterWrite);
        const auto rejected = device.writeIndexBuffer(
            *buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u);
        expect(rejected.diagnosticId(),
            afterWrite ? "TEST-BUFFER-UPLOAD-FAILED-AFTER-WRITE" : "TEST-BUFFER-UPLOAD-FAILED");
        expect(saved.diagnostic(), "RHI-INDEX-CONTENT-STALE");
    }
    // A failed native-reachable attempt must release its writer reservation.
    device.failBufferWrites({});
    assert(
        device.writeIndexBuffer(*buffer, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));

    class WriteFault final : public tests::CapabilityOverrideDevice {
    public:
        explicit WriteFault(rhi::GpuDevice& inner) : CapabilityOverrideDevice(inner, nullptr) {}
        enum class Mode { None, AllocationFailure, Reentry, Loss } mode = Mode::None;
        bool lost = false;

    private:
        bool backendDeviceLost() const noexcept override { return lost; }

        rhi::Status executeBufferWrite(rhi::GpuBuffer& target,
            const void* data,
            std::uint64_t size,
            std::uint64_t offset) override
        {
            // CPU failure injection at the executor boundary; no native claim.
            switch (mode) {
            case Mode::AllocationFailure:
                throw std::bad_alloc{};
            case Mode::Reentry: {
                const auto nested = writeBuffer(target, data, size, offset);
                expect(nested.diagnosticId(), "RHI-INDEX-CONTENT-WRITE-IN-PROGRESS");
                break;
            }
            case Mode::Loss:
                lost = true;
                break;
            case Mode::None:
                break;
            }
            return rhi::Status::success();
        }
    } fault(*inner);

    auto candidate = fault.createBuffer(desc).takeValue();
    assert(fault.writeIndexBuffer(
        *candidate, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));
    const auto saved = *candidate->initializedIndexContent();
    fault.mode = WriteFault::Mode::AllocationFailure;
    const auto rejected = fault.writeIndexBuffer(
        *candidate, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u);
    expect(rejected.diagnosticId(), "RHI-BUFFER-WRITE-CPU-ALLOCATION");
    expect(saved.diagnostic(), "RHI-INDEX-CONTENT-STALE");
    fault.mode = WriteFault::Mode::Reentry;
    assert(fault.writeIndexBuffer(
        *candidate, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u));
    const auto beforeLoss = *candidate->initializedIndexContent();
    fault.mode = WriteFault::Mode::Loss;
    const auto lost = fault.writeIndexBuffer(
        *candidate, bytes.data(), bytes.size(), rhi::IndexFormat::Uint16, 4u);
    expect(lost.diagnosticId(), "RHI-DEVICE-LOST");
    expect(beforeLoss.diagnostic(), "RHI-INDEX-CONTENT-STALE");
    assert(!fault.availability().active());
}
} // namespace

int main()
{
    preparedRangesMatchFullScans();
    typedSpans();
    snapshots();
    borrowedInitializedBytes();
    ordinaryInitializationAndVersions();
    recordedVersionsAndReadPins();
    ordinaryObservationReservation();
    executorFailureInvalidatesContent();
    std::puts(
        "IndexInputConsumption: exact owned normalized indices, selected span/signed baseVertex, sentinel/bounds/quota/allocator contracts PASS; no native authority");
}
