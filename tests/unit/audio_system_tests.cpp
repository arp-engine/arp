#include "audio/audio_system.h"

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <limits>
#include <optional>
#include <thread>
#include <utility>

namespace {
using namespace arp::audio;

constexpr std::array<float, 2> signal{1.0f, 1.0f};

AudioPlayRequest loopingSignal()
{
    return {{signal.data(), 1u, kAudioSampleRate, 2u}, 1.0f, true};
}

void candidateAndOwnership()
{
    AudioSystem system({4u, false});
    AudioSystem other({4u, false});
    std::array<float, 2> output{};
    {
        auto discarded = system.beginCommandBatch();
        assert(discarded.play(loopingSignal()).valid());
    }
    system.render(output.data(), 1u);
    assert(output[0] == 0.0f && system.telemetry().submittedCommands == 0u);
    const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
    auto batch = system.beginCommandBatch();
    const auto voice = batch.play(loopingSignal());
    assert(voice.valid());
    assert(batch.setVolume(voice, 0.5f) == AudioBatchStatus::Ready);
    system.render(output.data(), 1u);
    assert(output[0] == 0.0f && batch.size() == 2u);
    assert(other.submitBatch(batch) == AudioBatchStatus::WrongOwner);
    auto moved = std::move(batch);
    assert(system.submitBatch(batch) == AudioBatchStatus::AlreadySubmitted);
    assert(system.submitBatch(moved) == AudioBatchStatus::Ready);
    assert(system.submitBatch(moved) == AudioBatchStatus::AlreadySubmitted);
    assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
    system.render(output.data(), 1u);
    assert(output[0] == 0.5f && system.telemetry().submittedCommands == 2u);
    auto stop = system.beginCommandBatch();
    assert(stop.stop(voice) == AudioBatchStatus::Ready);
    assert(system.submitBatch(stop) == AudioBatchStatus::Ready);
    system.render(output.data(), 1u);
    assert(output[0] == 0.0f && system.completionObserved(voice));

    // A candidate outliving its system holds an identity lease, never a raw
    // AudioSystem pointer. A different system cannot submit it.
    std::optional<AudioCommandBatch> orphan;
    {
        AudioSystem temporary({1u, false});
        orphan.emplace(temporary.beginCommandBatch());
    }
    assert(orphan->play(loopingSignal()).valid());
    assert(system.submitBatch(*orphan) == AudioBatchStatus::WrongOwner);
}

void queueFullAndWraparound()
{
    AudioSystem system({4u, false});
    std::array<float, 2> output{};
    // Leave one slot free; the two-command candidate must publish nothing.
    for (std::size_t i = 0; i < kAudioCommandCapacity - 2u; ++i)
        assert(system.setListener({}) == AudioStatus::Ready);
    auto batch = system.beginCommandBatch();
    const auto voice = batch.play(loopingSignal());
    assert(voice.valid());
    assert(batch.setVolume(voice, 0.25f) == AudioBatchStatus::Ready);
    const auto submitted = system.telemetry().submittedCommands;
    assert(system.submitBatch(batch) == AudioBatchStatus::QueueFull);
    assert(batch.size() == 2u && batch.status() == AudioBatchStatus::Ready);
    assert(system.telemetry().submittedCommands == submitted);
    assert(system.telemetry().droppedCommands == 0u);
    system.render(output.data(), 1u);
    assert(output[0] == 0.0f);
    // write=254: this complete batch crosses the ring boundary.
    assert(system.submitBatch(batch) == AudioBatchStatus::Ready);
    system.render(output.data(), 1u);
    assert(output[0] == 0.25f);
    assert(system.telemetry().submittedCommands == submitted + 2u);

    auto full = system.beginCommandBatch();
    for (std::size_t i = 0; i < kAudioCommandCapacity - 1u; ++i)
        assert(full.setListener({}) == AudioBatchStatus::Ready);
    assert(system.submitBatch(full) == AudioBatchStatus::Ready);
    auto waiting = system.beginCommandBatch();
    assert(waiting.stop(voice) == AudioBatchStatus::Ready);
    assert(system.submitBatch(waiting) == AudioBatchStatus::QueueFull);
    system.render(output.data(), 1u);
    assert(output[0] == 0.25f);
    assert(system.submitBatch(waiting) == AudioBatchStatus::Ready);
    system.render(output.data(), 1u);
    assert(output[0] == 0.0f);
}

void rejectedPrefixAndThreads()
{
    AudioSystem invalidSystem({0u, false});
    auto invalidSystemBatch = invalidSystem.beginCommandBatch();
    assert(invalidSystemBatch.resume() == AudioBatchStatus::Ready);
    assert(invalidSystem.submitBatch(invalidSystemBatch) == AudioBatchStatus::InvalidConfiguration);
    assert(invalidSystem.telemetry().submittedCommands == 0u);
    AudioSystem system({4u, false});
    auto invalid = system.beginCommandBatch();
    assert(invalid.play(loopingSignal()).valid());
    assert(invalid.setBusVolume(AudioBus::Sfx, std::numeric_limits<float>::quiet_NaN())
        == AudioBatchStatus::InvalidCommand);
    assert(invalid.resume() == AudioBatchStatus::InvalidCommand);
    assert(system.submitBatch(invalid) == AudioBatchStatus::InvalidCommand);
    auto overflow = system.beginCommandBatch();
    for (std::size_t i = 0; i < kAudioCommandCapacity - 1u; ++i)
        assert(overflow.resume() == AudioBatchStatus::Ready);
    assert(overflow.suspend() == AudioBatchStatus::CapacityExceeded);
    assert(system.submitBatch(overflow) == AudioBatchStatus::CapacityExceeded);
    assert(system.telemetry().submittedCommands == 0u);

    auto owned = system.beginCommandBatch();
    std::thread foreign([&] {
        assert(owned.status() == AudioBatchStatus::WrongThread);
        assert(!owned.play(loopingSignal()).valid());
        assert(system.submitBatch(owned) == AudioBatchStatus::WrongThread);
        auto foreignBatch = system.beginCommandBatch();
        assert(foreignBatch.resume() == AudioBatchStatus::WrongThread);
        assert(system.submitBatch(foreignBatch) == AudioBatchStatus::WrongThread);
    });
    foreign.join();
    assert(owned.size() == 0u && owned.status() == AudioBatchStatus::Ready);
    assert(owned.resume() == AudioBatchStatus::Ready);
    assert(system.submitBatch(owned) == AudioBatchStatus::Ready);

    // Finite values are a shared single/batch command validation contract.
    auto request = loopingSignal();
    request.volume = std::numeric_limits<float>::infinity();
    assert(!system.play(request).valid());
    auto nonfinite = system.beginCommandBatch();
    assert(!nonfinite.play(request).valid());
    assert(system.submitBatch(nonfinite) == AudioBatchStatus::InvalidCommand);
}

void orderedCommandsAndVoiceLimit()
{
    AudioSystem system({1u, false});
    std::array<float, 2> output{};
    auto batch = system.beginCommandBatch();
    const auto voice = batch.play(loopingSignal());
    assert(voice.valid());
    assert(batch.setListener({{2.0f, 0.0f, 0.0f}}) == AudioBatchStatus::Ready);
    assert(batch.setPosition(voice, {{2.0f, 0.0f, 0.0f}, 1.0f, 25.0f, 0.0f})
        == AudioBatchStatus::Ready);
    assert(batch.setBusVolume(AudioBus::Sfx, 0.5f) == AudioBatchStatus::Ready);
    assert(batch.suspend() == AudioBatchStatus::Ready);
    assert(system.submitBatch(batch) == AudioBatchStatus::Ready);
    system.render(output.data(), 1u);
    assert(output[0] == 0.0f);
    auto resume = system.beginCommandBatch();
    assert(resume.resume() == AudioBatchStatus::Ready);
    assert(system.submitBatch(resume) == AudioBatchStatus::Ready);
    system.render(output.data(), 1u);
    assert(output[0] == 0.5f);
    auto extra = system.beginCommandBatch();
    assert(extra.play(loopingSignal()).valid());
    assert(system.submitBatch(extra) == AudioBatchStatus::Ready);
    system.render(output.data(), 1u);
    assert(output[0] == 0.5f && system.telemetry().droppedCommands == 1u);
    // Queue acceptance deliberately does not promise mixer voice reservation.
}

void concurrentPublication()
{
    AudioSystem system({2u, false});
    auto initial = system.beginCommandBatch();
    auto voice = initial.play(loopingSignal());
    assert(voice.valid() && system.submitBatch(initial) == AudioBatchStatus::Ready);
    std::atomic<bool> finished{false};
    std::atomic<std::uint32_t> rendered{0u};
    std::thread consumer([&] {
        std::array<float, 2> output{};
        do {
            system.render(output.data(), 1u);
            // Every publication replaces exactly one active voice. A visible
            // prefix (Stop without Play) would produce a silent callback.
            assert(output[0] == 1.0f && output[1] == 1.0f);
            rendered.fetch_add(1u, std::memory_order_relaxed);
        } while (!finished.load(std::memory_order_acquire));
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (int i = 0; i < 2000; ++i) {
        auto batch = system.beginCommandBatch();
        assert(batch.stop(voice) == AudioBatchStatus::Ready);
        auto following = system.beginCommandBatch();
        voice = (i % 2 == 0) ? batch.play(loopingSignal()) : following.play(loopingSignal());
        assert(voice.valid());
        AudioBatchStatus status;
        while (
            (status = system.submitBatches({&batch, &following})) == AudioBatchStatus::QueueFull) {
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::yield();
        }
        assert(status == AudioBatchStatus::Ready);
    }
    finished.store(true, std::memory_order_release);
    consumer.join();
    assert(rendered.load() > 0u);
    assert(system.telemetry().submittedCommands == 4001u);
    assert(system.telemetry().droppedCommands == 0u);
}

void groupedPublication()
{
    AudioSystem system({2u, false});
    AudioSystem other({2u, false});
    auto controls = system.beginCommandBatch();
    auto effect = system.beginCommandBatch();
    assert(controls.setBusVolume(AudioBus::Sfx, 0.25f) == AudioBatchStatus::Ready);
    assert(effect.play(loopingSignal()).valid());
    assert(system.submitBatches({}) == AudioBatchStatus::InvalidCommand);
    assert(system.submitBatches({&controls, nullptr}) == AudioBatchStatus::InvalidCommand);
    assert(system.submitBatches({&controls, &controls}) == AudioBatchStatus::InvalidCommand);
    auto foreign = other.beginCommandBatch();
    assert(foreign.resume() == AudioBatchStatus::Ready);
    assert(system.submitBatches({&controls, &foreign}) == AudioBatchStatus::WrongOwner);
    auto invalid = system.beginCommandBatch();
    assert(invalid.stop({}) == AudioBatchStatus::InvalidCommand);
    assert(system.submitBatches({&controls, &invalid}) == AudioBatchStatus::InvalidCommand);
    assert(controls.status() == AudioBatchStatus::Ready && controls.size() == 1u);
    for (std::size_t i = 0; i < kAudioCommandCapacity - 2u; ++i)
        assert(system.setListener({}) == AudioStatus::Ready);
    const auto submitted = system.telemetry().submittedCommands;
    assert(system.submitBatches({&controls, &effect}) == AudioBatchStatus::QueueFull);
    assert(system.telemetry().submittedCommands == submitted);
    assert(controls.size() == 1u && effect.size() == 1u);
    std::array<float, 2> output{};
    system.render(output.data(), 1u);
    assert(output[0] == 0.0f);
    const auto allocations = arp::core::defaultCpuAllocator().stats().allocationCount;
    assert(system.submitBatches({&controls, &effect}) == AudioBatchStatus::Ready);
    assert(arp::core::defaultCpuAllocator().stats().allocationCount == allocations);
    assert(controls.status() == AudioBatchStatus::AlreadySubmitted
        && effect.status() == AudioBatchStatus::AlreadySubmitted);
    system.render(output.data(), 1u);
    assert(output[0] == 0.25f && system.telemetry().submittedCommands == submitted + 2u);
    auto first = system.beginCommandBatch();
    auto second = system.beginCommandBatch();
    for (int i = 0; i < 128; ++i) {
        assert(first.resume() == AudioBatchStatus::Ready);
        assert(second.resume() == AudioBatchStatus::Ready);
    }
    assert(system.submitBatches({&first, &second}) == AudioBatchStatus::CapacityExceeded);
    assert(first.status() == AudioBatchStatus::Ready && second.status() == AudioBatchStatus::Ready);
    std::thread wrongThread([&] {
        assert(system.submitBatches({&first, &second}) == AudioBatchStatus::WrongThread);
    });
    wrongThread.join();
    assert(system.telemetry().submittedCommands == submitted + 2u);
}
} // namespace

int main()
{
    candidateAndOwnership();
    queueFullAndWraparound();
    rejectedPrefixAndThreads();
    orderedCommandsAndVoiceLimit();
    concurrentPublication();
    groupedPublication();
    arp::audio::AudioSystem system({4u, false});
    const std::array<float, 4> samples{0.25f, -0.5f, 0.5f, -0.25f};
    const auto voice = system.play(arp::audio::AudioClipView{samples.data(), 2u, 48000u, 2u}, 0.5f);
    assert(voice.valid());
    std::array<float, 4> output{};
    system.render(output.data(), 2u);
    assert(
        output[0] == 0.125f && output[1] == -0.25f && output[2] == 0.25f && output[3] == -0.125f);
    system.render(output.data(), 1u);
    assert(system.telemetry().activeVoices == 0u);
    assert(system.stop({}) == arp::audio::AudioStatus::InvalidConfiguration);
    assert(!system.play(arp::audio::AudioClipView{samples.data(), 2u, 44100u, 2u}).valid());
    const std::array<float, 2> mono{1.0f, 1.0f};
    arp::audio::AudioPlayRequest request{
        {mono.data(), 1u, 48000u, 2u}, 1.0f, false, arp::audio::AudioBus::Music};
    assert(
        system.setBusVolume(arp::audio::AudioBus::Music, 0.5f) == arp::audio::AudioStatus::Ready);
    assert(system.play(request).valid());
    system.render(output.data(), 1u);
    assert(output[0] == 0.5f && output[1] == 0.5f);
    system.suspend();
    system.render(output.data(), 1u);
    assert(output[0] == 0.0f && output[1] == 0.0f);
    system.resume();
    const std::array<float, 8> looped{0.1f, 0.1f, 0.2f, 0.2f, 0.3f, 0.3f, 0.4f, 0.4f};
    const arp::audio::AudioClipView loopedClip{looped.data(), 4u, 48000u, 2u, true, 1u, 3u};
    assert(system.play(loopedClip).valid());
    std::array<float, 10> loopOutput{};
    system.render(loopOutput.data(), 5u);
    assert(loopOutput[0] == 0.1f && loopOutput[2] == 0.2f && loopOutput[4] == 0.3f
        && loopOutput[6] == 0.2f && loopOutput[8] == 0.3f);
    arp::audio::AudioSystem mixer({3, false});
    assert(mixer.setBusVolume(arp::audio::AudioBus::Master, .5f) == AudioStatus::Ready);
    assert(mixer.setBusVolume(arp::audio::AudioBus::Ui, .25f) == AudioStatus::Ready);
    auto layer = loopingSignal();
    layer.bus = AudioBus::Master;
    assert(mixer.play(layer).valid());
    layer.bus = AudioBus::Ui;
    assert(mixer.play(layer).valid());
    layer.bus = AudioBus::Sfx;
    layer.spatial = {{2, 0, 0}, 1, 3, 1};
    assert(mixer.play(layer).valid());
    mixer.render(output.data(), 1);
    assert(output[0] == .625f && output[1] == .875f);
    assert(mixer.setListener({{4, 0, 0}}) == AudioStatus::Ready);
    mixer.render(output.data(), 1);
    assert(output[0] == .875f && output[1] == .625f);
}
