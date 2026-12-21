#include "core/time/game_clock.h"
#include "input/input.h"
#include "pbr_stage.h"
#include "physics/3d/physics_world.h"
#include "pilot_binding.h"
#include "platform/input_bridge.h"

#include <array>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace {
using namespace arp;
using namespace project;
using namespace physics;
using namespace input;

constexpr std::array<core::Vec3, 7> route{
    {{-4, 0, 2}, {-2, 0, 2}, {0, 0, 2}, {0, 0, 0}, {0, 0, -2}, {2, 0, -2}, {4, 0, -2}}};
constexpr float radius = .32f;
constexpr float speed = 3;
constexpr double stepSeconds = 1. / 60;
constexpr auto deckId = "78d686d5-a8d9-4a87-a8bc-1eacaf93bb0f";

void require(bool valid, const char* id)
{
    if (!valid)
        throw std::runtime_error(id);
}

core::Mat4 place(core::Vec3 point, float size)
{
    return core::multiply(core::Mat4::translation(point), core::Mat4::scale({size, size, size}));
}

core::Mat4 placePilot(core::Vec3 ground)
{
    constexpr auto anchor = pilot_model::foot;
    return core::multiply(place(ground, pilot_model::scale),
        core::Mat4::translation({-anchor.x, -anchor.y, -anchor.z}));
}

void buildScene(resource::ResourceManager& resources,
    const std::filesystem::path& root,
    Character& pilot,
    renderer::RenderDrawPacket& packet)
{
    resource::ResourceLoadContext context;
    context.maxDecodedBytes = 128u * 1024 * 1024;
    const auto assetsDir = root / "assets";
    const auto loaded = resources.load<resource::AnimatedMeshSourceResource>(context,
        meshId,
        core::FilePath::utf8(assetsDir / "pilot.glb"),
        project_assets::characterLimits(pilot_model::scene));
    const auto model = resources.find<resource::AnimatedMeshSourceResource>(meshId);
    if (!loaded.success)
        std::fprintf(stderr, "DOCK-PILOT %s\n", loaded.diagnostics.c_str());
    require(loaded.success && model.ready() && model.get()->asset(), "DOCK-PILOT");
    const auto bind = [&](const auto& mesh) {
        const auto admission =
            resource::admitGlbTextures(resources, *mesh.get(), mesh.generation(), imageBudget);
        require(
            admission.success, resource::gltfTextureAdmissionDiagnosticCode(admission.diagnostic));
    };
    bind(model);
    Materials paint;
    require(
        prepareMaterials(resources, *model.get(), root / "shaders" / "scene_pbr_skinned", paint),
        "DOCK-PILOT-MATERIAL");
    renderer::SurfaceResourceVersions suit;
    if (auto* issue = freezeSurface(model.get()->asset()->mesh, paint, suit))
        throw std::runtime_error(issue);
    auto& actor = packet.proxies.emplace_back();
    actor.properties.id = {0, 1};
    actor.properties.worldTransform = placePilot(route.front());
    if (auto* issue = pilot.bind(*model.get(), pilot_model::clip, suit, actor))
        throw std::runtime_error(issue);

    assets::StaticMeshSceneSourceImportLimits limits{
        {imageBudget, maxVertices, maxIndices, maxSections, false, 64, 100000},
        context.maxDecodedBytes,
        64u * 1024 * 1024,
        4096,
        64,
        assets::StaticMeshVertexColorPolicy::RejectColor0};
    auto deck = core::makeUnique<resource::MeshAssetResource>(
        deckId, core::FilePath::utf8(assetsDir / "deck.glb"), limits);
    deck->setRetainSourceIdentity(false);
    const auto result = resources.loadResource(std::move(deck), context);
    const auto tile = resources.find<resource::MeshAssetResource>(deckId);
    if (!result.success)
        std::fprintf(stderr, "DOCK-DECK %s\n", result.diagnostics.c_str());
    require(result.success && tile.ready() && tile.get()->mesh(), "DOCK-DECK");
    bind(tile);
    Materials metal;
    require(bindMaterials(resources, *tile.get(), metal), "DOCK-DECK-MATERIAL");
    renderer::SurfaceResourceVersions dock;
    if (auto* issue = freezeSurface(*tile.get()->mesh(), metal, dock))
        throw std::runtime_error(issue);
    const auto instance = [&](const core::Mat4& transform) {
        auto& item = packet.proxies.emplace_back();
        item.properties.id = {static_cast<std::uint32_t>(packet.proxies.size() - 1), 1};
        item.properties.worldTransform = transform;
        item.payload =
            renderer::MeshProxy{{{3, 1, 1}, dock.mesh}, {{4, 1, 1}, dock.material}, {1, 1, 1, 1}};
    };
    for (auto center : route)
        instance(place(center, 1));
    // A floating miniature marks the destination; it has no collision body.
    instance(place({route.back().x, 1.6f, route.back().z}, .36f));
}

