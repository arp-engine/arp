#include "legacy_scene_data.h"

#include <cstring>
#include <emscripten.h>

namespace arp::jimao::test_reference {
void LegacySceneData::initialize()
{
    std::array<unsigned, 8> info{};
    // clang-format off
    EM_ASM({HEAPU32.set([ArpSource.textures.length,ArpSource.recipes.length,ArpSource.materials.length,ArpSource.buckets.length,ArpSource.noiseId,ArpSource.white,ArpSource.context.quality.shadow,Number(ArpSource.context.quality.name==='ultra'||!!ArpSource.context.params.shot)],$0/4);},info.data());
    // clang-format on
    data_.noiseTexture = info[4];
    data_.whiteTexture = info[5];
    data_.shadowSize = info[6];
    data_.updateShadowEveryFrame = info[7];
    for (unsigned i = 0; i < info[0]; ++i) {
        std::array<unsigned, 8> values{};
        // clang-format off
        EM_ASM({const t=ArpSource.textures[$0];HEAPU32.set([t.width,t.height,t.pointer,t.bytes,t.srgb,t.repeat,t.generated,ArpSource.materialMipRequired($0)],$1/4);},i,values.data());
        // clang-format on
        data_.textures.push_back({values[0],
            values[1],
            reinterpret_cast<const void*>(values[2]),
            values[3],
            bool(values[4]),
            bool(values[5]),
            bool(values[6]),
            bool(values[7])});
    }
    for (unsigned i = 0; i < info[1]; ++i) {
        std::array<unsigned, 5> values{};
        // clang-format off
        EM_ASM({const r=ArpSource.recipes[$0];HEAPU32.set([r.pointer,r.size,...r.ids],$1/4);},i,values.data());
        // clang-format on
        native::SceneRecipe recipe{};
        std::memcpy(recipe.push.data(), reinterpret_cast<const void*>(values[0]), 48);
        recipe.size = values[1];
        recipe.textures = {values[2], values[3], values[4]};
        data_.recipes.push_back(recipe);
    }
    data_.materials.resize(info[2]);
    for (unsigned i = 0; i < info[2]; ++i) {
        std::array<unsigned, 11> values{};
        // clang-format off
        EM_ASM({const m=ArpSource.materials[$0];HEAPU32.set([m.pointer,m.transparent,m.depthWrite,m.additive,...m.textures,m.effect,m.uniformPointer,m.pipelineState],$1/4);},i,values.data());
        // clang-format on
        auto& m = data_.materials[i];
        m.transparent = values[1];
        m.depthWrite = values[2];
        m.additive = values[3];
        m.textures = {values[4], values[5], values[6], values[7]};
        m.effect = values[8];
        m.pipelineState = values[10];
        materialPointers_.push_back(values[0]);
        effectPointers_.push_back(values[9]);
    }
    for (unsigned i = 0; i < info[3]; ++i) {
        std::array<unsigned, 6> values{};
        // clang-format off
        EM_ASM({const b=ArpSource.buckets[$0];HEAPU32.set([b.id,b.capacity,b.view,b.planar,b.castShadow,b.receiveShadow],$1/4);},i,values.data());
        // clang-format on
        data_.buckets.push_back({values[0],
            values[1],
            bool(values[2]),
            bool(values[3]),
            bool(values[4]),
            bool(values[5])});
    }
    // clang-format off
    EM_ASM({HEAPU32.set([ArpSource.cameraPointer,ArpSource.postPointer,ArpSource.shadowPointer,ArpSource.lightingPointer,ArpSource.reflectionPointer],$0/4);const s=ArpSource.planarExtent();HEAPU32.set([s.width,s.height],$1/4);},framePointers_.data(),data_.reflectionExtent.data());
    // clang-format on
    environment(false);
    environment(true);
    snapshot();
    data_.validate();
}

void LegacySceneData::environment(bool interior)
{
    auto& env = interior ? data_.interior : data_.exterior;
    std::array<unsigned, 3> counts{};
    // clang-format off
    EM_ASM({const e=$0?ArpSource.interiorEnvironment:({geometries:ArpSource.environmentGeometries,passes:ArpSource.environmentPasses,cameras:[]});HEAPU32.set([e.geometries.length,e.passes.length,e.cameras.length],$1/4);},interior,counts.data());
    // clang-format on
    env.geometry.resize(counts[0]);
    for (unsigned i = 0; i < counts[0]; ++i) {
        const unsigned pointer =
            // clang-format off
        EM_ASM_INT({const e=$0?ArpSource.interiorEnvironment.geometries:ArpSource.environmentGeometries;return e[$1].pointer;},interior,i);
        // clang-format on
        std::memcpy(env.geometry[i].vertices.data(),
            reinterpret_cast<const void*>(pointer),
            sizeof(native::EnvironmentLod));
    }
    for (unsigned i = 0; i < counts[1]; ++i) {
        std::array<unsigned, 7> values{};
        // clang-format off
        EM_ASM({const e=$0?ArpSource.interiorEnvironment.passes:ArpSource.environmentPasses;const p=e[$1];HEAPU32.set([p.geometry,p.pointer,p.target,...p.viewport],$2/4);},interior,i,values.data());
        // clang-format on
        native::EnvironmentBlurPass p{};
        p.geometry = values[0];
        p.target = values[2];
        std::copy(values.begin() + 3, values.end(), p.viewport.begin());
        std::memcpy(p.constants.data(), reinterpret_cast<const void*>(values[1]), 128);
        env.passes.push_back(p);
    }
    for (unsigned i = 0; i < counts[2]; ++i) {
        std::array<unsigned, 5> values{};
        // clang-format off
        EM_ASM({const c=ArpSource.interiorEnvironment.cameras[$0];HEAPU32.set([c.pointer,...c.viewport],$1/4);},i,values.data());
        // clang-format on
        native::EnvironmentCaptureCamera c{};
        std::copy(values.begin() + 1, values.end(), c.viewport.begin());
        std::memcpy(c.constants.data(), reinterpret_cast<const void*>(values[0]), 80);
        env.cameras.push_back(c);
    }
}

void LegacySceneData::step()
{
    // clang-format off
    EM_ASM({ArpSource.step();});
    // clang-format on
    snapshot();
}

void LegacySceneData::snapshot()
{
    for (unsigned i = 0; i < data_.materials.size(); ++i) {
        auto& m = data_.materials[i];
        std::memcpy(m.payload.data(), reinterpret_cast<const void*>(materialPointers_[i]), 128);
        if (m.effect)
            std::memcpy(
                m.effectUniforms.data(), reinterpret_cast<const void*>(effectPointers_[i]), 704);
    }
    for (unsigned i = 0; i < data_.buckets.size(); ++i) {
        std::array<unsigned, 3> values{};
        // clang-format off
        EM_ASM({const b=ArpSource.buckets[$0];HEAPU32.set([b.pointer,b.count,b.dirty],$1/4);},i,values.data());
        // clang-format on
        auto& b = data_.buckets[i];
        b.vertices = reinterpret_cast<const float*>(values[0]);
        b.count = values[1];
        b.dirty = values[2];
    }
    std::memcpy(data_.camera.data(), reinterpret_cast<const void*>(framePointers_[0]), 192);
    std::memcpy(data_.post.data(), reinterpret_cast<const void*>(framePointers_[1]), 512);
    std::memcpy(data_.shadow.data(), reinterpret_cast<const void*>(framePointers_[2]), 96);
    std::memcpy(data_.lighting.data(), reinterpret_cast<const void*>(framePointers_[3]), 256);
    std::memcpy(data_.reflection.data(), reinterpret_cast<const void*>(framePointers_[4]), 240);
}
} // namespace arp::jimao::test_reference
