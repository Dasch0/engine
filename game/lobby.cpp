#include "lobby.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

namespace game {

namespace {

enum LobbyMsg : uint8_t {
    kMsgJoin  = 1, // Client -> Host
    kMsgDeck  = 2, // Client -> Host
    kMsgReady = 3, // Client -> Host
    kMsgState = 4, // Host -> Client
    kMsgStart = 5, // Host -> Client
};

void wr_u8(std::vector<uint8_t>* b, uint8_t v)   { b->push_back(v); }
void wr_u16(std::vector<uint8_t>* b, uint16_t v) {
    uint8_t t[2]; std::memcpy(t, &v, 2); b->insert(b->end(), t, t + 2);
}
void wr_u64(std::vector<uint8_t>* b, uint64_t v) {
    uint8_t t[8]; std::memcpy(t, &v, 8); b->insert(b->end(), t, t + 8);
}
void wr_str(std::vector<uint8_t>* b, const std::string& s) {
    uint16_t n = static_cast<uint16_t>(std::min<size_t>(s.size(), 128));
    wr_u16(b, n);
    b->insert(b->end(), s.begin(), s.begin() + n);
}
void wr_deck(std::vector<uint8_t>* b, const Deck& d) {
    wr_str(b, d.name);
    uint16_t n = static_cast<uint16_t>(std::min<size_t>(d.unit_ids.size(), 256));
    wr_u16(b, n);
    for (uint16_t i = 0; i < n; ++i) wr_u16(b, d.unit_ids[i]);
}

struct Reader {
    const uint8_t* data = nullptr;
    size_t         len  = 0;
    size_t         pos  = 0;

    bool u8(uint8_t* out) {
        if (pos + 1 > len) return false;
        *out = data[pos++]; return true;
    }
    bool u16(uint16_t* out) {
        if (pos + 2 > len) return false;
        std::memcpy(out, data + pos, 2); pos += 2; return true;
    }
    bool u64(uint64_t* out) {
        if (pos + 8 > len) return false;
        std::memcpy(out, data + pos, 8); pos += 8; return true;
    }
    bool str(std::string* out) {
        uint16_t n = 0;
        if (!u16(&n) || pos + n > len) return false;
        out->assign(reinterpret_cast<const char*>(data + pos), n);
        pos += n;
        return true;
    }
    bool deck(Deck* out) {
        out->unit_ids.clear();
        if (!str(&out->name)) return false;
        uint16_t n = 0;
        if (!u16(&n)) return false;
        out->unit_ids.reserve(n);
        for (uint16_t i = 0; i < n; ++i) {
            uint16_t uid = 0;
            if (!u16(&uid)) return false;
            out->unit_ids.push_back(uid);
        }
        return true;
    }
};

uint8_t allocate_slot(const std::vector<LobbyPlayer>& players) {
    for (uint8_t s = 1; s < lockstep::kMaxPlayers; ++s) {
        bool used = false;
        for (const auto& p : players) {
            if (p.slot == s) { used = true; break; }
        }
        if (!used) return s;
    }
    return 0xFF;
}

LobbyPlayer* find_by_client(std::vector<LobbyPlayer>& players, lockstep::ClientId cid) {
    for (auto& p : players) {
        if (p.client_id == cid) return &p;
    }
    return nullptr;
}

void host_broadcast_state(LobbySession* lobby) {
    if (lobby->role != LobbyRole::Host) return;
    for (const auto& p : lobby->players) {
        if (p.client_id == lockstep::kInvalidClientId) continue;
        lobby->tx_scratch.clear();
        wr_u8(&lobby->tx_scratch, kMsgState);
        wr_u8(&lobby->tx_scratch, p.slot);
        wr_str(&lobby->tx_scratch, lobby->map_name);
        wr_u8(&lobby->tx_scratch, static_cast<uint8_t>(lobby->players.size()));
        for (const auto& row : lobby->players) {
            wr_u8(&lobby->tx_scratch, row.slot);
            wr_u8(&lobby->tx_scratch, row.is_leader ? 1 : 0);
            wr_u8(&lobby->tx_scratch, row.ready ? 1 : 0);
            wr_str(&lobby->tx_scratch, row.name);
            wr_str(&lobby->tx_scratch, row.deck.name);
        }
        lockstep::gns_server_send(&lobby->server, p.client_id, lobby->tx_scratch, lockstep::SendMode::Reliable);
    }
}

void host_check_start(LobbySession* lobby) {
    if (lobby->role != LobbyRole::Host || lobby->launch_pending) return;
    if (lobby->players.empty() || lobby->map_name.empty()) return;
    for (const auto& p : lobby->players) {
        if (!p.ready) return;
    }

    MatchLaunchInfo info{};
    info.map_name   = lobby->map_name;
    info.is_host    = true;
    info.host_ip    = "127.0.0.1";
    info.match_port = static_cast<uint16_t>(lobby->port + 1);
    info.match_seed = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()) | 1ull;
    info.local_slot = 0;
    info.players    = lobby->players;
    std::sort(info.players.begin(), info.players.end(),
              [](const LobbyPlayer& a, const LobbyPlayer& b) { return a.slot < b.slot; });

