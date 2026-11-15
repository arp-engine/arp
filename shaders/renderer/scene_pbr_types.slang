#include "core/leaf_surface.slang"
#include "core/pbr_material.slang"
#include "renderer/pbr_brdf.slang"

// CPU bytes are row-major; every target uses -matrix-layout-row-major.
// cameraPosition.w is 1 for perspective world position, 0 for orthographic to-eye.
struct ScenePbrFrameConstants
{
    float4x4 viewProjection;
    float4 directionIntensity;
    float4 lightColor;
    float4 ambientColor;
    float4 cameraPosition;
};
struct ScenePbrMaterialConstants
{
    float4 baseColor;
    float4 emissive;
    float4 factors;
    float4 flags;
};
struct ScenePbrVertex
{
    float4 position;
    float4 normal;
    float4 tangent;
    float4 uv;
    float4 tint;
};
