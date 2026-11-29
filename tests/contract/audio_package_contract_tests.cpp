#include "resource/audio_package.h"

#include <array>
#include <cassert>
#include <filesystem>
#include <fstream>

int main()
{
    const auto path = std::filesystem::temp_directory_path() / "arp_audio_package_fixture.arpaudio";
    arp::resource::AudioPackageData package;
    package.samples = {0.25f, -0.25f, 0.5f, -0.5f};
    package.channels = 2u;
    package.playback = {true, 0u, 2u};
    assert(arp::resource::writeAudioPackage(path, package).empty());
    auto read = arp::resource::readAudioPackage(path, 1024u);
    assert(read.success && read.data.samples == package.samples && read.data.playback.loop);

    assert(!arp::resource::readAudioPackage(path, 1u).success);
    {
        std::fstream corrupt(path, std::ios::binary | std::ios::in | std::ios::out);
        corrupt.seekp(0);
        corrupt.put('X');
    }
    assert(!arp::resource::readAudioPackage(path, 1024u).success);

    assert(arp::resource::writeAudioPackage(path, package).empty());
    {
        std::fstream corrupt(path, std::ios::binary | std::ios::in | std::ios::out);
        corrupt.seekp(-1, std::ios::end);
        corrupt.put('\0');
    }
    assert(!arp::resource::readAudioPackage(path, 1024u).success);

    assert(arp::resource::writeAudioPackage(path, package).empty());
    const auto size = std::filesystem::file_size(path);
    std::filesystem::resize_file(path, size - 1);
    assert(!arp::resource::readAudioPackage(path, 1024u).success);
    std::filesystem::resize_file(path, size + 1);
    assert(!arp::resource::readAudioPackage(path, 1024u).success);

    std::filesystem::remove(path);

    package.playback = {true, 2u, 2u};
    assert(!arp::resource::writeAudioPackage(path, package).empty());

    // Two signed 16-bit mono samples at the mixer rate.
    const std::array<std::uint8_t, 48> wave{'R',
        'I',
        'F',
        'F',
        40,
        0,
        0,
        0,
        'W',
        'A',
        'V',
        'E',
        'f',
        'm',
        't',
        ' ',
        16,
        0,
        0,
        0,
        1,
        0,
        1,
        0,
        128,
        187,
        0,
        0,
        0,
        119,
        1,
        0,
        2,
        0,
        16,
        0,
        'd',
        'a',
        't',
        'a',
        4,
        0,
        0,
        0,
        0,
        64,
        0,
        192};
    arp::audio::AudioMemoryImportDesc source{
        {wave.data(), wave.size()}, arp::audio::AudioSourceFormat::Wave, 1024, 1024, 1024 * 1024};
    assert(arp::resource::writeEncodedAudioPackage(path, source).empty());
    assert(std::filesystem::file_size(path) == 64 + wave.size());
    read = arp::resource::readAudioPackage(path, 1024);
    assert(read.success && read.data.channels == 2 && read.data.samples.size() == 4
        && !read.data.playback.loop);
    assert(read.data.samples[0] == 0.5f && read.data.samples[3] == -0.5f);
    assert(!arp::resource::readAudioPackage(path, 47).success);
    {
        std::fstream corrupt(path, std::ios::binary | std::ios::in | std::ios::out);
        corrupt.seekp(-1, std::ios::end);
        corrupt.put('\0');
    }
    assert(!arp::resource::readAudioPackage(path, 1024).success);
    source.format = arp::audio::AudioSourceFormat::Mp3;
    assert(!arp::resource::writeEncodedAudioPackage(path, source).empty());
    std::filesystem::remove(path);
}
