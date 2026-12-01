#include <std_include.hpp>
#include "loader/component_loader.hpp"

#include "game/game.hpp"
#include "game/dvars.hpp"

#include "command.hpp"
#include "console/console.hpp"
#include "fastfiles.hpp"
#include "filesystem.hpp"
#include "game_module.hpp"
#include "localized_strings.hpp"
#include "party.hpp"
#include "scheduler.hpp"
#include "scripting.hpp"
#include "server_list.hpp"
#include "download.hpp"

#include "game/ui_scripting/execution.hpp"
//#include "game/scripting/execution.hpp"

#include "ui_scripting.hpp"
#include "console/console.hpp"

#include <utils/string.hpp>
#include <utils/hook.hpp>
#include <utils/io.hpp>
#include <utils/binary_resource.hpp>

#include "steam/steam.hpp"

namespace ui_scripting
{
	namespace lua_calls
	{
		int64_t is_development_build_stub([[maybe_unused]] game::hks::lua_State* luaVM)
		{
#if defined(DEBUG)
			ui_scripting::push_value(true);
#else
			ui_scripting::push_value(false);
#endif
			return 1;
		}
	}

	namespace
	{
		std::unordered_map<game::hks::cclosure*, std::function<arguments(const function_arguments& args)>> converted_functions;

		utils::hook::detour hks_start_hook;
		utils::hook::detour hks_shutdown_hook;
		utils::hook::detour hks_package_require_hook;

		utils::hook::detour hks_load_hook;

		/*
		const auto lui_common = utils::nt::load_resource(LUI_COMMON);
		const auto lui_updater = utils::nt::load_resource(LUI_UPDATER);
		const auto lua_json = utils::nt::load_resource(LUA_JSON);
		*/

		struct globals_t
		{
			std::string in_require_script;
			std::unordered_map<std::string, std::string> loaded_scripts;
			bool load_raw_script{};
			std::string raw_script_name{};
			std::string raw_script_data{};
		};

		globals_t globals{};

		// bumped on hks shutdown so callbacks and refs from a torn down lua state are skipped
		std::atomic_uint64_t lua_generation_count{};

		bool is_loaded_script(const std::string& name)
		{
			return globals.loaded_scripts.contains(name);
		}

		std::string get_root_script(const std::string& name)
		{
			const auto itr = globals.loaded_scripts.find(name);
			return itr == globals.loaded_scripts.end() ? std::string() : itr->second;
		}

		void print_error(const std::string& error)
		{
			console::error("************** LUI script execution error **************\n");
			console::error("%s\n", error.data());
			console::error("********************************************************\n");
		}

		void print_loading_script(const std::string& name)
		{
			console::info("Loading LUI script '%s'\n", name.data());
		}

		std::string get_current_script()
		{
			const auto state = *game::hks::lua_state;
			game::hks::lua_Debug info{};
			game::hks::hksi_lua_getstack(state, 1, &info);
			game::hks::hksi_lua_getinfo(state, "nSl", &info);
			return info.short_src;
		}

		int load_buffer(const std::string& name, const std::string& data)
		{
			const auto state = *game::hks::lua_state;
			const auto sharing_mode = state->m_global->m_bytecodeSharingMode;
			state->m_global->m_bytecodeSharingMode = game::hks::HKS_BYTECODE_SHARING_ON;
			const auto _0 = gsl::finally([&]()
			{
				state->m_global->m_bytecodeSharingMode = sharing_mode;
			});

			game::hks::HksCompilerSettings compiler_settings{};
			return game::hks::hksi_hksL_loadbuffer(state, &compiler_settings, data.data(), data.size(), name.data());
		}

		void load_script(const std::string& name, const std::string& data)
		{
			globals.loaded_scripts[name] = name;

			const auto lua = get_globals();
			const auto load_results = lua["loadstring"](data, name);

			if (load_results[0].is<function>())
			{
				const auto results = lua["pcall"](load_results);
				if (!results[0].as<bool>())
				{
					print_error(results[1].as<std::string>());
				}
			}
			else if (load_results[1].is<std::string>())
			{
				print_error(load_results[1].as<std::string>());
			}
		}

