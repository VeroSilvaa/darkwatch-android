#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "common/debug_tools.h"
#include "core/log.h"
#include "kernel/memory.h"
#include "character_runtime.h"
#include "core/log.h"
#include "common/lan_mode.h"

#ifndef XBE_RELEASE
#include <algorithm>
#include <chrono>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern bool DarkwatchOnlineCampaignLoadContext(const X86Context&, const uint8_t*,
                                              uint32_t&, uint32_t&, uint32_t&, uint32_t&);
extern void DarkwatchOnlineEventRecord(const char*, uint32_t, uint32_t, uint32_t);
X86_EXTERN_FUNC(__imp__sub_000C3E34);
X86_EXTERN_FUNC(__imp__sub_00246015);
X86_EXTERN_FUNC(__imp__sub_00246296);
extern bool DarkwatchOnlineCampaignTriggerContext(const X86Context&, const uint8_t*);
extern void DarkwatchOnlineNoteTrigger(uint32_t trigger);
extern void DarkwatchOnlineStoryTick(const X86Context&, uint8_t*);
extern void DarkwatchOnlinePropTick(const X86Context&, uint8_t*, std::chrono::steady_clock::time_point);
extern void DarkwatchOnlineQuitTick(const X86Context&, uint8_t*);
extern void DarkwatchOnlineStoryReset();
extern void DarkwatchDebugLateSettings(const X86Context&, uint8_t*);

