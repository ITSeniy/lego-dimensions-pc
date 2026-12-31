#include "runtime/mp_net.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef LD_HAS_OPENSSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#endif
#ifdef LD_HAS_CURL
#include <curl/curl.h>
#endif
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>

namespace runtime::mp_net {
namespace {

#ifdef _WIN32
using SocketFd = SOCKET;
using SockLen = int;
constexpr SocketFd kInvalidSocket = INVALID_SOCKET;
inline void CloseSocket(SocketFd s) { closesocket(s); }
#else
using SocketFd = int;
using SockLen = socklen_t;
constexpr SocketFd kInvalidSocket = -1;
inline void CloseSocket(SocketFd s) { ::close(s); }
#endif

struct Url {
    bool secure = false;
    std::string host, path;
    uint16_t port = 0;
};

std::mutex g_mutex;
std::map<int, Peer> g_peers;
std::string g_local_state;
bool g_local_dirty = false;
std::string g_status = "desligado";
std::atomic<int> g_self{0};
std::atomic<int> g_rtt_ms{0};
std::atomic<int> g_owner{0};
std::atomic<bool> g_locked{false};
std::string g_refused;               // codigo da recusa definitiva (g_mutex)
std::vector<std::string> g_commands; // L/x do dono e eventos de jogo, mandados pela thread (g_mutex)
std::vector<std::pair<int, std::string>> g_events_in; // eventos de jogo recebidos (g_mutex)
std::string g_password;
std::atomic<bool> g_in_session{false}; // conectado (Stop espera o "q" sair)
std::atomic<bool> g_end_session{false}; // o servidor recusou: encerra (o proxy do Render nao repassa o fechamento)
std::atomic<bool> g_stop{false};
std::atomic<bool> g_started{false};
std::thread g_run_thread;
std::atomic<bool> g_run_active{false};
std::mutex g_handle_mutex;
#ifdef _WIN32
std::mutex g_ws_send_mutex; // serializes WinHttpWebSocketSend against CloseTrackedWs (lock order: g_ws_send_mutex -> g_handle_mutex)
HINTERNET g_live_request = nullptr; // g_handle_mutex
HINTERNET g_live_ws = nullptr;      // g_handle_mutex

void TrackHandle(HINTERNET* slot, HINTERNET handle) {
    std::lock_guard lock(g_handle_mutex);
    *slot = handle;
}

void CloseTracked(HINTERNET* slot) {
    HINTERNET handle = nullptr;
    {
        std::lock_guard lock(g_handle_mutex);
        handle = *slot;
        *slot = nullptr;
    }
    if (handle) WinHttpCloseHandle(handle);
}

void CloseTrackedWs() {
    std::lock_guard send_lock(g_ws_send_mutex);
    CloseTracked(&g_live_ws);
}
#else
int g_live_tcp_fd = -1; // g_handle_mutex

void TrackTcpFd(int fd) {
    std::lock_guard lock(g_handle_mutex);
    g_live_tcp_fd = fd;
}

void ShutdownTrackedTcpFd() {
    int fd = -1;
    {
        std::lock_guard lock(g_handle_mutex);
        fd = g_live_tcp_fd;
    }
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
    }
}
#endif
std::atomic<double> g_last_rx{0}; // 4.5.4: ultimo quadro recebido do servidor (watchdog)

Url g_url;
std::string g_room, g_name;
std::string g_save_token;              // 4.5.4: chave do /save desta conexao (g_mutex); vazio = servidor antigo
std::atomic<unsigned> g_save_notice{0}; // 4.5.4: cresce quando o dono avisa que enviou um save novo ("V|")
const auto g_epoch = std::chrono::steady_clock::now();

// ---- Fase 82: conexao direta (P2P) ----
struct Link {
    unsigned long long token = 0; // codigo do outro (chegou pela sala)
    std::vector<sockaddr_in> candidates;
    sockaddr_in addr{};           // de onde os pacotes dele chegam
    bool has_addr = false;
    bool direct = false;          // recebemos resposta ao nosso ola ha pouco
    double last_ack = -100, last_state_rx = -100, last_punch = -100, last_hello = -100, announced = -100;
    int rtt_ms = 0;
    unsigned last_seq = 0;
};
std::map<int, Link> g_links; // g_mutex
std::atomic<bool> g_p2p_on{true};
std::mutex g_udp_mutex;
std::atomic<SocketFd> g_udp{kInvalidSocket};
std::thread g_udp_thread;
std::atomic<bool> g_udp_run{false};
unsigned long long g_token = 0;
std::string g_candidates;    // "ip:porta,ip:porta" (g_mutex)
std::string g_public_ep;     // endereco visto pelo STUN (g_mutex)
std::vector<sockaddr_in> g_stun_servers;
unsigned char g_stun_tx[12] = {};
std::atomic<bool> g_announce_now{false};
double g_last_announce = -100, g_last_stun = -100, g_last_announce_reply = -100;
int g_stun_tries = 0;
std::atomic<unsigned> g_udp_seq{0};

// ---- Fase 83: painel da rede (estilo Radmin VPN): diagnostico da NAT, chat, teste de ping, quem saiu ----
std::string g_stun_seen[2];               // endereco que cada servidor STUN viu (g_mutex)
double g_p2p_open_time = 0;               // quando o socket abriu (para dar o veredito da NAT)
std::deque<ChatLine> g_chat;              // g_mutex
std::atomic<unsigned> g_chat_seq{0};
std::map<int, PingResult> g_pings;        // g_mutex
std::map<int, std::pair<std::string, double>> g_left; // quem saiu: nome, quando (g_mutex)
unsigned g_ping_seq = 0;

std::string CleanChat(std::string t) {
    std::string out;
    for (char c : t) {
        if (static_cast<unsigned char>(c) >= 32 && c != 127) out += c;
    }
    if (out.size() > 100) out.resize(100);
    return out;
}

void AddChat(int from, const std::string& name, const std::string& text, bool self) { // g_mutex
    g_chat.push_back({from, name, text, Now(), self});
    while (g_chat.size() > 60) g_chat.pop_front();
    ++g_chat_seq;
}

#ifdef _WIN32
std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }
#endif

bool ParseUrl(const std::string& text, Url* out) {
    out->secure = false;
    std::string rest;
    if (text.rfind("wss://", 0) == 0) {
        out->secure = true;
        rest = text.substr(6);
    } else if (text.rfind("ws://", 0) == 0) {
        rest = text.substr(5);
    } else if (text.rfind("https://", 0) == 0) { // aceita o endereco do site do servidor
        out->secure = true;
        rest = text.substr(8);
    } else if (text.rfind("http://", 0) == 0) {
        rest = text.substr(7);
    } else {
        out->secure = true;
        rest = text;
    }
    const size_t slash = rest.find('/');
    std::string hostport = rest.substr(0, slash);
    out->path = slash == std::string::npos ? "/" : rest.substr(slash);
    const size_t colon = hostport.rfind(':');
    out->port = out->secure ? 443 : 80;
    if (colon != std::string::npos) {
        out->port = static_cast<uint16_t>(std::atoi(hostport.c_str() + colon + 1));
        hostport.resize(colon);
    }
    out->host = hostport;
    return !out->host.empty() && out->port != 0;
}

void SetStatus(const std::string& s) {
    {
        std::lock_guard lock(g_mutex);
        if (g_status == s) return;
        g_status = s;
    }
    std::printf("[MP] %s\n", s.c_str());
    std::fflush(stdout);
}

std::string Clean(std::string s, size_t limit) { // nada de '|' nem quebra de linha nos campos
    for (char& c : s) {
        if (c == '|' || c == '\n' || c == '\r') c = ' ';
    }
    if (s.size() > limit) s.resize(limit);
    return s;
}

