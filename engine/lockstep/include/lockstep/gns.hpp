#pragma once

#include "lockstep/types.hpp"

#include <steam/steamnetworkingtypes.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace lockstep {

struct GnsPacket {
    ClientId sender = kInvalidClientId;
    std::vector<std::uint8_t> payload;
};

struct GnsServerConfig {
    std::uint16_t listen_port = 0;         // 0 = no UDP listen socket (loopback testing)
    std::int32_t nagle_time_us = 0;        // < 0 = GNS default, 0 = disable Nagle
    std::int32_t timeout_initial_ms = 0;   // 0 = GNS default
    std::int32_t timeout_connected_ms = 0; // 0 = GNS default
    std::int32_t allow_without_auth = -1;  // -1 = GNS default, 0..2 = GNS IP_AllowWithoutAuth
    std::span<const SteamNetworkingConfigValue_t> extra_options = {};
};

struct GnsServer {
    GnsServer() = default;
    GnsServer(const GnsServer&) = delete;
    GnsServer& operator=(const GnsServer&) = delete;
    GnsServer(GnsServer&&) = delete;
    GnsServer& operator=(GnsServer&&) = delete;

    bool initialized = false;
    std::uint32_t listen_socket = 0;
    std::uint32_t poll_group = 0;
    std::vector<ClientId> active_connections;
    std::vector<ClientId> disconnected_clients;
};

struct GnsClientConfig {
    const char* server_address = nullptr;  // nullptr for Offline or loopback socket pair
    std::uint16_t server_port = 0;
    std::int32_t nagle_time_us = 0;        // < 0 = GNS default, 0 = disable Nagle
    std::int32_t timeout_initial_ms = 0;   // 0 = GNS default
    std::int32_t timeout_connected_ms = 0; // 0 = GNS default
    std::int32_t allow_without_auth = -1;  // -1 = GNS default, 0..2 = GNS IP_AllowWithoutAuth
    std::span<const SteamNetworkingConfigValue_t> extra_options = {};
};

struct GnsClient {
    GnsClient() = default;
    GnsClient(const GnsClient&) = delete;
    GnsClient& operator=(const GnsClient&) = delete;
    GnsClient(GnsClient&&) = delete;
    GnsClient& operator=(GnsClient&&) = delete;

    bool initialized = false;
    bool connected = false;
    bool disconnected = false;
    std::uint32_t connection = 0;
};

bool gns_global_init(std::string* error_out);
void gns_global_shutdown();

bool gns_server_init(GnsServer* gns, GnsServerConfig config, std::string* error_out);
void gns_server_shutdown(GnsServer* gns);
void gns_server_poll(GnsServer* gns);
std::size_t gns_server_receive(GnsServer* gns,
                               std::vector<GnsPacket>* out_packets,
                               std::size_t max_packets);
bool gns_server_send(GnsServer* gns,
                     ClientId target,
                     std::span<const std::uint8_t> payload,
                     SendMode mode);

bool gns_client_init(GnsClient* gns, GnsClientConfig config, std::string* error_out);
void gns_client_shutdown(GnsClient* gns);
void gns_client_poll(GnsClient* gns);
std::size_t gns_client_receive(GnsClient* gns,
                               std::vector<GnsPacket>* out_packets,
                               std::size_t max_packets);
bool gns_client_send(GnsClient* gns,
                     std::span<const std::uint8_t> payload,
                     SendMode mode);

bool gns_create_loopback_pair(GnsServer* server,
                              GnsClient* client,
                              ClientId* out_server_client_id);

} // namespace lockstep
