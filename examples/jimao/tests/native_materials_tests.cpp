#include "../native/source_materials.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <limits>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

using namespace arp::jimao::native;

namespace {
template <class F> void rejects(F&& f)
{
    bool failed = false;
    try {
        f();
    } catch (const std::exception& e) {
        failed = std::string_view(e.what()).find("JIMAO-MATERIAL-") == 0;
    }
    assert(failed);
}

void unit()
{
    SourceMaterialFactory factory(1024);
    assert(SourceMaterialFactory::textureSets().size() == 29);
    assert(SourceMaterialFactory::materials().size() == 48);
    const auto corrugated = factory.recipe("corrugated");
    assert(corrugated.size == 512 && corrugated.push[6] == 12);
    assert(corrugated.push[8] > corrugated.push[9]);
    assert(corrugated.textures[0].srgb && !corrugated.textures[1].srgb);
    for (const auto& intent : corrugated.textures)
        assert(intent.repeat && intent.mipmaps && !intent.flipY);
    assert(SourceMaterialFactory(2048).recipe("asphalt").size == 2048);
    assert(SourceMaterialFactory(2048).recipe("concrete").size == 1024);
    assert(SourceMaterialFactory(1).recipe("fabric").size == 32);
    const auto glove = factory.build("glove_fabric");
    assert(glove.fx && glove.payload[22] == 1 && glove.depthWrite);
    const auto glass = factory.build("glass");
    assert(glass.transparent && !glass.depthWrite && !glass.fx && glass.payload[31] == 1.4f);
    MaterialOptions options;
    options.triplanar = true;
    options.scale = 2;
    options.interior = true;
    const auto chain = factory.build("chainlink", options);
    assert(chain.alphaCut && !chain.textureAlphaCut && chain.doubleSide && !chain.fx);
    assert(chain.payload[21] == 4 && chain.payload[25] == .12f && chain.payload[31] == -1);
    auto animated = glove;
    animated.update(.4f, .3f);
    assert(animated.payload[24] == .4f && animated.payload[27] == .3f);
    const auto before = animated.payload;
    rejects([&] {
        animated.update(.2f, std::numeric_limits<float>::quiet_NaN());
    });
    assert(animated.payload == before);
    rejects([] {
        SourceMaterialFactory bad(0);
    });
    rejects([&] {
        factory.build("unported");
    });
    rejects([&] {
        factory.recipe("unported");
    });
    rejects([&] {
        options.scale = 0;
        factory.build("chainlink", options);
    });
    rejects([&] {
        options.scale = 1;
        options.color = 0x1000000;
        factory.build("concrete", options);
    });
    rejects([] {
        SourceMaterialFactory::emissive(0xffffff, -1);
    });
    std::puts(
        "PASS native material unit: source catalog, channel intents, flags, fail-closed diagnostics");
}

void smoke()
{
    std::size_t count = 0;
    for (unsigned frame = 0; frame < 120; ++frame) {
        SourceMaterialFactory factory(frame < 60 ? 512 : 2048);
        MaterialOptions options;
        options.triplanar = frame % 2 == 0;
        options.interior = frame % 3 == 0;
        for (const auto& definition : SourceMaterialFactory::materials()) {
            const auto recipe = factory.recipe(definition.set);
            auto material = factory.build(definition.name, options);
            material.update(frame / 120.f, (119 - frame) / 120.f);
            for (auto value : material.payload)
                assert(std::isfinite(value));
            for (auto value : recipe.push)
                assert(std::isfinite(value));
            ++count;
        }
    }
    std::printf("PASS native material hidden CPU smoke: 120 frames, %zu instances\n", count);
}

void dump(const SourceMaterial& material)
{
    for (const auto value : material.payload)
        std::cout << value << ' ';
    std::cout << material.pipelineState << ' ' << material.options.vertexColors << ' '
              << material.transparent << ' ' << material.depthWrite << ' ' << material.doubleSide
              << ' ' << material.alphaCut << ' ' << material.textureAlphaCut << ' ' << material.fx
              << '\n';
}

void oracle()
{
    std::string operation, name;
    while (std::cin >> operation) {
        if (operation == "recipe") {
            unsigned resolution;
            std::cin >> name >> resolution;
            const auto r = SourceMaterialFactory(resolution).recipe(name);
            std::cout << r.size << ' ';
            for (auto value : r.push)
                std::cout << value << ' ';
            for (const auto intent : r.textures)
                std::cout << unsigned(intent.semantic) << ' ' << intent.srgb << ' ' << intent.repeat
                          << ' ' << intent.mipmaps << ' ' << intent.flipY << ' ';
            std::cout << '\n';
        } else if (operation == "material") {
            unsigned resolution, flags;
            long color;
            double scale;
            float wet, fade;
            std::cin >> name >> resolution >> flags >> scale >> color >> wet >> fade;
            MaterialOptions options;
            options.vertexColors = flags & 1;
            options.triplanar = flags & 2;
            options.doubleSide = flags & 4;
            options.interior = flags & 8;
            options.scale = scale;
            if (color >= 0)
                options.color = static_cast<std::uint32_t>(color);
            auto m = SourceMaterialFactory(resolution).build(name, options);
            m.update(wet, fade);
            dump(m);
        } else if (operation == "emissive") {
            unsigned color;
            double gain;
            std::cin >> color >> gain;
            dump(SourceMaterialFactory::emissive(color, gain));
        } else
            throw std::runtime_error("Unknown oracle operation");
    }
}
} // namespace

int main(int argc, char** argv)
{
    try {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "--oracle") {
            std::cout << std::setprecision(9);
            oracle();
            return 0;
        }
        if (mode != "--smoke")
            unit();
        if (mode != "--unit")
            smoke();
        std::puts("JIMAO_NATIVE_MATERIALS_PASS");
#if defined(__EMSCRIPTEN__)
        // clang-format off
        EM_ASM({if(typeof window!=='undefined')window.jimaoMaterialsResult=({success:true,originalJs:false});});
        // clang-format on
#endif
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
