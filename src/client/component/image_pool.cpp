#include <std_include.hpp>
#include "loader/component_loader.hpp"

#include "game/game.hpp"

#include "image_pool.hpp"

#include <utils/hook.hpp>
#include <utils/string.hpp>

namespace image_pool
{
	namespace
	{
		enum class table
		{
			used_bits,
			pending_bits,
			request_priority,
			resident_bits,
			priority,
			request_list,
			cache_records,
			cache_locks,
			touched_bits,
			distance,
			image_size,
			streamed_bits,
			forced_bits,
			loading_bits,
			part_records,
			load_list,
			image_bits,
			evict_list,
			sorted_list,
			count,
		};

		struct table_layout
		{
			std::uintptr_t stock_address;
			std::size_t stock_size;
			std::size_t size;
		};

		const table_layout layouts[] =
		{
			{0x144013D80, 0x1E80, image_count / 2},
			{0x144015C00, 0x1E80, image_count / 2},
			{0x144017A80, 0x3D000, image_count * 16},
			{0x144054A80, 0x1E80, image_count / 2},
			{0x144056900, 0x3D000, image_count * 16},
			{0x144093900, 0x1E800, image_count * 16},
			{0x1440B2180, 0xF4000, image_count * 0x40},
			{0x1441E31C0, 0x3D00, image_count},
			{0x1456859A0, 0x1E80, image_count / 2},
			{0x1457FA300, 0x3D000, image_count * 16},
			{0x14585BB00, 0xF400, image_count * 4},
			{0x1458CFD80, 0x1E80, image_count / 2},
			{0x1458D1C00, 0x1E80, image_count / 2},
			{0x1458D3A80, 0x1E80, image_count / 2},
			{0x1458D5900, 0x16E000, image_count * 0x60},
			{0x145A43900, 0x400, 0x800},
			{0x145A43D00, 0x7A0, image_count / 8},
			{0x145A4B2C0, 0x1E800, image_count * 16},
			{0x145A69B80, 0x1E800, image_count * 16},
		};

		static_assert(std::size(layouts) == static_cast<std::size_t>(table::count));

		std::uintptr_t moved_tables[std::size(layouts)]{};

		enum class site_type
		{
			rip,
			rva,
			rel,
			value32,
			value8,
		};

		struct site
		{
			std::uintptr_t address;
			site_type type;
			table target;
			std::int64_t offset;
			std::int64_t moved_offset;
			table base;
			std::int64_t base_offset;
			std::int64_t old_value;
			std::int64_t new_value;
		};

		site rip(const std::uintptr_t address, const table target, const std::int64_t offset)
		{
			return {address, site_type::rip, target, offset, offset, table::count, 0, 0, 0};
		}

		site rip(const std::uintptr_t address, const table target, const std::int64_t offset, const std::int64_t moved_offset)
		{
			return {address, site_type::rip, target, offset, moved_offset, table::count, 0, 0, 0};
		}

		site rva(const std::uintptr_t address, const table target, const std::int64_t offset)
		{
			return {address, site_type::rva, target, offset, offset, table::count, 0, 0, 0};
		}

		site rel(const std::uintptr_t address, const table target, const std::int64_t offset, const table base, const std::int64_t base_offset)
		{
			return {address, site_type::rel, target, offset, offset, base, base_offset, 0, 0};
		}

		site rel(const std::uintptr_t address, const table target, const std::int64_t offset, const std::uintptr_t base_address)
		{
			return {address, site_type::rel, target, offset, offset, table::count, static_cast<std::int64_t>(base_address), 0, 0};
		}

		site value32(const std::uintptr_t address, const std::int64_t old_value, const std::int64_t new_value)
		{
			return {address, site_type::value32, table::count, 0, 0, table::count, 0, old_value, new_value};
		}

		site value8(const std::uintptr_t address, const std::int64_t old_value, const std::int64_t new_value)
		{
			return {address, site_type::value8, table::count, 0, 0, table::count, 0, old_value, new_value};
		}

