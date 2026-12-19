#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "core/log.h"

#ifndef XBE_RELEASE
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <vector>
#include <string>

extern bool DarkwatchOnlineStoryContext(const X86Context&, const uint8_t*, uint32_t (&)[3], uint32_t&);
extern bool DarkwatchOnlineSendStory(const X86Context&, uint8_t*, const uint32_t*, uint32_t);
extern void DarkwatchOnlineEventRecord(const char*, uint32_t, uint32_t, uint32_t);
extern bool DarkwatchOnlineCharacterWireEnabled(const X86Context&, const uint8_t*);
extern void DarkwatchOnlineCinematicReset();
extern bool DarkwatchOnlineCinematicResource(uint32_t);
extern bool DarkwatchOnlineCinematicApply(const X86Context&, uint8_t*, uint32_t, uint32_t, uint32_t);
extern uint32_t DarkwatchOnlineCinematicNode(uint32_t);
extern bool DarkwatchOnlineCampaignReady(const X86Context&, const uint8_t*);
X86_EXTERN_FUNC(__imp__sub_00216560);
X86_EXTERN_FUNC(__imp__sub_0001220F);
void DarkwatchLanMarkPeerLost();
bool DarkwatchLanTakeQuitGame();
X86_EXTERN_FUNC(__imp__sub_00100277);
X86_EXTERN_FUNC(__imp__sub_002227F1);
X86_EXTERN_FUNC(__imp__sub_00077923);
X86_EXTERN_FUNC(__imp__sub_0009C3E2);

namespace {
using Clock = std::chrono::steady_clock;
using Packet = std::array<uint32_t, 11>;
using RidingPacket = std::array<uint32_t, 30>;
// android: magic, 2, stamp[3], sequence, 0x10006, node, then three 32-byte names: actor type, actor, checkpoint
using CheckpointPacket = std::array<uint32_t, 32>;
// android: magic, 2, stamp[3], sequence, event (0x116/0x117), value, then 32-byte actor type and name
using DoorPacket = std::array<uint32_t, 25>; // word 24: the message's own class
// android: magic, 2, stamp[3], sequence, 0x138, 0, position xyz, 32-byte actor type, 32-byte actor name
using KillPacket = std::array<uint32_t, 27>;
// android: enemy positions, host -> client: [5] 0x10009, [6] count (<= 4), [7 + 5i] name hash, x, y, z, 0
using EnemyPacket = std::array<uint32_t, 28>;
// android: sent every second while both play, so a phone that crashes or dies is noticed: [5] 0x10007
using AlivePacket = std::array<uint32_t, 6>;
// android: a one-shot trigger volume the client set off: [6] 0x10006, [7..9] its position, [10] its table
using TriggerPacket = std::array<uint32_t, 12>;
constexpr uint32_t kControl = 0x7FFD, kMagic = 0x44575345;
struct Story {
    uint32_t stamp[3]{}, sent = 0, received = 0;
    bool replay = false;
    uint32_t mounting_horse = 0;
    std::deque<Packet> pending;
    Packet incoming{};
    Clock::time_point last_send{}, started{};
    RidingPacket riding{};
    uint32_t riding_sent = 0, riding_applied = 0;
    Clock::time_point riding_send{};
    // android: a cinematic trigger the client reached first, asked of the host until the host's copy arrives
    uint32_t request_id = 0, request_seq = 0, host_request = 0;
    // a cinematic the client ended (skipped) goes to the host as 0x10008: value, time
    uint32_t skip_value = 0, skip_time = 0, skip_seq = 0, skip_in = 0; unsigned skip_sends = 0; Clock::time_point skip_sent{};
    bool host_skip = false;
    Clock::time_point regroup_at{};
    // android: which player the end of the last cinematic left where the game meant: the game's own placement
    // (0x1E/0x1F/0x23A from the host's script) puts the client right; the host's own may use a stale checkpoint
    uint32_t regroup_kind = 0; Clock::time_point cinematic_end{}, authored_at{};
    // android: where the game just placed the client after the host's cinematic; the host goes there at once
    float place_target[3]{}; Clock::time_point place_at{}; bool place_pending = false;
    CheckpointPacket checkpoint_out{}, checkpoint_in{};
    uint32_t checkpoint_seq = 0, checkpoint_applied = 0; unsigned checkpoint_sends = 0;
    Clock::time_point checkpoint_sent{};
    bool checkpoint_replay = false;
    // android: doors the client opens reach the host too (marked 0xC11E in word 9), sent a few times
    std::deque<Packet> door_out; uint32_t door_seq = 0, door_in = 0; unsigned door_sends = 0;
    Clock::time_point door_sent{};
    std::deque<Packet> door_apply;
    // android: every other door, by name, both ways
    // per door and event: how many times it happened here [0] and on the other phone [1]. Both phones run
    // the same scripts now, so a door event normally happens on both: only the side that is behind catches up,
    // since an interact toggles the door and doing it twice shuts it again
    std::map<std::string, std::array<uint32_t, 3>> door_count;  // {done here, the other phone's, this phone's own}
    std::deque<DoorPacket> named_out, named_apply; uint32_t named_seq = 0, named_in = 0; unsigned named_sends = 0;
    Clock::time_point named_sent{};
    Clock::time_point alive_sent{}, alive_heard{}; bool alive_ready = false, alive_lost = false;
    std::map<uint32_t, std::array<float, 3>> enemy_sent; Clock::time_point enemy_scan{};
    std::deque<std::array<uint32_t, 4>> enemy_apply;
    std::deque<TriggerPacket> trigger_out, trigger_apply; uint32_t trigger_seq = 0, trigger_in = 0; unsigned trigger_sends = 0;
    Clock::time_point trigger_sent{}; bool trigger_replay = false;
    std::deque<KillPacket> kill_out, kill_apply; uint32_t kill_seq = 0, kill_in = 0; unsigned kill_sends = 0;
    Clock::time_point kill_sent{};
    // android: a far jump of this phone's player outside cinematics (a respawn at the level's start)
    uint32_t watch_actor = 0; float watch_at[3]{}; Clock::time_point quiet_until{};
    unsigned regroup_left = 0;
    Clock::time_point request_started{}, request_sent{};
};
Story story;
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
bool CopyName(const uint8_t* base, uint32_t token, char* out);
bool Name(const uint8_t* base, uint32_t token, const char* name) {
    const auto size = uint32_t(std::strlen(name) + 1);
    return Span(base, uint64_t(token) + 2, size) && !std::memcmp(base + token + 2, name, size);
}
bool NamedActor(const uint8_t* base, uint32_t actor, const char* type, const char* name) {
    return Span(base, actor, 0x9C) && !base[actor + 0x5E] &&
        Name(base, Word(base, actor + 0x54), name) && Name(base, Word(base, actor + 0x50), type);
}
constexpr struct { const char* type; const char* name; } kDoors[]{
    {"TrainDoor2_right", "Door_MeatCar_Exit"},
    {"TrainDoor2_left", "Door_BattleCar_Enter"},
    {"TrainDoor2_left", "Door_BattleCar_Exit"},
};
uint32_t Door(const uint8_t* base, uint32_t actor) {
    for (uint32_t i = 0; i < std::size(kDoors); ++i)
        if (NamedActor(base, actor, kDoors[i].type, kDoors[i].name)) return i;
    return ~0u;
}
bool RidingChapter(const uint8_t* base) {
    return Name(base, Word(base, Word(base, 0x4AC9A0)), "M02_CanyonShoot");
}
bool Context(const X86Context& ctx, uint8_t* base, uint32_t& remote, bool& host) {
    uint32_t stamp[3]{};
    if (!DarkwatchOnlineStoryContext(ctx, base, stamp, remote)) return false;
    if (std::memcmp(stamp, story.stamp, sizeof(stamp))) {
        story = {}; std::memcpy(story.stamp, stamp, sizeof(stamp));
    }
    X86Context call = ctx;
    const auto role = kernel::CallGuest(call, 0x186A30, {}) & 255;
    host = role == 1;
    return role == 1 || role == 2;
}
Packet Message(uint32_t sequence, uint32_t event, uint32_t value) {
    return {kMagic, 2, story.stamp[0], story.stamp[1], story.stamp[2], sequence, event, value, 0, 0, 0};
}
bool Position(const uint32_t* words) {
    float position[3]; std::memcpy(position, words, sizeof(position));
    return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
}
[[noreturn]] void Failed(uint32_t reason) {
    DarkwatchOnlineEventRecord("campaign-story-failed", reason, story.sent, story.received);
    std::fputs("Private online story agreement failed; see the diagnostic trace.\n", stderr);
    std::fflush(stderr);
    std::_Exit(3);
}
uint32_t Player(const uint8_t* base, unsigned ordinal) {
    const auto game = Word(base, 0x4AC9A0), records = Word(base, uint64_t(game) + 0x54);
    if (ordinal > 1 || Word(base, uint64_t(game) + 0x44) != 2 || !Span(base, records, 2 * 0x130)) return 0;
    for (unsigned i = 0; i < 2; ++i) {
        const auto row = records + i * 0x130, actor = Word(base, row + 0x118);
        if (Word(base, row + 0x10C) == ordinal && Span(base, actor, 0x9C)) return actor;
    }
    return 0;
}
bool LocalPlayer(const uint8_t* base, uint32_t actor) {
    const auto game = Word(base, 0x4AC9A0), rows = Word(base, uint64_t(game) + 0x54);
    if (!actor || Word(base, uint64_t(game) + 0x44) != 2 || !Span(base, rows, 2 * 0x130)) return false;
    for (unsigned i = 0; i < 2; ++i)
        if (Word(base, rows + i * 0x130 + 0x118) == actor) return base[rows + i * 0x130 + 0x128] != 0;
    return false;
}
void Queue(Packet packet) {
    if (story.pending.size() >= 64 || story.sent == ~0u) Failed(3);
    packet[5] = ++story.sent;
    story.pending.push_back(packet);
    DarkwatchOnlineEventRecord("campaign-story-queued", packet[5], packet[6], packet[7]);
}
bool FindActor(const uint8_t* base, const char* type, const char* name, uint32_t& found, uint32_t& space) {
    found = space = 0;
    const auto manager = Word(base, 0x4AC118), groups = Word(base, uint64_t(manager) + 4);
    if (!Span(base, manager, 8)) return 0;
    uint16_t count = 0;
    std::memcpy(&count, base + manager, 2);
    if (count > 256 || (count && !Span(base, groups, count * 4))) return 0;
    unsigned visited = 0;
    for (unsigned i = 0; i < count; ++i) {
        const auto group = Word(base, groups + i * 4), actors = Word(base, uint64_t(group) + 0x24);
        if (!Span(base, group, 0x28)) return 0;
        uint16_t size = 0; std::memcpy(&size, base + group + 0x20, 2);
        if (size > 4096 - visited || (size && !Span(base, actors, size * 4))) return 0;
        visited += size;
        for (unsigned j = 0; j < size; ++j) {
            const auto actor = Word(base, actors + j * 4);
            if (!NamedActor(base, actor, type, name)) continue;
            if (found) return 0;
            found = actor; space = Word(base, group);
        }
    }
    return true;
}
uint32_t FindDoor(const uint8_t* base, uint32_t id) {
    uint32_t actor = 0, space = 0;
    return id < std::size(kDoors) && FindActor(base, kDoors[id].type, kDoors[id].name, actor, space) ? actor : 0;
}
uint32_t Component(const uint8_t* base, uint32_t actor, uint32_t type, uint32_t size) {
    if (!Span(base, actor, 0x9C) || base[actor + 0x5E]) return 0;
    uint16_t count = 0; std::memcpy(&count, base + actor + 0x60, 2);
    const auto rows = Word(base, actor + 0x64);
    if (count > 128 || (count && !Span(base, rows, count * 8))) return 0;
    uint32_t result = 0;
    for (unsigned i = 0; i < count; ++i) {
        const auto part = Word(base, rows + i * 8 + 4);
        if (Word(base, part) != type) continue;
        if (result || !Span(base, part, size) || Word(base, part + 12) != actor) return 0;
        result = part;
    }
    return result;
}
bool DetPak(const uint8_t* base, uint32_t actor) {
    return NamedActor(base, actor, "DetPak", "DetPak_1") && Component(base, actor, 0x41C55C, 0xC8);
}
uint32_t FindDetPak(const uint8_t* base) {
    uint32_t actor = 0, space = 0;
    return FindActor(base, "DetPak", "DetPak_1", actor, space) && DetPak(base, actor) ? actor : 0;
}
uint32_t Horse(const X86Context& ctx, uint8_t* base, unsigned ordinal) {
    const char* name = ordinal ? "Horse_Player2" : "Horse_2";
    uint32_t horse = 0, space = 0;
    if (ordinal > 1 || !FindActor(base, "Horse", name, horse, space)) return 0;
    if (horse) return horse;
    uint32_t anchor = 0;
    if (!FindActor(base, "Horse", "Horse_2", anchor, space) || !anchor) return 0;
    const auto at = ctx.esp - 128;
    std::array<uint8_t, 128> saved; std::memcpy(saved.data(), base + at, saved.size());
    X86Context call = ctx; call.esp = at - 32;
    std::strcpy(reinterpret_cast<char*>(base + at), name);
    std::memset(base + at + 64, 0, 4);
    call.ecx = at + 64; kernel::CallGuest(call, 0x138FA, {at});
    call.ecx = kernel::CallGuest(call, 0x26366, {});
    horse = kernel::CallGuest(call, 0x21FC19, {at + 64, space, 1, 3});
    call.ecx = at + 64; kernel::CallGuest(call, 0x11C1A, {});
    std::memcpy(base + at, saved.data(), saved.size());
    return NamedActor(base, horse, "Horse", name) ? horse : 0;
}
bool Mount(const X86Context& ctx, uint8_t* base, uint32_t ordinal) {
    const auto player = Player(base, ordinal);
    if (ordinal > 1 || !RidingChapter(base) || !LocalPlayer(base, player) ||
        ctx.esp < 1024 || !Span(base, uint64_t(ctx.esp) - 1024, 1024)) return false;
    const char* name = ordinal ? "Horse_Player2" : "Horse_2";
    const auto horse = Horse(ctx, base, ordinal);
    const auto at = ctx.esp - 128;
    std::array<uint8_t, 128> saved;
    std::memcpy(saved.data(), base + at, saved.size());
    X86Context call = ctx; call.esp = at - 32;
    const bool valid = NamedActor(base, horse, "Horse", name);
    if (valid) {
        const uint32_t event[]{0x41E948, 0x116, player};
        std::memcpy(base + at, event, sizeof(event));
        call.ecx = horse; story.replay = true; story.mounting_horse = horse;
        kernel::CallGuest(call, 0x216560, {at});
        story.mounting_horse = 0; story.replay = false;
        DarkwatchOnlineEventRecord("campaign-horse-interact-applied", ordinal, horse, player);
    }
    std::memcpy(base + at, saved.data(), saved.size());
    return valid;
}
bool RidingValues(const RidingPacket& packet) {
    if (packet[8] > 1) return false;
    for (unsigned i = 9; i < packet.size(); ++i) {
        if (i < 25 && (i - 9) % 4 == 3 && packet[i]) return false;
        float value; std::memcpy(&value, &packet[i], 4);
        if (!std::isfinite(value) || (!packet[8] && packet[i])) return false;
    }
    return true;
}
void RidingTick(const X86Context& ctx, uint8_t* base, bool host) {
    // shortcut: original M02 horses only; trace other vehicles before extending this codec.
    if (!RidingChapter(base) || ctx.esp < 1024 || !Span(base, ctx.esp - 1024, 1024)) return;
    const auto ordinal = host ? 0u : 1u, player = Player(base, ordinal);
    const auto movement = Component(base, player, 0x41F878, 0x320);
    if (!LocalPlayer(base, player) || !movement) return;
    const auto now = Clock::now();
    if (now - story.riding_send >= std::chrono::milliseconds(8)) {
        RidingPacket packet{};
        const auto header = Message(0, 0x10004, ordinal);
        std::copy_n(header.begin(), 8, packet.begin());
        packet[5] = story.riding_sent + 1;
        if (!packet[5]) Failed(5);
        const auto horse = Word(base, movement + 0x180);
        const auto component = Component(base, horse, 0x41DA58, 0x1D4);
        if (NamedActor(base, horse, "Horse", ordinal ? "Horse_Player2" : "Horse_2") &&
            component && Word(base, component + 0x3C) == player) {
            packet[8] = 1;
            // Native matrices compare four XYZ vectors; the fourth lanes are not pose data.
            for (unsigned row = 0; row < 4; ++row)
                std::memcpy(packet.data() + 9 + row * 4, base + horse + 0x10 + row * 16, 12);
            std::memcpy(packet.data() + 25, base + component + 0x168, 12);
            std::memcpy(packet.data() + 28, base + component + 0xD8, 8);
        }
        if (RidingValues(packet) && DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet))) {
            story.riding_sent = packet[5]; story.riding_send = now;
        }
    }
    const auto& packet = story.riding;
    if (!packet[5] || packet[5] == story.riding_applied) return;
    const auto other = Player(base, packet[7]), other_movement = Component(base, other, 0x41F878, 0x320);
    if (!other_movement || LocalPlayer(base, other)) return;
    const auto parent = Word(base, other_movement + 0x180);
    X86Context call = ctx; const auto at = ctx.esp - 128; call.esp = at - 32;
    std::array<uint8_t, 128> saved; std::memcpy(saved.data(), base + at, saved.size());
    if (packet[8]) {
        const auto horse = Horse(call, base, packet[7]);
        const auto horse_component = Component(base, horse, 0x41DA58, 0x1D4);
        if (!horse_component) return;
        if (parent != horse) {
            if (parent) return;
            // Native network parent-field receiver uses this same retaining attachment helper.
            call.ecx = horse; kernel::CallGuest(call, 0x216743, {at});
            // ActorRef is an intrusive node: consume it at its constructed address, never copy its words.
            call.ecx = other_movement; call.esp = at;
            kernel::CallGuest(call, 0x9C995, {});
            // Complete StartDrivingVehicle's root lock and phase link, without the owner's camera.
            if (Word(base, horse_component + 0x3C) == other) {
                call.ecx = horse_component; call.esp = at - 32;
                kernel::CallGuest(call, 0x74E1F, {});
                call.ecx = horse_component;
                kernel::CallGuest(call, 0x77FE4, {});
            }
            DarkwatchOnlineEventRecord("campaign-horse-replica-attached", packet[7], horse, other);
        }
    } else if (NamedActor(base, parent, "Horse", packet[7] ? "Horse_Player2" : "Horse_2")) {
        call.ecx = other_movement; kernel::CallGuest(call, 0x9C3E2, {});
        DarkwatchOnlineEventRecord("campaign-horse-replica-detached", packet[7], parent, other);
    }
    std::memcpy(base + at, saved.data(), saved.size());
    story.riding_applied = packet[5];
}
void Acknowledge(const X86Context& ctx, uint8_t* base, uint32_t sequence) {
    const auto ack = Message(sequence, 0, 0);
    DarkwatchOnlineSendStory(ctx, base, ack.data(), sizeof(ack));
}
}


