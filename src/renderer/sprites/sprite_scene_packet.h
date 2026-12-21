#pragma once

#include "renderer/scene/render_scene.h"

namespace arp::renderer {

// Resolve only final render-owned values. The sprite shader draws planar
// affine quads; unsupported projective/nonplanar geometry fails explicitly.
inline bool solveSpriteInstance(
    const ProxyProperties& properties, const SpriteInstance& local, SpriteInstance& output) noexcept
{
    const auto& m = properties.worldTransform.m;
    if (m[12] != 0 || m[13] != 0 || m[14] != 0 || m[15] != 1)
        return false;
    output = local;
    const auto transform = [&](core::Vec4 v, double w) {
        return core::Vec4{
            float(double(m[0]) * v.x + double(m[1]) * v.y + double(m[2]) * v.z + m[3] * w),
            float(double(m[4]) * v.x + double(m[5]) * v.y + double(m[6]) * v.z + m[7] * w),
            float(double(m[8]) * v.x + double(m[9]) * v.y + double(m[10]) * v.z + m[11] * w),
            v.w};
    };
    output.origin = transform(local.origin, 1);
    output.axisX = transform(local.axisX, 0);
    output.axisY = transform(local.axisY, 0);
    return output.axisX.z == 0 && output.axisY.z == 0 && !validateSpriteInstance(output);
}

// Packet construction is transactional too. Scratch storage is allocated at
// initialization; validation failure leaves the caller's last packet intact.
class SpriteScenePacketBuilder final {
public:
    explicit SpriteScenePacketBuilder(std::uint32_t capacity) : scratch_(capacity) {}

    const char* buildDrawPacket(const RenderDrawPacket& source, SpriteDrawPacket& destination)
    {
        if (owner_ != std::this_thread::get_id())
            return "ARP-2D-PACKET-WRONG-THREAD";

        struct Reset {
            SpriteDrawPacket& value;

            ~Reset()
            {
                value.instances.clear();
                value.batches.clear();
            }
        } reset{scratch_};

        for (const auto& proxy : source.proxies) {
            const auto* sprite = std::get_if<SpriteProxy>(&proxy.payload);
            if (!sprite)
                continue;
            if (scratch_.instances.size() == scratch_.capacity()
                || scratch_.instances.size() == destination.capacity())
                return "ARP-2D-PACKET-CAPACITY";
            if (!sprite->texture.valid(RenderResourceKind::Texture))
                return "ARP-2D-PROXY-ATLAS";
            const bool newBatch = scratch_.batches.empty()
                || scratch_.batches.back().atlas.get() != sprite->texture.data.get();
            if (newBatch) {
                auto atlas =
                    std::dynamic_pointer_cast<const SpriteAtlasImage>(sprite->texture.data);
                if (!atlas)
                    return "ARP-2D-PROXY-ATLAS";
                scratch_.batches.push_back(
                    {std::move(atlas), std::uint32_t(scratch_.instances.size()), 0});
            }
            SpriteInstance instance;
            if (!solveSpriteInstance(proxy.properties, sprite->instance, instance))
                return "ARP-2D-PROXY-TRANSFORM";
            ++scratch_.batches.back().count;
            scratch_.instances.push_back(instance);
        }
        destination.instances = scratch_.instances;
        destination.batches = scratch_.batches;
        return nullptr;
    }

private:
    SpriteDrawPacket scratch_;
    std::thread::id owner_ = std::this_thread::get_id();
};

} // namespace arp::renderer
