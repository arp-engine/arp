#include "renderer.h"

#include "assets/mesh/primitive_mesh_builder.h"
#include "core/diagnostics/diagnostic_error.h"
#include "renderer/raster_viewport.h"
#include "renderer/renderer_common.h"
#include "rhi/semantics/command_lowering.h"
#include "rhi/semantics/render_target_coordinates.h"

#include <cmath>
#include <cstring>

namespace arp::jimao {
namespace {
template <class T> void check(const T& r)
{
    if (!r.success)
        throw core::DiagnosticError(r.diagnostics);
}

void check(const rhi::Status& status)
{
    status.requireSuccess();
}

void need(bool b, const char* id)
{
    if (!b)
        throw core::DiagnosticError(id);
}

constexpr core::Vec4 iron{.13f, .17f, .18f, 1}, dark{.035f, .045f, .05f, 1},
    orange{.9f, .36f, .08f, 1};
} // namespace

Renderer::Renderer(platform::RenderSystem& s, const Level& level)
    : system_(s), device_(*s.gpuDevice())
{
    assets::MeshAsset mesh;
    assets::PrimitiveMeshBuilder::appendBox(mesh, 1, 1, 1);
    need(mesh.indices.size() == cube_.size(), "JIMAO-BOX-TOPOLOGY");
    for (unsigned i = 0; i < 36; i += 3) {
        core::Vec3 p[3];
        for (unsigned j = 0; j < 3; ++j) {
            auto& v = mesh.vertices[mesh.indices[i + j]];
            p[j] = {v.position[0], v.position[1] - .5f, v.position[2]};
        }
        auto n = core::normalize(core::cross(p[1] - p[0], p[2] - p[0]));
        for (unsigned j = 0; j < 3; ++j)
            cube_[i + j] = {p[j], n, {1, 1, 1, 1}};
    }
    static_.reserve(maxStaticVertices);
    dynamic_.reserve(maxDynamicVertices);
    weapon_.reserve(maxWeaponVertices);
    auto cache = [&](assets::MeshAsset& source, core::pmr::Vector<Vertex>& output, bool round) {
        output.reserve(source.indices.size());
        for (unsigned i = 0; i < source.indices.size(); i += 3) {
            const auto& a = source.vertices[source.indices[i]];
            const auto& b = source.vertices[source.indices[i + 1]];
            const auto& c = source.vertices[source.indices[i + 2]];
            const bool cap = std::abs(a.position[1] - b.position[1]) < .00001f
                && std::abs(a.position[1] - c.position[1]) < .00001f;
            for (unsigned j = 0; j < 3; ++j) {
                const auto& v = source.vertices[source.indices[i + j]];
                core::Vec3 p{v.position[0], v.position[1] - .5f, v.position[2]};
                core::Vec3 n = round ? core::Vec3{v.normal[0], v.normal[1], v.normal[2]}
                                     : (cap ? core::Vec3{0, p.y > 0 ? 1.f : -1.f, 0}
                                            : core::normalize(core::Vec3{p.x, 0, p.z}));
                output.push_back({p, n, {1, 1, 1, 1}});
            }
        }
    };
    assets::MeshAsset cylinder, sphere;
    assets::PrimitiveMeshBuilder::appendTruncatedCone(cylinder, .5f, .5f, 1, 12);
    assets::PrimitiveMeshBuilder::appendSphere(sphere, .5f, 12, 8);
    cache(cylinder, cylinder_, false);
    cache(sphere, sphere_, true);
    scenery(level);
    world_ = pipeline("jimao_world", sizeof(Constants), true);
    sky_ = pipeline("jimao_sky", 48, false);
    shadow_ = pipeline("jimao_shadow", 64, true, true);
    auto textureCreation0 = device_.createTexture({"JimaoShadowEncodedDepth",
        {shadowSize, shadowSize, 1},
        rhi::TextureFormat::Rgba8Unorm,
        rhi::TextureUsage::RenderAttachment | rhi::TextureUsage::Sampled,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined});
    shadowColor_ = (textureCreation0 ? std::move(textureCreation0).takeValue()
                                     : decltype(std::move(textureCreation0).takeValue()){});
    auto textureCreation1 = device_.createTexture({"JimaoShadowDepth",
        {shadowSize, shadowSize, 1},
        rhi::TextureFormat::D32Float,
        rhi::TextureUsage::RenderAttachment,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined});
    shadowDepth_ = (textureCreation1 ? std::move(textureCreation1).takeValue()
                                     : decltype(std::move(textureCreation1).takeValue()){});
    need(bool(shadowColor_) && bool(shadowDepth_), "JIMAO-SHADOW-TARGET");
    rhi::TextureViewDesc view;
    view.label = "JimaoShadowView";
    view.format = rhi::TextureFormat::Rgba8Unorm;
    view.usage = rhi::TextureUsage::Sampled;
    auto textureCreation2 = device_.createTextureView(*shadowColor_, view);
    shadowView_ = (textureCreation2 ? std::move(textureCreation2).takeValue()
                                    : decltype(std::move(textureCreation2).takeValue()){});
    rhi::SamplerDesc sampler;
    sampler.label = "JimaoShadowNearest";
    sampler.minFilter = sampler.magFilter = rhi::SamplerFilter::Nearest;
    sampler.mipFilter = rhi::SamplerMipFilter::None;
    auto shadowSamplerCreation = device_.createSampler(sampler);
    shadowSamplerCreation.status().requireSuccess();
    shadowSampler_ = std::move(shadowSamplerCreation).takeValue();
    auto objectCreation0 = device_.createDescriptorArena({"JimaoShadowArena", 1, 2});
    shadowArena_ = (objectCreation0 ? std::move(objectCreation0).takeValue()
                                    : decltype(std::move(objectCreation0).takeValue()){});
    need(bool(shadowView_) && bool(shadowSampler_) && bool(shadowArena_), "JIMAO-SHADOW-BINDING");
    auto descriptorCreation0 = shadowArena_->allocateDescriptorSet(
        {"JimaoShadowSet", worldLayout_->desc().descriptorLayouts[0]});
    shadowSet_ = (descriptorCreation0 ? std::move(descriptorCreation0).takeValue()
                                      : decltype(std::move(descriptorCreation0).takeValue()){});
    need(bool(shadowSet_), "JIMAO-SHADOW-SET");
    check(shadowSet_->write({0,
        rhi::DescriptorType::SampledTexture,
        shadowView_->id(),
        rhi::DescriptorResourceKind::TextureView}));
    check(shadowSet_->write({1,
        rhi::DescriptorType::Sampler,
        shadowSampler_->id(),
        rhi::DescriptorResourceKind::Sampler}));
    auto buffer = [&](const char* label, unsigned bytes) {
        auto bufferCreation0 = device_.createBuffer({label,
            bytes,
            rhi::ResourceUsage::VertexBuffer | rhi::ResourceUsage::CopyDst,
            rhi::MemoryUsage::CpuToGpu,
            rhi::ResourceState::ShaderRead});
        auto b = (bufferCreation0 ? std::move(bufferCreation0).takeValue()
                                  : decltype(std::move(bufferCreation0).takeValue()){});
        need(bool(b), "JIMAO-VERTEX-BUFFER");
        return b;
    };
    staticBuffer_ = buffer("JimaoHarbor", unsigned(static_.size() * sizeof(Vertex)));
    dynamicBuffer_ = buffer("JimaoActors", maxDynamicVertices * sizeof(Vertex));
    weaponBuffer_ = buffer("JimaoWeapon", maxWeaponVertices * sizeof(Vertex));
    skyBuffer_ = buffer("JimaoSky", 12 * sizeof(float));
    const float corners[] = {0, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 1};
    check(device_.writeBuffer(*skyBuffer_, corners, sizeof(corners)));
    check(device_.writeBuffer(*staticBuffer_, static_.data(), static_.size() * sizeof(Vertex)));
    auto e = s.extent();
    auto textureCreation3 = device_.createTexture({"JimaoDepth",
        {e.width, e.height, 1},
        rhi::TextureFormat::D32Float,
        rhi::TextureUsage::RenderAttachment,
        rhi::MemoryUsage::GpuOnly,
        rhi::ResourceState::Undefined});
    depth_ = (textureCreation3 ? std::move(textureCreation3).takeValue()
                               : decltype(std::move(textureCreation3).takeValue()){});
    need(bool(depth_), "JIMAO-DEPTH");
}

core::UniquePtr<rhi::RenderPipeline> Renderer::pipeline(
    const char* name, unsigned bytes, bool depth, bool shadow)
{
    const core::pmr::String root = core::pmr::String("/artifacts/") + name;
    renderer::ShaderPackagePreparationDesc prep;
    prep.publication = root + ".artifact-set.yaml";
    const shader::GeneratedShaderArtifactSetBudget budget{
        4 * 1024 * 1024, 16 * 1024 * 1024, 16 * 1024 * 1024, 64, 8};
    core::pmr::String diagnostic;
    prep.prepared = shader::GeneratedShaderArtifactSet::load(prep.publication,
        budget,
        core::makeShared<core::CpuMemoryQuota>(budget.maxCpuMetadataBytes),
        diagnostic);
    if (!prep.prepared)
        throw core::DiagnosticError(diagnostic);
    rhi::ShaderPackageDesc package;
    check(renderer::detail::prepareGraphicsShaderPackage(
        package, name, root + ".slang", bytes, prep));
    if (core::StringView(name) == "jimao_world") {
        package.reflection.descriptorBindings = {
            {0, 0, rhi::DescriptorType::SampledTexture, rhi::ShaderStage::Fragment, 1},
            {0, 1, rhi::DescriptorType::Sampler, rhi::ShaderStage::Fragment, 1}};
    }
    auto objectCreation1 = device_.createPipelineLayout(
        rhi::buildPipelineLayoutDescFromShaderReflection(package.reflection));
    auto layout = (objectCreation1 ? std::move(objectCreation1).takeValue()
                                   : decltype(std::move(objectCreation1).takeValue()){});
    need(bool(layout), "JIMAO-PIPELINE-LAYOUT");
    auto desc = renderer::detail::makeRenderPipelineDesc(name,
        *layout,
        package,
        shadow ? rhi::TextureFormat::Rgba8Unorm : system_.colorFormat(),
        shadow ? rhi::Extent2D{shadowSize, shadowSize} : system_.extent());
    rhi::VertexBufferLayoutDesc vertex;
    vertex.slot = 0;
    vertex.strideBytes = depth ? sizeof(Vertex) : 2 * sizeof(float);
    if (depth)
        vertex.attributes = {{0, 0, rhi::VertexFormat::Float32x3},
            {1, 12, rhi::VertexFormat::Float32x3},
            {2, 24, rhi::VertexFormat::Float32x4}};
    else
        vertex.attributes = {{0, 0, rhi::VertexFormat::Float32x2}};
    desc.vertexBuffers.push_back(vertex);
    desc.cullMode = rhi::CullMode::None;
    if (depth) {
        desc.depthFormat = rhi::TextureFormat::D32Float;
        desc.depthStencil.format = rhi::TextureFormat::D32Float;
        desc.depthStencil.depthTestEnabled = true;
        desc.depthStencil.depthWriteEnabled = true;
        desc.depthStencil.depthCompare = rhi::CompareOp::LessEqual;
    }
    const auto validation = device_.validateRenderPipeline(desc);
    if (!validation.success)
        throw core::DiagnosticError(validation.diagnostics);
    auto objectCreation2 = device_.createRenderPipeline(desc);
    auto result = (objectCreation2 ? std::move(objectCreation2).takeValue()
                                   : decltype(std::move(objectCreation2).takeValue()){});
    if (!result)
        throw core::DiagnosticError(core::pmr::String("JIMAO-RENDER-PIPELINE: ") + name);
    (shadow ? shadowLayout_ : (depth ? worldLayout_ : skyLayout_)) = std::move(layout);
    return result;
}

void Renderer::box(
    core::pmr::Vector<Vertex>& out, core::Vec3 p, core::Vec3 size, core::Vec4 color, float yaw)
{
    const unsigned limit = &out == &static_
        ? maxStaticVertices
        : (&out == &weapon_ ? maxWeaponVertices : maxDynamicVertices);
    need(out.size() + 36 <= limit, "JIMAO-GEOMETRY-BUDGET");
    float c = std::cos(yaw), s = std::sin(yaw);
    for (auto v : cube_) {
        v.position = {v.position.x * size.x, v.position.y * size.y, v.position.z * size.z};
        v.position = p
            + core::Vec3{v.position.x * c + v.position.z * s,
                v.position.y,
                -v.position.x * s + v.position.z * c};
        v.normal = {v.normal.x * c + v.normal.z * s, v.normal.y, -v.normal.x * s + v.normal.z * c};
        v.color = color;
        out.push_back(v);
    }
}

void Renderer::shape(core::pmr::Vector<Vertex>& out,
    const core::pmr::Vector<Vertex>& mesh,
    core::Vec3 p,
    core::Vec3 size,
    core::Vec4 color,
    core::Quat q)
{
    const unsigned limit = &out == &static_
        ? maxStaticVertices
        : (&out == &weapon_ ? maxWeaponVertices : maxDynamicVertices);
    need(out.size() + mesh.size() <= limit, "JIMAO-GEOMETRY-BUDGET");
    for (auto v : mesh) {
        v.position = p
            + core::rotate(
                q, {v.position.x * size.x, v.position.y * size.y, v.position.z * size.z});
        v.normal = core::rotate(q,
            core::normalize(
                core::Vec3{v.normal.x / size.x, v.normal.y / size.y, v.normal.z / size.z}));
        v.color = color;
        out.push_back(v);
    }
}

void Renderer::rod(
    core::pmr::Vector<Vertex>& out, core::Vec3 a, core::Vec3 b, float radius, core::Vec4 color)
{
    const auto d = b - a;
    const float length = core::length(d);
    if (length < .00001f)
        return;
    shape(out,
        cylinder_,
        core::scale(a + b, .5f),
        {radius * 2, length, radius * 2},
        color,
        core::quatFromToRotation({0, 1, 0}, d));
}

void Renderer::sphere(
    core::pmr::Vector<Vertex>& out, core::Vec3 p, core::Vec3 size, core::Vec4 color)
{
    shape(out, sphere_, p, size, color);
}

void Renderer::scenery(const Level& level)
{
    const core::Vec4 yellow{.76f, .49f, .10f, 1}, rubber{.023f, .029f, .028f, 1},
        white{.64f, .67f, .59f, 1};
    box(static_, {-5, -.25f, 0}, {70, .5f, 62}, {.16f, .18f, .17f, 2});
    box(static_, {100, -.8f, 0}, {140, .1f, 400}, {.08f, .16f, .21f, 4});
    box(static_, {30, -2.1f, 0}, {.8f, 4.2f, 62}, {.22f, .26f, .25f, 1});
    for (const auto& b : level.boxes) {
        auto point = [&](core::Vec3 p) {
            const float c = std::cos(b.yaw), s = std::sin(b.yaw);
            return b.center + core::Vec3{p.x * c + p.z * s, p.y, -p.x * s + p.z * c};
        };
        auto detail = [&](core::Vec3 p, core::Vec3 size, core::Vec4 c) {
            box(static_, point(p), size, c, b.yaw);
        };
        if (b.kind == PropKind::Barrel) {
            rod(static_,
                point({0, -b.size.y * .5f, 0}),
                point({0, b.size.y * .5f, 0}),
                b.size.x * .5f,
                b.color);
            for (float y : {-.31f, .31f})
                rod(static_,
                    point({0, y - .025f, 0}),
                    point({0, y + .025f, 0}),
                    b.size.x * .52f,
                    iron);
            sphere(static_, point({.12f, b.size.y * .5f + .008f, 0}), {.09f, .018f, .09f}, dark);
            continue;
        }
        box(static_, b.center, b.size, b.color, b.yaw);
        if (b.kind == PropKind::Container) {
            auto rib = b.color;
            rib.x *= .68f;
            rib.y *= .68f;
            rib.z *= .68f;
            const float hx = b.size.x * .5f, hz = b.size.z * .5f, hy = b.size.y * .5f;
            for (float x = -hx + .20f; x < hx - .1f; x += .30f) {
                detail({x, 0, hz + .012f}, {.055f, b.size.y - .16f, .045f}, rib);
                detail({x, 0, -hz - .012f}, {.055f, b.size.y - .16f, .045f}, rib);
                detail({x, hy + .014f, 0}, {.07f, .028f, b.size.z - .12f}, rib);
            }
            for (float x : {-hx, hx}) {
                for (float z : {-hz, hz})
                    detail({x, 0, z}, {.11f, b.size.y, .10f}, rib);
                for (float y : {-hy + .05f, hy - .05f})
                    detail({x, y, 0}, {.07f, .11f, b.size.z}, rib);
                for (float z : {-.78f, -.16f, .16f, .78f})
                    rod(static_,
                        point({x + .04f, -hy + .12f, z}),
                        point({x + .04f, hy - .12f, z}),
                        .018f,
                        iron);
                detail({x + .055f, .32f, .37f}, {.025f, .24f, .30f}, white);
                detail({x + .07f, .35f, .37f}, {.01f, .028f, .24f}, dark);
            }
            // Authored geometric stencil marks and inspection plate, not an imported texture fallback.
            detail({hx * .25f, .40f, hz + .041f}, {1.45f, .38f, .018f}, white);
            for (int i = 0; i < 6; ++i)
                detail({hx * .25f - .6f + i * .23f, .40f, hz + .055f}, {.065f, .29f, .013f}, rib);
            for (float x : {-hx + .1f, hx - .1f})
                for (float z : {-hz + .05f, hz - .05f})
                    for (float y : {-hy + .12f, hy - .12f})
                        detail({x, y, z}, {.21f, .17f, .16f}, iron);
        } else if (b.kind == PropKind::Crate) {
            for (float z : {-.56f, .56f})
                for (float y : {-.43f, .43f})
                    detail({0, y, z}, {b.size.x + .04f, .095f, .06f}, {.45f, .35f, .20f, 1});
            for (float x : {-.43f, .43f})
                detail({x, 0, .565f}, {.09f, b.size.y, .05f}, iron);
        } else if (b.kind == PropKind::Barrier) {
            for (int i = 0; i < 5; ++i)
                detail({-.9f + i * .45f, .1f, .26f}, {.19f, .26f, .02f}, i % 2 ? yellow : dark);
        }
    }
    // Warehouse roof panels, steel portal frames, skylights, loading bays and fluorescent strips.
    for (int side : {-1, 1}) {
        auto q = core::Quat::fromAxisAngle({1, 0, 0}, side * -.286f);
        // Roof slope is explicitly authored between eave 7 m and ridge 9.5 m.
        const unsigned begin = unsigned(static_.size());
        box(static_, {0, 0, 0}, {28.5f, .16f, 8.86f}, {.20f, .24f, .23f, 1});
        for (unsigned i = begin; i < static_.size(); ++i) {
            auto& v = static_[i];
            v.position = core::Vec3{-2, 8.25f, -19.5f + side * 4.25f} + core::rotate(q, v.position);
            v.normal = core::rotate(q, v.normal);
        }
    }
    for (float x : {-15.8f, -11.1f, -6.2f, -.8f, 5.6f, 11.8f}) {
        for (float z : {-27.7f, -11.3f})
            box(static_, {x, 3.5f, z}, {.18f, 7, .23f}, iron);
        rod(static_, {x, 7, -27.8f}, {x, 9.5f, -19.5f}, .085f, iron);
        rod(static_, {x, 9.5f, -19.5f}, {x, 7, -11.2f}, .085f, iron);
        box(static_, {x, 6.9f, -19.5f}, {.12f, .15f, 17}, iron);
        box(static_, {x, 6.8f, -19.5f}, {.12f, .04f, 3.4f}, {.62f, .78f, .67f, 3});
    }
    for (int i = 0; i < 15; ++i) {
        const float x = -15.f + i * 1.8f;
        box(static_, {x, 2.6f, -27.85f}, {.035f, 5.1f, .03f}, iron);
    }
    box(static_, {-2, .009f, -19.5f}, {27, .016f, 16}, {.14f, .19f, .16f, 1});
    for (float x : {-5.8f, -1.2f})
        box(static_, {x, .025f, -13}, {.08f, .025f, 5}, yellow);
    // Gate lane, fences and mast lights.
    for (float z : {-29.6f, 29.6f}) {
        box(static_, {-5, 1.1f, z}, {69, 2.2f, .12f}, iron);
        for (int i = 0; i < 35; ++i) {
            float x = -39 + i * 2;
            rod(static_, {x, 0, z}, {x, 2.8f, z}, .025f, iron);
        }
    }
    for (auto p : std::array<core::Vec3, 5>{{{-23.4f, 0, .5f},
             {-23.4f, 0, 21.4f},
             {17, 0, -8.7f},
             {17, 0, 18.6f},
             {-20.6f, 0, -11.6f}}}) {
        rod(static_, p, p + core::Vec3{0, 8, 0}, .07f, iron);
        box(static_, p + core::Vec3{0, 7.8f, 0}, {1.2f, .18f, .46f}, dark);
        for (float x : {-.36f, .36f})
            box(static_, p + core::Vec3{x, 7.69f, 0}, {.35f, .04f, .36f}, {1, .73f, .37f, 3});
        box(static_, p + core::Vec3{0, .12f, 0}, {.7f, .24f, .7f}, {.35f, .37f, .32f, 1});
    }
    box(static_, {-35, 1.9f, 1.92f}, {2.5f, .75f, .025f}, {.08f, .18f, .18f, 1});
    rod(static_, {-36.3f, 0, 5}, {-36.3f, 1.1f, 5}, .15f, yellow);
    box(static_, {-33.3f, 1.1f, 5}, {6, .12f, .14f}, white);
    for (int i = 0; i < 12; ++i)
        box(static_, {-35.8f + i * .48f, 1.1f, 5.08f}, {.20f, .125f, .015f}, orange);
    for (int i = 0; i < 14; ++i) {
        box(static_, {-33 + i * 4.f, .015f, 6}, {2, .02f, .075f}, yellow);
        box(static_, {18, .015f, -28 + i * 4.f}, {.08f, .02f, 2}, yellow);
    }
    // Forklift: rubber wheels, guard cage, mast, paired forks and seat.
    box(static_, {-8.6f, .48f, 4.5f}, {1.25f, .65f, 1.85f}, yellow);
    box(static_, {-8.6f, 1.1f, 4.5f}, {.65f, .3f, .6f}, dark);
    box(static_, {-8.6f, 1.5f, 4.1f}, {.65f, .7f, .15f}, dark);
    for (float x : {-9.15f, -8.05f}) {
        for (float z : {3.9f, 5.1f})
            rod(static_, {x - .12f, .35f, z}, {x + .12f, .35f, z}, .32f, rubber);
        rod(static_, {x, .6f, 4}, {x, 2.2f, 4}, .035f, iron);
        rod(static_, {x, .6f, 5}, {x, 2.2f, 5}, .035f, iron);
        box(static_, {x, 1.35f, 5.55f}, {.12f, 2.7f, .18f}, iron);
        box(static_, {x, .12f, 6.25f}, {.12f, .09f, 1.5f}, iron);
    }
    box(static_, {-8.6f, 2.2f, 4.5f}, {1.3f, .10f, 1.4f}, iron);
    // Cones and pallet/IBC clusters at relay A.
    for (auto p : std::array<core::Vec3, 6>{{{.2f, 0, 6.3f},
             {2.9f, 0, 6.4f},
             {2.9f, 0, 8.8f},
             {.1f, 0, 8.7f},
             {28.2f, 0, 18.2f},
             {28.3f, 0, 21.8f}}}) {
        box(static_, p + core::Vec3{0, .035f, 0}, {.34f, .07f, .34f}, dark);
        for (int i = 0; i < 5; ++i)
            rod(static_,
                p + core::Vec3{0, .08f + i * .09f, 0},
                p + core::Vec3{0, .17f + i * .09f, 0},
                .13f - i * .024f,
                i == 2 ? white : orange);
    }
    for (float z : {8.9f, 10.05f}) {
        box(static_, {5.9f, .6f, z}, {1, 1.05f, 1}, {.61f, .66f, .59f, 1});
        for (int i = 0; i < 5; ++i) {
            box(static_, {5.9f, .15f + i * .22f, z}, {1.04f, .025f, 1.04f}, iron);
            for (float x : {5.38f, 6.42f})
                box(static_, {x, .6f, z - .45f + i * .225f}, {.025f, 1.1f, .025f}, iron);
        }
    }
    // Two quay cranes with truss booms and hanging spreaders.
    for (float z : {-21.f, 14.f}) {
        for (float x : {20.f, 27.f}) {
            box(static_, {x, .45f, z}, {1.3f, .9f, 2.4f}, dark);
            box(static_, {x, 7.4f, z}, {.65f, 14.8f, .8f}, yellow);
            rod(static_, {x, 2, z}, {23.5f, 13.5f, z}, .12f, yellow);
        }
        box(static_, {23.5f, 14.5f, z}, {8.3f, .8f, 1.4f}, yellow);
        for (float x : {23.f, 24.f}) {
            box(static_, {x, 16, z + 7}, {.23f, .23f, 29}, orange);
            box(static_, {x, 17.8f, z + 7}, {.20f, .20f, 29}, yellow);
            for (int j = 0; j < 10; ++j)
                rod(static_, {x, 16, z - 7 + j * 3}, {x, 17.8f, z - 4 + j * 3}, .045f, yellow);
        }
        rod(static_, {23.5f, 18, z + 12}, {23.5f, 22, z - 3}, .06f, iron);
        rod(static_, {23.5f, 22, z - 3}, {23.5f, 16, z - 6}, .06f, iron);
        for (float x : {23.f, 24.f})
            rod(static_, {x, 16, z + 16}, {x, 4.5f, z + 16}, .018f, dark);
        box(static_, {23.5f, 4.5f, z + 16}, {2, .26f, 1}, yellow);
        box(static_, {21.5f, 13.3f, z + 1.1f}, {1.6f, 2.1f, 1.6f}, iron);
        box(static_, {21.5f, 13.6f, z + 1.92f}, {1.35f, 1.2f, .025f}, {.10f, .25f, .25f, 1});
    }
    // Quay rails, bollards, ladder, tires and extraction skiff.
    for (float x : {18.5f, 28.5f})
        box(static_, {x, .035f, 0}, {.075f, .07f, 60}, iron);
    for (int i = 0; i < 10; ++i) {
        float z = -27 + i * 6.f;
        rod(static_, {29, .02f, z}, {29, .36f, z}, .13f, iron);
        rod(static_, {28.7f, .36f, z}, {29.3f, .36f, z}, .06f, iron);
        rod(static_, {30.4f, -.6f, z + 2}, {30.5f, -.6f, z + 2}, .36f, rubber);
    }
    for (float z : {19.74f, 20.26f})
        rod(static_, {29.8f, -3.7f, z}, {29.8f, 1.05f, z}, .027f, yellow);
    for (float y = -3.6f; y < 1; y += .30f)
        rod(static_, {29.8f, y, 19.74f}, {29.8f, y, 20.26f}, .018f, iron);
    box(static_, {33, -.5f, 20}, {2.9f, .65f, 6.8f}, dark);
    box(static_, {33, -.12f, 20}, {2.55f, .15f, 6.2f}, {.22f, .26f, .22f, 1});
    box(static_, {33, .45f, 19.5f}, {1.5f, 1.1f, 1.7f}, iron);
    box(static_, {33, .6f, 20.37f}, {1.3f, .6f, .025f}, {.12f, .30f, .29f, 1});
    rod(static_, {33, .9f, 19.5f}, {33, 2.3f, 19.5f}, .025f, iron);
    // Freighter and distant industrial silhouette.
    box(static_, {65, -.3f, -18}, {13, 5, 80}, {.09f, .13f, .15f, 1});
    box(static_, {65, 2.25f, -18}, {13, .2f, 80}, iron);
    for (int i = 0; i < 24; ++i) {
        float x = 62.f + (i % 2) * 6, z = -46.f + (i / 2) * 5;
        box(static_,
            {x, 4.1f, z},
            {5.4f, 3.4f, 4.7f},
            i % 3 ? core::Vec4{.22f, .25f, .23f, 1} : core::Vec4{.40f, .18f, .10f, 1});
    }
    box(static_, {65, 7, -52}, {11, 10, 8}, {.46f, .49f, .43f, 1});
    box(static_, {65, 10, -47.9f}, {9, 1, .06f}, {.10f, .19f, .20f, 1});
    for (int i = 0; i < 18; ++i) {
        float x = -80 + i * 12.f;
        box(static_, {x, 4, -75}, {8, float(5 + i % 4 * 3), 12}, {.18f, .23f, .25f, 1});
        rod(static_, {x, 0, -78}, {x, 18.f + i % 3 * 5, -78}, .3f, iron);
    }
}

void Renderer::actors(const Game& g)
{
    dynamic_.clear();
    for (const auto& r : g.relays) {
        const auto p = r.position;
        const core::Vec4 signal =
            r.cut ? core::Vec4{.08f, .65f, .38f, 3} : core::Vec4{1, .19f, .035f, 3};
        box(dynamic_, p + core::Vec3{0, .08f, 0}, {1.05f, .16f, .9f}, dark);
        box(dynamic_, p + core::Vec3{0, .7f, 0}, {.58f, 1.2f, .48f}, iron);
        box(dynamic_, p + core::Vec3{0, 1, .25f}, {.43f, .27f, .025f}, dark);
        for (int i = 0; i < 4; ++i)
            box(dynamic_,
                p + core::Vec3{-.14f + i * .095f, 1, .269f},
                {.047f, .08f + .07f * std::sin(g.elapsed * 4 + i), .012f},
                signal);
        for (float x : {-.18f, .18f})
            sphere(dynamic_, p + core::Vec3{x, .62f, .255f}, {.05f, .05f, .018f}, signal);
        rod(dynamic_, p + core::Vec3{.17f, 1.25f, 0}, p + core::Vec3{.17f, 2.15f, 0}, .016f, iron);
        sphere(dynamic_, p + core::Vec3{.17f, 2.16f, 0}, {.08f, .08f, .08f}, signal);
        for (int i = 0; i < 5; ++i)
            box(dynamic_, p + core::Vec3{0, .28f + i * .045f, .246f}, {.38f, .018f, .016f}, dark);
    }
    if (g.cutCount() == 3)
        for (int i = 0; i < 4; ++i) {
            auto p = g.level().extraction
                + core::Vec3{float((i & 1) * 3 - 1.5f), .03f, float((i >> 1) * 3 - 1.5f)};
            box(dynamic_, p, {.5f, .06f, .5f}, {.05f, .8f, .55f, 3});
        }
    for (const auto& e : g.enemies)
        if (e.alive()) {
            const auto p = e.position;
            const float c = std::cos(e.yaw), s = std::sin(e.yaw);
            auto point = [&](core::Vec3 v) {
                return p + core::Vec3{v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
            };
            auto part = [&](core::Vec3 v, core::Vec3 size, core::Vec4 color) {
                box(dynamic_, point(v), size, color, e.yaw);
            };
            const core::Vec4 body = e.hurt > 0 ? core::Vec4{.66f, .24f, .08f, 1}
                                               : core::Vec4{.32f, .36f, .32f, 1},
                             red{1, .07f, .015f, 3};
            if (e.kind == EnemyKind::Gull) {
                sphere(dynamic_, p, {.40f, .35f, .7f}, body);
                part({0, .10f, .35f}, {.25f, .16f, .28f}, iron);
                sphere(dynamic_, point({0, .10f, .51f}), {.12f, .08f, .04f}, red);
                for (float side : {-1.f, 1.f}) {
                    const float flap = std::sin(g.elapsed * 14 + p.x) * .18f;
                    rod(dynamic_,
                        point({side * .16f, .04f, 0}),
                        point({side * .70f, flap, -.06f}),
                        .045f,
                        iron);
                    rod(dynamic_,
                        point({side * .70f, flap, -.06f}),
                        point({side * 1.25f, flap - .12f, -.27f}),
                        .025f,
                        iron);
                    for (int j = 0; j < 5; ++j)
                        part({side * (.35f + j * .17f), flap - .02f, -.10f - j * .02f},
                            {.18f, .035f, .47f - j * .05f},
                            body);
                    rod(dynamic_,
                        point({side * .32f, -.09f, -.15f}),
                        point({side * .32f, -.09f, .15f}),
                        .14f,
                        dark);
                    sphere(dynamic_,
                        point({side * .32f, -.09f, .16f}),
                        {.14f, .14f, .025f},
                        {.8f, .38f, .06f, 3});
                }
                part({0, 0, -.47f}, {.35f, .04f, .35f}, iron);
            } else {
                part({0, .70f, 0}, {.48f, .38f, 1.02f}, body);
                part({0, .91f, -.12f}, {.34f, .10f, .62f}, iron);
                part({0, .90f, .57f}, {.40f, .32f, .43f}, body);
                part({0, .83f, .81f}, {.30f, .14f, .17f}, dark);
                for (float x : {-.12f, .12f}) {
                    sphere(dynamic_, point({x, .97f, .80f}), {.065f, .055f, .025f}, red);
                    part({x, 1.13f, .50f}, {.065f, .20f, .10f}, iron);
                }
                rod(dynamic_, point({0, .75f, -.54f}), point({0, 1.05f, -.86f}), .035f, iron);
                for (int j = 0; j < 4; ++j) {
                    float x = (j & 1) ? .30f : -.30f, z = (j & 2) ? .36f : -.36f;
                    float gait =
                        std::sin(g.elapsed * 12 + (j == 0 || j == 3 ? 0 : 3.14159f)) * .16f;
                    const auto hip = point({x, .68f, z}), knee = point({x * 1.16f, .34f, z + gait}),
                               foot = point({x, .08f, z - gait * .8f});
                    sphere(dynamic_, hip, {.15f, .15f, .15f}, iron);
                    rod(dynamic_, hip, knee, .055f, body);
                    sphere(dynamic_, knee, {.12f, .12f, .12f}, dark);
                    rod(dynamic_, knee, foot, .045f, iron);
                    box(dynamic_, foot, {.17f, .09f, .24f}, dark, e.yaw);
                }
            }
        }
    for (const auto& effect : g.effects)
        if (effect.age < .7f) {
            const float t = effect.age;
            if (t < .045f) {
                const float length = core::length(effect.impact - effect.origin);
                auto start = effect.origin + core::scale(effect.direction, std::min(length, .9f));
                rod(dynamic_, start, effect.impact, .008f, {1, .57f, .16f, 3});
            }
            if (t < .22f)
                for (int i = 0; i < 5; ++i) {
                    float angle = i * 2.39996f + effect.serial;
                    auto p = effect.impact
                        + core::Vec3{std::cos(angle) * t * 2.2f,
                            t * (1.5f + i * .2f) - t * t * 8,
                            std::sin(angle) * t * 2.2f};
                    box(dynamic_, p, {.016f, .016f, .016f}, {1, .36f, .06f, 3});
                }
            const auto right = core::normalize(core::cross(effect.direction, core::Vec3{0, 1, 0}));
            auto shell = effect.origin + core::scale(right, .22f + t * 2.5f)
                + core::scale(effect.direction, .25f)
                + core::Vec3{0, -.14f + t * 1.7f - 4.9f * t * t, 0};
            rod(dynamic_,
                shell,
                shell + core::Vec3{.027f * std::cos(t * 25), .027f * std::sin(t * 25), .009f},
                .005f,
                {.64f, .43f, .14f, 1});
        }
    for (int i = 0; i < 130; ++i) {
        float x = g.position.x - 14 + std::fmod(i * 7.13f, 28.f),
              z = g.position.z - 14 + std::fmod(i * 3.79f, 28.f),
              y = std::fmod(12.f - std::fmod(g.elapsed * 8 + i * .31f, 12.f), 12.f);
        rod(dynamic_, {x, y, z}, {x - .04f, y + .30f, z - .015f}, .003f, {.28f, .37f, .39f, 1});
    }
}

void Renderer::weapon(const Game& g)
{
    weapon_.clear();
    const core::Vec4 black{.026f, .031f, .032f, 1}, metal{.16f, .18f, .17f, 1},
        polymer{.07f, .075f, .064f, 1}, tan{.31f, .25f, .15f, 1}, glove{.15f, .18f, .14f, 1};
    const float a = g.ads * g.ads * g.ads * (g.ads * (g.ads * 6 - 15) + 10);
    const float reload = g.reloadTimer > 0
        ? std::sin(std::min(1.f, g.reloadAge / g.reloadDuration) * 3.14159265f)
        : 0;
    const float kick = std::min(.035f, g.recoil * 1.4f),
                bob = std::min(1.f, g.speed / 3.8f) * (1 - a * .85f);
    core::Vec3 base{.118f * (1 - a) - g.swayX * .20f + std::sin(g.stride * 3.14159f) * .006f * bob,
        -.122f * (1 - a) - .085f * a + std::sin(g.stride * 6.28318f) * .0042f * bob - reload * .07f
            - g.landing * .08f,
        .315f * (1 - a) + .24f * a - kick};
    const float magDrop = g.reloadTimer > 0 ? std::clamp((g.reloadAge - .47f) / .24f, 0.f, 1.f)
            * (1 - std::clamp((g.reloadAge - 1.1f) / .245f, 0.f, 1.f))
                                            : 0;
    const float melee = std::max(0.f, 1 - g.meleeAge / .42f);
    base.z += std::sin(melee * 3.14159f) * .16f;
    box(weapon_, {0, .005f, 0}, {.052f, .065f, .225f}, black);
    box(weapon_, {0, -.035f, -.018f}, {.048f, .035f, .19f}, polymer);
    box(weapon_, {0, .005f, .215f}, {.048f, .056f, .22f}, black);
    for (float side : {-1.f, 1.f})
        for (int i = 0; i < 8; ++i) {
            box(weapon_, {side * .0245f, .008f, .132f + i * .021f}, {.004f, .023f, .012f}, dark);
            box(weapon_, {side * .026f, -.019f, .133f + i * .021f}, {.004f, .004f, .014f}, metal);
        }
    rod(weapon_, {0, .009f, .31f}, {0, .009f, .43f}, .011f, metal);
    rod(weapon_, {0, .009f, .42f}, {0, .009f, .465f}, .014f, black);
    rod(weapon_, {0, .009f, .465f}, {0, .009f, .468f}, .0075f, dark);
    box(weapon_, {0, .041f, .11f}, {.024f, .012f, .43f}, metal);
    for (int i = 0; i < 35; ++i)
        box(weapon_, {0, .049f, -.095f + i * .012f}, {.027f, .004f, .005f}, black);
    // Stock, slotted cheek rest, buffer tube and rubber butt plate.
    rod(weapon_, {0, .002f, -.12f}, {0, .002f, -.265f}, .016f, metal);
    box(weapon_, {0, .009f, -.195f}, {.049f, .052f, .13f}, polymer);
    box(weapon_, {0, -.025f, -.261f}, {.055f, .115f, .018f}, dark);
    for (float x : {-.025f, .025f})
        box(weapon_, {x, .005f, -.19f}, {.002f, .013f, .07f}, dark);
    box(weapon_, {0, -.089f, -.069f}, {.035f, .09f, .043f}, polymer, .13f);
    box(weapon_, {0, -.061f, .005f}, {.033f, .006f, .068f}, metal);
    box(weapon_, {0, -.043f, .035f}, {.033f, .033f, .007f}, metal);
    box(weapon_, {.027f, -.011f, -.021f}, {.004f, .007f, .036f}, metal);
    sphere(weapon_, {.027f, -.013f, -.035f}, {.012f, .012f, .006f}, metal);
    // Magazine leaves the well at .47 s, returns at 1.345 s, followed by bolt rack on an empty reload.
    const float magY = -.12f - magDrop * .20f, magZ = .052f - magDrop * .05f;
    box(weapon_, {0, magY, magZ}, {.039f, .15f, .055f}, tan);
    box(weapon_, {0, magY - .079f, magZ}, {.044f, .012f, .06f}, black);
    for (int i = 0; i < 6; ++i)
        for (float x : {-.020f, .020f})
            box(weapon_, {x, magY - .055f + i * .021f, magZ}, {.002f, .007f, .048f}, dark);
    // Open optic housing: aperture remains unobstructed during ADS.
    box(weapon_, {0, .059f, -.015f}, {.046f, .015f, .072f}, black);
    for (float x : {-.024f, .024f})
        box(weapon_, {x, .086f, -.010f}, {.009f, .045f, .044f}, metal);
    box(weapon_, {0, .111f, -.010f}, {.055f, .009f, .044f}, metal);
    sphere(weapon_, {0, .085f, .014f}, {.0018f, .0018f, .0018f}, {1, .08f, .025f, 3});
    rod(weapon_, {.028f, .074f, -.02f}, {.039f, .074f, -.02f}, .012f, metal);
    // Bolt and ejection port move through the firing cycle and empty rack sequence.
    float bolt = g.muzzle > 0 ? std::sin((.06f - g.muzzle) / .06f * 3.14159f) * .035f : 0;
    if (g.emptyReload && g.reloadTimer > 0 && g.reloadAge > 2.02f && g.reloadAge < 2.66f)
        bolt = .04f * std::sin((g.reloadAge - 2.02f) / .64f * 3.14159f);
    box(weapon_, {.027f, .013f, -.015f}, {.003f, .025f, .071f}, dark);
    box(weapon_, {.029f, .014f, -.015f - bolt}, {.004f, .016f, .048f}, metal);
    // Supporting hand, trigger hand, fabric cuffs and individual curled fingers.
    sphere(weapon_, {-.043f, -.044f, .198f}, {.075f, .068f, .11f}, glove);
    rod(weapon_, {-.055f, -.055f, .18f}, {-.15f, -.16f, .10f}, .039f, glove);
    sphere(weapon_, {.012f, -.089f, -.072f}, {.065f, .083f, .061f}, glove);
    rod(weapon_, {.02f, -.12f, -.08f}, {.10f, -.24f, -.13f}, .04f, glove);
    for (int i = 0; i < 4; ++i) {
        rod(weapon_,
            {-.037f, -.038f, .16f + i * .018f},
            {.008f, -.035f, .166f + i * .018f},
            .009f,
            glove);
        rod(weapon_,
            {.027f, -.061f - i * .015f, -.09f},
            {-.013f, -.068f - i * .015f, -.09f},
            .008f,
            glove);
    }
    sphere(weapon_, {-.012f, -.047f, .145f}, {.026f, .032f, .065f}, glove);
    if (magDrop > 0) {
        rod(weapon_, {-.12f, -.2f, .08f}, {-.025f, magY - .02f, magZ}, .032f, glove);
        sphere(weapon_, {-.025f, magY, magZ}, {.06f, .06f, .07f}, glove);
    }
    if (g.muzzle > 0) {
        const float scale = g.muzzle / .06f;
        sphere(weapon_,
            {0, .009f, .49f},
            {.035f * scale, .035f * scale, .08f * scale},
            {1, .45f, .045f, 3});
        box(weapon_, {0, .009f, .49f}, {.09f * scale, .006f, .025f}, {1, .63f, .15f, 3});
    }
    const auto rotation = core::Quat::fromYawPitchRoll(g.sprint * 35 + reload * 12 - g.swayX * 45,
        2 * (1 - a) + reload * 26 - kick * 180,
        -2 * (1 - a) + g.sprint * 15 - reload * 46);
    for (auto& v : weapon_) {
        v.position = base + core::rotate(rotation, v.position);
        v.normal = core::rotate(rotation, v.normal);
    }
}

void Renderer::shadow(rhi::CommandEncoder& encoder, const core::Mat4& light)
{
    if (shadowColor_->state() != rhi::ResourceState::ColorAttachment)
        check(encoder.transition(
            *shadowColor_, shadowColor_->state(), rhi::ResourceState::ColorAttachment));
    if (shadowDepth_->state() != rhi::ResourceState::DepthAttachment)
        check(encoder.transition(
            *shadowDepth_, shadowDepth_->state(), rhi::ResourceState::DepthAttachment));
    rhi::RenderPassDesc desc;
    desc.label = "Jimao.SunShadow.RG16";
    desc.colorAttachments.push_back({"Jimao.ShadowRG16",
        shadowColor_->id(),
        rhi::TextureFormat::Rgba8Unorm,
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store});
    desc.colorAttachments[0].clearColor = {1, 1, 0, 1};
    desc.hasDepthStencilAttachment = true;
    desc.depthStencilAttachment.target = shadowDepth_->id();
    desc.depthStencilAttachment.format = rhi::TextureFormat::D32Float;
    desc.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Clear;
    desc.depthStencilAttachment.depthStoreOp = rhi::StoreOp::Store;
    auto pass = encoder.beginRenderPass(desc);
    need(bool(pass), "JIMAO-SHADOW-PASS");
    check(pass.value()->setPipeline(*shadow_));
    check(pass.value()->pushConstants(
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, sizeof(light), &light));
    check(pass.value()->bindVertexBuffer(0, *staticBuffer_, 0));
    check(pass.value()->draw(unsigned(static_.size()), 1, 0, 0));
    check(pass.value()->bindVertexBuffer(0, *dynamicBuffer_, 0));
    check(pass.value()->draw(unsigned(dynamic_.size()), 1, 0, 0));
    check(pass.value()->end());
    check(encoder.transition(
        *shadowColor_, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead));
}

void Renderer::pass(rhi::CommandEncoder& encoder,
    rhi::GpuTexture& target,
    bool clearDepth,
    const rhi::RenderPipeline& pipeline,
    const rhi::GpuBuffer& buffer,
    unsigned count,
    const void* push,
    unsigned bytes)
{
    rhi::RenderPassDesc desc;
    desc.label = clearDepth ? "Jimao.Viewmodel" : "Jimao.Harbor";
    desc.colorAttachments.push_back({"Jimao.Color",
        target.id(),
        system_.colorFormat(),
        rhi::LoadOp::Load,
        rhi::StoreOp::Store});
    desc.hasDepthStencilAttachment = true;
    desc.depthStencilAttachment.target = depth_->id();
    desc.depthStencilAttachment.format = rhi::TextureFormat::D32Float;
    desc.depthStencilAttachment.depthLoadOp = clearDepth ? rhi::LoadOp::Clear : rhi::LoadOp::Load;
    desc.depthStencilAttachment.depthStoreOp = rhi::StoreOp::Store;
    auto pass = encoder.beginRenderPass(desc);
    need(bool(pass), "JIMAO-WORLD-PASS");
    check(pass.value()->setPipeline(pipeline));
    check(pass.value()->bindDescriptorSet(0, *shadowSet_));
    check(pass.value()->bindVertexBuffer(0, buffer, 0));
    check(pass.value()->pushConstants(
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, bytes, push));
    check(pass.value()->draw(count, 1, 0, 0));
    check(pass.value()->end());
}

void Renderer::draw(const Game& g)
{
    if (completion_ && !completion_->completed())
        return;
    command_.reset();
    encoder_.reset();
    completion_.reset();
    actors(g);
    weapon(g);
    check(device_.writeBuffer(*dynamicBuffer_, dynamic_.data(), dynamic_.size() * sizeof(Vertex)));
    check(device_.writeBuffer(*weaponBuffer_, weapon_.data(), weapon_.size() * sizeof(Vertex)));
    rhi::CommandEncoderDesc recording{"Jimao.WebGPU.Prototype/1"};
    // Prototype admission counts each retained reference, including repeated attachments/bindings.
    const auto extent = system_.extent();
    const std::uint64_t retainedReferences = 2ull * maxStaticVertices * sizeof(Vertex)
        + 2ull * maxDynamicVertices * sizeof(Vertex) + maxWeaponVertices * sizeof(Vertex)
        + 16ull * extent.width * extent.height * 4 + 12ull * shadowSize * shadowSize * 4 + 4096;
    recording.prototypeBatch =
        rhi::PrototypeCommandBatchBudget{rhi::PrototypeCommandBatchContract::version,
            true,
            128,
            4 * 1024 * 1024,
            retainedReferences,
            10000000000ull};
    auto objectCreation3 = device_.createCommandEncoder(recording);
    encoder_ = (objectCreation3 ? std::move(objectCreation3).takeValue()
                                : decltype(std::move(objectCreation3).takeValue()){});
    need(bool(encoder_), "JIMAO-COMMAND-ENCODER");
    auto frame = system_.swapchain()->acquireNextFrame();
    check(frame);
    auto image = system_.swapchain()->acquiredImage(frame);
    check(image);
    auto& target = *image.texture;
    check(encoder_->transition(target, target.state(), rhi::ResourceState::ColorAttachment));
    if (depth_->state() != rhi::ResourceState::DepthAttachment)
        check(encoder_->transition(*depth_, depth_->state(), rhi::ResourceState::DepthAttachment));
    auto forward = g.forward(), right = core::normalize(core::cross(forward, core::Vec3{0, 1, 0})),
         up = core::cross(right, forward);
    const float roll = -g.swayX * .15f + std::sin(g.stride * 3.14159f) * .002f * g.speed;
    const auto cameraRotation = core::Quat::fromAxisAngle(forward, roll);
    right = core::rotate(cameraRotation, right);
    up = core::rotate(cameraRotation, up);
    float fov = g.fov, tangent = std::tan(fov * 3.14159265f / 360.f);
    auto lightProjection = core::orthographicRightHanded(60, 60, .1f, 180);
    rhi::semantics::applyProjectionYConvention(lightProjection.m.data(), device_.backend());
    const auto lightDirection = core::normalize(core::Vec3{.916f, .225f, .331f});
    const auto light = core::multiply(
        lightProjection, core::lookAtRightHanded(core::scale(lightDirection, 90), {0, 0, 0}));
    shadow(*encoder_, light);

    struct Sky {
        core::Vec4 right, up, forward;
    };

    const auto e = system_.extent();
    const auto r = core::scale(right, tangent * e.width / e.height), u = core::scale(up, tangent);
    Sky sky{{r.x, r.y, r.z, 0}, {u.x, u.y, u.z, 0}, {forward.x, forward.y, forward.z, g.elapsed}};
    rhi::RenderPassDesc desc;
    desc.label = "Jimao.Sunset";
    desc.colorAttachments.push_back({"Jimao.Color",
        target.id(),
        system_.colorFormat(),
        rhi::LoadOp::Clear,
        rhi::StoreOp::Store});
    desc.hasDepthStencilAttachment = true;
    desc.depthStencilAttachment.target = depth_->id();
    desc.depthStencilAttachment.format = rhi::TextureFormat::D32Float;
    desc.depthStencilAttachment.depthLoadOp = rhi::LoadOp::Clear;
    desc.depthStencilAttachment.depthStoreOp = rhi::StoreOp::Store;
    // Sky has no depth state, so clear depth in a separate empty pass.
    auto clear = encoder_->beginRenderPass(desc);
    need(bool(clear), "JIMAO-CLEAR-PASS");
    check(clear.value()->end());
    desc.hasDepthStencilAttachment = false;
    desc.colorAttachments[0].loadOp = rhi::LoadOp::Load;
    auto skyPass = encoder_->beginRenderPass(desc);
    need(bool(skyPass), "JIMAO-SKY-PASS");
    check(skyPass.value()->setPipeline(*sky_));
    check(skyPass.value()->bindVertexBuffer(0, *skyBuffer_, 0));
    check(skyPass.value()->pushConstants(
        rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment, 0, sizeof(sky), &sky));
    check(skyPass.value()->draw(6, 1, 0, 0));
    check(skyPass.value()->end());
    auto projection = core::perspectiveRightHanded(fov, float(e.width) / e.height, .06f, 350);
    rhi::semantics::applyProjectionYConvention(projection.m.data(), device_.backend());
    auto eye = g.eye();
    Constants constants{core::multiply(projection, core::lookAtRightHanded(eye, eye + forward, up)),
        light,
        {eye.x, eye.y, eye.z, g.elapsed},
        {1.f / shadowSize,
            120.f / (shadowSize * 180.f),
            1,
            rhi::semantics::textureUvYTransformForBackend(device_.backend())
                    == rhi::semantics::TextureUvYTransform::Inverted
                ? 1.f
                : 0.f}};
    viewProjection_ = constants.viewProjection;
    pass(*encoder_,
        target,
        false,
        *world_,
        *staticBuffer_,
        unsigned(static_.size()),
        &constants,
        sizeof(constants));
    pass(*encoder_,
        target,
        false,
        *world_,
        *dynamicBuffer_,
        unsigned(dynamic_.size()),
        &constants,
        sizeof(constants));
    projection = core::perspective(54, float(e.width) / e.height, .025f, 10);
    rhi::semantics::applyProjectionYConvention(projection.m.data(), device_.backend());
    constants.viewProjection = projection;
    constants.eyeTime = {0, 0, 0, g.elapsed};
    constants.settings.z = 0;
    if (g.phase == Phase::Playing)
        pass(*encoder_,
            target,
            true,
            *world_,
            *weaponBuffer_,
            unsigned(weapon_.size()),
            &constants,
            sizeof(constants));
    check(encoder_->transition(
        target, rhi::ResourceState::ColorAttachment, rhi::ResourceState::Present));
    auto finished = encoder_->finish();
    finished.status().requireSuccess();
    command_ = std::move(finished).takeValue();
    const auto submitted = device_.queue().submit(*command_);
    if (submitted.accepted())
        completion_ = submitted.completion();
    check(submitted);
    check(system_.swapchain()->present(frame, {completion_}));
    ++frames;
}

core::Vec3 Renderer::marker(core::Vec3 point) const
{
    const auto p = core::transformHomogeneous(viewProjection_, {point.x, point.y, point.z, 1});
    if (p.w <= .01f)
        return {-1, -1, 0};
    return {p.x / p.w * .5f + .5f, .5f - p.y / p.w * .5f, 1};
}
} // namespace arp::jimao