namespace {
bool CopyName(const uint8_t* base, uint32_t token, char* out) {
    std::memset(out, 0, 32);
    if (!token) return false;
    for (unsigned i = 0; i < 31; ++i) {
        if (!Span(base, uint64_t(token) + 2 + i, 1)) return false;
        out[i] = char(base[token + 2 + i]);
        if (!out[i]) return i > 0;
    }
    return false; // longer than the packet carries
}
// android: rebuild the checkpoint event the way 100EE5 does (FireCheckpointEvent), aimed at the same named
// actor, so this phone takes the checkpoint the other player reached, as local co-op shares one
bool ApplyCheckpoint(const X86Context& ctx, uint8_t* base, const CheckpointPacket& packet) {
    char type[32], name[32], point[32];
    std::memcpy(type, packet.data() + 8, 32); std::memcpy(name, packet.data() + 16, 32); std::memcpy(point, packet.data() + 24, 32);
    type[31] = name[31] = point[31] = 0;
    uint32_t target = 0, space = 0;
    if (!std::strcmp(type, "#player")) target = Player(base, name[0] == '1' ? 1 : 0);
    else if (!FindActor(base, type, name, target, space)) target = 0;
    if (!target) {
        DarkwatchOnlineEventRecord("campaign-checkpoint-no-target", packet[5], packet[7], 0);
        return false;
    }
    if (ctx.esp < 2048 || !Span(base, uint64_t(ctx.esp) - 1024, 1024)) return false;
    const uint32_t text = ctx.esp - 256, ref = ctx.esp - 320;
    std::array<uint8_t, 320> saved; std::memcpy(saved.data(), base + ref, saved.size());
    X86Context call = ctx; call.esp = ctx.esp - 768;
    const auto holder = kernel::CallGuest(call, 0x24C546, {8});
    if (!holder || !Span(base, holder, 8)) { std::memcpy(base + ref, saved.data(), saved.size()); return false; }
    const uint32_t words[2]{0x428D64, 0};
    std::memcpy(base + holder, words, 8);
    std::strcpy(reinterpret_cast<char*>(base + text), point);
    call.ecx = holder + 4; kernel::CallGuest(call, 0x138FA, {text});
    call.ecx = holder; const auto inner = kernel::CallGuest(call, 0x10025A, {});
    if (!inner || !Span(base, inner, 0x70)) { std::memcpy(base + ref, saved.data(), saved.size()); return false; }
    const auto table = Word(base, inner);
    call.ecx = inner; kernel::CallGuest(call, Word(base, table + 0x18), {packet[7]});
    std::memset(base + ref, 0, 8);
    call.ecx = target; const auto made = kernel::CallGuest(call, 0x216743, {ref});
    call.ecx = inner; kernel::CallGuest(call, Word(base, table + 0x14), {made});
    if (const auto link = Word(base, ref + 4)) { call.ecx = link; kernel::CallGuest(call, 0x1CA04, {ref}); }
    story.checkpoint_replay = true;
    call.ecx = inner; kernel::CallGuest(call, Word(base, table + 4), {0});
    story.checkpoint_replay = false;
    call.ecx = kernel::CallGuest(call, 0x76C90, {});
    kernel::CallGuest(call, 0x2290CF, {holder, inner});
    std::memcpy(base + ref, saved.data(), saved.size());
    LOGI("lan: checkpoint from the other player: %s at %s (%s), node %u", point, name, type, packet[7]);
    DarkwatchOnlineEventRecord("campaign-checkpoint-applied", packet[5], target, packet[7]);
    return true;
}
void CheckpointTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    if (story.checkpoint_in[5] && story.checkpoint_in[5] != story.checkpoint_applied) {
        story.checkpoint_applied = story.checkpoint_in[5];
        ApplyCheckpoint(ctx, base, story.checkpoint_in);
    }
    // sent unacknowledged a few times; the receiver keeps only the newest sequence
    if (story.checkpoint_sends && now - story.checkpoint_sent >= std::chrono::milliseconds(300) &&
        DarkwatchOnlineSendStory(ctx, base, story.checkpoint_out.data(), sizeof(story.checkpoint_out))) {
        --story.checkpoint_sends; story.checkpoint_sent = now;
    }
}
}