// ------------------------------ P2P: utilidades ------------------------------
std::string EpText(const sockaddr_in& a) {
    char ip[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
    return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

bool ParseEp(const std::string& text, sockaddr_in* out) {
    const size_t colon = text.rfind(':');
    if (colon == std::string::npos) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    const int port = std::atoi(text.c_str() + colon + 1);
    if (port <= 0 || port > 65535 || inet_pton(AF_INET, text.substr(0, colon).c_str(), &a.sin_addr) != 1) return false;
    a.sin_port = htons(static_cast<uint16_t>(port));
    *out = a;
    return true;
}

bool SameEp(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

std::string Hex(unsigned long long v) {
    char t[24];
    std::snprintf(t, sizeof(t), "%016llx", v);
    return t;
}

void SendUdp(const sockaddr_in& to, const std::string& data) {
    std::lock_guard lock(g_udp_mutex);
    const SocketFd fd = g_udp.load(std::memory_order_relaxed);
    if (fd == kInvalidSocket) return;
    sendto(fd, data.data(), static_cast<int>(data.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

std::string Packet(char kind, const std::string& tail) {
    return std::string("LD2P|") + kind + "|" + std::to_string(g_self.load()) + "|" + Hex(g_token) + "|" + tail;
}

// Enderecos para os outros tentarem: o da internet (STUN), os da rede local e o do proprio PC. g_mutex.
void RebuildCandidates() {
    sockaddr_in bound{};
    SockLen len = sizeof(bound);
    {
        std::lock_guard udp_lock(g_udp_mutex);
        const SocketFd fd = g_udp.load(std::memory_order_relaxed);
        if (fd == kInvalidSocket || getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) != 0) return;
    }
    const uint16_t port = bound.sin_port;
    std::vector<std::string> list;
    if (!g_public_ep.empty()) list.push_back(g_public_ep);
#ifdef _WIN32
    char host[256] = {};
    if (gethostname(host, sizeof(host)) == 0) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host, nullptr, &hints, &res) == 0) {
            for (addrinfo* r = res; r && list.size() < 6; r = r->ai_next) {
                sockaddr_in a = *reinterpret_cast<sockaddr_in*>(r->ai_addr);
                a.sin_port = port;
                const std::string t = EpText(a);
                if (std::find(list.begin(), list.end(), t) == list.end()) list.push_back(t);
            }
            freeaddrinfo(res);
        }
    }
#else
    ifaddrs* ifa = nullptr;
    if (getifaddrs(&ifa) == 0 && ifa) {
        for (ifaddrs* it = ifa; it && list.size() < 6; it = it->ifa_next) {
            if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
            sockaddr_in a = *reinterpret_cast<sockaddr_in*>(it->ifa_addr);
            const uint32_t ip = ntohl(a.sin_addr.s_addr);
            if ((ip >> 24) == 127) continue; // loopback added last
            a.sin_port = port;
            const std::string t = EpText(a);
            if (std::find(list.begin(), list.end(), t) == list.end()) list.push_back(t);
        }
        freeifaddrs(ifa);
    }
#endif
    sockaddr_in loop{};
    loop.sin_family = AF_INET;
    loop.sin_port = port;
    inet_pton(AF_INET, "127.0.0.1", &loop.sin_addr);
    list.push_back(EpText(loop)); // dois jogos no mesmo PC (testes)
    std::string text;
    for (const std::string& t : list) text += (text.empty() ? "" : ",") + t;
    if (text != g_candidates) {
        g_candidates = text;
        g_announce_now = true;
    }
}

void SendStun() {
    if (g_stun_servers.empty()) return;
    std::lock_guard lock(g_udp_mutex);
    const SocketFd fd = g_udp.load(std::memory_order_relaxed);
    if (fd == kInvalidSocket) return;
    unsigned char req[20] = {0x00, 0x01, 0x00, 0x00, 0x21, 0x12, 0xA4, 0x42};
    std::memcpy(req + 8, g_stun_tx, 12);
    ++g_stun_tries;
    for (const sockaddr_in& to : g_stun_servers) {
        sendto(fd, reinterpret_cast<const char*>(req), sizeof(req), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    }
}

void HandleStun(const unsigned char* b, int n, const sockaddr_in& from) {
    if (n < 20 || b[0] != 0x01 || b[1] != 0x01 || b[4] != 0x21 || b[5] != 0x12 || b[6] != 0xA4 || b[7] != 0x42) return;
    if (std::memcmp(b + 8, g_stun_tx, 12) != 0) return;
    int pos = 20;
    while (pos + 4 <= n) {
        const int type = (b[pos] << 8) | b[pos + 1], len = (b[pos + 2] << 8) | b[pos + 3];
        const unsigned char* v = b + pos + 4;
        if (pos + 4 + len > n) break;
        if ((type == 0x0020 || type == 0x0001) && len >= 8 && v[1] == 0x01) {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            uint16_t port = static_cast<uint16_t>((v[2] << 8) | v[3]);
            unsigned char ip[4] = {v[4], v[5], v[6], v[7]};
            if (type == 0x0020) {
                port ^= 0x2112;
                const unsigned char cookie[4] = {0x21, 0x12, 0xA4, 0x42};
                for (int i = 0; i < 4; ++i) ip[i] ^= cookie[i];
            }
            a.sin_port = htons(port);
            std::memcpy(&a.sin_addr, ip, 4);
            const std::string ep = EpText(a);
            bool changed = false;
            {
                std::lock_guard lock(g_mutex);
                changed = g_public_ep != ep;
                g_public_ep = ep;
                for (size_t i = 0; i < g_stun_servers.size() && i < 2; ++i) {
                    if (SameEp(g_stun_servers[i], from)) g_stun_seen[i] = ep;
                }
                RebuildCandidates();
            }
            if (changed) {
                std::printf("[MP] P2P: endereco na internet descoberto (STUN)\n");
                std::fflush(stdout);
            }
            return;
        }
        pos += 4 + ((len + 3) & ~3);
    }
}

std::vector<std::string> Split(const std::string& s, char sep, size_t max_parts) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (out.size() + 1 < max_parts) {
        const size_t bar = s.find(sep, pos);
        if (bar == std::string::npos) break;
        out.push_back(s.substr(pos, bar - pos));
        pos = bar + 1;
    }
    out.push_back(s.substr(pos));
    return out;
}

void HandleUdp(const char* data, int n, const sockaddr_in& from) {
    if (n >= 20 && static_cast<unsigned char>(data[0]) == 0x01) {
        HandleStun(reinterpret_cast<const unsigned char*>(data), n, from);
        return;
    }
    if (n < 8 || std::memcmp(data, "LD2P|", 5) != 0 || !g_p2p_on) return;
    const std::vector<std::string> f = Split(std::string(data, n), '|', 6);
    if (f.size() < 5 || f[1].size() != 1) return;
    const char kind = f[1][0];
    const int id = std::atoi(f[2].c_str());
    const unsigned long long token = std::strtoull(f[3].c_str(), nullptr, 16);
    const double now = Now();
    std::string reply, joined_name;
    {
        std::lock_guard lock(g_mutex);
        auto peer = g_peers.find(id);
        auto it = g_links.find(id);
        if (id == g_self || peer == g_peers.end() || it == g_links.end() || it->second.token != token || !token) return;
        Link& l = it->second;
        l.addr = from;
        l.has_addr = true;
        if (kind == 'h') {
            reply = Packet('a', f[4]);
        } else if (kind == 'a') {
            const int rtt = static_cast<int>((now - std::atof(f[4].c_str())) * 1000.0);
            if (rtt >= 0 && rtt < 5000) l.rtt_ms = l.rtt_ms ? (l.rtt_ms * 3 + rtt) / 4 : rtt;
            l.last_ack = now;
            if (!l.direct) {
                l.direct = true;
                joined_name = peer->second.name;
            }
        } else if (kind == 's' && f.size() >= 6) {
            const unsigned seq = static_cast<unsigned>(std::strtoul(f[4].c_str(), nullptr, 10));
            if (seq > l.last_seq || l.last_seq - seq > 1000000u) {
                l.last_seq = seq;
                l.last_state_rx = now;
                Peer& p = peer->second;
                p.state = f[5];
                p.state_time = now;
                ++p.seq;
            }
        }
    }
    if (!reply.empty()) SendUdp(from, reply);
    if (!joined_name.empty()) {
        std::printf("[MP] conexao direta (P2P) com %s\n", joined_name.c_str());
        std::fflush(stdout);
    }
}

void UdpReceiver() {
    char buffer[2048];
    while (g_udp_run) {
        const SocketFd fd = g_udp.load(std::memory_order_relaxed);
        if (fd == kInvalidSocket) break;
        fd_set set;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        timeval tv{0, 100000};
        if (select(static_cast<int>(fd) + 1, &set, nullptr, nullptr, &tv) <= 0) continue;
        sockaddr_in from{};
        SockLen from_len = sizeof(from);
        const int n = static_cast<int>(recvfrom(fd, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &from_len));
        if (n > 0 && from.sin_family == AF_INET) HandleUdp(buffer, n, from);
    }
}

void P2POpen() {
#ifdef _WIN32
    static bool wsa = false;
    if (!wsa) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return;
        wsa = true;
    }
#endif
    if (!g_token) {
        std::random_device rd;
        const unsigned long long ticks = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        g_token = (static_cast<unsigned long long>(rd()) << 32) ^ rd() ^ ticks;
        if (!g_token) g_token = 1;
    }
    const SocketFd fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd == kInvalidSocket) {
        std::printf("[MP] P2P indisponivel (socket UDP); tudo vai pelo servidor\n");
        return;
    }
#ifdef _WIN32
    BOOL no_reset = FALSE;
    DWORD ignored = 0;
    WSAIoctl(fd, _WSAIOW(IOC_VENDOR, 12), &no_reset, sizeof(no_reset), nullptr, 0, &ignored, nullptr, nullptr);
#endif
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    const char* port_env = std::getenv("LD_MP_P2P_PORT");
    any.sin_port = htons(static_cast<uint16_t>(port_env ? std::atoi(port_env) : 0));
    if (bind(fd, reinterpret_cast<sockaddr*>(&any), sizeof(any)) != 0) {
        any.sin_port = 0;
        bind(fd, reinterpret_cast<sockaddr*>(&any), sizeof(any));
    }
    {
        std::lock_guard udp_lock(g_udp_mutex);
        g_udp.store(fd, std::memory_order_release);
    }
    std::random_device rd;
    for (unsigned char& c : g_stun_tx) c = static_cast<unsigned char>(rd());
    g_stun_servers.clear();
    for (const char* server : {"stun.cloudflare.com", "stun.l.google.com"}) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        const char* port = std::strcmp(server, "stun.l.google.com") == 0 ? "19302" : "3478";
        if (getaddrinfo(server, port, &hints, &res) == 0) {
            if (res) g_stun_servers.push_back(*reinterpret_cast<sockaddr_in*>(res->ai_addr));
            freeaddrinfo(res);
        }
    }
    {
        std::lock_guard lock(g_mutex);
        g_public_ep.clear();
        RebuildCandidates();
    }
    g_stun_tries = 0;
    g_last_stun = -100;
    g_stun_seen[0].clear();
    g_stun_seen[1].clear();
    g_p2p_open_time = Now();
    g_udp_run = true;
    g_udp_thread = std::thread(UdpReceiver);
}