		const std::vector<site> sites =
		{
			rip(0x1404B681E, table::cache_records, 0x0),
			rip(0x1404B6931, table::cache_records, 0x0),
			rip(0x1404B6A0B, table::cache_records, 0x0),
			rip(0x1404B6A67, table::cache_records, 0x0),
			rel(0x1404B6A78, table::cache_locks, 0x0, table::cache_records, 0x0),
			rel(0x1404B6B23, table::cache_locks, 0x0, table::cache_records, 0x0),
			value32(0x1404B6C24, 0x4325C53F, 0xAAAAAAAB),
			value8(0x1404B6C36, 0x0C, 0x0E),
			value32(0x1404B6C39, 0x3D00, 0x6000),
			rva(0x1404B6C41, table::cache_locks, 0x0),
			rva(0x1404B6C72, table::resident_bits, 0x0),
			rip(0x1404B6CE5, table::cache_records, 0x0),
			value32(0x1404B6DCF, 0x3D00, 0x6000),
			rip(0x1404B6DFB, table::used_bits, 0x0),
			rva(0x1404B6EF2, table::request_list, 0x0),
			rva(0x1404B6F0F, table::forced_bits, 0x0),
			rva(0x1404B6F19, table::resident_bits, 0x0),
			rva(0x1404B6F23, table::priority, 0x0),
			rip(0x1404B6FB1, table::cache_records, 0xC),
			value32(0x1404B7054, 0xF4000, 0x180000),
			rip(0x1404B705A, table::cache_records, 0x0),
			rip(0x1404B711D, table::cache_records, 0x0),
			rip(0x1404B71CF, table::cache_locks, 0x0),
			rip(0x1404B7240, table::cache_records, 0x0),
			rip(0x1404B731E, table::cache_records, 0x0),
			rip(0x1404B7415, table::cache_records, 0x0),
			value32(0x1404B7504, 0x3D00, 0x6000),
			rip(0x1404B7523, table::used_bits, 0x0),
			rip(0x1404B75B9, table::cache_records, 0x0),
			value32(0x1404B764A, 0x3D00, 0x6000),
			rip(0x1404B7658, table::used_bits, 0x0),
			value32(0x1404B7680, 0x3D00, 0x6000),
			rel(0x1404B769C, table::resident_bits, 0x0, table::used_bits, 0x0),
			rel(0x1404B76C4, table::resident_bits, 0x0, table::used_bits, 0x0),
			rip(0x1404B780D, table::cache_locks, 0x0),
			rva(0x1404B8C30, table::request_list, 0x0),
			value32(0x1404B8C39, 0x4325C53F, 0xAAAAAAAB),
			value8(0x1404B8C44, 0x0C, 0x0E),
			value32(0x1404B8C47, 0x3D00, 0x6000),
			rva(0x1404B8C54, table::priority, 0x0),
			value32(0x1409E4DF0, 0x3D00, 0x6000),
			rva(0x1409E4E12, table::loading_bits, 0x0),
			rva(0x1409E4E6E, table::forced_bits, 0x0),
			rva(0x1409E4E9A, table::streamed_bits, 0x0),
			rva(0x1409E4EA8, table::used_bits, 0x0),
			rva(0x1409E4EB0, table::pending_bits, 0x0),
			rva(0x1409E4EBF, table::request_priority, 0x0),
			value32(0x1409E4EE0, 0x3D00, 0x6000),
			rva(0x1409E4EFD, table::used_bits, 0x0),
			rva(0x1409E4F07, table::forced_bits, 0x0),
			rva(0x1409E4F11, table::used_bits, 0x0),
			rva(0x1409E4F19, table::pending_bits, 0x0),
			rva(0x1409E4F21, table::request_priority, 0x0),
			rva(0x1409E50C0, table::forced_bits, 0x0),
			value32(0x1409E52C4, 0x7A00, 0xC000),
			value32(0x1409E52EF, 0xB700, 0x12000),
			rva(0x1409E52F5, table::forced_bits, 0x0),
			value32(0x1409E5304, 0x7A00, 0xC000),
			rva(0x1409E5329, table::forced_bits, 0x0),
			value32(0x1409E5339, 0xB700, 0x12000),
			rva(0x1409E534F, table::forced_bits, 0x0),
			rva(0x1409E536A, table::forced_bits, 0x0),
			value32(0x1409E53F6, 0x3D00, 0x6000),
			rva(0x1409E5404, table::forced_bits, 0x0),
			rva(0x1409E542B, table::forced_bits, 0x0),
			rva(0x1409E5448, table::forced_bits, 0x0),
			value32(0x1409E544F, 0x3D00, 0x6000),
			rva(0x1409E5467, table::forced_bits, 0x0),
			rip(0x1409E54CC, table::forced_bits, 0x10),
			rel(0x1409E54E0, table::streamed_bits, 0x0, table::forced_bits, 0x10),
			rel(0x1409E54F5, table::streamed_bits, 0x10, table::forced_bits, 0x30),
			rip(0x1409E5527, table::used_bits, 0x0),
			value32(0x1409E552E, 0x3D00, 0x6000),
			rip(0x1409E553E, table::request_priority, 0x0),
			value32(0x1409E5545, 0x3D000, 0x60000),
			value32(0x1409E5763, 0x3D00, 0x6000),
			rel(0x1409E578F, table::forced_bits, 0x0, 0x145688400),
			rel(0x1409E5838, table::forced_bits, 0x0, 0x145688400),
			value32(0x1409E58A2, 0x3D00, 0x6000),
			rel(0x1409E58C8, table::forced_bits, 0x0, 0x145688400),
			rel(0x1409E5968, table::forced_bits, 0x0, 0x145688400),
			rip(0x140A76BFF, table::touched_bits, 0x0),
			value32(0x140A76C10, 0x3D00, 0x6000),
			rip(0x140A772FB, table::touched_bits, 0x0),
			value32(0x140A77310, 0x3D00, 0x6000),
			rip(0x140A79B03, table::touched_bits, 0x0),
			rip(0x140A79B1F, table::streamed_bits, 0x0),
			value32(0x140A79B50, 0x3D00, 0x6000),
			value32(0x140A79BB6, 0x1E80, 0x3000),
			rip(0x140A7D8E1, table::resident_bits, 0x0),
			rip(0x140A7D8F2, table::part_records, 0x0),
			rel(0x140A7D94D, table::forced_bits, 0x0, 0x145688400),
			rel(0x140A7D956, table::streamed_bits, 0x0, 0x145688400),
			value32(0x140A7D95F, 0x4325C53F, 0xAAAAAAAB),
			value8(0x140A7D967, 0x0C, 0x0E),
			value32(0x140A7D96A, 0x3D00, 0x6000),
			value32(0x140A7D99C, 0x7A0, 0xC00),
			rip(0x140A7D9E6, table::part_records, 0x0),
			value32(0x140A7D9FE, 0x3D00, 0x6000),
			rva(0x140A7DA0C, table::resident_bits, 0x0),
			rva(0x140A7DA13, table::resident_bits, 0x0),
			value32(0x140A7DA1A, 0x7A00, 0xC000),
			rva(0x140A7DA24, table::resident_bits, 0x0),
			value32(0x140A7DA2B, 0xB700, 0x12000),
			rva(0x140A7DA35, table::resident_bits, 0x0),
			value32(0x140A7DA50, 0x3D00, 0x6000),
			rva(0x140A7DA78, table::streamed_bits, 0x0),
			rva(0x140A7DA93, table::loading_bits, 0x0),
			rva(0x140A7DAA0, table::image_bits, 0x0),
			rva(0x140A7DAB1, table::image_size, 0x0),
			rip(0x140A7DB22, table::part_records, 0x0),
			value32(0x140A7DB5C, 0x3D00, 0x6000),
			rva(0x140A7DB63, table::resident_bits, 0x0),
			rva(0x140A7DB6E, table::resident_bits, 0x0),
			value32(0x140A7DB75, 0x7A00, 0xC000),
			rva(0x140A7DB80, table::resident_bits, 0x0),
			value32(0x140A7DB87, 0xB700, 0x12000),
			rva(0x140A7DB92, table::resident_bits, 0x0),
			rva(0x140A7DBDC, table::image_bits, 0x0),
			rva(0x140A7DBF5, table::image_bits, 0x0),
			value32(0x140A7DCA4, 0x3D00, 0x6000),
			rva(0x140A7DCBC, table::streamed_bits, 0x0),
			rva(0x140A7DCEB, table::loading_bits, 0x0),
			rva(0x140A7DD9D, table::image_size, 0x0),
			rva(0x140A7DE47, table::request_list, 0x0),
			rva(0x140A7DE57, table::resident_bits, 0x0),
			rva(0x140A7DE62, table::forced_bits, 0x0),
			rva(0x140A7DE77, table::request_list, 0x0),
			value32(0x140A7E1E0, 0x3D00, 0x6000),
			rip(0x140A7E1FE, table::streamed_bits, 0x0),
			rip(0x140A7E525, table::request_list, 0x0),
			rva(0x140A7E9A7, table::image_bits, 0x0),
			rva(0x140A7E9BF, table::image_bits, 0x0),
			rva(0x140A7E9E4, table::image_bits, 0x0),
			rva(0x140A7EA05, table::part_records, 0x0),
			rva(0x140A7EA0D, table::part_records, 0x0),
			rva(0x140A7EA15, table::part_records, 0x10),
			rva(0x140A7EA1D, table::part_records, 0x10),
			rva(0x140A7EA25, table::part_records, 0x20),
			rva(0x140A7EA2D, table::part_records, 0x20),
			rva(0x140A7EA35, table::part_records, 0x30),
			rva(0x140A7EA3D, table::part_records, 0x30),
			rva(0x140A7EA45, table::part_records, 0x40),
			rva(0x140A7EA4D, table::part_records, 0x40),
			rva(0x140A7EA55, table::part_records, 0x50),
			rva(0x140A7EA5D, table::part_records, 0x50),
			rva(0x140A7EA65, table::image_size, 0x0),
			rva(0x140A7EA6D, table::image_size, 0x0),
			value32(0x140A7EA80, 0x3D00, 0x6000),
			rva(0x140A7EAB1, table::streamed_bits, 0x0),
			rva(0x140A7EABA, table::streamed_bits, 0x0),
			rva(0x140A7EAC6, table::streamed_bits, 0x0),
			rva(0x140A7EAE2, table::loading_bits, 0x0),
			rva(0x140A7EAEB, table::loading_bits, 0x0),
			rva(0x140A7EAF6, table::loading_bits, 0x0),
			rva(0x140A7EB35, table::resident_bits, 0x0),
			rva(0x140A7EB44, table::resident_bits, 0x0),
			rva(0x140A7EB51, table::resident_bits, 0x0),
			value32(0x140A7EB59, 0x3D00, 0x6000),
			value32(0x140A7EB65, 0x3D00, 0x6000),
			rva(0x140A7EB88, table::resident_bits, 0x0),
			rva(0x140A7EB97, table::resident_bits, 0x0),
			rva(0x140A7EBA5, table::resident_bits, 0x0),
			value32(0x140A7EBAD, 0x7A00, 0xC000),
			value32(0x140A7EBB9, 0x7A00, 0xC000),
			rva(0x140A7EBDC, table::resident_bits, 0x0),
			rva(0x140A7EBEB, table::resident_bits, 0x0),
			rva(0x140A7EBF9, table::resident_bits, 0x0),
			value32(0x140A7EC01, 0xB700, 0x12000),
			value32(0x140A7EC0D, 0xB700, 0x12000),
			rva(0x140A7EC21, table::resident_bits, 0x0),
			rva(0x140A7EC3D, table::resident_bits, 0x0),
			rva(0x140A7EC59, table::resident_bits, 0x0),
			value32(0x140A7ED63, 0x4325C53F, 0xAAAAAAAB),
			value8(0x140A7ED76, 0x0C, 0x0E),
			value32(0x140A7ED79, 0x3D00, 0x6000),
			rva(0x140A7ED89, table::part_records, 0x8),
			rva(0x140A7ED91, table::part_records, 0x0),
			rip(0x140A7EE33, table::used_bits, 0x0),
			rel(0x140A7EE9F, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A7EEA8, table::request_priority, 0x0, table::used_bits, 0x0),
			value32(0x140A7EEB9, 0x3D00, 0x6000),
			value32(0x140A7EEC2, 0x4325C53F, 0xAAAAAAAB),
			rel(0x140A7EEC7, table::distance, 0x0, 0x145688400),
			value8(0x140A7EED5, 0x0C, 0x0E),
			value32(0x140A7EEE0, -0xF400, -0x18000),
			rel(0x140A7EEF6, table::distance, 0x0, 0x145688400),
			value32(0x140A7EF10, 0x3D00, 0x6000),
			value32(0x140A7EF17, 0xF400, 0x18000),
			rel(0x140A7EF34, table::streamed_bits, 0x0, 0x145688400),
			rel(0x140A7EF3D, table::distance, 0x0, 0x145688400),
			rel(0x140A7EF4D, table::distance, 0x0, 0x145688400),
			value32(0x140A7EF62, 0x7A0, 0xC00),
			rip(0x140A7F028, table::pending_bits, 0x0),
			rip(0x140A7F036, table::resident_bits, 0x0),
			value32(0x140A7F0A9, 0x7A0, 0xC00),
			rip(0x140A7F1E1, table::evict_list, 0x0),
			rip(0x140A7F267, table::evict_list, 0x0),
			rip(0x140A7F2F0, table::request_list, 0x0),
			value32(0x140A7F4FB, 0x4325C53F, 0xAAAAAAAB),
			value8(0x140A7F507, 0x0C, 0x0E),
			value32(0x140A7F50B, 0x3D00, 0x6000),
			rva(0x140A7F520, table::part_records, 0x0),
			value32(0x140A7F630, 0xFFFFC300, 0xFFFFA000),
			rva(0x140A7F638, table::resident_bits, 0x0),
			rip(0x140A7F731, table::load_list, 0x0),
			value32(0x140A7F82E, 0x4325C53F, 0xAAAAAAAB),
			value8(0x140A7F847, 0x0C, 0x0E),
			value32(0x140A7F84B, 0x3D00, 0x6000),
			rva(0x140A7F882, table::part_records, 0x0),
			rva(0x140A7F8C5, table::priority, 0x0),
			rva(0x140A7F8EE, table::forced_bits, 0x0),
			rva(0x140A7F8F8, table::distance, 0x0),
			rva(0x140A7F903, table::part_records, 0x8),
			rva(0x140A7F90B, table::part_records, 0x0),
			rip(0x140A7FD39, table::resident_bits, 0x0),
			rip(0x140A7FD54, table::part_records, 0x0),
			rip(0x140A7FD5B, table::distance, 0x0),
			value32(0x140A7FDB0, 0x4325C53F, 0xAAAAAAAB),
			value8(0x140A7FDB8, 0x0C, 0x0E),
			value32(0x140A7FDBB, 0x3D00, 0x6000),
			value32(0x140A7FDEA, 0x7A0, 0xC00),
			rip(0x140A80408, table::distance, 0x0),
			rip(0x140A805E9, table::distance, 0x0),
			rip(0x140A80BC8, table::distance, 0x20),
			value32(0x140A80BCF, 0x7A0, 0xC00),
			rip(0x140A80BD4, table::priority, 0x20),
			rip(0x140A80CF4, table::request_list, 0x0),
			value32(0x140A8120E, 0x3D00, 0x6000),
			rva(0x140A8121E, table::priority, 0x0),
			rva(0x140A81226, table::priority, 0x0),
			rva(0x140A81247, table::priority, 0x0),
			rva(0x140A8124F, table::distance, 0x0),
			rva(0x140A81259, table::distance, 0x0),
			rva(0x140A81278, table::distance, 0x0),
			rva(0x140A8128B, table::distance, 0x0),
			value32(0x140A812D9, 0x16DC, 0x23FC),
			rip(0x140A812E0, table::resident_bits, 0x16DC, 0x23FC),
			rip(0x140A812EC, table::resident_bits, 0x0),
			rip(0x140A812F8, table::streamed_bits, 0x16DC, 0x23FC),
			rip(0x140A81304, table::streamed_bits, 0x0),
			rip(0x140A81310, table::forced_bits, 0x16DC, 0x23FC),
			rip(0x140A8131C, table::forced_bits, 0x0),
			value32(0x140A81335, 0x5B8, 0x900),
			rva(0x140A81340, table::forced_bits, 0x0),
			rva(0x140A81348, table::resident_bits, 0x0),
			rva(0x140A81358, table::streamed_bits, -0x4),
			rva(0x140A81395, table::forced_bits, 0x0),
			rva(0x140A813AB, table::streamed_bits, -0x20),
			rva(0x140A813B9, table::resident_bits, -0x20),
			rva(0x140A813D3, table::forced_bits, -0x10),
			rva(0x140A813E5, table::streamed_bits, -0x10),
			rva(0x140A813F3, table::resident_bits, -0x10),
			value32(0x140A8140D, 0xF40, 0x1800),
			value32(0x140A81443, 0x1E8, 0x300),
			value32(0x140A81450, 0xF40, 0x1800),
			value32(0x140A81486, 0xB700, 0x12000),
			value32(0x140A8148C, 0x7A00, 0xC000),
			rva(0x140A81494, table::priority, 0x0),
			rva(0x140A8149E, table::priority, 0x0),
			rva(0x140A814BF, table::priority, 0x0),
			rva(0x140A814C7, table::distance, 0x0),
			rva(0x140A814D1, table::distance, 0x0),
			rva(0x140A814F0, table::distance, 0x0),
			rva(0x140A81503, table::distance, 0x0),
			value32(0x140A81512, 0x3D00, 0x6000),
			value32(0x140A81523, 0x5B8, 0x900),
			value32(0x140A81530, 0x3D00, 0x6000),
			value32(0x140A81541, 0x5B8, 0x900),
			value32(0x140A81E55, 0x3D00, 0x6000),
			rva(0x140A81E82, table::resident_bits, 0x0),
			value32(0x140A839B3, 0x4325C53F, 0xAAAAAAAB),
			value32(0x140A839BA, 0x4325C53F, 0xAAAAAAAB),
			value8(0x140A839BF, 0x0C, 0x0E),
			value32(0x140A839C2, 0x3D00, 0x6000),
			value8(0x140A839E1, 0x0C, 0x0E),
			value32(0x140A839E4, 0x3D00, 0x6000),
			rel(0x140A839F1, table::part_records, 0x10, 0x145688400),
			rel(0x140A83A03, table::part_records, 0x10, 0x145688400),
			rel(0x140A83A2E, table::part_records, 0x0, 0x145688400),
			rel(0x140A83A37, table::part_records, 0x0, 0x145688400),
			value32(0x140A83E90, 0x4325C53F, 0xAAAAAAAB),
			value8(0x140A83E97, 0x0C, 0x0E),
			value32(0x140A83E9A, 0x3D00, 0x6000),
			rip(0x140A83EAA, table::part_records, 0x0),
			rip(0x140A851D4, table::resident_bits, 0x0),
			rip(0x140A851F8, table::priority, 0x0),
			rip(0x140A851FF, table::resident_bits, 0x0),
			value32(0x140A8529E, 0x7A0, 0xC00),
			value32(0x140A853F8, 0x7A0, 0xC00),
			value32(0x140A8565B, 0x7A0, 0xC00),
			rip(0x140A856B8, table::distance, 0x20),
			value32(0x140A856BF, 0x7A0, 0xC00),
			rip(0x140A85709, table::distance, 0x0),
			rip(0x140A857B0, table::image_bits, 0x0),
			rel(0x140A859EC, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85A19, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85A45, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85A72, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85ABD, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85B1C, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85B6B, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85BB9, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85C08, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85C71, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A85D7A, 0x3D00, 0x6000),
			rel(0x140A85D91, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A85DAC, 0x3D00, 0x6000),
			rel(0x140A85DC3, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A85DDD, 0x3D00, 0x6000),
			rel(0x140A85DF4, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A85E0F, 0x3D00, 0x6000),
			rel(0x140A85E26, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A85E66, 0x3D00, 0x6000),
			rel(0x140A85E7D, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A85EDD, 0x3D00, 0x6000),
			rel(0x140A85EF4, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85F1B, table::image_size, 0x0, 0x145688400),
			value32(0x140A85F50, 0x3D00, 0x6000),
			rel(0x140A85F67, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A85F8E, table::image_size, 0x0, 0x145688400),
			value32(0x140A85FC2, 0x3D00, 0x6000),
			rel(0x140A85FD9, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A86000, table::image_size, 0x0, 0x145688400),
			value32(0x140A86035, 0x3D00, 0x6000),
			rel(0x140A8604C, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A86073, table::image_size, 0x0, 0x145688400),
			value32(0x140A860D0, 0x3D00, 0x6000),
			rel(0x140A860E7, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A8610D, table::image_size, 0x0, 0x145688400),
			value32(0x140A8620A, 0x7A00, 0xC000),
			rel(0x140A86221, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A8623D, 0x7A00, 0xC000),
			rel(0x140A86254, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A8626F, 0x7A00, 0xC000),
			rel(0x140A86286, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A862A2, 0x7A00, 0xC000),
			rel(0x140A862B9, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A862F3, 0x7A00, 0xC000),
			rel(0x140A8630A, table::loading_bits, 0x0, 0x145688400),
			value32(0x140A8635F, 0x7A00, 0xC000),
			rel(0x140A86376, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A8639D, table::image_size, 0x0, 0x145688400),
			value32(0x140A863D2, 0x7A00, 0xC000),
			rel(0x140A863E9, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A86410, table::image_size, 0x0, 0x145688400),
			value32(0x140A86444, 0x7A00, 0xC000),
			rel(0x140A8645B, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A86482, table::image_size, 0x0, 0x145688400),
			value32(0x140A864B7, 0x7A00, 0xC000),
			rel(0x140A864CE, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A864F5, table::image_size, 0x0, 0x145688400),
			value32(0x140A86547, 0x7A00, 0xC000),
			rel(0x140A8655E, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A86585, table::image_size, 0x0, 0x145688400),
			value32(0x140A8662A, 0xB700, 0x12000),
			rel(0x140A86643, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A86654, table::image_size, 0x0, 0x145688400),
			value32(0x140A866B8, 0xB700, 0x12000),
			rel(0x140A866D1, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A866E2, table::image_size, 0x0, 0x145688400),
			value32(0x140A86745, 0xB700, 0x12000),
			rel(0x140A8675E, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A8676F, table::image_size, 0x0, 0x145688400),
			value32(0x140A867D3, 0xB700, 0x12000),
			rel(0x140A867EC, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A867FD, table::image_size, 0x0, 0x145688400),
			value32(0x140A8687E, 0xB700, 0x12000),
			rel(0x140A86897, table::loading_bits, 0x0, 0x145688400),
			rel(0x140A868A8, table::image_size, 0x0, 0x145688400),
			rip(0x140A8714A, table::distance, 0x0),
			rip(0x140A876E1, table::resident_bits, 0x0),
			rip(0x140A876E8, table::distance, 0x0),
			rip(0x140A87786, table::resident_bits, 0x0),
			rip(0x140A87795, table::distance, 0x20),
			value32(0x140A87803, 0x7A0, 0xC00),
			rip(0x140A87A05, table::resident_bits, 0x0),
			rip(0x140A87A11, table::distance, 0x0),
			rip(0x140A87A44, table::resident_bits, 0x0),
			rip(0x140A87A4B, table::distance, 0x0),
			value32(0x1409E54D3, 0xF4, 0x180),
			value32(0x140A81381, 0xB7, 0x120),
		};

