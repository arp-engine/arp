#include "core/concurrency/callback.h"
#include "core/container/generation_pool.h"
#include "core/io/filesystem_path.h"
#include "core/io/versioned_yaml_store.h"
#include "core/memory/cpu_allocator.h"
#include "core/time/timer_service.h"
#include "scene/scene.h"
#include "scene/scene_state_machine.h"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <string_view>
#include <thread>

namespace {
using namespace arp;
using namespace scene;
using namespace core::runtime;

enum class Phase { Waiting, Playing, Cleared };
using Rules = SceneStateMachine<Phase, 2>;

// A save describes the durable result, never a scene pointer or a live handle.
struct RoundScore {
    static constexpr const char* type() { return "RoundScore"; }

    static constexpr unsigned version() { return 1; }

    static constexpr unsigned maxPoints = 9999;

    static bool validate(const core::YamlContract::Node& root, core::pmr::String& diagnostic)
    {
        using Yaml = core::YamlContract;
        Yaml::onlyKeys(root, {"type", "contractVersion", "destination", "points"});
        const auto points = Yaml::uint32(root, "points");
        if (Yaml::text(root, "destination") != "Results" || !points || points > maxPoints) {
            diagnostic = "ARP-ROUND-SCORE-INVALID";
            return false;
        }
        return true;
    }

    static core::pmr::String encode(unsigned points)
    {
        auto root = core::YamlContract::Node::mapping();
        root["type"] = type();
        root["contractVersion"] = version();
        root["destination"] = "Results";
        root["points"] = points;
        return core::YamlContract::serialize(root);
    }
};

// The same component consumes the round event in memory and the validated
// score in a fresh results scene. Only onStart publishes restored points.
class Score final : public Component {
public:
    Score(unsigned award, unsigned initial) : award_(award), initial_(initial) {}

    void onEvent(const SceneEvent& event) override
    {
        if (event.name == "RoundCleared")
            points += award_;
    }

    void onStart(const SceneUpdateContext&) override { points = initial_; }

    unsigned points = 0;

private:
    unsigned award_, initial_;
};

struct RoundClock {
    core::GenerationPool<GameObjectId> owners{1};
    TimerService timers{3, 2};
    unsigned enables = 0, starts = 0, disables = 0, destroys = 0, uiTicks = 0;
};

// Resolve a delayed reward on the scene thread. Never retain a component pointer in the callback.
const char* pendingReward(std::wstring_view mode)
{
    if (mode != L"deliver" && mode != L"replace" && mode != L"expired" && mode != L"full")
        return "ARP-PENDING-ARGS";
    Scene scene("Pending reward");
    scene.configureEventCapacity(1);
    auto& original = scene.createObject("Original");
    auto& replacement = scene.createObject("Replacement");
    constexpr unsigned award = 12;
    auto& first = original.addComponent<Score>(award, 0);
    auto& second = replacement.addComponent<Score>(award, 0);
    const SceneUpdateOptions tick{0, 0, 3, 5, 0};
    if (!scene.update(tick).ok())
        return "ARP-PENDING-START";

    using Recipients = core::GenerationPool<GameObjectId>;
    auto recipients = core::makeShared<Recipients>(1);
    const auto ticket = recipients->emplace(original.id());
    if (!ticket)
        return recipients->diagnostic();
    core::SharedCallback<GameObjectId()> resolve = [weak = core::WeakPtr<Recipients>(recipients),
                                                       ticket] {
        const auto active = weak.lock();
        const auto* id = active ? active->get(ticket) : nullptr;
        return id ? *id : GameObjectId{};
    };

    if (mode == L"expired") {
        recipients.reset();
    } else if (mode == L"replace" || mode == L"full") {
        if (mode == L"replace" && !recipients->erase(ticket))
            return "ARP-PENDING-ERASE";
        const auto next = recipients->emplace(replacement.id());
        if (!next)
            return recipients->diagnostic();
        if (next.index != ticket.index || next.generation == ticket.generation)
            return "ARP-PENDING-REUSE";
    }
    const auto target = resolve();
    if (target.valid()
        && (!scene.queueEvent({target, "RoundCleared", {}}) || !scene.dispatchEvents(tick).ok()))
        return "ARP-PENDING-EVENT";
    if (first.points != (mode == L"deliver" ? award : 0u) || second.points != 0)
        return "ARP-PENDING-MISROUTED";
    std::printf("{\"delivered\":%d,\"original\":%u,\"replacement\":%u}\n",
        target.valid(),
        first.points,
        second.points);
    return nullptr;
}

class Round final : public Component {
public:
    Round(RoundClock& clock, GameObjectId score) : clock_(clock), score_(score) {}

