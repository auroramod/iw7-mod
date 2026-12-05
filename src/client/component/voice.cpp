#include <std_include.hpp>
#include "loader/component_loader.hpp"

#include "game/game.hpp"

#include "network.hpp"
#include "scheduler.hpp"

#include <utils/hook.hpp>

namespace voice
{
	namespace
	{
		constexpr auto max_clients = 18;
		constexpr auto max_frames = 10;
		constexpr auto max_frame_size = 254;
		constexpr auto max_packet_size = 1200;
		constexpr auto max_bytes_per_second = 4096u;
		constexpr auto max_packets_per_second = 100;

		constexpr auto cs_player_info = 0xF1A;

		utils::hook::detour cl_voice_flush_hook;

		game::dvar_t* sv_voice = nullptr;

		struct address_reference
		{
			void* vftable;
			volatile long ref_count;
		};

		address_reference relay_address{ nullptr, 1 };

		struct talker_usage
		{
			std::uint32_t time;
			size_t bytes;
			int packets;
		};

		talker_usage talker_usages[max_clients]{};

		std::uint64_t registered_talkers[max_clients]{};

		bool read_frames(std::string_view data, std::vector<std::string_view>& frames)
		{
			if (data.empty())
			{
				return false;
			}

			const auto count = static_cast<std::uint8_t>(data[0]);
			data.remove_prefix(1);

			if (count < 1 || count > max_frames)
			{
				return false;
			}

			for (auto i = 0; i < count; i++)
			{
				if (data.empty())
				{
					return false;
				}

				const auto size = static_cast<std::uint8_t>(data[0]);
				if (size < 1 || size > max_frame_size || size >= data.size())
				{
					return false;
				}

				frames.emplace_back(data.substr(1, size));
				data.remove_prefix(1 + size);
			}

			return data.empty();
		}

		void write_frames(std::string& data, const std::vector<std::string_view>& frames)
		{
			data.push_back(static_cast<char>(frames.size()));
			for (const auto& frame : frames)
			{
				data.push_back(static_cast<char>(frame.size()));
				data.append(frame);
			}
		}

		const game::netadr_s* get_server_address()
		{
			const auto* connection = *game::cl_con_data;
			return connection && connection->address.type == game::NA_IP ? &connection->address : nullptr;
		}

		bool is_server_relaying()
		{
			return sv_voice->current.enabled && game::SV_Loaded() && !game::Com_FrontEndScene_IsActive();
		}

		bool is_client_relaying()
		{
			if (game::environment::is_dedi() || game::clientUIActives[0].connectionState != game::CA_ACTIVE
				|| game::Com_FrontEndScene_IsActive())
			{
				return false;
			}

			if (game::Com_IsAnyLocalServerRunning())
			{
				return is_server_relaying();
			}

			return get_server_address() != nullptr;
		}

		int get_local_talker(game::SessionData* session)
		{
			return game::Voice_GetLocalTalker(game::CL_ControllerIndexFromClientNum(0), session);
		}

		void play_frames(const int talker, const std::vector<std::string_view>& frames)
		{
			auto* session = game::g_serverSession.get();
			if (talker == get_local_talker(session) || !game::Session_IsUserRegistered(session, talker)
				|| game::CL_IsPlayerMuted(session, talker) || !game::Dvar_FindVar("cl_voice")->current.enabled)
			{
				return;
			}

			for (const auto& frame : frames)
			{
				game::Voice_IncomingVoiceData(session, talker, frame.data(), static_cast<int>(frame.size()), 0);
			}
		}

		const game::client_t* get_active_client(const int client_num)
		{
			if (client_num >= std::min(static_cast<int>(*game::svs_numclients), max_clients))
			{
				return nullptr;
			}

			const auto* client = game::svs_clients[client_num];
			return client && client->header.state == game::CS_ACTIVE ? client : nullptr;
		}

		int find_client(const game::netadr_s& address)
		{
			for (auto i = 0; i < max_clients; i++)
			{
				const auto* client = get_active_client(i);
				if (client && client->remoteAddress == address)
				{
					return i;
				}
			}

			return -1;
		}

