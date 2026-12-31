#include "online_area_travel.h"
#include "online_area_destinations.h"
#include "online_lobby.h"
#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "common/lan_mode.h"

#ifndef XBE_RELEASE
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <iterator>
#include <string>

extern bool DarkwatchOnlineCharacterContext(const X86Context&, const uint8_t*, uint32_t, uint32_t);
extern bool DarkwatchOnlineCampaignReady(const X86Context&, const uint8_t*);
extern bool DarkwatchOnlineStoryDrained();
extern void DarkwatchLanChapter(std::string& level, std::string& slot);
extern void DarkwatchOnlineEventRecord(const char*, uint32_t, uint32_t, uint32_t);
X86_EXTERN_FUNC(__imp__sub_000C58BB);
X86_EXTERN_FUNC(__imp__sub_00104BF0);

namespace {
using Clock = std::chrono::steady_clock;
struct Travel {
    uint32_t session = 0, game = 0, generation = 0, phase = 0, destination = 0, peer_phase = 0, written = 0;
    unsigned ordinal = 0;
    bool requested = false, applied = false;
    Clock::time_point started{}, sent{};
};
Travel travel;
// client: an exit only this phone's level asked for (a volume with no use limit stays on the phone that entered it)
struct Want { uint32_t destination = 0, generation = 0; Clock::time_point at{}; } want;
bool replay = false;
constexpr uint32_t kChapter = 0x100, kDropWeapons = 0x200, kIndex = 0xFF;
bool ValidDestination(uint32_t value) {
    const auto index = value & kIndex;
    if (!index || index > std::size(kOnlineAreas) || value & ~(kIndex | kChapter | kDropWeapons)) return false;
    if (!(value & kChapter)) return !(value & kDropWeapons);
    return index == 1 || std::strcmp(kOnlineAreas[index - 1].level, kOnlineAreas[index - 2].level);
}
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
bool Equals(const uint8_t* base, uint32_t ref, const char* text) {
    const auto token = Word(base, ref);
    const auto n = std::strlen(text) + 1;
    return token && Span(base, uint64_t(token) + 2, uint32_t(n)) && !strncasecmp(reinterpret_cast<const char*>(base) + token + 2, text, n);  // the scripts mix cases (M19_RideToDeadfall)
}
bool Context(const X86Context& ctx, const uint8_t* base) {
    return travel.session && DarkwatchOnlineCharacterContext(ctx, base, travel.game, travel.session);
}
[[noreturn]] void Failed(unsigned reason) {
    DarkwatchOnlineEventRecord("campaign-area-failed", reason, travel.generation, travel.phase);
    std::fputs("Private online area handoff failed; see the diagnostic trace.\n", stderr);
    std::fflush(stderr);
    DarkwatchLanStopped("area", reason);
}
void Phase(uint32_t phase) {
    travel.phase = phase; travel.sent = {};
    DarkwatchOnlineEventRecord("campaign-area-phase", travel.generation, phase, travel.destination);
}
void Request(uint32_t destination) {
    if (!travel.ordinal) {
        if (travel.requested && !travel.applied) {
            // the first one asked for stands: on one console the level is gone by the time its script asks for another
            // (FallOfCitadel_A: its second area, then the end of the level), over LAN it waits for the other phone
            if (destination != travel.destination)
                DarkwatchOnlineEventRecord("campaign-area-second-request-ignored", destination, travel.generation, travel.destination);
        } else {
            if (travel.generation == ~0u) Failed(6);
            ++travel.generation; travel.destination = destination; travel.peer_phase = travel.written = 0;
            travel.requested = true; travel.applied = false; travel.started = Clock::now(); Phase(1);
        }
    } else {
        DarkwatchOnlineEventRecord("campaign-area-await-host", destination, travel.generation, travel.phase);
        if (!want.destination || want.generation != travel.generation) want = {destination, travel.generation, Clock::now()};
    }
}
void Load(const X86Context& ctx, uint8_t* base) {
    const auto& destination = kOnlineAreas[(travel.destination & kIndex) - 1];
    const bool chapter = travel.destination & kChapter;
    const auto loader = Word(base, 0x4ACFBC);
    if (ctx.esp < 2048 || !Span(base, ctx.esp - 2048, 2048) || !Span(base, loader, 0x74) ||
        Word(base, loader + 8) != 5 || (!chapter && !Equals(base, travel.game, destination.level))) Failed(4);
    // Retain a native title string through C58BB, then release the temporary after return.
    const auto temporary = ctx.esp - 256;
    uint8_t saved[128]; std::memcpy(saved, base + temporary, sizeof(saved));
    std::memset(base + temporary, 0, sizeof(saved));
    const auto name = chapter ? destination.level : destination.slot;
    const auto length = std::strlen(name) + 1;
    if (length > 120) Failed(4);
    std::memcpy(base + temporary + 8, name, length);
    auto call = ctx; call.esp = temporary - 256; call.ecx = temporary;
    if (chapter) {
        // Execute the original EndLevel action on each owner after agreement, including weapon/drop/save rules.
        const auto description = kernel::CallGuest(call, 0xE0C6B, {});
        if (!Span(base, description, 12) || Word(base, description) != 0x424BF0) Failed(8);
        call.ecx = description + 4; kernel::CallGuest(call, 0x138FA, {temporary + 8});
        base[description + 8] = bool(travel.destination & kDropWeapons);
        call.ecx = description;
        const auto action = kernel::CallGuest(call, 0x104BAE, {});
        if (!Span(base, action, 0x90) || Word(base, action) != 0x42F008 || Word(base, action + 0x54) != description) Failed(8);
        replay = true; call.ecx = action; kernel::CallGuest(call, 0x104BF0, {}); replay = false;
        call.ecx = action; kernel::CallGuest(call, 0x104BCE, {1});
        call.ecx = description; kernel::CallGuest(call, 0xB9491, {1});
    } else {
      kernel::CallGuest(call, 0x138FA, {temporary + 8});
      if (travel.ordinal) {
        const auto manager = kernel::CallGuest(call, 0x12542, {});
        call.ecx = manager;
        const auto slot = kernel::CallGuest(call, 0x1D6CBE, {temporary});
        if (slot == ~0u) Failed(7);
        // Client also needs the native player-state capture and area-change flag.
        replay = true; call.ecx = travel.game;
        kernel::CallGuest(call, 0xC3B92, {slot}); replay = false;
      } else {
        call.ecx = loader;
        kernel::CallGuest(call, 0xC58BB, {travel.game, temporary, 1});
      }
      call.ecx = temporary; kernel::CallGuest(call, 0x11C1A, {});
    }
    std::memcpy(base + temporary, saved, sizeof(saved));
    travel.applied = true;
    DarkwatchOnlineEventRecord("campaign-area-load", travel.generation, travel.destination, travel.ordinal);
}
}