class Course final {
    core::UniquePtr<PhysicsWorld> world_;
    PhysicsBodyHandle pilot_;
    std::array<PhysicsBodyHandle, route.size()> docks_;
    InputSystem input_;
    core::GameClock clock_{stepSeconds, 4};
    std::chrono::steady_clock::time_point last_{};
    bool fall_;
    unsigned steps_ = 0;
    static constexpr auto start = route.front();

    void restart()
    {
        world_->setBodyTransform(pilot_, {start.x, radius, start.z}, {0, 0, 0, 1});
        world_->setBodyVelocity(pilot_, {});
        steps_ = 0;
        visited = 0;
        result = "playing";
    }

    void step(float dx, float dz)
    {
        auto v = world_->getBodyVelocity(pilot_);
        const float move = speed / std::max(1.f, std::hypot(dx, dz));
        world_->setBodyVelocity(pilot_, {dx * move, v.y, dz * move});
        if (!world_->step(float(stepSeconds))) {
            std::fprintf(stderr,
                "DOCK-PHYSICS-STEP tick=%u %s\n",
                steps_,
                world_->lastDiagnostic().message.c_str());
            throw std::runtime_error("DOCK-PHYSICS-STEP");
        }
        ++steps_;
        core::Quat rotation;
        world_->getBodyTransform(pilot_, position, rotation);
        require(world_->lastDiagnostic().code == PhysicsWorldDiagnostic::Code::None, "DOCK-BODY");
        RaycastQuery ray;
        ray.origin = position;
        ray.distance = radius + .03f;
        ray.filter.layerMask = 1u << static_cast<unsigned>(CollisionLayer::Static);
        RaycastHit hit;
        if (world_->raycast(ray, hit)) {
            if (visited < docks_.size() && hit.body == docks_[visited])
                ++visited;
            if (visited == docks_.size() && hit.body == docks_.back()
                && std::hypot(position.x - route.back().x, position.z - route.back().z) < .45f)
                result = "docked";
        }
        if (position.y < -1.8f)
            result = "fell";
    }

public:
    std::string_view result = "playing";
    unsigned visited = 0;
    core::Vec3 position{start.x, radius, start.z};

    Course(std::uint64_t window, bool fall) : input_({1, window, 1, 0}), fall_(fall)
    {
        InputActionMap actions("move");
        require(
            actions.bindAxis1D("x", InputBinding::axis1D(InputKey::ArrowLeft, InputKey::ArrowRight))
                    .ok()
                && actions
                    .bindAxis1D("z", InputBinding::axis1D(InputKey::ArrowUp, InputKey::ArrowDown))
                    .ok()
                && actions.bindButton("restart", InputBinding::key(InputKey::Space)).ok()
                && input_.registerActionMap(std::move(actions)).ok()
                && input_.bindPlayerActionMap(0, "move").ok(),
            "DOCK-MAP");
        PhysicsWorldDiagnostic issue;
        world_ = createPhysicsWorld(issue);
        PhysicsWorldConfig limits;
        limits.maxBodies = 16;
        require(world_ && world_->init(limits), "DOCK-WORLD");
        RigidBodyDesc floor;
        floor.shape.kind = ColliderShapeKind::Box;
        floor.motionType = BodyMotionType::Static;
        floor.layer = CollisionLayer::Static;
        floor.shape.halfExtents = {1, .3f, 1};
        for (unsigned i = 0; i < route.size(); ++i) {
            docks_[i] = world_->createBody(floor, {route[i].x, -.3f, route[i].z}, {0, 0, 0, 1});
            require(docks_[i].valid(), "DOCK-FLOOR");
        }
        RigidBodyDesc ball;
        ball.shape.kind = ColliderShapeKind::Sphere;
        ball.shape.radius = radius;
        ball.friction = 0.f;
        pilot_ = world_->createBody(ball, position, {0, 0, 0, 1});
        require(pilot_.valid(), "DOCK-PILOT-BODY");
    }