    void onEnable(const SceneUpdateContext&) override { ++clock_.enables; }

    void onDisable(const SceneUpdateContext&) override { ++clock_.disables; }

    void onStart(const SceneUpdateContext&) override
    {
        ++clock_.starts;
        owner_ = clock_.owners.emplace(ownerId());
    }

    void onDestroy(const SceneUpdateContext&) override
    {
        clock_.timers.cancelOwner(owner_);
        clock_.owners.erase(owner_);
        ++clock_.destroys;
    }

    void onEvent(const SceneEvent& event) override
    {
        if (error)
            return;
        if (event.name == "Pulse") {
            ++clock_.uiTicks;
            return;
        }
        error = rules.apply(event);
        if (error)
            return;
        if (rules.state() == Phase::Playing) {
            if (!clock_.timers.schedule(owner_, TimeDomain::Game, 1, false, Finish)
                || !clock_.timers.schedule(owner_, TimeDomain::Ui, 1, true, Pulse))
                error = "ARP-ROUND-TIMER";
        } else if (!gameObject()->scene()->queueEvent({score_, "RoundCleared", {}}))
            error = "ARP-ROUND-EVENT";
    }

    enum Alarm : unsigned { Finish = 1, Pulse };

    Rules rules{Phase::Waiting,
        {{{Phase::Waiting, "Begin", Phase::Playing}, {Phase::Playing, "Finish", Phase::Cleared}}}};
    const char* error = nullptr;

private:
    RoundClock& clock_;
    GameObjectId score_;
    core::PoolHandle owner_;
};

const char* runRound(unsigned award, unsigned& points, unsigned initial = 0)
{
    if (initial > RoundScore::maxPoints || award > RoundScore::maxPoints - initial)
        return "ARP-ROUND-TOTAL-LIMIT";
    RoundClock clock;
    Scene scene("Round");
    scene.configureEventCapacity(2);
    auto& scoreboard = scene.createObject("Score");
    auto& object = scene.createObject("Round");
    const auto id = object.id();
    if (!scene.reparent(id, scene.rootId()).ok()
        || !scene.reparent(scoreboard.id(), scene.rootId()).ok())
        return "ARP-ROUND-PARENT";
    auto& score = scoreboard.addComponent<Score>(award, initial);
    auto& round = object.addComponent<Round>(clock, scoreboard.id());
    // Root, Round and Score each have a mandatory transform, plus two behaviours.
    SceneUpdateOptions tick{0, 0, 3, 5, 0};
    if (!scene.update(tick).ok())
        return "ARP-ROUND-UPDATE";
    round.setEnabled(false);
    ++tick.frameIndex;
    if (!scene.update(tick).ok())
        return "ARP-ROUND-DISABLE";
    round.setEnabled(true);
    ++tick.frameIndex;
    if (!scene.update(tick).ok() || clock.enables != 2 || clock.starts != 1 || clock.disables != 1)
        return "ARP-ROUND-LIFECYCLE";
    if (!scene.queueEvent({id, "Begin", {}}) || !scene.dispatchEvents(tick).ok())
        return "ARP-ROUND-BEGIN";
    if (round.error)
        return round.error;

    // First checkpoint is paused. Advance Game and Ui independently.
    for (const bool paused : {true, false}) {
        ++tick.frameIndex;
        tick.deltaSeconds = paused ? 0 : 1;
        tick.unscaledDeltaSeconds = 1;
        if (!scene.update(tick).ok()
            || !clock.timers.advance(tick.deltaSeconds, tick.unscaledDeltaSeconds))
            return "ARP-ROUND-ADVANCE";
        for (const auto& event : clock.timers.events()) {
            const auto* target = clock.owners.get(event.owner);
            if (!target || (event.eventId != Round::Pulse && event.eventId != Round::Finish))
                return "ARP-ROUND-ALARM";
            if (!scene.queueEvent(
                    {*target, event.eventId == Round::Pulse ? "Pulse" : "Finish", {}}))
                return "ARP-ROUND-EVENT";
        }
        if (!scene.dispatchEvents(tick).ok())
            return "ARP-ROUND-DISPATCH";
        if (round.error)
            return round.error;
        if (round.rules.state() != (paused ? Phase::Playing : Phase::Cleared)
            || clock.uiTicks != (paused ? 1u : 2u))
            return "ARP-ROUND-PAUSE";
    }
    // The first dispatch queued RoundCleared for the next dispatch boundary.
    if (score.points != initial || !scene.dispatchEvents(tick).ok()
        || score.points != initial + award)
        return "ARP-ROUND-SCORE";
    points = score.points;
    if (!scene.destroyObject(id).ok() || scene.findObject(id) || clock.destroys != 1
        || clock.disables != 2 || clock.timers.liveCount() || clock.owners.liveCount()
        || scene.queueEvent({id, "Begin", {}}))
        return "ARP-ROUND-DESTROY";
    std::printf("{\"starts\":%u,\"enables\":%u,\"disables\":%u,\"destroys\":%u,"
                "\"uiTicks\":%u,\"liveTimers\":%u,\"points\":%u,\"phase\":\"Cleared\"}\n",
        clock.starts,
        clock.enables,
        clock.disables,
        clock.destroys,
        clock.uiTicks,
        clock.timers.liveCount(),
        points);
    return nullptr;
}

const char* checkContracts()
{
    Rules duplicate(Phase::Waiting,
        {{{Phase::Waiting, "Go", Phase::Playing}, {Phase::Waiting, "Go", Phase::Cleared}}});
    const auto* rejected = duplicate.apply({{}, "Go", {}});
    if (!rejected || std::string_view(rejected) != "ARP-STATE-DUPLICATE-TRANSITION"
        || duplicate.state() != Phase::Waiting)
        return "ARP-ROUND-DUPLICATE";
    Rules rules(Phase::Waiting,
        {{{Phase::Waiting, "Go", Phase::Playing}, {Phase::Playing, "Go", Phase::Cleared}}});
    rejected = rules.apply({{}, "Finish", {}});
    if (!rejected || std::string_view(rejected) != "ARP-STATE-TRANSITION-REJECTED"
        || rules.state() != Phase::Waiting || rules.apply({{}, "Go", {}})
        || rules.state() != Phase::Playing || rules.apply({{}, "Go", {}})
        || rules.state() != Phase::Cleared)
        return "ARP-ROUND-RULES";
    Scene scene("Contract");
    auto& object = scene.createObject("Bounded");
    if (!scene.reparent(object.id(), scene.rootId()).ok())
        return "ARP-ROUND-PARENT";
    const auto denied = scene.update({0, 0, 2, 1, 0});
    if (denied.ok() || denied.diagnostic().message != "ARP-SCENE-COMPONENT-BUDGET")
        return "ARP-ROUND-BUDGET";
    scene.configureEventCapacity(1);
    if (!scene.queueEvent({object.id(), "A", {}}) || scene.queueEvent({object.id(), "B", {}}))
        return "ARP-ROUND-CAPACITY";
    RoundClock clock;
    auto owner = clock.owners.emplace(object.id());
    if (!clock.timers.schedule(owner, TimeDomain::Game, 1, true, Round::Finish)
        || clock.timers.advance(3, 0) || !clock.timers.advance(1, 0)
        || clock.timers.events().size() != 1)
        return "ARP-ROUND-OVERFLOW";
    unsigned points = 0;
    return runRound(12, points);
}

int checkpoint(const core::pmr::String& path, unsigned award, bool restore)
{
    using namespace core::io;
    AtomicFileService files(1, 4096);
    VersionedYamlStore<RoundScore> store(files);
    // Cold command-line boundary only. In game, take on later owner ticks.
    const auto finish = [&](core::PoolHandle request, AtomicFileResult& result) {
        if (!request) {
            std::fprintf(stderr, "ARP-ROUND-SAVE-REQUEST %s\n", files.diagnostic());
            return false;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!store.take(request, result)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::fputs("ARP-ROUND-SAVE-TIMEOUT\n", stderr);
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (!result.success) {
            std::fprintf(stderr, "ARP-ROUND-SAVE %s\n", result.diagnostic.c_str());
            return false;
        }
        return true;
    };
    AtomicFileResult snapshot;
    unsigned initial = 0;
    if (restore) {
        if (!finish(store.load(path), snapshot))
            return 1;
        const auto document = core::YamlContract::parseSingleDocument(
            {reinterpret_cast<const char*>(snapshot.bytes.data()), snapshot.bytes.size()});
        const auto saved = core::YamlContract::uint32(document, "points");
        Scene results("Results");
        auto& object = results.createObject("Score");
        auto& score = object.addComponent<Score>(0, saved);
        if (!results.reparent(object.id(), results.rootId()).ok()
            || !results.update({0, 0, 2, 3, 0}).ok() || score.points != saved) {
            std::fputs("ARP-ROUND-RESTORE\n", stderr);
            return 1;
        }
        initial = score.points;
        std::printf("{\"scene\":\"Results\",\"points\":%u}\n", initial);
        if (!award)
            return 0;
    }
    // The results scene is gone. Transfer only the validated score and original bytes.
    unsigned points = 0;
    if (const auto* error = runRound(award, points, initial)) {
        std::fprintf(stderr, "%s\n", error);
        return 1;
    }
    const auto yaml = RoundScore::encode(points);
    const auto request = restore ? store.saveIfUnchanged(path, yaml, std::move(snapshot.bytes))
                                 : store.save(path, yaml);
    AtomicFileResult written;
    if (!finish(request, written))
        return 1;
    if (!written.committed) {
        std::fputs("ARP-ROUND-NOT-COMMITTED\n", stderr);
        return 1;
    }
    std::printf("{\"committed\":true,\"points\":%u}\n", points);
    return 0;
}
} // namespace

int wmain(int argc, wchar_t** argv)
try {
    const auto mode = argc > 1 ? std::wstring_view(argv[1]) : std::wstring_view{};
    if ((argc == 2 && mode == L"--check") || (argc == 3 && mode == L"--pending")) {
        if (const auto* error = mode == L"--pending" ? pendingReward(argv[2]) : checkContracts()) {
            std::fprintf(stderr, "%s\n", error);
            return 1;
        }
        return 0;
    }
    if (argc == 3 && mode == L"--resume")
        return checkpoint(core::FilePath::utf8(std::filesystem::absolute(argv[2])), 0, true);
    if (argc != 4 || (mode != L"--save" && mode != L"--continue")) {
        std::fputs(
            "ARP-ROUND-ARGS --check | --pending deliver|replace|expired|full | --save path points | --resume path | --continue path award\n",
            stderr);
        return 2;
    }
    const auto input = core::FilePath::utf8(argv[3]);
    unsigned award = 0;
    const auto end = input.data() + input.size();
    const auto result = std::from_chars(input.data(), end, award);
    if (result.ec != std::errc{} || result.ptr != end || !award || award > RoundScore::maxPoints) {
        std::fputs("ARP-ROUND-POINTS\n", stderr);
        return 2;
    }
    return checkpoint(
        core::FilePath::utf8(std::filesystem::absolute(argv[2])), award, mode == L"--continue");
} catch (...) {
    std::fputs("ARP-ROUND-EXCEPTION\n", stderr);
    return 1;
}