// debug ("chapter <level>" with no LAN session, alone or in split screen): the level's own end, naming another level
bool DarkwatchLocalChapterGo(const X86Context& ctx, uint8_t* base, const char* level) {
    bool known = false;
    for (const auto& area : kOnlineAreas) known |= !std::strcmp(level, area.level);
    if (travel.session || !known || ctx.esp < 4096 || !Span(base, ctx.esp - 4096, 4096)) return false;
    auto call = ctx; call.esp -= 1024;
    const auto name = call.esp + 256;
    std::memset(base + name, 0, 128); std::memcpy(base + name, level, std::strlen(level) + 1);
    const auto description = kernel::CallGuest(call, 0xE0C6B, {});
    if (!Span(base, description, 12) || Word(base, description) != 0x424BF0) return false;
    call.ecx = description + 4; kernel::CallGuest(call, 0x138FA, {name});
    base[description + 8] = 0;
    call.ecx = description;
    const auto action = kernel::CallGuest(call, 0x104BAE, {});
    if (!Span(base, action, 0x90) || Word(base, action) != 0x42F008) return false;
    call.ecx = action; kernel::CallGuest(call, 0x104BF0, {});
    call.ecx = action; kernel::CallGuest(call, 0x104BCE, {1});
    call.ecx = description; kernel::CallGuest(call, 0xB9491, {1});
    return true;
}
// debug ("area <slot>" with no LAN session): the level's own door to another of its areas, as the client's above
bool DarkwatchLocalAreaGo(const X86Context& ctx, uint8_t* base, const char* slot) {
    const auto game = Word(base, 0x4AC9A0);
    bool known = false;
    for (const auto& area : kOnlineAreas) known |= !std::strcmp(slot, area.slot) && Equals(base, game, area.level);
    if (travel.session || !known || ctx.esp < 4096 || !Span(base, ctx.esp - 4096, 4096)) return false;
    auto call = ctx; call.esp -= 1024;
    const auto name = call.esp + 256;
    std::memset(base + name, 0, 128); std::memcpy(base + name + 8, slot, std::strlen(slot) + 1);
    call.ecx = name; kernel::CallGuest(call, 0x138FA, {name + 8});
    call.ecx = kernel::CallGuest(call, 0x12542, {});
    const auto index = kernel::CallGuest(call, 0x1D6CBE, {name});
    if (index != ~0u) { call.ecx = game; kernel::CallGuest(call, 0xC3B92, {index}); }
    call.ecx = name; kernel::CallGuest(call, 0x11C1A, {});
    return index != ~0u;
}
void DarkwatchOnlineAreaBegin(uint32_t session, uint32_t game, unsigned ordinal) {
    travel = {}; want = {}; replay = false; travel.session = session; travel.game = game; travel.ordinal = ordinal;
}
// On one console either player's exit takes both. The client's own waits two seconds for the host's level to ask for the
// same; if it did not, the host is told, and asks for it as its own. The change's number keeps a late one out.
uint32_t DarkwatchOnlineAreaWanted(uint32_t& generation) {
    if (!travel.ordinal || !want.destination) return 0;
    if (want.generation != travel.generation || (travel.requested && !travel.applied)) { want = {}; return 0; }
    if (Clock::now() - want.at < std::chrono::seconds(2)) return 0;
    const auto destination = want.destination; generation = want.generation; want = {};
    return destination;
}
bool DarkwatchOnlineAreaAsked(uint32_t destination, uint32_t generation) {
    if (travel.ordinal || !travel.session || !ValidDestination(destination) || generation != travel.generation ||
        (travel.requested && !travel.applied)) return false;
    Request(destination);
    return true;
}
// debug points (DebugPoint in online_story_events.cpp): the area being played, as its place in kOnlineAreas from 1; and
// the host asking for an area of this same level again, both phones going together as for the level's own doors
uint32_t DarkwatchOnlineAreaCurrent() {
    if (travel.applied) return travel.destination & kIndex;
    std::string level, slot; DarkwatchLanChapter(level, slot);
    if (level.empty()) return 1;
    if (slot.empty() && level == "M15_SplittingPaths") slot = "M15_D";  // the only chapter that does not open in its first area
    for (unsigned i = 0; i < std::size(kOnlineAreas); ++i)
        if (level == kOnlineAreas[i].level && (slot.empty() || slot == kOnlineAreas[i].slot)) return i + 1;
    return 0;
}
const char* DarkwatchOnlineAreaName(uint32_t index, bool slot) {
    if (!index || index > std::size(kOnlineAreas)) return "";
    return slot ? kOnlineAreas[index - 1].slot : kOnlineAreas[index - 1].level;
}
bool DarkwatchOnlineAreaAgain(const uint8_t* base, const char* slot) {
    if (travel.ordinal || !travel.session || (travel.requested && !travel.applied)) return false;
    for (unsigned i = 0; i < std::size(kOnlineAreas); ++i)
        if (!std::strcmp(slot, kOnlineAreas[i].slot) && Equals(base, travel.game, kOnlineAreas[i].level)) { Request(i + 1); return true; }
    return false;
}
// debug (the host's "chapter <level>"): ends this level for another one, as the level's own end would
bool DarkwatchOnlineChapterGo(const char* level) {
    if (travel.ordinal || !travel.session || (travel.requested && !travel.applied)) return false;
    for (unsigned i = 0; i < std::size(kOnlineAreas); ++i)
        if (ValidDestination((i + 1) | kChapter) && !std::strcmp(level, kOnlineAreas[i].level)) { Request((i + 1) | kChapter); return true; }
    return false;
}
void DarkwatchOnlineAreaWrite(uint32_t* words) {
    words[0] = travel.generation; words[1] = travel.phase; words[2] = travel.destination;
    travel.written = travel.phase;
}
void DarkwatchOnlineAreaReceive(const uint32_t* words) {
    const auto generation = words[0], phase = words[1], destination = words[2];
    if (!generation && !phase && !destination) return;
    if (!travel.session || !generation || !ValidDestination(destination) ||
        (travel.ordinal == 0 ? phase != 2 && phase != 4 : phase != 1 && phase != 3)) Failed(1);
    if (generation < travel.generation) return;
    if (generation > travel.generation) {
        if (!travel.ordinal || generation != travel.generation + 1 || phase != 1 ||
            (travel.generation && !travel.applied)) Failed(2);
        travel.generation = generation; travel.destination = destination; travel.peer_phase = 0;
        travel.phase = travel.written = 0; travel.requested = true; travel.applied = false;
        travel.started = Clock::now();
    }
    if (destination != travel.destination) Failed(2);
    if (phase > travel.peer_phase) travel.peer_phase = phase;
}
bool DarkwatchOnlineAreaTick(const X86Context& ctx, uint8_t* base) {
    if (!travel.requested || !Context(ctx, base)) return false;
    if (!travel.applied && Clock::now() - travel.started > std::chrono::minutes(5)) Failed(3);
    if (!travel.applied && DarkwatchOnlineCampaignReady(ctx, base) && DarkwatchOnlineStoryDrained()) {
        if (!(travel.destination & kChapter) && !Equals(base, travel.game, kOnlineAreas[travel.destination - 1].level)) Failed(4);
        if (travel.ordinal == 0 && travel.phase == 1 && travel.peer_phase == 2) Phase(3);
        if (travel.ordinal == 1 && !travel.phase && travel.peer_phase == 1) Phase(2);
        if (travel.ordinal == 1 && travel.phase == 2 && travel.peer_phase == 3) Phase(4);
        if ((travel.ordinal == 0 && travel.phase == 3 && travel.peer_phase == 4) ||
            (travel.ordinal == 1 && travel.phase == 4 && travel.written == 4)) Load(ctx, base);
    }
    // PlayerDO survives world teardown; keep the acknowledgment available during both loads.
    if (travel.phase && Clock::now() - travel.sent >= std::chrono::milliseconds(100)) {
        travel.sent = Clock::now(); return true;
    }
    return false;
}

