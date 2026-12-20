#include <std_include.hpp>
#include "agent_capacity.hpp"
#include "loader/component_loader.hpp"
#include "game/game.hpp"
#include "scheduler.hpp"
#include "console/console.hpp"
#include "command.hpp"
#include "agent_capacity/avoidance_clip.hpp"
#include "agent_capacity/frustum_light_sort.hpp"
#include "agent_capacity/scene_motion_blur.hpp"
#include "agent_capacity/scene_surface.hpp"
#include "agent_capacity/scene_surface_wide.hpp"
#include <utils/flags.hpp>
#include <utils/hook.hpp>
#include <shellapi.h>
#include <intrin.h>
#include <malloc.h>
#include <mutex>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>
#pragma comment(lib, "shell32.lib")

namespace agent_capacity {
namespace {
constexpr std::uintptr_t image_base = 0x140000000ull, image_end = 0x14C301400ull;

layout L{};
std::atomic_bool active{};
std::string contract = "24";

struct buffer { std::uintptr_t data{}; std::size_t bytes{}; };
buffer reserve_code(std::size_t bytes);
buffer agent_pool, sentient_pool, sentient_refs, table8, table20, parts_pool, entity_queue, anim_info_heap, bone_buffer;
buffer state_a, state_c, state_client, state_x;
buffer pool_server[stream_pool_classes], pool_client[stream_pool_classes];
buffer proxy_list;
std::size_t queue_references{};

struct patch { std::uintptr_t address{}; unsigned width{}; std::uint32_t before{}, after{}; bool code{true}; };
std::vector<patch> plan;

buffer reserve(std::size_t bytes) {
    const auto committed = (bytes + 32 + 4095) & ~std::size_t(4095);
    for (unsigned attempt = 0; attempt < 4096; ++attempt) {
        const auto wanted = 0x150000000ull + static_cast<std::uintptr_t>(attempt) * 0x10000;
        auto memory = VirtualAlloc(reinterpret_cast<void*>(wanted), committed, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!memory) continue;
        const auto data = reinterpret_cast<std::uintptr_t>(memory) + 16;
        std::memset(memory, 0xA7, 16);
        std::memset(reinterpret_cast<void*>(data + bytes), 0xA7, 16);
        return {data, bytes};
    }
    throw std::runtime_error("agent capacity: no storage within 2 GB of the image");
}

void readable(std::uintptr_t address, unsigned width) {
    MEMORY_BASIC_INFORMATION info{};
    if (address < image_base || address + width > image_end ||
        VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) ||
        address + width > reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize)
        throw std::runtime_error("agent capacity: address not readable " + std::to_string(address));
}

void add(std::uintptr_t address, std::uint32_t before, std::uint32_t after, unsigned width = 4, bool code = true) {
    readable(address, width);
    std::uint32_t actual{};
    std::memcpy(&actual, reinterpret_cast<void*>(address), width);
    if (actual != before) {
        char text[160];
        sprintf_s(text, "agent capacity: the shipped code differs at %llX (%X, expected %X)",
            static_cast<unsigned long long>(address), actual, before);
        throw std::runtime_error(text);
    }
    if (width < 4 && after >> (8 * width)) throw std::runtime_error("agent capacity: value does not fit its field");
    plan.push_back({address, width, before, after, code});
}
void add1(std::uintptr_t address, std::uint32_t before, std::uint32_t after) { add(address, before, after, 1); }
void add1s(std::uintptr_t address, std::uint32_t before, std::int32_t intended) {
    if (!fits_signed_byte(intended)) {
        char text[160];
        sprintf_s(text, "agent capacity: %d does not fit a signed 8-bit field (the CPU sign-extends the byte at %llX)", intended,
            static_cast<unsigned long long>(address));
        throw std::runtime_error(text);
    }
    add(address, before, static_cast<std::uint8_t>(intended), 1);
}
std::uint8_t unsigned_imm8(std::uint32_t value) {
    if (value > 0xFF) throw std::runtime_error("agent capacity: value does not fit one byte");
    return static_cast<std::uint8_t>(value);
}
void rip(std::uintptr_t field, std::uintptr_t before, std::uintptr_t after, unsigned tail = 0) {
    std::int32_t o{}, n{};
    if (!relative32(before, field + 4 + tail, o) || !relative32(after, field + 4 + tail, n))
        throw std::runtime_error("agent capacity: rip displacement overflow");
    add(field, static_cast<std::uint32_t>(o), static_cast<std::uint32_t>(n));
}
void rva(std::uintptr_t field, std::uint32_t before, std::uintptr_t after) {
    if (after < image_base || after - image_base > 0x7fffffff) throw std::runtime_error("agent capacity: rva overflow");
    add(field, before, static_cast<std::uint32_t>(after - image_base));
}
template <std::size_t N> void block(std::uintptr_t address, const std::array<std::uint8_t, N>& before,
                                    const std::array<std::uint8_t, N>& after) {
    readable(address, static_cast<unsigned>(N));
    if (std::memcmp(reinterpret_cast<void*>(address), before.data(), N))
        throw std::runtime_error("agent capacity: instruction block differs at " + std::to_string(address));
    for (std::size_t i = 0; i < N; ++i) add1(address + i, before[i], after[i]);
}

void wide16(std::uintptr_t address, std::uint32_t value) {
    if (value > 0xFFFF) throw std::runtime_error("agent capacity: value does not fit a 16-bit immediate");
    block(address, std::array<std::uint8_t, 4>{0x66, 0x83, 0xf8, 0x2a},
          std::array<std::uint8_t, 4>{0x66, 0x3d, static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8)});
}

bool write(const patch& item, bool rollback) noexcept {
    DWORD previous{};
    auto address = reinterpret_cast<void*>(item.address);
    if (!VirtualProtect(address, item.width, item.code ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE, &previous)) return false;
    const auto value = rollback ? item.before : item.after;
    std::memcpy(address, &value, item.width);
    const bool flushed = !item.code || FlushInstructionCache(GetCurrentProcess(), address, item.width) != FALSE;
    DWORD ignored{};
    return VirtualProtect(address, item.width, previous, &ignored) && flushed && !std::memcmp(address, &value, item.width);
}

void plan_agents() {
    const auto& l = L;
    add(0x140C18D77, stock_agents, gamestate_agent_byte(l.agents));
    block(0x140C18D6E, std::array<std::uint8_t, 5>{0xe8, 0x35, 0xed, 0x6a, 0x00},
          std::array<std::uint8_t, 5>{0xb8, unsigned_imm8(gamestate_agent_byte(l.agents)), 0, 0, 0});
    if (l.agents > 255) {
        const auto n = l.agents;
        const std::uint8_t n0 = n & 0xff, n1 = (n >> 8) & 0xff, n2 = (n >> 16) & 0xff, n3 = (n >> 24) & 0xff;
        block(0x140C56AF8, std::array<std::uint8_t, 7>{0x0f, 0xb6, 0xbf, 0x46, 0x05, 0x00, 0x00},
                           std::array<std::uint8_t, 7>{0xbf, n0, n1, n2, n3, 0x90, 0x90});
        block(0x1409B266C, std::array<std::uint8_t, 8>{0x44, 0x0f, 0xb6, 0xb0, 0x46, 0x05, 0x00, 0x00},
                           std::array<std::uint8_t, 8>{0x41, 0xbe, n0, n1, n2, n3, 0x90, 0x90});
        block(0x140C1DD99, std::array<std::uint8_t, 7>{0x0f, 0xb6, 0x88, 0x46, 0x05, 0x00, 0x00},
                           std::array<std::uint8_t, 7>{0xb9, n0, n1, n2, n3, 0x90, 0x90});
    }
    add(0x1405AFFF6, stock_characters, l.characters);
    add(0x1405B0000, 58, l.map_start);
    add(0x14B54FA72, 58, l.map_start); add(0x14B54FA7C, 58, l.map_start);
    add(0x140B6686F, 58 * 0x3F8, l.map_start * 0x3F8);
    wide16(0x14077EDEB, l.characters);
    wide16(0x1407801DB, l.characters);
    for (auto f : {0x140BBFAB5ull, 0x140BBFB08ull, 0x1409B7542ull, 0x140C655D8ull, 0x140C65C51ull}) add(f, 6, l.net_id_bits());
    for (auto f : {0x141BB3F50ull, 0x141BB45FCull, 0x141BB4790ull, 0x141BB4A80ull, 0x141BB4D64ull, 0x141BB50C0ull,
                   0x141BB5410ull, 0x141BB576Cull, 0x141BB59F0ull, 0x141BB5C08ull, 0x141BB5FB8ull, 0x141BB61E8ull,
                   0x141BB6634ull, 0x141BB6858ull, 0x141BB6B24ull, 0x141BB6E50ull, 0x141BB71E8ull, 0x141BB7460ull,
                   0x141BB775Cull, 0x141BB7D98ull, 0x141BB9EF0ull}) {
        readable(f - 4, 12);
        std::uint32_t d[3]{};
        std::memcpy(d, reinterpret_cast<void*>(f - 4), sizeof(d));
        if (d[0] != 0x9C) throw std::runtime_error("agent capacity: clientNum net field differs");
        add(f, 6, l.net_id_bits(), 4, false);
    }
    for (auto f : {0x141BB41E0ull, 0x141BB9AF4ull, 0x141BB7F44ull}) {
        readable(f - 4, 12);
        std::uint32_t d[3]{};
        std::memcpy(d, reinterpret_cast<void*>(f - 4), sizeof(d));
        if (d[0] != 0x9C) throw std::runtime_error("agent capacity: clientNum net field differs");
        add(f, 6, l.net_id_bits(), 4, false);
    }
    if (l.wide_net_fields()) {
        struct net_row { std::uintptr_t field; std::uint32_t offset, bits; };
        static const net_row net_rows[] = {
#include "agent_capacity/agent_capacity_net_rows.inc"
        };
        for (const auto& r : net_rows) {
            readable(r.field - 4, 12);
            std::uint32_t d[3]{};
            std::memcpy(d, reinterpret_cast<void*>(r.field - 4), sizeof(d));
            if (d[0] != r.offset) throw std::runtime_error("agent capacity: a net field row differs");
            add(r.field, r.bits, l.net_id_bits(), 4, false);
        }
    }
    for (auto f : {0x140C22AE3ull, 0x140C29144ull, 0x140C390F8ull, 0x140C3A939ull, 0x140C3CB5Cull, 0x140C3D17Bull, 0x140C481FEull})
        add(f, stock_characters * 0x3F8, l.characters * 0x3F8);
    block(0x140C68901, std::array<std::uint8_t, 6>{0x8d, 0x04, 0xf6, 0xc1, 0xe0, 0x09},
          std::array<std::uint8_t, 6>{0x69, 0xc6, static_cast<std::uint8_t>(l.agents * 0xC0), static_cast<std::uint8_t>((l.agents * 0xC0) >> 8), 0, 0});
    block(0x140C68977, std::array<std::uint8_t, 7>{0x43, 0x8d, 0x04, 0xff, 0xc1, 0xe0, 0x09},
          std::array<std::uint8_t, 7>{0x41, 0x69, 0xc7, static_cast<std::uint8_t>(l.agents * 0xC0), static_cast<std::uint8_t>((l.agents * 0xC0) >> 8), 0, 0});
    add(0x140007781, stock_agents, l.agents);
    for (auto a : {0x140406F77ull, 0x141238588ull, 0x140C14B28ull, 0x140C14BF3ull, 0x140C14C96ull}) add(a, 0x78180, l.agent_bytes());
    rip(0x14C1ED662, 0x145C9E590, agent_pool.data);
    rip(0x140007788, 0x145CA32A0, agent_pool.data + 0x4D10);
    add(0x14B3C5D02, stock_agents, l.agents);
    add(0x140AF6331, 0x2C60, l.sentient_bytes());
    rip(0x140AF6324, 0x145C6F5A0, sentient_pool.data);
    rip(0x140AF6F2A, 0x145C6F5A0, sentient_pool.data);
    add(0x140AE99FB, 0x8E, l.sentient_slots() * 2);
    for (auto f : {0x140AE99F5ull, 0x140AE9A97ull, 0x140AE9BF0ull}) rip(f, 0x145C64BA0, sentient_refs.data);
    add(0x140B1F4FE, 0x7A0D8, l.server_size()); add(0x140449EE9, 0x7A0D8, l.server_size());
    add(0x140449EAB, 0x7A0D0, l.server_size() - 8);
    add(0x14044A0CA, 0x798F8, 0x798F8 + l.character_growth());
    add(0x140B205B4, 0x2B7130, 0x2B7130 + l.character_growth() + (l.characters - stock_characters) * 0x40 + l.archive_growth());
    for (auto a : {0x140B1F5ADull, 0x140B1F5C3ull, 0x140486F35ull, 0x140486F4Bull, 0x140486F63ull}) add(a, 0xA88, l.reference_bytes());
    for (auto a : {0x140434FD4ull, 0x14044928Eull, 0x14044936Cull, 0x14048C1EEull, 0x14048C2CCull}) add(a, stock_characters, l.characters);
    for (auto f : {0x14049084Aull, 0x140491BFBull, 0x140AC6795ull, 0x140AC683Aull, 0x140AC6A76ull, 0x140AC6AB4ull,
                   0x140AC6C06ull, 0x140AC6E74ull, 0x140AC6EB1ull, 0x140AC6F3Aull}) rip(f, 0x145C51580, table8.data);
    rip(0x140AC6AD4, 0x145C51582, table8.data + 2);
    rip(0x140AC6ADE, 0x145C516D2, table8.data + l.table8_bytes() + 2);
    for (auto f : {0x140490882ull, 0x140491C34ull, 0x140AC6905ull, 0x140AC6B03ull}) rip(f, 0x145C516D0, table20.data);
    rip(0x140AC6B1A, 0x145C52738, table20.data + l.table20_bytes());
    rva(0x140AC6B71, 0x5C51580, table8.data); rva(0x140AC6B7B, 0x5C51584, table8.data + 4);
    rva(0x140AC6C7E, 0x5C516D4, table20.data + 4); rva(0x140AC6C99, 0x5C516D2, table20.data + 2);
    rva(0x140AC6CCE, 0x5C516E0, table20.data + 16); rva(0x140AC6CEB, 0x5C516D0, table20.data);
    add(0x140AC6933, 210, l.characters * 5); add(0x140AC6AC2, 336, l.table8_bytes()); add(0x140AC6B0E, 4200, l.table20_bytes());
}

