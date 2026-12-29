#include "lockstep/gns.hpp"

#include <steam/isteamnetworkingutils.h>
#include <steam/steamnetworkingsockets.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace lockstep {
namespace {

std::mutex g_gns_mutex;
int g_gns_ref_count = 0;

void track_server_connection(GnsServer* srv, ClientId cid) {
    if (std::find(srv->active_connections.begin(), srv->active_connections.end(), cid) ==
        srv->active_connections.end()) {
        srv->active_connections.push_back(cid);
    }
}

void untrack_server_connection(GnsServer* srv, ClientId cid) {
    auto it = std::remove(srv->active_connections.begin(), srv->active_connections.end(), cid);
    srv->active_connections.erase(it, srv->active_connections.end());
}

template <typename Fn>
void* fn_to_void_ptr(Fn fn) noexcept {
    static_assert(sizeof(void*) == sizeof(Fn), "Function pointer must match void* size");
    void* out = nullptr;
    std::memcpy(&out, &fn, sizeof(out));
    return out;
}

void append_common_options(std::vector<SteamNetworkingConfigValue_t>* opts,
                           std::int32_t nagle_time_us,
                           std::int32_t timeout_initial_ms,
                           std::int32_t timeout_connected_ms,
                           std::int32_t allow_without_auth,
                           std::span<const SteamNetworkingConfigValue_t> extra) {
    if (nagle_time_us >= 0) {
        SteamNetworkingConfigValue_t opt{};
        opt.SetInt32(k_ESteamNetworkingConfig_NagleTime, nagle_time_us);
        opts->push_back(opt);
    }
    if (timeout_initial_ms > 0) {
        SteamNetworkingConfigValue_t opt{};
        opt.SetInt32(k_ESteamNetworkingConfig_TimeoutInitial, timeout_initial_ms);
        opts->push_back(opt);
    }
    if (timeout_connected_ms > 0) {
        SteamNetworkingConfigValue_t opt{};
        opt.SetInt32(k_ESteamNetworkingConfig_TimeoutConnected, timeout_connected_ms);
        opts->push_back(opt);
    }
    if (allow_without_auth >= 0) {
        SteamNetworkingConfigValue_t opt{};
        opt.SetInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, allow_without_auth);
        opts->push_back(opt);
    }
    for (const SteamNetworkingConfigValue_t& opt : extra) {
        opts->push_back(opt);
    }
}

void on_server_status_changed(SteamNetConnectionStatusChangedCallback_t* info) {
    if (!info || info->m_info.m_nUserData == 0 || info->m_info.m_nUserData == -1) {
        return;
    }
    auto* srv = reinterpret_cast<GnsServer*>(static_cast<std::intptr_t>(info->m_info.m_nUserData));
    auto* sockets = SteamNetworkingSockets();
    if (!srv || !srv->initialized || !sockets) {
        return;
    }

    switch (info->m_info.m_eState) {
    case k_ESteamNetworkingConnectionState_Connecting:
        if (sockets->AcceptConnection(info->m_hConn) == k_EResultOK) {
            if (srv->poll_group != 0) {
                sockets->SetConnectionPollGroup(info->m_hConn, srv->poll_group);
            }
            track_server_connection(srv, static_cast<ClientId>(info->m_hConn));
        } else {
            sockets->SetConnectionUserData(info->m_hConn, 0);
            sockets->CloseConnection(info->m_hConn, 0, nullptr, false);
        }
        break;
    case k_ESteamNetworkingConnectionState_ClosedByPeer:
    case k_ESteamNetworkingConnectionState_ProblemDetectedLocally: {
        const auto cid = static_cast<ClientId>(info->m_hConn);
        untrack_server_connection(srv, cid);
        srv->disconnected_clients.push_back(cid);
        sockets->SetConnectionUserData(info->m_hConn, 0);
        sockets->CloseConnection(info->m_hConn, 0, nullptr, false);
        break;
    }
    default:
        break;
    }
}

