// android: performance telemetry for optimization work. Every 5 s the log gets one `perf:` line
// (frame pacing, process cpu, memory, device) and one `perf: threads` line (the busiest threads),
// so a session log shows where the cpu and the ram go and when the device throttles.
#include "host.h"
#include "core/log.h"
#include <dirent.h>
#include <sched.h>
#include <malloc.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace perf {
namespace {
using clock = std::chrono::steady_clock;
std::atomic<uint32_t> g_frames{0}, g_hitch33{0}, g_hitch50{0}, g_max_us{0};
std::atomic<uint64_t> g_sum_us{0};
clock::time_point g_last{};

bool ReadFile(const char* path, char* out, size_t size) {
    FILE* f = std::fopen(path, "re");
    if (!f) return false;
    const size_t n = std::fread(out, 1, size - 1, f);
    std::fclose(f);
    out[n] = 0;
    return n > 0;
}
// utime+stime in clock ticks, fields 14 and 15 of /proc/.../stat, after the ')' of the name
uint64_t CpuTicks(const char* stat) {
    const char* p = std::strrchr(stat, ')');
    if (!p) return 0;
    unsigned long long utime = 0, stime = 0;
    // after ')': state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime
    if (std::sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) != 2) return 0;
    return utime + stime;
}
uint64_t StatusKb(const char* status, const char* key) {
    const char* p = std::strstr(status, key);
    return p ? std::strtoull(p + std::strlen(key), nullptr, 10) : 0;
}
struct ThreadSample { std::string name; uint64_t ticks = 0; };

// the fastest cluster: the cpus of the frequency policy with the highest max clock, and the next one too when
// that one is a lone prime core (two busy threads, two fast cores at least)
cpu_set_t FastCores(std::string& text) {
    struct Policy { uint64_t max = 0; std::vector<int> cpus; };
    std::vector<Policy> policies;
    char buf[256];
    if (DIR* d = opendir("/sys/devices/system/cpu/cpufreq")) {
        while (dirent* e = readdir(d)) {
            if (std::strncmp(e->d_name, "policy", 6)) continue;
            char path[160];
            Policy p;
            std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpufreq/%s/cpuinfo_max_freq", e->d_name);
            if (ReadFile(path, buf, sizeof(buf))) p.max = std::strtoull(buf, nullptr, 10);
            std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpufreq/%s/related_cpus", e->d_name);
            if (ReadFile(path, buf, sizeof(buf)))
                for (char* t = std::strtok(buf, " \n"); t; t = std::strtok(nullptr, " \n")) p.cpus.push_back(std::atoi(t));
            if (p.max && !p.cpus.empty()) policies.push_back(p);
        }
        closedir(d);
    }
    std::sort(policies.begin(), policies.end(), [](const Policy& a, const Policy& b) { return a.max > b.max; });
    cpu_set_t set;
    CPU_ZERO(&set);
    size_t count = 0;
    for (size_t i = 0; i < policies.size() && (i == 0 || count < 2); i++)
        for (int c : policies[i].cpus) { CPU_SET(c, &set); count++; text += (text.empty() ? "" : ",") + std::to_string(c); }
    // one cluster only, or nothing readable: the whole device, no pinning
    if (policies.size() < 2) CPU_ZERO(&set);
    return set;
}

// the hottest cpu/soc sensor, in degrees; some vendors close /sys/class/thermal to apps, then nothing
double CpuTemperature() {
    double best = 0;
    char type[64], value[32], path[96];
    for (int i = 0; i < 64; i++) {
        std::snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/type", i);
        if (!ReadFile(path, type, sizeof(type))) { if (i > 8) break; continue; }
        if (!std::strstr(type, "cpu") && !std::strstr(type, "soc") && !std::strstr(type, "tsens") &&
            !std::strstr(type, "mtktscpu") && !std::strstr(type, "ap")) continue;
        std::snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/temp", i);
        if (!ReadFile(path, value, sizeof(value))) continue;
        double t = std::atof(value);
        if (t > 1000) t /= 1000;  // millidegrees on most kernels
        if (t > best && t < 150) best = t;
    }
    return best;
}