// ---- android: co-op trace (local and LAN), asked for by the user to learn what local co-op does at cinematics,
// doors, deaths and checkpoints. "coop:" lines in the session log, plus screenshots at the moments that matter.
extern void DarkwatchRequestShot();
namespace {
// local co-op's player records: same table as LAN, but read by row (the LAN ordinal field may differ)
uint32_t TracePlayer(const uint8_t* base, unsigned i) {
    const auto game = Word(base, 0x4AC9A0), rows = Word(base, uint64_t(game) + 0x54);
    uint16_t count = 0;
    if (!Span(base, uint64_t(game) + 0x50, 2)) return 0;
    std::memcpy(&count, base + game + 0x50, 2);
    if (i >= count || count > 4 || !Span(base, rows, count * 0x130)) return 0;
    const auto actor = Word(base, rows + i * 0x130 + 0x118);
    return Span(base, actor, 0x9C) ? actor : 0;
}
bool TwoPlayers(const uint8_t* base) {
    const auto game = Word(base, 0x4AC9A0);
    return (TracePlayer(base, 0) && TracePlayer(base, 1)) ||
           (Span(base, uint64_t(game) + 0x44, 4) && Word(base, uint64_t(game) + 0x44) == 2);
}
const char* Who(const uint8_t* base, uint32_t actor, char* out) {
    if (actor && actor == TracePlayer(base, 0)) return "P1";
    if (actor && actor == TracePlayer(base, 1)) return "P2";
    char type[32] = "", name[32] = "";
    if (Span(base, actor, 0x9C)) { CopyName(base, Word(base, actor + 0x54), name); CopyName(base, Word(base, actor + 0x50), type); }
    std::snprintf(out, 72, "%s(%s)", name[0] ? name : "?", type[0] ? type : "?");
    return out;
}
void Pos(const uint8_t* base, uint32_t actor, float* p) {
    p[0] = p[1] = p[2] = 0;
    if (Span(base, actor, 0x4C)) std::memcpy(p, base + actor + 0x40, 12);
}
Clock::time_point trace_sample{}, trace_shot{};
uint32_t trace_actor[2]{}; float trace_at[2][3]{};
std::array<bool, 0x400> trace_seen{};
void Shot(Clock::time_point now) {
    if (now - trace_shot < std::chrono::milliseconds(900)) return;
    trace_shot = now; DarkwatchRequestShot();
}
void TraceSample(const uint8_t* base, Clock::time_point now) {
    if (now - trace_sample < std::chrono::milliseconds(500)) return;
    const bool periodic = now - trace_sample >= std::chrono::seconds(3) || trace_sample == Clock::time_point{};
    static Clock::time_point last_line{};
    trace_sample = now;
    float p[2][3]{};
    for (unsigned i = 0; i < 2; ++i) {
        const auto actor = TracePlayer(base, i);
        Pos(base, actor, p[i]);
        if (trace_actor[i]) {
            const float x = p[i][0] - trace_at[i][0], y = p[i][1] - trace_at[i][1], z = p[i][2] - trace_at[i][2];
            const float jump = std::sqrt(x * x + y * y + z * z);
            if (actor != trace_actor[i] || jump > 12.0f) {
                LOGI("coop: P%u jumped %.1f units (%.1f %.1f %.1f) -> (%.1f %.1f %.1f)%s dead=%u", i + 1, jump,
                     trace_at[i][0], trace_at[i][1], trace_at[i][2], p[i][0], p[i][1], p[i][2],
                     actor != trace_actor[i] ? " new actor" : "", actor ? (Word(base, actor + 0x90) & 2) >> 1 : 9u);
                Shot(now);
            }
        }
        trace_actor[i] = actor; std::memcpy(trace_at[i], p[i], 12);
    }
    if (now - last_line >= std::chrono::seconds(3)) {
        last_line = now;
        const float x = p[0][0] - p[1][0], y = p[0][1] - p[1][1], z = p[0][2] - p[1][2];
        LOGI("coop: P1 (%.1f %.1f %.1f) dead=%u  P2 (%.1f %.1f %.1f) dead=%u  apart %.1f", p[0][0], p[0][1], p[0][2],
             TracePlayer(base, 0) ? (Word(base, TracePlayer(base, 0) + 0x90) & 2) >> 1 : 9u, p[1][0], p[1][1], p[1][2],
             TracePlayer(base, 1) ? (Word(base, TracePlayer(base, 1) + 0x90) & 2) >> 1 : 9u, std::sqrt(x * x + y * y + z * z));
    }
    (void)periodic;
}
}
void DarkwatchCoopTraceMessage(const X86Context& ctx, uint8_t* base) {
    if (!TwoPlayers(base)) return;
    const auto now = Clock::now();
    TraceSample(base, now);
    const auto message = Word(base, uint64_t(ctx.esp) + 4);
    if (!Span(base, message, 12)) return;
    const auto event = Word(base, message + 4), ret = Word(base, ctx.esp);
    char a[72], b[72];
    const bool player = ctx.ecx && (ctx.ecx == TracePlayer(base, 0) || ctx.ecx == TracePlayer(base, 1));
    // android: how a Reaper wakes: every message the reapers get (each id at most once per 3 s per reaper),
    // with its words, to compare the phone where it woke with the one where it slept
    if (Span(base, ctx.ecx, 0x9C) && Name(base, Word(base, ctx.ecx + 0x50), "Reaper") && event != 0x1E) {
        static std::map<uint64_t, Clock::time_point> last;
        static unsigned lines = 0;
        auto& when = last[(uint64_t(ctx.ecx) << 32) | event];
        if (lines < 3000 && now - when >= std::chrono::seconds(3)) {
            when = now; ++lines;
            uint32_t w[4]{}; for (int k = 0; k < 4; ++k) w[k] = Span(base, message + 8 + 4 * k, 4) ? Word(base, message + 8 + 4 * k) : 0;
            char c[72];
            const bool actor = Span(base, w[0], 0x9C) && Word(base, w[0] + 0x54);
            LOGI("coop: reaper %s gets %X (%08X: %08X %08X %08X %08X%s%s) from %06X", Who(base, ctx.ecx, a), event,
                 Word(base, message), w[0], w[1], w[2], w[3], actor ? " = " : "", actor ? Who(base, w[0], c) : "", ret);
        }
    }
    switch (event) {
    case 0x1E: case 0x1F: case 0x23A: {
        float to[3]{}; if (Span(base, message, 20)) std::memcpy(to, base + message + 8, 12);
        LOGI("coop: place %X %s to (%.1f %.1f %.1f) from %06X", event, Who(base, ctx.ecx, a), to[0], to[1], to[2], ret);
        if (event == 0x1E) Shot(now);
        return;
    }
    case 0x116: case 0x117: {
        const auto value = Word(base, message + 8);
        LOGI("coop: %s %s value %s from %06X", event == 0x116 ? "interact" : "lock", Who(base, ctx.ecx, a),
             event == 0x116 ? Who(base, value, b) : (value ? "locked" : "unlocked"), ret);
        return;
    }
    case 0x138: case 0x139: {
        float at[3]; Pos(base, ctx.ecx, at);
        LOGI("coop: %s %s at (%.1f %.1f %.1f) from %06X", event == 0x138 ? "kill" : "dead", Who(base, ctx.ecx, a),
             at[0], at[1], at[2], ret);
        if (player) Shot(now);
        return;
    }
    case 0x15C:
        LOGI("coop: checkpoint touch %s from %06X", Who(base, ctx.ecx, a), ret);
        Shot(now);
        return;
    default:
        // every other message once, with who got it: what else co-op does
        if (event < trace_seen.size() && !trace_seen[event]) {
            trace_seen[event] = true;
            LOGI("coop: first message %X to %s from %06X", event, Who(base, ctx.ecx, a), ret);
        }
    }
}
void DarkwatchCoopTraceCinematic(const uint8_t* base, uint32_t id, uint32_t ret, bool start) {
    if (!TwoPlayers(base)) return;
    LOGI("coop: cinematic %u %s from %06X", id, start ? "starts" : "ends", ret);
    Shot(Clock::now());
}
void DarkwatchCoopTraceCheckpoint(const uint8_t* base, const char* point, uint32_t target) {
    if (!TwoPlayers(base)) return;
    char a[72];
    LOGI("coop: checkpoint %s at %s", point, Who(base, target, a));
}
void DarkwatchCoopTraceTrigger(const uint8_t* base, uint32_t trigger, uint32_t actor) {
    if (!TwoPlayers(base)) return;
    static unsigned count = 0;
    if (count++ > 2000) return;
    float at[3]{}; if (Span(base, trigger, 0x8C)) std::memcpy(at, base + trigger + 0x80, 12);
    char a[72];
    LOGI("coop: trigger %08X at (%.1f %.1f %.1f) entered by %s, uses %d", trigger, at[0], at[1], at[2],
         Who(base, actor, a), Span(base, trigger, 0x28) ? int(Word(base, trigger + 0x24)) : 0);
}