		const std::uintptr_t u16_list_accesses[] =
		{
			0x1404B6EF2,
			0x1404B8C30,
			0x140A7DE47,
			0x140A7DE77,
			0x140A7E53D,
			0x140A7F1F2,
			0x140A7F305,
			0x140A7F740,
			0x140A7F76B,
			0x140A80D09,
		};

		template <typename T>
		T* get_table(const table target)
		{
			return reinterpret_cast<T*>(moved_tables[static_cast<std::size_t>(target)]);
		}

		std::int64_t stock_address(const table target)
		{
			return static_cast<std::int64_t>(layouts[static_cast<std::size_t>(target)].stock_address);
		}

		std::int64_t moved_address(const table target)
		{
			return static_cast<std::int64_t>(moved_tables[static_cast<std::size_t>(target)]);
		}

		bool test_bit(const std::uint32_t* bits, const std::uint32_t index)
		{
			return (bits[index >> 5] & (0x80000000u >> (index & 31))) != 0;
		}

		std::uint32_t& request_count()
		{
			return *reinterpret_cast<std::uint32_t*>(0x1440B2100);
		}

		std::uint32_t get_part_index(const std::uint32_t index)
		{
			return (index % image_count) * 4 + index / image_count;
		}

		void* allocate_near_image(const std::size_t size)
		{
			MEMORY_BASIC_INFORMATION info{};
			for (auto address = std::uintptr_t(0x140000000); address + size < 0x1C0000000;
				address = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize)
			{
				if (!VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)))
				{
					break;
				}