X86_FUNC(sub_000C58BB) {
    const auto caller = Word(base, ctx.esp), mode = Word(base, uint64_t(ctx.esp) + 12);
    if (caller == 0xE90AC && DarkwatchOnlineLobbyTake(ctx, base)) { ctx.esp += 16; return; }
    if (replay || caller != 0xC3BE3 || mode != 1 || !Context(ctx, base)) {
        __imp__sub_000C58BB(ctx, base); return;
    }
    const auto level = Word(base, uint64_t(ctx.esp) + 4), slot = Word(base, uint64_t(ctx.esp) + 8);
    if (ctx.ecx != Word(base, 0x4ACFBC)) Failed(4);
    uint32_t destination = 0;
    for (unsigned i = 0; i < std::size(kOnlineAreas); ++i)
        if (Equals(base, level, kOnlineAreas[i].level) && Equals(base, slot, kOnlineAreas[i].slot)) destination = i + 1;
    if (!destination || !Equals(base, travel.game, kOnlineAreas[destination - 1].level)) Failed(5);
    if (!DarkwatchOnlineCampaignReady(ctx, base)) {
        // before the two phones agreed on this level: the door's script of the level just left, run late (it ended the game).
        // For the area already loaded there is nothing left to do; any other waits in DarkwatchOnlineAreaTick
        DarkwatchOnlineEventRecord("campaign-area-early-request", destination, travel.destination, travel.ordinal);
        if (travel.applied && destination == travel.destination) { ctx.esp += 16; return; }
    }
    Request(destination);
    ctx.esp += 16;
}
X86_FUNC(sub_00104BF0) {
    if (replay || !Context(ctx, base)) { __imp__sub_00104BF0(ctx, base); return; }
    const auto description = Word(base, uint64_t(ctx.ecx) + 0x54);
    if (!Span(base, ctx.ecx, 0x90) ||
        Word(base, ctx.ecx) != 0x42F008 || !Span(base, description, 12) || Word(base, description) != 0x424BF0) Failed(8);
    uint32_t destination = 0;
    const bool next = !Word(base, description + 4) || Equals(base, description + 4, "");
    bool found_current = false;
    for (unsigned i = 0; i < std::size(kOnlineAreas); ++i) {
        if (!ValidDestination((i + 1) | kChapter)) continue;
        if (next ? found_current : Equals(base, description + 4, kOnlineAreas[i].level)) { destination = i + 1; break; }
        found_current |= Equals(base, travel.game, kOnlineAreas[i].level);
    }
    if (next && !destination) destination = 1; // Original chapter table wraps at the end.
    if (!destination) Failed(5);
    Request(destination | kChapter | (base[description + 8] ? kDropWeapons : 0));
    ctx.esp += 4;
}
#endif
