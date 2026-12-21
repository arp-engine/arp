#include "resource/audio_playback_registry.h"
#include "resource/audio_source_component.h"

#include <cassert>

int main()
{
    arp::core::pmr::Vector<float> samples{&arp::core::defaultCpuMemoryResource()};
    samples = {0.25f, -0.25f, 0.25f, -0.25f};
    constexpr const char* id = "a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a11";
    arp::resource::ResourceManager manager;
    assert(manager.load<arp::resource::AudioClipResource>({}, id, std::move(samples), 2u).success);
    arp::audio::AudioSystem audio({2u, false});
    arp::resource::AudioPlaybackRegistry registry(manager, audio);
    const auto clip = manager.find<arp::resource::AudioClipResource>(id);
    float block[6]{};
    {
        arp::resource::AudioResourceSourceComponent source(registry);
        const auto bus = static_cast<int>(arp::audio::AudioBus::Sfx);
        assert(source.set_bus_volume(bus, .5f));
        assert(source.play_resource(id, 1, bus, true));
        const auto first = source.voice();
        assert(!source.play_resource(id, 2, bus, true));
        assert(!source.play_resource("missing", 1, bus, true));
        audio.render(block, 3);
        assert(block[0] == .125f && block[1] == -.125f);
        source.stop_playback();
        assert(!manager.unload(id).success && clip.ready());
        audio.render(block, 1);
        assert(audio.completionObserved(first) && block[0] == 0);
        assert(source.set_bus_volume(bus, 1));
        assert(source.play_resource(id, 1, bus, true));
        audio.render(block, 1);
        assert(audio.telemetry().activeVoices == 1);
    }
    // Neither the component nor its handle survives to guard the queued stop.
    assert(!manager.unload(id).success && clip.ready());
    audio.render(block, 1);
    assert(audio.telemetry().activeVoices == 0);
    for (unsigned i = 0; i < 2 * arp::audio::kMaxAudioVoices; ++i) {
        assert(registry.play(clip, {}).valid());
        audio.render(block, 3);
        assert(block[0] == .25f && block[1] == -.25f);
    }
    arp::audio::AudioPlayRequest music;
    music.loop = true;
    assert(registry.play(clip, music).valid());
    assert(registry.play(clip, music).valid());
    const auto denied = registry.play(clip, music);
    assert(denied.valid());
    audio.render(block, 1);
    assert(audio.telemetry().droppedCommands == 1 && audio.completionObserved(denied));
    for (unsigned i = 1; i < arp::audio::kAudioCommandCapacity; ++i)
        assert(
            audio.setBusVolume(arp::audio::AudioBus::Music, 1) == arp::audio::AudioStatus::Ready);
    // A full queue cannot accept stops. A subsequent unload must retry.
    assert(!manager.unload(id).success);
    audio.render(block, 1);
    assert(audio.telemetry().activeVoices == 2);
    assert(!manager.unload(id).success);
    float output[2]{};
    audio.render(output, 1u);
    assert(manager.unload(id).success);
    assert(!registry.play(clip, music).valid());
}