		bool use_bandwidth(const int talker, const size_t size)
		{
			auto& usage = talker_usages[talker];
			const auto now = static_cast<std::uint32_t>(game::Sys_Milliseconds());

			if (now - usage.time >= 1000)
			{
				usage = { now, 0, 0 };
			}

			usage.bytes += size;
			usage.packets++;
			return usage.bytes <= max_bytes_per_second && usage.packets <= max_packets_per_second;
		}

		void relay_frames(const int talker, const std::uint32_t recipients, const std::vector<std::string_view>& frames)
		{
			std::string data;
			data.push_back(static_cast<char>(talker));
			write_frames(data, frames);

			for (auto i = 0; i < max_clients; i++)
			{
				const auto* client = get_active_client(i);
				if (!client || i == talker || !(recipients & (1u << i)))
				{
					continue;
				}

				if (client->remoteAddress.type == game::NA_LOOPBACK)
				{
					play_frames(talker, frames);
				}
				else if (client->remoteAddress.type == game::NA_IP)
				{
					network::send(client->remoteAddress, "voiceData", data);
				}
			}
		}

		void receive_from_client(const game::netadr_s& address, const std::string_view& data)
		{
			if (!is_server_relaying() || data.size() < sizeof(std::uint32_t))
			{
				return;
			}

			const auto talker = find_client(address);
			if (talker < 0 || !use_bandwidth(talker, data.size()))
			{
				return;
			}

			std::uint32_t recipients{};
			std::memcpy(&recipients, data.data(), sizeof(recipients));

			std::vector<std::string_view> frames{};
			if (read_frames(data.substr(sizeof(recipients)), frames))
			{
				relay_frames(talker, recipients, frames);
			}
		}

		void receive_from_server(const game::netadr_s& address, const std::string_view& data)
		{
			const auto* server = get_server_address();
			if (!is_client_relaying() || !server || *server != address || data.empty())
			{
				return;
			}

			const auto talker = static_cast<std::uint8_t>(data[0]);
			std::vector<std::string_view> frames{};
			if (talker < max_clients && read_frames(data.substr(1), frames))
			{
				play_frames(talker, frames);
			}
		}

		void send_frames(const std::uint32_t recipients, const std::vector<std::string_view>& frames)
		{
			if (!game::Com_IsAnyLocalServerRunning())
			{
				std::string data;
				data.append(reinterpret_cast<const char*>(&recipients), sizeof(recipients));
				write_frames(data, frames);
				network::send(*get_server_address(), "voice", data);
				return;
			}

			for (auto i = 0; i < max_clients; i++)
			{
				const auto* client = get_active_client(i);
				if (client && client->remoteAddress.type == game::NA_LOOPBACK)
				{
					relay_frames(i, recipients, frames);
					return;
				}
			}
		}

		std::uint32_t get_recipients(game::SessionData* session, const int local_client_num, const int talker)
		{
			std::uint32_t recipients{};
			for (auto i = 0; i < max_clients; i++)
			{
				if (i != talker && game::Voice_ShareChannel(talker, i) && game::CL_ShouldSendVoiceTo(session, local_client_num, i))
				{
					recipients |= 1u << i;
				}
			}

			return recipients;
		}

		void cl_voice_flush_stub(const int local_client_num)
		{
			if (!is_client_relaying())
			{
				cl_voice_flush_hook.invoke<void>(local_client_num);
				return;
			}

			auto* session = game::g_serverSession.get();
			const auto talker = get_local_talker(session);
			if (talker < 0)
			{
				return;
			}

			const auto loopback = game::Dvar_FindVar("winvoice_loopback")->current.enabled;
			const auto count = std::min(*game::cl_voicePacketCount, max_frames);

			std::vector<std::string_view> frames{};
			for (auto i = 0; i < count; i++)
			{
				const auto& packet = game::cl_voicePackets[i];
				if (packet.dataSize < 1 || packet.dataSize > max_frame_size)
				{
					continue;
				}

				frames.emplace_back(packet.data, packet.dataSize);

				if (loopback)
				{
					game::Voice_IncomingVoiceData(session, talker, packet.data, packet.dataSize, local_client_num);
				}
			}

			const auto recipients = get_recipients(session, local_client_num, talker);
			if (!recipients || frames.empty())
			{
				return;
			}

			auto size = sizeof(recipients) + 1;
			std::vector<std::string_view> packet{};
			for (const auto& frame : frames)
			{
				if (size + 1 + frame.size() > max_packet_size)
				{
					send_frames(recipients, packet);
					packet.clear();
					size = sizeof(recipients) + 1;
				}

				packet.emplace_back(frame);
				size += 1 + frame.size();
			}

			send_frames(recipients, packet);
		}

