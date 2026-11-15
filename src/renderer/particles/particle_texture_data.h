#pragma once

#include "core/memory/cpu_allocator.h"

#include <cstdint>
#include <filesystem>

namespace arp::renderer::particles {

struct ParticleTextureUploadIntent {
    arp::core::pmr::String resourceUsage{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String uploadPolicy{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String requiredFormat{&arp::core::defaultCpuMemoryResource()};
    arp::core::pmr::String requiredDescriptorSet{&arp::core::defaultCpuMemoryResource()};
    bool backendOwnedUploadStaging = false;
};

struct ParticleTextureResourceData {
    arp::core::pmr::String textureResourceId{&arp::core::defaultCpuMemoryResource()};
    std::filesystem::path sourcePath;
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    bool srgb = true;
    arp::core::pmr::Vector<std::uint8_t> rgba8{&arp::core::defaultCpuMemoryResource()};
    ParticleTextureUploadIntent intent;
    bool exposesNativeBackendHandles = false;

    bool valid() const noexcept
    {
        const auto expectedBytes =
            static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4u;
        return !textureResourceId.empty() && width > 0u && height > 0u
            && expectedBytes == rgba8.size();
    }
};

} // namespace arp::renderer::particles
