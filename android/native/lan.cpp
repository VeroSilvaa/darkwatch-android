// android: shared-storage logs and the local address for COOPERATIVE LAN
#include "common/lan_mode.h"
#include "app/app.h"
#include "core/log.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <cerrno>
#include <cstdio>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <system_error>
#include <thread>

namespace darkwatch::lan {
std::filesystem::path LogDir() {
    static const std::filesystem::path dir = [] {
        std::error_code ec;
        const std::filesystem::path shared = "/storage/emulated/0/Darkwatch/logs";
        std::filesystem::create_directories(shared, ec);
        if (!ec && std::filesystem::is_directory(shared, ec)) {
            const auto probe = shared / ".write";
            if (FILE* f = std::fopen(probe.c_str(), "wb")) {
                std::fclose(f);
                std::filesystem::remove(probe, ec);
                return shared;
            }
        }
        return app::ExeDir() / "logs";
    }();
    return dir;
}

std::string LocalIp() {
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return {};
    std::string found, fallback;
    for (ifaddrs* i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        const uint32_t a = ntohl(reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr);
        if ((a >> 24) == 127) continue;
        char text[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr, text, sizeof(text));
        // wlan first: mobile data has an address too, which no one on the Wi-Fi can reach
        const bool lan = (a >> 24) == 10 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8;
        if (lan && i->ifa_name && std::string(i->ifa_name).rfind("wlan", 0) == 0) { found = text; break; }
        if (lan && fallback.empty()) fallback = text;
    }
    freeifaddrs(list);
    return found.empty() ? fallback : found;
}

namespace {
constexpr uint16_t kBeaconPort = 9157;
constexpr char kBeaconTag[] = "DWLAN1\n";
using Clock = std::chrono::steady_clock;
std::mutex g_mutex;
std::string g_name;
struct Seen { Host host; Clock::time_point at; };
std::vector<Seen> g_seen;
std::atomic<bool> g_advertise{false}, g_search{false};
std::atomic<int> g_advertise_threads{0}, g_search_threads{0};

// one socket on the beacon port for both roles; a broadcast reaches a phone in Wi-Fi power save
// only now and then, so the search also asks every address of the /24 directly and the host answers
int BeaconSocket() {
    const int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return -1;
    int yes = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    ::setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    timeval wait{0, 100000};
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(kBeaconPort);
    at.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(s, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0) { ::close(s); return -1; }
    return s;
}
void SendTo(int s, const std::string& packet, uint32_t address) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(kBeaconPort);
    to.sin_addr.s_addr = htonl(address);
    ::sendto(s, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
}
uint32_t SelfAddress() {
    in_addr a{};
    const auto text = LocalIp();
    return !text.empty() && inet_pton(AF_INET, text.c_str(), &a) == 1 ? ntohl(a.s_addr) : 0;
}
constexpr char kQueryTag[] = "DWLAN1?";

void AdvertiseLoop() {
    const int s = BeaconSocket();
    if (s < 0) { LOGW("lan: beacon socket failed (%d)", errno); --g_advertise_threads; return; }
    auto last = Clock::now() - std::chrono::seconds(2);
    char buffer[64];
    while (g_advertise.load()) {
        std::string name;
        { std::lock_guard lock(g_mutex); name = g_name; }
        const std::string beacon = kBeaconTag + name;
        if (!name.empty() && Clock::now() - last >= std::chrono::seconds(1)) {
            last = Clock::now();
            SendTo(s, beacon, INADDR_BROADCAST);
            if (const auto self = SelfAddress()) SendTo(s, beacon, self | 0xFF);
        }
        sockaddr_in from{};
        socklen_t length = sizeof(from);
        const auto n = ::recvfrom(s, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &length);
        // a search asking directly: answer it the same way
        if (n >= int(sizeof(kQueryTag) - 1) && !std::memcmp(buffer, kQueryTag, sizeof(kQueryTag) - 1) && !name.empty()) {
            ::sendto(s, beacon.data(), beacon.size(), 0, reinterpret_cast<sockaddr*>(&from), sizeof(from));
            char ip[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
            SetPeer(ip);
        }
    }
    ::close(s);
    --g_advertise_threads;
}
void SearchLoop() {
    const int s = BeaconSocket();
    if (s < 0) { LOGW("lan: search socket failed (%d)", errno); --g_search_threads; return; }
    const auto self = SelfAddress();
    LOGI("lan: searching for hosts");
    char ip_self[INET_ADDRSTRLEN] = {};
    { in_addr a{htonl(self)}; inet_ntop(AF_INET, &a, ip_self, sizeof(ip_self)); }
    auto last = Clock::now() - std::chrono::seconds(3);
    char buffer[128];
    while (g_search.load()) {
        if (self && Clock::now() - last >= std::chrono::seconds(2)) {
            last = Clock::now();
            const std::string query = kQueryTag;
            SendTo(s, query, INADDR_BROADCAST);
            for (uint32_t host = 1; host < 255; ++host)
                if ((self & 0xFF) != host) SendTo(s, query, (self & ~0xFFu) | host);
        }
        sockaddr_in from{};
        socklen_t length = sizeof(from);
        const auto n = ::recvfrom(s, buffer, sizeof(buffer) - 1, 0, reinterpret_cast<sockaddr*>(&from), &length);
        if (n <= 0) continue;
        buffer[n] = 0;
        const size_t tag = sizeof(kBeaconTag) - 1;
        if (size_t(n) <= tag || std::memcmp(buffer, kBeaconTag, tag)) continue;
        char ip[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        if (!std::strcmp(ip_self, ip)) continue;
        std::string name(buffer + tag);
        for (auto& c : name) if (c < 32 || c > 126) c = '?';
        if (name.size() > 15) name.resize(15);
        std::lock_guard lock(g_mutex);
        bool known = false;
        for (auto& seen : g_seen) if (seen.host.ip == ip) { seen.host.name = name; seen.at = Clock::now(); known = true; }
        if (!known && g_seen.size() < 8) { g_seen.push_back({{ip, name}, Clock::now()}); LOGI("lan: host found %s '%s'", ip, name.c_str()); }
    }
    ::close(s);
    --g_search_threads;
}
constexpr uint16_t kSignalPort = 9158;
constexpr char kSkipTag[] = "DWLAN1!skip";
std::string g_peer;
std::atomic<bool> g_signals{false};
std::atomic<int> g_signal_threads{0};
std::atomic<int64_t> g_remote_skip{0};
int64_t NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }
void SignalLoop() {
    const int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) { --g_signal_threads; return; }
    int yes = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    timeval wait{0, 200000};
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(kSignalPort);
    at.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(s, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0) {
        LOGW("lan: signal socket bind failed (%d)", errno); ::close(s); --g_signal_threads; return;
    }
    char buffer[32];
    while (g_signals.load()) {
        sockaddr_in from{};
        socklen_t length = sizeof(from);
        const auto n = ::recvfrom(s, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from), &length);
        if (n == int(sizeof(kSkipTag) - 1) && !std::memcmp(buffer, kSkipTag, n)) {
            char ip[INET_ADDRSTRLEN] = {};
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
            if (LocalIp() == ip) continue;
            const auto previous = g_remote_skip.exchange(NowMs());
            if (NowMs() - previous > 1000) LOGI("lan: the other player skipped (%s)", ip);
        }
    }
    ::close(s);
    --g_signal_threads;
}
}  // namespace