// android: name every trigger volume a player sets off on this phone, to follow where the phones part ways
X86_FUNC(sub_002227F1) {
    const auto actor = Word(base, uint64_t(ctx.esp) + 4);
    const bool player = actor && (actor == Player(base, 0) || actor == Player(base, 1));
    if (player) DarkwatchCoopTraceTrigger(base, ctx.ecx, actor);
    // android: whoever gets somewhere first finishes it: a one-shot trigger the client's player sets off is set
    // off on the host as well (the level exit, for one, only works there)
    uint32_t remote = 0; bool host = false;
    if (player && !story.trigger_replay && LocalPlayer(base, actor) && Span(base, ctx.ecx, 0x8C) &&
        (Word(base, ctx.ecx) == 0x4428EC || Word(base, ctx.ecx) == 0x442904) && int(Word(base, ctx.ecx + 0x24)) >= 1 &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host) && !host) {
        TriggerPacket packet{};
        packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
        packet[5] = ++story.trigger_seq; packet[6] = 0x10006;
        std::memcpy(packet.data() + 7, base + ctx.ecx + 0x80, 12); packet[10] = Word(base, ctx.ecx);
        if (Position(packet.data() + 7) && story.trigger_out.size() < 32) {
            story.trigger_out.push_back(packet); if (!story.trigger_sends) story.trigger_sends = 3;
        }
    }
    if (false && player && DarkwatchOnlineCharacterWireEnabled(ctx, base) && Span(base, ctx.ecx, 0x40)) {
        static unsigned seen = 0;
        const auto owner = Word(base, ctx.ecx + 0xC);
        char name[32] = "?", type[32] = "?";
        if (Span(base, owner, 0x9C)) { CopyName(base, Word(base, owner + 0x54), name); CopyName(base, Word(base, owner + 0x50), type); }
        if (seen++ < 300)
            LOGI("lan: trigger %s (%s) entered by %s player, uses %d", name, type,
                 LocalPlayer(base, actor) ? "local" : "remote", int(Word(base, ctx.ecx + 0x24)));
    }
    __imp__sub_002227F1(ctx, base);
}
// android: a checkpoint event executing here (FireCheckpointEvent's 42D32C event) is sent to the other phone
X86_FUNC(sub_00100277) {
    uint32_t remote = 0; bool host = false;
    const auto holder = Word(base, uint64_t(ctx.ecx) + 0x54), target = Word(base, uint64_t(ctx.ecx) + 0x5C);
    if (Span(base, ctx.ecx, 0x70) && Word(base, ctx.ecx) == 0x42D32C && Span(base, holder, 8) && Word(base, holder) == 0x428D64) {
        char point[32] = "?"; CopyName(base, Word(base, holder + 4), point);
        DarkwatchCoopTraceCheckpoint(base, point, target);
    }
    if (!story.checkpoint_replay && Span(base, ctx.ecx, 0x70) && Word(base, ctx.ecx) == 0x42D32C &&
        Span(base, holder, 8) && Word(base, holder) == 0x428D64 && Span(base, target, 0x9C) &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        CheckpointPacket packet{};
        packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
        packet[6] = 0x10006; packet[7] = Word(base, ctx.ecx + 0x6C);
        char text[32];
        bool ok;
        // local co-op keeps one checkpoint for both; here each phone fires it at its own player, whose actor
        // name differs between the phones: name the player by ordinal instead
        if (target == Player(base, 0) || target == Player(base, 1)) {
            std::memset(text, 0, 32); std::strcpy(text, "#player"); std::memcpy(packet.data() + 8, text, 32);
            std::memset(text, 0, 32); text[0] = target == Player(base, 0) ? '0' : '1'; std::memcpy(packet.data() + 16, text, 32);
            ok = true;
        } else {
            ok = CopyName(base, Word(base, target + 0x50), text); std::memcpy(packet.data() + 8, text, 32);
            ok = ok && CopyName(base, Word(base, target + 0x54), text); std::memcpy(packet.data() + 16, text, 32);
        }
        ok = ok && CopyName(base, Word(base, holder + 4), text); std::memcpy(packet.data() + 24, text, 32);
        if (ok) {
            packet[5] = ++story.checkpoint_seq;
            story.checkpoint_out = packet; story.checkpoint_sends = 5; story.checkpoint_sent = {};
            LOGI("lan: checkpoint reached here: %s at %s, sent to the other player",
                 reinterpret_cast<const char*>(packet.data() + 24), reinterpret_cast<const char*>(packet.data() + 16));
            DarkwatchOnlineEventRecord("campaign-checkpoint-sent", packet[5], target, packet[7]);
        } else DarkwatchOnlineEventRecord("campaign-checkpoint-unnamed", target, holder, 0);
    }
    __imp__sub_00100277(ctx, base);
}