void plan_archive() {
    const auto& l = L;
    const auto d = l.controller_records();
    add(0x140B1F55A, 0x2077F0, l.archive_size());
    add(0x14B431B51, 0x2077F0, l.archive_size());
    add(0x140445927, 0xC7A8, l.frame_size()); add(0x14044592D, 0xC7A8, l.frame_size()); add(0x140445A67, 0xC7A8, l.frame_size());
    add(0x140445A73, 0x1F5648, l.restore());
    add(0x14044608F, 0x3C58, l.frame_size() - 0x8B50);
    add(0x140445C33, 0x9774, l.xanim_base());
    add(0x140445D2A, 0, (d - 0x54) / 8);
    add(0x140445DAB, 0x150, l.xanim_counter());
    add(0x140445DBE, 0x55, l.xanim_data() / 4);
    add(0x140445DDA, 0xA8, l.xanim_counts());
    add(0x140445DE0, 0x150, l.xanim_counter());
    for (auto a : {0x140445AB8ull, 0x140445B5Full, 0x140445B96ull, 0x140445ED2ull}) add(a, 0x2077E8, l.rewind_base() + l.rewind_active());
    add(0x140445ACE, 0x207698, l.rewind_base() + l.rewind_pointers());
    add(0x140445ADF, 0x20766C, l.rewind_base() + 0x14);
    add(0x140445B7B, 0x207668, l.rewind_base() + 0x10);
    for (auto a : {0x140445B82ull, 0x140445EDCull}) add(a, 0x207658, l.rewind_base());
    add(0x140445B90, 0x207660, l.rewind_base() + 8);
    add(0x140445F0C, 42, l.characters);
    add(0x1400A8585, 42, l.characters);
    for (auto a : {0x140414E42ull, 0x140414E78ull, 0x1404151BCull, 0x1404151E7ull, 0x140415264ull, 0x1404152EAull})
        add(a, 0xCCC, l.controller_size() + l.xanim_counts());
    for (auto a : {0x1404151A7ull, 0x1404151DAull, 0x140415254ull, 0x1404152DAull}) add(a, 0xC24, l.controller_size());
    for (auto a : {0x1404151C3ull, 0x1404151EEull, 0x14041526Bull, 0x1404152F1ull})
        add(a, 0x1AF, (l.controller_size() + l.xanim_data()) / 8);
    const std::uint8_t b0 = d & 0xff, b1 = (d >> 8) & 0xff;
    const std::array<std::uint8_t, 33> blend_before = {0x48,0x8d,0x57,0x54,0x4c,0x8b,0x4c,0x24,0x70,0xf3,0x0f,0x10,0x55,0x10,
        0x48,0x8d,0x0c,0xc0,0x48,0x8d,0x14,0xca,0x48,0x8d,0x0c,0xcd,0x54,0,0,0,0x48,0x03,0xcb};
    const std::array<std::uint8_t, 33> blend_after = {0x48,0x8d,0x0c,0xc0,0x48,0x8d,0x94,0xcf,b0,b1,0,0,
        0x48,0x8d,0x8c,0xcb,b0,b1,0,0,0x4c,0x8b,0x4c,0x24,0x70,0xf3,0x0f,0x10,0x55,0x10,0x90,0x90,0x90};
    const std::array<std::uint8_t, 64> next_before = {0x49,0x63,0x06,0x48,0x8d,0x0c,0xc0,0x48,0x8b,0x44,0x24,0x70,
        0x0f,0x10,0x44,0xcf,0x54,0x0f,0x11,0x00,0x0f,0x10,0x4c,0xcf,0x64,0x0f,0x11,0x48,0x10,0x0f,0x10,0x44,0xcf,0x74,
        0x0f,0x11,0x40,0x20,0x0f,0x10,0x8c,0xcf,0x84,0,0,0,0x0f,0x11,0x48,0x30,0xf2,0x0f,0x10,0x84,0xcf,0x94,0,0,0,
        0xe9,0x81,0,0,0};
    const std::array<std::uint8_t, 59> previous_before = {0x49,0x63,0x06,0x48,0x8d,0x0c,0xc0,0x48,0x8b,0x44,0x24,0x70,
        0x0f,0x10,0x44,0xcb,0x54,0x0f,0x11,0x00,0x0f,0x10,0x4c,0xcb,0x64,0x0f,0x11,0x48,0x10,0x0f,0x10,0x44,0xcb,0x74,
        0x0f,0x11,0x40,0x20,0x0f,0x10,0x8c,0xcb,0x84,0,0,0,0x0f,0x11,0x48,0x30,0xf2,0x0f,0x10,0x84,0xcb,0x94,0,0,0};
    auto copy_after = [&](auto& code, bool next) {
        for (auto& byte : code) byte = 0x90;
        const std::uint8_t body[] = {0x49,0x63,0x06,0x48,0x6b,0xc8,0x48,0x48,0x8d,0x8c,0x0b,b0,b1,0,0,
            0x48,0x8b,0x44,0x24,0x70,0x0f,0x10,0x01,0x0f,0x11,0x00,0x0f,0x10,0x49,0x10,0x0f,0x11,0x48,0x10,
            0x0f,0x10,0x41,0x20,0x0f,0x11,0x40,0x20,0x0f,0x10,0x49,0x30,0x0f,0x11,0x48,0x30,0xf2,0x0f,0x10,0x41,0x40};
        std::copy(std::begin(body), std::end(body), code.begin());
        const auto n = code.size();
        if (next) { code[10] = 0x0f; code[n - 5] = 0xe9; code[n - 4] = 0x81; code[n - 3] = code[n - 2] = code[n - 1] = 0; }
    };
    std::array<std::uint8_t, 64> next_after{}; copy_after(next_after, true);
    std::array<std::uint8_t, 59> previous_after{}; copy_after(previous_after, false);
    block(0x140415205, blend_before, blend_after);
    block(0x14041527F, next_before, next_after);
    block(0x140415305, previous_before, previous_after);
    const auto s = l.query_stack_growth(), p = l.query_position_growth();
    struct q { std::uintptr_t a; std::uint32_t before; bool stack; };
    for (const auto& i : {q{0x140C6236E,0x2A0,1},q{0x140C62380,0x280,1},q{0x140C62401,0x250,0},q{0x140C6241B,0x2F8,1},
             q{0x140C62433,0x290,1},q{0x140C6246E,0x250,0},q{0x140C6257F,0x290,1},q{0x140C62587,0x2F8,1},q{0x140C6258F,0x280,1},
             q{0x140C6259E,0x2A0,1},q{0x140C62DAE,0x2A0,1},q{0x140C62DC0,0x280,1},q{0x140C62E25,0x250,0},q{0x140C62E58,0x2F8,1},
             q{0x140C62E65,0x290,1},q{0x140C62E88,0x250,0},q{0x140C62F92,0x290,1},q{0x140C62F9A,0x2F8,1},q{0x140C62FA2,0x280,1},
             q{0x140C62FB1,0x2A0,1},q{0x140C63BEB,0x270,1},q{0x140C63BFD,0x260,1},q{0x140C63F8F,0x230,0},q{0x140C63F97,0x230,0},
             q{0x140C63F9F,0x238,0},q{0x140C63FAC,0x240,0},q{0x140C63FB7,0x248,0},q{0x140C63FBF,0x250,0},q{0x140C63FC7,0x258,0},
             q{0x140C64037,0x230,0},q{0x140C640A2,0x231,0},q{0x140C6410E,0x232,0},q{0x140C6417A,0x233,0},q{0x140C64218,0x230,0},
             q{0x140C642D8,0x260,1},q{0x140C642E8,0x270,1}})
        add(i.a, i.before, i.before + (i.stack ? s : p));
    struct u { std::uintptr_t a; std::uint32_t before; unsigned width, scale; };
    for (const auto& i : {u{0x1416CCF5A,0x54,2,8},u{0x1416CCF70,0x280,4,1},u{0x1416CCF7A,0x5F,2,8},u{0x1416CCF8E,0x29,2,16},
             u{0x1416CCF12,0x54,2,8},u{0x1416CCF28,0x280,4,1},u{0x1416CCF32,0x29,2,16},u{0x1416CCF36,0x5F,2,8},
             u{0x1416E29A2,0x57,2,8},u{0x1416E29A6,0x56,2,8},u{0x1416E29AA,0x55,2,8},u{0x1416E29AE,0x4E,2,8},
             u{0x1416E29C0,0x260,4,1}})
        add(i.a, i.before, i.before + s / i.scale, i.width, false);
}

void snapshot_object_sizes();
void plan_client() {
    const auto& l = L;
    for (auto a : {0x1402409DAull, 0x140240A17ull, 0x140240A83ull, 0x140241AD9ull, 0x140241AF3ull, 0x140241BCCull,
                   0x140241BDAull, 0x140242BF6ull}) add(a, 0xFDEA8, l.client_size());
    for (auto a : {0x140240AA0ull, 0x140241B15ull, 0x140242C13ull}) add(a, 0xFD7F8, l.client_tail());
    for (auto a : {0x140180172ull, 0x1401833EBull, 0x14018340Bull, 0x140183435ull, 0x140D2BE4Aull}) add(a, 0x86B17, l.client_flags());
    add(0x140946FD3, 0x70950, l.client_char_table());
    snapshot_object_sizes();
    for (auto a : {0x1408706ABull, 0x140873602ull, 0x1408738B3ull, 0x1409934BFull}) add(a, 0x38D48, 0x3DC78);
    add(0x1409934A4, stock_agents, l.agents);
    block(0x140C68A96, std::array<std::uint8_t, 7>{0x43, 0x8d, 0x04, 0x5b, 0xc1, 0xe0, 0x03},
                       std::array<std::uint8_t, 7>{0x41, 0x69, 0xc3, static_cast<std::uint8_t>(l.agents), static_cast<std::uint8_t>(l.agents >> 8), 0, 0});
}

struct object_pool {
    std::uintptr_t base; std::uint32_t stride; std::uintptr_t ctor; std::array<std::uint8_t, 8> ctor_head;
    buffer storage;
};
object_pool ai_pools[] = {
    {0x143C34440, 0x4D0, 0x1403EAC70, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c}, {}},
    {0x143C4BA00, 0x180, 0x1403F0D40, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74}, {}},
};
constexpr std::uint32_t ai_stock = 71;
void build_ai_objects() {
    for (auto& pool : ai_pools) {
        pool.storage = reserve(L.sentient_slots() * pool.stride);
        readable(pool.ctor, 8);
        if (std::memcmp(reinterpret_cast<void*>(pool.ctor), pool.ctor_head.data(), 8))
            throw std::runtime_error("agent capacity: a sentient object constructor differs");
        const auto construct = reinterpret_cast<void* (*)(void*)>(pool.ctor);
        for (std::uint32_t i = 0; i < L.sentient_slots(); ++i) construct(reinterpret_cast<void*>(pool.storage.data + i * pool.stride));
    }
}
void plan_ai_pool() {
    struct r { int pool; std::uintptr_t field; std::uint32_t off; bool at_end; };
    for (const auto& i : {
             r{0, 0x1403EB90D, 0xA0, false}, r{0, 0x1403EB917, 0xA0, true},
             r{0, 0x1403EBAA5, 0, false}, r{0, 0x1403EBAAC, 0, true},
             r{0, 0x1403EBB4A, 0, false}, r{0, 0x1403EBB51, 0, true},
             r{0, 0x1403F0259, 0, false}, r{0, 0x1403F0260, 0, true},
             r{0, 0x1403EE55A, 0x8B, false}, r{0, 0x1403EE567, 0x8B, true},
             r{0, 0x1403EE59F, 0, false},
             r{0, 0x1403EE629, 0x30, false}, r{0, 0x1403EE630, 0x30, true},
             r{0, 0x1403EE9A4, 0x8B, false}, r{0, 0x1403EE9AB, 0x8B, true},
             r{0, 0x1403EF012, 0, false},
             r{1, 0x1403F126D, 0x8B, false}, r{1, 0x1403F127A, 0xC8, false},
             r{1, 0x1403F1346, 0, false}, r{1, 0x1403F1352, 0, true},
             r{1, 0x1403F282A, 0x8B, false}, r{1, 0x1403F2831, 0x8B, true},
             r{1, 0x1403F2862, 0, false},
             r{1, 0x1403F29B2, 0x8B, false}, r{1, 0x1403F29B9, 0x8B, true},
             r{1, 0x1403F29E4, 0, false},
             r{1, 0x1403F3510, 0, false}, r{1, 0x1403F3517, 0, true}}) {
        const auto& pool = ai_pools[i.pool];
        const auto old_end = pool.base + ai_stock * pool.stride;
        const auto new_end = pool.storage.data + L.sentient_slots() * pool.stride;
        rip(i.field, (i.at_end ? old_end : pool.base) + i.off, (i.at_end ? new_end : pool.storage.data) + i.off);
    }
    add(0x1403F1273, ai_stock, L.sentient_slots());
}

void extend_free_list(std::uintptr_t head, std::uint32_t stride, std::uint32_t count) {
    readable(head, 8);
    const auto storage = reserve(static_cast<std::size_t>(stride) * count);
    auto prev = head;
    for (unsigned guard = 0; guard < 100000; ++guard) {
        const auto next = *reinterpret_cast<std::uintptr_t*>(prev);
        if (next == head) break;
        prev = next;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto block = storage.data + static_cast<std::uintptr_t>(i) * stride;
        *reinterpret_cast<std::uintptr_t*>(prev) = block;
        prev = block;
    }
    *reinterpret_cast<std::uintptr_t*>(prev) = head;
    console::info("[agent capacity] free list %llX: +%u blocks of 0x%X\n", static_cast<unsigned long long>(head), count, stride);
}