void P2PClose() {
    g_udp_run = false;
    if (g_udp_thread.joinable()) g_udp_thread.join();
    SocketFd fd = kInvalidSocket;
    {
        std::lock_guard lock(g_udp_mutex);
        fd = g_udp.exchange(kInvalidSocket, std::memory_order_acq_rel);
    }
    if (fd != kInvalidSocket) CloseSocket(fd);
}

void P2PTick(double now) {
    if (g_udp.load(std::memory_order_relaxed) == kInvalidSocket) return;
    bool have_public = false;
    {
        std::lock_guard lock(g_mutex);
        have_public = !g_public_ep.empty();
    }
    if ((!have_public && g_stun_tries < 8 && now - g_last_stun > 1.0) || now - g_last_stun > 25.0) {
        g_last_stun = now;
        SendStun();
    }
    if (!g_p2p_on || !g_self) return;
    std::vector<std::pair<sockaddr_in, std::string>> out;
    std::vector<std::string> lost;
    bool any_missing = false;
    {
        std::lock_guard lock(g_mutex);
        for (const auto& [id, p] : g_peers) {
            if (id == g_self) continue;
            auto it = g_links.find(id);
            if (it == g_links.end() || !it->second.direct) any_missing = true;
        }
        char t[32];
        std::snprintf(t, sizeof(t), "%.4f", now);
        for (auto& [id, l] : g_links) {
            if (!l.token) continue;
            if (l.direct && now - l.last_ack > 4.0) {
                l.direct = false;
                auto peer = g_peers.find(id);
                lost.push_back(peer == g_peers.end() ? std::to_string(id) : peer->second.name);
            }
            if (l.direct) {
                if (now - l.last_hello > 1.0) {
                    l.last_hello = now;
                    out.push_back({l.addr, Packet('h', t)});
                }
                continue;
            }
            const double every = now - l.announced < 20.0 ? 0.25 : 2.0;
            if (now - l.last_punch < every) continue;
            l.last_punch = now;
            for (const sockaddr_in& c : l.candidates) out.push_back({c, Packet('h', t)});
            if (l.has_addr && std::none_of(l.candidates.begin(), l.candidates.end(),
                                           [&](const sockaddr_in& c) { return SameEp(c, l.addr); })) {
                out.push_back({l.addr, Packet('h', t)});
            }
        }
        const bool announce = g_announce_now.exchange(false) || (any_missing && now - g_last_announce > 5.0);
        if (announce && !g_candidates.empty() && g_commands.size() < 256) {
            g_last_announce = now;
            g_commands.push_back("s|!~p|" + Hex(g_token) + "|" + g_candidates);
        }
    }
    for (const auto& [to, data] : out) SendUdp(to, data);
    for (const std::string& name : lost) {
        std::printf("[MP] conexao direta com %s caiu; usando o servidor\n", name.c_str());
    }
    if (!lost.empty()) std::fflush(stdout);
}

void OnAnnouncement(int id, const std::string& body) {
    if (id == g_self) return;
    const std::vector<std::string> f = Split(body, '|', 2);
    if (f.size() < 2) return;
    Link& l = g_links[id];
    const unsigned long long token = std::strtoull(f[0].c_str(), nullptr, 16);
    if (l.token != token) {
        l = Link{};
        l.token = token;
    }
    l.candidates.clear();
    for (const std::string& ep : Split(f[1], ',', 8)) {
        sockaddr_in a{};
        if (ParseEp(ep, &a)) l.candidates.push_back(a);
    }
    l.announced = Now();
    l.last_punch = -100;
    if (!l.direct && l.announced - g_last_announce_reply > 1.0) {
        g_last_announce_reply = l.announced;
        g_announce_now = true;
    }
}

