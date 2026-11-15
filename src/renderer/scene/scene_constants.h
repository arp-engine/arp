#pragma once

#include "core/math/math.h"

#include <algorithm>

namespace arp::renderer {

// Owned render values used by particle preparation. Logical camera extraction
// stays with the caller; visibility uses RenderScene and RenderView.
struct SceneConstants {
    float viewProjection[16]{
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
    };
    float cameraPosition[3]{};
    float cameraNear = 0.1f;
    float cameraFar = 1000.0f;
    float exposure = 1.0f;
    float timeOfDay = 12.0f;
    float directionalLightDirection[3]{-0.35f, -0.72f, 0.58f};
    float directionalLightColor[3]{1.0f, 0.94f, 0.82f};
    float directionalLightIntensity = 1.0f;
    float fogStart = 120.0f;
    float fogEnd = 480.0f;
    float localLightPreviewColor[3]{};
    float localLightPreviewIntensity = 0.0f;
    float contactShadowPreviewIntensity = 0.0f;

    static SceneConstants fromCameraValues(core::Vec3 position, float nearPlane, float farPlane)
    {
        SceneConstants constants;
        constants.cameraNear = nearPlane;
        constants.cameraFar = farPlane;
        constants.setCameraPosition(position);
        return constants;
    }

    void setViewProjection(const core::Mat4& matrix)
    {
        std::copy(matrix.m.begin(), matrix.m.end(), viewProjection);
    }

    void setCameraPosition(core::Vec3 position)
    {
        cameraPosition[0] = position.x;
        cameraPosition[1] = position.y;
        cameraPosition[2] = position.z;
    }
};

} // namespace arp::renderer