void plan_parts() {
    const auto& l = L;
    rip(0x140BF77BC, 0x1460B22F2, parts_pool.data + 2);
    add(0x140BF77C4, stock_parts, l.parts);
    add(0x140BF97FB, stock_parts, l.parts);
    rva(0x140BF981C, 0x60B22F2, parts_pool.data + 2);
    rva(0x140BF982C, 0x60B22F0, parts_pool.data);
    rva(0x140BF9839, 0x60B22F2, parts_pool.data + 2);
    rva(0x140BF9D6C, 0x60B22F0, parts_pool.data);
    rip(0x140BFA40F, 0x1460B22F0, parts_pool.data);
    rip(0x140BF6FF8, 0x1460B22F0, parts_pool.data); add(0x140BF6FFD, stock_parts * 4, l.parts * 4);
    rip(0x140BF731C, 0x1460B22F0, parts_pool.data); add(0x140BF7321, stock_parts * 4, l.parts * 4);
}

void plan_anim_info() {
    const auto base = anim_info_heap.data;
    rip(0x140D83E08, anim_info_stock_heap, base + anim_info_header);
    add(0x140D83E12, anim_info_stock_bytes - anim_info_header, anim_info_heap_bytes - anim_info_header);
    rip(0x140D83EBB, anim_info_stock_base, base);
    add(0x140D83EC5, anim_info_stock_bytes, anim_info_heap_bytes);
    rip(0x140D83ED5, 0x147995400, base + 0x20);
    rip(0x140D83EDC, 0x147995408, base + 0x28);
    rip(0x140D83EE3, 0x147995410, base + 0x30);
    rip(0x140D83EEA, 0x147995418, base + 0x38);
}

void plan_bone_buffer() {
    rip(0x1403427B3, bone_stock_base, bone_buffer.data);
    static_assert(bone_stock_shift == 0x14 && bone_shift == 0x16);
    block(0x1403427B7, std::array<std::uint8_t, 4>{0x48, 0xc1, 0xe0, 0x14}, std::array<std::uint8_t, 4>{0x48, 0xc1, 0xe0, 0x16});
    add(0x1403464E4, bone_stock_cap, bone_cap);
    add(0x14034657D, bone_stock_cap, bone_cap);
}

enum class state_op : std::uint8_t {
    shift, state_bytes, state_bytes_less6, budget, budget4, budget4x2, c_bytes, c_heads, copies, snap_member, hunk_fixed, ref_A, ref_C, ref_A1, ref_A2, ref_X
};
struct state_site { std::uintptr_t field; unsigned form; std::uint64_t stock; unsigned tail; state_op op; };
const state_site state_sites[] = {
#include "agent_capacity/agent_capacity_state.inc"
};
constexpr std::uint64_t state_stock_a = 0x1460A8BE0ull, state_stock_c = 0x1460AC3A0ull, state_stock_a1 = 0x146030250ull,
                        state_stock_a2 = 0x146031A40ull, state_stock_x = 0x1421EDA70ull;
std::uint64_t state_block_offset(std::uint64_t stock, std::uint64_t extra) { return stock < 0xFE4 ? stock : stock + 4 * extra; }
std::size_t state_rows{};
void plan_state() {
    const auto& l = L;
    const std::uint64_t extra = l.state_extra();
    for (const auto& s : state_sites) {
        ++state_rows;
        const auto field = s.field;
        const auto stock = s.stock;
        const auto before = static_cast<std::uint32_t>(stock);
        switch (s.op) {
        case state_op::shift: add(field, before, before + static_cast<std::uint32_t>(4 * extra)); break;
        case state_op::state_bytes: add(field, before, l.state_bytes()); break;
        case state_op::state_bytes_less6: add(field, before, l.state_bytes() - 6); break;
        case state_op::budget: add(field, before, l.state_dwords()); break;
        case state_op::budget4: add(field, before, 4 * l.state_dwords()); break;
        case state_op::budget4x2: add(field, before, (4 * l.state_dwords() << 16) | (4 * l.state_dwords())); break;
        case state_op::c_bytes: add(field, before, l.state_list_bytes()); break;
        case state_op::c_heads: add(field, before, before + static_cast<std::uint32_t>(24 * extra)); break;
        case state_op::copies: add(field, before, l.state_copies()); break;
        case state_op::snap_member: add(field, before, l.snap_state_offset()); break;
        case state_op::hunk_fixed: add(field, before, before + l.state_hunk_growth()); break;
        case state_op::ref_A: case state_op::ref_C: case state_op::ref_A1: case state_op::ref_A2: case state_op::ref_X: {
            const std::uint64_t target = s.form == 1 ? stock : image_base + stock;
            std::uint64_t base{}, offset{};
            switch (s.op) {
            case state_op::ref_A: base = state_a.data; offset = state_block_offset(target - state_stock_a, extra); break;
            case state_op::ref_X: base = state_x.data; offset = state_block_offset(target - state_stock_x, extra); break;
            case state_op::ref_C: {
                base = state_c.data;
                const auto stock_offset = target - state_stock_c;
                offset = stock_offset < 0x5F40 ? stock_offset : stock_offset + 24 * extra;
                break;
            }
            default: {
                const bool first = s.op == state_op::ref_A1;
                base = state_client.data + (first ? 0 : l.state_bytes() + 8);
                const auto stock_offset = target - (first ? state_stock_a1 : state_stock_a2);
                offset = stock_offset < 0x17E8 ? state_block_offset(stock_offset, extra) : stock_offset - 0x17E8 + l.state_bytes();
                break;
            }
            }
            if (s.form == 1) rip(field, static_cast<std::uintptr_t>(target), static_cast<std::uintptr_t>(base + offset), s.tail);
            else rva(field, before, static_cast<std::uintptr_t>(base + offset));
            break;
        }
        }
    }
}

enum class pool_op : std::uint8_t { ref_server_base, ref_server_head, ref_client_base, ref_client_head, pool_stride, pool_array };
struct pool_site { std::uintptr_t field; unsigned form; std::uint64_t stock; unsigned tail; pool_op op; unsigned cls; };
const pool_site pool_sites[] = {
#include "agent_capacity/agent_capacity_pools.inc"
};
std::size_t pool_rows{};
void chain_pool(std::uintptr_t array, std::uint32_t blocks, std::uint32_t size) {
    const auto head = array + static_cast<std::uintptr_t>(blocks) * size;
    auto next = head;
    for (std::uint32_t i = blocks; i-- > 0;) {
        const auto block = array + static_cast<std::uintptr_t>(i) * size;
        *reinterpret_cast<std::uintptr_t*>(block) = next;
        next = block;
    }
    *reinterpret_cast<std::uintptr_t*>(head) = next;
}
void plan_pools() {
    const auto records = L.records;
    for (unsigned c = 0; c < stream_pool_classes; ++c) {
        pool_server[c] = reserve(stream_pool_array_bytes(records, c) + 8);
        pool_client[c] = reserve(static_cast<std::size_t>(stream_pool_slots) * stream_pool_stride(records, c));
        chain_pool(pool_server[c].data, stream_pool_blocks(records), stream_pool_class_bytes[c]);
        for (unsigned slot = 0; slot < stream_pool_slots; ++slot)
            chain_pool(pool_client[c].data + static_cast<std::uintptr_t>(slot) * stream_pool_stride(records, c), stream_pool_blocks(records), stream_pool_class_bytes[c]);
    }
    for (const auto& s : pool_sites) {
        ++pool_rows;
        const auto before = static_cast<std::uint32_t>(s.stock);
        const auto array = stream_pool_array_bytes(records, s.cls);
        switch (s.op) {
        case pool_op::ref_server_base: rip(s.field, static_cast<std::uintptr_t>(s.stock), pool_server[s.cls].data, s.tail); break;
        case pool_op::ref_server_head: rip(s.field, static_cast<std::uintptr_t>(s.stock), pool_server[s.cls].data + array, s.tail); break;
        case pool_op::ref_client_base: rip(s.field, static_cast<std::uintptr_t>(s.stock), pool_client[s.cls].data, s.tail); break;
        case pool_op::ref_client_head: rip(s.field, static_cast<std::uintptr_t>(s.stock), pool_client[s.cls].data + array, s.tail); break;
        case pool_op::pool_stride: add(s.field, before, stream_pool_stride(records, s.cls)); break;
        case pool_op::pool_array: add(s.field, before, (before & 0x80000000u) ? 0u - array : array); break;
        }
    }
}

enum class sound_op : std::uint8_t { ref, n, n2, n8, n16 };
enum class sound_table : std::uint8_t { none, T0, T1, A, B, T3, T4, T5, T6 };
struct sound_site { std::uintptr_t field; unsigned form; std::uint64_t stock; unsigned tail; sound_op op; sound_table table; int offset; };
const sound_site sound_sites[] = {
#include "agent_capacity/agent_capacity_sound.inc"
};
std::size_t sound_rows{};
constexpr std::uintptr_t proxy_stock_base[9] = {0, 0x144B473C0ull, 0x144B47830ull, 0x144B49270ull, 0x144B49B30ull, 0x144B4A3F0ull, 0x144B4A850ull, 0x144B4ACB0ull, 0x144B4B110ull};
constexpr std::uint32_t proxy_entry_size[9] = {0, 8, 0x30, 16, 16, 8, 8, 8, 8};
void plan_proxy_list() {
    constexpr std::uint32_t n = proxy_list_entries;
    std::uintptr_t base[9]{};
    std::size_t total{};
    for (unsigned t = 1; t < 9; ++t) total += static_cast<std::size_t>(n) * proxy_entry_size[t];
    if (total != static_cast<std::size_t>(n) * proxy_entry_bytes) throw std::runtime_error("agent capacity: proxy list entry size");
    proxy_list = reserve(total);
    auto at = proxy_list.data;
    for (unsigned t = 1; t < 9; ++t) {
        base[t] = at;
        std::memcpy(reinterpret_cast<void*>(at), reinterpret_cast<const void*>(proxy_stock_base[t]), static_cast<std::size_t>(stock_proxy_entries) * proxy_entry_size[t]);
        at += static_cast<std::size_t>(n) * proxy_entry_size[t];
    }
    for (const auto& s : sound_sites) {
        ++sound_rows;
        const auto before = static_cast<std::uint32_t>(s.stock);
        switch (s.op) {
        case sound_op::ref: {
            const auto target = static_cast<std::uintptr_t>(static_cast<std::int64_t>(base[static_cast<unsigned>(s.table)]) + s.offset);
            if (s.form == 1) rip(s.field, static_cast<std::uintptr_t>(s.stock), target, s.tail); else rva(s.field, before, target);
            break;
        }
        case sound_op::n: add(s.field, before, n); break;
        case sound_op::n2: add(s.field, before, 2 * n); break;
        case sound_op::n8: add(s.field, before, 8 * n); break;
        case sound_op::n16: add(s.field, before, (before & 0x80000000u) ? 0u - 16 * n : 16 * n); break;
        }
    }
}

enum class snapshot_op : std::uint8_t { cap, client_shift, frame_term, records_bytes, frame_bytes, baseline_bytes, client_ring, entity_offset };
struct snapshot_site { std::uintptr_t field; unsigned width; std::uint32_t stock; snapshot_op op; };
const snapshot_site snapshot_sites[] = {
#include "agent_capacity/agent_capacity_snapshot.inc"
};
std::size_t snapshot_rows{};
void plan_snapshot() {
    const auto& l = L;
    for (const auto& s : snapshot_sites) {
        ++snapshot_rows;
        switch (s.op) {
        case snapshot_op::cap: add(s.field, s.stock, snapshot_entities, s.width); break;
        case snapshot_op::client_shift: add(s.field, s.stock, snapshot_entities_shift, s.width); break;
        case snapshot_op::frame_term: add(s.field, s.stock, ring_frame_term, s.width); break;
        case snapshot_op::records_bytes: add(s.field, s.stock, snapshot_entities * entity_record_bytes, s.width); break;
        case snapshot_op::frame_bytes: add(s.field, s.stock, ring_frame_term * entity_record_bytes, s.width); break;
        case snapshot_op::baseline_bytes: add(s.field, s.stock, snapshot_entities * entity_record_bytes + 0x1000, s.width); break;
        case snapshot_op::client_ring: add(s.field, s.stock, client_ring_per_frame, s.width); break;
        case snapshot_op::entity_offset: add(s.field, s.stock, l.snap_entity_offset(), s.width); break;
        }
    }
}

void snapshot_object_sizes() {
    for (auto a : {0x1408646D1ull, 0x1408646EAull, 0x140864726ull, 0x1408648BDull}) add(a, 2 * 0x3DC78, 2 * L.snap_size());
    for (auto a : {0x14086470Dull, 0x14086471Full, 0x1408648E9ull, 0x1408648FBull, 0x14086C728ull}) add(a, 0x3DC78, L.snap_size());
}

