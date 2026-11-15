#pragma once

#include "assets/asset_pipeline.h"

#include <cmath>

namespace arp::assets {

// Explicit primitive dimensions and tessellation; appends to caller-owned storage.
class PrimitiveMeshBuilder final {
public:
    static void appendBox(assets::MeshAsset& mesh, float w, float d, float h)
    {
        const float hw = w * 0.5f, hd = d * 0.5f;
        const auto baseV = static_cast<std::uint32_t>(mesh.vertices.size());
        // 8 corners
        auto addV = [&](float x, float y, float z, float u, float v) {
            assets::MeshVertex mv;
            mv.position[0] = x;
            mv.position[1] = y;
            mv.position[2] = z;
            mv.normal[0] = (x > 0 ? 1.0f : (x < 0 ? -1.0f : 0.0f));
            mv.normal[1] = 0.0f;
            mv.normal[2] = (z > 0 ? 1.0f : (z < 0 ? -1.0f : 0.0f));
            mv.uv[0] = u;
            mv.uv[1] = v;
            mv.tangent[0] = 1;
            mv.tangent[1] = 0;
            mv.tangent[2] = 0;
            mv.tangent[3] = 1;
            mesh.vertices.push_back(mv);
        };
        // Bottom face
        addV(-hw, 0, -hd, 0, 1);
        addV(hw, 0, -hd, 1, 1);
        addV(hw, 0, hd, 1, 0);
        addV(-hw, 0, hd, 0, 0);
        // Top face
        addV(-hw, h, -hd, 0, 1);
        addV(hw, h, -hd, 1, 1);
        addV(hw, h, hd, 1, 0);
        addV(-hw, h, hd, 0, 0);

        auto quad = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
            mesh.indices.push_back(baseV + a);
            mesh.indices.push_back(baseV + c);
            mesh.indices.push_back(baseV + b);
            mesh.indices.push_back(baseV + b);
            mesh.indices.push_back(baseV + c);
            mesh.indices.push_back(baseV + d);
        };
        quad(0, 1, 4, 5);
        quad(1, 2, 5, 6);
        quad(2, 3, 6, 7);
        quad(3, 0, 7, 4); // sides
        quad(0, 3, 1, 2); // bottom
        quad(4, 5, 7, 6); // top
    }

    static void appendTruncatedCone(assets::MeshAsset& mesh,
        float baseRadius,
        float topRadius,
        float height,
        std::uint32_t radialSegments = 8u)
    {
        if (radialSegments < 3u)
            return;
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());

        // Bottom ring
        for (std::uint32_t i = 0u; i < radialSegments; ++i) {
            const float angle =
                (static_cast<float>(i) / static_cast<float>(radialSegments)) * 6.283185307f;
            assets::MeshVertex v;
            v.position[0] = std::cos(angle) * baseRadius;
            v.position[1] = 0.0f;
            v.position[2] = std::sin(angle) * baseRadius;
            v.normal[0] = std::cos(angle);
            v.normal[1] = 0.1f;
            v.normal[2] = std::sin(angle);
            const float nr = 1.0f / std::sqrt(baseRadius * baseRadius + height * height);
            v.normal[0] *= nr;
            v.normal[2] *= nr;
            v.normal[1] = height * nr;
            v.uv[0] = static_cast<float>(i) / static_cast<float>(radialSegments);
            v.uv[1] = 0.0f;
            v.tangent[0] = 1.0f;
            v.tangent[1] = 0.0f;
            v.tangent[2] = 0.0f;
            v.tangent[3] = 1.0f;
            mesh.vertices.push_back(v);
        }
        // Top ring
        for (std::uint32_t i = 0u; i < radialSegments; ++i) {
            const float angle =
                (static_cast<float>(i) / static_cast<float>(radialSegments)) * 6.283185307f;
            assets::MeshVertex v;
            v.position[0] = std::cos(angle) * topRadius;
            v.position[1] = height;
            v.position[2] = std::sin(angle) * topRadius;
            v.normal[0] = std::cos(angle);
            v.normal[1] = 0.1f;
            v.normal[2] = std::sin(angle);
            const float nr = 1.0f / std::sqrt(topRadius * topRadius + height * height);
            v.normal[0] *= nr;
            v.normal[2] *= nr;
            v.normal[1] = height * nr;
            v.uv[0] = static_cast<float>(i) / static_cast<float>(radialSegments);
            v.uv[1] = 1.0f;
            v.tangent[0] = 1.0f;
            v.tangent[1] = 0.0f;
            v.tangent[2] = 0.0f;
            v.tangent[3] = 1.0f;
            mesh.vertices.push_back(v);
        }
        // Side triangles
        for (std::uint32_t i = 0u; i < radialSegments; ++i) {
            const std::uint32_t b0 = base + i;
            const std::uint32_t b1 = base + ((i + 1u) % radialSegments);
            const std::uint32_t t0 = base + radialSegments + i;
            const std::uint32_t t1 = base + radialSegments + ((i + 1u) % radialSegments);
            mesh.indices.push_back(b0);
            mesh.indices.push_back(t0);
            mesh.indices.push_back(b1);
            mesh.indices.push_back(b1);
            mesh.indices.push_back(t0);
            mesh.indices.push_back(t1);
        }
    }

    static void appendSphere(assets::MeshAsset& mesh,
        float radius,
        std::uint32_t widthSegments,
        std::uint32_t heightSegments)
    {
        if (widthSegments < 3u || heightSegments < 2u)
            return;
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        constexpr float kPi = 3.14159265358979323846f;

        for (std::uint32_t y = 0u; y <= heightSegments; ++y) {
            const float v = static_cast<float>(y) / static_cast<float>(heightSegments);
            const float phi = v * kPi; // 0..π (top to bottom)
            const float sy = std::cos(phi);
            const float r = std::sin(phi);
            for (std::uint32_t x = 0u; x <= widthSegments; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(widthSegments);
                const float theta = u * 2.0f * kPi;
                assets::MeshVertex mv;
                mv.position[0] = std::cos(theta) * r * radius;
                mv.position[1] = sy * radius + radius; // offset so base at y=0
                mv.position[2] = std::sin(theta) * r * radius;
                mv.normal[0] = std::cos(theta) * r;
                mv.normal[1] = sy;
                mv.normal[2] = std::sin(theta) * r;
                mv.uv[0] = u;
                mv.uv[1] = v;
                mv.tangent[0] = -std::sin(theta);
                mv.tangent[1] = 0.0f;
                mv.tangent[2] = std::cos(theta);
                mv.tangent[3] = 1.0f;
                mesh.vertices.push_back(mv);
            }
        }

        const std::uint32_t ringSize = widthSegments + 1u;
        for (std::uint32_t y = 0u; y < heightSegments; ++y) {
            for (std::uint32_t x = 0u; x < widthSegments; ++x) {
                const std::uint32_t a = base + y * ringSize + x;
                const std::uint32_t b = a + 1u;
                const std::uint32_t c = a + ringSize;
                const std::uint32_t d = c + 1u;
                mesh.indices.push_back(a);
                mesh.indices.push_back(c);
                mesh.indices.push_back(b);
                mesh.indices.push_back(b);
                mesh.indices.push_back(c);
                mesh.indices.push_back(d);
            }
        }
    }
};

} // namespace arp::assets