void on_client_status_changed(SteamNetConnectionStatusChangedCallback_t* info) {
    if (!info || info->m_info.m_nUserData == 0 || info->m_info.m_nUserData == -1) {
        return;
    }
    auto* cli = reinterpret_cast<GnsClient*>(static_cast<std::intptr_t>(info->m_info.m_nUserData));
    auto* sockets = SteamNetworkingSockets();
    if (!cli || !cli->initialized || !sockets) {
        return;
    }

    switch (info->m_info.m_eState) {
    case k_ESteamNetworkingConnectionState_Connected:
        cli->connected = true;
        break;
    case k_ESteamNetworkingConnectionState_ClosedByPeer:
    case k_ESteamNetworkingConnectionState_ProblemDetectedLocally:
        cli->connected = false;
        cli->disconnected = true;
        sockets->SetConnectionUserData(info->m_hConn, 0);
        sockets->CloseConnection(info->m_hConn, 0, nullptr, false);
        if (cli->connection == info->m_hConn) {
            cli->connection = k_HSteamNetConnection_Invalid;
        }
        break;
    default:
        break;
    }
}

} // namespace

bool gns_global_init(std::string* error_out) {
    std::scoped_lock lock(g_gns_mutex);
    if (g_gns_ref_count == 0) {
        SteamDatagramErrMsg err_msg{};
        if (!GameNetworkingSockets_Init(nullptr, err_msg)) {
            if (error_out) {
                *error_out = err_msg;
            }
            return false;
        }
    }
    ++g_gns_ref_count;
    return true;
}

void gns_global_shutdown() {
    std::scoped_lock lock(g_gns_mutex);
    if (g_gns_ref_count <= 0) {
        return;
    }
    --g_gns_ref_count;
    if (g_gns_ref_count == 0) {
        GameNetworkingSockets_Kill();
    }
}

bool gns_server_init(GnsServer* gns, GnsServerConfig config, std::string* error_out) {
    if (!gns) {
        return false;
    }
    if (gns->initialized) {
        return true;
    }
    if (!gns_global_init(error_out)) {
        return false;
    }

    auto* sockets = SteamNetworkingSockets();
    if (!sockets) {
        gns_global_shutdown();
        if (error_out) {
            *error_out = "SteamNetworkingSockets() returned null after init";
        }
        return false;
    }

    gns->active_connections.clear();
    gns->disconnected_clients.clear();
    gns->poll_group = sockets->CreatePollGroup();
    if (config.listen_port != 0) {
        SteamNetworkingIPAddr bind_addr{};
        bind_addr.Clear();
        bind_addr.m_port = config.listen_port;

        std::vector<SteamNetworkingConfigValue_t> opts;
        opts.reserve(6 + config.extra_options.size());

        SteamNetworkingConfigValue_t cb{};
        cb.SetPtr(k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged,
                  fn_to_void_ptr(&on_server_status_changed));
        opts.push_back(cb);

        SteamNetworkingConfigValue_t ud{};
        ud.SetInt64(k_ESteamNetworkingConfig_ConnectionUserData,
                    static_cast<int64>(reinterpret_cast<std::intptr_t>(gns)));
        opts.push_back(ud);

        append_common_options(&opts,
                              config.nagle_time_us,
                              config.timeout_initial_ms,
                              config.timeout_connected_ms,
                              config.allow_without_auth,
                              config.extra_options);

        gns->listen_socket = sockets->CreateListenSocketIP(
            bind_addr, static_cast<int>(opts.size()), opts.data());
        if (gns->listen_socket == k_HSteamListenSocket_Invalid) {
            if (gns->poll_group != 0) {
                sockets->DestroyPollGroup(gns->poll_group);
                gns->poll_group = 0;
            }
            gns_global_shutdown();
            if (error_out) {
                *error_out = "CreateListenSocketIP failed";
            }
            return false;
        }
    }

    gns->initialized = true;
    return true;
}

void gns_server_shutdown(GnsServer* gns) {
    if (!gns || !gns->initialized) {
        return;
    }

    if (auto* sockets = SteamNetworkingSockets()) {
        for (ClientId cid : gns->active_connections) {
            const auto conn = static_cast<HSteamNetConnection>(cid);
            sockets->SetConnectionUserData(conn, 0);
            sockets->CloseConnection(conn, 0, nullptr, false);
        }
        if (gns->listen_socket != 0) {
            sockets->CloseListenSocket(gns->listen_socket);
        }
        if (gns->poll_group != 0) {
            sockets->DestroyPollGroup(gns->poll_group);
        }
    }

    gns->listen_socket = 0;
    gns->poll_group = 0;
    gns->active_connections.clear();
    gns->disconnected_clients.clear();
    gns->initialized = false;
    gns_global_shutdown();
}

void gns_server_poll(GnsServer* gns) {
    if (!gns || !gns->initialized) {
        return;
    }
    if (auto* sockets = SteamNetworkingSockets()) {
        sockets->RunCallbacks();
    }
}