std::atomic<std::uint32_t> render_skip_table[0xA0]{};
void plan_render_list() {
    constexpr std::uintptr_t warning = 0x140E4B0B0;
    auto stub_memory = reserve_code(64);
    auto* stub = reinterpret_cast<std::uint8_t*>(stub_memory.data);
    std::size_t at = 0;
    const auto table = reinterpret_cast<std::uint64_t>(&render_skip_table[0]);
    stub[at++] = 0x48; stub[at++] = 0xB8; std::memcpy(stub + at, &table, 8); at += 8;
    stub[at++] = 0xF0; stub[at++] = 0xFF; stub[at++] = 0x04; stub[at++] = 0x88;
    stub[at++] = 0x48; stub[at++] = 0xB8; std::memcpy(stub + at, &warning, 8); at += 8;
    stub[at++] = 0xFF; stub[at++] = 0xE0;
    const auto stub_address = stub_memory.data;
    const auto retarget = [&](std::uintptr_t call) {
        std::int32_t old_rel{}, new_rel{};
        if (!relative32(warning, call + 5, old_rel) || !relative32(stub_address, call + 5, new_rel)) throw std::runtime_error("agent capacity: render stub out of range");
        add(call + 1, static_cast<std::uint32_t>(old_rel), static_cast<std::uint32_t>(new_rel));
    };
    retarget(0x140E2DB04ull); retarget(0x140E2DCF0ull); retarget(0x140E300B9ull); retarget(0x140E3012Eull); retarget(0x140E30C8Full);
    std::array<std::uint8_t, 31> after_a{0xF0, 0x29, 0x0D, 0x71, 0x63, 0x1C, 0x09, 0x89, 0xCA, 0xC1, 0xE2, 0x05, 0x41, 0xB8, 0x00, 0x04, 0x00, 0x00,
                                         0xB9, 0x9A, 0x00, 0x00, 0x00, 0xE8, 0xF4, 0xD5, 0x01, 0x00, 0xEB, 0x4B, 0x90};
    std::array<std::uint8_t, 30> after_b{0xF0, 0x29, 0x0D, 0xCB, 0x3D, 0x1C, 0x09, 0x4C, 0x89, 0x64, 0x24, 0x78, 0x41, 0xB8, 0x00, 0x04, 0x00, 0x00,
                                         0xB9, 0x9A, 0x00, 0x00, 0x00, 0xE8, 0x4E, 0xB0, 0x01, 0x00, 0xEB, 0x5A};
    const auto aim = [&](std::uint8_t* bytes, std::uintptr_t call) {
        std::int32_t rel{};
        if (!relative32(stub_address, call + 5, rel)) throw std::runtime_error("agent capacity: render stub out of range");
        std::memcpy(bytes + 24, &rel, 4);
    };
    aim(after_a.data(), 0x140E2DAA0ull + 23);
    aim(after_b.data(), 0x140E30046ull + 23);
    block(0x140E2DAA0, std::array<std::uint8_t, 31>{0x48, 0x8B, 0xD1, 0x41, 0xB8, 0x00, 0x04, 0x00, 0x00, 0x48, 0xC1, 0xE2, 0x05, 0xB9, 0x9A, 0x00,
                                                    0x00, 0x00, 0x44, 0x8B, 0xF5, 0x4C, 0x8B, 0xFD, 0xE8, 0xF3, 0xD5, 0x01, 0x00, 0xEB, 0x06}, after_a);
    block(0x140E30046, std::array<std::uint8_t, 30>{0x48, 0x8B, 0xD1, 0x41, 0xB8, 0x00, 0x04, 0x00, 0x00, 0x48, 0xC1, 0xE2, 0x05, 0xB9, 0x9A, 0x00,
                                                    0x00, 0x00, 0x8B, 0xF3, 0x48, 0x8B, 0xEB, 0xE8, 0x4E, 0xB0, 0x01, 0x00, 0xEB, 0x05}, after_b);
}

void plan_skin_cache() {
    if (utils::flags::has_flag("stock-render-pools")) return;
    auto* constant = reinterpret_cast<float*>(0x14153D2A0ull);
    DWORD old{};
    if (*constant != 563200.0f) { console::error("[agent capacity] skinned cache constant not as expected, size left at the stock\n"); return; }
    block(0x140DFA0FE, std::array<std::uint8_t, 6>{0x41, 0xb9, 0x00, 0x00, 0x20, 0x00},
                       std::array<std::uint8_t, 6>{0x41, 0xb9, 0x00, 0x00, 0x40, 0x00});
    if (!VirtualProtect(constant, sizeof(float), PAGE_READWRITE, &old)) { console::error("[agent capacity] skinned cache constant not writable\n"); return; }
    *constant = 4194304.0f;
    VirtualProtect(constant, sizeof(float), old, &old);
    console::info("[agent capacity] skinned cache 563,200 -> 4,194,304 vertices (domain max 0x200000 -> 0x400000, constant 4,194,304.0, 453 MB of video memory)\n");
}

void plan_compute_commands() {
    if (L.agents <= stock_agents || game::environment::is_dedi() || utils::flags::has_flag("stock-render-pools")
        || utils::flags::has_flag("stock-render-pools")) return;
    block(0x140E26D0D, std::array<std::uint8_t, 5>{0xB9, 0, 0, 0x10, 0}, std::array<std::uint8_t, 5>{0xB9, 0, 0, 0x40, 0});
    block(0x140E26D17, std::array<std::uint8_t, 6>{0x41, 0xB8, 0, 0, 0x10, 0}, std::array<std::uint8_t, 6>{0x41, 0xB8, 0, 0, 0x40, 0});
}

void plan_tables() {
    const auto& l = L;
    for (auto a : {
        0x140C16C60ull, 0x140C16DAAull, 0x140C16DC6ull, 0x140C16DEAull, 0x140C182E4ull,
        0x140C1893Full, 0x140C18DEBull, 0x140C190DAull, 0x140C19167ull, 0x140C192B3ull,
        0x140C193B0ull, 0x140C19739ull, 0x140C1974Dull, 0x140C1983Bull, 0x140C199D1ull,
        0x140C19A41ull, 0x140C19BDCull, 0x140C1A1BFull, 0x140C1A232ull, 0x140C1A25Aull,
        0x140C1A2A0ull, 0x140C1A2FFull, 0x140C1A396ull, 0x140C1A3D7ull})
        add(a, 0x3F08, l.record_bytes());
    const std::uint32_t shift = l.table2_offset() - 0x23E4;
    struct t2 { std::uintptr_t field; std::uint32_t before; };
    for (const auto& i : {
        t2{0x140C1F261,0x2400}, t2{0x140C1F4A0,0x2414}, t2{0x140C1F4AA,0x240C}, t2{0x140C1F4C6,0x240C},
        t2{0x140C1F4D2,0x2414}, t2{0x140C1F4EA,0x2414}, t2{0x140C1F4F1,0x2414}, t2{0x140C216D4,0x2408},
        t2{0x140C216DE,0x2408}, t2{0x140C21BB6,0x241C}, t2{0x140C23606,0x23E4}, t2{0x140C2363F,0x23E8},
        t2{0x140C2B796,0x2404}, t2{0x140C2C6A2,0x23F4}, t2{0x140C2C6CA,0x23F4}, t2{0x140C2C6D3,0x23FC},
        t2{0x140C2C6DD,0x23F8}, t2{0x140C2C7F4,0x2404}, t2{0x140C2C814,0x2404}, t2{0x140C2DAB1,0x241C},
        t2{0x140C2FFD8,0x2410}, t2{0x140C2FFE5,0x2410}, t2{0x140C30008,0x2410}, t2{0x140C348F9,0x23E4},
        t2{0x140C34920,0x23E8}, t2{0x140C34931,0x23EC}, t2{0x140C34C36,0x241C}, t2{0x140C34C7D,0x23E8},
        t2{0x140C34C84,0x23EC}, t2{0x140C39A2C,0x2410}, t2{0x140C39B77,0x241C}, t2{0x140C39B85,0x2418},
        t2{0x140C39BA1,0x2418}, t2{0x140C39BB4,0x241C}, t2{0x140C39BC6,0x241C}, t2{0x140C39BCD,0x241C},
        t2{0x140C39D4A,0x241C}, t2{0x140C39D54,0x2418}, t2{0x140C39D70,0x2418}, t2{0x140C39D83,0x241C},
        t2{0x140C39D95,0x241C}, t2{0x140C39D9C,0x241C}, t2{0x140C3A180,0x23E4}, t2{0x140C3A188,0x23EC},
        t2{0x140C3A190,0x23F4}, t2{0x140C3A198,0x23FC}, t2{0x140C3A1A0,0x2404}, t2{0x140C3A1A8,0x240C},
        t2{0x140C3A1B0,0x2414}, t2{0x140C3A1B8,0x241C}, t2{0x140C3B330,0x2400}, t2{0x140C3B462,0x23E8},
        t2{0x140C3B471,0x23E4}, t2{0x140C3B489,0x23EC}, t2{0x140C3B496,0x23E4}, t2{0x140C3E39A,0x2408},
        t2{0x140C3ED27,0x241C}, t2{0x140C3ED38,0x241C}, t2{0x140C3F9DA,0x23F0}, t2{0x140C3FA09,0x23F8},
        t2{0x140C3FA41,0x23FC}, t2{0x140C3FA51,0x23FC}, t2{0x140C3FA5A,0x23F8}, t2{0x140C3FA64,0x23F0},
        t2{0x140C4003B,0x23F8}, t2{0x140C40045,0x23F8}, t2{0x140C40053,0x23F0}, t2{0x140C487E3,0x23E4},
        t2{0x140C487FF,0x23E4}, t2{0x140C48808,0x23F4}, t2{0x140C4880F,0x23F4}, t2{0x140C48818,0x2404},
        t2{0x140C4881F,0x2404}, t2{0x140C48829,0x2414}, t2{0x140C48831,0x2414}, t2{0x140C48839,0x241C},
        t2{0x140C4883F,0x241C}})
        add(i.field, i.before, i.before + shift);
    add(0x140C2A302, 0x2408, l.table2_offset() + 0x24);
    add(0x140C2A31F, 0x42, l.table_slots());
    block(0x140AE2D32, std::array<std::uint8_t, 16>{0x48,0x8b,0x41,0x08,0x48,0x83,0xc0,0x10,0x48,0xc1,0xe2,0x06,0x48,0x03,0xc2,0xc3},
          std::array<std::uint8_t, 16>{0x48,0xc1,0xe2,0x06,0x48,0x03,0x51,0x08,0x48,0x8d,0x82,
              static_cast<std::uint8_t>(l.table1_offset()), static_cast<std::uint8_t>(l.table1_offset() >> 8), 0, 0, 0xc3});
}

void plan_entity_queue() {
    for (auto f : {0x1405EE50Full, 0x1405EE535ull, 0x1405EE556ull, 0x1405EE5B2ull, 0x1405EE6FFull, 0x1405EE968ull, 0x1405EE9F4ull})
        rip(f, 0x144EB2B70, entity_queue.data);
    rip(0x1405EEA03, 0x144EB2D70, entity_queue.data + 0x200);
    rip(0x1405EEA8A, 0x144EB5200, entity_queue.data + 18 * 0x208 + 0x200);
    rva(0x1405EE8B5, 0x4EB2D74, entity_queue.data + 0x204);
    add(0x1405EE53B, 0x5550, L.queue_bytes());
    queue_references = 10;
}

utils::hook::detour init_record_hook, death_reset_hook, release_nav_hook;

std::uintptr_t init_record_stub(std::uint8_t* record, void* entity) {
    std::memset(record + L.table1_offset(), 0, L.record_bytes() - L.table1_offset());
    return init_record_hook.invoke<std::uintptr_t>(record, entity);
}

std::atomic<std::uint32_t> stale_navigators{};
void release_nav_stub(std::uint8_t* agent) {
    if (agent && agent[0x1328] && !*reinterpret_cast<void**>(agent + 0x1320)) {
        if (stale_navigators.fetch_add(1) < 5)
            console::info("[agent capacity] navigator release on a destroyed agent %p (state %u, caller %p): the stale flag is cleared, nothing to release\n", static_cast<void*>(agent),
                *reinterpret_cast<std::uint32_t*>(agent + 0x1A28 + 4 * static_cast<std::size_t>(*reinterpret_cast<std::uint32_t*>(agent + 0x1A40))), _ReturnAddress());
        agent[0x1328] = 0;
    }
    release_nav_hook.invoke<void>(agent);
}

void death_reset_stub(std::uint8_t* client) {
    auto* record = client + 0x4C4;
    const auto fn_sentient_flag = reinterpret_cast<void (*)(void*, int)>(0x140AC61B0);
    const auto fn_clear = reinterpret_cast<void (*)(void*)>(0x140C28510);
    const auto fn_init = reinterpret_cast<std::uintptr_t (*)(void*, void*)>(0x140C2A080);
    const auto fn_finish = reinterpret_cast<void (*)(void*)>(0x140C29FC0);
    const auto fn_notify = reinterpret_cast<void (*)(void*)>(0x140AF09D0);
    const auto entity = *reinterpret_cast<std::uint8_t**>(client + 0x88);
    fn_sentient_flag(*reinterpret_cast<void**>(entity + 0x180), 7);
    const std::size_t bytes2 = static_cast<std::size_t>(L.table_slots()) * 0x3C, bytes1 = static_cast<std::size_t>(L.table_slots()) * 0x40;
    std::vector<std::uint8_t> saved(bytes2 + bytes1);
    std::memcpy(saved.data(), record + L.table2_offset(), bytes2);
    std::memcpy(saved.data() + bytes2, record + L.table1_offset(), bytes1);
    fn_clear(record);
    fn_init(record, *reinterpret_cast<void**>(record));
    fn_finish(record);
    const auto sentient = *reinterpret_cast<std::uint8_t**>(record + 8);
    if (sentient && *reinterpret_cast<std::uintptr_t*>(sentient + 0x70)) fn_notify(sentient);
    std::memcpy(record + L.table2_offset(), saved.data(), bytes2);
    std::memcpy(record + L.table1_offset(), saved.data() + bytes2, bytes1);
}

std::uint32_t parse_count(const wchar_t* flag, std::uint32_t fallback);
std::uint32_t requested_records() {
    return parse_count(L"-scriptable-records", 0);
}
std::uint32_t parse_count(const wchar_t* flag, std::uint32_t fallback) {
    int count{};
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!args) return 0;
    std::uint32_t result{};
    for (int i = 0; i < count; ++i) {
        if (std::wcscmp(args[i], flag)) continue;
        result = fallback;
        if (i + 1 < count) {
            wchar_t* end{};
            const auto v = std::wcstoul(args[i + 1], &end, 10);
            if (end && !*end && v) result = static_cast<std::uint32_t>(v);
        }
    }
    LocalFree(args);
    return result;
}

