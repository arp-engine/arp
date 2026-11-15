#pragma once

#include "assets/asset_pipeline.h"
#include "assets/mesh/index_buffer_encoding.h"
#include "core/math/math.h"
#include "renderer/scene/surface_mesh_profile.h"
#include "resource/prefab_asset_resources.h"

namespace arp::renderer {
inline constexpr const char* kBasicForwardMaterialContract = "arp/material/basic-forward-lambert";

struct BasicForwardMaterialConstants {
    core::Vec4 baseColor;
    core::Vec4 directionIntensity;
    core::Vec4 lightColor;
    core::Vec4 ambientColor;
    core::Vec4 flags;
};

static_assert(sizeof(BasicForwardMaterialConstants) == 80);
static_assert(offsetof(BasicForwardMaterialConstants, flags) == 64);

struct BasicForwardLighting {
    std::uint32_t contractVersion = 0, maxLights = 0, lightCount = 0;
    core::Vec3 direction;
    float intensity = 0;
    core::Vec3 color, ambient;
};

enum class BasicForwardLightingRange { Ldr1, LinearHdr1 };

struct BasicForwardLightingConstants {
    core::Vec4 directionIntensity, lightColor, ambientColor;
};

class BasicForwardContract final {
public:
    static const char* materialSurface(const resource::MaterialResource&,
        const resource::ShaderPackageResource&,
        std::string_view,
        BasicForwardMaterialConstants&);
    static const char* lighting(const BasicForwardLighting&,
        BasicForwardLightingRange,
        BasicForwardLightingConstants&) noexcept;
    static const char* material(const resource::MaterialResource&,
        const resource::ShaderPackageResource&,
        std::string_view shaderPackageId,
        const BasicForwardLighting&,
        BasicForwardMaterialConstants&);
    // Data/section validation only; the caller owns local/world-space policy.
    static const char* meshData(const assets::MeshAsset&, const BasicWorldMeshProfile&);
    static const char* mesh(const assets::MeshAsset&, const BasicWorldMeshProfile&);
    static const char* camera(const core::Mat4&) noexcept;
};
} // namespace arp::renderer
