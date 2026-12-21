#include "renderer/scene/render_scene.h"

#include "renderer/particles/particle_render_resource.h"
#include "renderer/scene/render_spatial_index.h"
#include "renderer/scene/skin_mesh_resource.h"
#include "renderer/sprites/sprite_scene_packet.h"
#include "renderer/ui/ui_draw_resource.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <type_traits>

namespace arp::renderer {
namespace {
bool finite(core::Vec3 v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool finite(core::Vec4 v)
{
    return finite(core::Vec3{v.x, v.y, v.z}) && std::isfinite(v.w);
}

bool validResource(const RenderProxyPayload& payload,
    const RenderResourceRegistry* resources,
    RenderResourceValidation validation)
{
    return std::visit(
        [resources, validation](const auto& p) {
            using T = std::decay_t<decltype(p)>;
            if constexpr (std::is_same_v<T, LightProxy>)
                return !validateLightProxy(p);
            else if constexpr (std::is_same_v<T, CustomRenderProxy>)
                return resources
                    && resources->validates(p.data, RenderResourceKind::Custom, validation);
            else if constexpr (std::is_same_v<T, UiDrawProxy>)
                return (resources
                    && resources->validates(p.draws, RenderResourceKind::UiDraws, validation)
                    && dynamic_cast<const ui::UiDrawResource*>(p.draws.data.get()));
            else if constexpr (std::is_same_v<T, TerrainProxy>)
                return finite(p.baseColorTint)
                    && (resources
                        && resources->validates(p.terrain, RenderResourceKind::Terrain, validation))
                    && (resources
                        && resources->validates(
                            p.material, RenderResourceKind::Material, validation));
            else if constexpr (std::is_same_v<T, ParticleProxy>)
                return resources
                    && particles::validParticleResources(
                        p.particles, p.material, *resources, validation);
            else if constexpr (std::is_same_v<T, SpriteProxy>)
                return resources
                    && resources->validates(p.texture, RenderResourceKind::Texture, validation)
                    && dynamic_cast<const SpriteAtlasImage*>(p.texture.data.get())
                    && !validateSpriteInstance(p.instance);
            else {
                if (!(resources
                        && resources->validates(p.mesh, RenderResourceKind::Mesh, validation))
                    || !(resources
                        && resources->validates(
                            p.material, RenderResourceKind::Material, validation)))
                    return false;
                if constexpr (std::is_same_v<T, SkinnedMeshProxy>)
                    return (resources
                        && resources->validates(p.pose, RenderResourceKind::Pose, validation)
                        && validSkinResources(p.mesh, p.pose));
                else if constexpr (std::is_same_v<T, TileMapProxy>)
                    return (resources
                        && resources->validates(
                            p.texture, RenderResourceKind::Texture, validation));
                else if constexpr (std::is_same_v<T, MeshProxy>)
                    return finite(p.baseColorTint);
                return true;
            }
        },
        payload);
}

bool validTransform(const ProxyProperties& p)
{
    for (float value : p.worldTransform.m)
        if (!std::isfinite(value))
            return false;
    return finite(p.boundsMin) && finite(p.boundsMax) && p.boundsMin.x <= p.boundsMax.x
        && p.boundsMin.y <= p.boundsMax.y && p.boundsMin.z <= p.boundsMax.z;
}
} // namespace

RenderSceneUpdateBatch::RenderSceneUpdateBatch(std::size_t capacity, core::storage::Storage storage)
    : upserts(core::storage::cpuStorage(std::move(storage))), removals(upserts.get_allocator())
{
    upserts.reserve(capacity);
    removals.reserve(capacity);
}

RenderDrawPacket::RenderDrawPacket(std::size_t capacity, core::storage::Storage storage)
    : proxies(core::storage::cpuStorage(std::move(storage)))
{
    proxies.reserve(capacity);
}

RenderDrawPacket::RenderDrawPacket(const RenderDrawPacket& other)
    : RenderDrawPacket(other.proxies.capacity(), other.proxies.get_allocator().storage())
{
    proxies = other.proxies;
    environment = other.environment;
    revision = other.revision;
}

RenderDrawPacket& RenderDrawPacket::operator=(RenderDrawPacket&& other)
{
    if (this == &other)
        return *this;
    if (proxies.get_allocator() == other.proxies.get_allocator()) {
        proxies.swap(other.proxies);
        other.proxies.clear();
    } else {
        // Prepare a destination-owned copy before moving the metadata or leases.
        proxies = other.proxies;
        other.proxies.clear();
    }
    environment = std::move(other.environment);
    revision = other.revision;
    return *this;
}

RenderScene::RenderScene(
    std::size_t capacity, RenderResourceRegistry* resources, core::storage::Storage storage)
    : slots_(core::storage::cpuStorage(std::move(storage))), scratch_(slots_.get_allocator()),
      touched_(slots_.get_allocator()), changedSlots_(slots_.get_allocator()),
      activeSlots_(slots_.get_allocator()), activePositions_(slots_.get_allocator()),
      drawOrder_(slots_.get_allocator()), resources_(resources), owner_(std::this_thread::get_id())
{
    if (!capacity || capacity > UINT32_MAX)
        throw std::invalid_argument("RENDER-SCENE-CAPACITY");
    slots_.resize(capacity);
    scratch_.resize(capacity);
    touched_.resize(capacity);
    changedSlots_.reserve(capacity);
    activeSlots_.reserve(capacity);
    drawOrder_.reserve(capacity);
    activePositions_.resize(capacity, UINT32_MAX);
    const auto owner = slots_.get_allocator().storage();
    spatial_ = core::storage::makeStored<RenderSpatialIndex>(owner, capacity, owner);
}

RenderScene::~RenderScene() = default;

RenderSceneStatus RenderScene::validateProxy(
    const RenderProxy& proxy, RenderResourceValidation validation) const
{
    if (!owned())
        return RenderSceneStatus::WrongThread;
    if (!proxy.properties.id.valid() || proxy.properties.id.slot >= slots_.size())
        return RenderSceneStatus::InvalidIdentity;
    if (!validTransform(proxy.properties))
        return RenderSceneStatus::InvalidTransform;
    if (std::holds_alternative<ParticleProxy>(proxy.payload)
        && !particles::finalParticleTransform(
            proxy.properties.worldTransform, proxy.properties.screenSpace))
        return RenderSceneStatus::InvalidTransform;
    if (!validResource(proxy.payload, resources_, validation))
        return RenderSceneStatus::InvalidResource;
    if (const auto* sprite = std::get_if<SpriteProxy>(&proxy.payload)) {
        SpriteInstance solved;
        if (!solveSpriteInstance(proxy.properties, sprite->instance, solved))
            return RenderSceneStatus::InvalidTransform;
    }
    return RenderSceneStatus::Success;
}

RenderSceneStatus RenderScene::validateEnvironment(
    const RenderEnvironment& environment, RenderResourceValidation validation) const
{
    if (!owned())
        return RenderSceneStatus::WrongThread;
    if (environment.fog) {
        if (!resources_
            || !resources_->validates(*environment.fog, RenderResourceKind::Fog, validation))
            return RenderSceneStatus::InvalidResource;
        const auto* fog = dynamic_cast<const RenderFogResource*>(environment.fog->data.get());
        if (!fog)
            return RenderSceneStatus::InvalidResource;
        if (fog->diagnostic())
            return RenderSceneStatus::InvalidEnvironment;
    }
    if (!environment.cloud)
        return RenderSceneStatus::Success;
    if (scene3d::CloudLayerValidator::diagnostic(environment.cloud->layer))
        return RenderSceneStatus::InvalidEnvironment;
    if (!resources_
        || !resources_->validates(
            environment.cloud->density, RenderResourceKind::Cloud, validation))
        return RenderSceneStatus::InvalidResource;
    const auto* density =
        dynamic_cast<const CloudDensityResource*>(environment.cloud->density.data.get());
    if (!density || !density->asset() || density->asset()->cells.empty())
        return RenderSceneStatus::InvalidResource;
    return RenderSceneStatus::Success;
}

RenderSceneStatus RenderScene::apply(const RenderSceneUpdateBatch& batch)
{
    const auto status = prepare(batch);
    if (status != RenderSceneStatus::Success)
        return status;
    return commitPrepared() ? RenderSceneStatus::Success : RenderSceneStatus::InvalidResource;
}

RenderSceneStatus RenderScene::prepare(
    const RenderSceneUpdateBatch& batch, RenderResourceValidation validation)
{
    if (!owned())
        return RenderSceneStatus::WrongThread;
    discardPrepared();
    if (batch.revision <= revision_)
        return RenderSceneStatus::InvalidRevision;
    if (batch.upserts.size() > slots_.size() || batch.removals.size() > slots_.size())
        return RenderSceneStatus::CapacityExceeded;
    if (const auto status =
            validateEnvironment(batch.environment ? *batch.environment : environment_, validation);
        status != RenderSceneStatus::Success)
        return status;

    struct ReleaseScratch {
        RenderScene& scene;
        bool keep = false;

        ~ReleaseScratch()
        {
            if (!keep)
                scene.discardPrepared();
        }
    } release{*this};

    const auto touch = [&](std::uint32_t index) -> Slot& {
        if (!touched_[index]) {
            // The live slot owns the old proxy until commit. A removal needs
            // only its identity; an upsert always supplies the entire payload.
            scratch_[index].generation = slots_[index].generation;
            scratch_[index].active = slots_[index].active;
            changedSlots_.push_back(index);
        }
        return scratch_[index];
    };
    auto nextSize = size_;
    for (std::size_t i = 0; i < batch.removals.size(); ++i) {
        const auto id = batch.removals[i];
        if (!id.valid() || id.slot >= slots_.size())
            return RenderSceneStatus::InvalidIdentity;
        if (touched_[id.slot] & 1)
            return RenderSceneStatus::DuplicateIdentity;
        auto& slot = touch(id.slot);
        touched_[id.slot] |= 1;
        if (!slot.active || slot.generation != id.generation)
            return RenderSceneStatus::StaleIdentity;
        slot.active = false;
        --nextSize;
    }
    for (std::size_t i = 0; i < batch.upserts.size(); ++i) {
        const auto& proxy = batch.upserts[i];
        const auto id = proxy.properties.id;
        if (!id.valid() || id.slot >= slots_.size())
            return RenderSceneStatus::InvalidIdentity;
        if (touched_[id.slot] & 2)
            return RenderSceneStatus::DuplicateIdentity;
        auto& slot = touch(id.slot);
        touched_[id.slot] |= 2;
        if ((slot.active && slot.generation != id.generation)
            || (!slot.active && slot.generation >= id.generation))
            return RenderSceneStatus::StaleIdentity;
        if (const auto status = validateProxy(proxy, validation);
            status != RenderSceneStatus::Success)
            return status;
        if (!slot.active)
            ++nextSize;
        slot.active = true;
        slot.generation = id.generation;
        slot.proxy = proxy;
    }
    preparedEnvironment_ = batch.environment ? *batch.environment : environment_;
    preparedSize_ = nextSize;
    preparedRevision_ = batch.revision;
    prepared_ = true;
    release.keep = true;
    return RenderSceneStatus::Success;
}

void RenderScene::discardPrepared() noexcept
{
    if (!owned())
        return;
    prepared_ = false;
    preparedEnvironment_ = {};
    for (const auto index : changedSlots_) {
        scratch_[index] = {};
        touched_[index] = 0;
    }
    changedSlots_.clear();
}

bool RenderScene::commitPrepared()
{
    if (!hasPrepared())
        return false;
    // A scene prepared against reserved versions cannot become live until the
    // same owner publishes those versions. No index or slot changes on failure.
    for (const auto i : changedSlots_) {
        if (!(touched_[i] & 2))
            continue;
        const auto& proxy = scratch_[i].proxy;
        // Sprite transforms and instance fields are private value copies.
        // Only the atlas lease can change publication state after prepare.
        if (const auto* sprite = std::get_if<SpriteProxy>(&proxy.payload)) {
            if (!resources_ || !resources_->validates(sprite->texture, RenderResourceKind::Texture))
                return false;
        } else if (validateProxy(proxy) != RenderSceneStatus::Success)
            return false;
    }
    if (validateEnvironment(preparedEnvironment_) != RenderSceneStatus::Success)
        return false;
    // All checks precede index mutation. The tree reserves two nodes per slot;
    // these operations neither allocate nor call domain/asset code.
    for (const auto i : changedSlots_)
        if (touched_[i] & 1)
            spatial_->erase(slots_[i].proxy.properties.id);
    for (const auto i : changedSlots_) {
        if (!(touched_[i] & 2))
            continue;
        const auto& proxy = scratch_[i].proxy;
        const auto& p = proxy.properties;
        const scene3d::Aabb bounds{p.boundsMin, p.boundsMax};
        if (slots_[p.id.slot].active && !(touched_[p.id.slot] & 1)) {
            spatial_->update(p.id, bounds);
            spatial_->setOutsideView(p.id, p.screenSpace || !p.frustumCull);
        } else
            spatial_->insert(p.id, bounds, p.screenSpace || !p.frustumCull);
    }
    for (const auto i : changedSlots_) {
        if (slots_[i].active && !scratch_[i].active) {
            const auto position = activePositions_[i];
            const auto last = activeSlots_.back();
            activeSlots_[position] = last;
            activePositions_[last] = position;
            activeSlots_.pop_back();
            activePositions_[i] = UINT32_MAX;
        } else if (!slots_[i].active && scratch_[i].active) {
            activePositions_[i] = static_cast<std::uint32_t>(activeSlots_.size());
            activeSlots_.push_back(i);
        }
        slots_[i] = std::move(scratch_[i]);
    }
    // Release retired CPU references now. GPU consumers independently retain
    // their own leases until actual RHI completion.
    environment_ = std::move(preparedEnvironment_);
    size_ = preparedSize_;
    revision_ = preparedRevision_;
    discardPrepared();
    return true;
}

void RenderScene::emitDrawOrder(RenderDrawPacket& packet, bool candidate) const
{
    // Sprite draw plans already supply a permutation of [0, count). Each
    // swap fixes one key permanently. A gap or tie needs the general order.
    for (std::size_t i = 0; i < drawOrder_.size();) {
        const auto target = drawOrder_[i].first;
        if (target == i) {
            ++i;
        } else if (target < drawOrder_.size() && drawOrder_[target].first != target) {
            std::swap(drawOrder_[i], drawOrder_[target]);
        } else {
            std::sort(drawOrder_.begin(), drawOrder_.end());
            break;
        }
    }
    // Assign the complete value even for a stable slot. Existing shared
    // leases need not be dropped and reacquired for unchanged owners.
    std::size_t written = 0;
    for (const auto& key : drawOrder_) {
        const auto slot = key.second;
        const auto& proxy = (candidate && touched_[slot] ? scratch_[slot] : slots_[slot]).proxy;
        if (written < packet.proxies.size())
            packet.proxies[written] = proxy;
        else
            packet.proxies.push_back(proxy);
        ++written;
    }
    packet.proxies.erase(packet.proxies.begin() + written, packet.proxies.end());
}

RenderSceneStatus RenderScene::buildPreparedDrawPacket(RenderDrawPacket& packet) const
{
    if (!owned())
        return RenderSceneStatus::WrongThread;
    if (!prepared_)
        return RenderSceneStatus::PrepareRequired;
    if (packet.proxies.capacity() < preparedSize_)
        return RenderSceneStatus::CapacityExceeded;
    drawOrder_.clear();
    const auto append = [&](const Slot& slot) {
        if (slot.active && slot.proxy.properties.visible && slot.proxy.properties.layers)
            drawOrder_.emplace_back(slot.proxy.properties.sortKey, slot.proxy.properties.id.slot);
    };
    for (const auto i : activeSlots_)
        append(touched_[i] ? scratch_[i] : slots_[i]);
    for (const auto i : changedSlots_)
        if (!slots_[i].active)
            append(scratch_[i]);
    emitDrawOrder(packet, true);
    packet.environment = preparedEnvironment_;
    packet.revision = preparedRevision_;
    return RenderSceneStatus::Success;
}

const RenderProxy* RenderScene::find(RenderObjectId id) const
{
    if (!owned() || !id.valid() || id.slot >= slots_.size())
        return nullptr;
    const auto& slot = slots_[id.slot];
    return slot.active && slot.generation == id.generation ? &slot.proxy : nullptr;
}

RenderSceneStatus RenderScene::buildDrawPacket(
    const RenderView& view, RenderDrawPacket& packet) const
{
    if (!owned())
        return RenderSceneStatus::WrongThread;
    if (packet.proxies.capacity() < size_)
        return RenderSceneStatus::CapacityExceeded;
    for (float value : view.viewProjection.m)
        if (!std::isfinite(value))
            return RenderSceneStatus::InvalidTransform;
    try {
        spatial_->query(view.cull ? &view.viewProjection.m : nullptr);
    } catch (const core::DiagnosticError&) {
        return RenderSceneStatus::InvalidTransform;
    }
    drawOrder_.clear();
    for (const auto i : activeSlots_) {
        const auto& slot = slots_[i];
        const auto& p = slot.proxy.properties;
        if (!slot.active || !p.visible || !(p.layers & view.layers))
            continue;
        if (!spatial_->extractable(p.id))
            continue;
        drawOrder_.emplace_back(p.sortKey, i);
    }
    emitDrawOrder(packet, false);
    packet.environment = environment_;
    packet.revision = revision_;
    return RenderSceneStatus::Success;
}
} // namespace arp::renderer