				if (info.State != MEM_FREE)
				{
					continue;
				}

				const auto start = (reinterpret_cast<std::uintptr_t>(info.BaseAddress) + 0xFFFF) & ~std::uintptr_t(0xFFFF);
				if (start + size > reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize)
				{
					continue;
				}

				if (auto* memory = VirtualAlloc(reinterpret_cast<void*>(start), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
				{
					return memory;
				}
			}

			throw std::runtime_error("image_pool: no free memory near the game image");
		}

		void move_tables()
		{
			std::size_t offsets[std::size(layouts)]{};
			std::size_t total = 0;
			for (auto i = 0u; i < std::size(layouts); ++i)
			{
				const auto adjacent = i > 0 && layouts[i - 1].stock_address + layouts[i - 1].stock_size == layouts[i].stock_address;
				if (!adjacent)
				{
					total = (total + 0xFFF) & ~std::size_t(0xFFF);
				}

				offsets[i] = total;
				total += layouts[i].size;
			}

			const auto base = reinterpret_cast<std::uintptr_t>(allocate_near_image(total + 0x1000));
			for (auto i = 0u; i < std::size(layouts); ++i)
			{
				moved_tables[i] = base + offsets[i];
			}
		}

		std::size_t get_instruction_length(const std::uintptr_t address)
		{
			ud_t ud;
			ud_init(&ud);
			ud_set_mode(&ud, 64);
			ud_set_pc(&ud, address);
			ud_set_input_buffer(&ud, reinterpret_cast<const std::uint8_t*>(address), 16);
			return ud_decode(&ud);
		}

