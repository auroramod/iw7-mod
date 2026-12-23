#include <std_include.hpp>
#include "loader/component_loader.hpp"

#include "usermap_base.hpp"
#include "fastfiles.hpp"
#include "console/console.hpp"
#include "game/game.hpp"

#include <utils/hook.hpp>
#include <utils/io.hpp>
#include <utils/string.hpp>

#include <deque>

namespace usermap_base
{
	namespace
	{
		constexpr int max_zone_slots = 0x175;
		constexpr std::uint32_t asset_table_size = 0x19C00;
		constexpr std::uintptr_t db_loading_zone_index_addr = 0x143A7A7D4;

		std::string current_usermap;
		std::vector<std::string> current_bases;
		std::vector<asset_override> current_overrides;
		bool ents_pending = false;
		bool nav_pending = false;

		std::deque<swapped_asset> swapped_assets;
		std::vector<ents_patch> patched_ents;

		utils::hook::detour register_ncs_hook;
		utils::hook::detour drop_asset_hook;
		utils::hook::detour ncs_pass_hook;
		utils::hook::detour navlist_hook;
		utils::hook::detour free_zones_hook;
		utils::hook::detour add_map_ents_hook;

		bool valid_zone_name(const std::string& name)
		{
			if (name.empty() || name.size() > 63)
			{
				return false;
			}

			for (const auto c : name)
			{
				if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
					(c >= '0' && c <= '9') || c == '_' || c == '-'))
				{
					return false;
				}
			}