		void** get_address_reference_stub(void** reference, const int handle)
		{
			if (!is_client_relaying())
			{
				return utils::hook::invoke<void**>(0x140D92790, reference, handle);
			}

			_InterlockedIncrement(&relay_address.ref_count);
			*reference = &relay_address;
			return reference;
		}

		void cl_voice_receive_stub(const int local_client_num, game::msg_t* msg)
		{
			if (!is_client_relaying())
			{
				utils::hook::invoke<void>(0x14037CFF0, local_client_num, msg);
			}
		}

		void cl_voice_check_connectivity_stub(game::SessionData* session, const int controller_index, const int local_client_num)
		{
			if (!is_client_relaying())
			{
				utils::hook::invoke<void>(0x14037C640, session, controller_index, local_client_num);
			}
		}

		std::uint64_t get_player_xuid(const int client_num)
		{
			const std::string info = game::CL_GetConfigString(cs_player_info + client_num);

			std::uint64_t xuid{};
			if (info.empty() || !game::StringToXUID(info.substr(0, info.find(' ')).data(), &xuid))
			{
				return 0;
			}

			return xuid;
		}

		const game::netadr_s* get_player_address(const int client_num)
		{
			if (!game::Com_IsAnyLocalServerRunning())
			{
				return get_server_address();
			}

			const auto* client = get_active_client(client_num);
			return client ? &client->remoteAddress : nullptr;
		}

		void unregister_talker(game::SessionData* session, const int talker)
		{
			const auto& user = session->dyn.users[talker];
			if (registered_talkers[talker] && user.registered && user.xuid == registered_talkers[talker])
			{
				game::Session_UnregisterRemotePlayer(session, talker);
			}

			registered_talkers[talker] = 0;
		}

		void update_talkers()
		{
			auto* session = game::g_serverSession.get();
			const auto local_talker = get_local_talker(session);

			if (!is_client_relaying() || local_talker < 0)
			{
				if (game::clientUIActives[0].connectionState < game::CA_CONNECTED || game::Com_FrontEndScene_IsActive())
				{
					for (auto i = 0; i < max_clients; i++)
					{
						unregister_talker(session, i);
					}
				}

				return;
			}

			const auto local_xuid = session->dyn.users[local_talker].xuid;

			for (auto i = 0; i < max_clients; i++)
			{
				auto xuid = get_player_xuid(i);
				if (xuid == local_xuid)
				{
					xuid = 0;
				}

				if (registered_talkers[i] != xuid)
				{
					unregister_talker(session, i);
				}

				const auto& user = session->dyn.users[i];
				const auto* address = get_player_address(i);
				if (!xuid || user.registered || !address)
				{
					continue;
				}

				char xnaddr[0x25]{};
				game::Session_RegisterRemotePlayer(game::CL_ControllerIndexFromClientNum(0), session, xuid, false, i, 0, xnaddr, address);

				if (user.registered && user.xuid == xuid)
				{
					registered_talkers[i] = xuid;
				}
			}
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			sv_voice = game::Dvar_RegisterBool("sv_voice", true, game::DVAR_FLAG_NONE, "Relay voice chat between players");
			network::on("voice", receive_from_client);

			if (game::environment::is_dedi())
			{
				return;
			}

			network::on("voiceData", receive_from_server);

			cl_voice_flush_hook.create(0x14037D5C0, cl_voice_flush_stub);
			utils::hook::call(0x14099E349, get_address_reference_stub);
			utils::hook::call(0x1409B0714, cl_voice_receive_stub);
			utils::hook::call(0x14037CD9F, cl_voice_check_connectivity_stub);

			scheduler::loop(update_talkers, scheduler::pipeline::main, 250ms);
		}
	};
}

REGISTER_COMPONENT(voice::component)
