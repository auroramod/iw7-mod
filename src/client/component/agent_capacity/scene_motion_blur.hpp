#pragma once
#include <array>
#include <cstdint>

namespace scene_motion_blur {
inline constexpr std::uintptr_t frames = 0x148F73100ull, frame_stride = 0x5BD280;
inline constexpr std::uintptr_t current_frame = 0x148F73088ull, frame_count = 0x148210F40ull;
inline constexpr std::uint32_t stock_base = 0x577180, stock_bytes = 0x10000;
inline constexpr std::uint32_t storage_bytes = 0x40000, limit = 0x3FFF0;
static_assert(limit / 4 < 0xFFFF);  // absent motion blur in the u16 surface field

inline constexpr bool before_first_frame(std::uint32_t publications, std::uintptr_t front_end) {
    return publications == 0 && front_end == 0;
}

struct site {
    std::uintptr_t address;
    unsigned length, field;
    std::array<std::uint8_t, 8> instruction;
    bool size_limit;
};

// Both writers, both reader forms and the two unsigned bounds from the IW7 renderer.
inline constexpr std::array<site, 6> sites{{
    {0x140DDCD4E, 6, 2, {0x48,0x05,0x80,0x71,0x57,0x00}, false},
    {0x140DE246E, 7, 3, {0x48,0x81,0xC2,0x80,0x71,0x57,0x00}, false},
    {0x140E2D70E, 8, 3, {0x83,0xBC,0x88,0x84,0x71,0x57,0x00,0xFF}, false},
    {0x140E34007, 7, 3, {0x48,0x8D,0x81,0x80,0x71,0x57,0x00}, false},
    {0x140DDCCFE, 5, 1, {0x3D,0x00,0x00,0x01,0x00}, true},
    {0x140DDCE17, 6, 2, {0x81,0xF9,0x00,0x00,0x01,0x00}, true},
}};

inline constexpr std::uint32_t replacement(const site& s, std::uint32_t old, std::uint32_t new_base) {
    return s.size_limit ? limit : new_base + (old - stock_base);
}
}