namespace {
bool ApplyDoor(const X86Context& ctx, uint8_t* base, const Packet& packet) {
    const auto actor = FindDoor(base, packet[8]);
    const auto value = packet[6] == 0x116 ? (packet[7] == 2 ? 0 : Player(base, packet[7])) : packet[7];
    if (!actor || (packet[6] == 0x116 && packet[7] < 2 && !value)) return false;
    const uint32_t event[]{0x41E948, packet[6], value, 0, 0, 0};
    X86Context call = ctx; call.esp -= 64;
    std::memcpy(base + call.esp, event, sizeof(event));
    call.ecx = actor; story.replay = true;
    kernel::CallGuest(call, 0x216560, {call.esp});
    story.replay = false;
    return true;
}
float Gap(const uint8_t* base, uint32_t a, uint32_t b) {
    float p[3], q[3]; std::memcpy(p, base + a + 0x40, 12); std::memcpy(q, base + b + 0x40, 12);
    const float x = p[0] - q[0], y = p[1] - q[1], z = p[2] - q[2];
    return std::sqrt(x * x + y * y + z * z);
}
// the living actor of this type and name nearest the other phone's position (spawned names can repeat)
uint32_t NearestNamed(const uint8_t* base, const char* type, const char* name, const float* at) {
    const auto manager = Word(base, 0x4AC118), groups = Word(base, uint64_t(manager) + 4);
    if (!Span(base, manager, 8)) return 0;
    uint16_t count = 0; std::memcpy(&count, base + manager, 2);
    if (count > 256 || (count && !Span(base, groups, count * 4))) return 0;
    // AI moves the same enemy differently on each phone: any distance, nearest first
    uint32_t best = 0; float nearest = 1e9f;
    for (unsigned i = 0; i < count; ++i) {
        const auto group = Word(base, groups + i * 4), actors = Word(base, uint64_t(group) + 0x24);
        if (!Span(base, group, 0x28)) return 0;
        uint16_t size = 0; std::memcpy(&size, base + group + 0x20, 2);
        if (size > 4096 || (size && !Span(base, actors, size * 4))) return 0;
        for (unsigned j = 0; j < size; ++j) {
            const auto actor = Word(base, actors + j * 4);
            if (!NamedActor(base, actor, type, name) || (Word(base, actor + 0x90) & 2)) continue;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            const float x = p[0] - at[0], y = p[1] - at[1], z = p[2] - at[2], d = std::sqrt(x * x + y * y + z * z);
            if (d < nearest) { nearest = d; best = actor; }
        }
    }
    return best;
}
uint32_t NameHash(const uint8_t* base, uint32_t actor) {
    char type[32], name[32];
    if (!CopyName(base, Word(base, actor + 0x50), type) || !CopyName(base, Word(base, actor + 0x54), name)) return 0;
    uint32_t h = 2166136261u;
    for (const char* c : {static_cast<const char*>(type), "|", static_cast<const char*>(name)})
        for (; *c; ++c) { h ^= uint8_t(*c); h *= 16777619u; }
    return h ? h : 1;
}
// a character the AI moves: not a player, alive, a networked actor (4432DC part) or a character controller
// (41F878), and none of the props whose names say what they are
bool Enemy(const uint8_t* base, uint32_t actor) {
    if (!Span(base, actor, 0x9C) || base[actor + 0x5E] || (Word(base, actor + 0x90) & 2) ||
        actor == Player(base, 0) || actor == Player(base, 1)) return false;
    if (!Component(base, actor, 0x4432DC, 0x24) && !Component(base, actor, 0x41F878, 0x320)) return false;
    char type[32];
    if (!CopyName(base, Word(base, actor + 0x50), type)) return false;
    for (const char* prop : {"Door", "Pickup", "Speaker", "Trigger", "Rune", "Crate", "Bottle", "Carcass", "Horse"})
        if (std::strstr(type, prop)) return false;
    return true;
}
template <typename F> void EachActor(const uint8_t* base, F&& f) {
    const auto manager = Word(base, 0x4AC118), groups = Word(base, uint64_t(manager) + 4);
    if (!Span(base, manager, 8)) return;
    uint16_t count = 0; std::memcpy(&count, base + manager, 2);
    if (count > 256 || (count && !Span(base, groups, count * 4))) return;
    for (unsigned i = 0; i < count; ++i) {
        const auto group = Word(base, groups + i * 4), actors = Word(base, uint64_t(group) + 0x24);
        if (!Span(base, group, 0x28)) return;
        uint16_t size = 0; std::memcpy(&size, base + group + 0x20, 2);
        if (size > 4096 || (size && !Span(base, actors, size * 4))) return;
        for (unsigned j = 0; j < size; ++j) f(Word(base, actors + j * 4));
    }
}
// how far an enemy is from this phone's player and from the other phone's
void PlayerGaps(const uint8_t* base, uint32_t actor, float& mine, float& theirs) {
    mine = theirs = 1e9f;
    for (uint32_t i = 0; i < 2; ++i) {
        const auto p = Player(base, i);
        if (!p || !Span(base, p, 0x4C)) continue;
        (LocalPlayer(base, p) ? mine : theirs) = Gap(base, actor, p);
    }
}
// step 1 of the enemy sync: each enemy is led by the phone whose player is nearer to it (the one fighting it;
// the host leading everything kept pulling an enemy the client had woken back to where the host's still slept).
// Each phone sends where the enemies it leads are (those that moved, and each at least every 2 s); the other
// keeps its own AI but puts such an enemy back where the leader has it once they drift 1.5 units apart.
void EnemyTick(const X86Context& ctx, uint8_t* base, bool host, Clock::time_point now) {
    if (now - story.enemy_scan >= std::chrono::milliseconds(150)) {
        story.enemy_scan = now;
        static Clock::time_point full{};
        const bool all = now - full >= std::chrono::seconds(2);
        if (all) full = now;
        std::vector<std::array<uint32_t, 5>> moved;
        EachActor(base, [&](uint32_t actor) {
            if (moved.size() >= 12 || !Enemy(base, actor)) return;
            float mine, theirs; PlayerGaps(base, actor, mine, theirs);
            if (mine > theirs) return;
            const auto hash = NameHash(base, actor);
            if (!hash) return;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return;
            auto it = story.enemy_sent.find(hash ^ actor);
            if (!all && it != story.enemy_sent.end()) {
                const float x = p[0] - it->second[0], y = p[1] - it->second[1], z = p[2] - it->second[2];
                if (x * x + y * y + z * z < 0.3f * 0.3f) return;
            }
            story.enemy_sent[hash ^ actor] = {p[0], p[1], p[2]};
            std::array<uint32_t, 5> e{hash, 0, 0, 0, 0}; std::memcpy(e.data() + 1, p, 12);
            moved.push_back(e);
            static unsigned noted = 0;
            if (noted++ < 40) { char n[32] = "?", t[32] = "?"; CopyName(base, Word(base, actor + 0x54), n); CopyName(base, Word(base, actor + 0x50), t);
                LOGI("lan: enemy position sync: %s (%s) at (%.1f %.1f %.1f)", n, t, p[0], p[1], p[2]); }
        });
        if (story.enemy_sent.size() > 512) story.enemy_sent.clear();
        for (size_t i = 0; i < moved.size(); i += 4) {
            EnemyPacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = 0x10009;
            const auto n = std::min<size_t>(4, moved.size() - i); packet[6] = uint32_t(n);
            for (size_t k = 0; k < n; ++k) std::memcpy(packet.data() + 7 + 5 * k, moved[i + k].data(), 20);
            DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet));
        }
    }
    unsigned budget = 8;
    while (budget-- && !story.enemy_apply.empty()) {
        const auto e = story.enemy_apply.front(); story.enemy_apply.pop_front();
        float at[3]; std::memcpy(at, e.data() + 1, 12);
        uint32_t best = 0; float nearest = 1e9f;
        EachActor(base, [&](uint32_t actor) {
            if (!Enemy(base, actor) || NameHash(base, actor) != e[0]) return;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            const float x = p[0] - at[0], y = p[1] - at[1], z = p[2] - at[2], d = std::sqrt(x * x + y * y + z * z);
            if (d < nearest) { nearest = d; best = actor; }
        });
        if (!best || nearest < 1.5f) continue;
        // this phone's player is the nearer one (by 1 unit, so the two never both give way): it leads this enemy
        float mine, theirs; PlayerGaps(base, best, mine, theirs);
        if (mine + 1.0f < theirs) continue;
        const uint32_t event[]{0x41E948, 0x1E, 0, 0, 0, 1};
        X86Context call = ctx; call.esp -= 64;
        std::memcpy(base + call.esp, event, sizeof(event));
        std::memcpy(base + call.esp + 8, at, 12);
        call.ecx = best; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false;
        static unsigned noted = 0;
        if (noted++ < 64) { char n[32] = "?"; CopyName(base, Word(base, best + 0x54), n);
            LOGI("lan: enemy %s was %.1f units off the other phone's, moved to (%.1f %.1f %.1f)", n, nearest, at[0], at[1], at[2]); }
    }
}
void KillTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    while (!story.kill_apply.empty()) {
        const auto packet = story.kill_apply.front(); story.kill_apply.pop_front();
        char type[32], name[32]; float at[3];
        std::memcpy(at, packet.data() + 8, 12);
        std::memcpy(type, packet.data() + 11, 32); std::memcpy(name, packet.data() + 19, 32); type[31] = name[31] = 0;
        const auto actor = NearestNamed(base, type, name, at);
        if (!actor) { DarkwatchOnlineEventRecord("campaign-kill-missing", packet[5], 0, 0); continue; }
        // the native "Kill" message (0x138) the scripts use; its own death then runs here as it did there
        const uint32_t event[]{0x41E948, 0x138, 0, 0, 0, 0};
        X86Context call = ctx; call.esp -= 64;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false;
        static unsigned noted = 0;
        if (noted++ < 128) LOGI("lan: enemy %s (%s) killed by the other player, killed here too", name, type);
        DarkwatchOnlineEventRecord("campaign-kill-applied", packet[5], actor, Word(base, actor + 0x90));
    }
    if (!story.kill_out.empty() && now - story.kill_sent >= std::chrono::milliseconds(150) &&
        DarkwatchOnlineSendStory(ctx, base, story.kill_out.front().data(), sizeof(KillPacket))) {
        story.kill_sent = now;
        if (!--story.kill_sends) { story.kill_out.pop_front(); story.kill_sends = story.kill_out.empty() ? 0 : 3; }
    }
}
std::string DoorKey(const char* type, const char* name, uint32_t event, uint32_t value) {
    std::string key = std::string(type) + '|' + name + '|' + std::to_string(event);
    if (event == 0x117) key += '|' + std::to_string(value);
    return key;
}
void NamedDoorTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    KillTick(ctx, base, now);
    while (!story.named_apply.empty()) {
        const auto packet = story.named_apply.front(); story.named_apply.pop_front();
        char type[32], name[32];
        std::memcpy(type, packet.data() + 8, 32); std::memcpy(name, packet.data() + 16, 32); type[31] = name[31] = 0;
        uint32_t actor = 0, space = 0;
        if (!FindActor(base, type, name, actor, space) || !actor) {
            DarkwatchOnlineEventRecord("campaign-named-door-missing", packet[5], packet[6], packet[7]);
            continue;
        }
        auto& count = story.door_count[DoorKey(type, name, packet[6], packet[7])];
        if (++count[1] <= count[0]) {  // done here already (by this phone's own script)
            DarkwatchOnlineEventRecord("campaign-named-door-already", packet[5], packet[6], packet[7]);
            continue;
        }
        ++count[0];
        const auto value = packet[6] == 0x116 ? (packet[7] < 2 ? Player(base, packet[7]) : 0) : packet[7];
        const uint32_t event[]{packet[24], packet[6], value, 0, 0, 0};
        X86Context call = ctx; call.esp -= 64;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false;
        static unsigned noted = 0;
        if (noted++ < 64) LOGI("lan: door %s event %X value %u from the other player", name, packet[6], packet[7]);
    }
    if (!story.named_out.empty() && now - story.named_sent >= std::chrono::milliseconds(200) &&
        DarkwatchOnlineSendStory(ctx, base, story.named_out.front().data(), sizeof(DoorPacket))) {
        story.named_sent = now;
        if (!--story.named_sends) { story.named_out.pop_front(); story.named_sends = story.named_out.empty() ? 0 : 4; }
    }
}
// every trigger volume the scans visit, so the host can find the one the client set off (by position)
std::set<uint32_t> g_triggers;
void TriggerTick(const X86Context& ctx, uint8_t* base, bool host, Clock::time_point now) {
    while (host && !story.trigger_apply.empty()) {
        const auto packet = story.trigger_apply.front(); story.trigger_apply.pop_front();
        float at[3]; std::memcpy(at, packet.data() + 7, 12);
        uint32_t found = 0;
        for (auto it = g_triggers.begin(); it != g_triggers.end();) {
            const auto t = *it;
            if (!Span(base, t, 0x8C) || (Word(base, t) != 0x4428EC && Word(base, t) != 0x442904)) { it = g_triggers.erase(it); continue; }
            float p[3]; std::memcpy(p, base + t + 0x80, 12);
            if (Word(base, t) == packet[10] && std::fabs(p[0] - at[0]) < 0.05f && std::fabs(p[1] - at[1]) < 0.05f &&
                std::fabs(p[2] - at[2]) < 0.05f) { found = t; break; }
            ++it;
        }
        uint32_t player = 0;
        for (uint32_t i = 0; i < 2; ++i) if (Player(base, i) && LocalPlayer(base, Player(base, i))) player = Player(base, i);
        static unsigned noted = 0;
        if (!found || !player || int(Word(base, found + 0x24)) < 1) {
            DarkwatchOnlineEventRecord("campaign-trigger-remote-skipped", found, player, found ? Word(base, found + 0x24) : 0);
            if (noted++ < 64) LOGI("lan: trigger at (%.1f %.1f %.1f) set off by the other player: %s here", at[0], at[1], at[2],
                                   !found ? "not found" : !player ? "no player" : "already used");
            continue;
        }
        X86Context call = ctx; call.esp -= 64; call.ecx = found;
        story.trigger_replay = true;
        kernel::CallGuest(call, 0x2227F1, {player});
        story.trigger_replay = false;
        DarkwatchOnlineEventRecord("campaign-trigger-remote-applied", found, player, packet[5]);
        if (noted++ < 64) LOGI("lan: trigger at (%.1f %.1f %.1f) set off by the other player, set off here too", at[0], at[1], at[2]);
    }
    if (!host && !story.trigger_out.empty() && now - story.trigger_sent >= std::chrono::milliseconds(200) &&
        DarkwatchOnlineSendStory(ctx, base, story.trigger_out.front().data(), sizeof(TriggerPacket))) {
        story.trigger_sent = now;
        if (!--story.trigger_sends) { story.trigger_out.pop_front(); story.trigger_sends = story.trigger_out.empty() ? 0 : 3; }
    }
}
void DoorTick(const X86Context& ctx, uint8_t* base, bool host, Clock::time_point now) {
    TriggerTick(ctx, base, host, now);
    NamedDoorTick(ctx, base, now);
    while (host && !story.door_apply.empty()) {
        const auto packet = story.door_apply.front(); story.door_apply.pop_front();
        const bool done = ApplyDoor(ctx, base, packet);
        DarkwatchOnlineEventRecord(done ? "campaign-door-from-client" : "campaign-door-from-client-missing",
                                   packet[6], packet[7], packet[8]);
    }
    if (!host && !story.door_out.empty() && now - story.door_sent >= std::chrono::milliseconds(250)) {
        if (DarkwatchOnlineSendStory(ctx, base, story.door_out.front().data(), sizeof(Packet))) {
            story.door_sent = now;
            if (!--story.door_sends) { story.door_out.pop_front(); story.door_sends = story.door_out.empty() ? 0 : 4; }
        }
    }
}
// local co-op brings a respawned player back beside the other; here a respawn lands at the level's start, behind
// doors the other player opened. A far jump away from the other player, outside cinematics, is taken as that.
void RespawnTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    uint32_t mine = 0, theirs = 0;
    for (unsigned ordinal = 0; ordinal < 2; ++ordinal)
        if (const auto actor = Player(base, ordinal)) (LocalPlayer(base, actor) ? mine : theirs) = actor;
    if (!mine || !theirs) { story.watch_actor = 0; return; }
    float at[3]; std::memcpy(at, base + mine + 0x40, 12);
    if (!std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2])) return;
    if (story.watch_actor) {
        const float x = at[0] - story.watch_at[0], y = at[1] - story.watch_at[1], z = at[2] - story.watch_at[2];
        const float jump = std::sqrt(x * x + y * y + z * z), gap = Gap(base, mine, theirs);
        if ((jump > 25.0f || story.watch_actor != mine) && gap > 20.0f && now >= story.quiet_until &&
            !story.regroup_left) {
            uint32_t bits = 0; std::memcpy(&bits, &jump, 4);
            DarkwatchOnlineEventRecord("campaign-respawn-seen", bits, story.watch_actor != mine, mine);
            // local co-op respawns at the shared checkpoint, not beside the other player: only noted now
            // that checkpoints reach both phones
        }
    }
    story.watch_actor = mine; std::memcpy(story.watch_at, at, 12);
}
}
void DarkwatchOnlineStoryReset() { story = {}; DarkwatchOnlineCinematicReset(); }
bool DarkwatchOnlineStoryDrained() { return story.pending.empty() && !story.incoming[5]; }

bool DarkwatchOnlineQueueCinematic(const X86Context& ctx, uint8_t* base, uint32_t kind, uint32_t value, uint32_t time) {
    uint32_t remote = 0; bool host = false;
    float seconds; std::memcpy(&seconds, &time, 4);
    if (!Context(ctx, base, remote, host) || !host ||
        (kind == 0x10001 ? (!DarkwatchOnlineCinematicResource(value) || time) :
         kind != 0x10002 || value > 2 || !std::isfinite(seconds) || seconds < 0 || seconds > 60)) return false;
    auto packet = Message(0, kind, value); packet[8] = time;
    if (kind == 0x10001) packet[9] = DarkwatchOnlineCinematicNode(value);
    Queue(packet); return true;
}