std::size_t gns_server_receive(GnsServer* gns,
                               std::vector<GnsPacket>* out_packets,
                               std::size_t max_packets) {
    if (!gns || !gns->initialized || !out_packets || max_packets == 0 || gns->poll_group == 0) {
        return 0;
    }

    auto* sockets = SteamNetworkingSockets();
    if (!sockets) {
        return 0;
    }

    std::vector<ISteamNetworkingMessage*> msgs(max_packets);
    const int count = sockets->ReceiveMessagesOnPollGroup(
        gns->poll_group, msgs.data(), static_cast<int>(max_packets));
    if (count <= 0) {
        return 0;
    }

    for (int i = 0; i < count; ++i) {
        ISteamNetworkingMessage* msg = msgs[static_cast<std::size_t>(i)];
        GnsPacket pkt{};
        pkt.sender = static_cast<ClientId>(msg->m_conn);
        const auto* begin = static_cast<const std::uint8_t*>(msg->m_pData);
        pkt.payload.assign(begin, begin + msg->m_cbSize);
        out_packets->push_back(std::move(pkt));
        msg->Release();
    }
    return static_cast<std::size_t>(count);
}

bool gns_server_send(GnsServer* gns,
                     ClientId target,
                     std::span<const std::uint8_t> payload,
                     SendMode mode) {
    if (!gns || !gns->initialized || target == kInvalidClientId || payload.empty()) {
        return false;
    }
    auto* sockets = SteamNetworkingSockets();
    if (!sockets) {
        return false;
    }

    const int flags = (mode == SendMode::Reliable)
        ? k_nSteamNetworkingSend_ReliableNoNagle
        : k_nSteamNetworkingSend_UnreliableNoDelay;
    const EResult res = sockets->SendMessageToConnection(
        static_cast<HSteamNetConnection>(target),
        payload.data(),
        static_cast<uint32>(payload.size()),
        flags,
        nullptr);
    return res == k_EResultOK;
}

bool gns_client_init(GnsClient* gns, GnsClientConfig config, std::string* error_out) {
    if (!gns) {
        return false;
    }
    if (gns->initialized) {
        return true;
    }
    if (!gns_global_init(error_out)) {
        return false;
    }

    auto* sockets = SteamNetworkingSockets();
    if (!sockets) {
        gns_global_shutdown();
        if (error_out) {
            *error_out = "SteamNetworkingSockets() returned null after init";
        }
        return false;
    }

    gns->connection = k_HSteamNetConnection_Invalid;
    gns->connected = false;
    gns->disconnected = false;

    if (config.server_address && config.server_port != 0) {
        SteamNetworkingIPAddr addr{};
        addr.Clear();
        if (!addr.ParseString(config.server_address)) {
            gns_global_shutdown();
            if (error_out) {
                *error_out = "Invalid server_address";
            }
            return false;
        }
        addr.m_port = config.server_port;

        std::vector<SteamNetworkingConfigValue_t> opts;
        opts.reserve(6 + config.extra_options.size());

        SteamNetworkingConfigValue_t cb{};
        cb.SetPtr(k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged,
                  fn_to_void_ptr(&on_client_status_changed));
        opts.push_back(cb);

        SteamNetworkingConfigValue_t ud{};
        ud.SetInt64(k_ESteamNetworkingConfig_ConnectionUserData,
                    static_cast<int64>(reinterpret_cast<std::intptr_t>(gns)));
        opts.push_back(ud);

        append_common_options(&opts,
                              config.nagle_time_us,
                              config.timeout_initial_ms,
                              config.timeout_connected_ms,
                              config.allow_without_auth,
                              config.extra_options);

        gns->connection = sockets->ConnectByIPAddress(
            addr, static_cast<int>(opts.size()), opts.data());
        if (gns->connection == k_HSteamNetConnection_Invalid) {
            gns_global_shutdown();
            if (error_out) {
                *error_out = "ConnectByIPAddress failed";
            }
            return false;
        }
    }

    gns->initialized = true;
    return true;
}

void gns_client_shutdown(GnsClient* gns) {
    if (!gns || !gns->initialized) {
        return;
    }
    if (auto* sockets = SteamNetworkingSockets()) {
        if (gns->connection != k_HSteamNetConnection_Invalid) {
            sockets->SetConnectionUserData(gns->connection, 0);
            sockets->CloseConnection(gns->connection, 0, nullptr, false);
        }
    }
    gns->connection = k_HSteamNetConnection_Invalid;
    gns->connected = false;
    gns->disconnected = false;
    gns->initialized = false;
    gns_global_shutdown();
}

