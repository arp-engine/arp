#pragma once
#include "assets/animated_mesh_source_import.h"

namespace arp::project_assets {
// Cold import profile for a small character. All limits are enforced by the
// asset decoder, independently of whether bytes arrived from a mount or disk.
inline assets::AnimatedMeshSourceImportLimits characterLimits(std::uint32_t sceneIndex)
{
    assets::AnimatedMeshSourceImportLimits limits;
    constexpr std::size_t mib = 1024 * 1024;
    limits.maxSourceBytes = 16 * mib;
    limits.maxImportBytes = 128 * mib;
    limits.maxDecodedBytes = 64 * mib;
    limits.maxJsonDepth = 64;
    limits.maxJsonValues = 100000;
    limits.selectedScene = sceneIndex;
    limits.layout = {2048, 2048, 2000000, 8000000, 4 * mib};
    limits.scene = {2048, 4096, 32, 1024, 32, 4096, 256, 4 * mib};
    limits.animation = {64, 2048, 2048, 250000, 250000, 1000000, 16 * mib};
    limits.skeleton = {512, 250000, mib, .00001f};
    limits.geometry = {200000,
        600000,
        128,
        assets::AnimatedMeshColorPolicy::RejectColor0,
        assets::AnimatedMeshTangentPolicy::AuthoredOrMaterialUnused,
        .0001f,
        .0001f,
        .0001f};
    limits.materials = {128, 256, 256, 4 * mib, 16 * mib};
    return limits;
}
} // namespace arp::project_assets