bool SendStateDirect(const std::string& state) {
    std::vector<sockaddr_in> to;
    bool need_relay = false;
    {
        std::lock_guard lock(g_mutex);
        for (const auto& [id, p] : g_peers) {
            if (id == g_self) continue;
            auto it = g_links.find(id);
            if (g_p2p_on && it != g_links.end() && it->second.direct) {
                to.push_back(it->second.addr);
            } else {
                need_relay = true;
            }
        }
    }
    if (!to.empty()) {
        const std::string packet = Packet('s', std::to_string(++g_udp_seq) + "|" + state);
        for (const sockaddr_in& a : to) SendUdp(a, packet);
    }
    return need_relay || to.empty();
}

void Handle(const std::string& msg) {
    const size_t a = msg.find('|');
    const std::string kind = msg.substr(0, a);
    const std::string rest = a == std::string::npos ? std::string() : msg.substr(a + 1);
    if (kind == "w") {
        g_self = std::atoi(rest.c_str());
        std::string room;
        {
            std::lock_guard lock(g_mutex);
            room = g_room;
        }
        SetStatus("conectado na sala " + room + " (id " + std::to_string(g_self.load()) + ")");
        g_announce_now = true;
        return;
    }
    if (kind == "t") {
        const double sent = std::atof(rest.c_str());
        const int rtt = static_cast<int>((Now() - sent) * 1000.0);
        if (rtt >= 0 && rtt < 5000) {
            const int old = g_rtt_ms.load();
            g_rtt_ms = old ? (old * 3 + rtt) / 4 : rtt;
        }
        return;
    }
    if (kind == "o") {
        g_owner = std::atoi(rest.c_str());
        return;
    }
    if (kind == "T") {
        std::lock_guard lock(g_mutex);
        g_save_token = rest.substr(0, 64);
        return;
    }
    if (kind == "V") {
        ++g_save_notice;
        return;
    }
    if (kind == "L") {
        g_locked = rest == "1";
        return;
    }
    if (kind == "e") {
        const size_t bar = rest.find('|');
        const std::string code = rest.substr(0, bar);
        SetStatus("servidor recusou: " + (bar == std::string::npos ? rest : rest.substr(bar + 1)));
        g_end_session = true;
        if (code == "senha" || code == "trancada" || code == "expulso" || code == "versao" || code == "cheia") {
            std::lock_guard lock(g_mutex);
            g_refused = code;
        }
        return;
    }
    const size_t b = rest.find('|');
    const int id = std::atoi(rest.c_str());
    const std::string tail = b == std::string::npos ? std::string() : rest.substr(b + 1);
    std::lock_guard lock(g_mutex);
    if (kind == "p") {
        Peer& p = g_peers[id];
        p.id = id;
        p.name = tail;
        std::printf("[MP] %s entrou na sala\n", tail.c_str());
        g_announce_now = true;
        g_left.erase(id);
    } else if (kind == "l") {
        auto it = g_peers.find(id);
        if (it != g_peers.end()) {
            std::printf("[MP] %s saiu da sala\n", it->second.name.c_str());
            g_left[id] = {it->second.name, Now()};
            g_peers.erase(it);
        }
        g_links.erase(id);
        g_pings.erase(id);
    } else if (kind == "s" && tail.rfind("!~p|", 0) == 0) {
        OnAnnouncement(id, tail.substr(4));
    } else if (kind == "s" && tail.rfind("!~c|", 0) == 0) {
        auto peer = g_peers.find(id);
        const std::string text = CleanChat(tail.substr(4));
        if (!text.empty() && id != g_self) {
            const std::string name = peer == g_peers.end() ? "?" : peer->second.name;
            AddChat(id, name, text, false);
            std::printf("[MP] chat %s: %s\n", name.c_str(), text.c_str());
        }
    } else if (kind == "s" && tail.rfind("!~q|", 0) == 0) {
        const std::vector<std::string> f = Split(tail.substr(4), '|', 3);
        if (f.size() == 3 && std::atoi(f[0].c_str()) == g_self && g_commands.size() < 256) {
            g_commands.push_back("s|!~r|" + std::to_string(id) + "|" + f[1] + "|" + f[2]);
        }
    } else if (kind == "s" && tail.rfind("!~r|", 0) == 0) {
        const std::vector<std::string> f = Split(tail.substr(4), '|', 3);
        auto it = g_pings.find(id);
        if (f.size() == 3 && std::atoi(f[0].c_str()) == g_self && it != g_pings.end() && it->second.pending) {
            const int ms = static_cast<int>((Now() - std::atof(f[2].c_str())) * 1000.0);
            if (ms >= 0 && ms < 10000) it->second.server_ms = ms;
            it->second.pending = false;
        }
    } else if (kind == "s" && !tail.empty() && tail[0] == '!') {
        if (g_events_in.size() < 512) g_events_in.emplace_back(id, tail.substr(1));
    } else if (kind == "s") {
        auto link = g_links.find(id);
        if (link != g_links.end() && Now() - link->second.last_state_rx < 1.5) return;
        Peer& p = g_peers[id];
        p.id = id;
        p.state = tail;
        p.state_time = Now();
        ++p.seq;
    }
}

#ifdef _WIN32
bool SendText(HINTERNET ws, const std::string& text) {
    std::lock_guard send_lock(g_ws_send_mutex);
    {
        std::lock_guard handle_lock(g_handle_mutex);
        if (g_live_ws != ws) return false;
    }
    return WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, const_cast<char*>(text.data()),
                                static_cast<DWORD>(text.size())) == NO_ERROR;
}

void Receiver(HINTERNET ws, std::atomic<bool>* alive) {
    std::string message;
    char buffer[4096];
    while (!g_stop) {
        DWORD read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
        if (WinHttpWebSocketReceive(ws, buffer, sizeof(buffer), &read, &type) != NO_ERROR) break;
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) break;
        g_last_rx = Now();
        message.append(buffer, read);
        if (type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) {
            if (message.size() > (1u << 20)) message.clear();
            continue;
        }
        Handle(message);
        message.clear();
    }
    *alive = false;
}

