#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
namespace agent_capacity {

constexpr std::uint32_t stock_agents = 24, players = 18, stock_characters = players + stock_agents;
constexpr std::uint32_t stock_parts = 0x800;
constexpr std::uint32_t stock_state_dwords = 0x3F8, state_dwords_per_agent = 8;
constexpr std::uint32_t stock_snapshot_entities = 0x300, stock_snapshot_list = 0x400, entity_record_bytes = 0x110;
constexpr std::uint32_t snapshot_entities = 2048, snapshot_entities_shift = 11;
static_assert((1u << snapshot_entities_shift) == snapshot_entities && snapshot_entities <= 0x7FF + 1);
constexpr std::uint32_t stock_ring_frame_term = 0xA40;
constexpr std::uint32_t ring_frame_term = stock_ring_frame_term + 3 * (snapshot_entities - stock_snapshot_entities);
constexpr std::uint32_t stock_client_ring_per_frame = 0x258, client_ring_per_frame = snapshot_entities;
enum class wide_field { characters, characters_less_one, player_corpses, agent_corpses, minus_agent_corpses, agents, agents_less_players };
struct layout {
    std::uint32_t agents{}, characters{}, map_start{}, player_corpses{}, agent_corpses{};
    std::uint32_t parts{};
    std::uint32_t records{};
    constexpr std::int64_t wide_value(wide_field what) const {
        switch (what) {
        case wide_field::characters: return characters;
        case wide_field::characters_less_one: return static_cast<std::int64_t>(characters) - 1;
        case wide_field::player_corpses: return player_corpses;
        case wide_field::agent_corpses: return agent_corpses;
        case wide_field::minus_agent_corpses: return -static_cast<std::int64_t>(agent_corpses);
        case wide_field::agents: return agents;
        case wide_field::agents_less_players: return static_cast<std::int64_t>(agents) - players;
        }
        return 0;
    }
    constexpr std::uint32_t net_id_bits() const { return characters <= 127 ? 7 : (characters <= 256 ? 8 : 9); }
    constexpr bool wide_net_fields() const { return characters > 256; }
    constexpr std::uint32_t agent_bytes() const { return agents * 0x5010; }
    constexpr std::uint32_t sentient_slots() const { return 71 + agents - stock_agents; }
    constexpr std::uint32_t sentient_bytes() const { return sentient_slots() * 0xA0; }
    constexpr std::uint32_t character_growth() const { return (characters - stock_characters) * 0x2CA0; }
    constexpr std::uint32_t server_size() const { return 0x7A0D8 + character_growth(); }
    constexpr std::uint32_t client_tail() const { return 0xFD7F8 + character_growth(); }
    constexpr std::uint32_t client_flags() const { return 0xFDEA8 + character_growth(); }
    constexpr std::uint32_t client_char_table() const { return (client_flags() + characters + 15) & ~15u; }
    constexpr std::uint32_t client_size() const { return (client_char_table() + characters * 0xC0 + 15) & ~15u; }
    constexpr std::uint32_t reference_bytes() const { return 8 + characters * 0x40; }
    constexpr std::uint32_t table8_bytes() const { return characters * 8; }
    constexpr std::uint32_t table20_bytes() const { return characters * 5 * 20; }
    constexpr std::uint32_t queue_rows() const { return characters; }
    constexpr std::uint32_t queue_bytes() const { return queue_rows() * 0x208; }
    constexpr std::uint32_t state_dwords() const { return stock_state_dwords + state_dwords_per_agent * (agents - stock_agents); }
    constexpr std::uint32_t state_extra() const { return state_dwords() - stock_state_dwords; }
    constexpr std::uint32_t state_bytes() const { return 4 * state_dwords() + 0x808; }
    constexpr std::uint32_t state_list_bytes() const { return 24 * state_dwords() + 14; }
    constexpr std::uint32_t state_copies() const { return 47 + state_extra() / 32; }
    constexpr std::uint32_t state_hunk_growth() const { return ((state_bytes() + 0x7F) & ~0x7Fu) - 0x1800; }
    constexpr std::uint32_t snap_state_offset() const { return 0x3DC78 + agents * 0xC0; }
    constexpr std::uint32_t snap_entity_offset() const { return snap_state_offset() + state_bytes(); }
    constexpr std::uint32_t snap_size() const { return snap_entity_offset() + snapshot_entities * entity_record_bytes; }
    constexpr std::uint32_t controller_records() const { return characters * 2; }
    constexpr std::uint32_t controller_size() const { return characters * (2 + 0x48); }
    constexpr std::uint32_t xanim_base() const { return 0x8B50 + controller_size(); }
    constexpr std::uint32_t xanim_counts() const { return characters * 4; }
    constexpr std::uint32_t xanim_counter() const { return characters * 8; }
    constexpr std::uint32_t xanim_data() const { return xanim_counter() + 4; }
    constexpr std::uint32_t frame_size() const { return xanim_base() + xanim_data() + 1000 * 12; }
    constexpr std::uint32_t restore() const { return 0x2408 + 40 * frame_size(); }
    constexpr std::uint32_t rewind_base() const { return restore() + 0x12010; }
    constexpr std::uint32_t rewind_pointers() const { return (0x14 + characters + 7) & ~7u; }
    constexpr std::uint32_t rewind_active() const { return rewind_pointers() + characters * 8; }
    constexpr std::uint32_t archive_size() const { return rewind_base() + ((rewind_active() + 1 + 7) & ~7u); }
    constexpr std::int32_t archive_growth() const { return static_cast<std::int32_t>(archive_size()) - 0x2077F0; }
    constexpr std::uint32_t query_position_growth() const { return (characters - stock_characters) * 12; }
    constexpr std::uint32_t query_stack_growth() const { return ((characters - stock_characters) * 13 + 15) & ~15u; }
    constexpr std::uint32_t change_words() const { return (characters + 31) / 32; }
    constexpr std::uint32_t table_slots() const { return sentient_slots(); }
    constexpr std::uint32_t table1_offset() const { return 0x3F08; }
    constexpr std::uint32_t table2_offset() const { return 0x3F08 + table_slots() * 0x40; }
    constexpr std::uint32_t record_bytes() const { return (table2_offset() + table_slots() * 0x3C + 15) & ~15u; }
    constexpr std::uint32_t frame_extra() const { return ((2 * sentient_slots() - 71) * 32 + 15) & ~15u; }
    constexpr std::uint32_t frame_extra_b() const { return (sentient_slots() - 71) * 16; }
    constexpr std::uint32_t frame_extra_c() const { return (sentient_slots() - 71) * 32; }
};
constexpr std::uint32_t embedded_record_room = 0x20000;
constexpr std::uint32_t snap_mask_room = 48;
constexpr std::uint32_t frame_cave_max_extra_a = 0x52E0, frame_cave_max_extra_b = 0x1280, frame_cave_max_extra_c = 0x2500;
constexpr std::uint32_t max_analysed_agents = 320;
constexpr const char* refuse(std::uint32_t agents) {
    const auto c = players + agents;
    if (agents < stock_agents) return "fewer than the stock 24 agents";
    if ((c - stock_characters) % 4) return "players + agents - 42 must be a multiple of 4 (24, 28, ..., 320)";
    if (agents > max_analysed_agents) return "more than 320 agents is not supported";
    if (((c + 31) / 32) * 4 > snap_mask_room) return "character change mask does not fit the room of CG_SetNextSnap's frame grow";
    const auto slots = 71 + agents - stock_agents;
    if ((((2 * slots - 71) * 32 + 15) & ~15u) > frame_cave_max_extra_a) return "FUN_1403E61B0: the page-probe cave of its grown frame was planned for 320 agents";
    if ((slots - 71) * 32 > frame_cave_max_extra_c) return "FUN_140ADDED0: the page-probe cave of its grown frame was planned for 320 agents";
    if ((slots - 71) * 16 > frame_cave_max_extra_b) return "FUN_140ADB8E0: the page-probe cave of its grown frame was planned for 320 agents";
    if (((0x3F08 + slots * 0x40 + slots * 0x3C + 15) & ~15u) > embedded_record_room)
        return "the agent record with its per-sentient tables would not fit the room of a bot client's embedded record (0x20000 bytes)";
    return "";
}
constexpr bool state_budget_holds() {
    for (std::uint32_t n = 24; n <= 320; n += 4) {
        const std::uint32_t s = stock_state_dwords + state_dwords_per_agent * (n - stock_agents);
        if ((s - stock_state_dwords) % 32 || 4 * s > 0xFFFF) return false;
    }
    return true;
}
static_assert(state_budget_holds());
constexpr std::uint32_t stock_reserved_records = 200, record_bytes = 0x1D0;
constexpr std::uint32_t most_scriptable_records = 700;
constexpr std::uint32_t scriptable_record_reserve = 192, default_most_records = 512;
constexpr std::uint32_t default_reserved_records(std::uint32_t agents) {
    if (agents <= stock_agents) return stock_reserved_records;
    const auto need = agents + scriptable_record_reserve;
    const auto capped = need > default_most_records ? default_most_records : need;
    return capped > stock_reserved_records ? capped : stock_reserved_records;
}
constexpr std::uint32_t reserved_records(std::uint32_t agents, std::uint32_t requested = 0) {
    if (!requested) return default_reserved_records(agents);
    return requested > stock_reserved_records ? requested : stock_reserved_records;
}
constexpr std::uint32_t moved_record_source(std::uint32_t index, std::uint32_t reserved, std::uint32_t added) {
    return index < reserved ? index : (index < reserved + added ? 0 : index - added);
}
constexpr std::uint32_t part_entry_bytes = 0x70, part_entry_type_offset = 0, part_entry_record_offset = 0x4C, part_type_record_link = 3, part_type_record_event = 4;
constexpr std::uint32_t remapped_record_index(std::uint32_t index, std::uint32_t reserved, std::uint32_t added) {
    return index >= reserved && index + added <= 0xFFFF ? index + added : index;
}
constexpr std::uint32_t scriptable_parts(std::uint32_t agents) {
    const auto need = stock_parts + 32 * agents + 1024;
    const auto rounded = (need + 1023) / 1024 * 1024;
    return rounded > 8192 ? rounded : 8192;
}
static_assert(default_reserved_records(24) == 200 && default_reserved_records(28) == 220 && default_reserved_records(100) == 292 && default_reserved_records(164) == 356 &&
              default_reserved_records(232) == 424 && default_reserved_records(320) == 512 && reserved_records(320) == 512 && reserved_records(320, 376) == 376 &&
              reserved_records(320, 100) == 200 && reserved_records(100, 300) == 300 && default_reserved_records(320) <= most_scriptable_records);
static_assert(scriptable_parts(24) == 8192 && scriptable_parts(100) == 8192 && scriptable_parts(164) == 9216 && scriptable_parts(232) == 11264 &&
              scriptable_parts(320) == 13312 && scriptable_parts(320) <= 0xFFFF);
constexpr std::uint32_t stream_pool_classes = 5, stream_pool_slots = 2, stream_pool_min_blocks = 512;
constexpr std::uint32_t stream_pool_class_bytes[stream_pool_classes] = {16, 64, 256, 512, 3072};
constexpr std::uint32_t stock_stream_pool_blocks[stream_pool_classes] = {128, 128, 64, 32, 32};
constexpr std::uint32_t stream_pool_blocks(std::uint32_t records) { return records > stream_pool_min_blocks ? records : stream_pool_min_blocks; }
constexpr std::uint32_t stream_pool_array_bytes(std::uint32_t records, unsigned cls) { return stream_pool_blocks(records) * stream_pool_class_bytes[cls]; }
constexpr std::uint32_t stream_pool_stride(std::uint32_t records, unsigned cls) { return stream_pool_array_bytes(records, cls) + 8; }
static_assert(stream_pool_blocks(reserved_records(24)) == 512 && stream_pool_blocks(reserved_records(232)) == 512 && stream_pool_blocks(reserved_records(320)) == 512 &&
              stream_pool_array_bytes(reserved_records(232), 4) == 512 * 3072 && stream_pool_stride(reserved_records(232), 0) == 512 * 16 + 8 &&
              stream_pool_blocks(600) == 600 && stream_pool_stride(600, 4) == 600 * 3072 + 8);
constexpr std::uint32_t stock_proxy_entries = 140, proxy_entity_numbers = 0x7FF, proxy_corpse_entities = 16, proxy_actor_pool = 38;
constexpr std::uint32_t proxy_list_most = proxy_entity_numbers - proxy_corpse_entities;
constexpr std::uint32_t proxy_list_entries = (proxy_list_most + 4) / 5 * 5;
constexpr std::uint32_t proxy_entry_bytes = 8 + 0x30 + 16 + 16 + 4 * 8;
constexpr std::uint32_t proxy_selected_bytes = (4 * proxy_list_entries + 15) & ~15u;
constexpr std::uint32_t proxy_frame_shift = proxy_selected_bytes - 4 * stock_proxy_entries;
constexpr std::uint32_t proxy_frame_extra = proxy_frame_shift + 16 * (proxy_list_entries - stock_proxy_entries);
static_assert(proxy_list_entries == 2035 && proxy_list_entries % 5 == 0 && proxy_list_entries >= proxy_list_most && proxy_frame_shift % 16 == 0 &&
              proxy_frame_extra % 16 == 0 && proxy_frame_shift == 7584 && proxy_frame_extra == 37904 && 4 * stock_proxy_entries == 0x230 &&
              proxy_entry_bytes == 120);
constexpr std::uintptr_t anim_cache_head = 0x147994890ull;
constexpr std::uint32_t anim_cache_node_bytes = 0x360, anim_cache_stock_nodes = 84, dobj_records = 2048;
constexpr std::uint32_t anim_cache_extra_nodes = dobj_records - anim_cache_stock_nodes;
static_assert(anim_cache_extra_nodes == 1964 && anim_cache_node_bytes * dobj_records == 0x1B0000);
constexpr std::uintptr_t anim_info_stock_heap = 0x147995420ull, anim_info_stock_base = 0x1479953E0ull;
constexpr std::uint32_t anim_info_stock_bytes = 0x40000, anim_info_heap_bytes = 0x100000, anim_info_header = 0x40;
static_assert(anim_info_stock_heap - anim_info_stock_base == anim_info_header && anim_info_heap_bytes / 16 <= 0x10000 && anim_info_heap_bytes % 16 == 0 &&
              anim_info_stock_bytes - anim_info_header == 0x3FFC0);
constexpr std::uint32_t bone_stock_shift = 20, bone_shift = 22, bone_stock_cap = 0xFFFF0, bone_cap = (1u << bone_shift) - 0x10;
constexpr std::uintptr_t bone_stock_base = 0x141FE5F23ull;
static_assert(bone_cap == 0x3FFFF0 && (1u << bone_stock_shift) - 0x10 == bone_stock_cap);

constexpr layout make(std::uint32_t agents, std::uint32_t parts, std::uint32_t records = 0) {
    layout l{};
    l.agents = agents; l.characters = players + agents;
    l.player_corpses = l.characters; l.agent_corpses = l.characters + 8; l.map_start = l.characters + 16;
    l.parts = parts;
    l.records = reserved_records(agents, records);
    return l;
}
constexpr bool proxy_list_holds_the_characters() {
    for (std::uint32_t n = 24; n <= 320; n += 4)
        if (make(n, 0x800).characters + proxy_actor_pool > proxy_list_most || make(n, 0x800).map_start - make(n, 0x800).characters != proxy_corpse_entities) return false;
    return true;
}
static_assert(proxy_list_holds_the_characters());
constexpr bool fits_signed_byte(std::int64_t value) { return value >= -128 && value <= 127; }
constexpr std::uint32_t gamestate_agent_byte(std::uint32_t agents) { return agents < 255 ? agents : 255; }
constexpr bool byte_sites_hold(std::uint32_t agents) { return gamestate_agent_byte(agents) <= 255; }
constexpr bool accepted_counts_keep_byte_sites() {
    for (std::uint32_t n = 0; n <= 1024; ++n)
        if (refuse(n)[0] == 0 && !byte_sites_hold(n)) return false;
    return true;
}
static_assert(accepted_counts_keep_byte_sites());
static_assert(make(max_analysed_agents, 0x800).wide_value(wide_field::agent_corpses) == 18 + 320 + 8 &&
              make(max_analysed_agents, 0x800).wide_value(wide_field::minus_agent_corpses) == -(18 + 320 + 8) &&
              make(100, 0x800).wide_value(wide_field::characters_less_one) == 117 && make(100, 0x800).wide_value(wide_field::agents_less_players) == 82);
static_assert(make(100, 0x800).net_id_bits() == 7 && make(108, 0x800).net_id_bits() == 7 && make(112, 0x800).net_id_bits() == 8 &&
              make(232, 0x800).net_id_bits() == 8 && make(236, 0x800).net_id_bits() == 8 && make(240, 0x800).net_id_bits() == 9 &&
              make(320, 0x800).net_id_bits() == 9 && !make(236, 0x800).wide_net_fields() && make(240, 0x800).wide_net_fields() &&
              gamestate_agent_byte(232) == 232 && gamestate_agent_byte(254) == 254 && gamestate_agent_byte(255) == 255 && gamestate_agent_byte(320) == 255);
static_assert(make(24, 0x800).rewind_pointers() == 0x40 && make(84, 0x800).rewind_pointers() == 0x80 && make(100, 0x800).rewind_pointers() == 0x90);
static_assert(!fits_signed_byte(make(100, 0x800).rewind_pointers()));
static_assert(make(24, 0x800).state_dwords() == 1016 && make(24, 0x800).state_bytes() == 0x17E8 && make(24, 0x800).state_list_bytes() == 0x5F4E &&
              make(24, 0x800).state_copies() == 47 && make(24, 0x800).state_extra() == 0 && make(24, 0x800).state_hunk_growth() == 0);
static_assert(make(100, 0x800).state_dwords() == 1624 && make(164, 0x800).state_dwords() == 2136 && make(232, 0x800).state_dwords() == 2680);
static_assert(make(164, 0x800).state_bytes() == 10600 && make(232, 0x800).state_bytes() == 12776 && make(164, 0x800).state_copies() == 82);
static_assert(make(100, 0x800).snap_entity_offset() == 0x3DC78 + 100 * 0xC0 + 8552 &&
              make(100, 0x800).snap_size() == 0x3DC78 + 100 * 0xC0 + 8552 + 2048 * 0x110);
static_assert(ring_frame_term == 6464 && 16 * ring_frame_term + 16 * snapshot_entities == 136192 && 16 * 4 * snapshot_entities <= 136192);
static_assert(make(64, 0x800).client_char_table() == ((0xFDEA8 + 40 * 0x2CA0 + 82 + 15) & ~15u));
static_assert(make(64, 0x800).client_size() == ((make(64, 0x800).client_char_table() + 82 * 0xC0 + 15) & ~15u));
static_assert(make(24, 0x800).client_char_table() - 0xFDEA8 == 0x38 && make(24, 0x800).client_size() - make(24, 0x800).client_char_table() == 42 * 0xC0);
static_assert(make(64, 0x800).archive_size() == 0x2279D8);
static_assert(make(64, 0x800).query_stack_growth() == 0x210 && make(64, 0x800).query_position_growth() == 0x1E0);
static_assert(make(24, 0x800).archive_size() == 0x2077F0 && make(24, 0x800).frame_size() == 0xC7A8);
static_assert(make(24, 0x800).xanim_base() == 0x9774);
static_assert(make(24, 0x800).record_bytes() == ((0x3F08 + 71 * 0x7C + 15) & ~15u) && make(24, 0x800).table1_offset() == 0x3F08);
static_assert(make(100, 0x800).table2_offset() == 0x3F08 + 147 * 0x40 && make(100, 0x800).record_bytes() < embedded_record_room);
static_assert(make(24, 0x800).frame_extra() == 2272 && make(100, 0x800).frame_extra() == 7136 && make(100, 0x800).frame_extra() % 16 == 0);
static_assert(make(24, 0x800).frame_extra_b() == 0 && make(100, 0x800).frame_extra_b() == 1216 && make(24, 0x800).frame_extra_c() == 0 &&
              make(100, 0x800).frame_extra_c() == 2432);
static_assert(make(232, 0x800).sentient_slots() == 279 && make(232, 0x800).frame_extra() == 15584 && make(232, 0x800).frame_extra_b() == 3328 &&
              make(232, 0x800).frame_extra_c() == 6656);
static_assert(make(320, 0x800).sentient_slots() == 367 && make(320, 0x800).frame_extra() == frame_cave_max_extra_a && make(320, 0x800).frame_extra() == 21216 &&
              make(320, 0x800).frame_extra_b() == frame_cave_max_extra_b && make(320, 0x800).frame_extra_b() == 4736 &&
              make(320, 0x800).frame_extra_c() == frame_cave_max_extra_c && make(320, 0x800).frame_extra_c() == 9472);
static_assert(make(24, 0x800).queue_bytes() == 0x5550 && make(100, 0x800).queue_rows() == 118 && 18 + 100 == make(100, 0x800).queue_rows());
constexpr bool accepts_exactly_the_valid_counts() {
    for (std::uint32_t n = 0; n <= 1024; ++n)
        if ((refuse(n)[0] == 0) != (n >= 24 && n <= 320 && (n - 24) % 4 == 0)) return false;
    return true;
}
static_assert(accepts_exactly_the_valid_counts());
static_assert(refuse(100)[0] == 0 && refuse(232)[0] == 0 && refuse(236)[0] == 0 && refuse(320)[0] == 0 && refuse(78)[0] != 0 && refuse(324)[0] != 0 && refuse(321)[0] != 0 &&
              refuse(233)[0] != 0);

bool installed() noexcept;
std::uint32_t agents() noexcept;
const char* wire_contract() noexcept;
inline bool compatible_peer(std::string_view peer) noexcept {
    return (peer.empty() ? std::string_view("24") : peer) == std::string_view(wire_contract());
}

inline bool relative32(std::uintptr_t target, std::uintptr_t next, std::int32_t& result) noexcept {
    const auto delta = static_cast<long long>(target) - static_cast<long long>(next);
    if (delta > std::numeric_limits<std::int32_t>::max() || delta < std::numeric_limits<std::int32_t>::min()) return false;
    result = static_cast<std::int32_t>(delta);
    return true;
}
}
