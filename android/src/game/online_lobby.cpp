// android: COOPERATIVE LAN between the waiting room and the level, on the windows of the local co-op: the characters with
// both players READY, then the game's own chapter and difficulty pages on the host. What those pages would load goes to
// both phones instead, and each profile begins or goes on by its own records, so each player keeps the weapons.
#include "online_lobby.h"
#include "online_area_destinations.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "common/lan_mode.h"
#include "core/log.h"
#include <atomic>
#include <cstring>
#include <iterator>
#include <strings.h>

bool DarkwatchCampaignReplayLan(const X86Context& ctx, uint8_t* base, uint32_t game, uint32_t profile);

namespace {
// chapter order of the campaign, as the profile's records count them (table 491890)
constexpr const char* kChapters[]{"WrongTrain", "M02_CanyonShoot", "M03_Cemetery", "M05_DevilsBelly", "M07_DWOutpost",
    "M09_TortureMaze", "M10_TradingPost", "Citadel_Launch", "M15_SplittingPaths", "M08_Regulator", "M17_Invasion",
    "M11_Hangtown", "M12_CitadelUnderAttack", "FallOfCitadel", "M19_RidetoDeadfall", "M20_PenetratingDeadfall", "GroundZero"};
// word: valid, difficulty, chapter, and the area from 1 when the last game goes on (0 = the chapter from its start)
constexpr uint32_t kValid = 0x80000000;
std::atomic<uint32_t> g_mine{0}, g_theirs{0};
// each phone's place in the lobby. The host's leads: characters open, then choosing the chapter
constexpr uint32_t kOpen = 1, kReady = 2, kChoosing = 4;
std::atomic<uint32_t> g_status{kValid}, g_peer_status{0};
std::atomic<int> g_wanted{-1}, g_character{0}, g_peer_character{0};
std::atomic<bool> g_host{false};

bool Span(const uint8_t* base, uint64_t at, uint32_t size) {
    if (base != kernel::g_base || !at || !size || at + size > (uint64_t(1) << 32)) return false;
    for (auto p = at & ~uint64_t(mem::kPage - 1); p < at + size; p += mem::kPage)
        if (!mem::IsCommitted(uint32_t(p))) return false;
    return true;
}
uint32_t Word(const uint8_t* base, uint64_t at) {
    uint32_t value = 0;
    if (Span(base, at, 4)) std::memcpy(&value, base + at, 4);
    return value;
}
unsigned Records(const uint8_t* base, uint32_t profile, uint32_t& data) {
    const unsigned count = Word(base, uint64_t(profile) + 0x5C) & 0xFFFF;
    data = Word(base, uint64_t(profile) + 0x60);
    return count && count < 256 && Span(base, data, count * 0x14) ? count : 0;
}
uint32_t AreaOf(const uint8_t* base, uint32_t ref, const char* level) {
    const auto text = Word(base, ref);
    if (!text || !Span(base, uint64_t(text) + 2, 32)) return 0;
    for (unsigned i = 0; i < std::size(kOnlineAreas); ++i)
        if (!strcasecmp(level, kOnlineAreas[i].level) &&
            !strncasecmp(reinterpret_cast<const char*>(base) + text + 2, kOnlineAreas[i].slot, 32)) return i + 1;
    return 0;
}
}

uint32_t DarkwatchOnlineLobbyWord() { return g_mine.load(); }
void DarkwatchOnlineLobbyReset() { g_mine = 0; g_theirs = 0; g_status = kValid; g_peer_status = 0; g_wanted = -1; }
void DarkwatchOnlineLobbyReceive(uint32_t word, unsigned ordinal) {
    if (!(word & kValid) || ((word >> 8) & 0xFF) >= std::size(kChapters) || (word & 0xFF) > std::size(kOnlineAreas)) return;
    if (g_theirs.exchange(word) != word) LOGI("lan: %s %08X", ordinal ? "the host chose" : "the client took", word);
    if (ordinal) g_mine = word;  // the client's answer is the host's word itself
}
uint32_t DarkwatchOnlineLobbyStatus() { return g_status.load(); }
void DarkwatchOnlineLobbyStatusReceive(uint32_t word, unsigned ordinal) {
    if (!(word & kValid)) return;
    const auto before = g_peer_status.exchange(word);
    g_host = !ordinal;
    // the host came back from the chapters, or closed the characters: READY has to be given again
    if (ordinal && ((before & ~word) & (kChoosing | kOpen))) g_status &= ~kReady;
}
void DarkwatchOnlineLobbyCharacters(uint32_t mine, uint32_t theirs) {
    g_character = int(mine); if (theirs != ~0u) g_peer_character = int(theirs);
}
int DarkwatchOnlineLobbyWantedCharacter() { return g_wanted.exchange(-1); }

