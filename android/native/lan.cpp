// android: shared-storage logs and the local address for COOPERATIVE LAN
#include "common/lan_mode.h"
#include "app/app.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <cstdio>
#include <system_error>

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
}  // namespace darkwatch::lan
