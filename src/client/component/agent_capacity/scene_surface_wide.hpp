#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace scene_surface_wide {
// Reserve one consecutive handle per record without a second atomic counter.
// Each 64 bytes of group storage buy one handle, including separate space for
// an empty world group's published endpoint. The actual records stay packed.
constexpr unsigned grain = 64, ids_per_frame = 0x8000, limit = (ids_per_frame - 1) * grain;
constexpr unsigned stock_base = 0xb5580, tail = 24;
enum class group_type { dobj, xmodel, world };

struct layout {
    std::uint32_t* decode_words;  // packed ID -> dword offset from the retail base
    std::uint16_t* encode_ids;    // one per dword of the backing span, including the frame gap
    unsigned displacement, stride;

    static unsigned record_bytes(group_type kind, const std::uint8_t* src, unsigned remaining) noexcept {
        if (remaining < 4) return 0;
        std::int32_t tag;
        std::memcpy(&tag, src, sizeof(tag));
        if (tag == -3) return 4;
        if (kind == group_type::xmodel) return 120;
        if (tag >= -2) return 88;
        const auto bones = static_cast<unsigned>(-3ll - tag);
        return bones <= remaining / 32 ? 88 + 32 * bones : 0;
    }

    bool reserve(unsigned frame, std::uint32_t& cursor, group_type kind, const std::uint8_t* src,
                 unsigned bytes, unsigned count, unsigned& result) const noexcept {
        const bool world = kind == group_type::world;
        if (frame > 1 || bytes > limit || count >= ids_per_frame) return false;
        if (world) {
            if (bytes != 28 + 24 * count) return false;
        } else {
            unsigned pos = 0;
            for (unsigned i = 0; i < count; ++i) {
                if (pos == bytes) return false;
                const auto n = record_bytes(kind, src + pos, bytes - pos);
                if (!n || n > bytes - pos) return false;
                pos += n;
            }
            if (pos != bytes) return false;
        }
        // Even a zero-record model can publish a group start. Never alias it
        // with a concurrent writer. An empty brush also reads a qword at +16.
        const unsigned entries = world ? 1 + std::max(1u, count) : std::max(1u, count);
        const unsigned padded = std::max((bytes + grain - 1) & ~(grain - 1), grain * entries);
        if (padded > limit) return false;
        std::atomic_ref<std::uint32_t> used(cursor);
        unsigned begin = used.load(std::memory_order_relaxed);
        do {
            if (begin > limit - padded) return false;
        } while (!used.compare_exchange_weak(begin, begin + padded, std::memory_order_relaxed));

        const unsigned first = frame * ids_per_frame + begin / grain;
        auto publish = [&](unsigned id, unsigned pos) {
            decode_words[id] = (displacement - stock_base + pos) / 4;
            encode_ids[(frame * stride + pos) / 4] = static_cast<std::uint16_t>(id);
        };
        unsigned pos = begin;
        for (unsigned i = 0; i < entries; ++i) {
            publish(first + i, pos);
            if (i + 1 == entries) break;
            pos += world ? (i == 0 ? 28u : 24u) : record_bytes(kind, src + (pos - begin), bytes - (pos - begin));
        }
        result = begin;
        return true;
    }
};
}