void Advertise(bool on) {
    g_advertise = on;
    if (on && g_advertise_threads.load() == 0) { ++g_advertise_threads; std::thread(AdvertiseLoop).detach(); }
}
void SetAdvertisedName(const std::string& name) { std::lock_guard lock(g_mutex); g_name = name; }
void Search(bool on) {
    g_search = on;
    if (!on) { std::lock_guard lock(g_mutex); g_seen.clear(); return; }
    if (g_search_threads.load() == 0) { ++g_search_threads; std::thread(SearchLoop).detach(); }
}
void SetPeer(const std::string& ip) {
    std::lock_guard lock(g_mutex);
    if (g_peer != ip) { g_peer = ip; LOGI("lan: peer address %s", ip.c_str()); }
}
void Signals(bool on) {
    g_signals = on;
    if (on) { g_remote_skip = 0; if (g_signal_threads.load() == 0) { ++g_signal_threads; std::thread(SignalLoop).detach(); } }
}
void SendSkip() {
    std::string peer;
    { std::lock_guard lock(g_mutex); peer = g_peer; }
    const int s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return;
    int yes = 1;
    ::setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(kSignalPort);
    in_addr direct{};
    const bool known = !peer.empty() && inet_pton(AF_INET, peer.c_str(), &direct) == 1;
    // a few copies: one lost datagram must not leave the other screen in the movie
    for (int i = 0; i < 3; ++i) {
        if (known) { to.sin_addr = direct; ::sendto(s, kSkipTag, sizeof(kSkipTag) - 1, 0, reinterpret_cast<sockaddr*>(&to), sizeof(to)); }
        to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        ::sendto(s, kSkipTag, sizeof(kSkipTag) - 1, 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
    }
    ::close(s);
    LOGI("lan: skip sent to %s", known ? peer.c_str() : "broadcast only");
}
bool TakeRemoteSkip() {
    const auto at = g_remote_skip.load();
    if (!at || NowMs() - at > 3000) return false;
    g_remote_skip = 0;
    return true;
}
std::vector<Host> Hosts() {
    std::lock_guard lock(g_mutex);
    std::vector<Host> out;
    const auto now = Clock::now();
    std::erase_if(g_seen, [&](const Seen& seen) { return now - seen.at > std::chrono::seconds(6); });
    for (const auto& seen : g_seen) out.push_back(seen.host);
    return out;
}
}  // namespace darkwatch::lan
