#include <std_include.hpp>
#include "loader/component_loader.hpp"

#include "game/game.hpp"

#include <utils/hook.hpp>

#include <bit>
#include <span>

namespace static_models
{
	namespace
	{
		constexpr std::size_t frame_arena_size = 32 * 1024 * 1024;
		constexpr std::size_t umbra_arena_size = 64 * 1024 * 1024;

		constexpr std::ptrdiff_t max_surf_bytes = 10; // run key and surface index
		constexpr std::uint32_t max_batch_surfs = 16; // surface index has 4 bits for the model's surface
		constexpr std::uint32_t max_delayed_surfs = 8192; // the sort at 0x140DD09D0 overflows its stack at 12288
		constexpr std::uint32_t max_record_size = 512; // 128 instances and 16 surfaces
		constexpr std::uint32_t max_record_bytes = 0x10000; // surface index has 12 bits for the record, in steps of 16 bytes
		constexpr std::size_t camera_regions = 5;

		class frame_arena final
		{
		public:
			void reset()
			{
				this->used_ = 0;
			}

			std::uint8_t* allocate(const std::size_t size)
			{
				const auto offset = this->used_.fetch_add(size);
				return offset + size <= sizeof(this->memory_) ? this->memory_ + offset : nullptr;
			}

		private:
			std::atomic<std::size_t> used_{};
			std::uint8_t memory_[frame_arena_size];
		};

		frame_arena frame_arenas[2]; // the back end still reads the last frame's lists

		utils::hook::detour add_smodel_surf_hook;
		utils::hook::detour add_smodel_record_hook;
		utils::hook::detour add_subdiv_smodel_record_hook;
		utils::hook::detour add_camera_smodels_hook;
		utils::hook::detour add_light_shadow_smodels_hook;
		utils::hook::detour add_sun_shadow_smodels_hook;

		frame_arena& get_frame_arena()
		{
			return frame_arenas[*game::smpFrame];
		}

		void begin_frame_data_stub(const int local_client_num)
		{
			get_frame_arena().reset();
			utils::hook::invoke<void>(0x140E28290, local_client_num);
		}

		void grow_surfs(game::GfxSModelSurfList& list)
		{
			const auto used = list.write - list.begin;
			const auto size = (list.end - list.begin) * 2;

			auto* surfs = get_frame_arena().allocate(size);
			if (!surfs)
			{
				return;
			}

			std::memcpy(surfs, list.begin, used);

			if (list.run)
			{
				list.run = surfs + (list.run - list.begin);
			}

			list.begin = surfs;
			list.write = surfs + used;
			list.end = surfs + size;
		}

		void add_smodel_surf_stub(game::GfxSModelSurfList* list, const std::uint64_t key, const std::uint16_t surf)
		{
			if (list->end - list->write < max_surf_bytes)
			{
				grow_surfs(*list);
			}

			add_smodel_surf_hook.invoke<void>(list, key, surf);
		}

		void reserve_record(game::GfxSModelDrawLists& lists)
		{
			if (lists.recordLimit >= max_record_bytes || lists.recordLimit - lists.recordBytes >= max_record_size)
			{
				return;
			}

			auto* records = get_frame_arena().allocate(max_record_bytes);
			if (!records)
			{
				return;
			}

			std::memcpy(records, lists.records, lists.recordBytes);

			lists.records = records;
			lists.recordLimit = max_record_bytes;
		}

		std::uint32_t add_smodel_record_stub(void* model, const std::uint32_t lod, void* instances, const std::uint32_t count,
			game::GfxSModelDrawLists* lists, std::uint32_t* draw_type, std::uint16_t* record)
		{
			reserve_record(*lists);
			return add_smodel_record_hook.invoke<std::uint32_t>(model, lod, instances, count, lists, draw_type, record);
		}

		std::uint32_t add_subdiv_smodel_record_stub(void* model, const std::uint32_t lod, void* instances, void* subdiv_levels,
			const std::uint32_t count, game::GfxSModelDrawLists* lists, std::uint16_t* record)
		{
			reserve_record(*lists);
			return add_subdiv_smodel_record_hook.invoke<std::uint32_t>(model, lod, instances, subdiv_levels, count, lists, record);
		}

