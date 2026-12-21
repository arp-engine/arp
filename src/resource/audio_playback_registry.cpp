#include "resource/audio_playback_registry.h"

namespace arp::resource {
AudioPlaybackRegistry::AudioPlaybackRegistry(ResourceManager& manager, audio::AudioSystem& audio)
    : manager_(manager), audio_(audio)
{
    manager_.addLifecycleObserver(*this);
}

AudioPlaybackRegistry::~AudioPlaybackRegistry()
{
    manager_.removeLifecycleObserver(*this);
}

AudioPlaybackRegistry::Entry* AudioPlaybackRegistry::reserve(
    const ResourceHandle<AudioClipResource>& clip) noexcept
{
    if (!clip.ready())
        return {};
    // Reclaim one-shots while their completions are still observable. Never
    // publish a borrowed PCM view unless a tracking slot is available.
    Entry* available = nullptr;
    for (auto& entry : entries_) {
        if (entry.voice.valid() && audio_.completionObserved(entry.voice))
            entry.voice = {};
        if (!entry.voice.valid() && !available)
            available = &entry;
    }
    if (!available)
        return {};
    available->resourceId = clip.id();
    available->generation = clip.generation();
    available->stopRequested = false;
    return available;
}

audio::VoiceId AudioPlaybackRegistry::play(
    const ResourceHandle<AudioClipResource>& clip, audio::AudioPlayRequest request) noexcept
{
    auto* available = reserve(clip);
    if (!available)
        return {};
    request.clip = clip.get()->view();
    available->voice = audio_.play(request);
    return available->voice;
}

void AudioPlaybackRegistry::stop(Entry& entry) noexcept
{
    if (entry.voice.valid() && !entry.stopRequested && !audio_.completionObserved(entry.voice))
        entry.stopRequested = audio_.stop(entry.voice) == audio::AudioStatus::Ready;
}

bool AudioPlaybackRegistry::beforeResourceUnload(NameView resourceId) noexcept
{
    bool complete = true;
    for (auto& entry : entries_)
        if (entry.resourceId == resourceId && entry.voice.valid()) {
            stop(entry);
            if (!audio_.completionObserved(entry.voice))
                complete = false;
            else
                entry = {};
        }
    return complete;
}

bool AudioPlaybackRegistry::beforeRetiredResourcesRelease() noexcept
{
    bool complete = true;
    for (auto& entry : entries_)
        if (entry.voice.valid()) {
            stop(entry);
            if (!audio_.completionObserved(entry.voice))
                complete = false;
            else
                entry = {};
        }
    return complete;
}
} // namespace arp::resource