		std::unordered_set<std::string> load_scripts()
		{
			std::unordered_set<std::string> loaded{};
			const auto scripts = filesystem::list_files("ui_scripts/", true);

			for (const auto& script : scripts)
			{
				std::string data{};
				if (std::filesystem::is_directory(script) && utils::io::read_file(script + "/__init__.lua", &data))
				{
					print_loading_script(script);
					load_script(script + "/__init__.lua", data);
					loaded.insert(utils::string::to_lower(std::filesystem::path(script).filename().string()));
				}
			}

			return loaded;
		}

		void load_zone_scripts(const std::unordered_set<std::string>& disk_scripts)
		{
			constexpr std::string_view prefix = "ui_scripts/";
			constexpr std::string_view suffix = "/__init__.lua";

			std::vector<std::pair<std::string, std::string>> scripts;
			game::DB_EnumXAssets(game::XAssetType::ASSET_TYPE_LUA_FILE, [&](const game::XAssetHeader header)
			{
				const auto asset = header.luaFile;
				if (asset == nullptr || asset->name == nullptr || asset->buffer == nullptr || asset->len <= 0)
				{
					return;
				}

				const std::string name = asset->name;
				if (!name.starts_with(prefix) || !name.ends_with(suffix) || name.size() <= prefix.size() + suffix.size())
				{
					return;
				}

				const auto folder = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
				if (folder.find('/') != std::string::npos || disk_scripts.contains(utils::string::to_lower(folder)))
				{
					return;
				}

				scripts.emplace_back(name, std::string(asset->buffer, static_cast<std::size_t>(asset->len)));
			});

			std::sort(scripts.begin(), scripts.end());

			for (const auto& [name, data] : scripts)
			{
				print_loading_script(name);
				load_script(name, data);
			}
		}

		void setup_functions()
		{
			const auto lua = get_globals();

			lua["io"] = table();
			lua["io"]["fileexists"] = utils::io::file_exists;
			lua["io"]["directoryexists"] = utils::io::directory_exists;
			lua["io"]["listfiles"] = utils::io::list_files;
			lua["io"]["readfile"] = static_cast<std::string(*)(const std::string&)>(utils::io::read_file);
			const auto zone_exists = [](const std::string& zone)
			{
				if (fastfiles::exists(zone, false))
				{
					return true;
				}

				return utils::io::file_exists(utils::string::va("usermaps/%s/%s.ff", zone.data(), zone.data()));
			};

			lua["io"]["zoneexists"] = zone_exists;

			if (lua.get("Engine").is<table>())
			{
				lua["Engine"]["IsLevelInFileSystem"] = zone_exists;
			}

			using game = table;
			auto game_type = game();
			lua["game"] = game_type;

			/*
			game_type["addlocalizedstring"] = [](const game&, const std::string& string,
				const std::string& value)
			{
				localized_strings::override(string, value);
			};
			*/

			game_type["getplayerclantag"] = [](const game&, const int& clientIndex)
			{
				if (clientIndex < 18)
				{
					auto lobbyMember = &party::g_clientMemberInfo[clientIndex];
					auto lobbyMemberValid = &party::g_clientMemberInfoValid[clientIndex];

					if (!lobbyMember || !lobbyMemberValid)return "";

					auto lobbyMemberClanAbbrev = lobbyMember->clanTag.c_str();

					if (!lobbyMemberClanAbbrev || !*lobbyMemberClanAbbrev)
						return "";

					return (const char*)lobbyMemberClanAbbrev;
				}

				return "";
			};

			game_type["getcurrentgamelanguage"] = [](const game&)
			{
				return steam::SteamApps()->GetCurrentGameLanguage();
			};

			game_type["isdefaultmaterial"] = [](const game&, const std::string& material)
			{
				return static_cast<bool>(::game::DB_IsXAssetDefault(::game::ASSET_TYPE_MATERIAL,
					material.data()));
			};

			auto scheduler = table();
			lua["scheduler"] = scheduler;

			scheduler["once"] = [](const function_argument& arg0, const variadic_args& va)
			{
				int delay = va.size() >= 1 ? va[0].as<int>() : 0;
				const auto generation = lua_generation();

				scheduler::once([arg0, generation]()
				{
					if (generation != lua_generation())
					{
						return;
					}

					auto func = arg0.as<function>();
					func();
				}, scheduler::lui, std::chrono::milliseconds(delay));
			};

			auto server_list_table = table();
			lua["serverlist"] = server_list_table;

			server_list_table["getplayercount"] = server_list::get_player_count;
			server_list_table["getservercount"] = server_list::get_server_count;

			auto download_table = table();
			lua["download"] = download_table;

			download_table["abort"] = download::stop_download;

			//download_table["userdownloadresponse"] = party::user_download_response;
			//download_table["getwwwurl"] = []
			//{
			//	const auto state = party::get_server_connection_state();
			//	return state.base_url;
			//};
		}