extern bool DarkwatchOnlineCinematicHostStart(const X86Context&, uint8_t*, uint32_t);
extern bool DarkwatchOnlineCinematicPlayed(uint32_t);
extern uint32_t DarkwatchOnlineCinematicNode(uint32_t);
extern void DarkwatchOnlineCinematicSetNode(uint32_t, uint32_t);
extern uint32_t DarkwatchOnlineCinematicRegroupDue();
// android: local co-op brings the player who stayed behind along. Move this phone's player next to the other,
// with the native teleport message the authored regroups use (216560 0x1E), when they are farther than `range`.
bool DarkwatchOnlineRegroupTo(const X86Context& ctx, uint8_t* base, const float* target, const char* why) {
    uint32_t mine = 0;
    for (unsigned ordinal = 0; ordinal < 2; ++ordinal)
        if (const auto actor = Player(base, ordinal); actor && LocalPlayer(base, actor)) mine = actor;
    if (!mine || !Position(reinterpret_cast<const uint32_t*>(target))) return false;
    float at[3]; std::memcpy(at, base + mine + 0x40, 12);
    const float dx = at[0] - target[0], dy = at[1] - target[1], dz = at[2] - target[2];
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (!(distance > 6.0f)) return false;
    float to[3]{target[0], target[1] + 0.5f, target[2]};
    uint32_t event[6]{0x41E948, 0x1E, 0, 0, 0, 1};
    std::memcpy(event + 2, to, 12);
    X86Context call = ctx; call.esp -= 64;
    std::memcpy(base + call.esp, event, sizeof(event));
    call.ecx = mine; story.replay = true;
    kernel::CallGuest(call, 0x216560, {call.esp});
    story.replay = false;
    LOGI("lan: regroup (%s): moved %.1f units", why, distance);
    uint32_t far = 0; std::memcpy(&far, &distance, 4);
    DarkwatchOnlineEventRecord("campaign-regroup-to", far, 0, mine);
    return true;
}
bool DarkwatchOnlineRegroup(const X86Context& ctx, uint8_t* base, float range, const char* why) {
    uint32_t remote = 0; bool host = false;
    if (!Context(ctx, base, remote, host)) return false;
    uint32_t mine = 0, theirs = 0;
    for (unsigned ordinal = 0; ordinal < 2; ++ordinal) {
        const auto actor = Player(base, ordinal);
        if (!actor) return false;
        (LocalPlayer(base, actor) ? mine : theirs) = actor;
    }
    if (!mine || !theirs || mine == theirs) return false;
    float a[3], b[3];
    std::memcpy(a, base + mine + 0x40, 12); std::memcpy(b, base + theirs + 0x40, 12);
    if (!Position(reinterpret_cast<const uint32_t*>(b))) return false;
    const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    uint32_t far = 0; std::memcpy(&far, &distance, 4);
    if (!(distance > range)) {
        DarkwatchOnlineEventRecord("campaign-regroup-near", far, host, 0);
        return false;
    }
    b[1] += 0.5f; // stand beside, not inside, the other player
    uint32_t event[6]{0x41E948, 0x1E, 0, 0, 0, 1};
    std::memcpy(event + 2, b, 12);
    X86Context call = ctx; call.esp -= 64;
    std::memcpy(base + call.esp, event, sizeof(event));
    call.ecx = mine; story.replay = true;
    kernel::CallGuest(call, 0x216560, {call.esp});
    story.replay = false;
    LOGI("lan: regroup (%s): moved %.1f units to the other player", why, distance);
    DarkwatchOnlineEventRecord("campaign-regroup", far, host, mine);
    return true;
}
void DarkwatchOnlineRequestCinematic(const X86Context& ctx, uint8_t* base, uint32_t id) {
    uint32_t remote = 0; bool host = false;
    if (!Context(ctx, base, remote, host) || host || !DarkwatchOnlineCinematicResource(id)) return;
    story.request_id = id; story.request_started = Clock::now(); story.request_sent = {};
}
void DarkwatchOnlineCinematicEndedOnClient(const X86Context& ctx, uint8_t* base, uint32_t value, uint32_t time) {
    uint32_t remote = 0; bool host = false;
    if (!Context(ctx, base, remote, host) || host || value > 2) return;
    story.skip_value = value; story.skip_time = time; story.skip_sends = 4; story.skip_sent = {}; ++story.skip_seq;
    DarkwatchOnlineEventRecord("campaign-cinematic-skip-to-host", value, time, story.skip_seq);
}
extern bool DarkwatchOnlineCinematicEndHere(const X86Context&, uint8_t*, uint32_t, uint32_t);
// the game's own quit-to-menu end (the pause menu's Quit calls it on 17595's game object)
void QuitToMenu(const X86Context& ctx, uint8_t* base) {
    X86Context call = ctx; call.esp -= 64;
    const auto game = kernel::CallGuest(call, 0x17595, {});
    if (game) { call = ctx; call.esp -= 64; call.ecx = game; kernel::CallGuest(call, 0xC326C, {}); }
}
void AliveTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    const bool ready = DarkwatchOnlineCampaignReady(ctx, base);
    if (!ready || story.alive_lost) { story.alive_ready = false; return; }
    // a fresh start for every level: loading and the movies between levels send nothing
    if (!story.alive_ready) { story.alive_ready = true; story.alive_heard = now; }
    // the 1 s heartbeat over the native one-way message seems to end the native session 10-20 s into a level
    // (v3.12.42/43 both dropped there): off; a drop is left to the native session's own notice
    return;
    if (now - story.alive_sent >= std::chrono::seconds(1)) {
        AlivePacket packet{kMagic, 2, 0, 0, 0, 0x10007};
        std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
        if (DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet))) story.alive_sent = now;
    }
    if (now - story.alive_heard < std::chrono::seconds(15)) return;
    story.alive_lost = true;
    LOGI("lan: nothing from the other player for 15 s: it is gone, back to the main menu");
    DarkwatchLanMarkPeerLost();
    QuitToMenu(ctx, base);
}
void DarkwatchOnlineStoryTick(const X86Context& ctx, uint8_t* base) {
    // the native session ended (the other phone quit or dropped): if this level still runs 3 s later, leave it
    static Clock::time_point quit_due{};
    if (DarkwatchLanTakeQuitGame()) quit_due = Clock::now() + std::chrono::seconds(3);
    if (quit_due != Clock::time_point{} && Clock::now() >= quit_due) {
        quit_due = {};
        LOGI("lan: the co-op session ended during the level: back to the main menu");
        DarkwatchOnlineEventRecord("campaign-quit-to-menu", 0, 0, 0);
        QuitToMenu(ctx, base);
        return;
    }
    uint32_t remote = 0; bool host = false;
    if (!Context(ctx, base, remote, host)) return;
    RidingTick(ctx, base, host);
    const auto now = Clock::now();
    AliveTick(ctx, base, now);
    CheckpointTick(ctx, base, now);
    if (DarkwatchOnlineCampaignReady(ctx, base)) EnemyTick(ctx, base, host, now);
    DoorTick(ctx, base, host, now);
    RespawnTick(ctx, base, now);
    if (host && story.host_request) {
        // the client reached this cinematic's trigger first: the host runs it whole, anchored to the world node
        // the client's trigger named, and it reaches the client as the host's own would
        const auto id = story.host_request; story.host_request = 0;
        if (!DarkwatchOnlineCinematicPlayed(id)) DarkwatchOnlineCinematicHostStart(ctx, base, id);
    }
    // the game's own end-of-cinematic placement (~1.4 s after) puts the host at its stale checkpoint, behind the
    // door the client passed: regroup after it, and once more in case it lands late
    if (host && story.place_pending && now - story.place_at >= std::chrono::milliseconds(150)) {
        story.place_pending = false;
        DarkwatchOnlineRegroupTo(ctx, base, story.place_target, "to where the game placed the client");
    }
    if (const auto kind = DarkwatchOnlineCinematicRegroupDue()) {
        story.regroup_kind = kind; story.cinematic_end = now;
        story.quiet_until = now + std::chrono::seconds(8); story.regroup_at = now + std::chrono::seconds(2); story.regroup_left = 2;
    }
    if (story.regroup_left && now >= story.regroup_at) {
        --story.regroup_left; story.regroup_at = now + std::chrono::seconds(2);
        story.quiet_until = std::max(story.quiet_until, now + std::chrono::seconds(3));
        const bool authored = story.regroup_kind && story.authored_at >= story.cinematic_end;
        // the host follows the client when the client led, or when the game placed the client itself; the client
        // follows the host only when the host led and the game did not place the client (a respawn: kind 0)
        const bool move = !story.regroup_kind ? true : host ? (story.regroup_kind == 1 || authored)
                                                           : (story.regroup_kind == 2 && !authored);
        if (move) DarkwatchOnlineRegroup(ctx, base, 6.0f, !story.regroup_kind ? "after a respawn" :
                                         host ? "to where the cinematic left the client" : "after the host's cinematic");
        else DarkwatchOnlineEventRecord("campaign-regroup-stay", story.regroup_kind, authored, host);
    }
    if (!host && story.skip_sends && now - story.skip_sent >= std::chrono::milliseconds(200)) {
        auto packet = Message(story.skip_seq, 0x10008, story.skip_value); packet[8] = story.skip_time;
        if (DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet))) { story.skip_sent = now; --story.skip_sends; }
    }
    if (host && story.host_skip) {
        story.host_skip = false;
        const bool done = DarkwatchOnlineCinematicEndHere(ctx, base, story.skip_value, story.skip_time);
        DarkwatchOnlineEventRecord("campaign-cinematic-skip-from-client", story.skip_value, done, 0);
        if (done) LOGI("lan: the other player ended the cinematic, ended here too");
    }
    if (!host && story.request_id) {
        if ((story.incoming[6] == 0x10001 && story.incoming[7] == story.request_id) ||
            DarkwatchOnlineCinematicPlayed(story.request_id) || now - story.request_started > std::chrono::seconds(30)) {
            story.request_id = 0;
        } else if (now - story.request_sent >= std::chrono::milliseconds(300)) {
            auto packet = Message(++story.request_seq ? story.request_seq : ++story.request_seq, 0x10005, story.request_id);
            packet[8] = DarkwatchOnlineCinematicNode(story.request_id);
            if (DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet))) {
                if (story.request_seq <= 1 || (story.request_seq & 7) == 0)
                    DarkwatchOnlineEventRecord("campaign-cinematic-request-sent", story.request_id, story.request_seq, 0);
                story.request_sent = now;
            }
        }
    }
    if (host && !story.pending.empty()) {
        if (story.started == Clock::time_point{}) story.started = now;
        if (now - story.started > std::chrono::seconds(15)) Failed(1);
        if (now - story.last_send >= std::chrono::milliseconds(100)) {
            const auto& packet = story.pending.front();
            if (DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet))) {
                DarkwatchOnlineEventRecord("campaign-story-sent", packet[5], packet[6], packet[7]);
                story.last_send = now;
            }
        }
    } else if (!host && story.incoming[5]) {
        const auto packet = story.incoming;
        if (packet[6] == 0x10003) {
            if (!Mount(ctx, base, packet[7])) return;
            story.received = packet[5]; story.incoming = {};
            DarkwatchOnlineEventRecord("campaign-story-applied", packet[5], packet[6], packet[7]);
            Acknowledge(ctx, base, story.received);
            return;
        }
        if (packet[6] == 0x10001 || packet[6] == 0x10002) {
            if (packet[6] == 0x10001) DarkwatchOnlineCinematicSetNode(packet[7], packet[9]);
            if (!DarkwatchOnlineCinematicApply(ctx, base, packet[6], packet[7], packet[8])) return;
            story.received = packet[5]; story.incoming = {};
            DarkwatchOnlineEventRecord("campaign-story-applied", packet[5], packet[6], packet[7]);
            Acknowledge(ctx, base, story.received);
            return;
        }
        const bool teleport = packet[6] == 0x1E, player = teleport || packet[6] == 0x1F || packet[6] == 0x23A;
        const bool detpak = packet[6] == 0x21A;
        const auto actor = player ? Player(base, packet[7]) : detpak ? FindDetPak(base) : FindDoor(base, packet[8]);
        const auto value = packet[6] == 0x116 ? (packet[7] == 2 ? 0 : Player(base, packet[7])) : packet[7];
        if (!actor || (packet[6] == 0x116 && packet[7] < 2 && !value)) return;
        if (player && !LocalPlayer(base, actor)) return;
        // Apply on the frame thread, after loading, rather than from the native network callback.
        // The owner publishes the native TeleportProxy after updating its own controller.
        const uint32_t event[]{0x41E948, packet[6], player || detpak ? packet[8] : value,
                              packet[9], packet[10], teleport ? 1u : 0u};
        X86Context call = ctx; call.esp -= 64;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false; story.received = packet[5]; story.incoming = {};
        if (player) story.authored_at = Clock::now();
        DarkwatchOnlineEventRecord("campaign-story-applied", packet[5], packet[6], packet[7]);
        Acknowledge(ctx, base, story.received);
    }
}