void gns_client_poll(GnsClient* gns) {
    if (!gns || !gns->initialized) {
        return;
    }
    if (auto* sockets = SteamNetworkingSockets()) {
        sockets->RunCallbacks();
    }
}

std::size_t gns_client_receive(GnsClient* gns,
                               std::vector<GnsPacket>* out_packets,
                               std::size_t max_packets) {
    if (!gns || !gns->initialized || !out_packets || max_packets == 0 ||
        gns->connection == k_HSteamNetConnection_Invalid) {
        return 0;
    }

    auto* sockets = SteamNetworkingSockets();
    if (!sockets) {
        return 0;
    }

    std::vector<ISteamNetworkingMessage*> msgs(max_packets);
    const int count = sockets->ReceiveMessagesOnConnection(
        gns->connection, msgs.data(), static_cast<int>(max_packets));
    if (count <= 0) {
        return 0;
    }

    for (int i = 0; i < count; ++i) {
        ISteamNetworkingMessage* msg = msgs[static_cast<std::size_t>(i)];
        GnsPacket pkt{};
        pkt.sender = static_cast<ClientId>(msg->m_conn);
        const auto* begin = static_cast<const std::uint8_t*>(msg->m_pData);
        pkt.payload.assign(begin, begin + msg->m_cbSize);
        out_packets->push_back(std::move(pkt));
        msg->Release();
    }
    return static_cast<std::size_t>(count);
}

bool gns_client_send(GnsClient* gns,
                     std::span<const std::uint8_t> payload,
                     SendMode mode) {
    if (!gns || !gns->initialized || gns->connection == k_HSteamNetConnection_Invalid ||
        payload.empty()) {
        return false;
    }
    auto* sockets = SteamNetworkingSockets();
    if (!sockets) {
        return false;
    }

    const int flags = (mode == SendMode::Reliable)
        ? k_nSteamNetworkingSend_ReliableNoNagle
        : k_nSteamNetworkingSend_UnreliableNoDelay;
    const EResult res = sockets->SendMessageToConnection(
        gns->connection,
        payload.data(),
        static_cast<uint32>(payload.size()),
        flags,
        nullptr);
    return res == k_EResultOK;
}

bool gns_create_loopback_pair(GnsServer* server,
                              GnsClient* client,
                              ClientId* out_server_client_id) {
    if (!server || !server->initialized || !client || !client->initialized) {
        return false;
    }
    auto* sockets = SteamNetworkingSockets();
    if (!sockets) {
        return false;
    }

    HSteamNetConnection server_conn = k_HSteamNetConnection_Invalid;
    HSteamNetConnection client_conn = k_HSteamNetConnection_Invalid;
    if (!sockets->CreateSocketPair(&server_conn, &client_conn, true, nullptr, nullptr)) {
        return false;
    }

    if (server->poll_group != 0) {
        sockets->SetConnectionPollGroup(server_conn, server->poll_group);
    }

    sockets->SetConnectionUserData(
        server_conn, static_cast<int64>(reinterpret_cast<std::intptr_t>(server)));
    sockets->SetConnectionUserData(
        client_conn, static_cast<int64>(reinterpret_cast<std::intptr_t>(client)));
    if (auto* utils = SteamNetworkingUtils()) {
        SteamNetworkingConfigValue_t srv_cb{};
        srv_cb.SetPtr(k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged,
                      fn_to_void_ptr(&on_server_status_changed));
        utils->SetConfigValueStruct(
            srv_cb, k_ESteamNetworkingConfig_Connection, static_cast<intptr_t>(server_conn));

        SteamNetworkingConfigValue_t cli_cb{};
        cli_cb.SetPtr(k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged,
                      fn_to_void_ptr(&on_client_status_changed));
        utils->SetConfigValueStruct(
            cli_cb, k_ESteamNetworkingConfig_Connection, static_cast<intptr_t>(client_conn));
    }

    track_server_connection(server, static_cast<ClientId>(server_conn));
    client->connection = client_conn;
    client->connected = true;
    client->disconnected = false;
    if (out_server_client_id) {
        *out_server_client_id = static_cast<ClientId>(server_conn);
    }
    return true;
}

} // namespace lockstep
