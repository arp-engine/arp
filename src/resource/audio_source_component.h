#pragma once
#include "audio/audio_components.h"
#include "resource/audio_playback_registry.h"

namespace arp::resource {
// Use the registry when resources can be unloaded or replaced during playback.
// It must outlive the components and their pending mixer commands.
ACLASS(Ownership = Engine, Lifecycle = Explicit)

class AudioResourceSourceComponent final : public audio::AudioSourceComponent {
public:
    explicit AudioResourceSourceComponent(AudioPlaybackRegistry& playback)
        : AudioSourceComponent(sourceDesc(&playback.audio_)), resources_(playback.manager_),
          playback_(&playback)
    {}

    // Fixed-residency hosts keep all clips loaded until the mixer has stopped.
    AudioResourceSourceComponent(ResourceManager& resources, audio::AudioSystem* audio)
        : AudioSourceComponent(sourceDesc(audio)), resources_(resources)
    {}

    const char* scriptTypeName() const override { return "AudioResourceSourceComponent"; }
    AFUNC()

    bool play_resource(const core::pmr::String& id, float volume, int bus, bool loop)
    {
        auto clip = resources_.find<AudioClipResource>(id);
        if (!clip.ready() || bus < 0 || bus >= int(audio::AudioBus::Count))
            return false;
        auto* entry = playback_ ? playback_->reserve(clip) : nullptr;
        if (playback_ && !entry)
            return false;
        if (!playClip(clip.get()->view(), volume, audio::AudioBus(bus), loop))
            return false;
        if (entry)
            entry->voice = voice();
        return true;
    }
    AFUNC()

    bool set_bus_volume(int bus, float volume)
    {
        return bus >= 0 && bus < int(audio::AudioBus::Count)
            && setBusVolume(audio::AudioBus(bus), volume);
    }

private:
    static audio::AudioSourceComponentDesc sourceDesc(audio::AudioSystem* audio)
    {
        audio::AudioSourceComponentDesc desc;
        desc.system = audio;
        desc.playOnEnable = false;
        return desc;
    }

    ResourceManager& resources_;
    AudioPlaybackRegistry* playback_ = nullptr;
};
} // namespace arp::resource
