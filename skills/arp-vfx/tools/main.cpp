#include "core/encoding/yaml_contract.h"
#include "core/io/file_io.h"
#include "renderer/particles/particle_system.h"

#include <cstdio>
#include <stdexcept>

namespace {
using Yaml = arp::core::YamlContract;

class BurstPreview final {
public:
    static void run(const std::filesystem::path& path)
    {
        const auto file = arp::core::readTextFile(path, 4096);
        if (!file.success)
            throw std::runtime_error(file.diagnostics.c_str());
        const auto document = Yaml::parseSingleDocument(file.text);
        Yaml::onlyKeys(document,
            {"type", "capacity", "burstCount", "lifetimeSeconds", "stepSeconds", "steps", "seed"});
        const auto capacity = Yaml::uint32(document, "capacity");
        const auto steps = Yaml::uint32(document, "steps");
        const auto step = Yaml::number(document, "stepSeconds");
        const auto lifetime = Yaml::number(document, "lifetimeSeconds");
        if (Yaml::text(document, "type") != "arp.burst-preview/1" || capacity == 0
            || capacity > 4096 || steps == 0 || steps > 600 || step <= 0 || step > 1
            || lifetime <= 0 || lifetime > 600)
            throw std::runtime_error("invalid version, capacity or simulation interval");
        arp::renderer::ParticleSystem system({capacity, 1u});
        arp::renderer::ParticleEmitterDesc emitter;
        emitter.name = "Burst";
        emitter.maxParticles = capacity;
        emitter.burstCount = Yaml::uint32(document, "burstCount");
        if (emitter.burstCount == 0 || emitter.burstCount > capacity)
            throw std::runtime_error("burstCount must fit within capacity");
        emitter.particleLifetimeSeconds = static_cast<float>(lifetime);
        emitter.seed = Yaml::uint32(document, "seed");
        emitter.looping = false;
        const auto added = system.addEmitter(emitter);
        if (!added.valid())
            throw std::runtime_error(added.diagnostics.c_str());
        std::uint32_t spawned = 0, retired = 0;
        for (std::uint32_t frame = 0; frame < steps; ++frame) {
            system.update({static_cast<float>(step)});
            spawned += system.telemetry().spawnedThisFrame;
            retired += system.telemetry().retiredThisFrame;
        }
        std::printf("{\"spawned\":%u,\"retired\":%u,\"alive\":%u}\n",
            spawned,
            retired,
            system.telemetry().aliveParticles);
    }
};
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) {
        std::fputs("Usage: arp_vfx_preview <burst.yaml>\n", stderr);
        return 2;
    }
    try {
        BurstPreview::run(argv[1]);
        return 0;
    } catch (const arp::core::YamlContractError& error) {
        std::fprintf(stderr, "ARP-VFX-PREVIEW %s\n", error.diagnostic);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "ARP-VFX-PREVIEW %s\n", error.what());
    }
    return 1;
}
