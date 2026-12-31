#pragma once

#include "deck.h"
#include "lockstep/gns.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace game {

enum class LobbyRole : uint8_t {
    None = 0,
    Host,
    Client,
};

struct LobbyPlayer {
    uint8_t            slot      = 0;
    lockstep::ClientId client_id = lockstep::kInvalidClientId;
    std::string        name;
    Deck               deck;
    bool               ready     = false;
    bool               is_leader = false;
};

struct MatchLaunchInfo {
    std::string              map_name;
    bool                     is_host      = true;
    std::string              host_ip      = "127.0.0.1";
    uint16_t                 match_port   = 27021;
    uint64_t                 match_seed   = 1;
    uint8_t                  local_slot   = 0;
    std::vector<LobbyPlayer> players;
};

struct LobbySession {
    LobbyRole                   role         = LobbyRole::None;
    lockstep::GnsServer         server;
    lockstep::GnsClient         client;
    std::string                 host_ip      = "127.0.0.1";
    uint16_t                    port         = 27020;
    std::string                 local_name   = "Player";
    Deck                        local_deck;
    uint8_t                     local_slot   = 0;
    bool                        local_ready  = false;
    bool                        join_sent    = false;
    bool                        dirty        = false;
    std::string                 map_name;
    std::string                 status_text;
    std::vector<LobbyPlayer>    players;

    bool                        launch_pending = false;
    MatchLaunchInfo             launch_info;

    std::vector<lockstep::GnsPacket> rx_scratch;
    std::vector<uint8_t>             tx_scratch;
};

bool lobby_host(
    LobbySession* lobby, uint16_t port,
    const std::string& player_name, const std::string& map_name,
    const Deck& deck, std::string* err_out = nullptr);

bool lobby_join(
    LobbySession* lobby, const std::string& host_ip, uint16_t port,
    const std::string& player_name, const Deck& deck,
    std::string* err_out = nullptr);

void lobby_leave(LobbySession* lobby);
void lobby_set_map(LobbySession* lobby, const std::string& map_name);
void lobby_set_deck(LobbySession* lobby, const Deck& deck);
void lobby_toggle_ready(LobbySession* lobby);
void lobby_poll(LobbySession* lobby);

bool lobby_consume_dirty(LobbySession* lobby);
bool lobby_consume_launch(LobbySession* lobby, MatchLaunchInfo* out);

} // namespace game
