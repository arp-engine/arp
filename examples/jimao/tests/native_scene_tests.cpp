#include "fixtures/native_scene_fixture.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace arp;
using namespace arp::jimao::native;

namespace {
template <class F> void rejects(std::string_view id, F&& function)
{
    bool rejected = false;
    try {
        function();
    } catch (const std::exception& e) {
        rejected = e.what() == id;
        if (!rejected)
            std::fprintf(
                stderr, "expected %.*s, received %s\n", int(id.size()), id.data(), e.what());
    }
    if (!rejected)
        std::fprintf(stderr, "missing expected diagnostic %.*s\n", int(id.size()), id.data());
    assert(rejected);
}

void unit()
{
    {
        SourceSceneBuilder builder(256, {16, 16, 8, 10000, 1024 * 1024, {}, {}, 10000, true});
        SourceProp prop;
        PropPart part;
        part.mesh = SourceGeometryFactory({1000, 6000}).box(1, 1, 1);
        part.colors.assign(part.mesh.vertices.size(), {1, 1, 1});
        part.material.emission = PropEmission{0xffffff, 1};
        prop.parts.push_back(std::move(part));
        builder.add(prop);
        builder.add(prop, {2, 0, 0});
        prop.articulations.push_back({1, {}, {}});
        prop.parts[0].group = 1;
        const auto moving = builder.add(prop, {4, 0, 0});
        builder.compactStatic();
        assert(builder.data().buckets.size() == 2);
        const float before = builder.data().buckets[1].vertices[0];
        builder.compactStatic();
        builder.pose(moving, 1, {}, {3, 0, 0});
        assert(builder.data().buckets.size() == 2);
        assert(std::abs(builder.data().buckets[1].vertices[0] - before - 3) < 1e-5f);
    }
    jimao::test::NativeSceneFixture fixture;
    const auto original = fixture.data();
    original.validate();
    auto invalid = original;
    invalid.textures[0].byteCount = 1;
    rejects("JIMAO-SCENE-TEXTURE-PAYLOAD", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.recipes.push_back(invalid.recipes[0]);
    rejects("JIMAO-SCENE-DUPLICATE-PRODUCER", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.recipes.pop_back();
    rejects("JIMAO-SCENE-MISSING-PRODUCER", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.materials[0].textures[0] = unsigned(invalid.textures.size());
    rejects("JIMAO-SCENE-MATERIAL-BINDING", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.buckets[0].count = invalid.buckets[0].capacity + 3;
    rejects("JIMAO-SCENE-BUCKET", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.buckets[0].view = true;
    rejects("JIMAO-SCENE-VIEW-ORDER", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.interior.cameras[0].viewport[0] = 384;
    rejects("JIMAO-SCENE-ENVIRONMENT-CAMERA", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.camera[38] = std::numeric_limits<float>::quiet_NaN();
    rejects("JIMAO-SCENE-NONFINITE", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.reflection[55] = .5f;
    rejects("JIMAO-SCENE-REFLECTION-ACTIVE", [&] {
        invalid.validate();
    });
    invalid = original;
    invalid.reflection[56] += 1;
    rejects("JIMAO-SCENE-REFLECTION-EXTENT", [&] {
        invalid.validate();
    });
    SourceSceneBuilder tiny(32, {3, 1, 1, 100000, 1024 * 1024});
    SourcePropFactory props({200000, 1000000}, 256);
    rejects("JIMAO-SCENE-TEXTURE-BUDGET", [&] {
        tiny.add(props.build("catwalk"));
    });
    const auto& noise = original.textures[original.noiseTexture];
    std::uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < noise.byteCount; ++i)
        hash = (hash ^ static_cast<const std::uint8_t*>(noise.pixels)[i]) * 16777619u;
    std::printf("native source noise FNV1a=%08x\n", hash);
    assert(noise.width == 256 && noise.height == 256 && noise.repeat && !noise.materialMipmaps);
    const auto& vertex = original.buckets.front();
    assert(vertex.vertices && vertex.count);
    // Source local attributes and axes must survive part and scene transforms.
    const auto prop = props.build("jersey_barrier");
    SourceSceneBuilder placement(32, {32, 16, 32, 100000, 4 * 1024 * 1024});
    placement.add(prop, {2, 3, 4}, .5f);
    const auto* v = placement.data().buckets[0].vertices;
    const auto index = prop.parts[0].mesh.indices.empty() ? 0 : prop.parts[0].mesh.indices[0];
    assert(v[12] == prop.parts[0].mesh.vertices[index].position[0]);
    assert(v[15] == prop.parts[0].mesh.vertices[index].normal[0]);
    assert(std::abs(v[18] - std::cos(.5f)) < 1e-6f);
    assert(std::abs(v[20] + std::sin(.5f)) < 1e-6f);
    const SourceGroundFactory ground({32 * 32, 32 * 32 * 16});
    const SourceGeometryFactory geometry({200000, 1000000});
    auto badDetail = ground.detail(32);
    badDetail.normal.semantic = GroundImageSemantic::Detail;
    rejects("JIMAO-SCENE-GROUND-DETAIL", [&] {
        placement.addSea(geometry, std::move(badDetail));
    });
    badDetail = ground.detail(32);
    badDetail.normal.repeat = false;
    rejects("JIMAO-SCENE-GROUND-DETAIL", [&] {
        placement.addSea(geometry, std::move(badDetail));
    });
    badDetail = ground.detail(32);
    badDetail.detail.pixels.pop_back();
    rejects("JIMAO-SCENE-GROUND-DETAIL", [&] {
        placement.addSea(geometry, std::move(badDetail));
    });
    SourceSceneBuilder mixed(32, {64, 32, 64, 500000, 8 * 1024 * 1024});
    mixed.addSea(geometry, ground.detail(32));
    mixed.add(prop);
    mixed.add(prop);
    assert(mixed.data().materials.size() > 1);
    assert(
        mixed.data().buckets[1].material == mixed.data().buckets[1 + prop.parts.size()].material);
    const auto& sea = mixed.data().materials[0];
    assert(sea.payload == SourceMaterialFactory::sea().payload);
    assert(sea.pipelineState == (4u | 8u | (1u << 9) | (1u << 17)));
    for (unsigned slot : {2u, 3u}) {
        const auto& image = mixed.data().textures[sea.textures[slot]];
        assert(!image.srgb && image.repeat && !image.generated && image.materialMipmaps);
    }
    assert(!mixed.data().buckets[0].planar && !mixed.data().buckets[0].castShadow
        && mixed.data().buckets[0].receiveShadow);
    // Typed test image supplies payload coverage; real road raster pixels have
    // their separate browser differential oracle.
    GroundImage marks{GroundImageSemantic::RoadMarks, 32, false};
    marks.pixels.resize(32 * 32 * 4, 255);
    auto badMask = ground.mask(32);
    badMask.repeat = true;
    rejects("JIMAO-SCENE-GROUND-IMAGE", [&] {
        mixed.addApron(geometry, std::move(badMask), marks, ground.detail(32));
    });
    mixed.addApron(geometry, ground.mask(32), marks, ground.detail(32));
    const auto& apron = mixed.data().materials.back();
    assert(apron.payload == SourceMaterialFactory::apron(32, 32).payload);
    for (unsigned slot = 0; slot < 4; ++slot) {
        const auto& texture = mixed.data().textures[apron.textures[slot]];
        assert(texture.repeat == (slot >= 2) && !texture.srgb && texture.materialMipmaps);
    }
    mixed.addQuaySkirt(geometry);
    assert(mixed.data().materials.back().payload == SourceMaterialFactory::quaySkirt().payload);
    std::puts("PASS native scene: typed bindings, budgets, local/world ABI, negative contracts");
}

void smoke()
{
    jimao::test::NativeSceneFixture fixture;
    const auto* camera = fixture.data().camera.data();
    const auto* material = fixture.data().materials.data();
    const auto* vertices = fixture.data().buckets.front().vertices;
    for (unsigned frame = 0; frame < 120; ++frame) {
        fixture.step();
        fixture.data().validate();
        assert(fixture.data().camera.data() == camera && fixture.data().materials.data() == material
            && fixture.data().buckets.front().vertices == vertices);
    }
    std::printf("PASS native scene hidden CPU smoke: 120 frames, %u buckets, %u materials\n",
        unsigned(fixture.data().buckets.size()),
        unsigned(fixture.data().materials.size()));
}

void oracle()
{
    SourceSceneBuilder builder(32, {3, 1, 1, 3, 1024 * 1024});
    const auto& texture = builder.data().textures[builder.data().noiseTexture];
    std::uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < texture.byteCount; ++i)
        hash = (hash ^ static_cast<const std::uint8_t*>(texture.pixels)[i]) * 16777619u;
    std::cout << hash << '\n' << std::setprecision(9);
    SourceFrameBuilder frames({-41, -.2f, -33}, {37, 32, 31}, {-41, -3, -64}, {72, 36, 34});
    SourceSceneData scene;
    for (unsigned i = 0; i < 24; ++i) {
        SourceFrameInput f;
        f.eye = {float(int(i) - 12) * .25f, 1.5f + float(i % 4), float(i % 7)};
        f.focus = f.eye + core::Vec3{float(int(i % 5) - 2) * .25f, -.25f, -1};
        f.time = float(i) * .125f;
        f.dt = .0125f + float(i % 3) * .005f;
        f.worldFov = 54 + float(i);
        f.viewFov = 44 + float(i % 9);
        f.width = 960 + i * 16;
        f.height = 540 + i * 8;
        f.fade = float(i % 5) * .125f;
        f.ads = float(i % 3) * .25f;
        f.flash = float(i % 4) * .25f;
        f.damage = float(i % 2) * .5f;
        frames.update(scene, f);
        for (auto v : scene.camera)
            std::cout << v << ' ';
        for (auto v : scene.post)
            std::cout << v << ' ';
        for (auto v : scene.shadow)
            std::cout << v << ' ';
        for (auto v : scene.lighting)
            std::cout << v << ' ';
        std::cout << '\n';
    }
}

void verticesOracle()
{
    std::cout << std::setprecision(9);
    SourcePropFactory props({200000, 1000000}, 256);
    for (auto name : {"jersey_barrier",
             "bollard_post",
             "bollard_mooring",
             "catwalk",
             "fence_panel",
             "stairs_metal",
             "tire_stack",
             "traffic_cone",
             "sandbags"}) {
        SourceSceneBuilder builder(32, {128, 64, 512, 2000000, 32 * 1024 * 1024});
        builder.add(props.build(name, 7, true), {2, 3, 4}, .5f);
        const auto& data = builder.data();
        std::cout << data.materials.size();
        for (unsigned material = 0; material < data.materials.size(); ++material) {
            unsigned count = 0;
            for (const auto& bucket : data.buckets)
                if (bucket.material == material)
                    count += bucket.count;
            std::cout << ' ' << count;
            for (const auto& bucket : data.buckets)
                if (bucket.material == material)
                    for (unsigned i = 0; i < bucket.count * 24; ++i)
                        std::cout << ' ' << bucket.vertices[i];
        }
        std::cout << '\n';
    }
}

void seaOracle()
{
    const SourceGroundFactory ground({512 * 512, 512 * 512 * 16});
    const SourceGeometryFactory geometry({200000, 1000000});
    SourceSceneBuilder builder(32, {8, 1, 1, 200000, 8 * 1024 * 1024});
    builder.addSea(geometry, ground.detail(512));
    const auto& scene = builder.data();
    const auto& material = scene.materials[0];
    const auto& bucket = scene.buckets[0];
    std::cout << std::setprecision(9) << material.pipelineState << ' ' << bucket.count << ' '
              << bucket.planar << ' ' << bucket.castShadow << ' ' << bucket.receiveShadow << '\n';
    for (float value : material.payload)
        std::cout << value << ' ';
    std::cout << '\n';
    for (unsigned id : material.textures) {
        const auto& t = scene.textures[id];
        std::uint32_t hash = 2166136261u;
        for (unsigned i = 0; i < t.byteCount; ++i)
            hash = (hash ^ static_cast<const std::uint8_t*>(t.pixels)[i]) * 16777619u;
        std::cout << t.width << ' ' << t.height << ' ' << t.srgb << ' ' << t.repeat << ' '
                  << t.materialMipmaps << ' ' << hash << '\n';
    }
    for (unsigned i = 0; i < bucket.count * 24; ++i)
        std::cout << bucket.vertices[i] << ' ';
    std::cout << '\n';
}

void surfaceOracle()
{
    const SourceGroundFactory ground({32 * 32, 32 * 32 * 16});
    const SourceGeometryFactory geometry({200000, 1000000});
    SourceSceneBuilder builder(32, {8, 2, 2, 100, 1024 * 1024});
    // Test-only mark payload isolates slot binding from the separate Pb raster oracle.
    GroundImage marks{GroundImageSemantic::RoadMarks, 32, false};
    marks.pixels.resize(32 * 32 * 4, 255);
    builder.addApron(geometry, ground.mask(32), std::move(marks), ground.detail(32));
    builder.addQuaySkirt(geometry);
    std::cout << std::setprecision(9);
    const auto& scene = builder.data();
    for (const auto& bucket : scene.buckets) {
        const auto& material = scene.materials[bucket.material];
        std::cout << material.pipelineState << ' ' << bucket.count << ' ' << bucket.planar << ' '
                  << bucket.castShadow << ' ' << bucket.receiveShadow;
        for (float value : material.payload)
            std::cout << ' ' << value;
        for (unsigned id : material.textures) {
            const auto& texture = scene.textures[id];
            std::uint32_t hash = 2166136261u;
            for (unsigned i = 0; i < texture.byteCount; ++i)
                hash = (hash ^ static_cast<const std::uint8_t*>(texture.pixels)[i]) * 16777619u;
            std::cout << ' ' << texture.width << ' ' << texture.height << ' ' << texture.srgb << ' '
                      << texture.repeat << ' ' << texture.materialMipmaps << ' ' << hash;
        }
        for (unsigned i = 0; i < bucket.count * 24; ++i)
            std::cout << ' ' << bucket.vertices[i];
        std::cout << '\n';
    }
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "--oracle") {
            oracle();
            return 0;
        }
        if (mode == "--vertices") {
            verticesOracle();
            return 0;
        }
        if (mode == "--sea") {
            seaOracle();
            return 0;
        }
        if (mode == "--surfaces") {
            surfaceOracle();
            return 0;
        }
        if (mode != "--smoke")
            unit();
        if (mode != "--unit")
            smoke();
        std::puts("JIMAO_NATIVE_SCENE_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
        EM_ASM({if(typeof window!=='undefined')window.jimaoSceneResult=({success:true,originalJs:false});});
        // clang-format on
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