    for (const auto& p : lobby->players) {
        if (p.client_id == lockstep::kInvalidClientId) continue;
        lobby->tx_scratch.clear();
        wr_u8(&lobby->tx_scratch, kMsgStart);
        wr_u8(&lobby->tx_scratch, p.slot);
        wr_str(&lobby->tx_scratch, info.map_name);
        wr_u16(&lobby->tx_scratch, info.match_port);
        wr_u64(&lobby->tx_scratch, info.match_seed);
        wr_u8(&lobby->tx_scratch, static_cast<uint8_t>(info.players.size()));
        for (const auto& row : info.players) {
            wr_u8(&lobby->tx_scratch, row.slot);
            wr_u8(&lobby->tx_scratch, row.is_leader ? 1 : 0);
            wr_str(&lobby->tx_scratch, row.name);
            wr_deck(&lobby->tx_scratch, row.deck);
        }
        lockstep::gns_server_send(&lobby->server, p.client_id, lobby->tx_scratch, lockstep::SendMode::Reliable);
    }
    lockstep::gns_server_poll(&lobby->server);

    lobby->launch_info    = std::move(info);
    lobby->launch_pending = true;
    lobby->status_text    = "Starting match...";
    lobby->dirty          = true;
}

void client_send_join(LobbySession* lobby) {
    lobby->tx_scratch.clear();
    wr_u8(&lobby->tx_scratch, kMsgJoin);
    wr_str(&lobby->tx_scratch, lobby->local_name);
    wr_deck(&lobby->tx_scratch, lobby->local_deck);
    lockstep::gns_client_send(&lobby->client, lobby->tx_scratch, lockstep::SendMode::Reliable);
}

void client_send_deck(LobbySession* lobby) {
    lobby->tx_scratch.clear();
    wr_u8(&lobby->tx_scratch, kMsgDeck);
    wr_deck(&lobby->tx_scratch, lobby->local_deck);
    lockstep::gns_client_send(&lobby->client, lobby->tx_scratch, lockstep::SendMode::Reliable);
}

void client_send_ready(LobbySession* lobby) {
    lobby->tx_scratch.clear();
    wr_u8(&lobby->tx_scratch, kMsgReady);
    wr_u8(&lobby->tx_scratch, lobby->local_ready ? 1 : 0);
    lockstep::gns_client_send(&lobby->client, lobby->tx_scratch, lockstep::SendMode::Reliable);
}

std::string detect_local_ipv4() {
#ifdef _WIN32
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size  = 16384;
    std::vector<uint8_t> storage(size);
    ULONG ret = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                     reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data()), &size);
    if (ret == ERROR_BUFFER_OVERFLOW) {
        storage.resize(size);
        ret = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                   reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data()), &size);
    }
    if (ret != NO_ERROR) return {};

    std::string best;
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            char buf[INET_ADDRSTRLEN] = {};
            auto* sin = reinterpret_cast<struct sockaddr_in*>(u->Address.lpSockaddr);
            if (!InetNtopA(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
            std::string ip = buf;
            if (ip.rfind("169.254.", 0) == 0) continue;
            best = ip;
            if (a->IfType == IF_TYPE_ETHERNET_CSMACD || a->IfType == IF_TYPE_IEEE80211) return best;
        }
    }
    return best;