		void enable_globals()
		{
			const auto lua = get_globals();
			const std::string code =
				"local g = getmetatable(_G)\n"
				"if not g then\n"
				"g = {}\n"
				"setmetatable(_G, g)\n"
				"end\n"
				"g.__newindex = nil\n";

			lua["loadstring"](code)[0]();
		}

		void start()
		{
			globals = {};
			const auto lua = get_globals();
			enable_globals(); // EnableGlobals() isn't a thing?

			setup_functions();

			lua["print"] = [](const variadic_args& va)
			{
				std::string buffer{};
				const auto to_string = get_globals()["tostring"];

				for (auto i = 0; i < va.size(); i++)
				{
					const auto& arg = va[i];
					const auto str = to_string(arg)[0].as<std::string>();
					buffer.append(str);

					if (i < va.size() - 1)
					{
						buffer.append("\t");
					}
				}

				console::info("%s\n", buffer.data());
			};

			lua["table"]["unpack"] = lua["unpack"];
			lua["luiglobals"] = lua;

			/*
			load_script("lui_common", lui_common);
			load_script("lui_updater", lui_updater);
			load_script("lua_json", lua_json);
			*/

			load_zone_scripts(load_scripts());
		}

		void try_start()
		{
			try
			{
				start();
			}
			catch (const std::exception& e)
			{
				console::error("Failed to load LUI scripts: %s\n", e.what());
			}
		}

		int hks_start_stub()
		{
			auto result = hks_start_hook.invoke<int>();
			if (result)
			{
				try_start();
			}
			return result;
		}

		void hks_shutdown_stub()
		{
			converted_functions.clear();
			globals = {};
			lua_generation_count++;
			return hks_shutdown_hook.invoke<void>();
		}

		void* hks_package_require_stub(game::hks::lua_State* state)
		{
			const auto script = get_current_script();
			const auto root = get_root_script(script);
			globals.in_require_script = root;
			return hks_package_require_hook.invoke<void*>(state);
		}

		game::XAssetHeader db_find_x_asset_header_stub(game::XAssetType type, const char* name, int allow_create_default)
		{
			game::XAssetHeader header{.luaFile = nullptr};

			if (!is_loaded_script(globals.in_require_script))
			{
				return game::DB_FindXAssetHeader(type, name, allow_create_default);
			}

			const auto folder = globals.in_require_script.substr(0, globals.in_require_script.find_last_of("/\\"));
			std::string name_ = name;
			std::string name_noprefix = std::string(name_.begin() + 3, name_.end());

			const std::string target_script = folder + "/" + name_noprefix;

			if (utils::io::file_exists(target_script))
			{
				globals.load_raw_script = true;
				globals.raw_script_name = target_script;
				globals.raw_script_data = utils::io::read_file(target_script);
				header.luaFile = reinterpret_cast<game::LuaFile*>(1);
			}
			else if (const auto zone_script = game::DB_FindXAssetHeader(type, target_script.data(), 0).luaFile;
				zone_script && zone_script->buffer && zone_script->len > 0)
			{
				globals.load_raw_script = true;
				globals.raw_script_name = target_script;
				globals.raw_script_data.assign(zone_script->buffer, static_cast<std::size_t>(zone_script->len));
				header.luaFile = reinterpret_cast<game::LuaFile*>(1);
			}
			else if (name_.starts_with("ui/"))
			{
				return game::DB_FindXAssetHeader(type, name, allow_create_default);
			}

			return header;
		}