void Run() {
    const long hz = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
    const int cores = int(std::max(1L, sysconf(_SC_NPROCESSORS_CONF)));
    std::map<int, ThreadSample> previous;
    std::string fast_text;
    const cpu_set_t fast = FastCores(fast_text);
    // off: tested on a 2+6 core phone (v3.9.1), pinning the two busiest threads to the fast pair heated that
    // cluster into a lower clock (2050 -> 1670 MHz) and tripled the 50 ms hitches; the scheduler does better.
    // The fast cluster is still logged, for a later test on other phones.
    const bool pin = false && CPU_COUNT(&fast) > 0;
    cpu_set_t all;
    CPU_ZERO(&all);
    for (int c = 0; c < cores; c++) CPU_SET(c, &all);
    std::vector<int> pinned;
    LOGI("perf: fast cores %s (no pinning)", fast_text.empty() ? "unknown" : fast_text.c_str());
    uint64_t previous_process = 0;
    auto previous_time = clock::now();
    char buf[4096];
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        const auto now = clock::now();
        const double wall = std::chrono::duration<double>(now - previous_time).count();
        previous_time = now;

        // frame pacing since the last line
        const uint32_t frames = g_frames.exchange(0), h33 = g_hitch33.exchange(0), h50 = g_hitch50.exchange(0);
        const uint32_t max_us = g_max_us.exchange(0);
        const uint64_t sum_us = g_sum_us.exchange(0);

        // process cpu: 100% is one full core
        uint64_t process = ReadFile("/proc/self/stat", buf, sizeof(buf)) ? CpuTicks(buf) : 0;
        const double cpu = previous_process && wall > 0 ? 100.0 * double(process - previous_process) / hz / wall : 0;
        previous_process = process;

        // memory: the process, its heap and the device
        uint64_t rss = 0, hwm = 0, anon = 0, file = 0, swap = 0, threads = 0;
        if (ReadFile("/proc/self/status", buf, sizeof(buf))) {
            rss = StatusKb(buf, "VmRSS:"); hwm = StatusKb(buf, "VmHWM:");
            anon = StatusKb(buf, "RssAnon:"); file = StatusKb(buf, "RssFile:");
            swap = StatusKb(buf, "VmSwap:"); threads = StatusKb(buf, "Threads:");
        }
        const struct mallinfo mi = mallinfo();
        uint64_t total = 0, avail = 0;
        if (ReadFile("/proc/meminfo", buf, sizeof(buf))) {
            total = StatusKb(buf, "MemTotal:"); avail = StatusKb(buf, "MemAvailable:");
        }
        double temp = CpuTemperature();
        if (!temp && ReadFile("/sys/class/power_supply/battery/temp", buf, sizeof(buf))) temp = std::atof(buf) / 10.0;

        // cpu clusters: the current clock of each frequency policy, to see throttling
        std::string freqs;
        if (DIR* d = opendir("/sys/devices/system/cpu/cpufreq")) {
            std::vector<std::string> names;
            while (dirent* e = readdir(d)) if (!std::strncmp(e->d_name, "policy", 6)) names.push_back(e->d_name);
            closedir(d);
            std::sort(names.begin(), names.end());
            for (const auto& n : names) {
                char path[128];
                std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpufreq/%s/scaling_cur_freq", n.c_str());
                if (ReadFile(path, buf, sizeof(buf)))
                    freqs += " " + n.substr(6) + "=" + std::to_string(std::strtoull(buf, nullptr, 10) / 1000) + "MHz";
            }
        }
        LOGI("perf: fps=%.1f ft_avg=%.1fms ft_max=%.1fms hitch33=%u hitch50=%u cpu=%.0f%% cores=%d threads=%llu "
             "rss=%lluMB hwm=%lluMB anon=%lluMB file=%lluMB swap=%lluMB heap=%zuMB free_heap=%zuMB "
             "dev_avail=%lluMB/%lluMB temp=%.1fC freq:%s",
             wall > 0 ? frames / wall : 0.0, frames ? sum_us / 1000.0 / frames : 0.0, max_us / 1000.0, h33, h50,
             cpu, cores, (unsigned long long)threads,
             (unsigned long long)(rss / 1024), (unsigned long long)(hwm / 1024), (unsigned long long)(anon / 1024),
             (unsigned long long)(file / 1024), (unsigned long long)(swap / 1024),
             size_t(mi.uordblks) >> 20, size_t(mi.fordblks) >> 20,
             (unsigned long long)(avail / 1024), (unsigned long long)(total / 1024), temp, freqs.c_str());

        // the busiest threads: name(tid)=% of one core
        std::map<int, ThreadSample> current;
        if (DIR* d = opendir("/proc/self/task")) {
            while (dirent* e = readdir(d)) {
                const int tid = std::atoi(e->d_name);
                if (tid <= 0) continue;
                char path[64];
                std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
                if (!ReadFile(path, buf, sizeof(buf))) continue;
                ThreadSample t;
                t.ticks = CpuTicks(buf);
                if (const char* a = std::strchr(buf, '(')) if (const char* b = std::strrchr(buf, ')')) t.name.assign(a + 1, b);
                current[tid] = t;
            }
            closedir(d);
        }
        std::vector<std::pair<double, int>> busy;
        for (const auto& [tid, t] : current) {
            auto it = previous.find(tid);
            if (it == previous.end() || wall <= 0) continue;
            busy.push_back({100.0 * double(t.ticks - it->second.ticks) / hz / wall, tid});
        }
        std::sort(busy.rbegin(), busy.rend());
        std::string top;
        for (size_t i = 0; i < busy.size() && i < 8; i++) {
            if (busy[i].first < 1) break;
            char item[64];
            std::snprintf(item, sizeof(item), " %s(%d)=%.0f%%", current[busy[i].second].name.c_str(), busy[i].second, busy[i].first);
            top += item;
        }
        if (!top.empty()) LOGI("perf: threads%s", top.c_str());

        // the two busiest threads (40% of a core or more) run on the fast cluster only: the scheduler otherwise
        // leaves them on little cores at a low clock, which is where the frame time goes on mid-range phones
        if (pin) {
            std::vector<int> want;
            for (size_t i = 0; i < busy.size() && want.size() < 2; i++)
                if (busy[i].first >= 40) want.push_back(busy[i].second);
            std::sort(want.begin(), want.end());
            if (!want.empty() && want != pinned) {
                for (int tid : pinned)
                    if (!std::binary_search(want.begin(), want.end(), tid) && current.count(tid))
                        sched_setaffinity(tid, sizeof(all), &all);
                std::string list;
                for (int tid : want) {
                    const bool ok = sched_setaffinity(tid, sizeof(fast), &fast) == 0;
                    list += " " + current[tid].name + "(" + std::to_string(tid) + ")" + (ok ? "" : "=denied");
                }
                LOGI("perf: pinned to cores %s:%s", fast_text.c_str(), list.c_str());
                pinned = want;
            }
        }
        previous = std::move(current);
    }
}
}  // namespace

void Frame() {
    const auto now = clock::now();
    if (g_last != clock::time_point{}) {
        const auto us = uint32_t(std::min<int64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(now - g_last).count(), 10'000'000));
        g_sum_us += us;
        if (us > 33'400) g_hitch33++;
        if (us > 50'000) g_hitch50++;
        uint32_t m = g_max_us.load();
        while (us > m && !g_max_us.compare_exchange_weak(m, us)) {}
    }
    g_last = now;
    g_frames++;
}

void Start() {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(Run).detach(); });
}
}  // namespace perf