#else
    struct ifaddrs* addrs = nullptr;
    if (getifaddrs(&addrs) != 0 || !addrs) return {};
    std::string best;
    for (struct ifaddrs* ifa = addrs; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0) continue;
        char buf[INET_ADDRSTRLEN] = {};
        auto* sin = reinterpret_cast<struct sockaddr_in*>(ifa->ifa_addr);
        if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
        std::string ip = buf;
        if (ip.rfind("169.254.", 0) == 0) continue;
        best = ip;
        if (ifa->ifa_name && std::strncmp(ifa->ifa_name, "en", 2) == 0) break;
    }
    freeifaddrs(addrs);
    return best;
#endif
}

} // namespace

bool lobby_host(
    LobbySession* lobby, uint16_t port,
    const std::string& player_name, const std::string& map_name,
    const Deck& deck, std::string* err_out)
{
    lobby_leave(lobby);

    lockstep::GnsServerConfig cfg{};
    cfg.listen_port        = port;
    cfg.allow_without_auth = 2;
    if (!lockstep::gns_server_init(&lobby->server, cfg, err_out)) {
        lobby->status_text = err_out ? *err_out : "Host failed";
        lobby->dirty = true;
        return false;
    }

    std::string lan_ip = detect_local_ipv4();
    lobby->role           = LobbyRole::Host;
    lobby->port           = port;
    lobby->host_ip        = lan_ip.empty() ? "127.0.0.1" : lan_ip;
    lobby->local_name     = player_name.empty() ? "Host" : player_name;
    lobby->local_deck     = deck;
    lobby->local_slot     = 0;
    lobby->local_ready    = false;
    lobby->map_name       = map_name;
    lobby->launch_pending = false;

    LobbyPlayer self{};
    self.slot      = 0;
    self.client_id = lockstep::kInvalidClientId;
    self.name      = lobby->local_name;
    self.deck      = deck;
    self.ready     = false;
    self.is_leader = true;
    lobby->players.assign(1, std::move(self));

    lobby->status_text = "Host IP: " + lobby->host_ip + " | Port: " + std::to_string(port);
    lobby->dirty       = true;
    return true;
}

bool lobby_join(
    LobbySession* lobby, const std::string& host_ip, uint16_t port,
    const std::string& player_name, const Deck& deck,
    std::string* err_out)
{
    lobby_leave(lobby);

    lobby->host_ip = host_ip.empty() ? "127.0.0.1" : host_ip;
    lockstep::GnsClientConfig cfg{};
    cfg.server_address     = lobby->host_ip.c_str();
    cfg.server_port        = port;
    cfg.allow_without_auth = 2;
    if (!lockstep::gns_client_init(&lobby->client, cfg, err_out)) {
        lobby->status_text = err_out ? *err_out : "Connect failed";
        lobby->dirty = true;
        return false;
    }

    lobby->role           = LobbyRole::Client;
    lobby->port           = port;
    lobby->local_name     = player_name.empty() ? "Player" : player_name;
    lobby->local_deck     = deck;
    lobby->local_slot     = 0;
    lobby->local_ready    = false;
    lobby->join_sent      = false;
    lobby->launch_pending = false;
    lobby->players.clear();
    lobby->map_name.clear();
    lobby->status_text    = "Connecting to " + lobby->host_ip + ":" + std::to_string(port) + "...";
    lobby->dirty          = true;
    return true;
}

