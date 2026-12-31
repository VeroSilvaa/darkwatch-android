// android: an automatic screenshot every 30 s, for bug reports read over ftp. The backend copies the game's
// frame (before the screen filters) into host memory; this encodes it on its own thread, scaled to the
// screen's shape at up to 720 lines, as a PNG in /storage/emulated/0/Darkwatch/screenshots.
#include "host.h"
#include "common/lan_mode.h"
#include "common/debug_tools.h"
#include "app/app.h"
#include "core/log.h"
#include <zlib.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <thread>
#include <vector>

namespace shot {
namespace {
void Be32(std::vector<uint8_t>& o, uint32_t v) {
    for (int i = 3; i >= 0; i--) o.push_back(uint8_t(v >> (i * 8)));
}
void Chunk(std::vector<uint8_t>& png, const char* type, const std::vector<uint8_t>& data) {
    Be32(png, uint32_t(data.size()));
    const size_t start = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    Be32(png, uint32_t(crc32(0, png.data() + start, uInt(png.size() - start))));
}
std::filesystem::path Dir() {
    const auto logs = darkwatch::lan::LogDir();
    std::error_code ec;
    auto dir = logs.parent_path() / "screenshots";
    std::filesystem::create_directories(dir, ec);
    return dir;
}
void Encode(std::vector<uint8_t> pixels, uint32_t w, uint32_t h, bool bgra, float aspect, double seconds) {
    // a file "noshots" beside the logs folder turns them off (long emulator tests filled the disk with them)
    std::error_code none;
    if (kDebugTools && std::filesystem::exists(darkwatch::lan::LogDir().parent_path() / "noshots", none)) return;
    // the frame as the screen shows it: the game's picture stretched to the output's shape
    const uint32_t oh = std::min<uint32_t>(h, 720);
    const uint32_t ow = std::max<uint32_t>(1, uint32_t(float(oh) * aspect + 0.5f));
    std::vector<uint8_t> raw;
    raw.reserve(size_t(ow * 3 + 1) * oh);
    for (uint32_t y = 0; y < oh; y++) {
        raw.push_back(0);  // filter: none
        const uint32_t sy = uint32_t((uint64_t(y) * h) / oh);
        for (uint32_t x = 0; x < ow; x++) {
            const uint32_t sx = uint32_t((uint64_t(x) * w) / ow);
            const uint8_t* p = &pixels[(size_t(sy) * w + sx) * 4];
            raw.push_back(bgra ? p[2] : p[0]);
            raw.push_back(p[1]);
            raw.push_back(bgra ? p[0] : p[2]);
        }
    }
    uLongf zsize = compressBound(uLong(raw.size()));
    std::vector<uint8_t> z(zsize);
    if (compress2(z.data(), &zsize, raw.data(), uLong(raw.size()), 6) != Z_OK) return;
    z.resize(zsize);
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    Be32(ihdr, ow); Be32(ihdr, oh);
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});  // 8 bits, rgb
    Chunk(png, "IHDR", ihdr);
    Chunk(png, "IDAT", z);
    Chunk(png, "IEND", {});
    std::time_t now = std::time(nullptr);
    char name[64];
    std::strftime(name, sizeof(name), "shot_%Y%m%d_%H%M%S", std::localtime(&now));
    const auto path = Dir() / (std::string(name) + "_t" + std::to_string(int(seconds)) + ".png");
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(png.data(), 1, png.size(), f);
        std::fclose(f);
        LOGI("shot: %s %ux%u (frame %ux%u)", path.filename().c_str(), ow, oh, w, h);
    }
}
}  // namespace

// android: game code asks for a picture at a moment worth seeing (co-op trace: cinematics, teleports ...)
std::atomic<bool> g_requested{false};
bool TakeRequest() { return g_requested.exchange(false); }

void Save(std::vector<uint8_t> pixels, uint32_t w, uint32_t h, bool bgra, float aspect) {
    static const auto start = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::thread(Encode, std::move(pixels), w, h, bgra, aspect, t).detach();
}
}  // namespace shot
void DarkwatchRequestShot() { shot::g_requested = true; }