void Session(HINTERNET session) {
    Url url;
    std::string room, name, password;
    {
        std::lock_guard lock(g_mutex);
        url = g_url;
        room = g_room;
        name = g_name;
        password = g_password;
    }
    const std::wstring whost = Widen(url.host);
    const std::wstring wpath = Widen(url.path);
    HINTERNET connect = WinHttpConnect(session, whost.c_str(), url.port, 0);
    if (!connect) {
        SetStatus("sem conexao com o servidor");
        return;
    }
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", wpath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, url.secure ? WINHTTP_FLAG_SECURE : 0);
    HINTERNET ws = nullptr;
    TrackHandle(&g_live_request, request);
    if (g_stop) CloseTracked(&g_live_request);
    if (request && WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) &&
        WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0, size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &size, WINHTTP_NO_HEADER_INDEX);
        if (status == 101) {
            ws = WinHttpWebSocketCompleteUpgrade(request, 0);
        } else {
            SetStatus("o servidor respondeu " + std::to_string(status) + " (esperava 101)");
        }
    } else {
        SetStatus("sem conexao com o servidor (erro " + std::to_string(GetLastError()) + ")");
    }
    CloseTracked(&g_live_request);
    if (ws) {
        TrackHandle(&g_live_ws, ws);
        if (g_stop) CloseTrackedWs();
    }
    if (!ws || g_stop) {
        CloseTrackedWs();
        WinHttpCloseHandle(connect);
        return;
    }
    SetStatus("entrando na sala " + room + "...");
    g_end_session = false;
    g_in_session = true;
    SendText(ws, "j|" + room + "|" + name + "|" + std::to_string(kProtocol) + "|" + password);
    std::atomic<bool> alive{true};
    std::thread receiver(Receiver, ws, &alive);
    auto last_keepalive = std::chrono::steady_clock::now();
    auto last_ping = last_keepalive - std::chrono::seconds(2);
    auto last_state = last_keepalive;
    g_last_rx = Now();
    while (!g_stop && alive && !g_end_session) {
        P2PTick(Now());
        if (Now() - g_last_rx > 12.0) {
            SetStatus("servidor sem resposta ha 12 s; reconectando");
            break;
        }
        std::string state;
        std::vector<std::string> commands;
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard lock(g_mutex);
            commands.swap(g_commands);
            const size_t others = g_peers.size();
            const auto interval = std::chrono::milliseconds(others <= 3 ? 30 : others <= 7 ? 48 : 80);
            if (g_local_dirty && now - last_state >= interval) {
                state = g_local_state;
                g_local_dirty = false;
                last_state = now;
            }
        }
        if (now - last_ping > std::chrono::seconds(1)) {
            char ping[48];
            std::snprintf(ping, sizeof(ping), "t|%.4f", Now());
            if (!SendText(ws, ping)) break;
            last_ping = now;
        }
        bool sent = true;
        for (const std::string& c : commands) sent = sent && SendText(ws, c);
        if (!sent) break;
        if (!state.empty() && SendStateDirect(state)) {
            if (!SendText(ws, "s|" + state)) break;
            last_keepalive = now;
        } else if (now - last_keepalive > std::chrono::seconds(5)) {
            if (!SendText(ws, "k")) break;
            last_keepalive = now;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
    {
        std::lock_guard send_lock(g_ws_send_mutex);
        bool live = false;
        {
            std::lock_guard lock(g_handle_mutex);
            live = (g_live_ws == ws);
        }
        if (live) {
            WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, const_cast<char*>("q"), 1);
            WinHttpWebSocketClose(ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
        }
    }
    g_in_session = false;
    CloseTrackedWs();
    receiver.join();
    WinHttpCloseHandle(connect);
    g_self = 0;
    { std::lock_guard lock(g_mutex); g_save_token.clear(); }
    g_owner = 0;
    {
        std::lock_guard lock(g_mutex);
        g_peers.clear();
        g_links.clear();
        g_commands.clear();
    }
    if (!g_stop) SetStatus("conexao caiu; tentando de novo");
}