namespace {
using Clock = std::chrono::steady_clock;
constexpr uint32_t kControl = 0x7FFE, kMagic = 0x44435742, kVersion = 1;
struct Load {
    uint32_t session = 0, game = 0, generation = 0, level = 0, checkpoint = 0;
    uint32_t local = 0, remote = 0;
    bool loaded = false, received = false, acknowledged = false;
    bool agreed = false;
    unsigned attempts = 0;
    Clock::time_point started{}, sent{};
};
Load load;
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
void Put(uint8_t* base, uint32_t at, uint32_t value) { std::memcpy(base + at, &value, 4); }
bool Key(const uint8_t* base, uint32_t at, uint32_t& hash) {
    const auto token = Word(base, at);
    hash = 2166136261u;
    if (!token) return true;
    for (unsigned i = 2; i < 1026; ++i) {
        if (!Span(base, uint64_t(token) + i, 1)) return false;
        const auto c = base[token + i];
        if (!c) return true;
        hash = (hash ^ c) * 16777619u;
    }
    return false;
}
bool Context(const X86Context& ctx, const uint8_t* base) {
    uint32_t game = 0, session = 0, local = 0, remote = 0, level = 0, checkpoint = 0;
    return load.loaded && DarkwatchOnlineCampaignLoadContext(ctx, base, game, session, local, remote) &&
        game == load.game && session == load.session && local == load.local && remote == load.remote &&
        Key(base, game, level) && Key(base, game + 4, checkpoint) &&
        level == load.level && checkpoint == load.checkpoint;
}
uint32_t PlayerObject(const uint8_t* base, bool local) {
    const auto records = Word(base, load.game + 0x54);
    if (Word(base, load.game + 0x44) != 2 || !Span(base, records, 2 * 0x130)) return 0;
    for (unsigned i = 0; i < 2; ++i) {
        const auto record = records + i * 0x130;
        if (bool(base[record + 0x128]) != local) continue;
        const auto actor = Word(base, record + 0x118), list = Word(base, uint64_t(actor) + 0x64);
        uint16_t count = 0;
        if (!Span(base, actor, 0x9C)) return 0;
        std::memcpy(&count, base + actor + 0x60, 2);
        if (!count || count > 128 || !Span(base, list, count * 8)) return 0;
        for (unsigned j = 0; j < count; ++j) {
            const auto part = Word(base, list + j * 8 + 4);
            if (Word(base, part) != 0x4432DC || Word(base, uint64_t(part) + 0xC) != actor) continue;
            const auto object = Word(base, uint64_t(part) + 0x1C);
            if (Span(base, object, 0x3F8) && Word(base, object) == 0x425CD0 &&
                Word(base, object + 0x68) == actor && Word(base, object + 0x2C) &&
                Word(base, object + 0xC) == (local ? load.local : load.remote)) return object;
        }
    }
    return 0;
}
// android: the HUD gathers teammates by the category mask at +90 (bit 3, tested by 137D3; the marker loop
// DE891 lists categories 3 and 4 and DDD4C needs bit 3). Local co-op players carry it; the LAN remote player did
// not, so it read as an enemy and got no cross. Copy bit 3 from the local player to the remote one, only when both
// are the same kind of object, and log both masks so the next pass can see what each carries.
void TagRemoteTeammate(uint8_t* base) {
    static auto checked = Clock::time_point{};
    static unsigned logged = 0;
    const auto now = Clock::now();
    if (now - checked < std::chrono::milliseconds(500)) return;
    checked = now;
    const uint32_t mine = PlayerObject(base, true), theirs = PlayerObject(base, false);
    if (!mine || !theirs) {
        static unsigned missing = 0;
        if (missing++ < 4) DarkwatchOnlineEventRecord("campaign-teammate-noplayer", mine, theirs, Word(base, load.game + 0x44));
        return;
    }
    const uint32_t pairs[2][2]{{mine, theirs}, {Word(base, mine + 0x68), Word(base, theirs + 0x68)}};
    for (unsigned k = 0; k < 2; ++k) {
        const auto local = pairs[k][0], remote = pairs[k][1];
        if (!Span(base, local, 0x98) || !Span(base, remote, 0x98)) continue;
        const uint32_t lo = Word(base, local + 0x90), hi = Word(base, local + 0x94);
        const uint32_t rlo = Word(base, remote + 0x90), rhi = Word(base, remote + 0x94);
        if (logged < 4) {
            ++logged;
            DarkwatchOnlineEventRecord(k ? "campaign-teammate-mask-actor" : "campaign-teammate-mask-object", lo, rlo, Word(base, local) == Word(base, remote));
        }
        if (Word(base, local) != Word(base, remote) || !(lo & 8) || (rlo & 8)) continue;
        Put(base, remote + 0x90, rlo | 8);
        DarkwatchOnlineEventRecord("campaign-teammate-tagged", remote, rlo, rlo | 8);
        (void)hi; (void)rhi;
    }
}
[[noreturn]] void Failed(uint32_t reason) {
    DarkwatchOnlineEventRecord("campaign-load-barrier-failed", reason, load.generation, load.received | (load.acknowledged << 1));
    std::fputs("Online campaign load agreement failed; see the diagnostic trace.\n", stderr);
    std::fflush(stderr);
    DarkwatchLanStopped("load", reason);
}
bool SendPacket(const X86Context& ctx, uint8_t* base, uint32_t control,
                const uint32_t* packet, uint32_t size) {
    if (!Context(ctx, base) || !packet || !size || size > 128) return false;
    const auto object = PlayerObject(base, true);
    const auto attempt = ++load.attempts;
    if ((attempt & (attempt - 1)) == 0)
        DarkwatchOnlineEventRecord("campaign-load-send-attempt", object, load.local, load.remote);
    if (!object) return false;
    const auto temporary = ctx.esp - 256;
    X86Context call = ctx;
    call.esp = temporary - 32;
    auto invoke = [&](uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args) {
        call.ecx = self; return kernel::CallGuest(call, fn, args);
    };
    // Native 24AC78 queues events until the object is distributed; a handle alone is insufficient.
    const auto distributed = invoke(0x16A480, object, {}) & 0xFF;
    if ((attempt & (attempt - 1)) == 0)
        DarkwatchOnlineEventRecord("campaign-load-send-distributed", object, distributed, base[object + 0x16]);
    if (!distributed) return false;
    std::memset(base + temporary + 160, 0, 12);
    Put(base, temporary + 172, Word(base, object + 0x2C));
    invoke(0x16E4A0, temporary + 160, {temporary + 172});
    const bool registered = Word(base, temporary + 160) == object;
    invoke(0x16E370, temporary + 160, {});
    if (!registered) {
        DarkwatchOnlineEventRecord("campaign-load-object-pending", object, Word(base, object + 0x2C), control);
        return false;
    }
    std::memcpy(base + temporary, packet, size);
    Put(base, temporary + 128, size);
    Put(base, temporary + 132, temporary);
    Put(base, temporary + 136, control);
    const auto request = invoke(0x16A080, 0, {0xC8});
    if (!request) Failed(1);
    invoke(0x170360, request, {0, 1});
    invoke(0x16F1A0, request, {0x206});
    // Original OneWayMessage copies the supplied bytes before dispatching its owned request.
    invoke(0x24B6C1, object, {request, temporary + 136, temporary + 128});
    return true;
}
void Send(const X86Context& ctx, uint8_t* base, uint32_t kind) {
    const uint32_t packet[]{kMagic, kVersion, load.generation, load.level, load.checkpoint, kind};
    SendPacket(ctx, base, kControl, packet, sizeof(packet));
}
}