bool DarkwatchOnlineStoryControl(const X86Context& ctx, uint8_t* base) {
    if (uint16_t(Word(base, uint64_t(ctx.esp) + 4)) != kControl) return false;
    uint32_t remote = 0; bool host = false;
    if (!Context(ctx, base, remote, host)) return DarkwatchOnlineCharacterWireEnabled(ctx, base);
    const auto buffer = Word(base, uint64_t(ctx.esp) + 8), data = Word(base, uint64_t(buffer) + 4);
    uint16_t size = 0;
    if (Span(base, buffer, 8)) std::memcpy(&size, base + buffer, 2);
    if (size == sizeof(EnemyPacket)) {
        EnemyPacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        if (remote && ctx.ecx == remote && packet[0] == kMagic && packet[1] == 2 && packet[5] == 0x10009 &&
            !std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) && packet[6] <= 4) {
            for (uint32_t k = 0; k < packet[6]; ++k) {
                std::array<uint32_t, 4> e{}; std::memcpy(e.data(), packet.data() + 7 + 5 * k, 16);
                if (!Position(e.data() + 1)) continue;
                // newest first wins: drop an older entry for the same enemy still waiting
                for (auto& old : story.enemy_apply) if (old[0] == e[0]) old[0] = 0;
                if (story.enemy_apply.size() < 96) story.enemy_apply.push_back(e);
            }
        }
        return true;
    }
    if (size == sizeof(AlivePacket)) {
        AlivePacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        if (remote && ctx.ecx == remote && packet[0] == kMagic && packet[1] == 2 && packet[5] == 0x10007)
            story.alive_heard = Clock::now();
        return true;
    }
    if (size == sizeof(TriggerPacket)) {
        TriggerPacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        if (!remote || ctx.ecx != remote || !host || packet[0] != kMagic || packet[1] != 2 ||
            std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) || !packet[5] || packet[6] != 0x10006 ||
            !Position(packet.data() + 7) || (packet[10] != 0x4428EC && packet[10] != 0x442904)) {
            DarkwatchOnlineEventRecord("campaign-trigger-rejected", ctx.ecx, size, packet[6]);
        } else if (packet[5] > story.trigger_in && story.trigger_apply.size() < 32) {
            story.trigger_in = packet[5]; story.trigger_apply.push_back(packet);
        }
        return true;
    }
    if (size == sizeof(KillPacket)) {
        KillPacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        if (!remote || ctx.ecx != remote || packet[0] != kMagic || packet[1] != 2 ||
            std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) || !packet[5] || packet[6] != 0x138 ||
            !Position(packet.data() + 8)) {
            DarkwatchOnlineEventRecord("campaign-kill-rejected", ctx.ecx, size, packet[6]);
        } else if (packet[5] > story.kill_in && story.kill_apply.size() < 64) {
            story.kill_in = packet[5]; story.kill_apply.push_back(packet);
        }
        return true;
    }
    if (size == sizeof(DoorPacket)) {
        DoorPacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        if (!remote || ctx.ecx != remote || packet[0] != kMagic || packet[1] != 2 ||
            std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) || !packet[5] ||
            (packet[6] != 0x116 && packet[6] != 0x117) || packet[7] > 2 || packet[24] < 0x400000 || packet[24] >= 0x460000) {
            DarkwatchOnlineEventRecord("campaign-named-door-rejected", ctx.ecx, size, packet[6]);
        } else if (packet[5] > story.named_in && story.named_apply.size() < 32) {
            story.named_in = packet[5]; story.named_apply.push_back(packet);
        }
        return true;
    }
    if (size == sizeof(CheckpointPacket)) {
        CheckpointPacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        if (!remote || ctx.ecx != remote || packet[0] != kMagic || packet[1] != 2 ||
            std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) || !packet[5] || packet[6] != 0x10006) {
            DarkwatchOnlineEventRecord("campaign-checkpoint-rejected", ctx.ecx, size, packet[6]);
        } else if (packet[5] > story.checkpoint_in[5]) {
            story.checkpoint_in = packet;
            DarkwatchOnlineEventRecord("campaign-checkpoint-received", packet[5], packet[7], 0);
        }
        return true;
    }
    if (size == sizeof(RidingPacket)) {
        RidingPacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        if (!remote || ctx.ecx != remote || packet[0] != kMagic || packet[1] != 2 ||
            std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) || !packet[5] ||
            packet[6] != 0x10004 || packet[7] != (host ? 1u : 0u) || !RidingChapter(base) || !RidingValues(packet)) {
            DarkwatchOnlineEventRecord("campaign-horse-replica-rejected", ctx.ecx, size, packet[7]);
        } else if (packet[5] > story.riding[5]) story.riding = packet;
        return true;
    }
    Packet packet{};
    if (size == sizeof(packet) && Span(base, data, sizeof(packet))) std::memcpy(packet.data(), base + data, sizeof(packet));
    float seconds; std::memcpy(&seconds, &packet[8], 4);
    const bool cinematic = (packet[6] == 0x10001 || !packet[9]) && !packet[10] &&
        ((packet[6] == 0x10001 && DarkwatchOnlineCinematicResource(packet[7]) && !packet[8]) ||
         (packet[6] == 0x10002 && packet[7] <= 2 && std::isfinite(seconds) && seconds >= 0 && seconds <= 60));
    if (!remote || ctx.ecx != remote || size != sizeof(packet) || packet[0] != kMagic || packet[1] != 2 ||
        std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) || !packet[5] ||
        (host ? ((packet[6] || packet[7] || packet[8] || packet[9] || packet[10]) &&
                 !((packet[6] == 0x116 || packet[6] == 0x117) && packet[9] == 0xC11E && packet[7] <= 2 &&
                   packet[8] < std::size(kDoors) && !packet[10]) &&
                 !(packet[6] == 0x10005 && DarkwatchOnlineCinematicResource(packet[7]) && !packet[9] && !packet[10]) &&
                 !(packet[6] == 0x10008 && packet[7] <= 2 && !packet[9] && !packet[10])) :
          !(cinematic || (packet[6] == 0x10003 && packet[7] <= 1 && !packet[8] && !packet[9] && !packet[10] && RidingChapter(base)) ||
            (packet[6] == 0x21A && !packet[7] && Position(packet.data() + 8)) ||
            ((packet[6] == 0x1E || packet[6] == 0x1F || packet[6] == 0x23A) && packet[7] <= 1 && Position(packet.data() + 8)) ||
            (packet[8] < std::size(kDoors) && !packet[9] && !packet[10] &&
             ((packet[6] == 0x116 && packet[7] <= 2) || (packet[6] == 0x117 && packet[7] <= 1)))))) {
        DarkwatchOnlineEventRecord("campaign-story-rejected", ctx.ecx, size, packet[6]);
        return true;
    }
    if (host && (packet[6] == 0x116 || packet[6] == 0x117) && packet[9] == 0xC11E) {
        if (packet[5] > story.door_in && story.door_apply.size() < 16) { story.door_in = packet[5]; story.door_apply.push_back(packet); }
        return true;
    }
    if (host && packet[6] == 0x10008) {
        if (packet[5] > story.skip_in) {
            story.skip_in = packet[5]; story.host_skip = true; story.skip_value = packet[7]; story.skip_time = packet[8];
        }
        return true;
    }
    if (host && packet[6] == 0x10005) {
        if (!DarkwatchOnlineCinematicPlayed(packet[7]) && story.host_request != packet[7]) {
            story.host_request = packet[7];
            DarkwatchOnlineCinematicSetNode(packet[7], packet[8]);
            DarkwatchOnlineEventRecord("campaign-cinematic-requested", packet[7], packet[5], 0);
        }
        return true;
    }
    if (host) {
        if (!story.pending.empty() && story.pending.front()[5] == packet[5]) {
            story.pending.pop_front(); story.started = {}; story.last_send = {};
            DarkwatchOnlineEventRecord("campaign-story-acknowledged", packet[5], 0, 0);
        }
    } else if (packet[5] <= story.received) {
        Acknowledge(ctx, base, packet[5]);
    } else if (packet[5] == story.received + 1 &&
               (!story.incoming[5] || story.incoming == packet)) {
        story.incoming = packet;
    } else {
        DarkwatchOnlineEventRecord("campaign-story-rejected-order", packet[5], story.received, story.incoming[5]);
    }
    return true;
}

