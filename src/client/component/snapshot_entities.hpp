#pragma once

#include <cstdint>

namespace snapshot_entities
{
	enum class patch_op
	{
		cap,
		client_shift,
		frame_term,
		records_bytes,
		frame_bytes,
		baseline_bytes,
		client_ring,
		entity_offset,
	};

	struct patch_site
	{
		std::uintptr_t address;
		std::uint32_t width;
		std::uint32_t expected;
		patch_op op;
	};

	struct pending_write
	{
		std::uintptr_t address;
		std::uint32_t width;
		std::uint32_t value;
	};

	constexpr std::uint32_t stock_agents = 24;
	constexpr std::uint32_t stock_cap = 0x300;
	constexpr std::uint32_t stock_ring_frame_term = 0xA40;
	constexpr std::uint32_t entity_record_bytes = 0x110;
	constexpr std::uint32_t stock_state_bytes = 0x17E8;
	constexpr std::uint32_t stock_snapshot_size = 0x3DC78;

	constexpr std::uint32_t cap = 2048;
	constexpr std::uint32_t cap_shift = 11;
	constexpr std::uint32_t ring_frame_term = stock_ring_frame_term + 3 * (cap - stock_cap);
	constexpr std::uint32_t entity_offset = stock_snapshot_size + stock_agents * 0xC0 + stock_state_bytes;
	constexpr std::uint32_t snapshot_size = entity_offset + cap * entity_record_bytes;

	static_assert((1u << cap_shift) == cap && cap <= 0x800);
	static_assert(ring_frame_term == 6464);
	static_assert(16 * ring_frame_term + 16 * cap == 136192);
	static_assert(16 * 4 * cap <= 136192);
}
