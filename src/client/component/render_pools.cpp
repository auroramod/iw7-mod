#include <std_include.hpp>
#include "loader/component_loader.hpp"

#include "render_pools.hpp"
#include "console/console.hpp"
#include "scheduler.hpp"

#include "game/game.hpp"

#include <utils/flags.hpp>
#include <utils/hook.hpp>

#include <array>
#include <cstring>

namespace render_pools
{
	namespace
	{
		constexpr std::uintptr_t drawsurf_init_address = 0x140E34A80;
		constexpr std::uintptr_t drawsurf_capacities_address = 0x149EEAA00;
		constexpr std::uintptr_t drawsurf_bases_address = 0x149EEAAC0;
		constexpr std::size_t drawsurf_entry_size = 16;

		constexpr std::array<drawsurf_list, 2> drawsurf_lists{{
			{1, 0x100, 0x149E0AD80, 0x2000, "dynamic models"},
			{10, 0x1000, 0x149E3BD80, 0x2000, "sun shadow cascade 0"},
		}};

		constexpr std::array<std::uint8_t, 6> mdao_alloc_old{0x41, 0xB9, 0x00, 0x02, 0x00, 0x00};
		constexpr std::array<std::uint8_t, 6> mdao_alloc_new{0x41, 0xB9, 0x00, 0x08, 0x00, 0x00};
		constexpr std::array<std::uint8_t, 6> mdao_insert_old{0x81, 0xFA, 0x00, 0x02, 0x00, 0x00};
		constexpr std::array<std::uint8_t, 6> mdao_insert_new{0x81, 0xFA, 0x00, 0x08, 0x00, 0x00};
		constexpr std::array<std::uint8_t, 5> mdao_clamp_old{0xB9, 0x00, 0x02, 0x00, 0x00};
		constexpr std::array<std::uint8_t, 5> mdao_clamp_new{0xB9, 0x00, 0x08, 0x00, 0x00};

		constexpr std::array<byte_patch, 4> mdao_patches{{
			{0x1400C5EE6, mdao_alloc_old.data(), mdao_alloc_new.data(), mdao_alloc_old.size()},
			{0x1400C6182, mdao_insert_old.data(), mdao_insert_new.data(), mdao_insert_old.size()},
			{0x1400C5D50, mdao_clamp_old.data(), mdao_clamp_new.data(), mdao_clamp_old.size()},
			{0x1400C5C6F, mdao_clamp_old.data(), mdao_clamp_new.data(), mdao_clamp_old.size()},
		}};

		utils::hook::detour drawsurf_init_hook;
		std::array<void*, drawsurf_lists.size()> drawsurf_blocks{};

		void grow_drawsurf_lists()
		{
			auto* capacities = reinterpret_cast<volatile std::uint32_t*>(drawsurf_capacities_address);
			auto* bases = reinterpret_cast<volatile std::uintptr_t*>(drawsurf_bases_address);

			for (std::size_t i = 0; i < drawsurf_lists.size(); ++i)
			{
				const auto& list = drawsurf_lists[i];
				if (capacities[list.index] != list.stock_capacity || bases[list.index] != list.stock_base)
				{
					continue;
				}

				if (!drawsurf_blocks[i])
				{
					const auto bytes = static_cast<std::size_t>(list.grown_capacity) * drawsurf_entry_size;
					drawsurf_blocks[i] = VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
				}

				if (!drawsurf_blocks[i])
				{
					console::error("[render_pools] failed to allocate draw surface list %u (%s)\n", list.index, list.label);
					continue;
				}

				bases[list.index] = reinterpret_cast<std::uintptr_t>(drawsurf_blocks[i]);
				capacities[list.index] = list.grown_capacity;
			}
		}

		void drawsurf_init_stub()
		{
			drawsurf_init_hook.invoke<void>();
			grow_drawsurf_lists();
		}

		bool patch_mdao_occluders()
		{
			for (const auto& patch : mdao_patches)
			{
				if (std::memcmp(reinterpret_cast<const void*>(patch.address), patch.expected, patch.size) != 0)
				{
					return false;
				}
			}

			for (const auto& patch : mdao_patches)
			{
				utils::hook::copy(patch.address, patch.replacement, patch.size);
			}

			return true;
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			if (game::environment::is_dedi() || utils::flags::has_flag("stock-render-pools"))
			{
				return;
			}

			drawsurf_init_hook.create(drawsurf_init_address, drawsurf_init_stub);
			scheduler::once([]
			{
				grow_drawsurf_lists();
			}, scheduler::main);

			const auto mdao_ok = patch_mdao_occluders();
			if (!mdao_ok)
			{
				scheduler::once([]
				{
					console::error("[render_pools] mdao occluder layout mismatch; keeping stock caps\n");
				}, scheduler::main);
			}
		}
	};
}

REGISTER_COMPONENT(render_pools::component)
