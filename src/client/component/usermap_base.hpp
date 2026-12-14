#pragma once

#include "game/game.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace usermap_base
{
	struct load_mode
	{
		bool custom = false;
		bool permanent = false;
	};

	struct base_entry
	{
		std::string name;
		bool no_patch = false;
		bool resident = false;
	};

	struct asset_override
	{
		game::XAssetType type{};
		std::string name;
	};

	struct parsed_base
	{
		std::vector<base_entry> zones;
		std::vector<asset_override> overrides;
		std::vector<std::string> rejected;
	};

	struct swapped_asset
	{
		game::XAssetType type{};
		std::string name;
		void* header{};
		const game::DB_AssetEntry* entry{};
		std::string holder;
		std::vector<std::uint8_t> base_bytes;
		std::vector<std::string> strings;
		std::vector<game::StringTableCell> table_cells;
		std::vector<const char*> string_ptrs;
		std::vector<char> raw_buffer;
	};

	struct ents_patch
	{
		char* buffer{};
		std::uint32_t size{};
		std::string zone;
		std::vector<std::uint32_t> offsets;
		std::vector<char> original;
		std::vector<char> written;
	};

	struct zone_free_list
	{
		const std::uint16_t* slots;
		std::uint32_t count;
	};

	unsigned int load_flags(unsigned int zone_flags, const load_mode& mode, unsigned int custom_flag);
	void load_before(const char* zone_name, const std::function<void(const char*, const load_mode&)>& load);
}