		int hks_load_stub(game::hks::lua_State* state, void* compiler_options, 
			void* reader, void* reader_data, const char* chunk_name)
		{
			if (globals.load_raw_script)
			{
				globals.load_raw_script = false;
				globals.loaded_scripts[globals.raw_script_name] = globals.in_require_script;
				return load_buffer(globals.raw_script_name, globals.raw_script_data);
			}

			return hks_load_hook.invoke<int>(state, compiler_options, reader,
				reader_data, chunk_name);
		}

		std::string current_error;
		int main_handler(game::hks::lua_State* state)
		{
			bool error = false;

			try
			{
				const auto value = state->m_apistack.base[-1];
				if (value.t != game::hks::TCFUNCTION)
				{
					return 0;
				}

				const auto closure = value.v.cClosure;
				if (!converted_functions.contains(closure))
				{
					return 0;
				}

				const auto& function = converted_functions[closure];

				const auto args = get_return_values();
				const auto results = function(args);

				for (const auto& result : results)
				{
					push_value(result);
				}

				return static_cast<int>(results.size());
			}
			catch (const std::exception& e)
			{
				current_error = e.what();
				error = true;
			}

			if (error)
			{
				game::hks::hksi_luaL_error(state, current_error.data());
			}

			return 0;
		}

		utils::hook::detour hksi_luaL_error_hook;
		void hksi_luaL_error_stub(game::hks::lua_State* state, const char* fmt, ...)
		{
			va_list va;
			va_start(va, fmt);
			char buffer[0x800];

			vsprintf_s(buffer, fmt, va);
			va_end(va);

			console::error("%s (R:0x%llX)\n", buffer, (uint64_t)_ReturnAddress());

			hksi_luaL_error_hook.invoke<void>(state, "%s", buffer);
		}

		int removed_function_stub(game::hks::lua_State*)
		{
			return 0;
		}
	}

	table get_globals()
	{
		const auto state = *game::hks::lua_state;
		return state->globals.v.table;
	}

	template <typename F>
	game::hks::cclosure* convert_function(F f)
	{
		const auto state = *game::hks::lua_state;
		const auto closure = game::hks::cclosure_Create(state, main_handler, 0, 0, 0);
		converted_functions[closure] = wrap_function(f);
		return closure;
	}

	bool lui_running()
	{
		return *game::hks::lua_state != nullptr;
	}

	std::uint64_t lua_generation()
	{
		return lua_generation_count;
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

			utils::hook::call(0x1405FC2F7, db_find_x_asset_header_stub);
			utils::hook::call(0x1405FC0AB, db_find_x_asset_header_stub);

			hks_load_hook.create(0x1411E0B00, hks_load_stub);

			hks_package_require_hook.create(0x1411C7F00, hks_package_require_stub);
			hks_start_hook.create(0x1406023A0, hks_start_stub);
			hks_shutdown_hook.create(0x1406124B0, hks_shutdown_stub);
			hksi_luaL_error_hook.create(game::hks::hksi_luaL_error.get(), hksi_luaL_error_stub);

			// replace LUA engine calls
			utils::hook::set(0x1414B4D98, lua_calls::is_development_build_stub); // IsDevelopmentBuild

			game::Dvar_RegisterBool("ui_showList", false, game::DVAR_FLAG_SAVED, "Show the current menus on the UI stack");

			scheduler::once([]()
			{
				game::Dvar_RegisterString("ui_cp_scoreboard", "", game::DVAR_FLAG_NONE, "Zombies stats of every player");
			}, scheduler::pipeline::main);

			utils::hook::jump(0x1411C8DB0, removed_function_stub);
			utils::hook::jump(0x1411C9330, removed_function_stub);
			utils::hook::jump(0x1411C9650, removed_function_stub);
			utils::hook::jump(0x1411CA510, removed_function_stub);
			utils::hook::nop(0x1411C8ACA, 5);
		}
	};
}

REGISTER_COMPONENT(ui_scripting::component)