void Run() {
    struct ActiveFlag {
        ActiveFlag() { g_run_active = true; }
        ~ActiveFlag() { g_run_active = false; }
    } active;
    HINTERNET session = WinHttpOpen(L"LegoDimensionsPC-MP/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"LegoDimensionsPC-MP/1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        SetStatus("WinHTTP indisponivel");
        return;
    }
    P2POpen();
    WinHttpSetTimeouts(session, 15000, 60000, 15000, 0);
    int wait_ms = 2000;
    while (!g_stop) {
        SetStatus("conectando em " + g_url.host + "...");
        const auto started = std::chrono::steady_clock::now();
        Session(session);
        {
            std::lock_guard lock(g_mutex);
            if (!g_refused.empty()) break;
        }
        if (std::chrono::steady_clock::now() - started > std::chrono::seconds(30)) wait_ms = 2000;
        for (int waited = 0; waited < wait_ms && !g_stop; waited += 100) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        wait_ms = std::min(wait_ms * 2, 30000);
    }
    P2PClose();
    WinHttpCloseHandle(session);
    g_in_session = false;
    g_started = false;
}
#else
// ---- Linux RFC 6455 WebSocket client over POSIX TCP + OpenSSL TLS ----
std::string Base64Encode(const unsigned char* data, size_t len) {
    static const char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                           (i + 1 < len ? static_cast<uint32_t>(data[i + 1]) << 8 : 0) |
                           (i + 2 < len ? static_cast<uint32_t>(data[i + 2]) : 0);
        out.push_back(kTab[(v >> 18) & 63]);
        out.push_back(kTab[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? kTab[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < len ? kTab[v & 63] : '=');
    }
    return out;
}

class LinuxWs {
public:
    ~LinuxWs() { Close(); }

    bool Connect(const Url& url, std::string* err_out) {
        std::signal(SIGPIPE, SIG_IGN);
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        const std::string port_str = std::to_string(url.port);
        if (getaddrinfo(url.host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
            if (err_out) *err_out = "DNS falhou para " + url.host;
            return false;
        }
        int fd = -1;
        for (addrinfo* r = res; r && !g_stop; r = r->ai_next) {
            fd = ::socket(r->ai_family, r->ai_socktype, r->ai_protocol);
            if (fd < 0) continue;
            const int fl = ::fcntl(fd, F_GETFL, 0);
            ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            int rc = ::connect(fd, r->ai_addr, r->ai_addrlen);
            if (rc < 0 && errno == EINPROGRESS) {
                bool connected = false;
                for (int waited = 0; waited < 15000 && !g_stop; waited += 200) {
                    pollfd pfd{fd, POLLOUT, 0};
                    const int pr = ::poll(&pfd, 1, 200);
                    if (pr > 0) {
                        int so_err = 0;
                        socklen_t sl = sizeof(so_err);
                        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) == 0 && so_err == 0) {
                            connected = true;
                        }
                        break;
                    }
                    if (pr < 0 && errno != EINTR) break;
                }
                rc = connected ? 0 : -1;
            }
            if (rc == 0) {
                ::fcntl(fd, F_SETFL, fl); // back to blocking for clean TLS & recv
                int one = 1;
                ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                timeval tv{60, 0};
                ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                break;
            }
            ::close(fd);
            fd = -1;
        }
        freeaddrinfo(res);
        if (fd < 0) {
            if (err_out) *err_out = "sem conexao TCP com o servidor";
            return false;
        }
        fd_ = fd;
        TrackTcpFd(fd_);
        if (g_stop) {
            Close();
            return false;
        }

        if (url.secure) {
#ifdef LD_HAS_OPENSSL
            ctx_ = SSL_CTX_new(TLS_client_method());
            if (!ctx_) {
                if (err_out) *err_out = "OpenSSL SSL_CTX_new falhou";
                Close();
                return false;
            }
            SSL_CTX_set_default_verify_paths(ctx_);
            ssl_ = SSL_new(ctx_);
            if (!ssl_) {
                if (err_out) *err_out = "OpenSSL SSL_new falhou";
                Close();
                return false;
            }
            SSL_set_tlsext_host_name(ssl_, url.host.c_str());
            SSL_set_fd(ssl_, fd_);
            if (SSL_connect(ssl_) != 1) {
                if (err_out) *err_out = "handshake TLS falhou";
                Close();
                return false;
            }
#else
            if (err_out) *err_out = "compilado sem OpenSSL para wss://";
            Close();
            return false;
#endif
        }

        unsigned char key_raw[16];
        std::random_device rd;
        for (unsigned char& b : key_raw) b = static_cast<unsigned char>(rd());
        const std::string ws_key = Base64Encode(key_raw, sizeof(key_raw));
        const std::string host_hdr = (url.port == (url.secure ? 443 : 80))
            ? url.host
            : (url.host + ":" + std::to_string(url.port));
        const std::string req =
            "GET " + url.path + " HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: " + ws_key + "\r\n"
            "Sec-WebSocket-Version: 13\r\n"
            "User-Agent: LegoDimensionsPC-MP/1\r\n\r\n";
        if (!WriteAll(req.data(), req.size())) {
            if (err_out) *err_out = "falha ao enviar handshake WebSocket";
            Close();
            return false;
        }

        std::string hdrs;
        char buf[1024];
        size_t end_pos = std::string::npos;
        while (hdrs.size() < 16384) {
            const ssize_t n = RawRead(buf, sizeof(buf));
            if (n <= 0) {
                if (err_out) *err_out = "servidor fechou antes da resposta HTTP";
                Close();
                return false;
            }
            hdrs.append(buf, static_cast<size_t>(n));
            end_pos = hdrs.find("\r\n\r\n");
            if (end_pos != std::string::npos) break;
        }
        if (end_pos == std::string::npos) {
            if (err_out) *err_out = "cabecalho HTTP invalido";
            Close();
            return false;
        }
        int status = 0;
        if (const size_t sp = hdrs.find(' '); sp != std::string::npos) {
            status = std::atoi(hdrs.c_str() + sp + 1);
        }
        if (status != 101) {
            if (err_out) *err_out = "o servidor respondeu " + std::to_string(status) + " (esperava 101)";
            Close();
            return false;
        }
        if (end_pos + 4 < hdrs.size()) {
            extra_.assign(hdrs.begin() + static_cast<ptrdiff_t>(end_pos + 4), hdrs.end());
            extra_pos_ = 0;
        }
        // Clear receive timeout for long-lived WebSocket loop (watchdog handles zombie links)
        timeval tv{0, 0};
        ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        return true;
    }

    bool SendFrame(uint8_t opcode, const void* payload, size_t len) {
        std::lock_guard lock(send_mutex_);
        if (fd_ < 0) return false;
        std::vector<uint8_t> frame;
        frame.reserve(14 + len);
        frame.push_back(static_cast<uint8_t>(0x80u | (opcode & 0x0Fu)));
        if (len < 126) {
            frame.push_back(static_cast<uint8_t>(0x80u | len));
        } else if (len <= 0xFFFFu) {
            frame.push_back(0x80u | 126u);
            frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
            frame.push_back(static_cast<uint8_t>(len & 0xFF));
        } else {
            frame.push_back(0x80u | 127u);
            for (int shift = 56; shift >= 0; shift -= 8) {
                frame.push_back(static_cast<uint8_t>((static_cast<uint64_t>(len) >> shift) & 0xFF));
            }
        }
        uint8_t mask[4];
        const uint32_t r = rng_();
        mask[0] = static_cast<uint8_t>(r & 0xFF);
        mask[1] = static_cast<uint8_t>((r >> 8) & 0xFF);
        mask[2] = static_cast<uint8_t>((r >> 16) & 0xFF);
        mask[3] = static_cast<uint8_t>((r >> 24) & 0xFF);
        frame.insert(frame.end(), mask, mask + 4);
        const auto* src = static_cast<const uint8_t*>(payload);
        for (size_t i = 0; i < len; ++i) {
            frame.push_back(src[i] ^ mask[i & 3]);
        }
        return WriteAll(frame.data(), frame.size());
    }

    bool SendText(const std::string& text) {
        return SendFrame(0x1, text.data(), text.size());
    }

    void SendClose() {
        const uint8_t code[2] = {0x03, 0xE8}; // 1000 normal closure
        SendFrame(0x8, code, sizeof(code));
    }

    bool ReceiveMessage(std::string* out) {
        out->clear();
        for (;;) {
            uint8_t hdr[2];
            if (!ReadExact(hdr, 2)) return false;
            const bool fin = (hdr[0] & 0x80u) != 0;
            const uint8_t op = hdr[0] & 0x0Fu;
            const bool masked = (hdr[1] & 0x80u) != 0;
            uint64_t len = hdr[1] & 0x7Fu;
            if (len == 126) {
                uint8_t ext[2];
                if (!ReadExact(ext, 2)) return false;
                len = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
            } else if (len == 127) {
                uint8_t ext[8];
                if (!ReadExact(ext, 8)) return false;
                len = 0;
                for (int i = 0; i < 8; ++i) len = (len << 8) | ext[i];
            }
            uint8_t mask[4] = {};
            if (masked && !ReadExact(mask, 4)) return false;
            if (len > (4u << 20)) return false;
            std::string payload(static_cast<size_t>(len), '\0');
            if (len > 0 && !ReadExact(payload.data(), static_cast<size_t>(len))) return false;
            if (masked) {
                for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= static_cast<char>(mask[i & 3]);
            }
            if (op == 0x8) return false; // close
            if (op == 0x9) { // ping -> pong
                SendFrame(0xA, payload.data(), payload.size());
                g_last_rx = Now();
                continue;
            }
            if (op == 0xA) { // pong
                g_last_rx = Now();
                continue;
            }
            if (op == 0x1 || op == 0x2 || op == 0x0) {
                out->append(payload);
                if (out->size() > (1u << 20)) out->clear();
                if (fin) return true;
            }
        }
    }

    void ShutdownSocket() {
        if (fd_ >= 0) ::shutdown(fd_, SHUT_RDWR);
    }

    void Close() {
        std::lock_guard lock(send_mutex_);
        TrackTcpFd(-1);
#ifdef LD_HAS_OPENSSL
        if (ssl_) {
            SSL_shutdown(ssl_);
            SSL_free(ssl_);
            ssl_ = nullptr;
        }
        if (ctx_) {
            SSL_CTX_free(ctx_);
            ctx_ = nullptr;
        }
#endif
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    ssize_t RawRead(void* dst, size_t cap) {
        if (extra_pos_ < extra_.size()) {
            const size_t avail = extra_.size() - extra_pos_;
            const size_t n = std::min(avail, cap);
            std::memcpy(dst, extra_.data() + extra_pos_, n);
            extra_pos_ += n;
            if (extra_pos_ == extra_.size()) {
                extra_.clear();
                extra_pos_ = 0;
            }
            return static_cast<ssize_t>(n);
        }
#ifdef LD_HAS_OPENSSL
        if (ssl_) {
            return SSL_read(ssl_, dst, static_cast<int>(cap));
        }
#endif
        ssize_t n;
        do {
            n = ::recv(fd_, dst, cap, 0);
        } while (n < 0 && errno == EINTR);
        return n;
    }

    bool ReadExact(void* dst, size_t want) {
        auto* p = static_cast<uint8_t*>(dst);
        size_t got = 0;
        while (got < want) {
            const ssize_t n = RawRead(p + got, want - got);
            if (n <= 0) return false;
            got += static_cast<size_t>(n);
        }
        return true;
    }

    bool WriteAll(const void* src, size_t len) {
        const auto* p = static_cast<const uint8_t*>(src);
        size_t sent = 0;
        while (sent < len) {
            ssize_t n = 0;
#ifdef LD_HAS_OPENSSL
            if (ssl_) {
                n = SSL_write(ssl_, p + sent, static_cast<int>(len - sent));
            } else
#endif
            {
                do {
                    n = ::send(fd_, p + sent, len - sent, MSG_NOSIGNAL);
                } while (n < 0 && errno == EINTR);
            }
            if (n <= 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    int fd_ = -1;
#ifdef LD_HAS_OPENSSL
    SSL_CTX* ctx_ = nullptr;
    SSL* ssl_ = nullptr;
#endif
    std::string extra_;
    size_t extra_pos_ = 0;
    std::mutex send_mutex_;
    std::mt19937 rng_{std::random_device{}()};
};

void SessionLinux() {
    Url url;
    std::string room, name, password;
    {
        std::lock_guard lock(g_mutex);
        url = g_url;
        room = g_room;
        name = g_name;
        password = g_password;
    }
    LinuxWs ws;
    std::string err;
    if (!ws.Connect(url, &err)) {
        if (!err.empty()) SetStatus(err);
        return;
    }
    SetStatus("entrando na sala " + room + "...");
    g_end_session = false;
    g_in_session = true;
    ws.SendText("j|" + room + "|" + name + "|" + std::to_string(kProtocol) + "|" + password);

    std::atomic<bool> alive{true};
    std::thread receiver([&] {
        std::string message;
        while (!g_stop && ws.ReceiveMessage(&message)) {
            g_last_rx = Now();
            Handle(message);
        }
        alive = false;
    });

    auto last_keepalive = std::chrono::steady_clock::now();
    auto last_ping = last_keepalive - std::chrono::seconds(2);
    auto last_state = last_keepalive;
    g_last_rx = Now();
    while (!g_stop && alive && !g_end_session) {
        P2PTick(Now());
        if (Now() - g_last_rx > 12.0) {
            SetStatus("servidor sem resposta ha 12 s; reconectando");
            break;
        }
        std::string state;
        std::vector<std::string> commands;
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard lock(g_mutex);
            commands.swap(g_commands);
            const size_t others = g_peers.size();
            const auto interval = std::chrono::milliseconds(others <= 3 ? 30 : others <= 7 ? 48 : 80);
            if (g_local_dirty && now - last_state >= interval) {
                state = g_local_state;
                g_local_dirty = false;
                last_state = now;
            }
        }
        if (now - last_ping > std::chrono::seconds(1)) {
            char ping[48];
            std::snprintf(ping, sizeof(ping), "t|%.4f", Now());
            if (!ws.SendText(ping)) break;
            last_ping = now;
        }
        bool sent = true;
        for (const std::string& c : commands) sent = sent && ws.SendText(c);
        if (!sent) break;
        if (!state.empty() && SendStateDirect(state)) {
            if (!ws.SendText("s|" + state)) break;
            last_keepalive = now;
        } else if (now - last_keepalive > std::chrono::seconds(5)) {
            if (!ws.SendText("k")) break;
            last_keepalive = now;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }

    ws.SendText("q");
    ws.SendClose();
    g_in_session = false;
    ws.ShutdownSocket();
    receiver.join();
    ws.Close();

    g_self = 0;
    { std::lock_guard lock(g_mutex); g_save_token.clear(); }
    g_owner = 0;
    {
        std::lock_guard lock(g_mutex);
        g_peers.clear();
        g_links.clear();
        g_commands.clear();
    }
    if (!g_stop) SetStatus("conexao caiu; tentando de novo");
}

void Run() {
    struct ActiveFlag {
        ActiveFlag() { g_run_active = true; }
        ~ActiveFlag() { g_run_active = false; }
    } active;
    P2POpen();
    int wait_ms = 2000;
    while (!g_stop) {
        SetStatus("conectando em " + g_url.host + "...");
        const auto started = std::chrono::steady_clock::now();
        SessionLinux();
        {
            std::lock_guard lock(g_mutex);
            if (!g_refused.empty()) break;
        }
        if (std::chrono::steady_clock::now() - started > std::chrono::seconds(30)) wait_ms = 2000;
        for (int waited = 0; waited < wait_ms && !g_stop; waited += 100) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        wait_ms = std::min(wait_ms * 2, 30000);
    }
    P2PClose();
    g_in_session = false;
    g_started = false;
}
#endif

} // namespace

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_epoch).count(); }

bool Start(const std::string& url, const std::string& room, const std::string& name, const std::string& password) {
    if (g_started || g_run_active || g_run_thread.joinable()) {
        Stop();
    }
    if (g_run_active) {
        SetStatus("a conexao anterior ainda esta fechando; tente de novo em alguns segundos");
        return false;
    }
    Url parsed;
    if (!ParseUrl(url, &parsed) || room.empty()) {
        return false;
    }
    {
        std::lock_guard lock(g_mutex);
        g_url = parsed;
        g_room = Clean(room, 32);
        g_name = Clean(name.empty() ? std::string("Jogador") : name, 24);
        g_password = Clean(password, 64);
        g_refused.clear();
        g_peers.clear();
        g_links.clear();
        g_commands.clear();
        g_left.clear();
        g_pings.clear();
    }
    g_stop = false;
    g_started = true;
    g_self = 0;
    g_owner = 0;
    g_rtt_ms = 0;
    g_run_active = true;
    g_run_thread = std::thread(Run);
    static bool atexit_set = false;
    if (!atexit_set) {
        std::atexit([] { Stop(); });
        atexit_set = true;
    }
    return true;
}

void Stop() {
    g_stop = true;
    for (int i = 0; i < 25 && g_in_session; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
#ifdef _WIN32
    CloseTracked(&g_live_request);
    CloseTrackedWs();
#else
    ShutdownTrackedTcpFd();
#endif
    for (int i = 0; i < 150 && g_run_active; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (g_run_thread.joinable()) {
        if (g_run_thread.get_id() == std::this_thread::get_id()) {
            g_run_thread.detach();
        } else if (!g_run_active) {
            g_run_thread.join();
        } else {
            g_run_thread.detach();
        }
    }
}

void SetLocalState(const std::string& state) {
    std::lock_guard lock(g_mutex);
    g_local_state = state;
    g_local_dirty = true;
}

std::vector<Peer> Peers() {
    std::lock_guard lock(g_mutex);
    std::vector<Peer> out;
    for (const auto& [id, p] : g_peers) {
        out.push_back(p);
        auto it = g_links.find(id);
        if (g_p2p_on && it != g_links.end() && it->second.direct) {
            out.back().direct = true;
            out.back().direct_rtt_ms = it->second.rtt_ms;
        }
    }
    return out;
}

int SelfId() { return g_self; }

int RttMs() { return g_rtt_ms; }

std::string StatusText() {
    std::lock_guard lock(g_mutex);
    int direct = 0, others = 0;
    for (const auto& [id, p] : g_peers) {
        if (id == g_self) continue;
        ++others;
        auto it = g_links.find(id);
        direct += g_p2p_on && it != g_links.end() && it->second.direct;
    }
    if (!others) return g_status;
    return g_status + (g_p2p_on ? " | P2P " + std::to_string(direct) + "/" + std::to_string(others) : " | P2P desligado");
}

std::string RoomCode() {
    std::lock_guard lock(g_mutex);
    return g_room;
}
std::string RoomPassword() {
    std::lock_guard lock(g_mutex);
    return g_password;
}
std::string SelfName() {
    std::lock_guard lock(g_mutex);
    return g_name;
}
int OwnerId() { return g_owner; }
bool RoomLocked() { return g_locked; }

void SetRoomLocked(bool locked) {
    g_locked = locked;
    std::lock_guard lock(g_mutex);
    g_commands.push_back(locked ? "L|1" : "L|0");
}

void SendEvent(const std::string& payload) {
    std::lock_guard lock(g_mutex);
    if (g_commands.size() < 256 && payload.size() < 560) g_commands.push_back("s|!" + payload);
}

std::vector<std::pair<int, std::string>> TakeEvents() {
    std::lock_guard lock(g_mutex);
    std::vector<std::pair<int, std::string>> out;
    out.swap(g_events_in);
    return out;
}

void Kick(int id) {
    std::lock_guard lock(g_mutex);
    g_commands.push_back("x|" + std::to_string(id));
}

std::string RefusedCode() {
    std::lock_guard lock(g_mutex);
    return g_refused;
}

void SetP2P(bool on) {
    g_p2p_on = on;
    if (!on) {
        std::lock_guard lock(g_mutex);
        for (auto& [id, l] : g_links) {
            l.direct = false;
            l.last_state_rx = -100;
        }
    } else {
        g_announce_now = true;
    }
}

bool P2PEnabled() { return g_p2p_on; }

NetInfo GetNetInfo() {
    std::lock_guard lock(g_mutex);
    NetInfo info;
    info.p2p_on = g_p2p_on;
    info.connected = g_self != 0;
    info.server_rtt_ms = g_rtt_ms;
    {
        std::lock_guard udp_lock(g_udp_mutex);
        const SocketFd fd = g_udp.load(std::memory_order_relaxed);
        if (fd == kInvalidSocket) {
            info.nat = Nat::kUnavailable;
            return info;
        }
        sockaddr_in bound{};
        SockLen len = sizeof(bound);
        if (getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0) info.udp_port = ntohs(bound.sin_port);
    }
    const bool a = !g_stun_seen[0].empty(), b = !g_stun_seen[1].empty();
    const double waited = Now() - g_p2p_open_time;
    if (a && b) {
        info.nat = g_stun_seen[0] == g_stun_seen[1] ? Nat::kOpen : Nat::kSymmetric;
    } else if (a || b) {
        info.nat = waited > 10.0 ? Nat::kOpen : Nat::kTesting;
    } else {
        info.nat = waited > 10.0 ? Nat::kBlocked : Nat::kTesting;
    }
    for (const auto& [id, p] : g_peers) {
        if (id == g_self) continue;
        ++info.peers;
        auto it = g_links.find(id);
        info.direct += g_p2p_on && it != g_links.end() && it->second.direct;
    }
    return info;
}

void SendChat(const std::string& text) {
    const std::string clean = CleanChat(text);
    if (clean.empty()) return;
    std::lock_guard lock(g_mutex);
    if (g_commands.size() < 256) g_commands.push_back("s|!~c|" + clean);
    AddChat(g_self, g_name, clean, true);
}

std::vector<ChatLine> Chat() {
    std::lock_guard lock(g_mutex);
    return {g_chat.begin(), g_chat.end()};
}

unsigned ChatSeq() { return g_chat_seq.load(std::memory_order_relaxed); }

void PingPeer(int id) {
    std::lock_guard lock(g_mutex);
    PingResult& r = g_pings[id];
    r = PingResult{};
    r.started = Now();
    r.pending = true;
    char cmd[80];
    std::snprintf(cmd, sizeof(cmd), "s|!~q|%d|%u|%.4f", id, ++g_ping_seq, Now());
    if (g_commands.size() < 256) g_commands.push_back(cmd);
}

PingResult LastPing(int id) {
    std::lock_guard lock(g_mutex);
    auto it = g_pings.find(id);
    if (it == g_pings.end()) return {};
    PingResult r = it->second;
    r.valid = true;
    auto link = g_links.find(id);
    if (g_p2p_on && link != g_links.end() && link->second.direct) r.direct_ms = link->second.rtt_ms;
    if (r.pending && Now() - r.started > 4.0) r.pending = false;
    return r;
}

std::vector<std::pair<std::string, double>> LeftPlayers() {
    std::lock_guard lock(g_mutex);
    std::vector<std::pair<std::string, double>> out;
    for (const auto& [id, v] : g_left) out.push_back(v);
    return out;
}

double LatencySeconds(int peer, int their_server_rtt_ms) {
    {
        std::lock_guard lock(g_mutex);
        auto it = g_links.find(peer);
        if (g_p2p_on && it != g_links.end() && it->second.direct && it->second.rtt_ms > 0 &&
            Now() - it->second.last_state_rx < 1.5) {
            return it->second.rtt_ms * 0.5e-3;
        }
    }
    return (g_rtt_ms.load() + their_server_rtt_ms) * 0.5e-3;
}

// ---- 4.5.4: save da campanha do dono (HTTP no mesmo servidor da sala) ----
std::string SaveToken() {
    std::lock_guard lock(g_mutex);
    return g_save_token;
}

unsigned SaveNotice() { return g_save_notice; }

bool SaveTransfer(bool upload, const std::string& body, std::string* reply, std::string* error) {
    Url url;
    std::string room, token;
    {
        std::lock_guard lock(g_mutex);
        url = g_url;
        room = g_room;
        token = g_save_token;
    }
    if (url.host.empty() || room.empty() || token.empty()) {
        if (error) *error = "servidor sem suporte a save (atualize o servidor)";
        return false;
    }
    std::string encoded_room;
    for (const char c : room) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') encoded_room += c;
        else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", static_cast<unsigned char>(c));
            encoded_room += hex;
        }
    }
    const std::string path = "/save?room=" + encoded_room + "&t=" + token;
#ifdef _WIN32
    const std::wstring whost = Widen(url.host);
    const std::wstring wpath = Widen(path);
    bool ok = false;
    DWORD status = 0;
    HINTERNET session = WinHttpOpen(L"LegoDimensionsPC-MP/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"LegoDimensionsPC-MP/1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    }
    HINTERNET connect = session ? WinHttpConnect(session, whost.c_str(), url.port, 0) : nullptr;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, upload ? L"POST" : L"GET", wpath.c_str(), nullptr,
                                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                     url.secure ? WINHTTP_FLAG_SECURE : 0)
                                : nullptr;
    if (request) {
        WinHttpSetTimeouts(request, 10000, 10000, 30000, 60000);
        const void* data = upload ? body.data() : WINHTTP_NO_REQUEST_DATA;
        const DWORD size = upload ? static_cast<DWORD>(body.size()) : 0;
        if (WinHttpSendRequest(request, upload ? L"Content-Type: application/octet-stream\r\n" : WINHTTP_NO_ADDITIONAL_HEADERS,
                               upload ? static_cast<DWORD>(-1L) : 0, const_cast<void*>(data), size, size, 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            DWORD len = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                &status, &len, WINHTTP_NO_HEADER_INDEX);
            std::string out;
            for (;;) {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
                if (out.size() + available > 4u * 1024 * 1024) break;
                const size_t old = out.size();
                out.resize(old + available);
                DWORD got = 0;
                if (!WinHttpReadData(request, out.data() + old, available, &got)) break;
                out.resize(old + got);
            }
            ok = status == 200;
            if (ok && reply) *reply = std::move(out);
            if (!ok && error) *error = "servidor respondeu " + std::to_string(status) + ": " + out.substr(0, 80);
        } else if (error) {
            *error = "sem resposta do servidor (" + std::to_string(GetLastError()) + ")";
        }
    } else if (error) {
        *error = "nao consegui abrir a conexao";
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    return ok;
#elif defined(LD_HAS_CURL)
    const std::string full_url = std::string(url.secure ? "https://" : "http://") + url.host + ":" + std::to_string(url.port) + path;
    CURL* curl = curl_easy_init();
    if (!curl) {
        if (error) *error = "curl_easy_init falhou";
        return false;
    }
    std::string out;
    auto write_cb = +[](char* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
        auto* dst = static_cast<std::string*>(userdata);
        const size_t bytes = size * nmemb;
        if (dst->size() + bytes > 4u * 1024 * 1024) return 0;
        dst->append(ptr, bytes);
        return bytes;
    };
    curl_slist* headers = nullptr;
    curl_easy_setopt(curl, CURLOPT_URL, full_url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "LegoDimensionsPC-MP/1");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    if (upload) {
        headers = curl_slist_append(headers, "Content-Type: application/octet-stream");
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
    }
    const CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (headers) curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        if (error) *error = std::string("sem resposta do servidor (") + curl_easy_strerror(rc) + ")";
        return false;
    }
    if (status != 200) {
        if (error) *error = "servidor respondeu " + std::to_string(status) + ": " + out.substr(0, 80);
        return false;
    }
    if (reply) *reply = std::move(out);
    return true;
#else
    (void)upload; (void)body; (void)reply;
    if (error) *error = "compilado sem libcurl";
    return false;
#endif
}

} // namespace runtime::mp_net
