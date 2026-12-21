#include "animation/animation.h"
#include "core/encoding/yaml_contract.h"
#include "core/io/file_io.h"

#include <cstdio>
#include <stdexcept>

namespace {
using Yaml = arp::core::YamlContract;

class ClipPreview final {
public:
    static void run(const std::filesystem::path& path)
    {
        const auto file = arp::core::readTextFile(path, 16384);
        if (!file.success)
            throw std::runtime_error(file.diagnostics.c_str());
        const auto document = Yaml::parseSingleDocument(file.text);
        Yaml::onlyKeys(document, {"type", "durationSeconds", "sampleSeconds", "keys"});
        const auto duration = Yaml::number(document, "durationSeconds");
        const auto time = Yaml::number(document, "sampleSeconds");
        const auto& keys = Yaml::sequence(document, "keys");
        if (Yaml::text(document, "type") != "arp.clip-preview/1" || duration <= 0 || duration > 600
            || time < 0 || time > duration || keys.size() < 2 || keys.size() > 128)
            throw std::runtime_error("invalid version, clip duration, sample time or key count");
        auto clip = arp::core::makeShared<animation::AnimationClip>();
        clip->name = "PreviewClip";
        clip->durationSeconds = static_cast<float>(duration);
        auto& channel = clip->channels.emplace_back();
        channel.targetPath = "translation";
        channel.interpolation = animation::ChannelInterpolation::GltfLinear;
        for (const auto& key : keys) {
            Yaml::onlyKeys(key, {"seconds", "x"});
            const auto seconds = Yaml::number(key, "seconds");
            const auto x = Yaml::number(key, "x");
            if (seconds < 0 || seconds > duration || std::abs(x) > 1e6)
                throw std::runtime_error("key falls outside the clip or translation bounds");
            channel.keyframes.emplace_back();
            channel.keyframes.back().timeSeconds = static_cast<float>(seconds);
            channel.keyframes.back().transform.translation.x = static_cast<float>(x);
        }
        if (const auto* error = animation::validateClipSampling(*clip))
            throw std::runtime_error(error);
        const animation::PreparedClipSampler sampler(std::move(clip));
        animation::JointTransform pose;
        if (!sampler.sampleJoint(static_cast<float>(time), 0, pose))
            throw std::runtime_error("sample rejected");
        std::printf("{\"timeSeconds\":%.9g,\"joint\":0,\"translationX\":%.9g}\n",
            time,
            static_cast<double>(pose.translation.x));
    }
};
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) {
        std::fputs("Usage: arp_animation_preview <clip.yaml>\n", stderr);
        return 2;
    }
    try {
        ClipPreview::run(argv[1]);
        return 0;
    } catch (const arp::core::YamlContractError& error) {
        std::fprintf(stderr, "ARP-ANIMATION-PREVIEW %s\n", error.diagnostic);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "ARP-ANIMATION-PREVIEW %s\n", error.what());
    }
    return 1;
}