		[[noreturn]] void throw_site_error(const std::uintptr_t address)
		{
			throw std::runtime_error(utils::string::va("image_pool: instruction at %llX does not match", address));
		}

		void patch_value(const std::uintptr_t address, const std::size_t length, const std::int64_t old_value, const std::int64_t new_value)
		{
			if (new_value < INT32_MIN || new_value > UINT32_MAX)
			{
				throw_site_error(address);
			}

			const auto old_bytes = static_cast<std::uint32_t>(old_value);
			const auto* bytes = reinterpret_cast<const std::uint8_t*>(address);
			std::size_t position = 0;
			auto matches = 0;
			for (auto i = 0u; i + 4 <= length; ++i)
			{
				if (std::memcmp(bytes + i, &old_bytes, 4) == 0)
				{
					position = i;
					++matches;
				}
			}

			if (matches != 1)
			{
				throw_site_error(address);
			}

			utils::hook::set<std::uint32_t>(address + position, static_cast<std::uint32_t>(new_value));
		}

		void apply_site(const site& site)
		{
			const auto length = get_instruction_length(site.address);
			const auto next = static_cast<std::int64_t>(site.address + length);
			const auto image_base = std::int64_t(0x140000000);

			switch (site.type)
			{
			case site_type::rip:
				patch_value(site.address, length, stock_address(site.target) + site.offset - next, moved_address(site.target) + site.moved_offset - next);
				break;
			case site_type::rva:
				patch_value(site.address, length, stock_address(site.target) + site.offset - image_base, moved_address(site.target) + site.moved_offset - image_base);
				break;
			case site_type::rel:
			{
				const auto stock_base = site.base == table::count ? site.base_offset : stock_address(site.base) + site.base_offset;
				const auto moved_base = site.base == table::count ? site.base_offset : moved_address(site.base) + site.base_offset;
				patch_value(site.address, length, stock_address(site.target) + site.offset - stock_base, moved_address(site.target) + site.moved_offset - moved_base);
				break;
			}
			case site_type::value32:
				patch_value(site.address, length, site.old_value, site.new_value);
				break;
			case site_type::value8:
				if (*reinterpret_cast<const std::uint8_t*>(site.address + length - 1) != site.old_value)
				{
					throw_site_error(site.address);
				}

				utils::hook::set<std::uint8_t>(site.address + length - 1, static_cast<std::uint8_t>(site.new_value));
				break;
			}
		}

