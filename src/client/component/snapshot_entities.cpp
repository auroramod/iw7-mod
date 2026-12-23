#include <std_include.hpp>
#include "loader/component_loader.hpp"

#include "snapshot_entities.hpp"
#include "console/console.hpp"
#include "scheduler.hpp"

#include <utils/flags.hpp>
#include <utils/hook.hpp>

#include <array>
#include <cstring>

namespace snapshot_entities
{
	namespace
	{
		constexpr std::array<patch_site, 33> sites{{
			{0x14021F14Full, 4, 0x4AB8u, patch_op::entity_offset},
			{0x140277A7Cull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14034F21Full, 4, 0x258u, patch_op::client_ring},
			{0x1403504C2ull, 4, 0x44000u, patch_op::records_bytes},
			{0x1403504CCull, 4, 0x300u, patch_op::cap},
			{0x1403504DCull, 4, 0x400u, patch_op::cap},
			{0x14050A5A3ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x1405C7B8Bull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14068426Aull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14075C008ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14077E7C9ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x1407A9769ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x1407AA8DAull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x140821328ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14082EDFBull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x140845362ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14086FC6Cull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14086FD0Full, 4, 0x4AB8u, patch_op::entity_offset},
			{0x140870450ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x1408705BEull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x140872DFFull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x1408734E8ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x140873759ull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14099328Bull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x14099331Dull, 4, 0x4AB8u, patch_op::entity_offset},
			{0x140C688BDull, 4, 0x44000u, patch_op::records_bytes},
			{0x140C688C3ull, 4, 0xAE400u, patch_op::frame_bytes},
			{0x140C689E6ull, 4, 0x45000u, patch_op::baseline_bytes},
			{0x140C68A2Eull, 4, 0x400u, patch_op::cap},
			{0x140C68A3Aull, 4, 0x300u, patch_op::cap},
			{0x140C68A51ull, 1, 0xAu, patch_op::client_shift},
			{0x140C68A55ull, 4, 0xA40u, patch_op::frame_term},
			{0x140C68A69ull, 4, 0x400u, patch_op::cap},
		}};

		constexpr std::array<std::uintptr_t, 4> double_size_sites{{
			0x1408646D1ull,
			0x1408646EAull,
			0x140864726ull,
			0x1408648BDull,
		}};

		constexpr std::array<std::uintptr_t, 5> single_size_sites{{
			0x14086470Dull,
			0x14086471Full,
			0x1408648E9ull,
			0x1408648FBull,
			0x14086C728ull,
		}};

		std::uint32_t target_value(const patch_op op)
		{
			switch (op)
			{
			case patch_op::cap: return cap;
			case patch_op::client_shift: return cap_shift;
			case patch_op::frame_term: return ring_frame_term;
			case patch_op::records_bytes: return cap * entity_record_bytes;
			case patch_op::frame_bytes: return ring_frame_term * entity_record_bytes;
			case patch_op::baseline_bytes: return cap * entity_record_bytes + 0x1000;
			case patch_op::client_ring: return cap;
			case patch_op::entity_offset: return entity_offset;
			}

			return 0;
		}

		bool matches_expected(const std::uintptr_t address, const std::uint32_t width, const std::uint32_t expected)
		{
			std::uint32_t current = 0;
			std::memcpy(&current, reinterpret_cast<const void*>(address), width);
			return current == expected;
		}

		bool apply_writes()
		{
			std::vector<pending_write> writes;
			writes.reserve(sites.size() + double_size_sites.size() + single_size_sites.size());

			for (const auto& site : sites)
			{
				if (!matches_expected(site.address, site.width, site.expected))
				{
					return false;
				}

				writes.push_back({site.address, site.width, target_value(site.op)});
			}

			for (const auto address : double_size_sites)
			{
				if (!matches_expected(address, 4, 2 * stock_snapshot_size))
				{
					return false;
				}

				writes.push_back({address, 4, 2 * snapshot_size});
			}

			for (const auto address : single_size_sites)
			{
				if (!matches_expected(address, 4, stock_snapshot_size))
				{
					return false;
				}

				writes.push_back({address, 4, snapshot_size});
			}

			for (const auto& write : writes)
			{
				utils::hook::copy(write.address, &write.value, write.width);
			}

			return true;
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			if (utils::flags::has_flag("no-snapshot-entities") || utils::flags::has_flag("agent-capacity"))
			{
				return;
			}

			const auto applied = apply_writes();
			scheduler::once([applied]
			{
				if (!applied)
				{
					console::error("[snapshot] binary layout mismatch; keeping stock cap %u\n", stock_cap);
					return;
				}

				console::info("[snapshot] entity cap raised from %u to %u\n", stock_cap, cap);
			}, scheduler::main);
		}
	};
}

REGISTER_COMPONENT(snapshot_entities::component)
