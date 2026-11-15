#pragma once

#include "source_environment.h"

namespace arp::jimao::native {
struct SceneTexture {
    unsigned width, height;
    const void* pixels;
    unsigned byteCount;
    bool srgb, repeat, generated, materialMipmaps;
};

struct SceneRecipe {
    std::array<float, 12> push;
    unsigned size;
    std::array<unsigned, 3> textures;
};

struct SceneMaterial {
    std::array<float, 32> payload{};
    std::array<float, 176> effectUniforms{};
    std::array<unsigned, 4> textures{};
    unsigned pipelineState = 0;
    bool transparent = false, depthWrite = true, additive = false, effect = false;
};

struct SceneBucket {
    unsigned material, capacity;
    bool view, planar, castShadow, receiveShadow;
    const float* vertices = nullptr;
    unsigned count = 0;
    bool dirty = true;
    int renderOrder = 0;
};

struct SceneEnvironment {
    core::pmr::Vector<EnvironmentLod> geometry{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<EnvironmentBlurPass> passes{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<EnvironmentCaptureCamera> cameras{&core::defaultCpuMemoryResource()};
};

// SourceSceneData/1. CPU-only binding contract consumed by the ARP renderer.
// All containers and pixel/vertex owners must stay alive for the renderer's
// lifetime. Structural arrays freeze before prepare(); step updates values in
// place and admits at most each bucket's declared vertex capacity. Each vertex
// has the source 24-float ABI; matrices contain core row-major bytes.
struct SourceSceneData {
    core::pmr::Vector<SceneTexture> textures{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SceneRecipe> recipes{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SceneMaterial> materials{&core::defaultCpuMemoryResource()};
    core::pmr::Vector<SceneBucket> buckets{&core::defaultCpuMemoryResource()};
    SceneEnvironment exterior, interior;
    std::array<float, 48> camera{};
    std::array<float, 128> post{};
    std::array<float, 24> shadow{};
    std::array<float, 64> lighting{};
    std::array<float, 60> reflection{};
    std::array<unsigned, 2> reflectionExtent{};
    unsigned noiseTexture = 0, whiteTexture = 0, shadowSize = 0;
    bool updateShadowEveryFrame = false;
    void validate() const;
};

class SourceScene {
public:
    virtual ~SourceScene() = default;
    virtual const SourceSceneData& data() const = 0;
    virtual void step() = 0;
};
} // namespace arp::jimao::native