		void widen_u16_access(const std::uintptr_t address)
		{
			const auto* bytes = reinterpret_cast<const std::uint8_t*>(address);
			const auto length = get_instruction_length(address);
			std::uint8_t widened[16]{};
			std::size_t in = 0;
			std::size_t out = 0;

			const auto operand_size_prefix = bytes[in] == 0x66;
			if (operand_size_prefix)
			{
				++in;
			}

			std::uint8_t rex = 0;
			if ((bytes[in] & 0xF0) == 0x40)
			{
				rex = bytes[in++];
				widened[out++] = rex;
			}

			const auto is_load = !operand_size_prefix && bytes[in] == 0x0F && bytes[in + 1] == 0xB7;
			const auto is_store = operand_size_prefix && bytes[in] == 0x89;
			const auto is_lea = !operand_size_prefix && bytes[in] == 0x8D;
			const auto is_add = !operand_size_prefix && bytes[in] == 0x83 && (bytes[in + 1] & 0x38) == 0;

			if (is_add)
			{
				if (bytes[length - 1] != 2)
				{
					throw_site_error(address);
				}

				utils::hook::set<std::uint8_t>(address + length - 1, 4);
				return;
			}

			if (is_load)
			{
				if (rex)
				{
					widened[0] = rex & ~0x08;
				}

				widened[out++] = 0x8B;
				in += 2;
			}
			else if (is_store || is_lea)
			{
				widened[out++] = bytes[in++];
			}
			else
			{
				throw_site_error(address);
			}

			const auto modrm = bytes[in++];
			widened[out++] = modrm;

			auto scaled = false;
			if ((modrm & 7) == 4 && (modrm >> 6) != 3)
			{
				auto sib = bytes[in++];
				const auto has_index = ((sib >> 3) & 7) != 4 || (rex & 0x02);
				if (has_index)
				{
					if ((sib >> 6) != 1)
					{
						throw_site_error(address);
					}

					sib = static_cast<std::uint8_t>((sib & 0x3F) | 0x80);
					scaled = true;
				}

				widened[out++] = sib;
			}

			if (is_lea && !scaled)
			{
				throw_site_error(address);
			}

			while (in < length)
			{
				widened[out++] = bytes[in++];
			}

			while (out < length)
			{
				widened[out++] = 0x90;
			}

			utils::hook::copy(address, widened, length);
		}