bool DarkwatchOnlineStoryContext(const X86Context& ctx, const uint8_t* base,
                                uint32_t (&stamp)[3], uint32_t& remote) {
    if (!Context(ctx, base)) return false;
    stamp[0] = load.generation; stamp[1] = load.level; stamp[2] = load.checkpoint;
    remote = PlayerObject(base, false);
    return true;
}
bool DarkwatchOnlineSendStory(const X86Context& ctx, uint8_t* base, const uint32_t* packet, uint32_t size) {
    return SendPacket(ctx, base, 0x7FFD, packet, size);
}

bool DarkwatchOnlineCampaignLoaded(const X86Context& ctx, const uint8_t* base) {
    return Context(ctx, base);
}
bool DarkwatchOnlineCampaignReady(const X86Context& ctx, const uint8_t* base) {
    return Context(ctx, base) && load.received && load.acknowledged;
}
// Defer the whole scan: skipping only its action would still consume a one-shot entry.
#define CAMPAIGN_TRIGGER(entry, table) \
X86_FUNC(sub_##entry) { \
    if (Word(base, ctx.ecx) == table && DarkwatchOnlineCampaignTriggerContext(ctx, base) && \
        !DarkwatchOnlineCampaignReady(ctx, base)) { \
        static unsigned held = 0; \
        ++held; \
        if ((held & (held - 1)) == 0) \
            DarkwatchOnlineEventRecord("campaign-trigger-wait", ctx.ecx, table, held); \
        ctx.esp += 4; return; \
    } \
    DarkwatchOnlineNoteTrigger(ctx.ecx); \
    __imp__sub_##entry(ctx, base); \
}
CAMPAIGN_TRIGGER(00246015, 0x4428EC)
CAMPAIGN_TRIGGER(00246296, 0x442904)
#undef CAMPAIGN_TRIGGER
void DarkwatchOnlineCampaignLoadTick(const X86Context& ctx, uint8_t* base) {
    if (!load.loaded) return;
    DarkwatchOnlineQuitTick(ctx, base);
    // Other callbacks and transient loader states must not discard the owning thread's agreement.
    if (!Context(ctx, base)) return;
    DarkwatchOnlinePropTick(ctx, base, load.started);
    if (load.received && load.acknowledged) {
        if (!load.agreed) DarkwatchOnlineEventRecord("campaign-load-agreed", load.generation,
            uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - load.started).count()), PlayerObject(base, false));
        load.agreed = true;
        TagRemoteTeammate(base);
        DarkwatchOnlineStoryTick(ctx, base);
        return;
    }
    if (Clock::now() - load.started > std::chrono::minutes(5)) Failed(4);
    if (Clock::now() - load.sent >= std::chrono::milliseconds(100)) {
        Send(ctx, base, 1); load.sent = Clock::now();
    }
}
// debug: who changes the level's name in the game's own record (+0): both phones must agree on it (LAN, 2026-12-31)
X86_EXTERN_FUNC(__imp__sub_000129DF);
X86_FUNC(sub_000129DF) {
    const auto at = ctx.ecx, back = Word(base, ctx.esp);
    const auto game = kDebugTools ? Word(base, 0x4AC9A0) : 0;
    const bool ours = kDebugTools && game && at == game;
    uint32_t frames[3]{}; if (ours) { uint32_t b = ctx.ebp; for (auto& f : frames) { f = Word(base, uint64_t(b) + 4); b = Word(base, b); } }
    __imp__sub_000129DF(ctx, base);
    if (!ours) return;
    char name[33] = ""; const auto text = Word(base, at);
    if (text && Span(base, uint64_t(text) + 2, 32)) std::memcpy(name, base + text + 2, 32);
    LOGI("level name: %s from %06X < %06X %06X %06X", name, back, frames[0], frames[1], frames[2]);
}
bool DarkwatchOnlineCampaignControl(const X86Context& ctx, uint8_t* base) {
    // Native RPC decoding writes only the low short of this stack argument.
    if (uint16_t(Word(base, uint64_t(ctx.esp) + 4)) != kControl || !Context(ctx, base)) return false;
    const auto buffer = Word(base, uint64_t(ctx.esp) + 8), data = Word(base, uint64_t(buffer) + 4);
    uint16_t size = 0;
    if (Span(base, buffer, 8)) std::memcpy(&size, base + buffer, 2);
    uint32_t packet[6]{};
    if (size == sizeof(packet) && Span(base, data, sizeof(packet))) std::memcpy(packet, base + data, sizeof(packet));
    const auto kind = packet[5];
    if (ctx.ecx != PlayerObject(base, false) || !ctx.ecx || size != sizeof(packet) ||
        packet[0] != kMagic || packet[1] != kVersion || packet[2] != load.generation ||
        packet[3] != load.level || packet[4] != load.checkpoint || (kind != 1 && kind != 2)) {
        DarkwatchOnlineEventRecord("campaign-load-control-rejected", ctx.ecx, size, kind);
        static unsigned told = 0;
        if (size == sizeof(packet) && packet[0] == kMagic && told++ < 8)
            LOGI("lan: the phones do not agree on the level: load %u level %08X place %08X here, %u %08X %08X there",
                 load.generation, load.level, load.checkpoint, packet[2], packet[3], packet[4]);
        return true;
    }
    if (kind == 1) {
        if (!load.received) DarkwatchOnlineEventRecord("campaign-load-peer-ready", load.generation, load.remote, ctx.ecx);
        load.received = true;
        Send(ctx, base, 2); // Re-ack duplicate Ready packets, including after we leave the barrier.
    } else {
        if (!load.acknowledged) DarkwatchOnlineEventRecord("campaign-load-peer-ack", load.generation, load.remote, ctx.ecx);
        load.acknowledged = true;
    }
    return true;
}
X86_FUNC(sub_000C3E34) {
    uint32_t game = 0, session = 0, local = 0, remote = 0;
    const bool active = Word(base, ctx.esp) == 0xC5CF7 &&
        DarkwatchOnlineCampaignLoadContext(ctx, base, game, session, local, remote) && ctx.ecx == game &&
        Word(base, uint64_t(Word(base, 0x4ACFBC)) + 8) == 4;
    if (active) {
        DarkwatchOnlineStoryReset();
        const auto generation = load.session == session ? load.generation + 1 : 1;
        load = {}; load.generation = generation; load.session = session; load.game = game;
        load.local = local; load.remote = remote;
    }
    if constexpr (kDebugTools) if (active) DarkwatchDebugLateSettings(ctx, base);
    if (active && !DarkwatchCharacterPrepareOnline(ctx, base)) Failed(5);
    __imp__sub_000C3E34(ctx, base);
    if (!active) return;
    load.loaded = true;
    if (!Key(base, game, load.level) || !Key(base, game + 4, load.checkpoint) || !Context(ctx, base)) Failed(2);
    DarkwatchOnlineEventRecord("campaign-load-local-ready", load.generation, load.level, load.checkpoint);
    // Native network components publish only after the loader returns to the frame loop.
    load.started = Clock::now();
    load.sent = load.started - std::chrono::seconds(1);
}
// android: DDD4C is the HUD's teammate test. Its caller DE812 turns the reticle green for a teammate, and the
// marker loop DE891 draws the green cross over one. With one local player (a LAN campaign) DDD4C only
// accepts targets carrying the local co-op teammate category, so the remote player read as an enemy and got no
// cross. Once both loads agree, accept the remote player's object or actor as a teammate.
X86_EXTERN_FUNC(__imp__sub_000DDD4C);
X86_FUNC(sub_000DDD4C) {
    const uint32_t target = Word(base, uint64_t(ctx.esp) + 4);
    __imp__sub_000DDD4C(ctx, base);
    if ((ctx.eax & 0xFF) || !target || !load.loaded || !load.agreed) return;
    static auto checked = Clock::time_point{};
    static uint32_t object = 0, actor = 0;
    const auto now = Clock::now();
    if (now - checked > std::chrono::milliseconds(250)) {
        checked = now;
        object = PlayerObject(base, false);
        actor = object ? Word(base, object + 0x68) : 0;
    }
    if (object && (target == object || target == actor)) {
        static bool noted = false;
        if (!noted) { noted = true; DarkwatchOnlineEventRecord("campaign-teammate-hud", target, object, actor); }
        ctx.eax = (ctx.eax & ~0xFFu) | 1;
        return;
    }
    static uint32_t seen[8]{};
    static unsigned seen_count = 0;
    if (seen_count < 8 && std::find(std::begin(seen), std::end(seen), target) == std::end(seen)) {
        seen[seen_count++] = target;
        DarkwatchOnlineEventRecord("campaign-teammate-miss", target, Word(base, target), object | (actor == Word(base, uint64_t(target) + 0x68) ? 1u << 31 : 0));
    }
}
#endif