extern void DarkwatchOnlinePrepareNpcDeath(const X86Context&, uint8_t*);
X86_FUNC(sub_00216560) {
    if (!story.replay) DarkwatchCoopTraceMessage(ctx, base);
    const auto message = Word(base, uint64_t(ctx.esp) + 4), event = Word(base, uint64_t(message) + 4);
    if (event == 0x139) DarkwatchOnlinePrepareNpcDeath(ctx, base);
    // The owner's layout horse has no network object; its synchronous mount query is still local.
    const bool local_mount = story.replay && story.mounting_horse && ctx.ecx == story.mounting_horse &&
        event == 0x24 && Span(base, message, 20) && Word(base, message) == 0x41E948 &&
        (Word(base, ctx.esp) == 0x24A005 || Word(base, ctx.esp) == 0x24A096);
    static unsigned observed = 0;
    if (event == 0x116 && observed < 128 && DarkwatchOnlineCharacterWireEnabled(ctx, base) &&
        Span(base, ctx.ecx, 0x9C) && Span(base, message, 12) &&
        (Name(base, Word(base, ctx.ecx + 0x54), "Horse_2") ||
         Name(base, Word(base, ctx.ecx + 0x54), "Horse_Player2"))) {
        ++observed;
        DarkwatchOnlineEventRecord("campaign-horse-interact", ctx.ecx, Word(base, message + 8), Word(base, ctx.esp));
    }
    uint32_t remote = 0; bool host = false;
    if (!story.replay && event == 0x116 && RidingChapter(base) &&
        Span(base, message, 12) && Word(base, message) == 0x41E948 &&
        Context(ctx, base, remote, host) && host) {
        const auto player = Word(base, message + 8);
        for (unsigned ordinal = 0; ordinal < 2; ++ordinal) {
            if (player && player == Player(base, ordinal) && !LocalPlayer(base, player) &&
                NamedActor(base, ctx.ecx, "Horse", ordinal ? "Horse_Player2" : "Horse_2"))
                Queue(Message(0, 0x10003, ordinal));
        }
    }
    // Original Destructible::Explode broadcasts its 21A position in event 26.
    // Carry only coordinates; the peer resolves its own authored DetPak actor.
    if (!story.replay && event == 0x26 && Word(base, ctx.esp) == 0x5F292 &&
        Span(base, message, 13) && Word(base, message) == 0x41E948 && base[message + 12] == 1 &&
        DetPak(base, ctx.ecx) && Context(ctx, base, remote, host) && host) {
        const auto inner = Word(base, message + 8);
        if (Span(base, inner, 20) && Word(base, inner) == 0x41E948 && Word(base, inner + 4) == 0x21A) {
            auto packet = Message(0, 0x21A, 0);
            std::memcpy(packet.data() + 8, base + inner + 8, 12);
            if (!Position(packet.data() + 8)) Failed(4);
            Queue(packet);
        }
    }
    const auto door = event == 0x116 || event == 0x117 ? Door(base, ctx.ecx) : ~0u;
    if (event == 0x139 && !story.replay && Span(base, ctx.ecx, 0x9C) && ctx.ecx != Player(base, 0) &&
        ctx.ecx != Player(base, 1) && DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        // android: an enemy died here ("WeAreDead"): kill the same one on the other phone
        char type[32], name[32];
        if (CopyName(base, Word(base, ctx.ecx + 0x50), type) && CopyName(base, Word(base, ctx.ecx + 0x54), name) &&
            !std::strstr(type, "Door") && !std::strstr(name, "Door")) {
            KillPacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = ++story.kill_seq; packet[6] = 0x138;
            std::memcpy(packet.data() + 8, base + ctx.ecx + 0x40, 12);
            std::memcpy(packet.data() + 11, type, 32); std::memcpy(packet.data() + 19, name, 32);
            if (Position(packet.data() + 8) && story.kill_out.size() < 64) {
                story.kill_out.push_back(packet); if (!story.kill_sends) story.kill_sends = 3;
                static unsigned noted = 0;
                if (noted++ < 128) LOGI("lan: enemy %s (%s) died here, sent to the other player", name, type);
            }
        }
    }
    if ((event == 0x116 || event == 0x117) && !story.replay && Span(base, ctx.ecx, 0x9C) &&
        Span(base, message, 12) && Word(base, message) >= 0x400000 && Word(base, message) < 0x460000 &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        // android: the user wants both phones' actions the same: any door opened or shut here is shut or opened
        // there, found by its name (TrainDoor2_*, AnimatedDoor_*, Door_EntryCar ...)
        char type[32], name[32];
        if (CopyName(base, Word(base, ctx.ecx + 0x50), type) && CopyName(base, Word(base, ctx.ecx + 0x54), name) &&
            (std::strstr(type, "Door") || std::strstr(name, "Door"))) {
            auto value = Word(base, message + 8);
            if (event == 0x116) value = value == Player(base, 0) ? 0 : value == Player(base, 1) ? 1 : 2;
            else value = value != 0;
            auto& count = story.door_count[DoorKey(type, name, event, value)];
            if (++count[2] <= count[0]) {
                // the other phone already did this and it was applied here: running it again would undo it
                DarkwatchOnlineEventRecord("campaign-door-local-skipped", ctx.ecx, event, value);
                static unsigned skipped = 0;
                if (skipped++ < 64) LOGI("lan: door %s event %X already done by the other player, skipped here", name, event);
                ctx.esp += 8;
                return;
            }
            ++count[0];
            DoorPacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = ++story.named_seq; packet[6] = event; packet[7] = value;
            std::memcpy(packet.data() + 8, type, 32); std::memcpy(packet.data() + 16, name, 32);
            packet[24] = Word(base, message);
            if (story.named_out.size() < 32) { story.named_out.push_back(packet); if (!story.named_sends) story.named_sends = 4; }
            static unsigned noted = 0;
            if (noted++ < 64) LOGI("lan: door %s (%s) event %X value %u sent to the other player", name, type, event, value);
        }
    }
    // the three scripted train doors used to go host -> client only; they now go through the named-door path
    if (false && !story.replay && door < std::size(kDoors) &&
        Span(base, message, 12) && Word(base, message) == 0x41E948 && Context(ctx, base, remote, host) && host) {
        auto value = Word(base, message + 8);
        if (event == 0x116) {
            value = !value ? 2 : value == Player(base, 0) ? 0 : value == Player(base, 1) ? 1 : 3;
            if (value == 3) Failed(2);
        } else value = value != 0;
        auto packet = Message(0, event, value); packet[8] = door; Queue(packet);
    } else if (false && !story.replay && door < std::size(kDoors) && Span(base, message, 12) &&
               Word(base, message) == 0x41E948 && Context(ctx, base, remote, host) && !host) {
        auto value = Word(base, message + 8);
        if (event == 0x116) value = !value ? 2 : value == Player(base, 0) ? 0 : value == Player(base, 1) ? 1 : 3;
        else value = value != 0;
        if (value != 3) {
            auto packet = Message(++story.door_seq, event, value); packet[8] = door; packet[9] = 0xC11E;
            if (story.door_out.size() < 16) { story.door_out.push_back(packet); if (!story.door_sends) story.door_sends = 4; }
            DarkwatchOnlineEventRecord("campaign-door-to-host", event, value, door);
        }
    } else if (!story.replay && event == 0x1E && Span(base, message, 24) && Word(base, message) == 0x41E948 &&
               story.place_at != Clock::time_point{} && Clock::now() - story.place_at < std::chrono::seconds(3) &&
               Context(ctx, base, remote, host) && host && LocalPlayer(base, ctx.ecx)) {
        // the host's own end-of-cinematic placement goes back to the level's start (stale checkpoint): send the
        // host beside the client instead, where the game just put it
        float to[3]; std::memcpy(to, story.place_target, 12); to[1] += 0.5f;
        std::memcpy(base + message + 8, to, 12);
        DarkwatchOnlineEventRecord("campaign-place-redirected", Word(base, ctx.esp), ctx.ecx, 0);
    } else if (!story.replay &&
               ((event == 0x1E && Span(base, message, 24) &&
                 (base[message + 0x14] || Word(base, ctx.esp) == 0xFCD58 || Word(base, ctx.esp) == 0x105E7D)) ||
                ((event == 0x1F || event == 0x23A) && Span(base, message, 20) && Word(base, ctx.esp) == 0x8F1EB)) &&
               Word(base, message) == 0x41E948 &&
               Context(ctx, base, remote, host) && host && !LocalPlayer(base, ctx.ecx)) {
        // Authored regroup position, movement and facing must reach the owner, not just its replica.
        for (unsigned ordinal = 0; ordinal < 2; ++ordinal) {
            if (!ctx.ecx || Player(base, ordinal) != ctx.ecx) continue;
            auto packet = Message(0, event, ordinal);
            std::memcpy(packet.data() + 8, base + message + 8, 12);
            if (!Position(packet.data() + 8)) Failed(4);
            Queue(packet); story.authored_at = Clock::now();
            if (event == 0x1E) {
                std::memcpy(story.place_target, base + message + 8, 12);
                story.place_at = story.authored_at; story.place_pending = true;
            }
            break;
        }
    }
    const uint32_t trigger_query_ret = Word(base, ctx.esp);
    __imp__sub_00216560(ctx, base);
    // android: a trigger volume asks each actor (0x24) whether it may set it off; log a refused player
    if (event == 0x24 && trigger_query_ret == 0x245F39 && Span(base, message, 16) && !Word(base, message + 0xC) &&
        (ctx.ecx == Player(base, 0) || ctx.ecx == Player(base, 1))) {
        static unsigned refused = 0;
        if (refused++ < 32) DarkwatchOnlineEventRecord("campaign-trigger-refused-player", ctx.ecx, LocalPlayer(base, ctx.ecx), 0);
    }
    if (local_mount && !Word(base, message + 8) && Word(base, message + 12) == 1) {
        const uint32_t present = 1;
        std::memcpy(base + message + 8, &present, sizeof(present));
    }
}

X86_FUNC(sub_0009C3E2) {
    uint32_t remote = 0; bool host = false;
    if (Context(ctx, base, remote, host) && RidingChapter(base) && story.riding[5] && story.riding_applied) {
        const auto rider = Player(base, story.riding[7]);
        const auto horse = Word(base, uint64_t(ctx.ecx) + 0x180);
        if (rider && !LocalPlayer(base, rider) && Component(base, rider, 0x41F878, 0x320) == ctx.ecx &&
            NamedActor(base, horse, "Horse", story.riding[7] ? "Horse_Player2" : "Horse_2")) {
            if (Word(base, ctx.esp) == 0x9CE10 && story.riding[8] == 1) {
                // A null native network parent must not undo the authenticated riding snapshot.
                ctx.esp += 4;
                return;
            }
            const auto component = Component(base, horse, 0x41DA58, 0x1D4);
            if (component && Word(base, component + 0x3C) == rider) {
                // Release the root override and phase link before detach clears the rider reference.
                X86Context call = ctx; call.ecx = component;
                kernel::CallGuest(call, 0x74EB1, {});
                call.ecx = component;
                kernel::CallGuest(call, 0x76A28, {});
            }
        }
    }
    __imp__sub_0009C3E2(ctx, base);
}

X86_FUNC(sub_00077923) {
    const auto component = ctx.ecx, horse = Word(base, uint64_t(component) + 12);
    uint32_t remote = 0; bool host = false;
    if (Word(base, ctx.esp) == 0x77FD1 && Context(ctx, base, remote, host) && RidingChapter(base) &&
        story.riding[8] == 1 && story.riding[5] && story.riding_applied &&
        Component(base, horse, 0x41DA58, 0x1D4) == component &&
        NamedActor(base, horse, "Horse", story.riding[7] ? "Horse_Player2" : "Horse_2")) {
        const auto rider = Player(base, story.riding[7]);
        const auto movement = Component(base, rider, 0x41F878, 0x320);
        if (rider && !LocalPlayer(base, rider) && Word(base, component + 0x3C) == rider &&
            movement && Word(base, movement + 0x180) == horse && ctx.esp >= 1024 && Span(base, ctx.esp - 1024, 1024)) {
            // Reconcile before the native held-weapon update in the horse tick.
            const auto at = ctx.esp - 128; X86Context call = ctx; call.esp = at - 32;
            std::array<uint8_t, 128> saved; std::memcpy(saved.data(), base + at, saved.size());
            std::memcpy(base + at, base + horse + 0x10, 64);
            for (unsigned row = 0; row < 4; ++row)
                std::memcpy(base + at + row * 16, story.riding.data() + 9 + row * 4, 12);
            call.ecx = horse; kernel::CallGuest(call, 0x216244, {at});
            const auto controller = Word(base, component + 0x190);
            if (Span(base, controller, 4)) { call.ecx = controller; kernel::CallGuest(call, 0x836DA, {at + 48}); }
            std::memcpy(base + component + 0x168, story.riding.data() + 25, 12);
            std::memcpy(base + component + 0xD8, story.riding.data() + 28, 8);
            std::memcpy(base + at, saved.data(), saved.size());
        }
    }
    __imp__sub_00077923(ctx, base);
}
#endif

void DarkwatchOnlineNoteTrigger(uint32_t trigger) {
    if (g_triggers.size() < 4096) g_triggers.insert(trigger);
}

// android: a cinematic event (FFCEF, three floats) reaches both players; on the client the host's player is a
// network copy whose component list at +0x80 was never built, and the handler read through null and crashed
X86_FUNC(sub_0001220F) {
    if (!Word(base, uint64_t(ctx.ecx) + 0x80)) {
        static unsigned skipped = 0;
        if (skipped++ < 8) DarkwatchOnlineEventRecord("campaign-component-list-missing", ctx.ecx, Word(base, ctx.esp), 0);
        ctx.esp += 8;
        return;
    }
    __imp__sub_0001220F(ctx, base);
}

