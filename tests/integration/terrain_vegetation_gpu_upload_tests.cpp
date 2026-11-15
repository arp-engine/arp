#include "rhi/backends/null/null_backend.h"
#include "rhi/frontend/memory/memory_shutdown_drain.h"
#include "tests/fixtures/capability_override_device.h"
#include "tests/fixtures/terrain_vegetation_delayed_queue.h"
#include "tests/fixtures/terrain_vegetation_gpu_upload.h"

#include <chrono>
#include <cstdio>

namespace {
using namespace arp;
using Upload = renderer::TerrainVegetationGpuUpload;

void admissionContracts(rhi::GpuDevice& device)
{
    assert(device.capabilities().explicitFeatures.ordinaryResourceOwnerReservation);
    auto caps = device.capabilities();
    assert(!Upload::plan(caps).executable);
    auto d = Upload::plan(caps, true);
    assert(d.executable && d.validatorOnly && d.mode == rhi::CapabilityMode::Equivalent);
    for (auto backend : {rhi::Backend::Vulkan, rhi::Backend::Metal, rhi::Backend::WebGPU}) {
        caps.backend = backend;
        caps.computeResources.mode = rhi::CapabilityMode::Native;
        d = Upload::plan(caps);
        assert(d.executable && !d.validatorOnly && d.mode == rhi::CapabilityMode::Native);
        const auto refuses = [&](auto mutate) {
            auto missing = caps;
            mutate(missing);
            const auto denied = Upload::plan(missing);
            assert(!denied.executable && denied.mode == rhi::CapabilityMode::Degraded);
        };
        refuses([](auto& c) {
            c.memory.deviceLocal = false;
        });
        refuses([](auto& c) {
            c.memory.hostVisible = false;
        });
        refuses([](auto& c) {
            c.explicitFeatures.explicitBarriers = false;
        });
        refuses([](auto& c) {
            c.features.storageBufferBinding = false;
        });
        refuses([](auto& c) {
            c.core.graphics = false;
        });
        refuses([](auto& c) {
            c.core.compute = false;
        });
        refuses([](auto& c) {
            c.features.computeDispatch = false;
        });
        refuses([](auto& c) {
            c.computeResources.mode = rhi::CapabilityMode::DiagnosticFailure;
        });
        refuses([](auto& c) {
            c.computeResources.maxStorageBufferBindingSizeBytes = 0u;
        });
        refuses([](auto& c) {
            c.computeResources.maxStorageBufferBindingsPerStage = 0u;
        });
        // NativeSync includes semaphore ordering; standalone completion does not.
        auto standalone = caps;
        standalone.features.nativeSync = false;
        assert(Upload::plan(standalone).executable);
    }
    caps.backend = rhi::Backend::WebGL;
    assert(!Upload::plan(caps).executable);
    caps.backend = static_cast<rhi::Backend>(255);
    assert(!Upload::plan(caps).executable);
}

void preparationContracts(rhi::GpuDevice& device)
{
    auto desc = tests::terrainVegetationUploadDescFixture();
    auto source = tests::terrainVegetationDrawFixture();
    Upload ticket;
    tests::CapabilityOverrideDevice proxy(device, nullptr);
    assert(!ticket.prepare(proxy, source, desc).success && proxy.bufferCreateAttempts() == 0u);
    desc.validatorOptIn = true;
    tests::CapabilityOverrideDevice denied(device, [](auto& caps) {
        caps.memory.hostVisible = false;
    });
    assert(!ticket.prepare(denied, source, desc).success && denied.bufferCreateAttempts() == 0u);
    tests::CapabilityOverrideDevice shortRange(device, [](auto& caps) {
        caps.computeResources.maxStorageBufferBindingSizeBytes = 64u;
    });
    assert(ticket.prepare(shortRange, source, desc).diagnostics == "VEGETATION-GPU-BUFFER-RANGE");
    assert(shortRange.bufferCreateAttempts() == 0u);
    const auto refuses = [&](auto mutate) {
        auto shortBudget = desc;
        mutate(shortBudget);
        const auto attempts = proxy.bufferCreateAttempts();
        assert(!ticket.prepare(proxy, source, shortBudget).success);
        assert(proxy.bufferCreateAttempts() == attempts);
        assert(ticket.state() == Upload::State::Empty && !ticket.snapshot());
        assert(!desc.liveGenerations->used() && !desc.liveInstances->used());
    };
    refuses([](auto& d) {
        d.contractVersion = 2u;
    });
    refuses([](auto& d) {
        d.maxTiles = 2u;
    });
    refuses([](auto& d) {
        d.maxInstances = 3u;
    });
    refuses([](auto& d) {
        d.maxPrototypes = 2u;
    });
    refuses([](auto& d) {
        d.maxCopyCommands = 3u;
    });
    refuses([](auto& d) {
        d.maxCopyBytes = 63u;
    });
    refuses([](auto& d) {
        d.maxCpuBytes = 1u;
    });
    refuses([](auto& d) {
        d.liveInstances.reset();
    });
    refuses([](auto& d) {
        d.liveGenerations = core::makeShared<core::AtomicCapacityBudget>(0u);
    });
    refuses([](auto& d) {
        d.liveInstances = core::makeShared<core::AtomicCapacityBudget>(3u);
    });
    auto forged = core::makeShared<renderer::TerrainVegetationDrawSnapshot>(*source);
    forged->tiles[0].prototypes[0].instances[0].positionScale[0] += 100.0f;
    assert(ticket.prepare(proxy, forged, desc).diagnostics == "VEGETATION-GPU-RECORDS-MISMATCH");
    assert(ticket.prepare(proxy, source, desc).success);
    assert(!ticket.poll() && !ticket.snapshot());
    assert(!ticket.prepare(proxy, source, desc).success);
    assert(desc.liveGenerations->used() == 1u && desc.liveInstances->used() == 4u);
    assert(ticket.cancel());
    assert(!desc.liveGenerations->used() && !desc.liveInstances->used());

    assert(ticket.prepare(proxy, source, desc).success && ticket.submit().success);
    const auto beforeCompletedPoll = core::defaultCpuAllocator().stats();
    assert(ticket.poll() && ticket.decision().validatorOnly);
    const auto afterCompletedPoll = core::defaultCpuAllocator().stats();
    assert(beforeCompletedPoll.allocationCount == afterCompletedPoll.allocationCount);
    auto reader = ticket.snapshot();
    tests::checkTerrainVegetationGpuSnapshot(*reader, source);
    assert(reader->validatorOnly());
    const auto& identity = *reader->source()->source;
    assert(identity.terrainResourceId == tests::vegetationDrawTerrainId);
    assert(identity.catalogResourceId == tests::vegetationDrawCatalogId);
    assert(identity.terrainResourceGeneration == 11u && identity.catalogResourceGeneration == 17u);
    assert(identity.terrainGeneration == 23u && identity.translation.x == 100.0f);
    assert(ticket.cancel() && desc.liveGenerations->used() == 1u);
    Upload second, third;
    assert(second.prepare(proxy, source, desc).success);
    assert(!third.prepare(proxy, source, desc).success);
    assert(second.cancel() && desc.liveInstances->used() == 4u);
    std::weak_ptr<const renderer::TerrainVegetationDrawSnapshot> retained = source;
    forged.reset();
    source.reset();
    assert(!retained.expired());
    reader.reset();
    assert(retained.expired() && !desc.liveGenerations->used() && !desc.liveInstances->used());

    auto emptySource = tests::terrainVegetationDrawSourceFixture();
    for (auto& tile : emptySource->tiles)
        tile.instances.clear();
    emptySource->instanceCount = 0u;
    renderer::TerrainVegetationDrawPreparation preparation;
    assert(preparation.prepare(emptySource, {3u, 4u}).success);
    const auto attempts = proxy.bufferCreateAttempts();
    assert(ticket.prepare(proxy, preparation.snapshot(), desc).success && ticket.poll());
    assert(proxy.bufferCreateAttempts() == attempts && !ticket.submit().success);
    assert(ticket.cancel() && !desc.liveInstances->used());
}

void preparationFailureRecovery(rhi::GpuDevice& inner)
{
    Upload::Result retained;
    {
        tests::CapabilityOverrideDevice device(inner, nullptr);
        auto desc = tests::terrainVegetationUploadDescFixture();
        desc.validatorOptIn = true;
        const auto source = tests::terrainVegetationDrawFixture();
        Upload ticket;
        for (const auto* label :
            {"TerrainVegetation.WorldInstances", "TerrainVegetation.WorldUpload"}) {
            const auto before = inner.memoryStats();
            const auto attempts = device.bufferCreateAttempts();
            device.failObjectCreation(label);
            const auto refused = ticket.prepare(device, source, desc);
            assert(!refused.success && refused.diagnostics == "VEGETATION-GPU-BUFFER-CREATE");
            assert(refused.cause.diagnosticIdView() == "TEST-OBJECT-CREATE-FAILED");
            assert(device.objectCreationsAfterFailure() == 0u);
            assert(device.bufferCreateAttempts() - attempts
                == (std::string_view(label) == "TerrainVegetation.WorldInstances" ? 1u : 2u));
            assert(ticket.state() == Upload::State::Empty && !ticket.snapshot());
            assert(!desc.liveGenerations->used() && !desc.liveInstances->used());
            assert(inner.memoryStats().allocatedBytes == before.allocatedBytes
                && inner.memoryStats().liveResourceCount == before.liveResourceCount);
            device.failObjectCreation({});
            assert(ticket.prepare(device, source, desc).success && ticket.cancel());
        }
        for (const auto afterWrite : {false, true}) {
            const auto before = inner.memoryStats();
            const auto attempts = device.bufferCreateAttempts();
            device.failBufferWrites("TerrainVegetation.WorldUpload", afterWrite);
            const auto refused = ticket.prepare(device, source, desc);
            const auto expected =
                afterWrite ? "TEST-BUFFER-UPLOAD-FAILED-AFTER-WRITE" : "TEST-BUFFER-UPLOAD-FAILED";
            assert(!refused.success && refused.diagnostics == expected);
            assert(refused.cause.diagnosticIdView() == expected);
            assert(device.bufferCreateAttempts() - attempts == 2u);
            assert(ticket.state() == Upload::State::Empty && !ticket.snapshot());
            assert(!desc.liveGenerations->used() && !desc.liveInstances->used());
            assert(inner.memoryStats().allocatedBytes == before.allocatedBytes
                && inner.memoryStats().liveResourceCount == before.liveResourceCount);
            device.failBufferWrites({});
            assert(ticket.prepare(device, source, desc).success && ticket.cancel());
        }
        const auto before = inner.memoryStats();
        device.failCommandEncoderCreation(true);
        retained = ticket.prepare(device, source, desc);
        assert(!retained.success && retained.diagnostics == "VEGETATION-GPU-ENCODER-CREATE");
        assert(retained.cause.diagnosticIdView() == "TEST-COMMAND-ENCODER-CREATE");
        assert(ticket.state() == Upload::State::Empty && !ticket.snapshot());
        assert(!desc.liveGenerations->used() && !desc.liveInstances->used());
        assert(inner.memoryStats().allocatedBytes == before.allocatedBytes
            && inner.memoryStats().liveResourceCount == before.liveResourceCount);
        device.failCommandEncoderCreation(false);
        assert(ticket.prepare(device, source, desc).success && ticket.cancel());
    }
    assert(retained.diagnostics == "VEGETATION-GPU-ENCODER-CREATE");
    assert(retained.cause.diagnosticIdView() == "TEST-COMMAND-ENCODER-CREATE");
}

void submissionContracts(rhi::GpuDevice& device)
{
    auto desc = tests::terrainVegetationUploadDescFixture();
    desc.validatorOptIn = true;
    const auto source = tests::terrainVegetationDrawFixture();
    for (unsigned mode = 0u; mode < 4u; ++mode) {
        tests::DelayedValidatorQueue queue;
        queue.rejected = mode == 1u;
        queue.acceptedError = mode == 2u;
        queue.throws = mode == 3u;
        tests::CapabilityOverrideDevice proxy(device, nullptr);
        proxy.overrideQueue(&queue);
        Upload ticket;
        assert(ticket.prepare(proxy, source, desc).success);
        try {
            const auto result = ticket.submit();
            assert(result.success == (mode == 0u));
            assert(result.cause.ok() == result.success);
            if (mode == 1u)
                assert(result.cause.diagnosticIdView() == "FIXTURE-REJECTED");
            if (mode == 2u)
                assert(result.cause.diagnosticIdView() == "FIXTURE-ACCEPTED-ERROR");
        } catch (const core::DiagnosticError&) {
            assert(mode == 3u);
        }
        assert(!ticket.snapshot());
        if (mode == 1u) {
            assert(ticket.state() == Upload::State::Rejected && ticket.cancel());
            continue;
        }
        assert(ticket.state()
            == (mode == 0u ? Upload::State::AcceptedPending : Upload::State::AcceptedError));
        const auto before = core::defaultCpuAllocator().stats();
        for (unsigned i = 0u; i < 8u; ++i)
            assert(!ticket.poll() && !ticket.cancel());
        const auto after = core::defaultCpuAllocator().stats();
        assert(
            before.allocationCount == after.allocationCount && before.liveBytes == after.liveBytes);
        // No CPU frame counter or external fence can advance this ticket.
        assert(desc.liveInstances->used() == 4u);
        assert(!ticket.drainAndClear({}).success && !ticket.snapshot());
        queue.complete();
        assert(ticket.poll() == (mode == 0u));
        assert(bool(ticket.snapshot()) == (mode == 0u));
        if (mode == 3u) {
            // The throw returned no completion credential. Completing the
            // fixture's private observer cannot authorize ticket cancellation.
            assert(!ticket.cancel());
            proxy.overrideShutdownDrain(
                &device, [](void* context, const rhi::semantics::ShutdownDrainRequest& request) {
                    return static_cast<rhi::GpuDevice*>(context)->drainForShutdown(request);
                });
            const rhi::semantics::ShutdownDrainRequest drain{
                1u, std::chrono::steady_clock::now() + std::chrono::seconds(1)};
            assert(ticket.drainAndClear(drain).success);
        } else {
            assert(ticket.cancel());
        }
        assert(!desc.liveInstances->used());
    }
}

} // namespace

int main()
{
    auto device = arp::rhi::createNullDevice();
    assert(device);
    admissionContracts(*device);
    preparationContracts(*device);
    preparationFailureRecovery(*device);
    submissionContracts(*device);
    std::puts(
        "Terrain vegetation GPU upload: admission/identity/bounds/rollback/completion/reader contracts PASS (Null validator only)");
}