		void patch_record_alignment()
		{
			// record size rounds up to 16 bytes
			utils::hook::set<std::uint32_t>(0x140DCE5F4, 0x19);
			utils::hook::set<std::uint8_t>(0x140DCE5FA, 0xF0);
			utils::hook::set<std::uint32_t>(0x140DCE1FC, 0x19);
			utils::hook::set<std::uint8_t>(0x140DCE209, 0xF0);

			// surface index = record offset | surface
			for (const auto address : {0x140DCE9A9, 0x140DCEF0E, 0x140DCF231})
			{
				utils::hook::set<std::uint8_t>(address + 3, 0);
			}

			// record offset = (surface index >> 4) << 4
			for (const auto address : {0x140DEA995, 0x140DEAAB5, 0x140DEB3DD, 0x140DEB66D, 0x140DEB838,
				0x140DEB98B, 0x140DEBB68, 0x140DEBCBB, 0x140DEBEDD, 0x140DEC19D})
			{
				utils::hook::set<std::uint8_t>(address + 2, 4);
			}
		}

		void reserve_delayed_surfs(game::GfxSModelSurfList& list, const std::uint32_t count)
		{
			const auto needed = list.delayedCount + count;
			if (needed <= list.delayedLimit || needed > max_delayed_surfs)
			{
				return;
			}

			const auto limit = std::bit_ceil(needed);
			auto* memory = get_frame_arena().allocate(limit * sizeof(game::GfxSModelDelayedSurf));
			if (!memory)
			{
				return;
			}

			std::memcpy(memory, list.delayedSurfs, list.delayedCount * sizeof(game::GfxSModelDelayedSurf));

			list.delayedSurfs = reinterpret_cast<game::GfxSModelDelayedSurf*>(memory);
			list.delayedLimit = limit;
		}

		void reserve_delayed_surfs(const std::span<game::GfxSModelRegionLists> regions, const game::GfxSModelBatchMask& batches)
		{
			const auto batch_count = std::popcount(batches.bits[0]) + std::popcount(batches.bits[1]);

			for (auto& region : regions)
			{
				for (auto& list : region.lists)
				{
					reserve_delayed_surfs(list, batch_count * max_batch_surfs);
				}
			}
		}

		void add_camera_smodels_stub(game::GfxSModelDrawLists* lists, void* instances, game::GfxSModelBatchMask* batches, void* material_usage)
		{
			reserve_delayed_surfs({lists->regions, camera_regions}, *batches);
			add_camera_smodels_hook.invoke<void>(lists, instances, batches, material_usage);
		}

		void add_light_shadow_smodels_stub(game::GfxSModelDrawLists* lists, void* instances, game::GfxSModelBatchMask* batches, void* shadow_view)
		{
			if (shadow_view)
			{
				reserve_delayed_surfs({&lists->regions[1], 1}, *batches);
			}

			add_light_shadow_smodels_hook.invoke<void>(lists, instances, batches, shadow_view);
		}

		void add_sun_shadow_smodels_stub(game::GfxSModelDrawLists* lists, void* model, void* instances, game::GfxSModelBatchMask* batches)
		{
			reserve_delayed_surfs({lists->regions, 1}, *batches);
			add_sun_shadow_smodels_hook.invoke<void>(lists, model, instances, batches);
		}

		void init_umbra_query_stub(const std::uintptr_t query, void* tome)
		{
			thread_local auto* arena = VirtualAlloc(nullptr, umbra_arena_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
			if (!arena)
			{
				utils::hook::invoke<void>(0x140E904B0, query, tome);
				return;
			}

			const auto object = (query + 7) & ~7ull;
			utils::hook::invoke<void>(0x140E96C20, object, arena, umbra_arena_size);
			utils::hook::invoke<void>(0x140E981F0, object, tome, nullptr, nullptr);
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			if (game::environment::is_dedi())
			{
				return;
			}

			utils::hook::call(0x140E28235, begin_frame_data_stub);
			add_smodel_surf_hook.create(0x140DCF3D0, add_smodel_surf_stub);
			add_smodel_record_hook.create(0x140DCE4C0, add_smodel_record_stub);
			add_subdiv_smodel_record_hook.create(0x140DCE190, add_subdiv_smodel_record_stub);
			patch_record_alignment();
			add_camera_smodels_hook.create(0x140DCE680, add_camera_smodels_stub);
			add_light_shadow_smodels_hook.create(0x140DCED50, add_light_shadow_smodels_stub);
			add_sun_shadow_smodels_hook.create(0x140DCF0C0, add_sun_shadow_smodels_stub);

			utils::hook::call(0x1405FB7B4, init_umbra_query_stub);
		}
	};
}

REGISTER_COMPONENT(static_models::component)