    void tick(std::uint64_t window,
        const platform::WindowEventBatch& events,
        unsigned frame,
        bool show,
        renderer::RenderDrawPacket& draws,
        Character& character,
        PbrStage& stage)
    {
        InputFrame keys;
        if (show)
            platform::applyWindowInputToInputFrame(events, keys);
        else {
            const auto key = [&](InputEvent event) {
                event.windowId = window;
                keys.add(event);
            };
            if (frame == 0)
                key(InputEvent::keyPressed(InputKey::ArrowRight));
            if (!fall_ && frame == 80) {
                key(InputEvent::keyReleased(InputKey::ArrowRight));
                key(InputEvent::keyPressed(InputKey::ArrowUp));
            }
            if (!fall_ && frame == 160) {
                key(InputEvent::keyReleased(InputKey::ArrowUp));
                key(InputEvent::keyPressed(InputKey::ArrowRight));
            }
        }
        require(input_.beginFrame(keys).ok(), "DOCK-INPUT");
        const auto& actions = input_.actionState(0);
        if (actions.pressed("restart"))
            restart();
        auto now = std::chrono::steady_clock::now();
        core::FixedStepFrame steps;
        require(clock_.advance(show && frame ? std::chrono::duration<double>(now - last_).count()
                                             : stepSeconds,
                    steps),
            "DOCK-CLOCK");
        last_ = now;
        for (unsigned i = 0; i < steps.steps && result == "playing"; ++i)
            step(actions.axis("x"), actions.axis("z"));
        auto& actor = draws.proxies.front();
        actor.properties.worldTransform = placePilot({position.x, position.y - radius, position.z});
        const float seconds = float(steps_ * stepSeconds);
        if (auto* issue = character.sample(actor, seconds, true))
            throw std::runtime_error(issue);
        auto& marker = draws.proxies.back();
        marker.properties.worldTransform =
            place({route.back().x, 1.65f + .21f * std::sin(4 * seconds), route.back().z}, .36f);
        stage.sun.color = result == "docked" ? core::Vec3{.2f, 1.f, .45f}
            : result == "fell"               ? core::Vec3{1, .16f, .08f}
                                             : core::Vec3{1, 1, 1};
    }
};
} // namespace

int wmain(int argc, wchar_t** argv)
try {
    PbrStage stage;
    stage.root = std::filesystem::absolute(argv[0]).parent_path();
    stage.eye = {3.1f, 7.4f, 9.1f};
    stage.target = {0, .4f, 0};
    stage.sun = {1, 1, 1, {-.4f, -1, -.8f}, 1.15f, {1, 1, 1}, {.35f, .35f, .35f}};
    stage.show = true;
    stage.animated = true;
    stage.title = "Dock Shift";
    stage.frameLimit = 270;
    stage.captureFrame = 55;
    bool fall = false;
    const bool check = argc == 2 && std::wstring_view(argv[1]) == L"--check-model";
    for (int i = 1; !check && i < argc; ++i) {
        std::wstring_view arg = argv[i];
        if (arg == L"--replay" && i + 1 < argc) {
            std::wstring_view mode = argv[++i];
            fall = mode == L"fall";
            require(fall || mode == L"cross", "DOCK-REPLAY");
            stage.show = false;
        } else if (arg == L"--capture" && i + 1 < argc)
            stage.capturePath = core::FilePath::utf8(std::filesystem::absolute(argv[++i]));
        else
            throw std::runtime_error("DOCK-ARGUMENT");
    }
    resource::ResourceManager resources;
    Character pilot;
    renderer::RenderDrawPacket packet(route.size() + 2);
    buildScene(resources, stage.root, pilot, packet);
    if (check) {
        std::puts("ARP-MODEL-READY dock");
        return 0;
    }
    std::optional<Course> course;
    auto status = stage.run(
        resources, packet, [&](auto window, const auto& events, auto& draws, unsigned frame, auto) {
            if (!course)
                course.emplace(window, fall);
            course->tick(window, events, frame, stage.show, draws, pilot, stage);
            return true;
        });
    if (status)
        return status;
    if (!course)
        return stage.show ? 0 : fail("DOCK-INTERRUPTED");
    auto p = course->position;
    std::printf(
        "{\"result\":\"%s\",\"frames\":%u,\"visited\":%u,\"sections\":%zu,\"x\":%g,\"y\":%g,\"z\":%g}\n",
        course->result.data(),
        stage.frame,
        course->visited,
        stage.sections,
        p.x,
        p.y,
        p.z);
    if (!stage.show
        && (stage.frame != stage.frameLimit || course->result != (fall ? "fell" : "docked")))
        return fail("DOCK-ROUTE");
    return 0;
} catch (const std::exception& error) {
    return fail("DOCK-ERROR", error.what());
}