		unsigned int get_image_index(const char* image)
		{
			const auto* pool = static_cast<const char*>(game::g_assetPool[game::ASSET_TYPE_IMAGE]);
			return static_cast<unsigned int>((image - pool - 8) / 0x70);
		}

		char* get_image(const unsigned int index)
		{
			auto* pool = static_cast<char*>(game::g_assetPool[game::ASSET_TYPE_IMAGE]);
			return pool + 8 + static_cast<std::size_t>(index) * 0x70;
		}

		bool compare_request_priority(const std::uint32_t a, const std::uint32_t b)
		{
			const auto* priority = get_table<std::uint32_t>(table::priority);
			const auto difference = static_cast<std::int32_t>(priority[a] - priority[b]);
			return difference ? difference < 0 : a < b;
		}

		void sort_request_list(std::uint32_t* first, std::uint32_t* last, std::int64_t, void*)
		{
			std::sort(first, last, compare_request_priority);
		}

		void build_request_list()
		{
			std::vector<std::uint32_t> added(image_count * 4 / 32);
			auto* list = get_table<std::uint32_t>(table::request_list);
			const auto* loading = get_table<std::uint32_t>(table::loading_bits);
			const auto* stream_lists = reinterpret_cast<const game::GfxImageStreamList*>(0x145688400);
			const auto* list_bits = reinterpret_cast<const std::uint32_t*>(0x145856880);
			auto& count = request_count();

			for (auto word = 0u; word < 0x420; ++word)
			{
				auto active = list_bits[0x420 * 4 + word];
				while (active)
				{
					unsigned long high;
					_BitScanReverse(&high, active);
					const auto mask = 1u << high;
					active &= ~mask;

					const auto& stream_list = stream_lists[word * 32 + (31 - high)];
					for (auto plane = 0u; plane < 4; ++plane)
					{
						if (list_bits[0x420 * plane + word] & mask)
						{
							continue;
						}

						const auto* images = stream_list.images + stream_list.planeOffsets[plane];
						for (auto i = 0u; i < stream_list.planeCounts[plane]; ++i)
						{
							const auto index = images[i] + plane * image_count;
							const auto bit = 0x80000000u >> (index & 31);
							if (added[index >> 5] & bit)
							{
								continue;
							}

							added[index >> 5] |= bit;
							if (!test_bit(loading, index))
							{
								list[count++] = index;
							}
						}
					}
				}
			}
		}

		void update_forced_requests()
		{
			std::vector<std::uint32_t> forced(image_count * 4 / 32);
			std::memcpy(forced.data(), get_table<std::uint32_t>(table::forced_bits), forced.size() * sizeof(std::uint32_t));

			utils::hook::invoke<void>(0x1409E54C0);
			utils::hook::invoke<void>(0x1403B7480, 0x1409E4C80);
			utils::hook::invoke<void>(0x140A78990);
			auto* second = utils::hook::invoke<void*>(0x140A77A70);
			auto* first = utils::hook::invoke<void*>(0x140A77A60);
			alignas(16) std::uint8_t result[0x10]{};
			utils::hook::invoke<void>(0x1409E4380, first, second, result);
			utils::hook::invoke<void>(0x140A7C190);
			utils::hook::invoke<void>(0x140A812D0, forced.data(), image_count * 4 / 32);
		}

		void build_evict_list()
		{
			auto& count = *reinterpret_cast<std::uint32_t*>(0x145A69AC0);
			count = 0;

			auto* list = get_table<std::uint32_t>(table::evict_list);
			const auto* resident = get_table<std::uint32_t>(table::resident_bits);
			const auto* forced = get_table<std::uint32_t>(table::forced_bits);
			const auto* streamed = get_table<std::uint32_t>(table::streamed_bits);

			for (auto word = 0u; word < image_count * 4 / 32; ++word)
			{
				auto bits = ~resident[word] & forced[word] & streamed[word];
				while (bits)
				{
					unsigned long high;
					_BitScanReverse(&high, bits);
					bits &= ~(1u << high);
					list[count++] = word * 32 + (31 - high);
				}
			}

			std::sort(list, list + count, [](const std::uint32_t a, const std::uint32_t b)
			{
				return utils::hook::invoke<bool>(0x140A7E0C0, a, b);
			});
		}

		bool compare_stream_parts(const std::uint32_t a, const std::uint32_t b)
		{
			return utils::hook::invoke<bool>(0x140A839B0, nullptr, a, b);
		}

		void build_sorted_list(const int split, const std::uint64_t file)
		{
			auto* list = get_table<std::uint32_t>(table::sorted_list);
			const auto* priority = get_table<std::int32_t>(table::priority);
			const auto count = request_count();
			std::memcpy(list, get_table<std::uint32_t>(table::request_list), count * sizeof(std::uint32_t));

			if (!split)
			{
				return;
			}

			auto first_end = 0u;
			while (first_end < count && priority[list[first_end]] < 0x2000)
			{
				++first_end;
			}

			*reinterpret_cast<std::uint64_t*>(0x145A69B10) = file;
			std::sort(list, list + first_end, compare_stream_parts);

			auto second_end = first_end;
			while (second_end < request_count() && priority[list[second_end]] < 0x4000)
			{
				++second_end;
			}

			std::sort(list + first_end, list + second_end, compare_stream_parts);
		}