void lobby_leave(LobbySession* lobby) {
    if (!lobby) return;
    if (lobby->role == LobbyRole::Host)   lockstep::gns_server_shutdown(&lobby->server);
    if (lobby->role == LobbyRole::Client) lockstep::gns_client_shutdown(&lobby->client);
    lobby->role           = LobbyRole::None;
    lobby->local_ready    = false;
    lobby->join_sent      = false;
    lobby->launch_pending = false;
    lobby->players.clear();
    lobby->status_text.clear();
    lobby->dirty          = true;
}

void lobby_set_map(LobbySession* lobby, const std::string& map_name) {
    if (!lobby || lobby->role != LobbyRole::Host || map_name == lobby->map_name) return;
    lobby->map_name    = map_name;
    lobby->local_ready = false;
    for (auto& p : lobby->players) p.ready = false;
    host_broadcast_state(lobby);
    lobby->dirty = true;
}

void lobby_set_deck(LobbySession* lobby, const Deck& deck) {
    if (!lobby || lobby->role == LobbyRole::None) return;
    lobby->local_deck  = deck;
    lobby->local_ready = false;

    if (lobby->role == LobbyRole::Host) {
        if (!lobby->players.empty()) {
            lobby->players[0].deck  = deck;
            lobby->players[0].ready = false;
        }
        host_broadcast_state(lobby);
    } else if (lobby->client.connected) {
        client_send_deck(lobby);
    }
    lobby->dirty = true;
}

void lobby_toggle_ready(LobbySession* lobby) {
    if (!lobby || lobby->role == LobbyRole::None) return;
    lobby->local_ready = !lobby->local_ready;

    if (lobby->role == LobbyRole::Host) {
        if (!lobby->players.empty()) lobby->players[0].ready = lobby->local_ready;
        host_broadcast_state(lobby);
        host_check_start(lobby);
    } else if (lobby->client.connected) {
        client_send_ready(lobby);
    }
    lobby->dirty = true;
}

