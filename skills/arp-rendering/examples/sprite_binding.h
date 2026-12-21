#pragma once

#include <cstdint>

namespace project {
inline constexpr auto atlasId = "00000000-0000-4000-8000-000000000001";
inline constexpr float viewPixelsPerUnit = 128;
inline constexpr float scriptViewPixelsPerUnit = 90;
inline constexpr auto particleSlice = "right";

inline constexpr struct SpriteFrame {
    const char* id;
    const char* slice;
    std::uint32_t event;
    double seconds;
} spriteFrames[] = {
    {"00000000-0000-4000-8000-000000000002", "left", 101, 0.125},
    {"00000000-0000-4000-8000-000000000003", "right", 102, 0.125},
};
} // namespace project