		void select_load_batch()
		{
			std::uint64_t file_offsets[0x200];
			std::uint32_t batch[0x200];
			std::uint16_t order[0x200];

			const auto current_file = *reinterpret_cast<std::uint64_t*>(0x1452A8000);
			const auto current_offset = *reinterpret_cast<std::uint64_t*>(0x1452A8008);
			auto exclusive = *reinterpret_cast<std::int32_t*>(0x145A44918);
			build_sorted_list(exclusive, current_file);

			const auto* list = get_table<std::uint32_t>(table::sorted_list);
			const auto* resident = get_table<std::uint32_t>(table::resident_bits);
			const auto* loading = get_table<std::uint32_t>(table::loading_bits);
			const auto* priority = get_table<std::int32_t>(table::priority);
			const auto* parts = get_table<game::GfxImageStreamPart>(table::part_records);
			auto& chosen_file_out = *reinterpret_cast<std::uint64_t*>(0x145A44908);

			auto limit = 0;
			auto first_priority = 0x80000;
			std::uint64_t chosen_file = 0;
			std::uint64_t chosen_offset = 0xFFFFFFFF;
			std::uint64_t nearest_offset = 0xFFFFFFFF;

			for (auto i = 0u; i < request_count(); ++i)
			{
				const auto index = list[i];
				if (test_bit(resident, index) || test_bit(loading, index))
				{
					continue;
				}

				const auto& part = parts[get_part_index(index)];
				const auto value = priority[index];
				if (!chosen_file)
				{
					first_priority = value;
					limit = value > 0 ? value + 0x1000 : value;
					if (exclusive)
					{
						if (value > 0x4000)
						{
							exclusive = 0;
						}
						else
						{
							limit = std::min(limit, 0x4000);
						}
					}
				}

				if (value > limit)
				{
					break;
				}

				const auto offset = part.fileOffset;
				auto take = false;
				if (part.file == current_file)
				{
					const auto distance = std::llabs(static_cast<std::int64_t>(offset - current_offset));
					const auto nearest_distance = std::llabs(static_cast<std::int64_t>(nearest_offset - current_offset));
					if (chosen_file != current_file || distance < nearest_distance)
					{
						take = true;
					}
					else
					{
						take = offset < current_offset && nearest_offset < current_offset && nearest_offset - offset < 0x200000;
					}
				}
				else
				{
					take = !chosen_file || (chosen_file == part.file && chosen_offset > offset);
				}

				if (!take || (index >= image_count && !test_bit(resident, index - image_count)))
				{
					continue;
				}

				chosen_offset = offset;
				chosen_file = part.file;
				nearest_offset = offset;
				if (exclusive)
				{
					break;
				}
			}

			if (!chosen_file)
			{
				chosen_file_out = 0;
				return;
			}

			auto set_restore_priority = false;
			auto restore_priority = 0;
			auto max_priority = 0x4000;
			if (!exclusive)
			{
				if (first_priority < 0)
				{
					max_priority = -1;
				}
				else if (first_priority == 0)
				{
					max_priority = 0;
					set_restore_priority = true;
				}
				else
				{
					restore_priority = std::max(first_priority - 0x1000, 1);
					max_priority = first_priority > 0x4000 ? first_priority + first_priority / 2 : std::max(limit, 0x4000);
					set_restore_priority = true;
				}
			}

			auto total = 0u;
			for (auto i = 0u; i < request_count(); ++i)
			{
				const auto index = list[i];
				if (test_bit(resident, index) || test_bit(loading, index))
				{
					continue;
				}

				if (priority[index] > max_priority)
				{
					break;
				}

				const auto& part = parts[get_part_index(index)];
				if (part.file != chosen_file || part.fileOffset - chosen_offset >= 0x280000)
				{
					continue;
				}

				if (index >= image_count && !test_bit(resident, index - image_count)
					&& std::find(batch, batch + total, index - image_count) == batch + total)
				{
					continue;
				}

				file_offsets[total] = part.fileOffset;
				batch[total] = index;
				order[total] = static_cast<std::uint16_t>(total);
				if (++total >= 0x200)
				{
					break;
				}
			}

			if (!total)
			{
				chosen_file_out = 0;
				return;
			}

			chosen_file_out = chosen_file;
			*reinterpret_cast<std::uint32_t*>(0x145A44940) = 0;
			if (set_restore_priority)
			{
				*reinterpret_cast<std::int32_t*>(0x145A44944) = restore_priority;
			}

			*reinterpret_cast<std::uint64_t**>(0x145A69B08) = file_offsets;
			std::uint8_t predicate{};
			utils::hook::invoke<void>(0x140A838A0, order, order + total, static_cast<std::int64_t>(total), &predicate);

			auto* load_list = get_table<std::uint32_t>(table::load_list);
			for (auto i = 0u; i < total; ++i)
			{
				load_list[i] = batch[order[i]];
			}

			*reinterpret_cast<std::uint32_t*>(0x145A44904) = total;
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			move_tables();

			std::string failures;
			for (const auto& site : sites)
			{
				try
				{
					apply_site(site);
				}
				catch (const std::exception&)
				{
					failures += utils::string::va(" %llX", site.address);
				}
			}

			for (const auto address : u16_list_accesses)
			{
				try
				{
					widen_u16_access(address);
				}
				catch (const std::exception&)
				{
					failures += utils::string::va(" %llX", address);
				}
			}

			if (!failures.empty())
			{
				throw std::runtime_error("image_pool: instructions do not match:" + failures);
			}

			utils::hook::jump(0x1403B7590, get_image_index);
			utils::hook::jump(0x1403B7570, get_image);
			utils::hook::jump(0x140A7D790, sort_request_list);
			utils::hook::jump(0x140A7E210, build_request_list);
			utils::hook::jump(0x1409E5190, update_forced_requests);
			utils::hook::jump(0x140A7E110, build_evict_list);
			utils::hook::jump(0x140A83EC0, build_sorted_list);
			utils::hook::jump(0x140A83A50, select_load_batch);
		}
	};
}

REGISTER_COMPONENT(image_pool::component)