void lobby_poll(LobbySession* lobby) {
    if (!lobby || lobby->role == LobbyRole::None) return;

    if (lobby->role == LobbyRole::Host) {
        lockstep::gns_server_poll(&lobby->server);

        if (!lobby->server.disconnected_clients.empty()) {
            for (lockstep::ClientId cid : lobby->server.disconnected_clients) {
                lobby->players.erase(
                    std::remove_if(lobby->players.begin(), lobby->players.end(),
                                   [cid](const LobbyPlayer& p) { return p.client_id == cid; }),
                    lobby->players.end());
            }
            lobby->server.disconnected_clients.clear();
            host_broadcast_state(lobby);
            lobby->dirty = true;
        }

        lobby->rx_scratch.clear();
        lockstep::gns_server_receive(&lobby->server, &lobby->rx_scratch, 64);
        bool changed = false;
        for (const auto& pkt : lobby->rx_scratch) {
            Reader r{pkt.payload.data(), pkt.payload.size(), 0};
            uint8_t kind = 0;
            if (!r.u8(&kind)) continue;

            if (kind == kMsgJoin) {
                std::string name;
                Deck deck{};
                if (!r.str(&name) || !r.deck(&deck)) continue;
                LobbyPlayer* p = find_by_client(lobby->players, pkt.sender);
                if (!p) {
                    uint8_t slot = allocate_slot(lobby->players);
                    if (slot == 0xFF) continue;
                    lobby->players.push_back(LobbyPlayer{slot, pkt.sender, name, std::move(deck), false, false});
                } else {
                    p->name  = name;
                    p->deck  = std::move(deck);
                    p->ready = false;
                }
                changed = true;
            } else if (kind == kMsgDeck) {
                Deck deck{};
                if (!r.deck(&deck)) continue;
                if (LobbyPlayer* p = find_by_client(lobby->players, pkt.sender)) {
                    p->deck  = std::move(deck);
                    p->ready = false;
                    changed  = true;
                }
            } else if (kind == kMsgReady) {
                uint8_t rdy = 0;
                if (!r.u8(&rdy)) continue;
                if (LobbyPlayer* p = find_by_client(lobby->players, pkt.sender)) {
                    p->ready = (rdy != 0);
                    changed  = true;
                }
            }
        }
        if (changed) {
            host_broadcast_state(lobby);
            host_check_start(lobby);
            lobby->dirty = true;
        }
        return;
    }

    // Client role
    lockstep::gns_client_poll(&lobby->client);
    if (lobby->client.disconnected) {
        lobby->status_text = "Disconnected from host";
        lobby->players.clear();
        lobby->dirty = true;
        return;
    }
    if (lobby->client.connected && !lobby->join_sent) {
        client_send_join(lobby);
        lobby->join_sent   = true;
        lobby->status_text = "Connected to " + lobby->host_ip + ":" + std::to_string(lobby->port);
        lobby->dirty       = true;
    }

    lobby->rx_scratch.clear();
    lockstep::gns_client_receive(&lobby->client, &lobby->rx_scratch, 64);
    for (const auto& pkt : lobby->rx_scratch) {
        Reader r{pkt.payload.data(), pkt.payload.size(), 0};
        uint8_t kind = 0;
        if (!r.u8(&kind)) continue;

        if (kind == kMsgState) {
            uint8_t my_slot = 0, count = 0;
            std::string map_name;
            if (!r.u8(&my_slot) || !r.str(&map_name) || !r.u8(&count)) continue;
            std::vector<LobbyPlayer> list;
            list.reserve(count);
            bool ok = true;
            for (uint8_t i = 0; i < count; ++i) {
                LobbyPlayer row{};
                uint8_t leader = 0, rdy = 0;
                if (!r.u8(&row.slot) || !r.u8(&leader) || !r.u8(&rdy) ||
                    !r.str(&row.name) || !r.str(&row.deck.name)) {
                    ok = false; break;
                }
                row.is_leader = leader != 0;
                row.ready     = rdy != 0;
                list.push_back(std::move(row));
            }
            if (!ok) continue;
            lobby->local_slot = my_slot;
            lobby->map_name   = map_name;
            lobby->players    = std::move(list);
            for (const auto& row : lobby->players) {
                if (row.slot == my_slot) lobby->local_ready = row.ready;
            }
            lobby->dirty = true;
        } else if (kind == kMsgStart) {
            uint8_t my_slot = 0, count = 0;
            MatchLaunchInfo info{};
            info.is_host = false;
            info.host_ip = lobby->host_ip;
            if (!r.u8(&my_slot) || !r.str(&info.map_name) ||
                !r.u16(&info.match_port) || !r.u64(&info.match_seed) || !r.u8(&count)) {
                continue;
            }
            info.local_slot = my_slot;
            bool ok = true;
            for (uint8_t i = 0; i < count; ++i) {
                LobbyPlayer row{};
                uint8_t leader = 0;
                if (!r.u8(&row.slot) || !r.u8(&leader) || !r.str(&row.name) || !r.deck(&row.deck)) {
                    ok = false; break;
                }
                row.is_leader = leader != 0;
                row.ready     = true;
                info.players.push_back(std::move(row));
            }
            if (!ok) continue;
            lobby->launch_info    = std::move(info);
            lobby->launch_pending = true;
            lobby->status_text    = "Starting match...";
            lobby->dirty          = true;
        }
    }
}

bool lobby_consume_dirty(LobbySession* lobby) {
    if (!lobby) return false;
    bool d = lobby->dirty;
    lobby->dirty = false;
    return d;
}

bool lobby_consume_launch(LobbySession* lobby, MatchLaunchInfo* out) {
    if (!lobby || !lobby->launch_pending) return false;
    lobby->launch_pending = false;
    if (out) *out = std::move(lobby->launch_info);
    return true;
}

} // namespace game