struct cave_fixup { std::uint32_t offset, end; std::uintptr_t target; };
struct cave_retarget { std::uintptr_t field; std::uint32_t kind, old_value, cave_offset; };
struct cave_spec {
    std::uintptr_t window_start;
    std::vector<std::uint8_t> old_bytes, cave_bytes;
    std::vector<cave_fixup> fixups;
    std::vector<cave_retarget> retargets;
};
const std::vector<cave_spec> cave_table = {
#include "agent_capacity/agent_capacity_caves.inc"
};
const std::vector<cave_spec> rewind_cave_table = {
#include "agent_capacity/agent_capacity_caves_rewind.inc"
};
const std::vector<cave_spec> wide_cave_table = {
#include "agent_capacity/agent_capacity_caves_wide.inc"
};
const std::vector<cave_spec> mask_cave_table = {
#include "agent_capacity/agent_capacity_caves_mask.inc"
};
const std::vector<cave_spec> guard_cave_table = {
#include "agent_capacity/agent_capacity_caves_guard.inc"
};
const std::vector<cave_spec> interp_cave_table = {
#include "agent_capacity/agent_capacity_caves_interp.inc"
};
constexpr std::uint32_t interp_placeholder = 0x5A5AC0DE;
struct wide_site { std::uint32_t row; wide_field what; };
constexpr wide_site wide_sites[] = {
    {1, wide_field::player_corpses}, {2, wide_field::agent_corpses}, {3, wide_field::player_corpses}, {4, wide_field::player_corpses},
    {5, wide_field::player_corpses}, {6, wide_field::player_corpses}, {7, wide_field::player_corpses}, {8, wide_field::player_corpses},
    {9, wide_field::agent_corpses}, {10, wide_field::agent_corpses}, {11, wide_field::agent_corpses}, {12, wide_field::agent_corpses},
    {13, wide_field::agent_corpses}, {14, wide_field::minus_agent_corpses},
    {15, wide_field::characters}, {16, wide_field::characters}, {17, wide_field::characters}, {20, wide_field::characters},
    {21, wide_field::characters}, {22, wide_field::characters}, {23, wide_field::characters}, {24, wide_field::characters},
    {25, wide_field::characters}, {26, wide_field::characters}, {27, wide_field::characters}, {28, wide_field::characters},
    {29, wide_field::characters}, {30, wide_field::characters},
    {31, wide_field::characters_less_one}, {32, wide_field::characters_less_one},
    {33, wide_field::agents}, {34, wide_field::agents}, {35, wide_field::agents_less_players}, {37, wide_field::agents},
};
constexpr std::uint32_t wide_placeholder_base = 0x5A5A0000;
buffer code_region;
std::size_t code_used{};
std::size_t caves_planned{}, wide_caves{};
bool avoidance_parked_cave{};