DarkwatchLanLobby DarkwatchLanGetLobby() {
    const auto mine = g_status.load(), theirs = g_peer_status.load();
    const auto host = g_host.load() ? mine : theirs;
    DarkwatchLanLobby out;
    out.open = host & kOpen; out.choosing = host & kChoosing;
    out.ready = mine & kReady; out.peer_ready = theirs & kReady;
    out.character = g_character; out.peer_character = g_peer_character;
    return out;
}
void DarkwatchLanLobbyOpen(bool open) { g_host = true; if (open) g_status |= kOpen; else g_status &= ~(kOpen | kReady | kChoosing); }
void DarkwatchLanLobbyReady(bool ready) { if (ready) g_status |= kReady; else g_status &= ~kReady; }
void DarkwatchLanLobbyChoosing(bool choosing) { if (choosing) g_status |= kChoosing; else g_status &= ~(kChoosing | kReady); }
void DarkwatchLanLobbyCharacter(int character) { g_wanted = character; g_character = character; }
bool DarkwatchOnlineLobbyAgreed() { return g_mine.load() && g_mine.load() == g_theirs.load(); }

bool DarkwatchOnlineLobbyTake(const X86Context& ctx, uint8_t* base) {
    int phase; unsigned members; bool loading, failed;
    DarkwatchLanStatus(phase, members, loading, failed);
    // only for a session still waiting: single player and the local co-op load their level from the same page
    if (!(g_status.load() & kChoosing) || phase != 5 || members < 2 || loading || failed) return false;
    const auto game = Word(base, 0x4AC9A0), ref = Word(base, uint64_t(ctx.esp) + 4);
    const auto text = Word(base, ref);
    const auto difficulty = Word(base, uint64_t(game) + 0x14);
    if (!text || !Span(base, uint64_t(text) + 2, 32) || difficulty > 3) return false;
    for (unsigned i = 0; i < std::size(kChapters); ++i) {
        if (strncasecmp(reinterpret_cast<const char*>(base) + text + 2, kChapters[i], 32)) continue;
        const auto area = AreaOf(base, Word(base, uint64_t(ctx.esp) + 8), kChapters[i]);
        g_mine = kValid | difficulty << 16 | i << 8 | area;
        LOGI("lan: the host's pages chose %s area %u difficulty %u", kChapters[i], area, difficulty);
        DarkwatchLanRequestStart();
        return true;
    }
    return false;
}
unsigned DarkwatchOnlineLobbyPages(const uint8_t* base) { return Word(base, uint64_t(Word(base, 0x4AD664)) + 8); }
bool DarkwatchOnlineLobbyPage(uint8_t* base, LobbyPage what) {
    auto* thread = kernel::Current();
    if (base != kernel::g_base || !thread || !thread->ctx || thread->ctx->esp < 0x4000 ||
        !Span(base, thread->ctx->esp - 0x4000, 0x4000)) return false;
    // one page change at a time: the frontend still fades between two pages while these are set (E4B3E)
    const auto front = Word(base, 0x4AD664);
    if (!front || Word(base, uint64_t(front) + 0x5C) || Word(base, uint64_t(front) + 0x60)) return false;
    auto call = *thread->ctx; const auto refs = call.esp - 0x100; call.esp -= 0x200;
    if (what != LobbyPage::Close) {
        std::memset(base + refs, 0, 8);
        call.ecx = refs; kernel::CallGuest(call, 0x138FA, {what == LobbyPage::Main ? 0x429728u : 0x4297B0u});  // "main" or "chapter_select", as after both READY (E76C6)
        kernel::CallGuest(call, 0xE4BDD, {refs, refs + 4});
        call.ecx = refs; kernel::CallGuest(call, 0x11C1A, {});
        call.ecx = refs + 4; kernel::CallGuest(call, 0x11C1A, {});
    } else if (DarkwatchOnlineLobbyPages(base) < 2) return false;
    else kernel::CallGuest(call, 0xE4D03, {});  // the page on top closes, as by its own BACK
    return true;
}

bool DarkwatchOnlineLobbyApply(const X86Context& ctx, uint8_t* base, uint32_t game, uint32_t profile,
                               const char*& level, const char*& slot) {
    const auto word = g_mine.load();
    if (!(word & kValid) || ctx.esp < 0x4000 || !Span(base, ctx.esp - 0x4000, 0x4000) || !Span(base, profile, 0x6C)) return false;
    const auto chapter = (word >> 8) & 0xFF, area = word & 0xFF, difficulty = (word >> 16) & 3;
    level = kChapters[chapter];
    slot = area ? kOnlineAreas[area - 1].slot : "";
    std::memcpy(base + game + 0x14, &difficulty, 4);
    uint32_t data = 0;
    const auto count = Records(base, profile, data);
    unsigned at = count;
    for (unsigned i = 0; i < count; ++i) if (Word(base, data + i * 0x14) == chapter) at = i;
    auto call = ctx; call.esp -= 0x200;
    const char* how = "kept";
    if (at == count) {
        // a chapter this profile has not reached: its record starts with what the last one carried
        if (count || chapter) { call.ecx = profile + 0x5C; kernel::CallGuest(call, 0xFBE00, {chapter}); how = "added"; }
    } else if (!area) {
        // from its start: the original restart, which drops the later chapters; the copy made here keeps them saved
        if (at + 1 < count && !DarkwatchCampaignReplayLan(ctx, base, game, profile)) return false;
        call.ecx = profile; kernel::CallGuest(call, 0xCA907, {at}); how = "restarted";
    }
    LOGI("lan: starting %s %s, difficulty %u; record %u of %u %s", level, area ? slot : "(start)", difficulty, at, count, how);
    return true;
}
