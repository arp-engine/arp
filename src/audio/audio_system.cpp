#include "audio/audio_system.h"

#include "audio/miniaudio_backend.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <thread>
#include <utility>

namespace arp::audio {

namespace detail {
struct AudioCommandIdentity {
    const std::thread::id producer = std::this_thread::get_id();
    std::atomic<std::uint64_t> nextVoice{1u};
};
} // namespace detail

namespace {
constexpr std::size_t busIndex(AudioBus bus)
{
    return static_cast<std::size_t>(bus);
}

bool validSpatial(const AudioSpatialParams& value)
{
    return std::isfinite(value.position.x) && std::isfinite(value.position.y)
        && std::isfinite(value.position.z) && std::isfinite(value.minDistance)
        && std::isfinite(value.maxDistance) && value.minDistance > 0.0f
        && value.maxDistance >= value.minDistance && value.spatialBlend >= 0.0f
        && value.spatialBlend <= 1.0f;
}

bool validVolume(float volume)
{
    return std::isfinite(volume) && volume >= 0.0f;
}

bool validListener(const AudioListenerState& listener)
{
    return std::isfinite(listener.position.x) && std::isfinite(listener.position.y)
        && std::isfinite(listener.position.z);
}

bool validRequest(const AudioPlayRequest& request)
{
    return request.clip.valid() && validVolume(request.volume)
        && busIndex(request.bus) < busIndex(AudioBus::Count) && validSpatial(request.spatial);
}

VoiceId allocateVoice(detail::AudioCommandIdentity& identity) noexcept
{
    auto value = identity.nextVoice.load(std::memory_order_relaxed);
    while (value != std::numeric_limits<std::uint64_t>::max()) {
        if (identity.nextVoice.compare_exchange_weak(value, value + 1u, std::memory_order_relaxed))
            return {value};
    }
    return {};
}
} // namespace

AudioCommandBatch::AudioCommandBatch(
    core::SharedPtr<detail::AudioCommandIdentity> identity) noexcept
    : identity_(std::move(identity))
{}

AudioCommandBatch::AudioCommandBatch(AudioCommandBatch&& other) noexcept
    : identity_(std::move(other.identity_)), commands_(other.commands_),
      size_(std::exchange(other.size_, 0u)),
      status_(std::exchange(other.status_, AudioBatchStatus::AlreadySubmitted))
{}

AudioCommandBatch& AudioCommandBatch::operator=(AudioCommandBatch&& other) noexcept
{
    if (this != &other) {
        identity_ = std::move(other.identity_);
        commands_ = other.commands_;
        size_ = std::exchange(other.size_, 0u);
        status_ = std::exchange(other.status_, AudioBatchStatus::AlreadySubmitted);
    }
    return *this;
}

AudioBatchStatus AudioCommandBatch::status() const noexcept
{
    if (identity_ && identity_->producer != std::this_thread::get_id())
        return AudioBatchStatus::WrongThread;
    return status_;
}

AudioBatchStatus AudioCommandBatch::append(const Command& command, bool valid) noexcept
{
    const auto current = status();
    if (current != AudioBatchStatus::Ready)
        return current;
    if (!valid)
        return status_ = AudioBatchStatus::InvalidCommand;
    if (size_ == commands_.size())
        return status_ = AudioBatchStatus::CapacityExceeded;
    commands_[size_++] = command;
    return AudioBatchStatus::Ready;
}

VoiceId AudioCommandBatch::play(const AudioPlayRequest& request) noexcept
{
    Command command;
    command.type = CommandType::Play;
    command.request = request;
    if (append(command, validRequest(request)) != AudioBatchStatus::Ready)
        return {};
    const auto voice = allocateVoice(*identity_);
    if (!voice.valid()) {
        status_ = AudioBatchStatus::VoiceIdExhausted;
        return {};
    }
    commands_[size_ - 1u].voice = voice;
    return voice;
}

AudioBatchStatus AudioCommandBatch::stop(VoiceId voice) noexcept
{
    Command command;
    command.type = CommandType::Stop;
    command.voice = voice;
    return append(command, voice.valid());
}

AudioBatchStatus AudioCommandBatch::setVolume(VoiceId voice, float volume) noexcept
{
    Command command;
    command.type = CommandType::SetVolume;
    command.voice = voice;
    command.volume = volume;
    return append(command, voice.valid() && validVolume(volume));
}

AudioBatchStatus AudioCommandBatch::setPosition(VoiceId voice, AudioSpatialParams spatial) noexcept
{
    Command command;
    command.type = CommandType::SetPosition;
    command.voice = voice;
    command.request.spatial = spatial;
    return append(command, voice.valid() && validSpatial(spatial));
}

AudioBatchStatus AudioCommandBatch::setBusVolume(AudioBus bus, float volume) noexcept
{
    Command command;
    command.type = CommandType::SetBusVolume;
    command.bus = bus;
    command.volume = volume;
    return append(command, busIndex(bus) < busIndex(AudioBus::Count) && validVolume(volume));
}

AudioBatchStatus AudioCommandBatch::setListener(AudioListenerState listener) noexcept
{
    Command command;
    command.type = CommandType::SetListener;
    command.listener = listener;
    return append(command, validListener(listener));
}

AudioBatchStatus AudioCommandBatch::suspend() noexcept
{
    Command command;
    command.type = CommandType::Suspend;
    return append(command);
}

AudioBatchStatus AudioCommandBatch::resume() noexcept
{
    Command command;
    command.type = CommandType::Resume;
    return append(command);
}

AudioSystem::AudioSystem(AudioSystemDesc desc)
    : desc_(desc), commandIdentity_(core::makeShared<detail::AudioCommandIdentity>())
{
    if (desc_.maxVoices == 0u || desc_.maxVoices > kMaxAudioVoices) {
        status_ = AudioStatus::InvalidConfiguration;
        return;
    }
    backend_ = core::makeUnique<MiniaudioBackend>(*this);
    if (desc_.startDevice)
        startDevice();
}

AudioSystem::~AudioSystem()
{
    stopDevice();
}

AudioStatus AudioSystem::status() const noexcept
{
    return status_;
}

bool AudioSystem::startDevice() noexcept
{
    if (status_ == AudioStatus::InvalidConfiguration || !backend_)
        return false;
    if (backend_->running())
        return true;
    if (!backend_->start()) {
        status_ = AudioStatus::DeviceUnavailable;
        return false;
    }
    status_ = AudioStatus::Ready;
    return true;
}

void AudioSystem::stopDevice() noexcept
{
    if (backend_)
        backend_->stop();
}

VoiceId AudioSystem::play(AudioClipView clip, float volume, bool loop) noexcept
{
    return play({clip, volume, loop});
}

VoiceId AudioSystem::play(const AudioPlayRequest& request) noexcept
{
    if (!validRequest(request))
        return {};
    const auto voice = allocateVoice(*commandIdentity_);
    if (!voice.valid())
        return {};
    Command command;
    command.type = CommandType::Play;
    command.voice = voice;
    command.request = request;
    return enqueue(command) ? voice : VoiceId{};
}

AudioStatus AudioSystem::stop(VoiceId voice) noexcept
{
    Command command;
    command.type = CommandType::Stop;
    command.voice = voice;
    return !voice.valid() ? AudioStatus::InvalidConfiguration
                          : (enqueue(command) ? AudioStatus::Ready : AudioStatus::CommandQueueFull);
}

AudioStatus AudioSystem::setVolume(VoiceId voice, float volume) noexcept
{
    Command command;
    command.type = CommandType::SetVolume;
    command.voice = voice;
    command.volume = volume;
    return !voice.valid() || !validVolume(volume)
        ? AudioStatus::InvalidConfiguration
        : (enqueue(command) ? AudioStatus::Ready : AudioStatus::CommandQueueFull);
}

AudioStatus AudioSystem::setPosition(VoiceId voice, AudioSpatialParams spatial) noexcept
{
    Command command;
    command.type = CommandType::SetPosition;
    command.voice = voice;
    command.request.spatial = spatial;
    return !voice.valid() || !validSpatial(spatial)
        ? AudioStatus::InvalidConfiguration
        : (enqueue(command) ? AudioStatus::Ready : AudioStatus::CommandQueueFull);
}

AudioStatus AudioSystem::setBusVolume(AudioBus bus, float volume) noexcept
{
    Command command;
    command.type = CommandType::SetBusVolume;
    command.bus = bus;
    command.volume = volume;
    return busIndex(bus) >= busVolumes_.size() || !validVolume(volume)
        ? AudioStatus::InvalidConfiguration
        : (enqueue(command) ? AudioStatus::Ready : AudioStatus::CommandQueueFull);
}

AudioStatus AudioSystem::setListener(AudioListenerState listener) noexcept
{
    Command command;
    command.type = CommandType::SetListener;
    command.listener = listener;
    return !validListener(listener)
        ? AudioStatus::InvalidConfiguration
        : (enqueue(command) ? AudioStatus::Ready : AudioStatus::CommandQueueFull);
}

bool AudioSystem::completionObserved(VoiceId voice) const noexcept
{
    if (!voice.valid())
        return true;
    for (const auto& completed : completedVoices_)
        if (completed.load(std::memory_order_acquire) == voice.value)
            return true;
    return false;
}

void AudioSystem::suspend() noexcept
{
    Command command;
    command.type = CommandType::Suspend;
    enqueue(command);
}

void AudioSystem::resume() noexcept
{
    Command command;
    command.type = CommandType::Resume;
    enqueue(command);
}

AudioCommandBatch AudioSystem::beginCommandBatch() const noexcept
{
    return AudioCommandBatch(commandIdentity_);
}

AudioBatchStatus AudioSystem::submitBatch(AudioCommandBatch& batch) noexcept
{
    return submitBatches({&batch});
}

AudioBatchStatus AudioSystem::submitBatches(
    std::initializer_list<AudioCommandBatch*> batches) noexcept
{
    if (batches.size() == 0u)
        return AudioBatchStatus::InvalidCommand;
    if (batches.size() >= kAudioCommandCapacity)
        return AudioBatchStatus::CapacityExceeded;
    std::size_t count = 0u;
    for (auto current = batches.begin(); current != batches.end(); ++current) {
        auto* batch = *current;
        if (!batch)
            return AudioBatchStatus::InvalidCommand;
        for (auto previous = batches.begin(); previous != current; ++previous)
            if (*previous == batch)
                return AudioBatchStatus::InvalidCommand;
        const auto status = batch->status();
        if (status != AudioBatchStatus::Ready)
            return status;
        if (batch->identity_ != commandIdentity_)
            return AudioBatchStatus::WrongOwner;
        if (batch->size_ > kAudioCommandCapacity - 1u - count)
            return AudioBatchStatus::CapacityExceeded;
        count += batch->size_;
    }
    if (status_ == AudioStatus::InvalidConfiguration)
        return AudioBatchStatus::InvalidConfiguration;
    const auto write = commandWrite_.load(std::memory_order_relaxed);
    const auto read = commandRead_.load(std::memory_order_acquire);
    const auto available = (read + kAudioCommandCapacity - write - 1u) % kAudioCommandCapacity;
    if (count > available)
        return AudioBatchStatus::QueueFull;
    auto next = write;
    for (auto* batch : batches)
        for (std::size_t i = 0; i < batch->size_; ++i) {
            commands_[next] = batch->commands_[i];
            next = (next + 1u) % kAudioCommandCapacity;
        }
    submittedCommands_.fetch_add(count, std::memory_order_relaxed);
    commandWrite_.store(next, std::memory_order_release);
    for (auto* batch : batches) {
        batch->status_ = AudioBatchStatus::AlreadySubmitted;
        batch->size_ = 0u;
        batch->identity_.reset();
    }
    return AudioBatchStatus::Ready;
}

bool AudioSystem::enqueue(const Command& command) noexcept
{
    const auto write = commandWrite_.load(std::memory_order_relaxed);
    const auto next = (write + 1u) % kAudioCommandCapacity;
    if (next == commandRead_.load(std::memory_order_acquire)) {
        droppedCommands_.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    commands_[write] = command;
    commandWrite_.store(next, std::memory_order_release);
    submittedCommands_.fetch_add(1u, std::memory_order_relaxed);
    return true;
}

bool AudioSystem::dequeue(Command& command) noexcept
{
    const auto read = commandRead_.load(std::memory_order_relaxed);
    if (read == commandWrite_.load(std::memory_order_acquire))
        return false;
    command = commands_[read];
    commandRead_.store((read + 1u) % kAudioCommandCapacity, std::memory_order_release);
    return true;
}

void AudioSystem::consumeCommands() noexcept
{
    Command command;
    while (dequeue(command))
        apply(command);
}

void AudioSystem::apply(const Command& command) noexcept
{
    if (command.type == CommandType::Play) {
        for (std::uint32_t i = 0u; i < desc_.maxVoices; ++i)
            if (!voices_[i].active) {
                auto& voice = voices_[i];
                voice = {};
                voice.id = command.voice;
                voice.clip = command.request.clip;
                voice.volume = command.request.volume;
                voice.loop = command.request.loop || command.request.clip.hasLoopPoints;
                voice.bus = command.request.bus;
                voice.spatial = command.request.spatial;
                voice.active = true;
                activeVoices_.fetch_add(1u, std::memory_order_relaxed);
                return;
            }
        droppedCommands_.fetch_add(1u, std::memory_order_relaxed);
        // The accepted play can no longer consume its borrowed samples.
        recordCompletion(command.voice);
        return;
    }
    if (command.type == CommandType::SetBusVolume) {
        busVolumes_[busIndex(command.bus)] = command.volume;
        return;
    }
    if (command.type == CommandType::SetListener) {
        listener_ = command.listener;
        return;
    }
    if (command.type == CommandType::Suspend) {
        suspended_ = true;
        return;
    }
    if (command.type == CommandType::Resume) {
        suspended_ = false;
        return;
    }
    for (auto& voice : voices_)
        if (voice.active && voice.id.value == command.voice.value) {
            if (command.type == CommandType::Stop) {
                voice.active = false;
                activeVoices_.fetch_sub(1u, std::memory_order_relaxed);
                recordCompletion(voice.id);
            } else if (command.type == CommandType::SetVolume)
                voice.volume = command.volume;
            else if (command.type == CommandType::SetPosition)
                voice.spatial = command.request.spatial;
            return;
        }
}

void AudioSystem::render(float* output, std::uint32_t frames) noexcept
{
    if (output == nullptr)
        return;
    std::memset(output, 0, static_cast<std::size_t>(frames) * kAudioOutputChannels * sizeof(float));
    consumeCommands();
    if (!suspended_)
        for (auto& voice : voices_)
            if (voice.active)
                renderVoice(voice, output, frames);
    renderedFrames_.fetch_add(frames, std::memory_order_relaxed);
}

void AudioSystem::renderVoice(Voice& voice, float* output, std::uint32_t frames) noexcept
{
    const auto range = core::distance(voice.spatial.position, listener_.position);
    const auto attenuated = range <= voice.spatial.minDistance
        ? 1.0f
        : (range >= voice.spatial.maxDistance ? 0.0f
                                              : 1.0f
                      - (range - voice.spatial.minDistance)
                          / (voice.spatial.maxDistance - voice.spatial.minDistance));
    const auto offsetX = voice.spatial.position.x - listener_.position.x;
    const auto pan = range > 0.0001f ? offsetX / range : 0.0f;
    const auto spatialLeft = std::sqrt(0.5f * (1.0f - pan));
    const auto spatialRight = std::sqrt(0.5f * (1.0f + pan));
    const auto master = busVolumes_[busIndex(AudioBus::Master)].load(std::memory_order_relaxed);
    const auto bus = voice.bus == AudioBus::Master
        ? 1.f
        : busVolumes_[busIndex(voice.bus)].load(std::memory_order_relaxed);
    const auto gain = voice.volume * master * bus;
    const auto leftGain = gain
        * ((1.0f - voice.spatial.spatialBlend)
            + voice.spatial.spatialBlend * attenuated * spatialLeft);
    const auto rightGain = gain
        * ((1.0f - voice.spatial.spatialBlend)
            + voice.spatial.spatialBlend * attenuated * spatialRight);
    const auto loopEnd = voice.clip.hasLoopPoints ? voice.clip.loopEndFrame : voice.clip.frameCount;
    const auto loopStart = voice.clip.hasLoopPoints ? voice.clip.loopStartFrame : 0u;
    for (std::uint32_t frame = 0u; frame < frames; ++frame) {
        if (voice.frameCursor == loopEnd) {
            if (!voice.loop) {
                voice.active = false;
                activeVoices_.fetch_sub(1u, std::memory_order_relaxed);
                recordCompletion(voice.id);
                return;
            }
            voice.frameCursor = loopStart;
        }
        const auto sample = voice.frameCursor * voice.clip.channels;
        const float left = voice.clip.samples[sample];
        const float right = voice.clip.channels == 1u ? left : voice.clip.samples[sample + 1u];
        output[frame * 2u] += left * leftGain;
        output[frame * 2u + 1u] += right * rightGain;
        ++voice.frameCursor;
    }
}

void AudioSystem::recordCompletion(VoiceId voice) noexcept
{
    const auto index = completionWrite_.fetch_add(1u, std::memory_order_relaxed) % kMaxAudioVoices;
    completedVoices_[index].store(voice.value, std::memory_order_release);
}

AudioTelemetry AudioSystem::telemetry() const noexcept
{
    AudioTelemetry result{activeVoices_.load(),
        submittedCommands_.load(),
        droppedCommands_.load(),
        renderedFrames_.load(),
        backend_ && backend_->running()};
    for (std::size_t i = 0; i < busVolumes_.size(); ++i)
        result.busVolumes[i] = busVolumes_[i].load(std::memory_order_relaxed);
    return result;
}

} // namespace arp::audio