			return true;
		}

		bool same_zone_name(const char* a, const char* b)
		{
			return a && b && _stricmp(a, b) == 0;
		}

		bool zone_loaded(const char* name)
		{
			for (int slot = 1; slot < max_zone_slots; ++slot)
			{
				if (game::DB_Zones_IsValidZoneIndex(slot) &&
					same_zone_name(game::DB_Zones_GetZoneNameFromIndex(slot), name))
				{
					return true;
				}
			}

			return false;
		}

		bool is_map_own_zone(const char* zone)
		{
			if (!zone || current_usermap.empty())
			{
				return false;
			}

			return same_zone_name(zone, current_usermap.data()) ||
				same_zone_name(zone, ("patch_" + current_usermap).data());
		}

		bool is_override_type(const game::XAssetType type)
		{
			return type == game::ASSET_TYPE_RAWFILE ||
				type == game::ASSET_TYPE_STRINGTABLE ||
				type == game::ASSET_TYPE_NET_CONST_STRINGS;
		}

		game::XAssetType parse_override_type(const std::string& word)
		{
			if (word == "rawfile") return game::ASSET_TYPE_RAWFILE;
			if (word == "stringtable") return game::ASSET_TYPE_STRINGTABLE;
			if (word == "netconststrings") return game::ASSET_TYPE_NET_CONST_STRINGS;
			return game::ASSET_TYPE_COUNT;
		}

		bool is_listed_override(const game::XAssetType type, const char* name)
		{
			for (const auto& item : current_overrides)
			{
				if (item.type == type && item.name == name)
				{
					return true;
				}
			}

			return false;
		}

		bool is_base_hint_list(const char* asset_name)
		{
			if (!asset_name || std::strncmp(asset_name, "ncs_hnt_", 8) != 0)
			{
				return false;
			}

			const std::string rest = asset_name + 8;
			const auto cut = rest.find('_');
			if (cut == std::string::npos || cut == 0 || cut + 1 >= rest.size())
			{
				return false;
			}

			const auto zone = rest.substr(cut + 1);
			for (const auto& base : current_bases)
			{
				if (zone == base || zone == "patch_" + base)
				{
					return true;
				}
			}

			return false;
		}

		parsed_base parse_base_file(const std::string& text)
		{
			parsed_base result{};
			std::size_t pos = 0;
			if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0)
			{
				pos = 3;
			}

			while (pos <= text.size())
			{
				auto end = text.find('\n', pos);
				if (end == std::string::npos)
				{
					end = text.size();
				}

				auto line = text.substr(pos, end - pos);
				pos = end + 1;

				while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
				{
					line.pop_back();
				}

				const auto first = line.find_first_not_of(" \t");
				if (first == std::string::npos)
				{
					continue;
				}
				line.erase(0, first);

				if (line.starts_with("//"))
				{
					continue;
				}

				if (line[0] == '!')
				{
					const auto gap = line.find(' ');
					if (gap != std::string::npos && gap + 1 < line.size())
					{
						const auto type = parse_override_type(line.substr(1, gap - 1));
						if (type != game::ASSET_TYPE_COUNT)
						{
							result.overrides.push_back({type, line.substr(gap + 1)});
						}
					}
					continue;
				}

				base_entry entry{};
				bool ok = true;
				const auto tokens = utils::string::split(line, ' ');
				for (const auto& token : tokens)
				{
					if (token.empty())
					{
						continue;
					}

					if (entry.name.empty())
					{
						entry.name = token;
					}
					else if (token == "nopatch" && !entry.no_patch)
					{
						entry.no_patch = true;
					}
					else if (token == "resident" && !entry.resident)
					{
						entry.resident = true;
					}
					else
					{
						ok = false;
						break;
					}
				}

				if (!ok || !valid_zone_name(entry.name))
				{
					result.rejected.push_back(line);
					continue;
				}

				bool merged = false;
				for (auto& existing : result.zones)
				{
					if (existing.name == entry.name)
					{
						existing.no_patch = existing.no_patch || entry.no_patch;
						existing.resident = existing.resident || entry.resident;
						merged = true;
						break;
					}
				}

				if (!merged)
				{
					result.zones.push_back(std::move(entry));
				}
			}

			return result;
		}

		bool clone_string_table(game::StringTable* table, swapped_asset& storage)
		{
			if (table->columnCount <= 0 || table->rowCount <= 0 || !table->values ||
				static_cast<std::int64_t>(table->columnCount) * table->rowCount > 1000000)
			{
				return false;
			}

			const auto count = static_cast<std::size_t>(table->columnCount) * static_cast<std::size_t>(table->rowCount);
			storage.strings.clear();
			storage.strings.reserve(count);
			storage.table_cells.assign(table->values, table->values + count);

			for (std::size_t i = 0; i < count; ++i)
			{
				const auto* src = table->values[i].string;
				if (src)
				{
					storage.strings.emplace_back(src, strnlen(src, 8192));
					storage.table_cells[i].string = storage.strings.back().c_str();
				}
				else
				{
					storage.table_cells[i].string = nullptr;
				}
			}

			table->values = storage.table_cells.data();
			return true;
		}

		bool clone_rawfile(game::RawFile* raw, swapped_asset& storage)
		{
			const auto size = raw->compressedLen > 0
				? static_cast<std::size_t>(raw->compressedLen)
				: static_cast<std::size_t>(raw->len) + 1;
			if (!raw->buffer || raw->len < 0 || size > 64u * 1024u * 1024u)
			{
				return false;
			}

			storage.raw_buffer.assign(raw->buffer, raw->buffer + size);
			raw->buffer = storage.raw_buffer.data();
			return true;
		}

		bool clone_net_const_strings(game::NetConstStrings* ncs, swapped_asset& storage)
		{
			if (ncs->entryCount == 0 || ncs->entryCount > 1000000 || !ncs->stringList)
			{
				return false;
			}

			storage.strings.clear();
			storage.strings.reserve(ncs->entryCount);
			storage.string_ptrs.resize(ncs->entryCount);

			for (unsigned int i = 0; i < ncs->entryCount; ++i)
			{
				const auto* src = ncs->stringList[i];
				if (src)
				{
					storage.strings.emplace_back(src, strnlen(src, 8192));
					storage.string_ptrs[i] = storage.strings.back().c_str();
				}
				else
				{
					storage.string_ptrs[i] = nullptr;
				}
			}

			ncs->stringList = storage.string_ptrs.data();
			return true;
		}

		bool clone_asset_payload(const game::XAssetType type, void* header, swapped_asset& storage)
		{
			if (type == game::ASSET_TYPE_STRINGTABLE)
			{
				return clone_string_table(static_cast<game::StringTable*>(header), storage);
			}

			if (type == game::ASSET_TYPE_RAWFILE)
			{
				return clone_rawfile(static_cast<game::RawFile*>(header), storage);
			}

			if (type == game::ASSET_TYPE_NET_CONST_STRINGS)
			{
				return clone_net_const_strings(static_cast<game::NetConstStrings*>(header), storage);
			}

			return false;
		}

		void restore_ents_patches()
		{
			for (const auto& item : patched_ents)
			{
				bool intact = true;
				for (std::size_t i = 0; i < item.offsets.size(); ++i)
				{
					if (item.buffer[item.offsets[i]] != item.written[i])
					{
						intact = false;
						break;
					}
				}

				if (intact)
				{
					for (std::size_t i = 0; i < item.offsets.size(); ++i)
					{
						item.buffer[item.offsets[i]] = item.original[i];
					}
				}
			}

			patched_ents.clear();
		}

		void apply_ents_shape_patch()
		{
			std::vector<std::pair<game::MapEnts*, std::string>> base_ents;
			game::MapEnts* own_ents = nullptr;

			restore_ents_patches();
			if (!ents_pending)
			{
				return;
			}

			ents_pending = false;
			if (current_usermap.empty())
			{
				return;
			}

			const auto* entries = reinterpret_cast<const game::DB_AssetEntry*>(game::s_assetManager_table.get());
			for (std::uint32_t i = 0; i < asset_table_size; ++i)
			{
				const auto& entry = entries[i];
				if (entry.m_type != game::ASSET_TYPE_MAP_ENTS || !entry.m_header.mapEnts || entry.m_zoneIndex == 0)
				{
					continue;
				}

				const auto* zone = game::DB_Zones_GetZoneNameFromIndex(entry.m_zoneIndex);
				if (!zone)
				{
					continue;
				}

				if (is_map_own_zone(zone))
				{
					own_ents = entry.m_header.mapEnts;
				}
				else
				{
					base_ents.emplace_back(entry.m_header.mapEnts, zone);
				}
			}

			if (!own_ents || !own_ents->havokEntsShapeData || own_ents->havokEntsShapeDataSize == 0)
			{
				return;
			}

			const char* src = own_ents->havokEntsShapeData;
			const auto size = own_ents->havokEntsShapeDataSize;

			for (const auto& [other, zone] : base_ents)
			{
				if (!other->havokEntsShapeData || other->havokEntsShapeData == src ||
					other->havokEntsShapeDataSize != size)
				{
					continue;
				}

				char* dst = other->havokEntsShapeData;
				ents_patch patch{dst, size, zone, {}, {}, {}};

				for (std::uint32_t i = 0; i < size; ++i)
				{
					if (dst[i] != src[i])
					{
						patch.offsets.push_back(i);
						patch.original.push_back(dst[i]);
						patch.written.push_back(src[i]);
						dst[i] = src[i];
					}
				}

				if (!patch.offsets.empty())
				{
					patched_ents.push_back(std::move(patch));
				}
			}
		}

		void drop_asset_stub(void* thrown, void* existing, const unsigned int raw_type)
		{
			const auto type = static_cast<game::XAssetType>(raw_type);
			if (thrown && existing && thrown != existing && is_override_type(type) &&
				!current_usermap.empty() && !current_overrides.empty())
			{
				const auto loading_idx = *reinterpret_cast<const int*>(db_loading_zone_index_addr);
				const auto* loading_zone = game::DB_Zones_GetZoneNameFromIndex(loading_idx);
				game::XAssetHeader header{};
				header.data = existing;
				const auto* name = game::DB_GetXAssetHeaderName(type, header);

				if (is_map_own_zone(loading_zone) && name && is_listed_override(type, name))
				{
					const auto* entry = game::DB_AssetEntryTable_FindAsset(game::s_assetManager_table, name, type);
					const auto* holder = (entry && entry->m_zoneIndex)
						? game::DB_Zones_GetZoneNameFromIndex(entry->m_zoneIndex)
						: nullptr;
					const auto size = game::DB_GetXAssetTypeSize(type);

					if (holder && !is_map_own_zone(holder) && size > 0 && size <= 256)
					{
						swapped_asset* target = nullptr;
						for (auto& item : swapped_assets)
						{
							if (item.type == type && item.name == name)
							{
								target = &item;
								break;
							}
						}

						if (!target)
						{
							swapped_asset item{};
							item.type = type;
							item.name = name;
							item.header = existing;
							item.entry = entry;
							item.holder = holder;
							item.base_bytes.assign(
								static_cast<const std::uint8_t*>(existing),
								static_cast<const std::uint8_t*>(existing) + size);
							swapped_assets.push_back(std::move(item));
							target = &swapped_assets.back();
						}

						std::memcpy(existing, thrown, size);
						const auto ok = clone_asset_payload(type, existing, *target);
						*reinterpret_cast<const char**>(existing) = *reinterpret_cast<const char* const*>(target->base_bytes.data());

						if (!ok)
						{
							std::memcpy(existing, target->base_bytes.data(), target->base_bytes.size());
						}
					}
				}
			}

			drop_asset_hook.invoke<void>(thrown, existing, raw_type);
		}

		void add_map_ents_stub(game::MapEnts* ents)
		{
			add_map_ents_hook.invoke<void>(ents);

			const auto loading_idx = *reinterpret_cast<const int*>(db_loading_zone_index_addr);
			if (!current_bases.empty() && ents->havokEntsShapeDataSize != 0 &&
				is_map_own_zone(game::DB_Zones_GetZoneNameFromIndex(loading_idx)))
			{
				utils::hook::invoke<void>(0x140571B00, ents); // select the shape list of this map
			}
		}

		void ncs_pass_stub()
		{
			ncs_pass_hook.invoke<void>();
			apply_ents_shape_patch();
		}

		void navlist_stub(const char** header)
		{
			if (header && *header && nav_pending && !current_usermap.empty())
			{
				const auto own_nav = "maps/cp/" + current_usermap + ".d3dbsp";
				if (!same_zone_name(*header, own_nav.data()) && std::strcmp(*header, "maps/default.d3dbsp") != 0)
				{
					return;
				}
			}

			navlist_hook.invoke<void>(header);
		}

		void free_zones_stub(void* table, void* mask, void* list)
		{
			const auto* free_list = static_cast<const zone_free_list*>(list);
			if ((!swapped_assets.empty() || !patched_ents.empty()) && free_list && free_list->slots)
			{
				bool should_restore = false;
				for (std::uint32_t i = 0; i < free_list->count && i < 512 && !should_restore; ++i)
				{
					const auto* zone = game::DB_Zones_GetZoneNameFromIndex(free_list->slots[i]);
					if (is_map_own_zone(zone))
					{
						should_restore = true;
						break;
					}

					for (const auto& item : swapped_assets)
					{
						if (same_zone_name(zone, item.holder.data()))
						{
							should_restore = true;
							break;
						}
					}

					for (const auto& item : patched_ents)
					{
						if (same_zone_name(zone, item.zone.data()))
						{
							should_restore = true;
							break;
						}
					}
				}

				if (should_restore)
				{
					nav_pending = false;
					restore_ents_patches();
					for (const auto& item : swapped_assets)
					{
						if (item.entry && item.entry->m_header.data == item.header &&
							item.entry->m_type == static_cast<std::uint8_t>(item.type))
						{
							std::memcpy(item.header, item.base_bytes.data(), item.base_bytes.size());
						}
					}
					swapped_assets.clear();
				}
			}

			free_zones_hook.invoke<void>(table, mask, list);
		}

		std::uint64_t register_ncs_stub(void* asset)
		{
			if (asset && !current_usermap.empty() && !current_bases.empty() && zone_loaded(current_usermap.data()))
			{
				const auto* name = *reinterpret_cast<const char* const*>(asset);
				if (is_base_hint_list(name))
				{
					return 1;
				}
			}

			return register_ncs_hook.invoke<std::uint64_t>(asset);
		}
	}

	unsigned int load_flags(const unsigned int zone_flags, const load_mode& mode, const unsigned int custom_flag)
	{
		const auto own = mode.permanent ? static_cast<unsigned int>(game::DB_ZONE_PERMANENT) : zone_flags;
		return own | (mode.custom ? custom_flag : 0u);
	}

	void load_before(const char* zone_name, const std::function<void(const char*, const load_mode&)>& load)
	{
		static std::deque<std::string> retained_names;
		std::string text;
		parsed_base parsed{};

		if (!zone_name || !valid_zone_name(zone_name))
		{
			return;
		}

		if (!utils::io::read_file(utils::string::va("usermaps/%s/%s.base", zone_name, zone_name), &text))
		{
			if (current_usermap == zone_name)
			{
				current_usermap.clear();
				current_bases.clear();
				current_overrides.clear();
			}

			ents_pending = false;
			nav_pending = false;
			return;
		}

		parsed = parse_base_file(text);
		for (const auto& bad : parsed.rejected)
		{
			console::error("Invalid base zone entry '%s' in %s.base\n", bad.data(), zone_name);
		}

		current_usermap = zone_name;
		current_bases.clear();
		current_overrides = std::move(parsed.overrides);
		ents_pending = true;
		nav_pending = true;

		for (const auto& zone : parsed.zones)
		{
			current_bases.push_back(zone.name);
		}

		for (const auto& zone : parsed.zones)
		{
			if (!fastfiles::exists(zone.name, true))
			{
				console::error("Base zone '%s' for usermap '%s' not found\n", zone.name.data(), zone_name);
				continue;
			}

			if (zone.resident && zone_loaded(zone.name.data()))
			{
				continue;
			}

			if (zone.no_patch)
			{
				const load_mode companion_mode{false, zone.resident};
				for (const auto& companion : { "techsets_" + zone.name, "cache_" + zone.name })
				{
					if (fastfiles::exists(companion, true))
					{
						retained_names.push_back(companion);
						load(retained_names.back().data(), companion_mode);
					}
				}
			}

			retained_names.push_back(zone.name);
			load(retained_names.back().data(), {zone.no_patch, zone.resident});
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			register_ncs_hook.create(0x1406D52B0, register_ncs_stub);
			drop_asset_hook.create(0x140A77D20, drop_asset_stub);
			ncs_pass_hook.create(0x1406D43C0, ncs_pass_stub);
			navlist_hook.create(0x1405EAAD0, navlist_stub);
			free_zones_hook.create(0x140A76280, free_zones_stub);
			add_map_ents_hook.create(0x140572320, add_map_ents_stub);
		}
	};
}

REGISTER_COMPONENT(usermap_base::component)
