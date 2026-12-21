#pragma once

#include "core/math/math.h"
#include "core/memory/shared_storage.h"
#include "renderer/scene/light_proxy.h"
#include "renderer/scene/render_environment.h"
#include "renderer/scene/render_view.h"
#include "renderer/sprites/sprite_draw_packet.h"

#include <thread>
#include <utility>
#include <variant>

namespace arp::renderer {

struct RenderObjectId {
    std::uint32_t slot = 0, generation = 0;

    bool valid() const noexcept { return generation != 0; }

    friend bool operator==(RenderObjectId a, RenderObjectId b)
    {
        return a.slot == b.slot && a.generation == b.generation;
    }

    friend bool operator!=(RenderObjectId a, RenderObjectId b) { return !(a == b); }
};

struct ProxyProperties {
    RenderObjectId id;
    core::Mat4 worldTransform = core::Mat4::identity();
    core::Vec3 boundsMin{}, boundsMax{};
    std::uint64_t sortKey = 0;
    std::uint32_t layers = UINT32_MAX;
    bool visible = true, castsShadow = true, screenSpace = false;
    bool frustumCull = true;
};

struct MeshProxy {
    RenderResourceLease mesh, material;
    core::Vec4 baseColorTint{1, 1, 1, 1};
};

struct SkinnedMeshProxy {
    RenderResourceLease mesh, material, pose;
};

struct TerrainProxy {
    RenderResourceLease terrain, material;
    core::Vec4 baseColorTint{1, 1, 1, 1};
};

struct ParticleProxy {
    RenderResourceLease particles, material;
};

struct SpriteProxy {
    // The built-in sprite quad/material have no mutable authoring resource.
    // Geometry is local to properties.worldTransform; the texture pins one
    // immutable atlas version registered by the render owner.
    RenderResourceLease texture;
    SpriteInstance instance;
};

struct TileMapProxy {
    RenderResourceLease mesh, material, texture;
};

struct UiDrawProxy {
    RenderResourceLease draws;
};

struct CustomRenderProxy {
    RenderResourceLease data;
};

using RenderProxyPayload = std::variant<MeshProxy,
    SkinnedMeshProxy,
    TerrainProxy,
    LightProxy,
    ParticleProxy,
    SpriteProxy,
    TileMapProxy,
    UiDrawProxy,
    CustomRenderProxy>;

struct RenderProxy {
    ProxyProperties properties;
    RenderProxyPayload payload;
};

struct RenderSceneUpdateBatch {
    explicit RenderSceneUpdateBatch(std::size_t capacity, core::storage::Storage storage = {});
    core::storage::Vector<RenderProxy> upserts;
    core::storage::Vector<RenderObjectId> removals;
    // Absent retains the accepted environment; an empty value clears it.
    std::optional<RenderEnvironment> environment;
    std::uint64_t revision = 0;
};

struct RenderDrawPacket {
    explicit RenderDrawPacket(std::size_t capacity, core::storage::Storage storage = {});
    RenderDrawPacket(const RenderDrawPacket& other);
    RenderDrawPacket& operator=(const RenderDrawPacket&) = default;
    RenderDrawPacket(RenderDrawPacket&&) noexcept = default;
    RenderDrawPacket& operator=(RenderDrawPacket&& other);
    core::storage::Vector<RenderProxy> proxies;
    RenderEnvironment environment;
    std::uint64_t revision = 0;
};

enum class RenderSceneStatus {
    Success,
    WrongThread,
    CapacityExceeded,
    InvalidIdentity,
    StaleIdentity,
    DuplicateIdentity,
    InvalidResource,
    InvalidTransform,
    InvalidEnvironment,
    InvalidRevision,
    PrepareRequired
};

// Persistent render-owned data, not a Scene adapter. Scratch and slots are
// allocated before use. Failed apply leaves every live proxy unchanged.
class RenderSpatialIndex;

class RenderScene final {
public:
    explicit RenderScene(std::size_t capacity,
        RenderResourceRegistry* resources = nullptr,
        core::storage::Storage storage = {});
    ~RenderScene();
    RenderScene(const RenderScene&) = delete;
    RenderScene& operator=(const RenderScene&) = delete;
    RenderSceneStatus apply(const RenderSceneUpdateBatch& batch);
    RenderSceneStatus prepare(const RenderSceneUpdateBatch& batch,
        RenderResourceValidation validation = RenderResourceValidation::Published);

    bool hasPrepared() const noexcept { return owned() && prepared_; }

    bool commitPrepared();
    void discardPrepared() noexcept;
    // Unculled owning packet for final input preparation. Its leases retain
    // candidate resources even when the transaction is subsequently discarded.
    RenderSceneStatus buildPreparedDrawPacket(RenderDrawPacket& packet) const;
    RenderSceneStatus validateProxy(const RenderProxy& proxy,
        RenderResourceValidation validation = RenderResourceValidation::Published) const;
    RenderSceneStatus validateEnvironment(const RenderEnvironment& environment,
        RenderResourceValidation validation = RenderResourceValidation::Published) const;
    RenderSceneStatus buildDrawPacket(const RenderView& view, RenderDrawPacket& packet) const;
    const RenderProxy* find(RenderObjectId id) const;

    std::size_t size() const noexcept { return size_; }

    std::uint64_t revision() const noexcept { return revision_; }

private:
    struct Slot {
        RenderProxy proxy;
        std::uint32_t generation = 0;
        bool active = false;
    };

    bool owned() const noexcept { return owner_ == std::this_thread::get_id(); }

    void emitDrawOrder(RenderDrawPacket& packet, bool candidate) const;

    core::storage::Vector<Slot> slots_;
    core::storage::Vector<Slot> scratch_;
    core::storage::Vector<std::uint8_t> touched_;
    // Sparse transaction overlay and dense live iteration. All storage is
    // reserved at construction; frame work scales with changes/live objects.
    core::storage::Vector<std::uint32_t> changedSlots_;
    core::storage::Vector<std::uint32_t> activeSlots_;
    core::storage::Vector<std::uint32_t> activePositions_;
    // Per-view ordering never owns a proxy or any of its resource leases.
    mutable core::storage::Vector<std::pair<std::uint64_t, std::uint32_t>> drawOrder_;
    core::SharedPtr<RenderSpatialIndex> spatial_;
    RenderEnvironment environment_, preparedEnvironment_;
    RenderResourceRegistry* resources_ = nullptr;
    std::thread::id owner_;
    std::size_t size_ = 0;
    std::uint64_t revision_ = 0;
    bool prepared_ = false;
    std::size_t preparedSize_ = 0;
    std::uint64_t preparedRevision_ = 0;
};

} // namespace arp::renderer