buffer reserve_code(std::size_t bytes) {
    const auto committed = (bytes + 4095) & ~std::size_t(4095);
    for (unsigned attempt = 0; attempt < 4096; ++attempt) {
        const auto wanted = 0x150000000ull + static_cast<std::uintptr_t>(attempt) * 0x10000;
        auto memory = VirtualAlloc(reinterpret_cast<void*>(wanted), committed, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (!memory) continue;
        std::memset(memory, 0xCC, committed);
        return {reinterpret_cast<std::uintptr_t>(memory), committed};
    }
    throw std::runtime_error("agent capacity: no code memory within 2 GB of the image");
}

void cave(std::uintptr_t window_start, const std::vector<std::uint8_t>& old_bytes, const std::vector<std::uint8_t>& cave_bytes,
          const std::vector<cave_fixup>& fixups, const std::vector<cave_retarget>& retargets) {
    const auto length = old_bytes.size();
    if (length < 5 || length > 64 || cave_bytes.empty()) throw std::runtime_error("agent capacity: bad cave window");
    readable(window_start, static_cast<unsigned>(length));
    if (std::memcmp(reinterpret_cast<void*>(window_start), old_bytes.data(), length)) {
        char text[96];
        sprintf_s(text, "agent capacity: the shipped code differs in the cave window at %llX", static_cast<unsigned long long>(window_start));
        throw std::runtime_error(text);
    }
    const auto size = (cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    if (code_used + size > code_region.bytes) throw std::runtime_error("agent capacity: code cave memory exhausted");
    const auto at = code_region.data + code_used;
    code_used += size;
    auto* out = reinterpret_cast<std::uint8_t*>(at);
    std::memcpy(out, cave_bytes.data(), cave_bytes.size());
    for (const auto& f : fixups) {
        std::int32_t rel{};
        if (f.offset + 4 > cave_bytes.size() || f.end > cave_bytes.size() || f.end < f.offset + 4 ||
            !relative32(f.target, at + f.end, rel))
            throw std::runtime_error("agent capacity: cave fixup out of range");
        std::memcpy(out + f.offset, &rel, 4);
    }
    std::int32_t back{}, forth{};
    if (!relative32(window_start + length, at + cave_bytes.size() + 5, back) || !relative32(at, window_start + 5, forth))
        throw std::runtime_error("agent capacity: cave is not within 2 GB of its window");
    out[cave_bytes.size()] = 0xE9;
    std::memcpy(out + cave_bytes.size() + 1, &back, 4);
    std::uint8_t window[64];
    window[0] = 0xE9;
    std::memcpy(window + 1, &forth, 4);
    std::memset(window + 5, 0xCC, length - 5);
    for (std::size_t i = 0; i < length; ++i) add1(window_start + i, old_bytes[i], window[i]);
    for (const auto& t : retargets) {
        if (t.cave_offset >= cave_bytes.size()) throw std::runtime_error("agent capacity: cave retarget outside its cave");
        const auto target = at + t.cave_offset;
        if (t.kind == 0) {
            std::int32_t rel{};
            if (!relative32(target, t.field + 4, rel)) throw std::runtime_error("agent capacity: retargeted branch cannot reach its cave");
            add(t.field, t.old_value, static_cast<std::uint32_t>(rel), 4, true);
        } else {
            if (target <= image_base || target - image_base > 0x7FFFFFFFull)
                throw std::runtime_error("agent capacity: a jump-table entry cannot point into the cave (cave not above the image base within 2 GB)");
            add(t.field, t.old_value, static_cast<std::uint32_t>(target - image_base), 4, false);
        }
    }
    if (cave_table.size() <= 32)
        console::info("[agent capacity] cave %zu: window %llX+%zu -> cave %llX..%llX (retargets %zu)\n", caves_planned,
            static_cast<unsigned long long>(window_start), length, static_cast<unsigned long long>(at),
            static_cast<unsigned long long>(at + cave_bytes.size() + 5 - 1), retargets.size());
    ++caves_planned;
}

struct frame_field { std::uintptr_t address; unsigned width; std::uint32_t stock; unsigned unit; int sign; bool code; };
struct frame_cave_spec {
    std::uintptr_t window_start;
    std::vector<std::uint8_t> old_bytes, cave_bytes;
    std::uint32_t imm_offset, stock_frame, max_extra, probes;
};
const std::vector<frame_field> frame_fields_a = {
#include "agent_capacity/agent_capacity_frame_fields.inc"
};
const std::vector<frame_cave_spec> frame_caves_a = {
#include "agent_capacity/agent_capacity_frame_cave.inc"
};
const std::vector<frame_field> frame_fields_b = {
#include "agent_capacity/agent_capacity_frame_fields_adb8e0.inc"
};
const std::vector<frame_cave_spec> frame_caves_b = {
#include "agent_capacity/agent_capacity_frame_cave_adb8e0.inc"
};
const std::vector<frame_field> frame_fields_c = {
#include "agent_capacity/agent_capacity_frame_fields_added0.inc"
};
const std::vector<frame_cave_spec> frame_caves_c = {
#include "agent_capacity/agent_capacity_frame_cave_added0.inc"
};
const std::vector<frame_field> frame_fields_d = {
#include "agent_capacity/agent_capacity_frame_fields_86fba0.inc"
};
const std::vector<frame_cave_spec> frame_caves_d = {};
const std::vector<frame_field> frame_fields_e = {
#include "agent_capacity/agent_capacity_frame_fields_5532d0.inc"
};
const std::vector<frame_cave_spec> frame_caves_e = {
#include "agent_capacity/agent_capacity_frame_cave_5532d0.inc"
};
const std::vector<frame_field> frame_fields_e_base = {
    {0x1405535B2ull, 4, 0x2F0u, 1, 1, true}, {0x140553826ull, 4, 0x2F0u, 1, 1, true}, {0x1405538DEull, 4, 0x2F0u, 1, 1, true},
};
const std::vector<frame_cave_spec> frame_caves_none = {};
struct frame_set {
    const char* name;
    const std::vector<frame_field>& fields;
    const std::vector<frame_cave_spec>& caves;
    std::uint32_t extra;
    std::size_t planned_fields{}, planned_caves{};
};
std::vector<frame_set> frame_sets;

void plan_frame_set(frame_set& set) {
    if (!set.extra) return;
    for (const auto& f : set.fields) {
        if (!f.unit || set.extra % f.unit) throw std::runtime_error("agent capacity: frame grow X does not fit the unit of a field");
        const auto wide = static_cast<std::int64_t>(f.stock) + static_cast<std::int64_t>(f.sign) * static_cast<std::int64_t>(set.extra / f.unit);
        const std::int64_t mask = f.width >= 4 ? 0xFFFFFFFFll : ((1ll << (8 * f.width)) - 1);
        if (f.width < 4 && (wide < 0 || wide > mask)) throw std::runtime_error("agent capacity: frame grow value does not fit its field");
        add(f.address, f.stock, static_cast<std::uint32_t>(wide & mask), f.width, f.code);
        ++set.planned_fields;
    }
    for (const auto& c : set.caves) {
        if (set.extra > c.max_extra) throw std::runtime_error("agent capacity: frame grow X is above the largest X its probe cave was planned for");
        auto bytes = c.cave_bytes;
        const std::uint32_t frame = c.stock_frame + set.extra;
        if (c.imm_offset + 4 > bytes.size()) throw std::runtime_error("agent capacity: bad frame cave");
        std::memcpy(bytes.data() + c.imm_offset, &frame, 4);
        cave(c.window_start, c.old_bytes, bytes, {}, {});
        ++set.planned_caves;
    }
}

void plan_frames() {
    frame_sets.clear();
    frame_sets.push_back({"1403E61B0", frame_fields_a, frame_caves_a, L.frame_extra()});
    frame_sets.push_back({"140ADB8E0", frame_fields_b, frame_caves_b, L.frame_extra_b()});
    frame_sets.push_back({"140ADDED0", frame_fields_c, frame_caves_c, L.frame_extra_c()});
    frame_sets.push_back({"14086FBA0", frame_fields_d, frame_caves_d, snap_mask_room});
    frame_sets.push_back({"1405532D0", frame_fields_e, frame_caves_e, proxy_frame_extra});
    frame_sets.push_back({"1405532D0 (second array base)", frame_fields_e_base, frame_caves_none, proxy_frame_shift});
    for (auto& set : frame_sets) plan_frame_set(set);
}

char avoidance_clip_dispatch(void* a, std::intptr_t b, void* c, void* d);

utils::hook::detour avoidance_clip_hook, avoidance_solve_hook;
bool avoidance_on{}, avoidance_meter_on{};
avoidance::stats avoidance_stats;
std::atomic<std::uint64_t> avoidance_solves{}, avoidance_solves_big{}, avoidance_solves_unviewable{};
avoidance::workspace& avoidance_workspace() {
    static thread_local avoidance::workspace ws(4 * L.sentient_slots() + 64);
    return ws;
}
char avoidance_clip_stub(float* poly, int, int* count, const float* plane) {
    return avoidance_workspace().clip(avoidance_stats, poly, count, plane);
}
void avoidance_solve_stub(void* self, void* config, float* poly, int count, void* out, void* callback) {
    ++avoidance_solves;
    if (count > avoidance::stock_vertices) {
        ++avoidance_solves_big;
        const float* whole = avoidance_workspace().view(poly, count);
        if (whole) poly = const_cast<float*>(whole);
        else { count = avoidance::stock_vertices; ++avoidance_solves_unviewable; }
    }
    avoidance_solve_hook.invoke<void>(self, config, poly, count, out, callback);
}
void avoidance_meter() {
    static std::uint64_t last_calls{}, last_solves{};
    const auto calls = avoidance_stats.calls.load(), solves = avoidance_solves.load();
    if (calls == last_calls && solves == last_solves) return;
    last_calls = calls; last_solves = solves;
    console::info("[avoidance] {\"calls\":%llu,\"solves\":%llu,\"max_vertices\":%u,\"max_input\":%u,\"over_stock\":%llu,\"solves_big\":%llu,\"truncated\":%llu,\"inconsistent\":%llu,\"unviewable\":%llu}\n",
        static_cast<unsigned long long>(calls), static_cast<unsigned long long>(solves), avoidance_stats.max_vertices.load(), avoidance_stats.max_input.load(),
        static_cast<unsigned long long>(avoidance_stats.over_stock.load()), static_cast<unsigned long long>(avoidance_solves_big.load()),
        static_cast<unsigned long long>(avoidance_stats.truncated.load()), static_cast<unsigned long long>(avoidance_stats.inconsistent.load()),
        static_cast<unsigned long long>(avoidance_solves_unviewable.load()));
}
using navtrace_fn = std::uint64_t (*)(void*, void*, void*, std::uint64_t, void*);
constexpr std::uintptr_t navtrace_call_site = 0x1403E5AE4, navtrace_function = 0x14043EC10;
utils::hook::detour avoidance_plane_hook;
enum class trace_mode { off, count, skip, verify };
trace_mode avoidance_trace_mode = trace_mode::off;
struct trace_force { bool on = false; int calls = 0; char answer[2]{}; };
thread_local trace_force tl_trace;
struct trace_stats {
    std::atomic<std::uint64_t> planes{}, weighted{}, no_trace{}, one_candidate{}, tight{}, identity{}, needed{}, nonfinite{}, verify_bad{}, traces_run{};
    std::atomic<std::uint64_t> start_reused{}, start_verify_bad{};
} avoidance_trace_stats;
constexpr std::uintptr_t nav_query_build = 0x1404442A0, nav_project = 0x1405EB170, nav_project_distance = 0x1405EB0C0, nav_raycast = 0x140EB7830;
constexpr std::uintptr_t nav_project_threshold = 0x141475944;
using nav_query_fn = void (*)(void*, void*);
using nav_project_fn = unsigned char (*)(const void*, void*, std::uint32_t, void*, void*, void*, std::uint64_t);
using nav_distance_fn = float (*)(const void*, const void*, const void*);
using nav_raycast_fn = unsigned char (*)(void*, const void*, const void*, std::uint32_t, void*);
bool start_reuse = false;
struct alignas(16) start_cache { bool valid = false; float from[3]{}; void* nav = nullptr; std::uint32_t flags = 0; void* extra = nullptr; bool pass = false; unsigned char point[16]{}; };
thread_local start_cache tl_start;
struct alignas(16) nav_buffers { unsigned char query[32]; unsigned char start[32]; unsigned char end[32]; };
bool nav_project_point(void* nav, const void* point, std::uint32_t flags, void* extra, nav_buffers& b, unsigned char* out) {
    reinterpret_cast<nav_query_fn>(nav_query_build)(nav, b.query);
    if (!reinterpret_cast<nav_project_fn>(nav_project)(point, b.query, flags, nav, extra, out, 0)) return false;
    return !(reinterpret_cast<nav_distance_fn>(nav_project_distance)(point, out, b.query) >= *reinterpret_cast<const float*>(nav_project_threshold));
}
std::uint64_t navtrace_written(void* nav, const float* from, const float* to, std::uint32_t flags, void* extra) {
    nav_buffers b{};
    auto& c = tl_start;
    const bool hit = c.valid && c.nav == nav && c.flags == flags && c.extra == extra && std::memcmp(c.from, from, 12) == 0;
    bool pass;
    if (hit) {
        avoidance_trace_stats.start_reused.fetch_add(1, std::memory_order_relaxed);
        pass = c.pass;
        std::memcpy(b.start, c.point, 16);
        if (avoidance_trace_mode == trace_mode::verify) {
            nav_buffers v{};
            const bool again = nav_project_point(nav, from, flags, extra, v, v.start);
            if (again != pass || (pass && std::memcmp(v.start, b.start, 12) != 0)) avoidance_trace_stats.start_verify_bad.fetch_add(1, std::memory_order_relaxed);
        }
    } else {
        pass = nav_project_point(nav, from, flags, extra, b, b.start);
        c.valid = true; std::memcpy(c.from, from, 12); c.nav = nav; c.flags = flags; c.extra = extra; c.pass = pass; std::memcpy(c.point, b.start, 16);
    }
    if (!pass) return 0;
    if (!nav_project_point(nav, to, flags, extra, b, b.end)) return 0;
    float a[3], e[3];
    std::memcpy(a, b.start, 12); std::memcpy(e, b.end, 12);
    return reinterpret_cast<nav_raycast_fn>(nav_raycast)(nav, a, e, flags, extra);
}
std::uint64_t navtrace_stub(void* nav, void* from, void* to, std::uint64_t flags, void* extra) {
    auto& f = tl_trace;
    if (f.on) { const int i = f.calls++; return static_cast<unsigned char>(f.answer[i < 2 ? i : 1]); }
    avoidance_trace_stats.traces_run.fetch_add(1, std::memory_order_relaxed);
    if (start_reuse) return navtrace_written(nav, static_cast<const float*>(from), static_cast<const float*>(to), static_cast<std::uint32_t>(flags), extra);
    return reinterpret_cast<navtrace_fn>(navtrace_function)(nav, from, to, flags, extra);
}
bool keeps_box(const float* r, float limit) {
    const float reach = limit * (std::fabs(r[0]) + std::fabs(r[1]));
    const float margin = 1e-3f * (limit + std::fabs(r[3])) + 1e-4f;
    return std::isfinite(reach) && -reach - r[3] > margin;
}
enum class row_class { tight, identity, other, nonfinite };
row_class classify_row(const float* r, float limit) {
    for (int i = 0; i < 4; ++i) if (!std::isfinite(r[i])) return row_class::nonfinite;
    if (!(r[3] < limit)) return row_class::tight;
    return keeps_box(r, limit) ? row_class::identity : row_class::other;
}
void avoidance_plane_stub(void* self, void* config, const float* entry, float* out) {
    const auto original = [](void* a, void* b, const float* c, float* d) { avoidance_plane_hook.invoke<void>(a, b, c, d); };
    auto& st = avoidance_trace_stats;
    tl_start.valid = false;
    st.planes.fetch_add(1, std::memory_order_relaxed);
    if (entry[7] != 0.0f) { st.weighted.fetch_add(1, std::memory_order_relaxed); original(self, config, entry, out); return; }
    auto& f = tl_trace;
    float rows[4][4];
    f = {}; f.on = true; f.answer[0] = 1; f.answer[1] = 1;
    original(self, config, entry, rows[0]);
    const int traces = f.calls;
    int n = 1;
    if (traces > 0) {
        const char combos[3][2] = {{0, 0}, {1, 0}, {0, 1}};
        const int extra = traces >= 2 ? 3 : 1;
        for (int k = 0; k < extra; ++k) { f.calls = 0; f.answer[0] = combos[k][0]; f.answer[1] = combos[k][1]; original(self, config, entry, rows[n++]); }
    }
    f.on = false;
    if (traces == 0) {
        st.no_trace.fetch_add(1, std::memory_order_relaxed);
        if (avoidance_trace_mode == trace_mode::count) original(self, config, entry, out); else std::memcpy(out, rows[0], 16);
        return;
    }
    if (traces == 1) st.one_candidate.fetch_add(1, std::memory_order_relaxed);
    const float limit = *reinterpret_cast<const float*>(static_cast<const char*>(config) + 8);
    bool same = true, all_tight = true, all_identity = true, nonfinite = false;
    for (int k = 0; k < n; ++k) {
        if (k && std::memcmp(rows[k], rows[0], 16) != 0) same = false;
        const auto c = classify_row(rows[k], limit);
        if (c == row_class::nonfinite) nonfinite = true;
        if (c != row_class::tight) all_tight = false;
        if (c != row_class::identity) all_identity = false;
    }
    bool skip = true;
    if (same) {}
    else if (nonfinite) { st.nonfinite.fetch_add(1, std::memory_order_relaxed); skip = false; }
    else if (all_tight) st.tight.fetch_add(1, std::memory_order_relaxed);
    else if (all_identity) st.identity.fetch_add(1, std::memory_order_relaxed);
    else { st.needed.fetch_add(1, std::memory_order_relaxed); skip = false; }
    if (avoidance_trace_mode == trace_mode::count || !skip) { original(self, config, entry, out); return; }
    if (avoidance_trace_mode == trace_mode::verify) {
        original(self, config, entry, out);
        bool known = false;
        for (int k = 0; k < n && !known; ++k) known = std::memcmp(out, rows[k], 16) == 0;
        if (!known) st.verify_bad.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::memcpy(out, rows[0], 16);
}
bool plan_avoidance_traces() {
    if (utils::flags::has_flag("avoidance-trace-stock") || L.agents <= stock_agents) return false;
    static const unsigned char call_bytes[] = {0xE8, 0x27, 0x91, 0x05, 0x00};
    if (std::memcmp(reinterpret_cast<const void*>(navtrace_call_site), call_bytes, sizeof(call_bytes)) != 0) {
        console::error("[agent capacity] avoidance traces: the call at 0x1403E5AE4 differs from the shipped bytes; kept\n");
        return false;
    }
    avoidance_trace_mode = false ? trace_mode::count
        : false ? trace_mode::verify : trace_mode::skip;
    std::uint64_t hash = 0xCBF29CE484222325ull;
    for (auto p = reinterpret_cast<const unsigned char*>(navtrace_function); p < reinterpret_cast<const unsigned char*>(0x14043ED44); ++p) hash = (hash ^ *p) * 0x100000001B3ull;
    start_reuse = !utils::flags::has_flag("avoidance-start-stock");
    if (start_reuse && hash != 0x6F0F212895893EF4ull) {
        console::error("[agent capacity] avoidance traces: FUN_14043EC10 differs from the shipped bytes; the start projection is not shared\n");
        start_reuse = false;
    }
    utils::hook::call(navtrace_call_site, navtrace_stub);
    avoidance_plane_hook.create(0x1403E5700, avoidance_plane_stub);
    return true;
}
void avoidance_trace_meter() {
    const auto& s = avoidance_trace_stats;
    console::info("[avoidance traces] {\"mode\":%d,\"planes\":%llu,\"weighted\":%llu,\"no_trace\":%llu,\"one_candidate\":%llu,\"tight\":%llu,\"identity\":%llu,\"needed\":%llu,\"nonfinite\":%llu,\"traces_run\":%llu,\"verify_bad\":%llu,\"start_reuse\":%d,\"start_reused\":%llu,\"start_verify_bad\":%llu}\n",
        static_cast<int>(avoidance_trace_mode), static_cast<unsigned long long>(s.planes.load()), static_cast<unsigned long long>(s.weighted.load()),
        static_cast<unsigned long long>(s.no_trace.load()), static_cast<unsigned long long>(s.one_candidate.load()), static_cast<unsigned long long>(s.tight.load()),
        static_cast<unsigned long long>(s.identity.load()), static_cast<unsigned long long>(s.needed.load()),
        static_cast<unsigned long long>(s.nonfinite.load()), static_cast<unsigned long long>(s.traces_run.load()), static_cast<unsigned long long>(s.verify_bad.load()),
        start_reuse ? 1 : 0, static_cast<unsigned long long>(s.start_reused.load()), static_cast<unsigned long long>(s.start_verify_bad.load()));
}

void plan_avoidance() {
    avoidance_meter_on = false;
    avoidance_on = !utils::flags::has_flag("avoidance-stock");
    if (!avoidance_on) { console::info("[agent capacity] avoidance clip: shipped functions kept (-avoidance-stock)\n"); return; }
    avoidance_clip_hook.create(0x1403E6B10, avoidance_clip_stub);
    avoidance_solve_hook.create(0x1403E51C0, avoidance_solve_stub);
    const bool traces = plan_avoidance_traces();
    console::info("[agent capacity] avoidance traces: %s\n", !traces ? "shipped (every plane traced)" : avoidance_trace_mode == trace_mode::count ? "counted, every plane traced"
        : avoidance_trace_mode == trace_mode::verify ? "skipped where no row can change the polygon, verified against the real trace" : "skipped where no row can change the polygon");
    if (avoidance_meter_on) scheduler::loop(avoidance_meter, scheduler::main, 10s);
    if (avoidance_meter_on && traces) scheduler::loop(avoidance_trace_meter, scheduler::main, 10s);
    console::info("[agent capacity] avoidance clip: polygon workspace of %u vertices a thread (stock 32), meter %s, parked records %s\n", 4 * L.sentient_slots() + 64,
        avoidance_meter_on ? "on" : "off", avoidance_parked_cave ? "skipped by the solver" : "kept (stock)");
}

std::vector<cave_spec> scene_surface_reservations() {
    if (L.agents <= stock_agents || game::environment::is_dedi() || utils::flags::has_flag("stock-render-pools")
        || utils::flags::has_flag("stock-render-pools")) return {};
    using namespace asmjit::x86;
    using scene_surface::model_writer;
    const auto dobj_code = scene_surface::reservation_code(ecx, edi, model_writer::dobj);
    const auto xmodel_code = scene_surface::reservation_code(ecx, edi, model_writer::xmodel);
    const auto world_code = scene_surface::reservation_code(edx, r10d);
    block(0x140DDE68D, std::array<std::uint8_t, 2>{0x74, 0x1A}, std::array<std::uint8_t, 2>{0xEB, 0x1A});
    block(0x140E15211, std::array<std::uint8_t, 2>{0x74, 0x1E}, std::array<std::uint8_t, 2>{0xEB, 0x1E});
    return {
        {0x140DDE6BBull, {0xF0, 0x0F, 0xC1, 0x88, 0xA0, 0x18, 0, 0}, dobj_code, {}, {}},
        {0x140DE23BEull, {0xF0, 0x0F, 0xC1, 0x90, 0xA0, 0x18, 0, 0}, world_code, {}, {}},
        {0x140E1524Eull, {0xF0, 0x0F, 0xC1, 0x88, 0xA0, 0x18, 0, 0}, xmodel_code, {}, {}}
    };
}

#include "agent_capacity/scene_surface_wide.inc"

void plan_caves() {
    std::size_t total = 0;
    auto render_sites = scene_surface_reservations();
    if (!render_sites.empty() && L.agents > stock_agents && !game::environment::is_dedi() && !utils::flags::has_flag("stock-render-pools")
        && !utils::flags::has_flag("stock-render-pools"))
        wide_scene::install(render_sites);
    if (L.agents > stock_agents && !game::environment::is_dedi() && !utils::flags::has_flag("stock-render-pools")
        && !utils::flags::has_flag("stock-render-pools")) {
        const auto light_code = frustum_light_sort::search_code();
        render_sites.push_back({0x1400C2871ull, {0x85, 0xD2, 0x74, 0x61, 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0, 0, 0, 0, 0}, light_code, {}, {}});
    }
    for (const auto& c : render_sites) total += (c.cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    for (const auto& c : cave_table) total += (c.cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    for (const auto& c : rewind_cave_table) total += (c.cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    for (const auto& c : wide_cave_table) total += (c.cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    for (const auto& c : mask_cave_table) total += (c.cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    for (const auto& c : guard_cave_table) total += (c.cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    for (const auto& c : interp_cave_table) total += (c.cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    for (const auto* caves : {&frame_caves_a, &frame_caves_b, &frame_caves_c, &frame_caves_d})
        for (const auto& c : *caves) total += (c.cave_bytes.size() + 5 + 15) & ~std::size_t(15);
    const bool parked_cave = L.agents > stock_agents && !utils::flags::has_flag("avoidance-parked-stock");
    if (parked_cave) total += 48;
    if (!total) return;
    code_region = reserve_code(total);
    auto fault = parse_count(L"-agent-capacity-cave-fault", 0xFFFFFFFFu);
    wchar_t from_env[16]{};
        fault = static_cast<std::uint32_t>(std::wcstoul(from_env, nullptr, 10));
    std::size_t k = 0;
    for (const auto& c : cave_table) {
        if (k < 32 && (fault >> k) & 1u) {
            std::vector<std::uint8_t> trap(c.cave_bytes.size(), 0xCC);
            trap[0] = 0x0F; trap[1] = 0x0B;
            cave(c.window_start, c.old_bytes, trap, {}, c.retargets);
        } else cave(c.window_start, c.old_bytes, c.cave_bytes, c.fixups, c.retargets);
        ++k;
    }
    for (const auto& c : rewind_cave_table) {
        auto bytes = c.cave_bytes;
        if (bytes.size() != 8 || bytes[0] != 0x48 || bytes[1] != 0x89 || bytes[2] != 0x84 || bytes[3] != 0xDF)
            throw std::runtime_error("agent capacity: the rewind store cave is not mov [rdi+rbx*8+disp32],rax");
        const std::uint32_t disp = L.rewind_pointers();
        std::memcpy(bytes.data() + 4, &disp, 4);
        cave(c.window_start, c.old_bytes, bytes, c.fixups, c.retargets);
    }
    for (const auto& c : mask_cave_table) cave(c.window_start, c.old_bytes, c.cave_bytes, c.fixups, c.retargets);
    for (const auto& c : guard_cave_table) cave(c.window_start, c.old_bytes, c.cave_bytes, c.fixups, c.retargets);
    for (const auto& c : interp_cave_table) {
        auto bytes = c.cave_bytes;
        unsigned hits = 0;
        for (std::size_t at = 0; at + 4 <= bytes.size(); ++at) {
            std::uint32_t here{};
            std::memcpy(&here, bytes.data() + at, 4);
            if (here != interp_placeholder) continue;
            const std::uint32_t value = L.characters;
            std::memcpy(bytes.data() + at, &value, 4);
            ++hits;
        }
        if (hits != 1) throw std::runtime_error("agent capacity: the interpolation cave has no placeholder (or more than one)");
        cave(c.window_start, c.old_bytes, bytes, c.fixups, c.retargets);
    }
    unsigned found[std::size(wide_sites)]{};
    for (const auto& c : wide_cave_table) {
        auto bytes = c.cave_bytes;
        for (std::size_t wi = 0; wi < std::size(wide_sites); ++wi) {
            const std::uint32_t magic = wide_placeholder_base | wide_sites[wi].row;
            for (std::size_t at = 0; at + 4 <= bytes.size(); ++at) {
                std::uint32_t here{};
                std::memcpy(&here, bytes.data() + at, 4);
                if (here != magic) continue;
                const auto value = static_cast<std::int32_t>(L.wide_value(wide_sites[wi].what));
                std::memcpy(bytes.data() + at, &value, 4);
                ++found[wi];
            }
        }
        cave(c.window_start, c.old_bytes, bytes, c.fixups, c.retargets);
    }
    for (std::size_t wi = 0; wi < std::size(wide_sites); ++wi)
        if (found[wi] != 1) throw std::runtime_error("agent capacity: a wide site has no placeholder in its cave (or more than one)");
    wide_caves = wide_cave_table.size();
    if (parked_cave) {
        const std::vector<std::uint8_t> old_bytes{0x49, 0x8B, 0x0E, 0x49, 0x3B, 0x4D, 0x00};
        const std::vector<std::uint8_t> cave_bytes{
            0x49, 0x8B, 0x0E,
            0x48, 0x85, 0xC9,
            0x74, 0x0A,
            0x80, 0x79, 0x30, 0x00,
            0x0F, 0x84, 0x00, 0x00, 0x00, 0x00,
            0x49, 0x3B, 0x4D, 0x00};
        cave(0x1403E62A0, old_bytes, cave_bytes, {{14, 18, 0x1403E6398}}, {});
        avoidance_parked_cave = true;
    }
    if (fault) console::info("[agent capacity] cave fault switch: mask %X (ud2 instead of the instruction)\n", fault);
    for (const auto& c : render_sites) cave(c.window_start, c.old_bytes, c.cave_bytes, c.fixups, c.retargets);
    plan_frames();
}

void check_guards() {
    std::vector<buffer> checked{agent_pool, sentient_pool, sentient_refs, table8, table20, parts_pool, entity_queue, state_a, state_c, state_client, state_x, proxy_list, ai_pools[0].storage, ai_pools[1].storage};
    checked.insert(checked.end(), std::begin(pool_server), std::end(pool_server));
    checked.insert(checked.end(), std::begin(pool_client), std::end(pool_client));
    for (const auto& pool : checked)
        for (unsigned i = 0; i < 16; ++i)
            if (*reinterpret_cast<const unsigned char*>(pool.data - 16 + i) != 0xA7 ||
                *reinterpret_cast<const unsigned char*>(pool.data + pool.bytes + i) != 0xA7) {
                game::Com_Error(game::ERR_FATAL, "agent capacity: a relocated table was written out of bounds");
                return;
            }
}

utils::hook::detour link_mapents_hook;
std::uint8_t* record_block{};
const void* record_block_owner{};
unsigned link_calls{};

unsigned entity_index_bits() {
    const auto list = *reinterpret_cast<const std::uintptr_t*>(0x141BB3B20ull + 16 * 6);
    if (list < image_base || list + 62 * 12 > image_end) return 0;
    const auto* d = reinterpret_cast<const std::int32_t*>(list);
    for (unsigned i = 0; i < 62; ++i)
        if (d[3 * i] == 0x78) return d[3 * i + 1] > 0 ? static_cast<unsigned>(d[3 * i + 1]) : 0;
    return 0;
}

std::string mapents_name(const std::uint8_t* s) {
    const auto text = *reinterpret_cast<const char* const*>(s);
    MEMORY_BASIC_INFORMATION info{};
    if (!text || VirtualQuery(text, &info, sizeof(info)) != sizeof(info) || info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
        reinterpret_cast<std::uintptr_t>(text) + 64 > reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize)
        return "?";
    std::string name;
    for (unsigned i = 0; i < 64 && text[i]; ++i) {
        if (text[i] < 0x20 || text[i] > 0x7E) return "?";
        name += text[i];
    }
    return name.empty() ? "?" : name;
}

struct remap_report {
    std::uint32_t entries[2]{}, link{}, event{}, kept_reserved{}, kept_big{}, shifted_record{}, shifted_beyond{}, would_name_blank{}, would_become_record{}, other_nonzero{};
    std::uint32_t beyond_value[4]{}, beyond_values{};
};
remap_report remap_part_records(std::uint8_t* s, std::uint32_t reserved, std::uint32_t added, std::uint32_t total, bool apply) {
    remap_report r{};
    for (unsigned group = 0; group < 2; ++group) {
        const auto count = *reinterpret_cast<const std::uint16_t*>(s + 0x170 + 2 * group);
        auto* base = *reinterpret_cast<std::uint8_t**>(s + 0x178 + 8 * group);
        if (!base || !count) continue;
        r.entries[group] = count;
        for (unsigned i = 0; i < count; ++i) {
            auto* entry = base + static_cast<std::size_t>(i) * part_entry_bytes;
            const auto type = *reinterpret_cast<const std::uint32_t*>(entry + part_entry_type_offset);
            auto& index = *reinterpret_cast<std::uint16_t*>(entry + part_entry_record_offset);
            if (type != part_type_record_link && type != part_type_record_event) { if (index) ++r.other_nonzero; continue; }
            (type == part_type_record_link ? r.link : r.event)++;
            const auto next = remapped_record_index(index, reserved, added);
            if (index >= reserved && index < reserved + added) ++r.would_name_blank;
            if (index >= total && index < total + added) ++r.would_become_record;
            if (index >= total) {
                bool known = false;
                for (unsigned k = 0; k < r.beyond_values && k < 4; ++k) known = known || r.beyond_value[k] == index;
                if (!known && r.beyond_values++ < 4) r.beyond_value[r.beyond_values - 1] = index;
            }
            if (next == index) { (index < reserved ? r.kept_reserved : r.kept_big)++; continue; }
            (index < total ? r.shifted_record : r.shifted_beyond)++;
            if (apply) index = static_cast<std::uint16_t>(next);
        }
    }
    return r;
}

std::uint32_t count_unlinked_targets(const std::uint8_t* s, const std::uint8_t* array, std::uint32_t reserved, std::uint32_t total) {
    std::uint32_t bad{};
    for (unsigned group = 0; group < 2; ++group) {
        const auto count = *reinterpret_cast<const std::uint16_t*>(s + 0x170 + 2 * group);
        const auto* base = *reinterpret_cast<const std::uint8_t* const*>(s + 0x178 + 8 * group);
        if (!base || !count) continue;
        for (unsigned i = 0; i < count; ++i) {
            const auto* entry = base + static_cast<std::size_t>(i) * part_entry_bytes;
            const auto type = *reinterpret_cast<const std::uint32_t*>(entry + part_entry_type_offset);
            const auto index = *reinterpret_cast<const std::uint16_t*>(entry + part_entry_record_offset);
            if ((type != part_type_record_link && type != part_type_record_event) || index < reserved || index >= total) continue;
            if (!*reinterpret_cast<const std::uintptr_t*>(array + static_cast<std::size_t>(index) * record_bytes + 0x80)) ++bad;
        }
    }
    return bad;
}

struct block_header { std::uint32_t total{}, reserved{}, server_end{}; const std::uint8_t* array{}; };
struct pointer_scan { std::uint64_t in_region{}, in_extra{}, mirrored{}; const void* region{}; std::size_t scanned{}; const std::uint64_t* first{}; };
pointer_scan scan_pointers_into(const std::uint8_t* lo, const std::uint8_t* hi, const void* where, const void* extra, std::size_t n, const block_header& old_header, const block_header& new_header) {
    pointer_scan result{};
    const auto from = reinterpret_cast<std::uintptr_t>(lo), to = reinterpret_cast<std::uintptr_t>(hi);
    auto count = [&](const void* start, std::size_t bytes, bool remember) {
        std::uint64_t found{};
        const auto* q = reinterpret_cast<const std::uint64_t*>((reinterpret_cast<std::uintptr_t>(start) + 7) & ~std::uintptr_t(7));
        const auto* end = reinterpret_cast<const std::uint64_t*>(reinterpret_cast<std::uintptr_t>(start) + bytes);
        for (; q + 1 <= end; ++q) {
            if (*q < from || *q >= to) continue;
            if (remember && reinterpret_cast<const std::uint8_t*>(q) - reinterpret_cast<const std::uint8_t*>(start) >= 0x10 && *q == from) {
                auto* header = reinterpret_cast<std::uint32_t*>(const_cast<std::uint64_t*>(q)) - 4;
                if (header[0] == old_header.total && header[1] == old_header.reserved && header[2] == old_header.server_end) {
                    header[0] = new_header.total; header[1] = new_header.reserved; header[2] = new_header.server_end;
                    *const_cast<std::uint64_t*>(q) = reinterpret_cast<std::uintptr_t>(new_header.array);
                    ++result.mirrored;
                    continue;
                }
            }
            if (remember && !found) result.first = q;
            ++found;
        }
        return found;
    };
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(where, &info, sizeof(info)) == sizeof(info) && info.State == MEM_COMMIT && !(info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
        result.region = info.BaseAddress;
        result.scanned = std::min<std::size_t>(info.RegionSize, 1ull << 30);
        result.in_region = count(info.BaseAddress, result.scanned, true);
    }
    if (extra && n) result.in_extra = count(extra, n, false);
    return result;
}

std::uintptr_t link_mapents_stub(void** pointer) {
    const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const auto result = link_mapents_hook.invoke<std::uintptr_t>(pointer);
    const auto first = link_calls++ < 4;
    if (first) console::info("[agent capacity] map ents link: call %u from %p, map ents %p\n", link_calls, reinterpret_cast<void*>(caller),
        pointer ? *pointer : nullptr);
    if (!pointer || !*pointer || !active) return result;
    auto* s = reinterpret_cast<std::uint8_t*>(*pointer);
    auto& total = *reinterpret_cast<std::uint32_t*>(s + 0x240);
    auto& reserved = *reinterpret_cast<std::uint32_t*>(s + 0x244);
    auto& server_end = *reinterpret_cast<std::uint32_t*>(s + 0x248);
    auto& array = *reinterpret_cast<std::uint8_t**>(s + 0x250);
    if (record_block && array != record_block) { _aligned_free(record_block); record_block = nullptr; record_block_owner = nullptr; }
    if (array == record_block) return result;
    const auto want = L.records;
    if (!reserved || reserved > total || server_end < reserved || server_end > total || !array) {
        console::info("[agent capacity] map ents: unexpected scriptable block (total %u reserved %u server end %u array %p): not touched\n", total, reserved,
            server_end, array);
        return result;
    }
    static bool logged{};
    {
        unsigned differing = 0;
        std::string offsets;
        for (unsigned i = 1; i < reserved; ++i) {
            if (!std::memcmp(array, array + i * record_bytes, record_bytes)) continue;
            ++differing;
            for (unsigned b = 0; b < record_bytes && offsets.size() < 120; ++b)
                if (array[b] != array[i * record_bytes + b]) offsets += " " + std::to_string(i) + ":" + std::to_string(b);
        }
        if (!logged) console::info("[agent capacity] map ents guard a: %u of %u reserved records differ from record 0%s\n", differing, reserved, offsets.c_str());
        const auto bits = entity_index_bits();
        const auto top = static_cast<std::uint64_t>(total) + (want > reserved ? want - reserved : 0);
        if (!logged) console::info("[agent capacity] map ents guard c: entity field 0x78 is %u bits, largest index+1 %llu (limit %llu)\n", bits,
            static_cast<unsigned long long>(top), bits ? (1ull << bits) - 1 : 0ull);
        if (!logged) console::info("[agent capacity] map ents: total %u reserved %u server end %u, wanted reserved %u\n", total, reserved, server_end, want);
        logged = true;
        if (differing) { game::Com_Error(game::ERR_FATAL, "agent capacity: stock reserved scriptable records differ (guard a)"); return result; }
        if (want > reserved && (!bits || top > (1ull << bits) - 1)) {
            game::Com_Error(game::ERR_FATAL, "agent capacity: the moved scriptable records do not fit the entity field 0x78 (guard c)");
            return result;
        }
    }
    if (std::max(reserved, want) > stream_pool_blocks(L.records)) {
        game::Com_Error(game::ERR_FATAL, "agent capacity: %u reserved scriptable records exceed the %u blocks of each stream buffer class", std::max(reserved, want), stream_pool_blocks(L.records));
        return result;
    }
    if (reserved >= want) { if (first) console::info("[agent capacity] map ents: %u reserved records are enough for %u agents (skipped)\n", reserved, L.agents); return result; }
    const auto added = want - reserved;
    const auto count = total + added;
    auto* block = static_cast<std::uint8_t*>(_aligned_malloc(static_cast<std::size_t>(count) * record_bytes, 64));
    if (!block) { game::Com_Error(game::ERR_FATAL, "agent capacity: no memory for %u scriptable records", count); return result; }
    for (unsigned i = 0; i < count; ++i)
        std::memcpy(block + static_cast<std::size_t>(i) * record_bytes, array + static_cast<std::size_t>(moved_record_source(i, reserved, added)) * record_bytes, record_bytes);
    const auto old_total = total, old_reserved = reserved, old_server_end = server_end;
    const auto before = remap_part_records(s, old_reserved, added, old_total, false);
    wchar_t no_remap_env[16]{};
    const auto remap = !parse_count(L"-agent-capacity-no-record-remap", 1) &&
        true;
    const auto after = remap_part_records(s, old_reserved, added, old_total, remap);
    const auto* old_array = array;
    record_block = block;
    record_block_owner = s;
    array = block;
    reserved += added;
    server_end += added;
    total = count;
    const auto scan = scan_pointers_into(old_array, old_array + static_cast<std::size_t>(old_total) * record_bytes, old_array, block, static_cast<std::size_t>(count) * record_bytes,
        {old_total, old_reserved, old_server_end, old_array}, {total, reserved, server_end, block});
    const auto unlinked = count_unlinked_targets(s, block, reserved, total);
    std::uint64_t in_header{};
    for (unsigned o = 0; o < 0x340; o += 8) {
        const auto v = *reinterpret_cast<const std::uintptr_t*>(s + o);
        in_header += (v >= reinterpret_cast<std::uintptr_t>(old_array) && v < reinterpret_cast<std::uintptr_t>(old_array) + static_cast<std::size_t>(old_total) * record_bytes);
    }
    console::info("[agent capacity] map ents: scriptable records %u -> %u reserved (%u added), total %u, server end %u, block %p\n", reserved - added, reserved,
        added, total, server_end, block);
    if (scan.first) {
        const auto offset = static_cast<unsigned long long>(reinterpret_cast<const std::uint8_t*>(scan.first) - reinterpret_cast<const std::uint8_t*>(scan.region));
        const auto before_q = offset >= 16 ? static_cast<unsigned long long>(scan.first[-2]) : 0ull, after_q = static_cast<unsigned long long>(scan.first[1]);
        console::info("[agent capacity] map ents remap: first stale value %llX at %p (zone block + %llX; old array %p, the value is array + %llX), qwords around it: %llX %llX [%llX] %llX\n",
            static_cast<unsigned long long>(*scan.first), static_cast<const void*>(scan.first), offset, static_cast<const void*>(old_array),
            static_cast<unsigned long long>(*scan.first - reinterpret_cast<std::uintptr_t>(old_array)), before_q,
            offset >= 8 ? static_cast<unsigned long long>(scan.first[-1]) : 0ull, static_cast<unsigned long long>(*scan.first), after_q);
    }
    console::info("[agent capacity] map ents remap: map %s, S %p, %s, d %u, part entries %u + %u, record links %u, record events %u; indexes shifted %u to a record and %u beyond the "
        "records (values beyond: %u seen, first %u %u %u %u), kept %u below the reserved range and %u too large; left as authored these would have named an inserted blank %u times "
        "and turned from no record into a record %u times; other types with a value %u; entries naming a fixed record without a client state block: %u; stale pointers into the old array: %llu in the zone block %p (%zu bytes) besides %llu copies of the block header there, rewritten like S, %llu in the new "
        "block, %llu in the header\n", mapents_name(s).c_str(), static_cast<void*>(s), remap ? "remapped" : "NOT remapped (switch)", added, after.entries[0], after.entries[1], after.link,
        after.event, after.shifted_record, after.shifted_beyond, after.beyond_values, after.beyond_value[0], after.beyond_value[1], after.beyond_value[2], after.beyond_value[3],
        after.kept_reserved, after.kept_big, before.would_name_blank, before.would_become_record, after.other_nonzero, unlinked, static_cast<unsigned long long>(scan.in_region), scan.region, scan.scanned, static_cast<unsigned long long>(scan.mirrored),
        static_cast<unsigned long long>(scan.in_extra), static_cast<unsigned long long>(in_header));
    return result;
}

void commit_plan(std::vector<patch>& edits) {
    std::sort(edits.begin(), edits.end(), [](const patch& a, const patch& b) { return a.address < b.address; });
    for (std::size_t i = 1; i < edits.size(); ++i)
        if (edits[i - 1].address + edits[i - 1].width > edits[i].address)
            throw std::runtime_error("agent capacity: overlapping patches");
    std::size_t applied{};
    for (; applied < edits.size(); ++applied)
        if (!write(edits[applied], false)) {
            bool restored = write(edits[applied], true);
            while (applied) restored = write(edits[--applied], true) && restored;
            if (!restored) std::terminate();
            throw std::runtime_error("agent capacity: a code write failed; everything restored");
        }
}

utils::hook::detour motion_frame_hook;
std::once_flag motion_frame_once;

void* reserve_motion_buffers() {
    using namespace scene_motion_blur;
    const auto bytes = frame_stride + storage_bytes;
    for (std::uintptr_t address = 0x14D000000ull; address < frames + 0x70000000ull; address += 0x1000000) {
        auto* block = static_cast<std::uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(address), bytes, MEM_RESERVE, PAGE_NOACCESS));
        if (!block) continue;
        if (VirtualAlloc(block, storage_bytes, MEM_COMMIT, PAGE_READWRITE)
            && VirtualAlloc(block + frame_stride, storage_bytes, MEM_COMMIT, PAGE_READWRITE)) return block;
        VirtualFree(block, 0, MEM_RELEASE);
        break;
    }
    throw std::runtime_error("no memory for the two motion-blur frames");
}

void install_motion_buffers() {
    using namespace scene_motion_blur;
    if (!before_first_frame(*reinterpret_cast<const std::uint32_t*>(frame_count), *reinterpret_cast<const std::uintptr_t*>(current_frame))) {
        console::info("[agent capacity] motion blur stays at 65536 bytes: rendering already started\n");
        return;
    }
    std::vector<patch> edits;
    edits.reserve(sites.size());
    for (const auto& s : sites) {
        readable(s.address, s.length);
        if (std::memcmp(reinterpret_cast<const void*>(s.address), s.instruction.data(), s.length))
            throw std::runtime_error("motion-blur instruction differs at " + std::to_string(s.address));
    }
    auto* block = reserve_motion_buffers();
    const auto new_base = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(block) - frames);
    for (const auto& s : sites) {
        std::uint32_t old{};
        std::memcpy(&old, s.instruction.data() + s.field, sizeof(old));
        edits.push_back({s.address + s.field, sizeof(old), old, replacement(s, old, new_base), true});
    }
    try { commit_plan(edits); }
    catch (...) { VirtualFree(block, 0, MEM_RELEASE); throw; }
    console::info("[agent capacity] motion blur: %u usable bytes per frame (stock %u)\n", limit, stock_bytes);
}

void first_motion_frame(int local_client) {
    std::call_once(motion_frame_once, [] {
        try { install_motion_buffers(); }
        catch (const std::exception& e) { console::error("[agent capacity] motion blur stays stock: %s\n", e.what()); }
        motion_frame_hook.disable();
    });
    motion_frame_hook.invoke<void>(local_client);
}

void plan_motion_buffers() {
    if (L.agents <= stock_agents || game::environment::is_dedi() || utils::flags::has_flag("stock-render-pools")
        || utils::flags::has_flag("stock-render-pools")) return;
    const auto matches = [](std::uintptr_t at, std::initializer_list<std::uint8_t> expected) {
        readable(at, static_cast<unsigned>(expected.size()));
        return std::memcmp(reinterpret_cast<const void*>(at), expected.begin(), expected.size()) == 0;
    };
    if (!matches(0x140E27FE0, {0x48,0x89,0x5C,0x24,0x10,0x56,0x48,0x81,0xEC,0x30,0x01,0,0})
        || !matches(0x140E2804E, {0x48,0x8D,0x35,0xAB,0xB0,0x14,0x08})
        || !matches(0x140E281BE, {0x48,0x69,0xC8,0x80,0xD2,0x5B,0})
        || !matches(0x140E281CE, {0x48,0x89,0x0D,0xB3,0xAE,0x14,0x08})
        || !matches(0x140E281E1, {0xFF,0x05,0x59,0x8D,0x3E,0x07})) {
        console::error("[agent capacity] motion blur stays stock: frame initialization differs\n");
        return;
    }
    try { motion_frame_hook.create(0x140E27FE0, first_motion_frame); }
    catch (const std::exception& e) { console::error("[agent capacity] motion blur stays stock: %s\n", e.what()); }
}

class component final : public component_interface {
public:
    void post_unpack() override {
        const auto agents = parse_count(L"-agent-capacity", 100);
        if (!agents) return;
        const auto parts = std::max<std::uint32_t>(parse_count(L"-scriptable-parts", 0), scriptable_parts(agents));
        if (const auto why = refuse(agents); *why) throw std::runtime_error(std::string("agent capacity refused: ") + why);
        if (parts > 0xFFFF) throw std::runtime_error("agent capacity: parts are u16 links (at most 65535)");
        const auto records = requested_records();
        if (records > most_scriptable_records) throw std::runtime_error("agent capacity refused: -scriptable-records above " + std::to_string(most_scriptable_records) + " (the entity field 0x78 holds index + 1 up to 1,023 on the stock records)");
        L = make(agents, parts, records);
        agent_pool = reserve(L.agent_bytes());
        sentient_pool = reserve(L.sentient_bytes());
        sentient_refs = reserve(L.sentient_slots() * 2);
        table8 = reserve(L.table8_bytes());
        table20 = reserve(L.table20_bytes());
        parts_pool = reserve(L.parts * 4);
        entity_queue = reserve(L.queue_bytes());
        anim_info_heap = reserve(anim_info_heap_bytes);
        bone_buffer = reserve(2u << bone_shift);
        state_a = reserve(L.state_bytes());
        state_c = reserve(L.state_list_bytes());
        state_client = reserve(2 * (L.state_bytes() + 8));
        state_x = reserve(L.state_bytes());
        build_ai_objects();
        plan_agents();
        plan_archive();
        plan_client();
        plan_parts();
        plan_anim_info();
        plan_bone_buffer();
        plan_state();
        plan_pools();
        plan_proxy_list();
        plan_snapshot();
        plan_render_list();
        plan_compute_commands();
        plan_skin_cache();
        plan_ai_pool();
        plan_tables();
        plan_entity_queue();
        plan_caves();
        commit_plan(plan);
        plan_motion_buffers();
        init_record_hook.create(0x140C2A080, init_record_stub);
        death_reset_hook.create(0x140C3BDD0, death_reset_stub);
        release_nav_hook.create(0x1403E3930, release_nav_stub);
        link_mapents_hook.create(0x1403B8610, link_mapents_stub);
        plan_avoidance();
        active = true;
        contract = "agents-" + std::to_string(L.agents) + "-r" + std::to_string(L.records);
        scheduler::once([] {
            extend_free_list(0x143C1A580, 0x810, 2 * L.sentient_slots());
            extend_free_list(0x143BFA140, 0x30, 2 * L.sentient_slots());
            console::info("[agent capacity] anim info heap: %u usable bytes at %llX (stock 0x3FFC0 at 0x147995420), index base %llX\n", *reinterpret_cast<std::uint32_t*>(0x147994EE0ull),
                static_cast<unsigned long long>(*reinterpret_cast<std::uintptr_t*>(0x147994EE8ull)), static_cast<unsigned long long>(*reinterpret_cast<std::uintptr_t*>(0x147994ED0ull)));
            extend_free_list(anim_cache_head, anim_cache_node_bytes, anim_cache_extra_nodes);
            const auto value = std::to_string(L.agents);
            game::Dvar_RegisterString("scr_default_maxagents", value.data(), game::DVAR_FLAG_NONE, "Agents this server can hold");
            game::Dvar_RegisterInt("agent_capacity", L.agents, L.agents, L.agents, game::DVAR_FLAG_NONE, "Engine agent records");
            game::Dvar_RegisterInt("agent_capacity_parts", L.parts, L.parts, L.parts, game::DVAR_FLAG_NONE, "Reserved scriptable parts");
            game::Dvar_RegisterInt("agent_capacity_records", L.records, L.records, L.records, game::DVAR_FLAG_NONE, "Reserved scriptable records");
            console::info("[agent capacity] entity queue: rows %u at %p, %zu references\n", L.queue_rows(),
                reinterpret_cast<void*>(entity_queue.data), queue_references);
            console::info("[agent capacity] wide sites: %zu caves carry %zu 32-bit fields (characters %u, corpses %u / %u, agents %u)\n", wide_caves,
                std::size(wide_sites), L.characters, L.player_corpses, L.agent_corpses, L.agents);
            console::info("[agent capacity] replicated state: %u dwords (%u bytes a block), %zu fields, list table %u bytes\n", L.state_dwords(), L.state_bytes(),
                state_rows, L.state_list_bytes());
            console::info("[agent capacity] stream buffer pools: %u blocks a class (stock 128 128 64 32 32), %zu fields, server %p client %p\n", stream_pool_blocks(L.records),
                pool_rows, reinterpret_cast<void*>(pool_server[2].data), reinterpret_cast<void*>(pool_client[2].data));
            console::info("[agent capacity] character proxy list: %u entries (stock 140), %zu fields, block %p\n", proxy_list_entries, sound_rows, reinterpret_cast<void*>(proxy_list.data));
            console::info("[agent capacity] snapshot entities: cap %u (stock 768), lists %u, server ring %u records a frame + %u a client, client ring %u a frame, %zu fields, cgame entity array at +0x%X\n",
                snapshot_entities, snapshot_entities, ring_frame_term, snapshot_entities, client_ring_per_frame, snapshot_rows, L.snap_entity_offset());
            console::info("[agent capacity] render parameter list (1,024 records): a full list skips the model (2 overflow branches)\n");
            for (const auto& set : frame_sets)
                console::info("[agent capacity] frame grow of %s: extra %u bytes, %zu fields, probe caves %zu\n", set.name, set.extra,
                    set.planned_fields, set.planned_caves);
            console::info("[agent capacity] agents=%u characters=%u map_start=%u parts=%u patches=%zu caves=%zu\n",
                L.agents, L.characters, L.map_start, L.parts, plan.size(), caves_planned);
        }, scheduler::main);
        scheduler::loop(check_guards, scheduler::main, 500ms);
    }
};

}

bool installed() noexcept { return active; }
std::uint32_t agents() noexcept { return active ? L.agents : stock_agents; }
const char* wire_contract() noexcept { return contract.c_str(); }
}

REGISTER_COMPONENT(agent_capacity::component)
