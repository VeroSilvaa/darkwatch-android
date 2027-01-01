#include "cpu/x86_context.h"
#include "kernel/kernel.h"
#include "common/debug_tools.h"
#include "kernel/memory.h"
#include "core/log.h"
#include "common/lan_mode.h"

#ifndef XBE_RELEASE
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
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
#include <utility>
bool DarkwatchDebugCamera(const uint8_t* base, uint32_t actor, float* eye, float* forward);

extern bool DarkwatchOnlineStoryContext(const X86Context&, const uint8_t*, uint32_t (&)[3], uint32_t&);
extern bool DarkwatchOnlineSendStory(const X86Context&, uint8_t*, const uint32_t*, uint32_t);
extern void DarkwatchOnlineEventRecord(const char*, uint32_t, uint32_t, uint32_t);
extern bool DarkwatchOnlineCharacterWireEnabled(const X86Context&, const uint8_t*);
extern void DarkwatchOnlineCinematicReset();
extern bool DarkwatchOnlineCinematicResource(uint32_t);
extern int DarkwatchOnlineCinematicNaturalEnd();
extern uint32_t DarkwatchOnlineLocalPlayer(const uint8_t*);
extern uint32_t DarkwatchOnlineAreaCurrent();
extern uint32_t DarkwatchOnlineAreaWanted(uint32_t& generation);
extern bool DarkwatchOnlineAreaAsked(uint32_t destination, uint32_t generation);
extern const char* DarkwatchOnlineAreaName(uint32_t, bool);
extern bool DarkwatchOnlineAreaAgain(const uint8_t*, const char*);
extern bool DarkwatchOnlineChapterGo(const char*);
extern bool DarkwatchLocalChapterGo(const X86Context&, uint8_t*, const char*);
extern bool DarkwatchLocalAreaGo(const X86Context&, uint8_t*, const char*);
extern bool DarkwatchOnlineCinematicRunning();
extern bool DarkwatchOnlineCinematicApply(const X86Context&, uint8_t*, uint32_t, uint32_t, uint32_t, bool);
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
X86_EXTERN_FUNC(__imp__sub_000F00DA);
X86_EXTERN_FUNC(__imp__sub_000F017C);
X86_EXTERN_FUNC(__imp__sub_000C3D10);
X86_EXTERN_FUNC(__imp__sub_000C3BEC);
X86_EXTERN_FUNC(__imp__sub_000CC96E);
X86_EXTERN_FUNC(__imp__sub_000CCA2D);
X86_EXTERN_FUNC(__imp__sub_000F5E7B);

namespace {
using Clock = std::chrono::steady_clock;
using Packet = std::array<uint32_t, 11>;
using RidingPacket = std::array<uint32_t, 30>;
// android: magic, 2, stamp[3], sequence, 0x10006, node, then three 32-byte names: actor type, actor, checkpoint
using CheckpointPacket = std::array<uint32_t, 32>;
// android: magic, 2, stamp[3], sequence, event (0x116/0x117), value, then 32-byte actor type and name
using DoorPacket = std::array<uint32_t, 25>; // word 24: the message's own class
// android: magic, 2, stamp[3], sequence, 0x138, the sender's actor, position xyz, 32-byte actor type, 32-byte actor name
using KillPacket = std::array<uint32_t, 27>;
// android: enemy positions, both ways: [5] 0x10009, [6] count (<= 3), [7 + 7i] name hash, x, y, z, boss health, sender's actor (+1: it leads), its pair here
using EnemyPacket = std::array<uint32_t, 28>;
// the same size carries [5] 0x1000C: [6] the render world the sender's own player is in, [7] that player's ordinal
// android: sent every second while both play, so a phone that crashes or dies is noticed: [5] 0x10007
using AlivePacket = std::array<uint32_t, 6>;
// android: a one-shot trigger volume the client set off: [6] 0x10006, [7..9] its position, [10] its table
using TriggerPacket = std::array<uint32_t, 12>;
// android: damage a player did to an enemy: [5] sequence, [6] 0x100B2, [7] the enemy's name hash, [8] damage,
// [9..20] the damage message's words 4..15 (shot origin, direction, hit point, extra), [21] the attacker's ordinal
using DamagePacket = std::array<uint32_t, 22>;
constexpr uint32_t kControl = 0x7FFD, kMagic = 0x44575345;
struct Story {
    uint32_t stamp[3]{}, sent = 0, received = 0;
    bool replay = false;
    uint32_t mounting_horse = 0;
    uint32_t mount_wait = 0;  // the mount message being tried, and since when
    std::chrono::steady_clock::time_point mount_since{};
    std::deque<Packet> pending;
    Packet incoming{};
    Clock::time_point last_send{}, started{};
    RidingPacket riding{};
    uint32_t riding_sent = 0, riding_applied = 0;
    Clock::time_point riding_send{};
    // android: a cinematic trigger the client reached first, asked of the host until the host's copy arrives
    uint32_t request_id = 0, request_seq = 0, host_request = 0;
    // a cinematic the client ended (skipped) goes to the host as 0x10008: value, time
    uint32_t skip_value = 0, skip_time = 0, skip_seq = 0, skip_in = 0, skip_pressed = 0; unsigned skip_sends = 0; Clock::time_point skip_sent{};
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
    Clock::time_point host_skip_at{};
    Clock::time_point alive_sent{}, alive_heard{}; bool alive_ready = false, alive_lost = false;
    std::map<uint32_t, std::array<float, 3>> enemy_sent; Clock::time_point enemy_scan{};
    std::deque<std::array<uint32_t, 7>> enemy_apply;
    std::deque<TriggerPacket> trigger_out, trigger_apply; uint32_t trigger_seq = 0, trigger_in = 0; unsigned trigger_sends = 0;
    Clock::time_point trigger_sent{}; bool trigger_replay = false;
    // each death goes out three times, 150 ms apart, and all of a blast's together: one after the other took half a
    // second each. So they can come out of order: the numbers already taken are kept, not just the last one
    struct KillSend { KillPacket packet; unsigned left; Clock::time_point next; };
    std::deque<KillSend> kill_out; std::deque<KillPacket> kill_apply; uint32_t kill_seq = 0; std::deque<uint32_t> kill_seen;
    // item 7: a death whose enemy this phone has not spawned yet waits for it (up to two minutes)
    struct KillWait { KillPacket packet; Clock::time_point since, tried; };
    std::vector<KillWait> kill_wait;
    std::deque<DamagePacket> damage_out, damage_apply; uint32_t damage_seq = 0, damage_in = 0;
    // item 4: a prop this player shot, and where it came to rest sent after it settles; there, the prop each hit landed on
    struct PropWatch { uint32_t actor, seq; Clock::time_point due, still; float at[3]; };
    std::vector<PropWatch> prop_watch; std::map<uint32_t, uint32_t> prop_by_seq;
    // item 3: the weapon a player drops on dying; the dying player's phone sends where it came to rest
    struct DropWatch { float start[3], at[3]; Clock::time_point seen, still; bool mine, done; };
    std::map<uint32_t, DropWatch> drops; std::vector<std::pair<DamagePacket, Clock::time_point>> drop_apply;
    Clock::time_point drop_scan{};
    // android: a far jump of this phone's player outside cinematics (a respawn at the level's start)
    uint32_t watch_actor = 0; float watch_at[3]{}; Clock::time_point quiet_until{};
    unsigned regroup_left = 0;
    Clock::time_point request_started{}, request_sent{};
    // the render world (actor +68) of each phone's own player: sent when it changes, applied to its copy here
    uint32_t world_sent = 0, world_actor = 0, world_want = 0; unsigned world_sends = 0;
    Clock::time_point world_at{}, world_off{};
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
constexpr unsigned kShortened = 22; // letters kept of a name too long for a packet, see CopyName
bool Name(const uint8_t* base, uint32_t token, const char* name) {
    if (std::strlen(name) == 31 && name[kShortened] == '~') {
        char own[32];
        return CopyName(base, token, own) && !std::strcmp(own, name);
    }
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
// the two levels ridden on horseback: the canyon, and the ride to the train (M19), whose two horses are in the level
bool TrainRide(const uint8_t* base) { return Name(base, Word(base, Word(base, 0x4AC9A0)), "M19_RidetoDeadfall"); }
bool RidingChapter(const uint8_t* base) {
    return Name(base, Word(base, Word(base, 0x4AC9A0)), "M02_CanyonShoot") || TrainRide(base);
}
const char* HorseName(const uint8_t* base, uint32_t ordinal) {
    if (TrainRide(base)) return ordinal ? "Horse_2" : "Horse_1";
    return ordinal ? "Horse_Player2" : "Horse_2";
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
    DarkwatchLanStopped("story", reason);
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
// item: the level scripts' view handoff (WrongTrain_B ActiveViewBegin/MyEnd: weapons on/off, HUD, lowered weapon)
// runs on the host only, as Lua events fired at Player0; its messages to the client's copy are sent on to the
// client, which applies them to its own player (else its weapon manager stays off and it cannot move)
bool ViewEvent(uint32_t event) {
    return event == 0x181 || event == 0x182 || event == 0x14D || event == 0x14E || event == 0x1C0;
}
Clock::time_point g_view_local[5], g_view_remote[5];
unsigned ViewSlot(uint32_t event) {
    return event == 0x181 ? 0 : event == 0x182 ? 1 : event == 0x14D ? 2 : event == 0x14E ? 3 : 4;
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
// enemies whose death came from the other phone: it made their blood orb there, and the game's own link brings that
// orb here, so this phone must not make a second one (sub_000AAE13)
std::map<uint32_t, std::chrono::steady_clock::time_point> g_dropped_there;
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
    const char* name = HorseName(base, ordinal);
    uint32_t horse = 0, space = 0;
    if (ordinal > 1 || !FindActor(base, "Horse", name, horse, space)) return 0;
    if (horse || TrainRide(base)) return horse;  // M19's own script brings its Horse_2: wait for that one
    uint32_t anchor = 0;
    if (!FindActor(base, "Horse", HorseName(base, 0), anchor, space) || !anchor) return 0;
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
    const char* name = HorseName(base, ordinal);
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
    if (packet[8] > 2) return false;  // 0 on foot, else 1 + the horse's place in HorseName
    for (unsigned i = 9; i < packet.size(); ++i) {
        if (i < 25 && (i - 9) % 4 == 3 && packet[i]) return false;
        float value; std::memcpy(&value, &packet[i], 4);
        if (!std::isfinite(value) || (!packet[8] && packet[i])) return false;
    }
    return true;
}
Clock::time_point g_mount_until{}, g_mount_next{};
void MountTick(const X86Context& ctx, uint8_t* base, bool host, Clock::time_point now) {
    if (g_mount_until == Clock::time_point{} || now < g_mount_next) return;
    g_mount_next = now + std::chrono::milliseconds(500);
    const auto movement = Component(base, Player(base, 1), 0x41F878, 0x320);
    if (host || now > g_mount_until || !TrainRide(base)) { g_mount_until = {}; return; }
    if (!movement) return;
    if (NamedActor(base, Word(base, movement + 0x180), "Horse", "Horse_2")) {
        g_mount_until = {}; LOGI("lan: the second player is on Horse_2"); return;
    }
    if (!Horse(ctx, base, 1)) return;
    const bool asked = Mount(ctx, base, 1);
    const auto horse = Component(base, Horse(ctx, base, 1), 0x41DA58, 0x1D4);
    LOGI("lan: second player to Horse_2: asked %d, horse part %08X rider %08X, player %08X local %d parent %08X", asked, horse,
         horse ? Word(base, horse + 0x3C) : 0, Player(base, 1), LocalPlayer(base, Player(base, 1)), Word(base, movement + 0x180));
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
        const uint32_t ridden = NamedActor(base, horse, "Horse", HorseName(base, 0)) ? 1 : NamedActor(base, horse, "Horse", HorseName(base, 1)) ? 2 : 0;
        if (ridden && component && Word(base, component + 0x3C) == player) {
            packet[8] = ridden;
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
        const auto horse = Horse(call, base, packet[8] - 1);
        const auto horse_component = Component(base, horse, 0x41DA58, 0x1D4);
        if (!horse_component) return;
        if (parent != horse) {
            if (parent) {
                // got off one horse and on the other
                if (NamedActor(base, parent, "Horse", HorseName(base, 0)) || NamedActor(base, parent, "Horse", HorseName(base, 1))) {
                    call.ecx = other_movement; kernel::CallGuest(call, 0x9C3E2, {});
                    std::memcpy(base + at, saved.data(), saved.size());
                }
                return;
            }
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
    } else if ((NamedActor(base, parent, "Horse", HorseName(base, 0)) || NamedActor(base, parent, "Horse", HorseName(base, 1)))) {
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
// A name longer than a packet carries (31 letters; M07_A's SuperReaper_Inside_Outpost_Jump_Down, M09_E's waves, M20's
// generators) goes as its first 22 letters, '~' and a hash of the whole of it, the same on both phones; Name() knows it
bool CopyName(const uint8_t* base, uint32_t token, char* out) {
    std::memset(out, 0, 32);
    if (!token) return false;
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < 128; ++i) {
        if (!Span(base, uint64_t(token) + 2 + i, 1)) break;
        const auto letter = base[token + 2 + i];
        if (!letter) {
            if (i > 31) std::snprintf(out + kShortened, 32 - kShortened, "~%08X", hash);
            return i > 0;
        }
        if (i < 31) out[i] = char(letter);
        hash = (hash ^ letter) * 16777619u;
    }
    std::memset(out, 0, 32);
    return false;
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
// android: a cinematic takes the player's actor out of every loaded area while it runs; the co-op checkpoint (CC281)
// reads that area without a check and crashes, as at M17_C's opening, where the checkpoint and the scene start together
bool CheckpointCanLand(const X86Context& ctx, uint8_t* base, const CheckpointPacket& packet) {
    char type[32], name[32];
    std::memcpy(type, packet.data() + 8, 32); std::memcpy(name, packet.data() + 16, 32); type[31] = name[31] = 0;
    if (std::strcmp(type, "#player")) return true;
    const auto target = Player(base, name[0] == '1' ? 1 : 0);
    if (!target) return true;  // ApplyCheckpoint reports it
    if (!Span(base, target, 0x9C) || ctx.esp < 2048) return false;
    X86Context call = ctx; call.esp = ctx.esp - 768;
    const auto worlds = kernel::CallGuest(call, 0x12542, {});
    if (!worlds) return false;
    call.ecx = worlds;
    return kernel::CallGuest(call, 0x1D6847, {Word(base, target + 0x68)}) != 0;
}
void CheckpointTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    static uint32_t held = 0;
    if (story.checkpoint_in[5] && story.checkpoint_in[5] != story.checkpoint_applied &&
        !CheckpointCanLand(ctx, base, story.checkpoint_in)) {
        if (held != story.checkpoint_in[5]) LOGI("lan: checkpoint from the other player waits, that player is out of the area for now");
        held = story.checkpoint_in[5];
    } else if (story.checkpoint_in[5] && story.checkpoint_in[5] != story.checkpoint_applied) {
        held = 0;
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
    if constexpr (!kDebugTools) return;
    static const bool wanted = !access("/sdcard/Darkwatch/fotos", F_OK);  // automatic pictures only where that file is: they filled the emulators
    if (!wanted) return;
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
extern std::set<uint32_t> g_triggers;  // filled by the scans, below
namespace { extern std::string g_box_body; extern bool g_box_both; void DebugCommands(const X86Context& ctx, uint8_t* base); void PointTick(const X86Context& ctx, uint8_t* base); bool g_debug_god = false; }
void DarkwatchCoopTraceMessage(const X86Context& ctx, uint8_t* base) {
    if constexpr (kDebugTools) PointTick(ctx, base);
    if constexpr (kDebugTools) DebugCommands(ctx, base);  // also in single player, to compare with what the game does alone
    if (!TwoPlayers(base)) return;
    const auto now = Clock::now();
    {
        // item 5: the HUD draws the teammate's green reticle and the cross over the head only for actors in the
        // teammate category (bit 3 of +0x90, DE891 lists categories 3 and 4). A local co-op partner has it; the
        // other phone's player here does not, so give it the bit the player of this phone carries.
        static Clock::time_point tagged{};
        if (now - tagged >= std::chrono::milliseconds(500)) {
            tagged = now;
            const uint32_t a = TracePlayer(base, 0), b = TracePlayer(base, 1);
            for (const auto [mine, theirs] : {std::pair{a, b}, std::pair{b, a}}) {
                if (!mine || !theirs || !LocalPlayer(base, mine) || LocalPlayer(base, theirs)) continue;
                if (!Span(base, mine, 0x94) || !Span(base, theirs, 0x94)) continue;
                const uint32_t lo = Word(base, mine + 0x90), rlo = Word(base, theirs + 0x90);
                if (!(lo & 8) || (rlo & 8)) continue;
                const uint32_t tagged_flags = rlo | 8u; std::memcpy(base + theirs + 0x90, &tagged_flags, 4);
                static unsigned noted = 0;
                if (noted++ < 8) LOGI("lan: the other player's actor marked as a teammate here (flags %08X -> %08X, mine %08X)", rlo, rlo | 8, lo);
            }
        }
    }
    if constexpr (!kDebugTools) return;  // the rest only logs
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
    // android debug: the whole damage message (B2 from 065264) and its hit companion (136), to learn their layout
    if ((event == 0xB2 || event == 0x136) && Span(base, message, 0x48)) {
        static unsigned damage_lines = 0;
        if (damage_lines++ < 60) {
            char line[400]; int at = 0;
            for (int k = 2; k < 18; ++k) at += std::snprintf(line + at, sizeof(line) - at, " %08X", Word(base, message + 4 * k));
            char c[72];
            LOGI("coop: damage %X to %s from %06X:%s", event, Who(base, ctx.ecx, a), ret, line);
            (void)c;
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
    case 0x22: {
        // show (value 1) / hide (0) an actor: who hides the other player's copy
        static unsigned show_lines = 0;
        if (show_lines++ < 600)
            LOGI("coop: show %u to %08X %s %s from %06X", Span(base, message, 12) ? Word(base, message + 8) : 9u, ctx.ecx,
                 Who(base, ctx.ecx, a), player ? (LocalPlayer(base, ctx.ecx) ? "(here)" : "(copy)") : "", ret);
        return;
    }
    case 0x34: case 0x35: case 0x33: {
        // button map push (34) / pop (35): a player whose map stack keeps a cinematic's map cannot move
        static unsigned map_lines = 0;
        char text[48] = "";
        const auto str = Span(base, message, 12) ? Word(base, message + 8) : 0;
        if (str && Span(base, str, 40)) { std::memcpy(text, base + str, 40); text[40] = 0; for (char& ch : text) if (ch && (ch < 32 || ch > 126)) ch = '.'; }
        if (player && map_lines++ < 200)
            LOGI("coop: button map %X to %s %s [%s] from %06X", event, Who(base, ctx.ecx, a),
                 LocalPlayer(base, ctx.ecx) ? "(here)" : "(copy)", text, ret);
        return;
    }
    case 0x13F: case 0x140: case 0x145: case 0x146: case 0x18F: case 0x190: {
        // the level scripts' blood bar and rune messages (WrongTrain_B RemovePowers / B_Coop_Support / DepleteBlood)
        static std::map<uint64_t, unsigned> blood_lines;
        if (player && blood_lines[uint64_t(event) << 32 | ctx.ecx]++ < 12)
            LOGI("coop: blood message %X (%s) to %s %s from %06X: %08X %08X", event,
                 event == 0x13F ? "DepleteBlood" : event == 0x145 ? "HUDShowBlood" : event == 0x146 ? "HUDHideBlood" :
                 event == 0x18F ? "SetInventoryItemCount" : "?", Who(base, ctx.ecx, a),
                 LocalPlayer(base, ctx.ecx) ? "(here)" : "(copy)", ret, Word(base, message + 8), Word(base, message + 12));
        return;
    }
    case 0x181: case 0x182: case 0x14D: case 0x14E: case 0x1C0: case 0x32: {
        // the level scripts' view handoff (WrongTrain_B ActiveViewBegin/MyEnd): weapons, HUD, lowered weapon, button map
        static unsigned view_lines = 0;
        if (player && view_lines++ < 200)
            LOGI("coop: view message %X (%s) to %s %s from %06X", event,
                 event == 0x181 ? "ActivateWeaponManager" : event == 0x182 ? "DeactivateWeaponManager" : event == 0x14D ? "HUDShow" :
                 event == 0x14E ? "HUDHide" : event == 0x1C0 ? "LowerWeapon" : "ButtonMap?", Who(base, ctx.ecx, a),
                 LocalPlayer(base, ctx.ecx) ? "(here)" : "(copy)", ret);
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
    if constexpr (!kDebugTools) return;
    if (!TwoPlayers(base)) return;
    LOGI("coop: cinematic %u %s from %06X", id, start ? "starts" : "ends", ret);
    Shot(Clock::now());
}
void DarkwatchCoopTraceCheckpoint(const uint8_t* base, const char* point, uint32_t target) {
    if constexpr (!kDebugTools) return;
    if (!TwoPlayers(base)) return;
    char a[72];
    LOGI("coop: checkpoint %s at %s", point, Who(base, target, a));
}
void DarkwatchCoopTraceTrigger(const uint8_t* base, uint32_t trigger, uint32_t actor) {
    if constexpr (!kDebugTools) return;
    if (!TwoPlayers(base)) return;
    static unsigned count = 0;
    if (count++ > 2000) return;
    float at[3]{}; if (Span(base, trigger, 0x8C)) std::memcpy(at, base + trigger + 0x80, 12);
    char a[72];
    LOGI("coop: trigger %08X at (%.1f %.1f %.1f) entered by %s, uses %d", trigger, at[0], at[1], at[2],
         Who(base, actor, a), Span(base, trigger, 0x28) ? int(Word(base, trigger + 0x24)) : 0);
}

namespace { uint32_t NameHash(const uint8_t* base, uint32_t actor); void PointTrigger(const uint8_t* base, uint32_t trigger); }
static std::map<uint64_t, Clock::time_point> g_npc_trigger;  // {volume, character}: when it last set it off here
// android: name every trigger volume a player sets off on this phone, to follow where the phones part ways
// A trigger volume lists who is inside, but only whom this machine owns (222AA5 asks with message 24): the other
// player's copy never got in, and a script's Trigger.IsActorIn (222644, called at 22E70E) said "no" of them everywhere.
// M09_F's cage fight ends on that answer for player 0, the host's: inside, the last scene; outside, one more Oozer and
// four super reapers. The client always got the second, cut short by the host's scene. The copy's visits are noted here
// (the volumes are looked through every third frame) and only the scripts' question hears of them; nothing is set off.
std::map<uint32_t, Clock::time_point> g_copy_inside;
X86_EXTERN_FUNC(__imp__sub_00222AA5);
X86_FUNC(sub_00222AA5) {
    const auto actor = Word(base, uint64_t(ctx.esp) + 4);
    if (actor && (actor == Player(base, 0) || actor == Player(base, 1)) && !LocalPlayer(base, actor)) {
        if (g_copy_inside.size() > 512) g_copy_inside.clear();
        g_copy_inside[ctx.ecx] = Clock::now();
    }
    __imp__sub_00222AA5(ctx, base);
}
X86_EXTERN_FUNC(__imp__sub_00222644);
X86_FUNC(sub_00222644) {
    const auto trigger = ctx.ecx, asked = Word(base, uint64_t(ctx.esp) + 4);
    const bool script = Word(base, ctx.esp) == 0x22E713;
    __imp__sub_00222644(ctx, base);
    if (!script || (ctx.eax & 0xFF)) return;
    const auto seen = g_copy_inside.find(trigger);
    if (seen == g_copy_inside.end() || Clock::now() - seen->second > std::chrono::milliseconds(400)) return;
    uint32_t remote = 0; bool host = false;
    if (!DarkwatchOnlineCampaignReady(ctx, base) || !Context(ctx, base, remote, host)) return;
    for (uint32_t i = 0; i < 2; ++i) {
        const auto player = Player(base, i);
        if (!Span(base, player, 0x9C) || LocalPlayer(base, player) || Word(base, player + 0x70) != asked) continue;
        ctx.eax = (ctx.eax & ~0xFFu) | 1;
        static std::map<uint32_t, unsigned> told;
        if (told.size() < 64 && !told[trigger]++) {
            float at[3]{}; if (Span(base, trigger, 0x8C)) std::memcpy(at, base + trigger + 0x80, 12);
            LOGI("lan: a script asks if the other player is in the trigger at (%.1f %.1f %.1f): yes", at[0], at[1], at[2]);
        }
    }
}
// A volume without a limit of uses stays on the phone of whoever enters it: most of them hurt, kill or change the sounds
// of that player. M20 Hub_B's TriggerFirstCannonballs is one too, but its script is the level's (balls 8 to 10 and the
// shake, for both players in split screen): the balls fell on one phone only.
static bool SharedVolume(const uint8_t* base, uint32_t trigger) {
    float p[3]; std::memcpy(p, base + trigger + 0x80, 12);
    return int(Word(base, trigger + 0x24)) == -1 && std::fabs(p[0] - 1.1f) < 0.06f && std::fabs(p[1] - 5.5f) < 0.06f && std::fabs(p[2] - 35.4f) < 0.06f;
}
X86_FUNC(sub_002227F1) {
    const auto actor = Word(base, uint64_t(ctx.esp) + 4);
    const bool player = actor && (actor == Player(base, 0) || actor == Player(base, 1));
    if (player) { DarkwatchCoopTraceTrigger(base, ctx.ecx, actor); PointTrigger(base, ctx.ecx); }
    // android: whoever gets somewhere first finishes it: a one-shot trigger either player sets off is set off on
    // the other phone as well (the level exit, for one, only works on the host; item 6, host to client too)
    uint32_t remote = 0; bool host = false;
    if (player && !story.trigger_replay && LocalPlayer(base, actor) && Span(base, ctx.ecx, 0x8C) &&
        (Word(base, ctx.ecx) == 0x4428EC || Word(base, ctx.ecx) == 0x442904) && (int(Word(base, ctx.ecx + 0x24)) >= 1 || SharedVolume(base, ctx.ecx)) &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        TriggerPacket packet{};
        packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
        packet[5] = ++story.trigger_seq; packet[6] = 0x10006;
        std::memcpy(packet.data() + 7, base + ctx.ecx + 0x80, 12); packet[10] = Word(base, ctx.ecx);
        if (Position(packet.data() + 7) && story.trigger_out.size() < 32) {
            story.trigger_out.push_back(packet); if (!story.trigger_sends) story.trigger_sends = 3;
        }
    }
    // A volume waiting for a character (Cassidy at the church, before the tree): the game asks whoever enters whether
    // this machine owns it (message 24) and on the client no character is, so those never went off there, and what the
    // level runs from them (the waves, the tree) ran on the host only. The host's go to the client with the name.
    if (!player && actor && !story.trigger_replay && Span(base, actor, 0x9C) && Span(base, ctx.ecx, 0x8C) &&
        (Word(base, ctx.ecx) == 0x4428EC || Word(base, ctx.ecx) == 0x442904) &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        const auto who = NameHash(base, actor); const auto now = Clock::now();
        if (g_npc_trigger.size() > 512) g_npc_trigger.clear();
        auto& last = g_npc_trigger[uint64_t(ctx.ecx) << 32 | who];
        const bool fresh = last == Clock::time_point{} || now - last > std::chrono::seconds(10);
        last = now;
        if (host && who && fresh && story.trigger_out.size() < 24) {
            TriggerPacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = ++story.trigger_seq; packet[6] = 0x10006;
            std::memcpy(packet.data() + 7, base + ctx.ecx + 0x80, 12); packet[10] = Word(base, ctx.ecx); packet[11] = who;
            if (Position(packet.data() + 7)) {
                story.trigger_out.push_back(packet); if (!story.trigger_sends) story.trigger_sends = 3;
                static unsigned noted = 0; char n[32] = "?"; CopyName(base, Word(base, actor + 0x54), n);
                float at[3]; std::memcpy(at, packet.data() + 7, 12);
                if (noted++ < 128) LOGI("lan: trigger at (%.1f %.1f %.1f) set off by %s here, sent to the client", at[0], at[1], at[2], n);
            }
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

// The scenes' ActiveView_Begin script pauses the respawn timers ([game+0xA4]) and ActiveView_End lets them go on. A
// scene that ends its area (93, end of M10_B) is cut before the second script runs, and the pause went on into the
// next area: whoever died there never came back. A pause left with no scene playing is let go: soon after an area
// change, and much later in the same area, where a script may still be between two scenes.
void RespawnPauseTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    static Clock::time_point since{};
    static int area = -2, paused_in = -2;
    const auto game = Word(base, 0x4AC9A0);
    if (!Span(base, game, 0xA8) || !Word(base, uint64_t(game) + 0xA4)) { since = {}; paused_in = -2; return; }
    area = int(DarkwatchOnlineAreaCurrent());
    if (paused_in == -2) paused_in = area;
    if (int(Word(base, 0x4B7A4C)) > 0) { since = {}; return; }  // a scene is playing (the area may change under it)
    if (since == Clock::time_point{}) since = now;
    if (now - since < std::chrono::seconds(paused_in != area ? 4 : 20)) return;
    X86Context call = ctx; call.esp -= 256; call.ecx = game + 0x84;
    kernel::CallGuest(call, 0xCB3B8, {});
    LOGI("lan: respawns were left paused by a scene (area %d, now %d): going on", paused_in, area);
    since = {}; paused_in = -2;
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
struct Paired { uint32_t mine, hash; };
std::map<uint32_t, Paired> g_pair;                     // the other phone's enemy -> this phone's
std::map<uint32_t, Clock::time_point> g_pair_heard;    // theirs without a pair yet, since when
uint32_t PairOf(uint32_t actor) {
    for (const auto& [theirs, pair] : g_pair) if (pair.mine == actor) return theirs;
    return 0;
}
// bodies here that already stand for a death on the other phone: each counts once
std::map<uint32_t, Clock::time_point> g_dead_counted;
// "Kill" sent to an enemy at the moment it spawns is lost on it: asked again until it is dead
struct KillCheck { uint32_t actor, hash; Clock::time_point next; unsigned left; };
std::vector<KillCheck> g_kill_check;
// the living actor of this type and name nearest the other phone's position (spawned names can repeat)
uint32_t NearestNamed(const uint8_t* base, const char* type, const char* name, const float* at, uint32_t theirs = 0, uint32_t* dead_here = nullptr) {
    if (dead_here) *dead_here = 0;
    if (const auto pair = g_pair.find(theirs); pair != g_pair.end() && NamedActor(base, pair->second.mine, type, name) &&
        !(Word(base, pair->second.mine + 0x90) & 2)) return pair->second.mine;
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
            if (!NamedActor(base, actor, type, name)) continue;
            if (Word(base, actor + 0x90) & 2) {
                const auto counted = g_dead_counted.find(actor);
                if (dead_here && (counted == g_dead_counted.end() || Clock::now() - counted->second > std::chrono::seconds(15))) *dead_here = actor;
                continue;
            }
            if (theirs && PairOf(actor)) continue;  // it is another one's pair
            // a death from the other phone: not for one that is dying of another already, or that death is lost and
            // one more of a wave of the same name stays alive here (M09_A's vanilla_reaper_wave)
            if (dead_here && std::any_of(g_kill_check.begin(), g_kill_check.end(),
                                         [&](const KillCheck& c) { return c.actor == actor; })) continue;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            const float x = p[0] - at[0], y = p[1] - at[1], z = p[2] - at[2], d = std::sqrt(x * x + y * y + z * z);
            if (d < nearest) { nearest = d; best = actor; }
        }
    }
    return best;
}
bool Breakable(const uint8_t* base, uint32_t actor);
uint32_t NameHash(const uint8_t* base, uint32_t actor) {
    char type[32], name[32] = "";
    if (!CopyName(base, Word(base, actor + 0x50), type)) return 0;
    // unnamed props (the shelf bottles) hash by type only; where they stand tells them apart
    if (!CopyName(base, Word(base, actor + 0x54), name) && !Breakable(base, actor)) return 0;
    uint32_t h = 2166136261u;
    for (const char* c : {static_cast<const char*>(type), "|", static_cast<const char*>(name)})
        for (; *c; ++c) { h ^= uint8_t(*c); h *= 16777619u; }
    return h ? h : 1;
}
// a character the AI moves: not a player, alive, a networked actor (4432DC part) or a character controller
// (41F878), and none of the props whose names say what they are
// Ground Zero's boss (Cassidy or Tala, by the choice made): it has neither of the components of the other enemies
bool LastBoss(const uint8_t* base, uint32_t actor) {
    char type[32];
    return CopyName(base, Word(base, uint64_t(actor) + 0x50), type) &&
        (!std::strncmp(type, "BossCassidy", 11) || !std::strncmp(type, "BossTala", 8));
}
bool Enemy(const uint8_t* base, uint32_t actor) {
    if (!Span(base, actor, 0x9C) || base[actor + 0x5E] || (Word(base, actor + 0x90) & 2) ||
        actor == Player(base, 0) || actor == Player(base, 1)) return false;
    if (LastBoss(base, actor)) return true;
    if (!Component(base, actor, 0x4432DC, 0x24) && !Component(base, actor, 0x41F878, 0x320)) return false;
    char type[32];
    if (!CopyName(base, Word(base, actor + 0x50), type)) return false;
    for (const char* prop : {"Door", "Pickup", "Speaker", "Trigger", "Rune", "Crate", "Bottle", "Carcass", "Horse"})
        if (std::strstr(type, prop)) return false;
    return true;
}
// item 4: a breakable prop (bottles, barrels, crates) a shot can break; DetPak charges keep their own explosion sync
bool Breakable(const uint8_t* base, uint32_t actor) {
    if (!Span(base, actor, 0x9C) || base[actor + 0x5E] || (Word(base, actor + 0x90) & 2) ||
        actor == Player(base, 0) || actor == Player(base, 1)) return false;
    char type[32];
    if (!CopyName(base, Word(base, actor + 0x50), type) || std::strstr(type, "DetPak")) return false;
    return std::strstr(type, "Destructible") || std::strstr(type, "Barrel") || std::strstr(type, "Crate") ||
           std::strstr(type, "Bottle");
}
// when a player last hurt an enemy here: its health is not overwritten for a moment, the other phone's may be older
std::map<uint32_t, Clock::time_point> g_shot;
uint32_t HealthAt(const uint8_t* base, uint32_t actor);
// the Mark of Evil: rooted, with health and a script of its own, but no network component (a ScourgeTotem has no
// health: it is used with A, see TotemTick)
bool Rooted(const uint8_t* base, uint32_t actor) {
    char type[32];
    return Span(base, actor, 0x9C) && !base[actor + 0x5E] && !(Word(base, actor + 0x90) & 2) &&
           CopyName(base, Word(base, actor + 0x50), type) && !std::strcmp(type, "MarkOfEvil");
}
// whatever has health: also the trees, breakable doors and windows, which no other rule names
bool Damageable(const uint8_t* base, uint32_t actor) {
    if (Enemy(base, actor) || Breakable(base, actor)) return true;
    if (!Span(base, actor, 0x9C) || base[actor + 0x5E] || (Word(base, actor + 0x90) & 2) ||
        actor == Player(base, 0) || actor == Player(base, 1)) return false;
    char type[32];
    return CopyName(base, Word(base, actor + 0x50), type) && !std::strstr(type, "DetPak") && HealthAt(base, actor);
}
// a weapon a dying player dropped (DroppedBasicPistol, DroppedRevolver...): its type's hash, 0 for anything else
uint32_t DroppedWeapon(const uint8_t* base, uint32_t actor) {
    if (!Span(base, actor, 0x9C) || base[actor + 0x5E]) return 0;
    char type[32];
    if (!CopyName(base, Word(base, actor + 0x50), type) || std::strncmp(type, "Dropped", 7)) return 0;
    uint32_t h = 2166136261u;
    for (const char* c = type; *c; ++c) { h ^= uint8_t(*c); h *= 16777619u; }
    return h ? h : 1;
}
uint32_t HealthAt(const uint8_t* base, uint32_t actor);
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
// android debug: commands from /storage/emulated/0/Darkwatch/cmd.txt, run once on the game thread and the file
// removed, to test co-op unattended over adb. "tp <1|2> x y z" places a player; "near <1|2> <actor> [dx dy dz]"
// places it beside a named actor; "where <actor>" logs that actor's position. No file, nothing happens.
// android debug: "points", a quick save for chasing bugs. With a folder pontos/ beside cmd.txt the host keeps a diary of the
// area being played in pontos/auto.txt: the triggers the two players set off, deaths, things used, choices, and every
// two seconds where both are. "point <file> [seconds]" loads the area again on both phones, without closing the game,
// goes through that diary as fast as the level allows (waiting for each enemy or trigger to exist, scenes skipped) and
// puts the host's player where it was; "replay <file> [seconds]" does it in an area just opened. The diary is made of
// names and places, so it outlives a new build. Weapons and ammunition are not in it. No folder, nothing happens.
struct PointStep { long ms; char kind; std::string type, name; float at[3]; uint32_t value; };
constexpr const char* kPoints = "/storage/emulated/0/Darkwatch/pontos/";
struct PointState {
    FILE* out = nullptr;
    bool fresh = true, pending = false, running = false, busy = false;
    Clock::time_point t0{}, since{}, where{}, asked{};
    std::vector<PointStep> steps; size_t next = 0; unsigned done = 0, missed = 0;
    std::set<std::string> seen;
    std::map<std::string, int> died;  // in this area so far, by type and name: a chain of explosions runs ahead of the diary
};
PointState g_point;
void PointWrite(char kind, const char* type, const char* name, const float* at, uint32_t value) {
    if constexpr (!kDebugTools) return;
    if (!g_point.out) return;
    const long ms = long(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - g_point.t0).count());
    std::fprintf(g_point.out, "%ld|%c|%s|%s|%.3f|%.3f|%.3f|%X\n", ms, kind, type, name, at[0], at[1], at[2], value);
    std::fflush(g_point.out);
}
bool PointRead(const char* file, float seconds) {
    FILE* f = std::fopen((std::string(kPoints) + file + ".txt").c_str(), "r");
    if (!f) return false;
    g_point.steps.clear(); g_point.next = 0; g_point.done = g_point.missed = 0;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        PointStep s{};
        std::string text = line; std::vector<std::string> part; size_t from = 0;
        for (size_t cut; (cut = text.find('|', from)) != text.npos; from = cut + 1) part.push_back(text.substr(from, cut - from));
        part.push_back(text.substr(from));
        if (part.size() != 8 || part[1].size() != 1) continue;
        s.ms = std::atol(part[0].c_str()); s.kind = part[1][0]; s.type = part[2]; s.name = part[3];
        for (int k = 0; k < 3; ++k) s.at[k] = float(std::atof(part[size_t(4 + k)].c_str()));
        s.value = uint32_t(std::strtoul(part[7].c_str(), nullptr, 16));
        if (seconds > 0 && s.ms > long(seconds * 1000)) break;
        g_point.steps.push_back(s);
    }
    std::fclose(f);
    return true;
}
void DebugCommands(const X86Context& ctx, uint8_t* base) {
    static Clock::time_point last{};
    static bool busy = false;
    const auto now = Clock::now();
    if (busy || now - last < std::chrono::milliseconds(250)) return;
    last = now;
    constexpr const char* kFile = "/storage/emulated/0/Darkwatch/cmd.txt";
    FILE* f = std::fopen(kFile, "r");
    if (!f) return;
    std::vector<std::string> lines;
    char line[160];
    while (std::fgets(line, sizeof(line), f)) lines.emplace_back(line);
    std::fclose(f);
    std::remove(kFile);
    busy = true;
    auto find = [&](const char* name) {
        uint32_t found = 0;
        EachActor(base, [&](uint32_t actor) {
            if (!found && Span(base, actor, 0x9C) && !base[actor + 0x5E] && Name(base, Word(base, actor + 0x54), name)) found = actor;
        });
        return found;
    };
    auto place = [&](uint32_t actor, const float* to) {
        uint32_t event[6]{0x41E948, 0x1E, 0, 0, 0, 1};
        std::memcpy(event + 2, to, 12);
        X86Context call = ctx; call.esp -= 256;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor;
        kernel::CallGuest(call, 0x216560, {call.esp});
    };
    for (const auto& text : lines) {
        char verb[16] = "", name[64] = ""; int who = 0; float v[3]{}, d[3]{}; unsigned v_addr = 0, v_bytes = 0;
        char a[72];
        if (std::sscanf(text.c_str(), "tp %d %f %f %f", &who, &v[0], &v[1], &v[2]) == 4 && (who == 1 || who == 2)) {
            const auto player = TracePlayer(base, unsigned(who - 1));
            if (player) place(player, v);
            LOGI("debug: tp P%d to (%.1f %.1f %.1f)%s", who, v[0], v[1], v[2], player ? "" : ": no such player");
        } else if (std::sscanf(text.c_str(), "near %d %63s %f %f %f", &who, name, &d[0], &d[1], &d[2]) >= 2 && (who == 1 || who == 2)) {
            const auto player = TracePlayer(base, unsigned(who - 1)), actor = find(name);
            float at[3]{}; Pos(base, actor, at);
            if (!d[0] && !d[1] && !d[2]) { d[0] = 3; d[1] = 0.5f; }
            for (int k = 0; k < 3; ++k) at[k] += d[k];
            if (player && actor) place(player, at);
            LOGI("debug: near P%d %s -> (%.1f %.1f %.1f)%s", who, actor ? Who(base, actor, a) : name, at[0], at[1], at[2],
                 player && actor ? "" : ": not found");
        } else if (std::sscanf(text.c_str(), "dump %63s", name) == 1 && !std::strncmp(text.c_str(), "dump ", 5)) {
            // dump <name> [offset of a pointer to follow] [bytes]
            unsigned follow = 0, bytes = 0xA0;
            std::sscanf(text.c_str(), "dump %*s %x %x", &follow, &bytes);
            auto actor = find(name);
            if (actor && follow) actor = Word(base, actor + follow);
            bytes = std::min(bytes, 0x400u);
            if (actor && Span(base, actor, bytes)) {
                std::string line;
                for (uint32_t i = 0; i < bytes; i += 4) {
                    char w[24]; float f; std::memcpy(&f, base + actor + i, 4);
                    std::snprintf(w, sizeof(w), " %02X:%08X(%.2f)", i, Word(base, actor + i), f); line += w;
                    if ((i & 0x1C) == 0x1C) { LOGI("debug: dump %s%s", name, line.c_str()); line.clear(); }
                }
            } else LOGI("debug: dump %s: not found", name);
        } else if (std::sscanf(text.c_str(), "seek %63s", name) == 1 && !std::strncmp(text.c_str(), "seek", 4)) {
            // where else the actor's position is kept: its parts ({type, pointer} pairs at [+0x64], count +0x60)
            const auto actor = find(name);
            if (actor) {
                float pos[3]; std::memcpy(pos, base + actor + 0x40, 12);
                const auto parts = Word(base, actor + 0x64), count = Word(base, actor + 0x60) & 0xFFFF;
                for (uint32_t i = 0; i < count && i < 32 && Span(base, parts + 8 * i, 8); ++i) {
                    const auto type = Word(base, parts + 8 * i), part = Word(base, parts + 8 * i + 4);
                    for (uint32_t off = 0; off + 12 <= 0x300 && Span(base, part + off, 12); off += 4) {
                        float f[3]; std::memcpy(f, base + part + off, 12);
                        if (std::fabs(f[0] - pos[0]) < 0.05f && std::fabs(f[1] - pos[1]) < 0.05f && std::fabs(f[2] - pos[2]) < 0.05f)
                            LOGI("debug: seek %s part %u type %X at %08X: position at +%X", name, i, type, part, off);
                    }
                }
            }
            LOGI("debug: seek %s done%s", name, actor ? "" : ": not found");
        } else if (std::sscanf(text.c_str(), "rune %x", &v_addr) == 1 && !std::strncmp(text.c_str(), "rune ", 5)) {
            // rune <name address>: the native query the ground pound uses, whether player 1 holds the rune's pieces
            const auto player = TracePlayer(base, 0);
            uint32_t got = 0;
            if (player) { X86Context call = ctx; call.esp -= 256; got = kernel::CallGuest(call, 0xB9204, {player, v_addr}) & 0xFF; }
            LOGI("debug: rune %08X player %08X -> %u", v_addr, player, got);
        } else if (text.rfind("triggers", 0) == 0) {
            // the one-shot trigger volumes the scans have seen: where they are and how many uses are left
            unsigned shown = 0;
            for (const uint32_t t : g_triggers) {
                if (!Span(base, t, 0x8C) || (Word(base, t) != 0x4428EC && Word(base, t) != 0x442904)) continue;
                float p[3]; std::memcpy(p, base + t + 0x80, 12);
                if (shown++ < 80) LOGI("debug: trigger %08X at (%.1f %.1f %.1f) uses %d", t, p[0], p[1], p[2], int(Word(base, t + 0x24)));
            }
        } else if (std::sscanf(text.c_str(), "poke %x %x", &v_addr, &v_bytes) == 2 && !std::strncmp(text.c_str(), "poke ", 5)) {
            // debug only: write one word of guest memory
            if (Span(base, v_addr, 4)) { const auto old = Word(base, v_addr); std::memcpy(base + v_addr, &v_bytes, 4); LOGI("debug: poke %08X %08X -> %08X", v_addr, old, v_bytes); }
        } else if (std::sscanf(text.c_str(), "show %63s %u", name, &v_bytes) == 2) {
            // debug only: the ShowActor message (22) to P1/P2
            uint32_t actor = !std::strcmp(name, "P2") ? TracePlayer(base, 1) : !std::strcmp(name, "P1") ? TracePlayer(base, 0) : 0;
            if (!actor) actor = uint32_t(std::strtoul(name, nullptr, 16));
            if (actor && Span(base, actor, 0x60)) {
                const uint32_t event[]{0x41E948, 0x22, v_bytes, 0, 0, 0};
                X86Context call = ctx; call.esp -= 256;
                std::memcpy(base + call.esp, event, sizeof(event));
                call.ecx = actor; kernel::CallGuest(call, 0x216560, {call.esp});
            }
            LOGI("debug: show %s %u%s", name, v_bytes, actor ? "" : ": not found");
        } else if (std::sscanf(text.c_str(), "pokeb %x %x", &v_addr, &v_bytes) == 2) {
            if (Span(base, v_addr, 1)) { LOGI("debug: pokeb %08X %02X -> %02X", v_addr, base[v_addr], v_bytes & 255); base[v_addr] = uint8_t(v_bytes); }
        } else if (std::sscanf(text.c_str(), "dumpa %x %x", &v_addr, &v_bytes) == 2) {
            v_bytes = std::min(v_bytes, 0x400u);
            std::string line;
            for (uint32_t i = 0; i < v_bytes && Span(base, v_addr + i, 4); i += 4) {
                char w[24]; float f; std::memcpy(&f, base + v_addr + i, 4);
                std::snprintf(w, sizeof(w), " %02X:%08X(%.2f)", i, Word(base, v_addr + i), f); line += w;
                if ((i & 0x1C) == 0x1C) { LOGI("debug: dumpa %08X%s", v_addr, line.c_str()); line.clear(); }
            }
        } else if (std::sscanf(text.c_str(), "level %63s", name) == 1 && !std::strncmp(text.c_str(), "level ", 6)) {
            // debug only: the native EndLevel action to a named level (single player), as online_area_travel does
            X86Context call = ctx; const auto temporary = ctx.esp - 1024;
            uint8_t saved[128]; std::memcpy(saved, base + temporary, sizeof(saved));
            std::memset(base + temporary, 0, sizeof(saved));
            std::memcpy(base + temporary + 8, name, std::strlen(name) + 1);
            call.esp = temporary - 256; call.ecx = temporary;
            const auto description = kernel::CallGuest(call, 0xE0C6B, {});
            bool ok = Span(base, description, 12) && Word(base, description) == 0x424BF0;
            if (ok) {
                call.ecx = description + 4; kernel::CallGuest(call, 0x138FA, {temporary + 8});
                base[description + 8] = 0;
                call.ecx = description;
                const auto action = kernel::CallGuest(call, 0x104BAE, {});
                ok = Span(base, action, 0x90) && Word(base, action) == 0x42F008;
                if (ok) {
                    call.ecx = action; kernel::CallGuest(call, 0x104BF0, {});
                    call.ecx = action; kernel::CallGuest(call, 0x104BCE, {1});
                }
                call.ecx = description; kernel::CallGuest(call, 0xB9491, {1});
            }
            std::memcpy(base + temporary, saved, sizeof(saved));
            LOGI("debug: level %s%s", name, ok ? "" : ": failed");
        } else if (text.rfind("god", 0) == 0) {
            // debug only: this phone's player takes no damage (god on / god off)
            g_debug_god = text.find("off") == std::string::npos;
            LOGI("debug: god %s", g_debug_god ? "on" : "off");
        } else if (std::sscanf(text.c_str(), "around %f %f %f %f", &v[0], &v[1], &v[2], &d[0]) == 4) {
            // every actor within a radius, with its address (what a death left behind)
            unsigned shown = 0;
            EachActor(base, [&](uint32_t actor) {
                if (shown >= 80 || !Span(base, actor, 0x9C)) return;
                float p[3]; std::memcpy(p, base + actor + 0x40, 12);
                const float x = p[0] - v[0], y = p[1] - v[1], z = p[2] - v[2];
                if (x * x + y * y + z * z > d[0] * d[0]) return;
                char t[32] = "?", n[32] = "?"; CopyName(base, Word(base, actor + 0x50), t); CopyName(base, Word(base, actor + 0x54), n);
                ++shown;
                LOGI("debug: around %08X %s(%s) at (%.1f %.1f %.1f) flags %08X deleted %u", actor, n, t, p[0], p[1], p[2],
                     Word(base, actor + 0x90), base[actor + 0x5E]);
            });
            LOGI("debug: around done, %u", shown);
        } else if (std::sscanf(text.c_str(), "move %63s %f %f %f", name, &v[0], &v[1], &v[2]) == 4) {
            const auto actor = find(name);
            if (actor) {
                uint32_t event[6]{0x41E948, 0x1E, 0, 0, 0, 0};
                std::memcpy(event + 2, v, 12);
                X86Context call = ctx; call.esp -= 256;
                std::memcpy(base + call.esp, event, sizeof(event));
                call.ecx = actor;
                kernel::CallGuest(call, 0x216560, {call.esp});
            }
            LOGI("debug: move %s%s", name, actor ? "" : ": not found");
        } else if (std::sscanf(text.c_str(), "tilt %63s", name) == 1 && !std::strncmp(text.c_str(), "tilt", 4)) {
            // lay the prop on its side: rows (1 0 0) (0 0 1) (0 -1 0)
            const auto actor = find(name);
            const float rows[3][3]{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}};
            if (actor) for (int r = 0; r < 3; ++r) std::memcpy(base + actor + 0x10 + 0x10 * r, rows[r], 12);
            LOGI("debug: tilt %s%s", name, actor ? "" : ": not found");
        } else if (std::sscanf(text.c_str(), "comps %63s", name) == 1 && !std::strncmp(text.c_str(), "comps", 5)) {
            // a player's components: vtable and the float at +9C (health lives in one of them)
            const auto actor = !std::strcmp(name, "P2") ? TracePlayer(base, 1) : TracePlayer(base, 0);
            uint16_t count = 0; uint32_t list = 0;
            if (actor && Span(base, actor, 0x68)) { std::memcpy(&count, base + actor + 0x60, 2); list = Word(base, actor + 0x64); }
            for (unsigned i = 0; i < count && i < 64 && Span(base, list, (i + 1) * 8); ++i) {
                const auto c = Word(base, list + i * 8 + 4);
                if (!Span(base, c, 0xA0)) continue;
                float f[4]; std::memcpy(f, base + c + 0x90, 16);
                LOGI("debug: comps %s %08X vt %06X 90..9C %.1f %.1f %.1f %.1f", name, c, Word(base, c), f[0], f[1], f[2], f[3]);
            }
        } else if (std::sscanf(text.c_str(), "posfind %63s", name) == 1 && !std::strncmp(text.c_str(), "posfind", 7)) {
            // where a player's position is kept: float triplets near the actor's +40 position in its components and
            // the objects they point to; "trip P2 <vt> <off>" then reads the same slot on another player
            const auto actor = !std::strcmp(name, "P2") ? TracePlayer(base, 1) : TracePlayer(base, 0);
            uint16_t count = 0; uint32_t list = 0; unsigned shown = 0;
            if (actor && Span(base, actor, 0x68)) { std::memcpy(&count, base + actor + 0x60, 2); list = Word(base, actor + 0x64); }
            float at[3]{}; if (actor) std::memcpy(at, base + actor + 0x40, 12);
            auto near = [&](uint32_t a) {
                float f[3]; std::memcpy(f, base + a, 12);
                return std::fabs(f[0] - at[0]) < 0.3f && std::fabs(f[1] - at[1]) < 2.5f && std::fabs(f[2] - at[2]) < 0.3f && std::fabs(at[2]) > 1;
            };
            for (unsigned i = 0; i < count && i < 64 && Span(base, list, (i + 1) * 8); ++i) {
                const auto c = Word(base, list + i * 8 + 4);
                if (!Span(base, c, 0x200)) continue;
                for (uint32_t o = 0; o + 12 <= 0x200; o += 4) if (near(c + o) && shown++ < 80)
                    LOGI("debug: posfind %s vt %06X +%03X direct", name, Word(base, c), o);
                for (uint32_t o = 0; o < 0x200; o += 4) {
                    const auto q = Word(base, c + o);
                    if (q < 0x01000000 || q >= 0x04000000 || !Span(base, q, 0x200)) continue;
                    for (uint32_t k = 0; k + 12 <= 0x200; k += 4) if (near(q + k) && shown++ < 80)
                        LOGI("debug: posfind %s vt %06X +%03X -> +%03X", name, Word(base, c), o, k);
                }
            }
            LOGI("debug: posfind %s done (%.2f %.2f %.2f)", name, at[0], at[1], at[2]);
        } else if (std::sscanf(text.c_str(), "trip %63s %x %x %x", name, &v_addr, &v_bytes, &who) == 4) {
            const auto actor = !std::strcmp(name, "P2") ? TracePlayer(base, 1) : TracePlayer(base, 0);
            uint16_t count = 0; uint32_t list = 0;
            if (actor && Span(base, actor, 0x68)) { std::memcpy(&count, base + actor + 0x60, 2); list = Word(base, actor + 0x64); }
            for (unsigned i = 0; i < count && i < 64 && Span(base, list, (i + 1) * 8); ++i) {
                const auto c = Word(base, list + i * 8 + 4);
                if (!Span(base, c, 0x200) || Word(base, c) != v_addr) continue;
                uint32_t a = c + v_bytes;
                if (who >= 0) { const auto q = Word(base, c + v_bytes); a = Span(base, q, 0x200) ? q + uint32_t(who) : 0; }
                float f[3]{}; if (a && Span(base, a, 12)) std::memcpy(f, base + a, 12);
                LOGI("debug: trip %s vt %06X +%03X -> +%03X = (%.2f %.2f %.2f)", name, v_addr, v_bytes, unsigned(who), f[0], f[1], f[2]);
            }
        } else if (std::sscanf(text.c_str(), "findv %63s %f", name, &v[0]) == 2) {
            // a value (as int or float) in the player's components and the objects they point to, to find ammo
            const auto actor = !std::strcmp(name, "P2") ? TracePlayer(base, 1) : TracePlayer(base, 0);
            uint16_t count = 0; uint32_t list = 0; unsigned shown = 0;
            if (actor && Span(base, actor, 0x68)) { std::memcpy(&count, base + actor + 0x60, 2); list = Word(base, actor + 0x64); }
            const uint32_t want_i = uint32_t(int(v[0])); uint32_t want_f; std::memcpy(&want_f, &v[0], 4);
            auto scan = [&](uint32_t obj, uint32_t from, int depth, auto& self) -> void {
                if (!Span(base, obj, 0x200) || shown > 60) return;
                for (uint32_t o = 0; o < 0x200; o += 4) {
                    const auto w = Word(base, obj + o);
                    if (w == want_i || w == want_f)
                        if (shown++ < 60) LOGI("debug: findv %08X+%03X (vt %06X, from %08X) = %08X", obj, o, Word(base, obj), from, w);
                    if (depth && w >= 0x01000000 && w < 0x04000000 && (o & 3) == 0) self(w, obj, depth - 1, self);
                }
            };
            for (unsigned i = 0; i < count && i < 64 && Span(base, list, (i + 1) * 8); ++i) scan(Word(base, list + i * 8 + 4), actor, 1, scan);
            LOGI("debug: findv done");
        } else if (std::sscanf(text.c_str(), "hurtnear %f %f", &d[0], &v[0]) == 2) {
            // the damage message to every living enemy within a radius of this phone's first player
            const auto player = TracePlayer(base, 0);
            std::vector<uint32_t> near;
            if (player) EachActor(base, [&](uint32_t actor) {
                if (!Span(base, actor, 0x9C) || !Enemy(base, actor) || base[actor + 0x5E]) return;
                const float* p = reinterpret_cast<const float*>(base + actor + 0x40);
                const float* q = reinterpret_cast<const float*>(base + player + 0x40);
                const float x = p[0] - q[0], y = p[1] - q[1], z = p[2] - q[2];
                if (x * x + y * y + z * z <= d[0] * d[0] && near.size() < 32) near.push_back(actor);
            });
            for (const auto actor : near) {
                uint32_t event[18]{0x41E948, 0xB2, player, 0, 0, 0};
                std::memcpy(event + 3, &v[0], 4);
                std::memcpy(event + 6, base + actor + 0x40, 12); std::memcpy(event + 12, base + actor + 0x40, 12);
                X86Context call = ctx; call.esp -= 256;
                std::memcpy(base + call.esp, event, sizeof(event));
                call.ecx = actor;
                kernel::CallGuest(call, 0x216560, {call.esp});
                char n[32] = "?"; CopyName(base, Word(base, actor + 0x54), n);
                LOGI("debug: hurtnear %s", n);
            }
            LOGI("debug: hurtnear done, %zu", near.size());
        } else if (std::sscanf(text.c_str(), "point %63s %f", name, &v[0]) >= 1 && !std::strncmp(text.c_str(), "point ", 6)) {
            const std::string area = DarkwatchOnlineAreaName(DarkwatchOnlineAreaCurrent(), true);
            bool ok = PointRead(name, v[0]);
            std::string slot = area;
            for (const auto& s : g_point.steps) if (s.kind == 'A') slot = s.name;
            ok = ok && DarkwatchOnlineAreaAgain(base, slot.c_str());
            g_point.pending = ok; g_point.running = false; g_point.asked = now;
            LOGI("point: %s, %zu steps, area %s: %s", name, g_point.steps.size(), slot.c_str(), ok ? "loading it again" : "cannot load it from here");
        } else if (std::sscanf(text.c_str(), "replay %63s %f", name, &v[0]) >= 1 && !std::strncmp(text.c_str(), "replay ", 7)) {
            const bool ok = PointRead(name, v[0]);
            g_point.running = ok; g_point.pending = false; g_point.since = now;
            LOGI("point: %s, %zu steps: %s", name, g_point.steps.size(), ok ? "starting" : "no such file");
        } else if (std::sscanf(text.c_str(), "press %63s", name) == 1 && !std::strncmp(text.c_str(), "press ", 6)) {
            // the message the A button sends (B5AB5), as from this phone's player
            const auto actor = find(name), player = DarkwatchOnlineLocalPlayer(base) ? DarkwatchOnlineLocalPlayer(base) : TracePlayer(base, 0);
            LOGI("debug: press %s%s", name, actor && player ? "" : ": not found");
            if (actor && player) {
                const uint32_t event[]{0x41E948, 0x116, player, 0, 0, 0};
                X86Context call = ctx; call.esp -= 256;
                std::memcpy(base + call.esp, event, sizeof(event));
                call.ecx = actor;
                kernel::CallGuest(call, 0x216560, {call.esp});
            }
        } else if (!std::strncmp(text.c_str(), "boxoff", 6)) {
            X86Context call = ctx; call.esp -= 512; kernel::CallGuest(call, 0xF8BBD, {});
            LOGI("debug: box closed");
        } else if (!std::strncmp(text.c_str(), "boxok", 5)) {
            // what the script ShowOKTextBox does: CreateMessageBox, AddMessageBoxMenuEntry("GEN_ok"), ShowMessageBox(true)
            X86Context call = ctx; call.esp -= 1024;
            const uint32_t at = call.esp + 256; std::memset(base + at, 0, 128);
            std::memcpy(base + at + 64, "GEN_ok", 7);
            call.ecx = at; kernel::CallGuest(call, 0xC186B, {at + 80});
            call.ecx = at + 8; kernel::CallGuest(call, 0xC186B, {at + 64});
            const auto box = kernel::CallGuest(call, 0xF91C7, {at, at + 8, 0u, 0x3FB33333u});
            call.ecx = at + 24; kernel::CallGuest(call, 0xC6F18, {0xF8BE5u});
            call.ecx = at + 48; kernel::CallGuest(call, 0x138FA, {at + 64});
            call.ecx = box;
            kernel::CallGuest(call, 0x1EC330, {at + 48, Word(base, at + 24), Word(base, at + 28), Word(base, at + 32), Word(base, at + 36), Word(base, at + 40)});
            kernel::CallGuest(call, 0xF8B67, {box});
            call.ecx = box; kernel::CallGuest(call, 0x1EB87A, {2u});
            const uint32_t three = 3; std::memcpy(base + box + 0x3C, &three, 4);
            g_box_body = "GEN_ok"; g_box_both = false;
            LOGI("debug: box %08X shown", box);
        } else if (!std::strncmp(text.c_str(), "lanstop", 7)) {
            Failed(99);
        } else if (std::sscanf(text.c_str(), "hurt %63s %f", name, &v[0]) == 2) {
            // the native damage message, as from this phone's first player (a debug shortcut for a fight)
            const auto actor = !std::strcmp(name, "P1") ? TracePlayer(base, 0) : !std::strcmp(name, "P2") ? TracePlayer(base, 1) : find(name);
            const auto player = DarkwatchOnlineLocalPlayer(base) ? DarkwatchOnlineLocalPlayer(base) : TracePlayer(base, 0);
            if (actor && player) {
                uint32_t event[18]{0x41E948, 0xB2, player, 0, 0, 0};
                std::memcpy(event + 3, &v[0], 4);
                std::memcpy(event + 6, base + actor + 0x40, 12); std::memcpy(event + 12, base + actor + 0x40, 12);
                X86Context call = ctx; call.esp -= 256;
                std::memcpy(base + call.esp, event, sizeof(event));
                call.ecx = actor;
                kernel::CallGuest(call, 0x216560, {call.esp});
            }
            LOGI("debug: hurt %s by %.0f%s", name, v[0], actor ? "" : ": not found");
            if (actor && Damageable(base, actor) && DarkwatchOnlineLocalPlayer(base) && story.damage_out.size() < 64) {  // over LAN: as a shot, to both
                DamagePacket packet{};
                packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
                packet[5] = ++story.damage_seq; packet[6] = 0x100B2; packet[7] = NameHash(base, actor); std::memcpy(&packet[8], &v[0], 4);
                std::memcpy(packet.data() + 9, base + actor + 0x40, 12); std::memcpy(packet.data() + 15, base + actor + 0x40, 12);
                packet[21] = player == Player(base, 1) ? 1 : 0;
                story.damage_out.push_back(packet); g_shot[actor] = Clock::now();
            }
        } else if (std::sscanf(text.c_str(), "%15s %63s", verb, name) == 2 && !std::strcmp(verb, "list")) {
            unsigned shown = 0;
            EachActor(base, [&](uint32_t actor) {
                char t[32] = "", n[32] = "";
                if (shown >= 40 || !Span(base, actor, 0x9C) || base[actor + 0x5E]) return;
                CopyName(base, Word(base, actor + 0x50), t); CopyName(base, Word(base, actor + 0x54), n);
                if (!std::strstr(t, name) && !std::strstr(n, name)) return;
                float at[3]{}, hp = 0; Pos(base, actor, at); ++shown;
                if (const auto h = HealthAt(base, actor)) std::memcpy(&hp, base + h, 4);
                const auto net = Component(base, actor, 0x4432DC, 0x24), object = net ? Word(base, net + 0x1C) : 0;
                const bool on = object && Span(base, object, 0x4C);
                LOGI("debug: list %s(%s) at (%.1f %.1f %.1f) flags %08X hp %.1f net %08X owner %08X id %04X", n, t, at[0], at[1], at[2],
                     Word(base, actor + 0x90), hp, on ? Word(base, object + 0x2C) : 0, on ? Word(base, object + 0xC) : 0,
                     on ? Word(base, object + 0x44) & 0xFFFF : 0);
            });
        } else if (std::sscanf(text.c_str(), "%15s %63s", verb, name) == 2 && (!std::strcmp(verb, "chapter") || !std::strcmp(verb, "area"))) {
            const bool going = verb[0] == 'c' ? DarkwatchOnlineChapterGo(name) || DarkwatchLocalChapterGo(ctx, base, name) : DarkwatchOnlineAreaAgain(base, name) || DarkwatchLocalAreaGo(ctx, base, name);
            LOGI("debug: %s %s%s", verb, name, going ? "" : ": not possible here");
        } else if (text.rfind("life", 0) == 0) {  // everything with health, to compare two phones
            unsigned n_life = 0;
            EachActor(base, [&](uint32_t actor) {
                char t[32] = "", n[32] = "";
                if (!Span(base, actor, 0x9C) || base[actor + 0x5E]) return;
                const auto h = HealthAt(base, actor);
                if (!h) return;
                CopyName(base, Word(base, actor + 0x50), t); CopyName(base, Word(base, actor + 0x54), n);
                float at[3]{}, hp = 0; Pos(base, actor, at); std::memcpy(&hp, base + h, 4); ++n_life;
                LOGI("debug: life %s|%s|%.1f|%.1f|%.1f|%.0f|%08X|%X", t, n, at[0], at[1], at[2], hp, Word(base, actor + 0x90), Word(base, actor + 0x68));
            });
            LOGI("debug: life end %u", n_life);
        } else if (text.rfind("cam", 0) == 0) {
            float eye[3]{}, dir[3]{};
            const auto player = TracePlayer(base, 0);
            const bool ok = player && DarkwatchDebugCamera(base, player, eye, dir);
            LOGI("debug: cam eye=(%.2f,%.2f,%.2f) dir=(%.3f,%.3f,%.3f) ok=%d", eye[0], eye[1], eye[2], dir[0], dir[1], dir[2], int(ok));
        } else if (std::sscanf(text.c_str(), "%15s %63s", verb, name) == 2 && !std::strcmp(verb, "where")) {
            const auto actor = find(name);
            float at[3]{}; Pos(base, actor, at);
            LOGI("debug: where %s = (%.1f %.1f %.1f) flags %08X", actor ? Who(base, actor, a) : name, at[0], at[1], at[2],
                 Word(base, uint64_t(actor) + 0x90));
        }
    }
    busy = false;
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
// A boss that dashes (Lazarus in WrongTrain_B: out to (1000 -400 1000) and back in at a spot its AI picks at random,
// 58885 / 5890F, then the facing, 58949) went its own way on each phone. The host picks for both: the client drops
// its own copy's dash moves and follows the host's position, and its health (the boss bar) is the host's too.
bool DashMove(uint32_t from) { return from == 0x5888A || from == 0x58914 || from == 0x5894E; }
std::map<uint32_t, uint32_t> g_dashers;  // actor -> its name's hash, so a reused address is not taken for it
// the bosses are the host's from the start: with the nearer player leading, both phones pulled Lazarus' last form about
bool Boss(const uint8_t* base, uint32_t actor) {
    char type[32];
    return Span(base, actor, 0x9C) && CopyName(base, Word(base, uint64_t(actor) + 0x50), type) &&
        (!std::strncmp(type, "ScourgeV", 8) || !std::strcmp(type, "VampTala") || LastBoss(base, actor));
}
bool Dasher(const uint8_t* base, uint32_t actor) {
    if (Boss(base, actor)) return true;
    const auto it = g_dashers.find(actor);
    return it != g_dashers.end() && it->second == NameHash(base, actor);
}
uint32_t HealthAt(const uint8_t* base, uint32_t actor) {
    const auto part = Component(base, actor, 0x422674, 0xA0);
    return part ? part + 0x9C : 0;
}
// step 1 of the enemy sync: each enemy is led by the phone whose player is nearer to it (the one fighting it;
// the host leading everything kept pulling an enemy the client had woken back to where the host's still slept).
// Each phone sends where the enemies it leads are (those that moved, and each at least every 2 s); the other
// keeps its own AI but puts such an enemy back where the leader has it once they drift 1.5 units apart.
// Several enemies of one generator share a name, so the nearest of that name could be the wrong one, and when the two
// copies of an enemy were each near their own phone's player both phones led it and it lived in two places. Every
// enemy is sent with its address on the sending phone (+1: the sender leads it) and the address of its pair here;
// the host makes the pairs, the client takes them over.
// (g_pair, above)
bool PairAlive(const uint8_t* base, uint32_t actor, uint32_t hash) { return (Enemy(base, actor) || Rooted(base, actor)) && NameHash(base, actor) == hash; }
// Ground Zero's boss goes to its next stage when a hit leaves it at or below a health limit, and cannot be hurt from
// then until the stage's scene is over. Flying high it cannot be hurt either, at its own times on each phone: a hit
// that counted on the client only took the client's boss a stage ahead, the scene played on the host before its boss
// got there, and the host's could not be hurt ever again. The client's brain (vtable 4191C8, its actor at +10) hears
// of health (13E) from the host's packets only.
uint32_t g_boss_brain = 0;
bool g_boss_health_from_host = false;
}
X86_EXTERN_FUNC(__imp__sub_0002E1A9);
X86_FUNC(sub_0002E1A9) {
    uint32_t remote = 0; bool host = false;
    if (Word(base, Word(base, uint64_t(ctx.esp) + 4) + 4) == 0x13E && LastBoss(base, Word(base, uint64_t(ctx.ecx) + 0x10))) {
        g_boss_brain = ctx.ecx;
        if (!g_boss_health_from_host && DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host) && !host) {
            ctx.esp += 8;
            return;
        }
    }
    __imp__sub_0002E1A9(ctx, base);
}
namespace {
void LastBossStage(const X86Context& ctx, uint8_t* base, uint32_t actor, float health) {
    if (!Span(base, g_boss_brain, 0xA4) || Word(base, g_boss_brain) != 0x4191C8 || Word(base, g_boss_brain + 0x10) != actor) return;
    const auto stage = Word(base, g_boss_brain + 0x9C), limits = Word(base, g_boss_brain + 0xA0), list = Word(base, uint64_t(limits) + 0xC);
    float limit = 0;
    if (!limits || stage >= (Word(base, limits + 8) & 0xFFFF) || !Span(base, list + uint64_t(4) * stage, 4)) return;
    std::memcpy(&limit, base + list + 4 * stage, 4);
    if (health > limit) return;
    uint32_t event[]{0x41E948, 0x13E, 0, 0, 0};
    std::memcpy(event + 2, &health, 4);
    X86Context call = ctx; call.esp -= 64;
    std::memcpy(base + call.esp, event, sizeof(event));
    call.ecx = g_boss_brain; g_boss_health_from_host = true;
    kernel::CallGuest(call, 0x2E1A9, {call.esp});
    g_boss_health_from_host = false;
    static unsigned told = 0;
    if (told++ < 32) LOGI("lan: the boss goes to stage %u with the host's health %.0f", stage + 1, health);
}
void EnemyTick(const X86Context& ctx, uint8_t* base, bool host, Clock::time_point now) {
    if (now - story.enemy_scan >= std::chrono::milliseconds(150)) {
        story.enemy_scan = now;
        static Clock::time_point full{};
        const bool all = now - full >= std::chrono::seconds(2);
        if (all) full = now;
        // one standing still for its leader is walked off by the other phone's own AI meanwhile: twice a second
        static Clock::time_point half{};
        const bool still = all || now - half >= std::chrono::milliseconds(500);
        if (still) half = now;
        std::vector<std::array<uint32_t, 7>> moved;
        for (auto it = g_pair.begin(); it != g_pair.end();)
            it = PairAlive(base, it->second.mine, it->second.hash) ? std::next(it) : g_pair.erase(it);
        EachActor(base, [&](uint32_t actor) {
            if (moved.size() >= (still ? 48u : 12u) || (!Enemy(base, actor) && !Rooted(base, actor))) return;
            const bool dasher = Dasher(base, actor);
            float mine, theirs; PlayerGaps(base, actor, mine, theirs);
            const bool leads = dasher ? host : mine <= theirs;
            if (!leads && !all) return;  // the others only every 2 s, for the pairs
            const auto hash = NameHash(base, actor);
            if (!hash) return;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) return;
            if (dasher && (p[1] < -390 || !leads)) return;  // between the two halves of a dash
            float health = 0;
            if (const auto at = HealthAt(base, actor)) std::memcpy(&health, base + at, 4);
            static std::map<uint32_t, float> health_sent;
            const bool hurt = dasher && health_sent[actor] != health;
            if (hurt) health_sent[actor] = health;
            auto it = story.enemy_sent.find(hash ^ actor);
            if (!still && !hurt && it != story.enemy_sent.end()) {
                const float x = p[0] - it->second[0], y = p[1] - it->second[1], z = p[2] - it->second[2];
                if (x * x + y * y + z * z < 0.3f * 0.3f) return;
            }
            story.enemy_sent[hash ^ actor] = {p[0], p[1], p[2]};
            std::array<uint32_t, 7> e{hash, 0, 0, 0, 0, actor | (leads ? 1u : 0u) | (dasher ? 0u : 2u), PairOf(actor)}; std::memcpy(e.data() + 1, p, 12); std::memcpy(&e[4], &health, 4);
            moved.push_back(e);
            static unsigned noted = 0;
            if (noted++ < 40) { char n[32] = "?", t[32] = "?"; CopyName(base, Word(base, actor + 0x54), n); CopyName(base, Word(base, actor + 0x50), t);
                LOGI("lan: enemy position sync: %s (%s) at (%.1f %.1f %.1f)", n, t, p[0], p[1], p[2]); }
        });
        if (story.enemy_sent.size() > 512) story.enemy_sent.clear();
        for (size_t i = 0; i < moved.size(); i += 3) {
            EnemyPacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = 0x10009;
            const auto n = std::min<size_t>(3, moved.size() - i); packet[6] = uint32_t(n);
            for (size_t k = 0; k < n; ++k) std::memcpy(packet.data() + 7 + 7 * k, moved[i + k].data(), 28);
            DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet));
        }
    }
    unsigned budget = 24;
    while (budget-- && !story.enemy_apply.empty()) {
        const auto e = story.enemy_apply.front(); story.enemy_apply.pop_front();
        float at[3]; std::memcpy(at, e.data() + 1, 12);
        if (!e[0]) continue;
        uint32_t best = 0; float nearest = 1e9f;
        const uint32_t theirs_id = e[5] & ~3u;
        const auto known = g_pair.find(theirs_id);
        uint32_t pair = known != g_pair.end() && known->second.hash == e[0] && PairAlive(base, known->second.mine, e[0]) ? known->second.mine : 0;
        if (e[6] && e[6] != pair && (!host || !pair) && PairAlive(base, e[6], e[0]) && (!host || !PairOf(e[6]))) {
            if (const auto old = PairOf(e[6])) g_pair.erase(old);
            g_pair[theirs_id] = {pair = e[6], e[0]}; g_pair_heard.erase(theirs_id);
        }
        EachActor(base, [&](uint32_t actor) {
            if (pair ? actor != pair : (!Enemy(base, actor) && !Rooted(base, actor)) || NameHash(base, actor) != e[0] || PairOf(actor)) return;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            const float x = p[0] - at[0], y = p[1] - at[1], z = p[2] - at[2], d = std::sqrt(x * x + y * y + z * z);
            if (d < nearest) { nearest = d; best = actor; }
        });
        if (!best) continue;
        if (!pair && host) {
            // a new one: its pair spawns at the same place, maybe a little later; after 3 s take the nearest left
            if (g_pair_heard.size() > 256) g_pair_heard.clear();
            const auto since = g_pair_heard.emplace(theirs_id, now).first->second;
            if (nearest > 6.0f && now - since < std::chrono::seconds(3)) continue;
            g_pair[theirs_id] = {pair = best, e[0]}; g_pair_heard.erase(theirs_id);
            static unsigned paired = 0;
            if (paired++ < 64) { char n[32] = "?"; CopyName(base, Word(base, best + 0x54), n);
                LOGI("lan: enemy %s paired with the other phone's, %.1f units apart", n, nearest); }
        }
        if (!(e[5] & 1)) continue;  // sent for the pair only: the other phone does not lead it
        const bool dasher = !host && (Dasher(base, best) || (e[4] && !(e[5] & 2)));
        float health; std::memcpy(&health, &e[4], 4);
        // the enemies and the friends who fight each other lose health on each phone by its own dice: the leader's
        // count holds. Players' hits reach both phones on their own
        if (!dasher && (e[5] & 2) && std::isfinite(health) && health > 0) {
            const auto shot = g_shot.find(best);
            const auto at_health = HealthAt(base, best);
            float has = 0; if (at_health) std::memcpy(&has, base + at_health, 4);
            if (has > 0 && (has < 5000) == (health < 5000) && std::fabs(has - health) > 0.5f &&  // 10000 more: invulnerable
                (shot == g_shot.end() || now - shot->second > std::chrono::milliseconds(1500))) {
                std::memcpy(base + at_health, &health, 4);
                static unsigned told = 0;
                if (told++ < 64) { char n[32] = "?"; CopyName(base, Word(base, best + 0x54), n);
                    LOGI("lan: health of %s here %.0f -> %.0f, as on the phone that leads it", n, has, health); }
            }
        }
        if (dasher && std::isfinite(health) && health > 0) {
            const auto at_health = HealthAt(base, best);
            float has = 0; if (at_health) std::memcpy(&has, base + at_health, 4);
            if (has > 0 && std::fabs(has - health) > 0.5f) {
                std::memcpy(base + at_health, &health, 4);
                static unsigned told = 0;
                if (told++ < 64) LOGI("lan: the boss's health here %.0f -> %.0f, as on the host", has, health);
            }
        }
        if (!host && std::isfinite(health) && health > 0 && LastBoss(base, best)) LastBossStage(ctx, base, best, health);
        if (nearest < 1.5f) continue;
        if (!dasher && host) {
            // the players as near as each other to it: both phones led it and swapped its two places without end
            float mine, theirs; PlayerGaps(base, best, mine, theirs);
            if (mine <= theirs + 1.0f && theirs <= mine + 1.0f) continue;
        }
        // this phone's player is the nearer one (by 1 unit, so the two never both give way): it leads this enemy
        float mine, theirs; PlayerGaps(base, best, mine, theirs);
        if (!dasher && mine + 1.0f < theirs) {
            // both lead it, each its own copy: the copy nearer to its phone's player stands, the host's when even
            if (nearest < 6.0f) continue;
            uint32_t partner = 0;
            for (uint32_t i = 0; i < 2; ++i) if (const auto p = Player(base, i); p && !LocalPlayer(base, p)) partner = p;
            if (!Span(base, partner, 0x4C)) continue;
            float q[3]; std::memcpy(q, base + partner + 0x40, 12);
            const float x = q[0] - at[0], y = q[1] - at[1], z = q[2] - at[2], sender = std::sqrt(x * x + y * y + z * z);
            if (host ? sender + 1.0f >= mine : sender > mine + 1.0f) continue;
        }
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
// A level is split into render worlds (ids from 1000 up) joined by portals, and an actor is only drawn from the
// world it is in. The game moves an actor to the next world when it walks through a portal; the other player's copy
// is put in place by the network and never does, so in level 2 it stayed in the first world and was invisible.
// Each phone sends the world its own player is in, and the other moves the copy there with the game's function.
// What the other player's copy holds (its gun) is an actor of its own, in a render world of its own: the copy is
// placed by the network and never walks its gun through a portal, so in a level with more than one world the gun
// stayed behind and was not drawn. A weapon has its owner at +58 of its component 418390;
// the first gun also has it at +40 of 4432DC, one picked up later does not.
void HeldWorldTick(const X86Context& ctx, uint8_t* base, uint32_t copy, Clock::time_point now) {
    static Clock::time_point last{};
    if (now - last < std::chrono::milliseconds(200)) return;
    last = now;
    const auto world = Word(base, copy + 0x68);
    if (!world || world == ~0u) return;
    std::vector<uint32_t> behind;
    EachActor(base, [&](uint32_t actor) {
        if (actor == copy || behind.size() >= 8 || !Span(base, actor, 0x9C) || base[actor + 0x5E]) return;
        const auto in = Word(base, actor + 0x68);
        if (!in || in == ~0u || in == world) return;
        const auto attach = Component(base, actor, 0x4432DC, 0x44), weapon = Component(base, actor, 0x418390, 0x5C);
        if ((weapon && Word(base, weapon + 0x58) == copy) || (attach && Word(base, attach + 0x40) == copy)) behind.push_back(actor);
    });
    for (const auto actor : behind) {
        char type[32] = "?"; CopyName(base, Word(base, actor + 0x50), type);
        const auto was = Word(base, actor + 0x68);
        X86Context call = ctx; call.esp -= 256; call.ecx = actor;
        kernel::CallGuest(call, 0x2165B3, {world, 0});
        static unsigned noted = 0;
        if (noted++ < 64) LOGI("lan: the other player's %s moved to the render world %X of its copy (was %X)", type, world, was);
    }
}
// Things lying around (a level's pickups, a dropped weapon, a blood orb) belong to the phone that made them; the other
// phone gets a copy, which always came up in the level's first render world: in a level with more than one, such as
// M03_Cemetery, it was there to take but not drawn. The owner sends the world of each of its things by its network
// handle (0x1000E: [6] count, then handle, world), and the other phone moves its copy there.
// Level scripts wait for a player to carry a weapon (GetInventoryItemByName, message 18E, answer at +C): M09_A goes on
// only when both have the scepter. A phone knows its own player's inventory only, so the other player never had it and
// the level stood still. Each phone tells what its player carries (0x1000F: [6] a bit per name below).
constexpr const char* kCarried[]{"Scepter", "Revolver", "Shotgun", "Rifle"};
uint32_t g_carried_there = 0;
bool g_carried_asking = false;
bool CarriedChapter(const uint8_t* base) {
    const auto level = Word(base, Word(base, 0x4AC9A0));
    return Name(base, level, "M09_TortureMaze") || Name(base, level, "M12_CitadelUnderAttack");
}
uint32_t Carries(const X86Context& ctx, uint8_t* base, uint32_t player, const char* name) {
    X86Context call = ctx; call.esp -= 128;
    const uint32_t at = call.esp, text = at + 32;
    if (!Span(base, at - 512, 640)) return 0;
    const uint32_t event[]{0x41E948, 0x18E, text, 0};
    std::memcpy(base + at, event, sizeof(event)); std::memcpy(base + text, name, std::strlen(name) + 1);
    call.ecx = player; g_carried_asking = true;
    kernel::CallGuest(call, 0x216560, {at});
    g_carried_asking = false;
    return Word(base, at + 12);
}
void CarriedTick(const X86Context& ctx, uint8_t* base, uint32_t mine, Clock::time_point now) {
    static Clock::time_point last{}, sent{}; static uint32_t told = 0; static unsigned sends = 0;
    if (now - last < std::chrono::milliseconds(500) || !CarriedChapter(base)) return;
    last = now;
    uint32_t mask = 0;
    for (unsigned i = 0; i < std::size(kCarried); ++i) if (Carries(ctx, base, mine, kCarried[i])) mask |= 1u << i;
    if (mask != told) { told = mask; sends = 0; }
    if (sends >= 3 && now - sent < std::chrono::seconds(5)) return;  // one-way: three times, then once in a while
    EnemyPacket packet{};
    packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
    packet[5] = 0x1000F; packet[6] = mask;
    if (DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet))) { sent = now; ++sends; }
}
// a script asked for a weapon of the other player's copy here and found none: the copy itself stands for it (they
// only check that there is one)
void CarriedAnswer(uint8_t* base, uint32_t asked, uint32_t message) {
    if (g_carried_asking || !g_carried_there || !Span(base, message, 16) || Word(base, message + 12) || LocalPlayer(base, asked) ||
        !CarriedChapter(base)) return;
    const auto text = Word(base, message + 8);
    if (!Span(base, text, 16)) return;
    for (unsigned i = 0; i < std::size(kCarried); ++i)
        if (g_carried_there >> i & 1 && !std::strncmp(reinterpret_cast<const char*>(base) + text, kCarried[i], 16)) {
            std::memcpy(base + message + 12, &asked, 4);
            static unsigned noted = 0;
            if (noted++ < 16) LOGI("lan: the level asks for the other player's %s: carried there", kCarried[i]);
        }
}
struct ItemWorld { uint32_t world = 0; unsigned sends = 0; Clock::time_point at{}; };
std::map<uint32_t, ItemWorld> g_item_sent;
std::map<uint32_t, uint32_t> g_item_want;
bool Lying(const uint8_t* base, uint32_t actor) {
    char type[32];
    if (!Span(base, actor, 0x9C) || base[actor + 0x5E] || !CopyName(base, Word(base, actor + 0x50), type)) return false;
    const auto length = std::strlen(type);
    return !std::strncmp(type, "Dropped", 7) || (length > 6 && !std::strcmp(type + length - 6, "Pickup"));
}
void ItemWorldTick(const X86Context& ctx, uint8_t* base, uint32_t mine, Clock::time_point now) {
    static Clock::time_point last{};
    if (now - last < std::chrono::milliseconds(250)) return;
    last = now;
    const auto own = Component(base, mine, 0x4432DC, 0x24);
    const auto me = own ? Word(base, uint64_t(Word(base, own + 0x1C)) + 0xC) : 0;
    if (!me) return;
    EnemyPacket packet{};
    packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp)); packet[5] = 0x1000E;
    std::vector<std::array<uint32_t, 3>> move;
    std::vector<std::pair<uint32_t, uint32_t>> alone;
    EachActor(base, [&](uint32_t actor) {
        if (!Lying(base, actor)) return;
        const auto net = Component(base, actor, 0x4432DC, 0x24), object = net ? Word(base, net + 0x1C) : 0;
        if (net && !object) {
            // now and then a weapon dropped here gets no network object: the other phone, told of the kill, made none of
            // its own and never saw this one (M09_B, the client's first). Its part is asked to make it again
            char type[32];
            if (alone.size() < 8 && CopyName(base, Word(base, actor + 0x50), type) && !std::strncmp(type, "Dropped", 7)) alone.push_back({actor, net});
            return;
        }
        if (!object || !Span(base, object, 0x30)) return;
        const auto handle = Word(base, object + 0x2C), world = Word(base, actor + 0x68);
        if (!handle || !world || world == ~0u) return;
        if (Word(base, object + 0xC) != me) {
            const auto want = g_item_want.find(handle);
            if (want != g_item_want.end() && want->second != world && move.size() < 32) move.push_back({actor, want->second, world});
            return;
        }
        if (packet[6] >= 10) return;
        auto& sent = g_item_sent[handle];
        if (sent.world != world) sent = {world, 0, {}};
        // the message is one-way: three times, then once in a while
        if (now - sent.at < (sent.sends < 3 ? std::chrono::milliseconds(700) : std::chrono::milliseconds(15000))) return;
        sent.at = now; ++sent.sends;
        packet[7 + packet[6] * 2] = handle; packet[8 + packet[6] * 2] = world; ++packet[6];
    });
    if (packet[6]) DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet));
    for (const auto& [actor, net] : alone) {
        X86Context call = ctx; call.esp -= 512; call.ecx = net;
        kernel::CallGuest(call, 0x249DE1, {});
        // one at rest says no more where it is, and its copy came up at the level's origin: placed where it lies (1E)
        float at[3]; std::memcpy(at, base + actor + 0x40, 12);
        uint32_t event[6]{0x41E948, 0x1E, 0, 0, 0, 1}; at[1] += 0.1f; std::memcpy(event + 2, at, 12);
        call = ctx; call.esp -= 512;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor;
        if (Position(event + 2)) kernel::CallGuest(call, 0x216560, {call.esp});
        static unsigned told = 0;
        if (told++ < 64) LOGI("lan: a dropped weapon %08X had no network object: asked again, %08X", actor, Word(base, net + 0x1C));
    }
    for (const auto& [actor, want, was] : move) {
        X86Context call = ctx; call.esp -= 256;
        const auto worlds = kernel::CallGuest(call, 0x12542, {});
        call = ctx; call.esp -= 256; call.ecx = worlds;
        if (!worlds || !kernel::CallGuest(call, 0x1D6847, {want})) continue;  // not loaded here
        call = ctx; call.esp -= 256; call.ecx = actor;
        kernel::CallGuest(call, 0x2165B3, {want, 0});
        char type[32] = "?"; CopyName(base, Word(base, actor + 0x50), type);
        static unsigned noted = 0;
        if (noted++ < 64) LOGI("lan: %s of the other phone moved to its render world %X (was %X)", type, want, was);
    }
}
void WorldTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    uint32_t mine = 0, copy = 0, ordinal = 0;
    for (uint32_t i = 0; i < 2; ++i) {
        const auto p = Player(base, i);
        if (p && LocalPlayer(base, p)) { mine = p; ordinal = i; } else copy = p;
    }
    if (!mine || !copy || mine == copy || base[mine + 0x5E] || base[copy + 0x5E]) return;
    const auto world = Word(base, mine + 0x68);
    if (world && world != ~0u) {
        if (world != story.world_sent || mine != story.world_actor) {
            story.world_sent = world; story.world_actor = mine; story.world_sends = 3; story.world_at = {};
        }
        // three quick copies of a change (the message is one-way), then one every 5 s
        if (now - story.world_at >= (story.world_sends ? std::chrono::milliseconds(300) : std::chrono::milliseconds(5000))) {
            EnemyPacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = 0x1000C; packet[6] = world; packet[7] = ordinal;
            if (DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet)) && story.world_sends) --story.world_sends;
            story.world_at = now;
        }
    }
    HeldWorldTick(ctx, base, copy, now);
    ItemWorldTick(ctx, base, mine, now);
    CarriedTick(ctx, base, mine, now);
    const auto want = story.world_want, has = Word(base, copy + 0x68);
    if (!want || want == has || has == ~0u) { story.world_off = {}; return; }
    // the copy may walk through the portal itself a moment before the owner's message: give it 300 ms
    if (story.world_off == Clock::time_point{}) { story.world_off = now; return; }
    if (now - story.world_off < std::chrono::milliseconds(300)) return;
    story.world_off = {};
    X86Context call = ctx; call.esp -= 256;
    const auto worlds = kernel::CallGuest(call, 0x12542, {});
    call = ctx; call.esp -= 256; call.ecx = worlds;
    if (!worlds || !kernel::CallGuest(call, 0x1D6847, {want})) return;  // not loaded here
    call = ctx; call.esp -= 256; call.ecx = copy;
    kernel::CallGuest(call, 0x2165B3, {want, 0});
    static unsigned noted = 0;
    if (noted++ < 64) LOGI("lan: the other player's copy moved to its render world %X (was %X)", want, Word(base, copy + 0x68) == want ? has : 0);
}
// item 2 of the sync list: a shot hurts the enemy on both phones. The shooter's phone computes the hit (the other
// phone's copy of a player never traces its shots, so its hit list is empty there) and sends the native damage
// message; the other applies it as coming from its copy of that player, which also wakes the enemy and makes it
// take that player as its target, as the shot does where it was fired.
void DamageTick(const X86Context& ctx, uint8_t* base) {
    unsigned budget = 16;
    while (budget-- && !story.damage_apply.empty()) {
        const auto packet = story.damage_apply.front(); story.damage_apply.pop_front();
        if (packet[6] == 0x100D0) {
            if (story.drop_apply.size() < 16) story.drop_apply.emplace_back(packet, Clock::now());
            continue;
        }
        if (packet[6] == 0x1001E) {
            // where the other player's shots left a prop: put it there with the native teleport (0x1E)
            const auto found = story.prop_by_seq.find(packet[7]);
            const auto prop = found == story.prop_by_seq.end() ? 0 : found->second;
            if (!prop || !Breakable(base, prop)) { DarkwatchOnlineEventRecord("campaign-prop-missing", packet[7], prop, 0); continue; }
            uint32_t event[6]{0x41E948, 0x1E, packet[8], packet[9], packet[10], 0};
            X86Context call = ctx; call.esp -= 128;
            std::memcpy(base + call.esp, event, sizeof(event));
            call.ecx = prop; story.replay = true;
            kernel::CallGuest(call, 0x216560, {call.esp});
            story.replay = false;
            static unsigned placed = 0;
            if (placed++ < 64) { char t[32] = "?"; CopyName(base, Word(base, prop + 0x54), t); float at[3]; std::memcpy(at, &packet[8], 12);
                LOGI("lan: prop %s placed where the other player's shots left it (%.1f %.1f %.1f)", t, at[0], at[1], at[2]); }
            continue;
        }
        const auto attacker = Player(base, packet[21]);
        float hit[3]; std::memcpy(hit, packet.data() + 9 + 6, 12);  // message words 10..12: where it hit
        uint32_t best = 0; float nearest = 1e9f;
        EachActor(base, [&](uint32_t actor) {
            if (!Damageable(base, actor) || NameHash(base, actor) != packet[7]) return;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            const float x = p[0] - hit[0], y = p[1] - hit[1], z = p[2] - hit[2], d = x * x + y * y + z * z;
            if (d < nearest) { nearest = d; best = actor; }
        });
        // an enemy moves and may be a few units from where the shot met it there; a prop stays where it was put
        const float reach = best && Breakable(base, best) ? 2.0f : 15.0f;
        if (!best || !attacker || nearest > reach * reach) {
            DarkwatchOnlineEventRecord("campaign-damage-missing", packet[5], best, attacker);
            continue;
        }
        uint32_t event[18]{0x41E948, 0xB2, attacker, packet[8], 0, 0};
        std::memcpy(event + 6, packet.data() + 9, 12 * 4);
        X86Context call = ctx; call.esp -= 128;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = best; story.replay = true; g_shot[best] = Clock::now();
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false;
        if (Breakable(base, best)) {
            if (story.prop_by_seq.size() > 256) story.prop_by_seq.erase(story.prop_by_seq.begin());
            story.prop_by_seq[packet[5]] = best;
        }
        static unsigned noted = 0;
        if (noted++ < 64) { char n[32] = "?"; CopyName(base, Word(base, best + 0x54), n); float dmg; std::memcpy(&dmg, &packet[8], 4);
            LOGI("lan: the other player hit %s for %.1f, applied here", n, dmg); }
    }
    const auto now = Clock::now();
    if (now - story.drop_scan >= std::chrono::milliseconds(300)) {
        story.drop_scan = now;
        EachActor(base, [&](uint32_t actor) {
            if (!DroppedWeapon(base, actor)) return;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            auto found = story.drops.find(actor);
            if (found == story.drops.end()) {
                if (story.drops.size() > 64) story.drops.erase(story.drops.begin());
                // it is ours to report when it fell from the player of this phone (the nearer of the two)
                Story::DropWatch w{}; std::memcpy(w.start, p, 12); std::memcpy(w.at, p, 12); w.seen = w.still = now;
                float best = 1e9f; uint32_t owner = 0;
                for (uint32_t i = 0; i < 2; ++i) {
                    const auto player = Player(base, i);
                    if (!Span(base, player, 0x50)) continue;
                    float q[3]; std::memcpy(q, base + player + 0x40, 12);
                    const float x = q[0] - p[0], y = q[1] - p[1], z = q[2] - p[2], d = x * x + y * y + z * z;
                    if (d < best) { best = d; owner = player; }
                }
                w.mine = owner && LocalPlayer(base, owner) && best < 6.0f * 6.0f;
                story.drops[actor] = w;
                return;
            }
            auto& w = found->second;
            if (!w.mine || w.done) return;
            const float dx = p[0] - w.at[0], dy = p[1] - w.at[1], dz = p[2] - w.at[2];
            if (dx * dx + dy * dy + dz * dz > 0.02f * 0.02f) { std::memcpy(w.at, p, 12); w.still = now; return; }
            if (now - w.still < std::chrono::milliseconds(1000) && now - w.seen < std::chrono::seconds(10)) return;
            w.done = true;
            if (story.damage_out.size() >= 64) return;
            DamagePacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = ++story.damage_seq; packet[6] = 0x100D0; packet[7] = DroppedWeapon(base, actor);
            std::memcpy(packet.data() + 8, w.start, 12); std::memcpy(packet.data() + 11, p, 12);
            story.damage_out.push_back(packet);
            static unsigned noted = 0;
            if (noted++ < 32) LOGI("lan: dropped weapon came to rest at (%.1f %.1f %.1f), sent to the other player", p[0], p[1], p[2]);
        });
    }
    // the other player's dropped weapon: its copy here may appear a little later, so keep trying for 8 s
    for (auto it = story.drop_apply.begin(); it != story.drop_apply.end();) {
        const auto& packet = it->first;
        uint32_t best = 0; float nearest = 5.0f * 5.0f;
        EachActor(base, [&](uint32_t actor) {
            if (DroppedWeapon(base, actor) != packet[7]) return;
            const auto known = story.drops.find(actor);
            if (known != story.drops.end() && (known->second.mine || known->second.done)) return;
            float p[3]; std::memcpy(p, base + actor + 0x40, 12);
            float start[3]; std::memcpy(start, packet.data() + 8, 12);
            const float x = p[0] - start[0], y = p[1] - start[1], z = p[2] - start[2], d = x * x + y * y + z * z;
            if (d < nearest) { nearest = d; best = actor; }
        });
        if (!best) {
            if (now - it->second > std::chrono::seconds(8)) {
                DarkwatchOnlineEventRecord("campaign-drop-missing", packet[5], packet[7], 0);
                it = story.drop_apply.erase(it);
            } else ++it;
            continue;
        }
        uint32_t event[6]{0x41E948, 0x1E, packet[11], packet[12], packet[13], 0};
        X86Context call = ctx; call.esp -= 128;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = best; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false;
        story.drops[best].done = true;
        static unsigned placed = 0;
        if (placed++ < 32) { float at[3]; std::memcpy(at, &packet[11], 12);
            LOGI("lan: the other player's dropped weapon placed where it lies there (%.1f %.1f %.1f)", at[0], at[1], at[2]); }
        it = story.drop_apply.erase(it);
    }
    for (auto it = story.prop_watch.begin(); it != story.prop_watch.end();) {
        // a barrel can roll for a while: wait until it has not moved for a second (at most 12 s after the shot)
        const bool alive = Breakable(base, it->actor);
        if (alive && now < it->due) {
            float p[3]; std::memcpy(p, base + it->actor + 0x40, 12);
            const float dx = p[0] - it->at[0], dy = p[1] - it->at[1], dz = p[2] - it->at[2];
            if (dx * dx + dy * dy + dz * dz > 0.02f * 0.02f) { std::memcpy(it->at, p, 12); it->still = now; }
            if (now - it->still < std::chrono::milliseconds(1000)) { ++it; continue; }
        }
        if (alive && story.damage_out.size() < 64) {
            DamagePacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = ++story.damage_seq; packet[6] = 0x1001E; packet[7] = it->seq;
            std::memcpy(packet.data() + 8, base + it->actor + 0x40, 12);
            story.damage_out.push_back(packet);
        }
        it = story.prop_watch.erase(it);
    }
    budget = 8;
    while (budget-- && !story.damage_out.empty() &&
           DarkwatchOnlineSendStory(ctx, base, story.damage_out.front().data(), sizeof(DamagePacket)))
        story.damage_out.pop_front();
}
std::map<uint32_t, unsigned> g_mark_tries;  // by the death's number
void KillTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    DamageTick(ctx, base);
    for (size_t i = 0; i < g_kill_check.size();) {
        auto& c = g_kill_check[i];
        if (now < c.next) { ++i; continue; }
        if (!c.left || !PairAlive(base, c.actor, c.hash)) { g_kill_check.erase(g_kill_check.begin() + i); continue; }
        --c.left; c.next = now + std::chrono::milliseconds(500);
        const auto actor = c.actor; ++i;
        g_dropped_there[actor] = now; g_dead_counted[actor] = now;
        const uint32_t event[]{0x41E948, 0x138, 0, 0, 0, 0};
        X86Context call = ctx; call.esp -= 64;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false;
        static unsigned noted = 0;
        if (noted++ < 1000) { char n[32] = "?"; CopyName(base, Word(base, actor + 0x54), n); LOGI("lan: enemy %s outlived its death on the other phone, killed again", n); }
    }
    // deaths still waiting for their enemy to exist here: once a second, until it spawns or two minutes pass
    for (auto it = story.kill_wait.begin(); it != story.kill_wait.end();) {
        if (now - it->since > std::chrono::seconds(120)) {
            DarkwatchOnlineEventRecord("campaign-kill-missing", it->packet[5], 0, 0);
            it = story.kill_wait.erase(it); continue;
        }
        if (now - it->tried >= std::chrono::seconds(1) && story.kill_apply.size() < 64) {
            it->tried = now; story.kill_apply.push_back(it->packet);
        }
        ++it;
    }
    unsigned budget = unsigned(story.kill_apply.size());
    while (budget-- && !story.kill_apply.empty()) {
        const auto packet = story.kill_apply.front(); story.kill_apply.pop_front();
        char type[32], name[32]; float at[3];
        std::memcpy(at, packet.data() + 8, 12);
        std::memcpy(type, packet.data() + 11, 32); std::memcpy(name, packet.data() + 19, 32); type[31] = name[31] = 0;
        uint32_t dead_here = 0;
        const auto actor = NearestNamed(base, type, name, at, packet[7], &dead_here);
        if (!actor && dead_here) {
            g_dead_counted[dead_here] = now;
            // it already died here too, from something else (the DetPak blast the other phone's kill set off here
            // takes Regulator_Detpack with it): both phones agree, nothing to wait for
            story.kill_wait.erase(std::remove_if(story.kill_wait.begin(), story.kill_wait.end(),
                                                 [&](const Story::KillWait& w) { return w.packet[5] == packet[5]; }), story.kill_wait.end());
            static unsigned already = 0;
            if (already++ < 1000) LOGI("lan: enemy %s (%s) killed by the other player, already dead here", name, type);
            DarkwatchOnlineEventRecord("campaign-kill-already", packet[5], 0, 0);
            continue;
        }
        if (!actor) {
            const bool known = std::any_of(story.kill_wait.begin(), story.kill_wait.end(),
                                           [&](const Story::KillWait& w) { return w.packet[5] == packet[5]; });
            if (!known && story.kill_wait.size() < 64) {
                story.kill_wait.push_back({packet, now, now});
                static unsigned waiting = 0;
                if (waiting++ < 1000) LOGI("lan: enemy %s (%s) died on the other phone, not here yet: waiting for it", name, type);
            } else if (story.kill_wait.size() < 64) {
                for (auto& w : story.kill_wait) if (w.packet[5] == packet[5]) w.tried = now;
            }
            continue;
        }
        // A Mark of Evil ends by its script (Scripts/MarkOfEvil_ACS: the life bar goes, the next Mark or the level's own
        // script comes on), which a plain "Kill" skips: it gets more damage than its helper has left, less than its own
        // 10000, and the "Kill" only if it still stands five seconds later (one this phone's script has not woken yet)
        if (!std::strcmp(type, "MarkOfEvil")) {
            auto& tries = g_mark_tries[packet[5]];
            const auto player = Player(base, 0);
            if (!tries++ && player) {
                uint32_t event[18]{0x41E948, 0xB2, player, 0x459C4000, 0, 0};  // 5000
                std::memcpy(event + 6, base + actor + 0x40, 12); std::memcpy(event + 12, base + actor + 0x40, 12);
                X86Context call = ctx; call.esp -= 256;
                std::memcpy(base + call.esp, event, sizeof(event));
                call.ecx = actor; story.replay = true;
                kernel::CallGuest(call, 0x216560, {call.esp});
                story.replay = false;
                LOGI("lan: %s (%s) destroyed by the other player: its script ends it here", name, type);
            }
            if (tries <= 6) {
                auto known = std::find_if(story.kill_wait.begin(), story.kill_wait.end(),
                                          [&](const Story::KillWait& w) { return w.packet[5] == packet[5]; });
                if (known != story.kill_wait.end()) known->tried = now;
                else if (story.kill_wait.size() < 64) story.kill_wait.push_back({packet, now, now});
                continue;
            }
        }
        // the native "Kill" message (0x138) the scripts use; its own death then runs here as it did there
        g_dropped_there[actor] = now; g_dead_counted[actor] = now;
        if (Enemy(base, actor)) g_kill_check.push_back({actor, NameHash(base, actor), now + std::chrono::milliseconds(600), 240});
        // A horse its rider left for the train (M19) does not die, it goes away (78225 sends it 0x11D and 0x139): "Kill"
        // does nothing to it, and it stayed beside the ladder in the second player's way
        const bool horse = !std::strcmp(type, "Horse");
        for (const uint32_t message : {horse ? 0x11Du : 0x138u, horse ? 0x139u : 0u}) {
            if (!message) break;
            const uint32_t event[]{0x41E948, message, 0, 0, 0, 0};
            X86Context call = ctx; call.esp -= 64;
            std::memcpy(base + call.esp, event, sizeof(event));
            call.ecx = actor; story.replay = true;
            kernel::CallGuest(call, 0x216560, {call.esp});
        }
        story.replay = false;
        static unsigned noted = 0;
        if (noted++ < 1000) LOGI("lan: enemy %s (%s) killed by the other player, killed here too", name, type);
        story.kill_wait.erase(std::remove_if(story.kill_wait.begin(), story.kill_wait.end(),
                                             [&](const Story::KillWait& w) { return w.packet[5] == packet[5]; }), story.kill_wait.end());
        DarkwatchOnlineEventRecord("campaign-kill-applied", packet[5], actor, Word(base, actor + 0x90));
    }
    unsigned sends = 8;
    for (auto it = story.kill_out.begin(); it != story.kill_out.end() && sends;) {
        if (now < it->next) { ++it; continue; }
        if (!DarkwatchOnlineSendStory(ctx, base, it->packet.data(), sizeof(KillPacket))) break;
        --sends; it->next = now + std::chrono::milliseconds(150);
        if (--it->left) ++it; else it = story.kill_out.erase(it);
    }
}
// A generator (enemy maker) switched on or off by a level script (MobGeneratorSetActive, message 0xA). Most scripts run
// on both phones, some on one only (the ones asking for the host's player, the repeating triggers). Each change is
// numbered: the phone that gets to a step first does it for both, and the other's own script finds it done.
struct ScriptSwitch {
    uint32_t mine = 0, theirs = 0; bool mine_on = false, theirs_on = false; Clock::time_point heard;
    uint64_t past_on = 0, past = 0; // what the other phone's step n (1 to 63) was
    bool Was(uint32_t n, bool on) const { return n >= 64 || !(past >> n & 1) || (past_on >> n & 1) == on; }
};
std::map<std::string, ScriptSwitch> g_switches;
// what a player or a script works by hand: doors, and the levers, detonators and gates of the later levels
bool Worked(const char* type, const char* name) {
    if (std::strstr(name, "Door") || !std::strcmp(type, "Switch")) return true;  // Switch: M12_D's two buttons
    for (const char* prop : {"Door", "Plunger", "Lever", "Gates", "Iron_gate", "InteractProp"}) if (std::strstr(type, prop)) return true;
    return false;
}
// a player's own press (value + 4) counts apart for each player: with one count for both, the first press of one
// player on a door the other had used was taken for the echo of that and dropped
std::string DoorKey(const char* type, const char* name, uint32_t event, uint32_t value) {
    std::string key = std::string(type) + '|' + name + '|' + std::to_string(event);
    if (event == 0x117 || value >= 4) key += '|' + std::to_string(value);
    return key;
}
// The scourge totems (Scripts/Totem_ACS): A opens a box with a good and an evil choice, for whoever pressed it. Only that
// phone took the totem away and gave its rune piece. The choice goes to the other phone, whose own totem is then used
// too, with the box answered at once instead of shown.
constexpr uint32_t kTotemChoice = 0x10010;
struct TotemUse { std::string name; uint32_t choice = 0; unsigned tries = 0; Clock::time_point at{}; };
std::string g_totem_here;           // the totem whose box this phone's player has open
std::deque<TotemUse> g_totem_there; // chosen by the other player, still to be done here
bool g_totem_answer = false;        // the front one was used here: the next totem box is answered with its choice
bool g_totem_box = false;           // that box is being made and answered right now
void TotemReset() { g_totem_box = false; g_totem_here.clear(); g_totem_there.clear(); g_totem_answer = false; }
void TotemTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    if (g_totem_there.empty()) return;
    auto& use = g_totem_there.front();
    if (now - use.at < std::chrono::seconds(3)) return;
    uint32_t actor = 0, space = 0;
    if (!g_totem_here.empty()) {  // this phone's own box is open: after it
        if (FindActor(base, "ScourgeTotem", g_totem_here.c_str(), actor, space) && actor) return;
        g_totem_here.clear();
    }
    // used by this phone's own player: with the other's network copy (no HUD, no powers) the script never got to the box
    const uint32_t mine = DarkwatchOnlineLocalPlayer(base);
    // gone: both players chose at the same time, each one's own choice stands. Never answered: given up after a minute
    if (!FindActor(base, "ScourgeTotem", use.name.c_str(), actor, space) || !actor || use.tries >= 20) {
        LOGI("lan: totem %s: the other player's choice was not done here (%s)", use.name.c_str(), actor ? "no answer" : "gone already");
        g_totem_there.pop_front(); g_totem_answer = false;
        return;
    }
    if (!mine || (Word(base, mine + 0x90) & 2)) return;
    ++use.tries; use.at = now; g_totem_answer = true;
    const uint32_t event[]{0x41E948, 0x116, mine, 0, 0, 0};
    X86Context call = ctx; call.esp -= 64;
    std::memcpy(base + call.esp, event, sizeof(event));
    call.ecx = actor; story.replay = true;
    kernel::CallGuest(call, 0x216560, {call.esp});
    story.replay = false;
}
// The story's own choices (the "Blood Judgement" scenes, "Feed Event_..._00", and which boss is met at Ground Zero): the
// scene plays on both phones and each showed its own box, so one could end good and the other evil, and the story parted.
// The first choice made is both players': the host decides which was first, the client's waits for the host's word (three
// seconds at most) and the box still open on the other phone closes with it.
constexpr uint32_t kStoryChoice = 0x10011;
struct Judged { uint32_t choice = 0; Clock::time_point at{}; bool used = false; };
std::map<std::string, Judged> g_judged;
std::string g_judge_box;                 // the story box open here, by its text's name (31 letters)
bool g_judge_wait = false, g_judge_replay = false; uint32_t g_judge_mine = 0; Clock::time_point g_judge_at{}, g_judge_shown{};
// The scientist's mission boxes in the Citadel are the same case (each phone kept its own mission and the ghost door took
// it there): the list, then accept or decline, which goes back to the list. The same box can so open again: each one is
// told apart by how many times its text has opened since the level began.
std::map<std::string, unsigned> g_mission_boxes; bool g_judge_mission = false;
bool MissionBox(const std::string& body) {
    return body == "Citadel_Launch_Briefing" || body == "M08_Regulator_Briefing" || body == "M15_SplittingPaths_Briefing" ||
           body == "M17_Invasion_Briefing" || body == "M11_Hangtown_Briefing" ||
           body == "CL_ChooseWeapon";  // the weapon master, for the player who asked: both phones keep the same
}
void BoxReset();
void JudgeReset() { g_judged.clear(); g_judge_box.clear(); g_judge_wait = g_judge_replay = g_judge_mission = false; g_mission_boxes.clear(); BoxReset(); }
void ChoiceSend(uint32_t kind, const char* type, const std::string& name, uint32_t choice) {
    DoorPacket packet{};
    packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
    packet[5] = ++story.named_seq; packet[6] = kind; packet[7] = choice;
    std::strncpy(reinterpret_cast<char*>(packet.data() + 8), type, 31);
    std::strncpy(reinterpret_cast<char*>(packet.data() + 16), name.c_str(), 31);
    story.named_out.push_back(packet); if (!story.named_sends) story.named_sends = 4;
}
// A box that waits for an answer stops the whole game, and in split screen that is both players'. Over LAN only the phone
// showing it stopped and the partner went on fighting beside a statue. The other phone now shows the same text without
// a button and stops too, until the answer; if the word stops coming it goes on by itself. The pause menu is the same: it
// stops both in split screen, and over LAN it stopped nobody (F00DA below), so the other phone shows who paused.
constexpr uint32_t kBoxOpen = 0x10015, kBox = 0x4AD9A8;
constexpr const char* kPaused = "COOP_Paused";     // "Paused Player ~1"
bool g_pause_menu = false;
bool g_over_running = false, g_over_wait = false, g_over_told = false, g_over_there = false;  // the area started over, below
uint32_t g_over_asked = 0; Clock::time_point g_over_at{}, g_over_since{};
std::string g_box_body, g_box_there, g_box_said;   // the text of the last box made here; of the one open on the other phone; the one told
bool g_box_both = false;                           // a scene's own choice, which opens on both phones by itself
uint32_t g_box_copy = 0;                           // the copy shown here
Clock::time_point g_box_sent{}, g_box_heard{}, g_box_busy{}, g_box_read_at{};
std::string g_box_read;                            // the last one of the other phone's, seen here and closed
void BoxReset() { g_over_wait = g_over_told = g_over_there = false; g_over_asked = 0; g_over_since = {}; g_box_body.clear(); g_box_there.clear(); g_box_said.clear(); g_box_read.clear(); g_box_both = g_pause_menu = false; g_box_copy = 0; }
void BoxHeard(const char* name, bool open) {
    if (!open) {
        if (!g_box_there.empty() && g_box_there != kPaused) { g_box_read = g_box_there; g_box_read_at = Clock::now(); }
        g_box_there.clear(); return;
    }
    g_box_there = name; g_box_heard = Clock::now();
}
void BoxTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    const uint32_t box = Word(base, kBox);
    const bool paused = g_pause_menu;
    if (g_box_copy && box != g_box_copy) g_box_copy = 0;  // gone, or one of this phone's own took its place
    const bool own = box && box != g_box_copy && !g_box_both && Span(base, box, 0x40) && Word(base, box + 0x3C) == 3;
    // the same trigger runs on both phones, one a little later: the notice already read as the other's is not shown again
    if (own && g_box_there.empty() && !g_box_body.empty() && g_box_body == g_box_read && now - g_box_read_at < std::chrono::seconds(15)) {
        LOGI("lan: box %s was just read here as the other player's: closed", g_box_body.c_str());
        g_box_read.clear();
        X86Context close = ctx; close.esp -= 1024; kernel::CallGuest(close, 0xF8BBD, {});
        return;
    }
    const std::string say = paused ? kPaused : own ? g_box_body : "";
    if (say != g_box_said || (!say.empty() && now - g_box_sent >= std::chrono::seconds(2))) {
        if (say != g_box_said) LOGI("lan: box %s %s here", (say.empty() ? g_box_said : say).c_str(), say.empty() ? "closed" : "opened");
        ChoiceSend(kBoxOpen, "Box", say.empty() ? g_box_said : say, say.empty() ? 0 : 1);
        g_box_said = say; g_box_sent = now;
    }
    if (!g_box_there.empty() && now - g_box_heard > std::chrono::seconds(8)) {
        LOGI("lan: nothing more about the other player's box: going on"); g_box_there.clear();
    }
    X86Context call = ctx; call.esp -= 1024;
    if (g_box_there.empty() || paused) {
        if (g_box_copy) { g_box_copy = 0; kernel::CallGuest(call, 0xF8BBD, {}); LOGI("lan: the other player's box closed"); }
        return;
    }
    // both answering at once: the word that the other closed too is still on its way
    if (box) { g_box_busy = now; return; }
    if (now - g_box_busy < std::chrono::milliseconds(1200)) return;
    // CreateMessageBox's own calls: the two texts, the box, and shown as one that stops the game
    const std::string text = g_box_there;
    const uint32_t at = call.esp + 256; std::memset(base + at, 0, 128);
    std::memcpy(base + at + 32, text.c_str(), std::min<size_t>(text.size(), 47));
    call.ecx = at; kernel::CallGuest(call, 0xC186B, {at + 96});
    call.ecx = at + 8; kernel::CallGuest(call, 0xC186B, {at + 32});
    if (text == kPaused) {  // as the pause menu's own title: the other player's number put in the place of ~1
        uint32_t remote = 0; bool host = false; Context(ctx, base, remote, host);
        base[at + 100] = '~'; base[at + 101] = host ? '2' : '1';
        call.ecx = at + 16; kernel::CallGuest(call, 0x1E94E6, {at + 100});
        call.ecx = at + 8; kernel::CallGuest(call, 0x1E95E4, {0u, at + 16});
        call.ecx = at + 16; kernel::CallGuest(call, 0x1E9412, {});
    }
    g_box_copy = kernel::CallGuest(call, 0xF91C7, {at, at + 8, 0u, 0x3FB33333u});
    for (const auto ref : {at, at + 8}) { call.ecx = ref; kernel::CallGuest(call, 0x1E9412, {}); }
    if (!g_box_copy) return;
    call.ecx = g_box_copy; kernel::CallGuest(call, 0x1EB87A, {4u});
    const uint32_t stops = 3; std::memcpy(base + g_box_copy + 0x3C, &stops, 4);
    LOGI("lan: box %s of the other player shown here", text.c_str());
}
void JudgeHeard(const char* name, uint32_t choice, bool host) {
    const auto known = g_judged.find(name);
    const bool again = known != g_judged.end() && Clock::now() - known->second.at < std::chrono::minutes(1);
    LOGI("lan: choice %s: %u from the other player%s", name, choice, host && again ? ", but it was made already" : "");
    if (host) {
        if (!again) {
            g_judged[name] = {choice, Clock::now(), false};
            const float zero[3]{}; PointWrite('J', "", name, zero, choice);
        }
        ChoiceSend(kStoryChoice, "Choice", name, g_judged[name].choice);
    } else if (!again || g_judged[name].choice != choice) g_judged[name] = {choice, Clock::now(), false};
}
void JudgeTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    for (auto it = g_judged.begin(); it != g_judged.end();)
        it = now - it->second.at > (it->second.used ? std::chrono::minutes(1) : std::chrono::minutes(5)) ? g_judged.erase(it) : std::next(it);
    if (g_judge_box.empty()) return;
    const auto known = g_judged.find(g_judge_box);
    const bool heard = known != g_judged.end() && !known->second.used;
    if (!heard && !(g_judge_wait && now - g_judge_at > std::chrono::seconds(3))) return;
    if (!Word(base, 0x4AD9D0) || (!g_judge_wait && now - g_judge_shown < std::chrono::milliseconds(500))) return;
    const uint32_t choice = heard ? known->second.choice : g_judge_mine;
    LOGI("lan: choice %s: %u done here (%s)", g_judge_box.c_str(), choice, heard ? "agreed" : "no word from the host");
    g_judged[g_judge_box] = {choice, now, true};
    const bool waited = std::exchange(g_judge_wait, false);
    g_judge_box.clear(); g_judge_replay = true;
    X86Context call = ctx; call.esp -= 64;
    if (!waited) kernel::CallGuest(call, 0xF8BBD, {});
    call = ctx; call.esp -= 64;
    kernel::CallGuest(call, 0xF8BE5, {choice});
    g_judge_replay = false;
}
// Both players press A on the same thing within the time a packet takes (the Citadel's scientist, both sent before him by
// the opening scene): on one console the first press locks it and the second is lost; here each phone ran both, in the
// opposite order, and its boxes with them. The other's press is dropped when this player has just done the same.
std::map<std::string, Clock::time_point> g_pressed;
// The area started over inside the running game (C3D10: "Restart" in the pause menu, or both players dead) is one world
// for both in split screen. Over LAN the menu's restart was of one phone only: now it tells the other first, as nothing
// can be sent while its own player is gone. And starting over wipes the partner's figure, for good if the partner was
// already back: each brings its own player back (C3BEC) only after a time in which the other's world is clean as well.
//   Both dead starts it over from the checkpoint (C335A counts the players waiting to come back, and over LAN it only ever
// saw its own): each tells when it waits, and the host, which knows both, decides for the two.
constexpr uint32_t kRestart = 0x10014, kFromStart = 1, kFromCheckpoint = 2, kWaiting = 3, kBack = 4;
constexpr auto kOverHold = std::chrono::milliseconds(1200);
void OverNow(uint8_t* base, uint32_t from) {
    g_over_asked = 0; g_over_told = g_over_there = false; g_over_since = {};
    const uint32_t game = Word(base, 0x4AC9A0), from_start = from == kFromStart;
    if (!Span(base, game, 0x40)) return;
    base[game + 0x34] = 1; std::memcpy(base + game + 0x38, &from_start, 4);
}
void OverTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    if (g_over_asked) {
        // sent twice at least, or no longer in the queue
        bool waiting = false;
        for (const auto& packet : story.named_out) waiting |= packet[6] == kRestart;
        if (!waiting || (story.named_out.front()[6] == kRestart && story.named_sends <= 2)) { LOGI("lan: area starts over from the %s, asked here", g_over_asked == kFromStart ? "start" : "checkpoint"); OverNow(base, g_over_asked); }
    } else if (const uint32_t waiting = Word(base, 0x4AC9A0) + 0x84; !g_over_wait && Span(base, waiting, 4)) {
        if (!uint16_t(Word(base, waiting))) g_over_since = {};
        else if (g_over_since == Clock::time_point{}) g_over_since = now;
        // a moment, as any return goes through the same list
        const bool dead = g_over_since != Clock::time_point{} && now - g_over_since >= std::chrono::milliseconds(500);
        uint32_t remote = 0; bool host = false; Context(ctx, base, remote, host);
        if (dead != g_over_told && !host) ChoiceSend(kRestart, "Restart", "Waiting", dead ? kWaiting : kBack);
        g_over_told = dead;
        if (host && dead && g_over_there) {
            LOGI("lan: both players dead");
            ChoiceSend(kRestart, "Restart", "Restart", kFromCheckpoint); g_over_asked = kFromCheckpoint;
        }
    }
    if (!g_over_wait || now - g_over_at < kOverHold) return;
    g_over_wait = false;
    LOGI("lan: area started over, this player back");
    X86Context call = ctx; call.esp -= 1024; call.ecx = Word(base, 0x4AC9A0);
    kernel::CallGuest(call, 0xC3BEC, {});
}
constexpr uint32_t kAreaAsk = 0x10013;  // client to host: an exit only the client's level asked for (online_area_travel.cpp)
// Switching a generator off only drops the enemies it was still to make; the living stay. The phones make them a second
// or two apart, so an "off" in between left one phone with a wave the other never had (three reapers of M09_F seen by
// the client only). Five seconds after the "off" the phone with such an enemy (no pair on the other phone) tells how many
// living its generator has, and the other makes up the difference with the generator's own "spawn one" (message 8).
// Component 43FAAC: +1C most at once, +38 on, +50/+54 the living (18 bytes each, the actor first), +58 still to be made
constexpr uint32_t kStoryMissing = 0x10012;
// A script removing a pickup for the one player that set it off (M12_AA gives the unarmed a revolver and takes the one of
// the crate away): the thing is the host's, and from the client only its copy went. The client tells, the host removes it.
constexpr uint32_t kPickupGone = 0x10016;
struct SpawnMissing { Clock::time_point off{}, next{}; unsigned asked = 0; };
std::map<std::string, SpawnMissing> g_missing;
uint32_t GeneratorLiving(const uint8_t* base, uint32_t part, bool& lonely) {
    const auto count = Word(base, part + 0x50) & 0xFFFF, rows = Word(base, part + 0x54);
    if (count > 64 || (count && !Span(base, rows, count * 0x18))) return 0;
    uint32_t living = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto actor = Word(base, rows + i * 0x18);
        if (!Enemy(base, actor)) continue;
        ++living; lonely |= !PairOf(actor);
    }
    return living;
}
void MissingTick(const uint8_t* base, Clock::time_point now) {
    static Clock::time_point last{};
    if (g_switches.empty() || now - last < std::chrono::seconds(1)) return;
    last = now;
    EachActor(base, [&](uint32_t actor) {
        const auto part = Component(base, actor, 0x43FAAC, 0x78);
        char type[32], name[32];
        if (!part || !CopyName(base, Word(base, actor + 0x50), type) || !CopyName(base, Word(base, actor + 0x54), name)) return;
        const auto key = std::string(type) + '|' + name;
        if (!g_switches.count(key)) return;
        auto& missing = g_missing[key];
        if (base[part + 0x38]) { missing = {}; return; }
        if (missing.off == Clock::time_point{}) { missing.off = now; missing.next = now + std::chrono::seconds(5); }
        if (now < missing.next || missing.asked >= 4) return;
        bool lonely = false;
        const auto living = GeneratorLiving(base, part, lonely);
        if (!lonely || !living || story.named_out.size() >= 128) return;
        ++missing.asked; missing.next = now + std::chrono::seconds(6);
        ChoiceSend(kStoryMissing, type, name, living);
        LOGI("lan: generator %s is off with %u living here and one not on the other phone: told", name, living);
    });
}
void MissingHeard(const X86Context& ctx, uint8_t* base, uint32_t actor, const char* name, uint32_t theirs) {
    const auto part = Component(base, actor, 0x43FAAC, 0x78);
    if (!part || base[part + 0x38]) return;
    bool lonely = false;
    const auto here = GeneratorLiving(base, part, lonely) + (Word(base, part + 0x58) & 0xFFFF);
    for (uint32_t i = here; i < theirs && i < here + 8; ++i) {
        const uint32_t event[]{0x41E948, 8, 0, 0, 0, 0};
        X86Context call = ctx; call.esp -= 64;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false;
    }
    LOGI("lan: generator %s has %u living on the other phone, %u here%s", name, theirs, here, here < theirs ? ": the missing ones are made" : "");
}
void NamedDoorTick(const X86Context& ctx, uint8_t* base, Clock::time_point now) {
    MissingTick(base, now);
    TotemTick(ctx, base, now);
    JudgeTick(ctx, base, now);
    BoxTick(ctx, base, now);
    OverTick(ctx, base, now);
    KillTick(ctx, base, now);
    uint32_t change = 0;
    if (const auto exit = DarkwatchOnlineAreaWanted(change)) {
        LOGI("lan: this player took the exit to %s, the host's level did not: asked of the host", DarkwatchOnlineAreaName(exit & 0xFF, false));
        ChoiceSend(kAreaAsk, "Area", std::to_string(change), exit);
    }
    while (!story.named_apply.empty()) {
        const auto packet = story.named_apply.front(); story.named_apply.pop_front();
        char type[32], name[32];
        std::memcpy(type, packet.data() + 8, 32); std::memcpy(name, packet.data() + 16, 32); type[31] = name[31] = 0;
        if (packet[6] == kStoryChoice) {
            uint32_t remote = 0; bool host = false;
            if (Context(ctx, base, remote, host)) JudgeHeard(name, packet[7], host);
            continue;
        }
        if (packet[6] == kBoxOpen) { BoxHeard(name, packet[7] == 1); continue; }
        if (packet[6] == kRestart) {
            if (packet[7] >= kWaiting) { g_over_there = packet[7] == kWaiting; continue; }
            LOGI("lan: area starts over from the %s, asked by the other player", packet[7] == kFromStart ? "start" : "checkpoint");
            g_box_there.clear(); OverNow(base, packet[7]); continue;
        }
        if (packet[6] == kAreaAsk) {
            uint32_t remote = 0; bool host = false;
            if (Context(ctx, base, remote, host) && host)
                LOGI("lan: the other player took the exit to %s: %s", DarkwatchOnlineAreaName(packet[7] & 0xFF, false),
                     DarkwatchOnlineAreaAsked(packet[7], uint32_t(std::strtoul(name, nullptr, 10))) ? "both go" : "already on the way");
            continue;
        }
        if (packet[6] == kTotemChoice) {
            LOGI("lan: totem %s: the other player chose %s", name, packet[7] ? "evil" : "good");
            g_totem_there.push_back({name, packet[7]});
            { const float zero[3]{}; PointWrite('C', "", name, zero, packet[7]); }
            continue;
        }
        uint32_t actor = 0, space = 0;
        if (!FindActor(base, type, name, actor, space) || !actor) {
            DarkwatchOnlineEventRecord("campaign-named-door-missing", packet[5], packet[6], packet[7]);
            static unsigned lost = 0;
            if (lost++ < 64) LOGI("lan: %s (%s) event %X value %u from the other player: not one of that name here", name, type, packet[6], packet[7]);
            continue;
        }
        if (packet[6] == kPickupGone) {
            LOGI("lan: %s removed by the other player's script: here too", name);
            X86Context call = ctx; call.esp -= 1024;
            call.ecx = kernel::CallGuest(call, 0x12731, {});
            kernel::CallGuest(call, 0x215932, {actor});
            continue;
        }
        if (packet[6] == kStoryMissing) { MissingHeard(ctx, base, actor, name, packet[7]); continue; }
        if (packet[6] == 0xA) {
            auto& step = g_switches[std::string(type) + '|' + name];
            if (packet[24] <= step.theirs) continue;
            step.theirs = packet[24]; step.theirs_on = packet[7] != 0; step.heard = now;
            if (step.theirs < 64) { step.past |= 1ull << step.theirs; if (step.theirs_on) step.past_on |= 1ull << step.theirs; }
            static unsigned switched = 0;
            const bool apply = step.theirs > step.mine;
            if (switched++ < 256) LOGI("lan: generator %s switched %s by the other phone's script (step %u, %u here)%s", name,
                                       packet[7] ? "on" : "off", step.theirs, step.mine, apply ? ", here too" : "");
            if (!apply) continue;
            const uint32_t event[]{0x41E948, 0xA, packet[7], 0, 0, 0};
            X86Context call = ctx; call.esp -= 64;
            std::memcpy(base + call.esp, event, sizeof(event));
            call.ecx = actor; story.replay = true;
            kernel::CallGuest(call, 0x216560, {call.esp});
            story.replay = false;
            continue;
        }
        auto& count = story.door_count[DoorKey(type, name, packet[6], packet[7])];
        if (++count[1] <= count[0]) {  // done here already (by this phone's own script)
            DarkwatchOnlineEventRecord("campaign-named-door-already", packet[5], packet[6], packet[7]);
            continue;
        }
        ++count[0];
        if (packet[6] == 0x116 && packet[7] >= 4 && !std::strcmp(type, "InteractProp")) {
            const auto mine = g_pressed.find(name);
            if (mine != g_pressed.end() && now - mine->second < std::chrono::milliseconds(1500)) {
                LOGI("lan: %s used by both players at once: once is enough", name);
                continue;
            }
        }
        const auto value = packet[6] == 0x116 ? ((packet[7] & 3) < 2 ? Player(base, packet[7] & 3) : 0) : packet[7];
        const uint32_t event[]{packet[24], packet[6], value, 0, 0, 0};
        X86Context call = ctx; call.esp -= 64;
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = false;
        static unsigned noted = 0;
        if (noted++ < 64) LOGI("lan: door %s event %X value %u from the other player", name, packet[6], packet[7]);
    }
    if (!story.named_out.empty() && now - story.named_sent >= std::chrono::milliseconds(story.named_out.size() > 3 ? 50 : 200) &&
        DarkwatchOnlineSendStory(ctx, base, story.named_out.front().data(), sizeof(DoorPacket))) {
        story.named_sent = now;
        if (!--story.named_sends) { story.named_out.pop_front(); story.named_sends = story.named_out.empty() ? 0 : 4; }
    }
}
// every trigger volume the scans visit, so the host can find the one the client set off (by position)
}  // namespace
std::set<uint32_t> g_triggers;
namespace {
// Set off there while this phone's level script has not switched it on yet (M03_Cemetery's rear trigger comes on once
// the fence's gunslingers are dead): kept until it is there, up to five minutes, or the level went on for one only.
struct TriggerWait { TriggerPacket packet; Clock::time_point since; };
std::vector<TriggerWait> g_trigger_wait;
Clock::time_point g_trigger_tried{};
void TriggerTick(const X86Context& ctx, uint8_t* base, bool host, Clock::time_point now) {
    if (now - g_trigger_tried >= std::chrono::milliseconds(500)) {
        g_trigger_tried = now;
        g_trigger_wait.erase(std::remove_if(g_trigger_wait.begin(), g_trigger_wait.end(),
            [&](const TriggerWait& w) { return now - w.since > std::chrono::minutes(5); }), g_trigger_wait.end());
        for (const auto& w : g_trigger_wait) story.trigger_apply.push_back(w.packet);
    }
    while (!story.trigger_apply.empty()) {
        const auto packet = story.trigger_apply.front(); story.trigger_apply.pop_front();
        const auto waiting = std::find_if(g_trigger_wait.begin(), g_trigger_wait.end(),
                                          [&](const TriggerWait& w) { return w.packet[5] == packet[5]; });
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
        if (packet[11]) {
            // set off by a character there: the same one sets it off here, the nearest when several share the name
            player = 0; float nearest = 1e9f;
            EachActor(base, [&](uint32_t actor) {
                if (!Span(base, actor, 0x9C) || base[actor + 0x5E] || (Word(base, actor + 0x90) & 2) || NameHash(base, actor) != packet[11]) return;
                float p[3]; std::memcpy(p, base + actor + 0x40, 12);
                const float x = p[0] - at[0], y = p[1] - at[1], z = p[2] - at[2], d = x * x + y * y + z * z;
                if (d < nearest) { nearest = d; player = actor; }
            });
            if (!player) { if (waiting != g_trigger_wait.end()) g_trigger_wait.erase(waiting); continue; }
            const auto own = g_npc_trigger.find(uint64_t(found) << 32 | packet[11]);
            if (found && own != g_npc_trigger.end() && now - own->second < std::chrono::seconds(20)) {
                if (waiting != g_trigger_wait.end()) g_trigger_wait.erase(waiting);
                continue;  // it went off here by itself
            }
        }
        if (!found || !player) {
            if (waiting != g_trigger_wait.end()) continue;
            if (g_trigger_wait.size() < 64) g_trigger_wait.push_back({packet, now});
            if (noted++ < 64) LOGI("lan: trigger at (%.1f %.1f %.1f) set off by the other player: not on here yet, waiting for it", at[0], at[1], at[2]);
            continue;
        }
        if (waiting != g_trigger_wait.end()) g_trigger_wait.erase(waiting);
        if (!found || !player || (packet[11] ? !Word(base, found + 0x24) : int(Word(base, found + 0x24)) < 1 && !SharedVolume(base, found))) {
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
    if (!story.trigger_out.empty() && now - story.trigger_sent >= std::chrono::milliseconds(story.trigger_out.size() > 3 ? 50 : 200) &&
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
namespace { void SeatsClear(); }
void DarkwatchOnlineStoryReset() { story = {}; g_point.fresh = true; TotemReset(); JudgeReset(); SeatsClear(); g_carried_there = 0; g_mount_until = {}; g_item_sent.clear(); g_item_want.clear(); g_dropped_there.clear(); g_pair.clear(); g_pair_heard.clear(); g_dead_counted.clear(); g_kill_check.clear(); g_trigger_wait.clear(); g_switches.clear(); g_missing.clear(); g_copy_inside.clear(); g_pressed.clear(); g_mark_tries.clear(); g_npc_trigger.clear(); g_shot.clear(); DarkwatchOnlineCinematicReset(); }
namespace {
void PointTrigger(const uint8_t* base, uint32_t trigger) {
    if constexpr (!kDebugTools) return;
    if (!g_point.out || !Span(base, trigger, 0x8C) || (Word(base, trigger) != 0x4428EC && Word(base, trigger) != 0x442904) ||
        !Word(base, trigger + 0x24)) return;
    float at[3]; std::memcpy(at, base + trigger + 0x80, 12);
    char key[96]; std::snprintf(key, sizeof(key), "%.2f %.2f %.2f", at[0], at[1], at[2]);
    // one without a count goes off at every visit: its first time is enough
    if (int(Word(base, trigger + 0x24)) < 0 && !g_point.seen.insert(key).second) return;
    PointWrite('T', "", "", at, Word(base, trigger));
}
void PointMessage(const X86Context& ctx, const uint8_t* base, uint32_t event, uint32_t message) {
    if (!g_point.out || !Span(base, ctx.ecx, 0x9C) || ctx.ecx == Player(base, 0) || ctx.ecx == Player(base, 1)) return;
    char type[32], name[32]; float at[3];
    if (!CopyName(base, Word(base, ctx.ecx + 0x50), type) || !CopyName(base, Word(base, ctx.ecx + 0x54), name)) return;
    std::memcpy(at, base + ctx.ecx + 0x40, 12);
    if (event == 0x139) { ++g_point.died[std::string(type) + '|' + name]; PointWrite('K', type, name, at, 0); return; }
    const auto by = Word(base, message + 8);
    if (by && (by == Player(base, 0) || by == Player(base, 1)) && Word(base, ctx.esp) != 0x8F1EB && Worked(type, name))
        PointWrite('P', type, name, at, by == Player(base, 1));
}
// one step of the diary; false: what it needs is not there yet
bool PointDo(const X86Context& ctx, uint8_t* base, const PointStep& s) {
    const auto mine = DarkwatchOnlineLocalPlayer(base);
    X86Context call = ctx; call.esp -= 256;
    if (s.kind == 'T') {
        for (const auto t : g_triggers) {
            if (!Span(base, t, 0x8C) || Word(base, t) != s.value) continue;
            float p[3]; std::memcpy(p, base + t + 0x80, 12);
            if (std::fabs(p[0] - s.at[0]) > 0.05f || std::fabs(p[1] - s.at[1]) > 0.05f || std::fabs(p[2] - s.at[2]) > 0.05f) continue;
            if (Word(base, t + 0x24)) { call.ecx = t; kernel::CallGuest(call, 0x2227F1, {mine}); }
            return true;
        }
        return false;
    }
    if (s.kind == 'K' || s.kind == 'P') {
        if (s.kind == 'K') {
            // the deaths of that name the diary has up to here: already as many, nothing to do
            int due = 0;
            for (size_t i = 0; i <= g_point.next; ++i)
                due += g_point.steps[i].kind == 'K' && g_point.steps[i].type == s.type && g_point.steps[i].name == s.name;
            if (g_point.died[s.type + '|' + s.name] >= due) return true;
        }
        const auto actor = NearestNamed(base, s.type.c_str(), s.name.c_str(), s.at);
        if (!actor) return false;
        const uint32_t event[]{0x41E948, s.kind == 'K' ? 0x138u : 0x116u, s.kind == 'K' ? 0 : mine, 0, 0, 0};
        std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor; kernel::CallGuest(call, 0x216560, {call.esp});
        return true;
    }
    if (s.kind == 'C') {
        uint32_t actor = 0, space = 0;
        if (!FindActor(base, "ScourgeTotem", s.name.c_str(), actor, space) || !actor) return false;
        g_totem_there.push_back({s.name, s.value}); ChoiceSend(kTotemChoice, "ScourgeTotem", s.name, s.value);
        PointWrite('C', "", s.name.c_str(), s.at, s.value);
    }
    return true;
}
void PointTick(const X86Context& ctx, uint8_t* base) {
    static int folder = -1;
    if (folder < 0) {
        FILE* f = std::fopen((std::string(kPoints) + "ligado").c_str(), "r");
        folder = f != nullptr; if (f) std::fclose(f);
    }
    auto& g = g_point;
    if (!folder || g.busy) return;
    uint32_t remote = 0; bool host = false;
    if (!DarkwatchOnlineCampaignReady(ctx, base) || !Context(ctx, base, remote, host) || !host) return;
    const auto now = Clock::now();
    g.busy = true;
    if (g.fresh) {
        g.fresh = false; g.seen.clear(); g.died.clear(); g.t0 = g.where = now;
        if (g.out) std::fclose(g.out);
        const std::string path = std::string(kPoints) + "auto.txt";
        std::rename(path.c_str(), (std::string(kPoints) + "anterior.txt").c_str());
        g.out = std::fopen(path.c_str(), "w");
        const auto area = DarkwatchOnlineAreaCurrent(); const float zero[3]{};
        PointWrite('A', DarkwatchOnlineAreaName(area, false), DarkwatchOnlineAreaName(area, true), zero, area);
        if (g.pending) { g.pending = false; g.running = true; g.since = now; g.next = 0; }
        // the choices of the story's boxes are given at once: the boxes come inside scenes
        if (g.running) for (const auto& s : g.steps) if (s.kind == 'J') {
            g_judged[s.name] = {s.value, now, false}; ChoiceSend(kStoryChoice, "Choice", s.name, s.value);
            PointWrite('J', "", s.name.c_str(), zero, s.value);
        }
        LOGI("point: diary of %s%s", DarkwatchOnlineAreaName(area, true), g.running ? ", going through a saved one" : "");
    }
    if (g.pending && now - g.asked > std::chrono::seconds(90)) { g.pending = false; LOGI("point: the area did not load"); }
    float a[3]{}, b[3]{};
    if (Player(base, 0)) std::memcpy(a, base + Player(base, 0) + 0x40, 12);
    if (Player(base, 1)) std::memcpy(b, base + Player(base, 1) + 0x40, 12);
    if (!g.running && now - g.where >= std::chrono::seconds(2) && Player(base, 0) && Player(base, 1) && !DarkwatchOnlineCinematicRunning()) {
        g.where = now; PointWrite('W', "host", "", a, 0); PointWrite('W', "client", "", b, 0);
    }
    if (g.running) {
        if (DarkwatchOnlineCinematicRunning()) g.since = now;
        // several in one go only when they were together the first time too
        while (g.running && g.next < g.steps.size() && !DarkwatchOnlineCinematicRunning()) {
            const auto& s = g.steps[g.next];
            if (s.kind == 'A' || s.kind == 'W' || s.kind == 'J') { ++g.next; continue; }
            const long gap = g.next ? s.ms - g.steps[g.next - 1].ms : 0;
            const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(now - g.since).count();
            if (waited < 250) break;
            if (!PointDo(ctx, base, s)) {
                if (waited < std::min(gap, 25000L) + 5000) break;
                ++g.missed;
                LOGI("point: step %zu %c %s (%.1f %.1f %.1f): not here, left out", g.next, s.kind, s.name.c_str(), s.at[0], s.at[1], s.at[2]);
            } else ++g.done;
            ++g.next; g.since = now;
        }
        if (g.next >= g.steps.size() && now - g.since > std::chrono::milliseconds(800) && !DarkwatchOnlineCinematicRunning()) {
            g.running = false;
            float h[3]{}, c[3]{}; bool there = false;
            for (const auto& s : g.steps) if (s.kind == 'W') { std::memcpy(s.type == "host" ? h : c, s.at, 12); there = true; }
            const auto mine = DarkwatchOnlineLocalPlayer(base);
            if (there && mine) {
                uint32_t event[6]{0x41E948, 0x1E, 0, 0, 0, 1}; std::memcpy(event + 2, h, 12);
                X86Context call = ctx; call.esp -= 256; std::memcpy(base + call.esp, event, sizeof(event));
                call.ecx = mine; kernel::CallGuest(call, 0x216560, {call.esp});
            }
            LOGI("point: ready, %u steps done, %u left out; client at %.3f %.3f %.3f", g.done, g.missed, c[0], c[1], c[2]);
        }
    }
    g.busy = false;
}
}
// the host goes through the scenes of a diary being repeated by itself
bool DarkwatchDebugPointSkips() { return kDebugTools && g_point.running && DarkwatchOnlineCinematicRunning(); }
uint32_t DarkwatchOnlineLocalPlayer(const uint8_t* base) {
    for (uint32_t i = 0; i < 2; ++i) if (const auto p = Player(base, i); p && LocalPlayer(base, p)) return p;
    return 0;
}
bool DarkwatchOnlineStoryDrained() { return story.pending.empty() && !story.incoming[5]; }

extern bool DarkwatchOnlineSkipPressed();
namespace { uint32_t SpawnPicked(const X86Context& ctx, uint8_t* base, const Packet& packet); }
extern int DarkwatchOnlineSkipRemote();
bool DarkwatchOnlineQueueCinematic(const X86Context& ctx, uint8_t* base, uint32_t kind, uint32_t value, uint32_t time) {
    uint32_t remote = 0; bool host = false;
    float seconds; std::memcpy(&seconds, &time, 4);
    if (!Context(ctx, base, remote, host) || !host ||
        (kind == 0x10001 ? (!DarkwatchOnlineCinematicResource(value) || time) :
         kind != 0x10002 || value > 2 || !std::isfinite(seconds) || seconds < 0 || seconds > 60)) return false;
    auto packet = Message(0, kind, value); packet[8] = time;
    if (kind == 0x10001) packet[9] = DarkwatchOnlineCinematicNode(value);
    else packet[9] = DarkwatchOnlineSkipPressed() ? 1 : 0;  // skipped: the client runs the skip's cleanup too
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
    story.skip_value = value; story.skip_time = time; story.skip_pressed = DarkwatchOnlineSkipPressed(); story.skip_sends = 4; story.skip_sent = {}; ++story.skip_seq;
    DarkwatchOnlineEventRecord("campaign-cinematic-skip-to-host", value, time, story.skip_seq);
}
extern bool DarkwatchOnlineCinematicEndHere(const X86Context&, uint8_t*, uint32_t, uint32_t);
// the game's own quit-to-menu end (the pause menu's Quit calls it on 17595's game object)
void QuitToMenu(const X86Context& ctx, uint8_t* base) {
    X86Context call = ctx; call.esp -= 64;
    const auto game = kernel::CallGuest(call, 0x17595, {});
    if (game) { call = ctx; call.esp -= 64; call.ecx = game; kernel::CallGuest(call, 0xC326C, {}); }
    // that only ends the session; the confirmed Quit of the pause menu (F5E1F) then leaves the level for the menus.
    // Without it the level began again, for one player
    if (const auto loader = Word(base, 0x4ACFBC); Span(base, loader, 0x74)) {
        call = ctx; call.esp -= 64; call.ecx = loader; kernel::CallGuest(call, 0xC5907, {3, 1, 0});
    }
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
// the native session ended (the other phone quit or dropped): if this level still runs 3 s later, leave it. Asked apart
// from the story's tick, which needs both players: with the other one gone it never ran again, and the one left stayed
// in a level whose second player had no body, until the next area closed the game
void DarkwatchOnlineQuitTick(const X86Context& ctx, uint8_t* base) {
    static Clock::time_point quit_due{};
    if (DarkwatchLanTakeQuitGame()) quit_due = Clock::now() + std::chrono::seconds(3);
    if (quit_due == Clock::time_point{} || Clock::now() < quit_due) return;
    quit_due = {};
    if (!Player(base, 0) && !Player(base, 1)) return;  // the level was left already
    LOGI("lan: the co-op session ended during the level: back to the main menu");
    DarkwatchOnlineEventRecord("campaign-quit-to-menu", 0, 0, 0);
    QuitToMenu(ctx, base);
}
// Now and then the physics throws a barrel of the scenery out of the map in the first moments of a level (M17_D's TNT_25,
// 4 of 5 LAN starts on a Galaxy A15, 2026-12-31): it was then on one phone only. For the first 45 s, such a prop goes
// back to its place, at rest.
struct PropHome { float at[3]; unsigned tries; };
std::map<uint32_t, PropHome> g_props;
void DarkwatchOnlinePropTick(const X86Context& ctx, uint8_t* base, std::chrono::steady_clock::time_point loaded) {
    static std::chrono::steady_clock::time_point level{};
    if (level != loaded) { level = loaded; g_props.clear(); }
    const auto age = std::chrono::steady_clock::now() - loaded;
    if (age > std::chrono::seconds(45)) return;
    std::vector<uint32_t> back;
    EachActor(base, [&](uint32_t actor) {
        const auto part = Component(base, actor, 0x41D648, 0xA0);
        if (!part || actor == Player(base, 0) || actor == Player(base, 1) || Enemy(base, actor)) return;
        const auto motion = Word(base, uint64_t(Word(base, part + 0x9C)) + 0x3C);
        const auto health = HealthAt(base, actor);
        if (!health || !Span(base, motion, 0xC0)) return;
        float hp, p[3], v[3]; std::memcpy(&hp, base + health, 4); std::memcpy(p, base + actor + 0x40, 12); std::memcpy(v, base + motion + 0x40, 12);
        if (!(hp > 0) || !std::isfinite(p[0] + p[1] + p[2])) return;
        const auto [it, fresh] = g_props.emplace(actor, PropHome{{p[0], p[1], p[2]}, 0});
        const auto& home = it->second.at;
        const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), x = p[0] - home[0], y = p[1] - home[1], z = p[2] - home[2];
        if (it->second.tries < 6 && (!(speed < 80.0f) || x * x + y * y + z * z > 60.0f * 60.0f)) back.push_back(actor);
        if (kDebugTools && fresh && speed > 20.0f) { char n[32] = "?"; CopyName(base, Word(base, actor + 0x54), n); LOGI("lan: prop %s first seen at %.0f/s", n, speed); }
    });
    for (const auto actor : back) {
        auto& home = g_props[actor];
        const auto motion = Word(base, uint64_t(Word(base, Component(base, actor, 0x41D648, 0xA0) + 0x9C)) + 0x3C);
        float v[3], p[3]; std::memcpy(v, base + motion + 0x40, 12); std::memcpy(p, base + actor + 0x40, 12);
        std::memset(base + motion + 0x40, 0, 12); std::memset(base + motion + 0x50, 0, 12);
        uint32_t event[]{0x41E948, 0x1E, 0, 0, 0, 1};
        const float to[3]{home.at[0], home.at[1] + 0.1f * float(++home.tries), home.at[2]};
        std::memcpy(event + 2, to, 12);
        X86Context call = ctx; call.esp -= 64; std::memcpy(base + call.esp, event, sizeof(event));
        call.ecx = actor; const bool was = story.replay; story.replay = true;
        kernel::CallGuest(call, 0x216560, {call.esp});
        story.replay = was;
        char n[32] = "?"; CopyName(base, Word(base, actor + 0x54), n);
        LOGI("lan: %s thrown out %lld ms after the load, at (%.1f %.1f %.1f) speed (%.0f %.0f %.0f): back to (%.1f %.1f %.1f), try %u", n,
             (long long)std::chrono::duration_cast<std::chrono::milliseconds>(age).count(), p[0], p[1], p[2], v[0], v[1], v[2], to[0], to[1], to[2], home.tries);
    }
}
void DarkwatchOnlineStoryTick(const X86Context& ctx, uint8_t* base) {
    uint32_t remote = 0; bool host = false;
    if (!Context(ctx, base, remote, host)) return;
    RidingTick(ctx, base, host);
    const auto now = Clock::now();
    if (DarkwatchOnlineCampaignReady(ctx, base)) MountTick(ctx, base, host, now);
    AliveTick(ctx, base, now);
    CheckpointTick(ctx, base, now);
    if (DarkwatchOnlineCampaignReady(ctx, base)) { EnemyTick(ctx, base, host, now); WorldTick(ctx, base, now); }
    DoorTick(ctx, base, host, now);
    RespawnTick(ctx, base, now);
    RespawnPauseTick(ctx, base, now);
    // while the area starts over the other phone may be back first and already in its opening scene: started here too on a
    // level still being put back, and again by this level's own script, the first left the screen black for good (M19).
    // This level's own start is given its time
    const bool starting_over = g_over_wait || now - g_over_at < kOverHold + std::chrono::seconds(3);
    if (host && story.host_request && !starting_over) {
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
        auto packet = Message(story.skip_seq, 0x10008, story.skip_value); packet[8] = story.skip_time; packet[9] = story.skip_pressed;
        if (DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet))) { story.skip_sent = now; --story.skip_sends; }
    }
    // the client's end of a cinematic waits 1 s here: the client's copy can run out a few ms before the host's
    // own, and ending the host's from that cut off what its natural end starts (WrongTrain_B: 165's end runs
    // ActiveViewBegin, which plays 164); if the host's ends by itself meanwhile, the client's end is moot
    int skipped = 2;
    if (host && story.host_skip && story.skip_pressed && (skipped = DarkwatchOnlineSkipRemote()) == 1) story.host_skip = false;
    if (host && story.host_skip && skipped == 2 && now - story.host_skip_at >= std::chrono::seconds(1)) {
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
        // the client gives an answer to everything within 10 s; a minute without one means it is gone
        if (now - story.started > std::chrono::seconds(60)) {
            DarkwatchOnlineEventRecord("campaign-story-failed", 1, story.sent, story.received);
            LOGI("lan: message %X unanswered for 60 s: back to the main menu", story.pending.front()[6]);
            story.pending.clear(); story.started = {};
            DarkwatchLanMarkPeerLost(); QuitToMenu(ctx, base);
            return;
        }
        if (now - story.last_send >= std::chrono::milliseconds(100)) {
            const auto& packet = story.pending.front();
            if (DarkwatchOnlineSendStory(ctx, base, packet.data(), sizeof(packet))) {
                DarkwatchOnlineEventRecord("campaign-story-sent", packet[5], packet[6], packet[7]);
                story.last_send = now;
            }
        }
    } else if (!host && story.incoming[5]) {
        const auto packet = story.incoming;
        // what cannot be done here (the DetPak already blown up, a horse already ridden) must not hold the queue: the
        // host's next messages wait behind it, and the host used to end the game after 15 s
        if (story.mount_wait != packet[5]) { story.mount_wait = packet[5]; story.mount_since = now; }
        if (now - story.mount_since > std::chrono::seconds(packet[6] == 0x21A ? 1 : 10) && DarkwatchOnlineCampaignReady(ctx, base)) {
            LOGI("lan: host's message %X (%X %X) could not be done here: left out", packet[6], packet[7], packet[8]);
            story.received = packet[5]; story.incoming = {};
            Acknowledge(ctx, base, story.received);
            return;
        }
        if (packet[6] == 0x10003) {
            const auto rider = Player(base, packet[7]), movement = Component(base, rider, 0x41F878, 0x320);
            const bool riding = movement && NamedActor(base, Word(base, movement + 0x180), "Horse", HorseName(base, packet[7]));
            if (!riding && !Mount(ctx, base, packet[7])) {
                if (now - story.mount_since < std::chrono::seconds(5)) return;
                LOGI("lan: mount %u given up: player %08X local %d chapter %d horse %08X", packet[7], rider,
                     LocalPlayer(base, rider), RidingChapter(base), Horse(ctx, base, packet[7]));
            } else if (riding) LOGI("lan: mount %u: already on the horse", packet[7]);
            story.received = packet[5]; story.incoming = {};
            DarkwatchOnlineEventRecord("campaign-story-applied", packet[5], packet[6], packet[7]);
            Acknowledge(ctx, base, story.received);
            return;
        }
        if (packet[6] == 0x1000D) {
            if (!DarkwatchOnlineCampaignReady(ctx, base)) return;
            SpawnPicked(ctx, base, packet);
            story.received = packet[5]; story.incoming = {};
            Acknowledge(ctx, base, story.received);
            return;
        }
        if (packet[6] == 0x1000B) {
            uint32_t mine = 0;
            for (unsigned ordinal = 0; ordinal < 2; ++ordinal)
                if (const auto actor = Player(base, ordinal); actor && LocalPlayer(base, actor)) mine = actor;
            const auto slot = ViewSlot(packet[7]);
            if (mine && now - g_view_local[slot] >= std::chrono::seconds(3)) {
                const uint32_t event[]{0x41E948, packet[7], packet[8], packet[9], packet[10], 0, 0, 0};
                X86Context call = ctx; call.esp -= 128;
                std::memcpy(base + call.esp, event, sizeof(event));
                call.ecx = mine; story.replay = true;
                kernel::CallGuest(call, 0x216560, {call.esp});
                story.replay = false;
                g_view_remote[slot] = now;
                static unsigned applied = 0;
                if (applied++ < 64) LOGI("lan: view message %X from the host's level script, applied to this player", packet[7]);
            }
            story.received = packet[5]; story.incoming = {};
            DarkwatchOnlineEventRecord("campaign-story-applied", packet[5], packet[6], packet[7]);
            Acknowledge(ctx, base, story.received);
            return;
        }
        if (packet[6] == 0x10001 || packet[6] == 0x10002) {
            if (packet[6] == 0x10001 && g_over_wait) return;  // as above: once this phone's level is back
            if (packet[6] == 0x10001) DarkwatchOnlineCinematicSetNode(packet[7], packet[9]);
            int skipped = 2;
            if (packet[6] == 0x10002 && packet[9] && !(skipped = DarkwatchOnlineSkipRemote())) return;
            int natural = 2;
            if (packet[6] == 0x10002 && !packet[9] && !(natural = DarkwatchOnlineCinematicNaturalEnd())) return;
            if (natural != 1 && !DarkwatchOnlineCinematicApply(ctx, base, packet[6], packet[7], packet[8], skipped == 1)) return;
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
        if (remote && ctx.ecx == remote && packet[0] == kMagic && packet[1] == 2 && packet[5] == 0x1000C &&
            !std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) && packet[7] < 2) {
            const auto player = Player(base, packet[7]);
            if (player && !LocalPlayer(base, player)) story.world_want = packet[6];
            return true;
        }
        if (remote && ctx.ecx == remote && packet[0] == kMagic && packet[1] == 2 && packet[5] == 0x1000F &&
            !std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) && packet[6] < 1u << std::size(kCarried)) {
            g_carried_there = packet[6];
            return true;
        }
        if (remote && ctx.ecx == remote && packet[0] == kMagic && packet[1] == 2 && packet[5] == 0x1000E &&
            !std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) && packet[6] <= 10) {
            if (g_item_want.size() > 2048) g_item_want.clear();
            for (uint32_t k = 0; k < packet[6]; ++k) g_item_want[packet[7 + k * 2]] = packet[8 + k * 2];
            return true;
        }
        if (remote && ctx.ecx == remote && packet[0] == kMagic && packet[1] == 2 && packet[5] == 0x10009 &&
            !std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) && packet[6] <= 3) {
            for (uint32_t k = 0; k < packet[6]; ++k) {
                std::array<uint32_t, 7> e{}; std::memcpy(e.data(), packet.data() + 7 + 7 * k, 28);
                if (!Position(e.data() + 1)) continue;
                // newest first wins: drop an older entry for the same enemy still waiting
                for (auto& old : story.enemy_apply) if ((old[5] & ~1u) == (e[5] & ~1u)) old[0] = 0;
                if (story.enemy_apply.size() < 96) story.enemy_apply.push_back(e);
            }
        }
        return true;
    }
    if (size == sizeof(DamagePacket)) {
        DamagePacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        const bool place = packet[6] == 0x1001E || packet[6] == 0x100D0;
        if (remote && ctx.ecx == remote && packet[0] == kMagic && packet[1] == 2 && (packet[6] == 0x100B2 || place) &&
            !std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) && packet[21] < 2 &&
            packet[5] > story.damage_in && Position(packet.data() + (place ? 8 : 15)) && story.damage_apply.size() < 64) {
            story.damage_in = packet[5]; story.damage_apply.push_back(packet);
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
        if (!remote || ctx.ecx != remote || packet[0] != kMagic || packet[1] != 2 ||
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
        } else if (story.kill_apply.size() < 64 &&
                   std::find(story.kill_seen.begin(), story.kill_seen.end(), packet[5]) == story.kill_seen.end()) {
            story.kill_seen.push_back(packet[5]); if (story.kill_seen.size() > 256) story.kill_seen.pop_front();
            story.kill_apply.push_back(packet);
        }
        return true;
    }
    if (size == sizeof(DoorPacket)) {
        DoorPacket packet{};
        if (Span(base, data, size)) std::memcpy(packet.data(), base + data, size);
        if (!remote || ctx.ecx != remote || packet[0] != kMagic || packet[1] != 2 ||
            std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) || !packet[5] ||
            (packet[6] == 0xA ? packet[7] > 1 || !packet[24] : packet[6] == kAreaAsk ? !packet[7] || packet[7] > 0x3FF : packet[6] == kStoryChoice ? packet[7] > 2 : packet[6] == kBoxOpen ? packet[7] > 1 : packet[6] == kRestart ? !packet[7] || packet[7] > kBack : packet[6] == kTotemChoice ? packet[7] > 1 :
             packet[6] == kPickupGone ? packet[7] != 1 : packet[6] == kStoryMissing ? !packet[7] || packet[7] > 64 :
             (packet[6] != 0x116 && packet[6] != 0x117) || packet[7] > 6 || packet[24] < 0x400000 || packet[24] >= 0x460000)) {
            DarkwatchOnlineEventRecord("campaign-named-door-rejected", ctx.ecx, size, packet[6]);
        } else if (packet[5] > story.named_in && story.named_apply.size() < 128) {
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
    const bool cinematic = (packet[6] == 0x10001 || packet[9] <= 1) && !packet[10] &&
        ((packet[6] == 0x10001 && DarkwatchOnlineCinematicResource(packet[7]) && !packet[8]) ||
         (packet[6] == 0x10002 && packet[7] <= 2 && std::isfinite(seconds) && seconds >= 0 && seconds <= 60));
    if (!remote || ctx.ecx != remote || size != sizeof(packet) || packet[0] != kMagic || packet[1] != 2 ||
        std::memcmp(packet.data() + 2, story.stamp, sizeof(story.stamp)) || !packet[5] ||
        (host ? ((packet[6] || packet[7] || packet[8] || packet[9] || packet[10]) &&
                 !((packet[6] == 0x116 || packet[6] == 0x117) && packet[9] == 0xC11E && packet[7] <= 2 &&
                   packet[8] < std::size(kDoors) && !packet[10]) &&
                 !(packet[6] == 0x10005 && DarkwatchOnlineCinematicResource(packet[7]) && !packet[9] && !packet[10]) &&
                 !(packet[6] == 0x10008 && packet[7] <= 2 && packet[9] <= 1 && !packet[10])) :
          !(cinematic || (packet[6] == 0x10003 && packet[7] <= 1 && !packet[8] && !packet[9] && !packet[10] && RidingChapter(base)) ||
            (packet[6] == 0x1000B && ViewEvent(packet[7])) ||
            (packet[6] == 0x1000D && packet[7] <= 2 && packet[8] >= 1 && packet[8] <= 99 && packet[9] <= 'z') ||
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
            story.skip_in = packet[5]; story.host_skip = true; story.skip_value = packet[7]; story.skip_time = packet[8]; story.skip_pressed = packet[9];
            story.host_skip_at = Clock::now();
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
// The Lazarus fight's script (WrongTrain_B_FrenzyMode) picks at random which enemy climbs or jumps aboard next, by
// name (Reaper_Climber21a, Reaper_Jumper3a), with SpawnLayoutActor (21FC19 from 22E39A). It runs on both phones, and
// each picked its own. The host's picks are sent (0x1000D: [7] 0 climber / 1 jumper, [8] number, [9] letter,
// [10] render world) and the client, whose own picks are dropped, spawns the same ones.
namespace {
bool PickedName(const char* name, uint32_t (&pick)[3]) {
    int guard = 0; char end = 0;
    if (std::sscanf(name, "Armory_Guard%d%c", &guard, &end) == 1 && guard >= 1 && guard <= 99) {
        pick[0] = 2; pick[1] = uint32_t(guard); pick[2] = 0;  // Citadel_Launch_AA: two of its six guards
        return true;
    }
    int number = 0; char letter = 0, extra = 0;
    pick[0] = !std::strncmp(name, "Reaper_Jumper", 13);
    const int got = std::sscanf(name, pick[0] ? "Reaper_Jumper%d%c%c" : "Reaper_Climber%d%c%c", &number, &letter, &extra);
    if ((got != 1 && got != 2) || number < 1 || number > 99 || (got == 2 && (letter < 'a' || letter > 'z'))) return false;
    pick[1] = uint32_t(number); pick[2] = got == 2 ? uint32_t(letter) : 0;
    return true;
}
uint32_t SpawnPicked(const X86Context& ctx, uint8_t* base, const Packet& packet) {
    char name[32];
    std::snprintf(name, sizeof(name), packet[7] == 2 ? "Armory_Guard%u%c" : packet[7] ? "Reaper_Jumper%u%c" : "Reaper_Climber%u%c", packet[8], packet[9] ? char(packet[9]) : 0);
    const auto at = ctx.esp - 1024;
    if (ctx.esp < 4096 || !Span(base, at, 128)) return 0;
    std::memset(base + at, 0, 64); std::memcpy(base + at + 16, name, std::strlen(name) + 1);
    X86Context call = ctx; call.esp = at - 64; call.ecx = at;
    kernel::CallGuest(call, 0x138FA, {at + 16});
    call = ctx; call.esp = at - 64;
    const auto layout = kernel::CallGuest(call, 0x26366, {});
    call = ctx; call.esp = at - 64; call.ecx = layout;
    const auto actor = layout ? kernel::CallGuest(call, 0x21FC19, {at, packet[10], 1, 3}) : 0;
    call = ctx; call.esp = at - 64; call.ecx = at;
    kernel::CallGuest(call, 0x11C1A, {});
    static unsigned noted = 0;
    if (noted++ < 64) LOGI("lan: the host's script brings in %s: %s", name, actor ? "spawned here too" : "not spawned here");
    return actor;
}
}
// debug: who shows, hides or resets the HUD's blood bar (the element at HUD +6C, +F0)
namespace { void BloodBarNote(const uint8_t* base, const X86Context& ctx, const char* what) {
    if constexpr (!kDebugTools) return;
    static unsigned noted = 0;
    if (noted++ >= 300) return;
    const auto group = Word(base, uint64_t(ctx.ecx) + 0x6C), bar = group ? Word(base, uint64_t(group) + 0xF0) : 0;
    LOGI("coop: blood bar %s hud %08X bar %08X shown %d from %06X %06X %06X", what, ctx.ecx, bar,
         bar && Span(base, bar, 0x30) ? int(base[bar + 0x2F]) : -1, Word(base, ctx.esp), Word(base, uint64_t(ctx.esp) + 4),
         Word(base, uint64_t(ctx.esp) + 8));
} }
X86_EXTERN_FUNC(__imp__sub_000D7652);
X86_FUNC(sub_000D7652) { BloodBarNote(base, ctx, "show"); __imp__sub_000D7652(ctx, base); }
X86_EXTERN_FUNC(__imp__sub_000D765F);
X86_FUNC(sub_000D765F) { BloodBarNote(base, ctx, "hide"); __imp__sub_000D765F(ctx, base); }
X86_EXTERN_FUNC(__imp__sub_000DA8C2);
X86_FUNC(sub_000DA8C2) { BloodBarNote(base, ctx, "HUD reset"); __imp__sub_000DA8C2(ctx, base); }
X86_EXTERN_FUNC(__imp__sub_00215932);
X86_FUNC(sub_00215932) {
    if (Word(base, ctx.esp) == 0x22E43E) {
        const auto actor = Word(base, uint64_t(ctx.esp) + 4);
        char type[32], name[32]; uint32_t remote = 0; bool host = false;
        if (Span(base, actor, 0x60) && CopyName(base, Word(base, actor + 0x50), type) && CopyName(base, Word(base, actor + 0x54), name) && name[0] &&
            std::strstr(type, "Pickup") && DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host) && !host) {
            LOGI("lan: script removes %s, told to the host", name);
            ChoiceSend(kPickupGone, type, name, 1);
        }
    }
    __imp__sub_00215932(ctx, base);
}
X86_EXTERN_FUNC(__imp__sub_0021FC19);
X86_FUNC(sub_0021FC19) {
    uint32_t remote = 0, pick[3]{}; bool host = false; char name[32];
    const auto world = Word(base, uint64_t(ctx.esp) + 8);
    const bool picked = Word(base, ctx.esp) == 0x22E39F && CopyName(base, Word(base, Word(base, uint64_t(ctx.esp) + 4)), name) &&
        PickedName(name, pick) && DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host);
    if (picked && !host) { ctx.eax = 0; ctx.esp += 4 + 0x10; return; }
    // A steam wagon is one of the few things with a network object of its own: made by the script on both phones, each
    // also got the other's, and the two in one place threw each other over (M08_Regulator). The host's serves both.
    if (!picked && Word(base, ctx.esp) == 0x22E39F && CopyName(base, Word(base, Word(base, uint64_t(ctx.esp) + 4)), name) &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        const bool wagon = !std::strncmp(name, "SteamWagon", 10);
        static unsigned told = 0;
        if (told++ < 200) LOGI("lan: script brings in %s%s", name, wagon && !host ? ": left to the host's" : "");
        if (wagon && !host) { ctx.eax = 0; ctx.esp += 4 + 0x10; return; }
    }
    __imp__sub_0021FC19(ctx, base);
    if (picked && ctx.eax) {
        auto packet = Message(0, 0x1000D, pick[0]);
        packet[8] = pick[1]; packet[9] = pick[2]; packet[10] = world;
        Queue(packet);
    }
}
X86_EXTERN_FUNC(__imp__sub_00249DE1);
X86_FUNC(sub_00249DE1) {
    const auto part = ctx.ecx, actor = Word(base, uint64_t(part) + 0xC), making = Word(base, 0x4B8DC4), back = Word(base, ctx.esp);
    __imp__sub_00249DE1(ctx, base);
    static unsigned noted = 0;
    char type[32] = "?";
    if (kDebugTools && Span(base, part, 0x24) && Lying(base, actor) && noted++ < 300) {
        CopyName(base, Word(base, actor + 0x50), type);
        LOGI("coop: net made %s %08X part %08X object %08X arriving %08X from %06X flags %08X", type, actor, part, Word(base, part + 0x1C),
             making, back, Word(base, part + 0x18));
    }
}
X86_EXTERN_FUNC(__imp__sub_00249DDC);
X86_FUNC(sub_00249DDC) {
    const auto part = ctx.ecx, actor = Word(base, uint64_t(part) + 0xC), object = Word(base, uint64_t(part) + 0x1C), back = Word(base, ctx.esp);
    static unsigned noted = 0;
    char type[32] = "?";
    if (kDebugTools && object && Lying(base, actor) && noted++ < 300) {
        CopyName(base, Word(base, actor + 0x50), type);
        LOGI("coop: net lost %s %08X object %08X (%08X) from %06X", type, actor, object, Word(base, uint64_t(object) + 0x2C), back);
    }
    __imp__sub_00249DDC(ctx, base);
}
X86_EXTERN_FUNC(__imp__sub_0024A9D1);
X86_FUNC(sub_0024A9D1) {
    const auto object = ctx.ecx, back = Word(base, ctx.esp);
    __imp__sub_0024A9D1(ctx, base);
    static unsigned noted = 0;
    if (kDebugTools && Span(base, object, 0x70) && noted++ < 400)
        LOGI("coop: net object %08X owner %08X id %04X/%08X arrives from %06X: actor %08X", Word(base, object + 0x2C),
             Word(base, object + 0xC), Word(base, object + 0x44) & 0xFFFF, Word(base, object + 0x48), back, Word(base, object + 0x68));
}
// The weapon an armed enemy lets go of when it dies (health component in ecx: +C its actor, +106 already done): as
// with the orb below, the phone that killed it drops it for both.
X86_EXTERN_FUNC(__imp__sub_000AC4A7);
X86_FUNC(sub_000AC4A7) {
    const auto it = g_dropped_there.find(Word(base, uint64_t(ctx.ecx) + 0xC));
    // +1C: what it leaves (m_spawnActorOnDeath). A weapon or pickup is a network object the other phone's drop brings
    // here; what remains of a broken thing (M09_A's pillar stumps) is each phone's own
    char leaves[32] = "";
    const bool thing = it != g_dropped_there.end() && CopyName(base, Word(base, uint64_t(ctx.ecx) + 0x1C), leaves) &&
        std::strncmp(leaves, "Dropped", 7) && !std::strstr(leaves, "Pickup");
    if (thing) {
        static unsigned told = 0;
        if (told++ < 32) LOGI("lan: %s is left here too", leaves);
    }
    if (!thing && it != g_dropped_there.end() && Clock::now() - it->second < std::chrono::seconds(60) && Span(base, ctx.ecx, 0x108) &&
        DarkwatchOnlineCampaignReady(ctx, base)) {
        base[ctx.ecx + 0x106] = 1;
        static unsigned noted = 0;
        if (noted++ < 64) LOGI("lan: an enemy's weapon was dropped on the other phone, no second one here");
        ctx.esp += 4;
        return;
    }
    __imp__sub_000AC4A7(ctx, base);
}
// The orb an enemy's body leaves (component in ecx, its actor at +C; the message's +C = done).
X86_EXTERN_FUNC(__imp__sub_000AAE13);
X86_FUNC(sub_000AAE13) {
    const auto body = Word(base, uint64_t(ctx.ecx) + 0xC), message = Word(base, uint64_t(ctx.esp) + 4);
    const auto it = g_dropped_there.find(body);
    if (it != g_dropped_there.end()) {
        const bool fresh = Clock::now() - it->second < std::chrono::seconds(60);
        g_dropped_there.erase(it);
        if (fresh && Span(base, message, 0x10) && DarkwatchOnlineCampaignReady(ctx, base)) {
            const uint32_t done = 1; std::memcpy(base + message + 0xC, &done, 4);
            static unsigned noted = 0;
            if (noted++ < 64) { char t[32] = "?"; CopyName(base, Word(base, body + 0x54), t); LOGI("lan: %s left its orb on the other phone, no second one here", t); }
            ctx.esp += 8;
            return;
        }
    }
    __imp__sub_000AAE13(ctx, base);
}
// A gatling gun or a cannon has a network object, the host's: on the client the AI's gunner was refused the seat (the
// queries 24A000/24A091/24A0D8 of 249F68/24A03C: "is it yours") and the host's updates (8D276), which can only name a
// player as its user, emptied it. The client seats its own copy of the gunner, and keeps it there while it lives.
namespace {
struct Seat { uint32_t turret = 0, npc = 0; Clock::time_point at{}; };
std::vector<Seat> g_seats;
uint32_t Turret(const uint8_t* base, uint32_t actor) {
    for (const uint32_t type : {0x41E7A8u, 0x41E718u, 0x41E868u})
        if (const auto part = Component(base, actor, type, 0x230)) return part;
    return 0;
}
void SeatsClear() { g_seats.clear(); }
// also while the level loads, when the guns make their gunners and the campaign is not "ready" yet
bool Guest(const X86Context& ctx, uint8_t* base) {
    if (!DarkwatchOnlineCharacterWireEnabled(ctx, base)) return false;
    X86Context call = ctx;
    return (kernel::CallGuest(call, 0x186A30, {}) & 255) == 2;
}
bool SeatQuery(const uint8_t* base, uint32_t from, uint32_t asked) {
    if (g_seats.empty() || (from != 0x24A005 && from != 0x24A096 && from != 0x24A0DD)) return false;
    for (const auto& seat : g_seats)
        if ((asked == seat.turret || asked == seat.npc) && Clock::now() - seat.at < std::chrono::seconds(5) && !(Word(base, uint64_t(seat.npc) + 0x90) & 2)) return true;
    return false;
}
}
X86_EXTERN_FUNC(__imp__sub_0008D276);
X86_FUNC(sub_0008D276) {
    const auto part = ctx.ecx, user = Word(base, uint64_t(part) + 0x120);
    const X86Context before = ctx;
    __imp__sub_0008D276(ctx, base);
    if (!user || Word(base, uint64_t(part) + 0x120) || !Guest(before, base) || user == Player(base, 0) || user == Player(base, 1) ||
        before.esp < 1024 || !Span(base, uint64_t(before.esp) - 1024, 1024) || !Span(base, user, 0x9C) ||
        base[uint64_t(user) + 0x5E] || (Word(base, uint64_t(user) + 0x90) & 2)) return;
    // a counted reference, as 8DF34 stores it
    const auto at = before.esp - 512;
    X86Context call = before; call.esp = at - 64; call.ecx = user;
    const auto reference = kernel::CallGuest(call, 0x216743, {at});
    call = before; call.esp = at - 64; call.ecx = part + 0x120;
    kernel::CallGuest(call, 0xF70C3, {reference});
    if (const auto held = Word(base, uint64_t(at) + 4)) {
        call = before; call.esp = at - 64; call.ecx = held;
        kernel::CallGuest(call, 0x1CA04, {at});
    }
}
namespace { void PointMessage(const X86Context& ctx, const uint8_t* base, uint32_t event, uint32_t message); }
// The pause menu opens and closes. Its page (made at EFF2F) is of the kind that stops the game, 3, only with no online
// session; in a LAN campaign it is made that kind too, as in split screen, and the other phone is told (BoxTick).
X86_FUNC(sub_000F00DA) {
    const auto page = ctx.ecx;
    if (DarkwatchOnlineCampaignReady(ctx, base) && Span(base, page, 0x120)) {
        const uint32_t stops = 3; std::memcpy(base + page + 0x3C, &stops, 4);
        g_pause_menu = true;
    }
    __imp__sub_000F00DA(ctx, base);
}
X86_FUNC(sub_000C3D10) {
    g_over_running = DarkwatchOnlineCampaignReady(ctx, base);
    if (g_over_running) { g_over_at = Clock::now(); g_over_asked = 0; }
    __imp__sub_000C3D10(ctx, base);
    // the scenes of the try before are gone with it: left as seen, the opening one of M02 did not play again and its end
    // never put the second player on the horse
    if (g_over_running) DarkwatchOnlineCinematicReset();
    g_over_running = false;
}
// "Yes" to the pause menu's restart: closes the menu and asks for the area to start over
X86_FUNC(sub_000F5E7B) {
    const bool lan = DarkwatchOnlineCampaignReady(ctx, base);
    __imp__sub_000F5E7B(ctx, base);
    const uint32_t game = Word(base, 0x4AC9A0);
    if (!lan || !Span(base, game, 0x40)) return;
    base[game + 0x34] = 0;
    g_box_said.clear();  // starting over closes the other's box too
    ChoiceSend(kRestart, "Restart", "Restart", kFromStart); g_over_asked = kFromStart;
}
// Who stands on the place where one comes back (CCA2D looks around it, CC96E says who does not count: a dead partner).
// Over LAN the body of the partner's copy stays where they got on a horse, while the copy rides away: in M02 that is the
// spawn point itself, and the client who died in the chase was told "spawn point blocked" for good. The partner counts
// only where they are seen.
float g_spawn_place[3]{};
X86_FUNC(sub_000CCA2D) {
    const auto place = Word(base, uint64_t(ctx.esp) + 4);
    if (Span(base, place, 12)) std::memcpy(g_spawn_place, base + place, 12);
    __imp__sub_000CCA2D(ctx, base);
}
X86_FUNC(sub_000CC96E) {
    const auto actor = Word(base, uint64_t(ctx.esp) + 4);
    if (actor && DarkwatchOnlineCampaignReady(ctx, base) && (actor == Player(base, 0) || actor == Player(base, 1)) &&
        !LocalPlayer(base, actor) && Span(base, actor + 0x40, 12)) {
        float at[3]; std::memcpy(at, base + actor + 0x40, 12);
        const float x = at[0] - g_spawn_place[0], y = at[1] - g_spawn_place[1], z = at[2] - g_spawn_place[2];
        if (x * x + y * y + z * z > 9.0f) {
            static unsigned noted = 0;
            if (noted++ < 16) LOGI("lan: the other player's body left on the spawn point does not block it");
            ctx.eax = (ctx.eax & ~255u) | 1; ctx.esp += 4; return;
        }
    }
    __imp__sub_000CC96E(ctx, base);
}
X86_FUNC(sub_000C3BEC) {
    if (g_over_running) { g_over_wait = true; ctx.esp += 4; return; }  // OverTick
    __imp__sub_000C3BEC(ctx, base);
}
X86_FUNC(sub_000F017C) {
    g_pause_menu = false;
    __imp__sub_000F017C(ctx, base);
}
namespace { uint32_t g_ridden_pose = 0; }  // the name "HORSE" as the game keeps it, from this phone's own mount

X86_FUNC(sub_00216560) {
    if (!story.replay) DarkwatchCoopTraceMessage(ctx, base);
    const auto message = Word(base, uint64_t(ctx.esp) + 4), event = Word(base, uint64_t(message) + 4);
    if (!ctx.ecx) {
        // a message to no actor closes the game: an actor the level or a scene names is not on this phone
        static unsigned noted = 0;
        if (noted++ < 64) LOGI("lan: message %X to no actor from %06X dropped", event, Word(base, ctx.esp));
        ctx.esp += 8;
        return;
    }
    if (event == 0x5E && Word(base, ctx.esp) == 0x213264 && RidingChapter(base) &&
        (NamedActor(base, ctx.ecx, "Horse", HorseName(base, 0)) || NamedActor(base, ctx.ecx, "Horse", HorseName(base, 1)))) {
        char pose[32]{};
        if (CopyName(base, Word(base, message + 8), pose) && !std::strcmp(pose, "HORSE")) g_ridden_pose = Word(base, message + 8);
    }
    // The other player's copy, killed in the saddle, must not go limp (0x12): on that player's own phone the fall and the dragging are
    // an animation (started in 216560 below), and a limp body hides it and stays over the saddle.
    if (event == 0x12 && Word(base, ctx.esp) == 0xAD980 && RidingChapter(base) && TwoPlayers(base) &&
        (ctx.ecx == Player(base, 0) || ctx.ecx == Player(base, 1)) && !LocalPlayer(base, ctx.ecx)) {
        const auto movement = Component(base, ctx.ecx, 0x41F878, 0x320);
        const auto horse = movement ? Word(base, movement + 0x180) : 0;
        if (horse && (NamedActor(base, horse, "Horse", HorseName(base, 0)) || NamedActor(base, horse, "Horse", HorseName(base, 1)))) {
            ctx.esp += 8;
            return;
        }
    }
    // debug: everything that hurts this phone's player: caller, the message's words (floats too) and the actors among them
    if (kDebugTools && (event == 0xB2 || event == 0x136) && ctx.ecx == TracePlayer(base, 0) && Span(base, message, 0x44)) {
        static unsigned noted = 0;
        if (noted++ < 600) {
            std::string words;
            for (unsigned i = 2; i < 17; ++i) {
                const auto v = Word(base, message + i * 4); float f; std::memcpy(&f, &v, 4); char one[96];
                char type[32] = "", nm[32] = "";
                if (Span(base, v, 0x9C) && Span(base, Word(base, v + 0x50), 4)) { CopyName(base, Word(base, v + 0x50), type); CopyName(base, Word(base, v + 0x54), nm); }
                if (type[0] > 32) std::snprintf(one, sizeof(one), " %u=%s/%s", i, type, nm);
                else if (std::fabs(f) > 1e-4f && std::fabs(f) < 1e5f) std::snprintf(one, sizeof(one), " %u=%.2f", i, f);
                else std::snprintf(one, sizeof(one), " %u=%X", i, v);
                words += one;
            }
            LOGI("hurt: %X from %06X%s", event, Word(base, ctx.esp), words.c_str());
        }
    }
    if (kDebugTools && g_debug_god && (event == 0xB2 || event == 0x136) && ctx.ecx && ctx.ecx == TracePlayer(base, 0)) {
        ctx.esp += 8;
        return;
    }
    if (event == 0x139) DarkwatchOnlinePrepareNpcDeath(ctx, base);
    if (kDebugTools && (event == 0x139 || event == 0x116)) PointMessage(ctx, base, event, message);
    // debug: every change of a rune's count (18F), on whichever item it lands
    if (kDebugTools && event == 0x18F && Span(base, ctx.ecx, 0x9C) && Span(base, message, 16)) {
        static unsigned noted = 0; char t[32] = "?"; CopyName(base, Word(base, ctx.ecx + 0x50), t);
        if (noted++ < 300) LOGI("coop: item count %s %08X set to %08X %08X from %06X", t, ctx.ecx, Word(base, message + 8),
                                Word(base, message + 12), Word(base, ctx.esp));
    }
    if ((event == 0x1E || event == 0x1F) && !story.replay && DashMove(Word(base, ctx.esp)) && Span(base, ctx.ecx, 0x9C)) {
        uint32_t remote_peer = 0; bool is_host = false;
        if (DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote_peer, is_host)) {
            if (g_dashers.size() > 64) g_dashers.clear();
            g_dashers[ctx.ecx] = NameHash(base, ctx.ecx);
            if (!is_host) { ctx.esp += 8; return; }
        }
    }
    if (ViewEvent(event) && Word(base, ctx.esp) == 0x8F1EB && ctx.ecx && Span(base, message, 24) &&
        Word(base, message) == 0x41E948 && (ctx.ecx == Player(base, 0) || ctx.ecx == Player(base, 1))) {
        uint32_t remote_peer = 0; bool is_host = false;
        const auto now = Clock::now();
        if (!story.replay && !LocalPlayer(base, ctx.ecx) && DarkwatchOnlineCampaignReady(ctx, base) &&
            Context(ctx, base, remote_peer, is_host) && is_host) {
            auto packet = Message(0, 0x1000B, event);
            packet[8] = Word(base, message + 8); packet[9] = Word(base, message + 12); packet[10] = Word(base, message + 16);
            Queue(packet);
            static unsigned sent = 0;
            if (sent++ < 64) LOGI("lan: view message %X from a level script to the other player's copy: sent on", event);
        } else if (!story.replay && LocalPlayer(base, ctx.ecx)) {
            // the client's own script did it too, after the host's copy arrived: once is enough
            if (now - g_view_remote[ViewSlot(event)] < std::chrono::seconds(3)) { ctx.esp += 8; return; }
            g_view_local[ViewSlot(event)] = now;
        }
    }
    // android: a level script's button map push (32, SendMsg PushLogicalButtonMap at 08F1EB) and pop (35,
    // PopButtonMap at 1ED33A) on a player. In a LAN campaign the script that pushes can run on one phone only
    // (WrongTrain_B_ActiveViewBegin runs on the host) while the one that pops runs on both (it sits in the scene
    // both play): the client then popped its own default map and froze. A pop with no script push on that player
    // here is dropped.
    if ((event == 0x32 || event == 0x35) && ctx.ecx && Span(base, message, 8) && Word(base, message) == 0x41E948 &&
        (ctx.ecx == TracePlayer(base, 0) || ctx.ecx == TracePlayer(base, 1))) {
        static std::map<uint32_t, int> pushed;
        const auto from = Word(base, ctx.esp);
        if (event == 0x32 && from == 0x8F1EB) ++pushed[ctx.ecx];
        if (event == 0x35 && from == 0x1ED33A) {
            int& count = pushed[ctx.ecx];
            if (count > 0) --count;
            else if (DarkwatchOnlineCampaignReady(ctx, base)) {
                LOGI("lan: a level script pops a button map it never pushed on this phone: dropped");
                DarkwatchOnlineEventRecord("campaign-buttonmap-pop-dropped", ctx.ecx, from, 0);
                ctx.esp += 8;
                return;
            }
        }
    }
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
    // M19's level script puts the two players on Horse_1 and Horse_2; on the client it names them the other way round, and
    // it asks while the level loads. There MountTick puts the second player on Horse_2, and the riding packets the first
    if (!story.replay && event == 0x116 && TrainRide(base) && Word(base, ctx.esp) == 0x8F1EB && Span(base, message, 12) &&
        (NamedActor(base, ctx.ecx, "Horse", "Horse_1") || NamedActor(base, ctx.ecx, "Horse", "Horse_2")) && Guest(ctx, base)) {
        g_mount_until = Clock::now() + std::chrono::seconds(60);
        LOGI("lan: the script's horse kept for the second player");
        ctx.esp += 8; return;
    }
    // Each player leaves the opening scene in their own time: the one still in it was put on the horse by the host's word,
    // and the script at the end of their own copy then asked again, which takes a rider off the horse
    if (!story.replay && event == 0x116 && RidingChapter(base) && Word(base, ctx.esp) == 0x8F1EB && Span(base, message, 12) &&
        DarkwatchOnlineCharacterWireEnabled(ctx, base)) {
        const auto movement = Component(base, Word(base, message + 8), 0x41F878, 0x320);
        if (movement && ctx.ecx && Word(base, movement + 0x180) == ctx.ecx) {
            LOGI("lan: the script puts a player on the horse they already ride: left as it is");
            ctx.esp += 8; return;
        }
    }
    if (!story.replay && event == 0x116 && RidingChapter(base) && !TrainRide(base) &&
        Span(base, message, 12) && Word(base, message) == 0x41E948 &&
        Context(ctx, base, remote, host) && host) {
        const auto player = Word(base, message + 8);
        for (unsigned ordinal = 0; ordinal < 2; ++ordinal) {
            if (player && player == Player(base, ordinal) && !LocalPlayer(base, player) &&
                NamedActor(base, ctx.ecx, "Horse", HorseName(base, ordinal))) {
                // the game asks twice in the same frame: one message is enough
                bool waiting = false;
                for (const auto& packet : story.pending) waiting = waiting || (packet[6] == 0x10003 && packet[7] == ordinal);
                if (!waiting) Queue(Message(0, 0x10003, ordinal));
            }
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
    // item 4: the other player's copy here shoots props with an aim a little off, breaking the wrong bottle;
    // its owner sends the exact hit (the damage packet below), so this copy's own hit on a prop is dropped
    if (event == 0xB2 && !story.replay && Word(base, ctx.esp) == 0x65264 && Span(base, message, 0x48) &&
        Word(base, message) == 0x41E948 && Breakable(base, ctx.ecx) && DarkwatchOnlineCampaignReady(ctx, base)) {
        const auto attacker = Word(base, message + 8);
        if (attacker && (attacker == Player(base, 0) || attacker == Player(base, 1)) && !LocalPlayer(base, attacker)) {
            static unsigned dropped = 0;
            if (dropped++ < 32) { char t[32] = "?"; CopyName(base, Word(base, ctx.ecx + 0x50), t);
                LOGI("lan: the other player's copy hit %s here, left to the other player's packet", t); }
            ctx.esp += 8;
            return;
        }
    }
    if (event == 0xB2 && !story.replay && Word(base, ctx.esp) == 0x65264 && Span(base, message, 0x48) &&
        Word(base, message) == 0x41E948 && Damageable(base, ctx.ecx) && DarkwatchOnlineCampaignReady(ctx, base) &&
        Context(ctx, base, remote, host)) {
        const auto attacker = Word(base, message + 8);
        for (uint32_t ordinal = 0; ordinal < 2; ++ordinal) {
            if (!attacker || attacker != Player(base, ordinal) || !LocalPlayer(base, attacker)) continue;
            if (g_shot.size() > 512) g_shot.clear();
            g_shot[ctx.ecx] = Clock::now();
            DamagePacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = ++story.damage_seq; packet[6] = 0x100B2; packet[7] = NameHash(base, ctx.ecx);
            packet[8] = Word(base, message + 12);
            std::memcpy(packet.data() + 9, base + message + 4 * 6, 12 * 4);
            packet[21] = ordinal;
            if (packet[7] && story.damage_out.size() < 64) {
                story.damage_out.push_back(packet);
                if (Breakable(base, ctx.ecx)) {
                    // its resting place goes out once it settles; a new shot restarts the wait and is the one named
                    const auto now = Clock::now(), due = now + std::chrono::milliseconds(12000);
                    auto watch = std::find_if(story.prop_watch.begin(), story.prop_watch.end(),
                                              [&](const Story::PropWatch& w) { return w.actor == ctx.ecx; });
                    if (watch != story.prop_watch.end()) { watch->seq = packet[5]; watch->due = due; watch->still = now; }
                    else if (story.prop_watch.size() < 32) {
                        Story::PropWatch w{ctx.ecx, packet[5], due, now, {}};
                        std::memcpy(w.at, base + ctx.ecx + 0x40, 12);
                        story.prop_watch.push_back(w);
                    }
                }
            }
            static unsigned noted = 0;
            if (noted++ < 64) { char n[32] = "?"; if (!CopyName(base, Word(base, ctx.ecx + 0x54), n) || !n[0]) CopyName(base, Word(base, ctx.ecx + 0x50), n);
                LOGI("lan: hit %s here, sent to the other player", n); }
        }
    }
    const auto door = event == 0x116 || event == 0x117 ? Door(base, ctx.ecx) : ~0u;
    if (event == 0xA && !story.replay && Span(base, ctx.ecx, 0x9C) && Span(base, message, 12) &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        char type[32], name[32];
        if (CopyName(base, Word(base, ctx.ecx + 0x50), type) && CopyName(base, Word(base, ctx.ecx + 0x54), name) && name[0]) {
            const bool on = (Word(base, message + 8) & 0xFF) != 0;
            auto& step = g_switches[std::string(type) + '|' + name];
            const bool change = !step.mine || step.mine_on != on;
            if (change) { ++step.mine; step.mine_on = on; }
            // a step the other phone's script took already: done here when it came. One that differs from where the
            // other phone left it long ago is this level's script starting over (a respawn), not the echo of it
            // One of the same number that said the opposite is no echo either: the "on" of M09_C's second lever ran on the
            // host's phone only, and the "off" of the third, the client's first step, was taken for it: its reapers never ended
            if (step.mine <= step.theirs && (step.theirs_on == on ||
                                             (step.Was(step.mine, on) && Clock::now() - step.heard < std::chrono::seconds(120)))) {
                if (!step.Was(step.mine, on)) step.mine = step.theirs;
                static unsigned skipped = 0;
                if (skipped++ < 128) LOGI("lan: generator %s switched %s by this phone's script: done with the other's (step %u of %u)",
                                          name, on ? "on" : "off", step.mine, step.theirs);
                ctx.esp += 8;
                return;
            }
            if (step.mine <= step.theirs) step.mine = step.theirs + 1;
            if (change) {
                DoorPacket packet{};
                packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
                packet[5] = ++story.named_seq; packet[6] = 0xA; packet[7] = on; packet[24] = step.mine;
                std::memcpy(packet.data() + 8, type, 32); std::memcpy(packet.data() + 16, name, 32);
                if (story.named_out.size() < 128) { story.named_out.push_back(packet); if (!story.named_sends) story.named_sends = 4; }
                static unsigned noted = 0;
                if (noted++ < 256) LOGI("lan: generator %s switched %s by a script here (step %u), sent to the other player", name, on ? "on" : "off", step.mine);
            }
        }
    }
    if (event == 0x139 && !story.replay && Span(base, ctx.ecx, 0x9C) && ctx.ecx != Player(base, 0) &&
        ctx.ecx != Player(base, 1) && DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        // android: an enemy died here ("WeAreDead"): kill the same one on the other phone
        char type[32], name[32];
        if (CopyName(base, Word(base, ctx.ecx + 0x50), type) && CopyName(base, Word(base, ctx.ecx + 0x54), name) &&
            // a door goes by its own messages; a character named after one is still an enemy (M05's Reaper_After_Door02)
            // the wooden ones break: M08's DummyGate is its wave's counter, one point for each enemy killed, and each phone
            // counted its own; the host's never got to zero, so its last two Marks of Evil stayed out of reach
            (!std::strncmp(type, "Door_wood", 9) || !std::strstr(type, "Door")) && (!std::strstr(name, "Door") || Component(base, ctx.ecx, 0x4432DC, 0x24) ||
                                           Component(base, ctx.ecx, 0x41F878, 0x320)) &&
            // M20's cannonballs fall on both phones, and each one's own ball sets off the charge where it lands; the script
            // puts a new one there a second later under the same name, which the other phone's word then blew up as well
            !(std::strstr(name, "annonball") && !std::strcmp(type, "DetPak"))) {
            KillPacket packet{};
            packet[0] = kMagic; packet[1] = 2; std::memcpy(packet.data() + 2, story.stamp, sizeof(story.stamp));
            packet[5] = ++story.kill_seq; packet[6] = 0x138; packet[7] = ctx.ecx;
            std::memcpy(packet.data() + 8, base + ctx.ecx + 0x40, 12);
            std::memcpy(packet.data() + 11, type, 32); std::memcpy(packet.data() + 19, name, 32);
            if (Position(packet.data() + 8) && story.kill_out.size() < 64) {
                story.kill_out.push_back({packet, 3, {}});
                static unsigned noted = 0;
                if (noted++ < 1000) LOGI("lan: enemy %s (%s) died here, sent to the other player", name, type);
            }
        }
    }
    if (event == 0x116 && !story.replay && Span(base, ctx.ecx, 0x9C) && Span(base, message, 12) &&
        Word(base, message + 8) && Word(base, message + 8) == DarkwatchOnlineLocalPlayer(base) &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        char type[32], name[32];
        if (CopyName(base, Word(base, ctx.ecx + 0x50), type) && !std::strcmp(type, "ScourgeTotem") &&
            CopyName(base, Word(base, ctx.ecx + 0x54), name)) g_totem_here = name;
    }
    if ((event == 0x116 || event == 0x117) && !story.replay && Span(base, ctx.ecx, 0x9C) &&
        Span(base, message, 12) && Word(base, message) >= 0x400000 && Word(base, message) < 0x460000 &&
        DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        // android: the user wants both phones' actions the same: any door opened or shut here is shut or opened
        // there, found by its name (TrainDoor2_*, AnimatedDoor_*, Door_EntryCar ...)
        char type[32], name[32];
        if (CopyName(base, Word(base, ctx.ecx + 0x50), type) && CopyName(base, Word(base, ctx.ecx + 0x54), name) &&
            Worked(type, name)) {
            auto value = Word(base, message + 8);
            if (event == 0x116) value = (value && value == Player(base, 0) ? 0 : value && value == Player(base, 1) ? 1 : 2) +
                                        (Word(base, ctx.esp) == 0x8F1EB || !value ? 0 : 4);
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
            if (event == 0x116 && value >= 4) g_pressed[name] = Clock::now();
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
    const uint32_t trigger_query_ret = Word(base, ctx.esp), asked = ctx.ecx;
    if (event == 0x116 && Span(base, message, 12)) {
        const auto user = Word(base, message + 8);
        if (user && user != Player(base, 0) && user != Player(base, 1) && Turret(base, asked) && Guest(ctx, base)) {
            std::erase_if(g_seats, [&](const Seat& s) { return s.turret == asked || Clock::now() - s.at > std::chrono::seconds(10); });
            g_seats.push_back({asked, user, Clock::now()});
            LOGI("lan: an AI gunner takes a gun here");
        }
    }
    const bool seated = event == 0x24 && !g_seats.empty() && SeatQuery(base, trigger_query_ret, asked);
    __imp__sub_00216560(ctx, base);
    if (event == 0x18E && (asked == Player(base, 0) || asked == Player(base, 1)) && asked) CarriedAnswer(base, asked, message);
    // The body hangs from a bone of the horse, and it is the horse's half of the same animation that takes that bone to the ground. The
    // player's own phone gives the animation (0x48) to both; over the network it comes for the player only.
    if (event == 0x48 && asked && RidingChapter(base) && TwoPlayers(base) && (asked == Player(base, 0) || asked == Player(base, 1)) &&
        !LocalPlayer(base, asked) && Span(base, message, 24) && ctx.esp >= 1024) {
        char played[32]{};
        const auto movement = Component(base, asked, 0x41F878, 0x320);
        const auto horse = movement ? Word(base, movement + 0x180) : 0;
        if (CopyName(base, Word(base, message + 8), played) && (std::strstr(played, "_HORSE_DIE") || std::strstr(played, "_HORSE_DRAG")) &&
            horse && (NamedActor(base, horse, "Horse", HorseName(base, 0)) || NamedActor(base, horse, "Horse", HorseName(base, 1)))) {
            // a message of its own, built as 213511 does: playing it uses up the reference to the rider that it carries
            const uint32_t at = (ctx.esp - 512) & ~15u, token = at + 0x40, ref = at - 64;
            std::array<uint8_t, 160> saved; std::memcpy(saved.data(), base + at - 80, saved.size());
            const uint32_t name = Word(base, message + 8); std::memcpy(base + token, &name, 4);
            X86Context call = ctx; call.esp = at - 128;
            const auto seat = Component(base, horse, 0x41DA58, 0x1D4);
            if (std::strstr(played, "_HORSE_DIE") && seat && Word(base, seat + 0x3C) == asked) {
                // the state the horse gets when a player of this phone mounts it, and a copy's horse does not: without it the
                // horse refuses the animation
                if (g_ridden_pose) {
                    const uint32_t pose[3]{0x41E948, 0x5E, g_ridden_pose};
                    std::memcpy(base + at, pose, sizeof(pose));
                    call.ecx = horse; kernel::CallGuest(call, 0x216560, {at});
                }
                // then the throw (76F6D, what 1F0 does on the dead player's phone less the fade of the screen): after the
                // animation it would stop it
                const bool replay = story.replay; story.replay = true;
                call.ecx = seat; kernel::CallGuest(call, 0x76F6D, {});
                story.replay = replay;
                LOGI("lan: the other player died on the horse: dragged here too");
            }
            call.ecx = asked;
            kernel::CallGuest(call, 0x216743, {ref});
            std::memcpy(base + ref - 4, &token, 4);
            call.esp = ref - 4; call.ecx = at;
            kernel::CallGuest(call, 0xA8060, {});
            call.esp = at - 128; call.ecx = horse;
            kernel::CallGuest(call, 0x216560, {at});
            call.ecx = at; kernel::CallGuest(call, 0xA1296, {});
            std::memcpy(base + at - 80, saved.data(), saved.size());
        }
    }
    if (seated && Span(base, message, 20)) { const uint32_t yes = 1; std::memcpy(base + message + 8, &yes, 4); std::memcpy(base + message + 12, &yes, 4); }
    // item 5 (debug): the reticle asks its target for its team (0x10D, answer at +8); log what players answer
    if (kDebugTools && event == 0x10D && Span(base, message, 12) && (asked == Player(base, 0) || asked == Player(base, 1))) {
        static unsigned told = 0;
        if (told++ < 24) LOGI("coop: team of %s (%s) is %d, asked from %06X", asked == Player(base, 0) ? "P1" : "P2",
                              LocalPlayer(base, asked) ? "local" : "remote", int(Word(base, message + 8)), trigger_query_ret);
    }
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
            (NamedActor(base, horse, "Horse", HorseName(base, 0)) || NamedActor(base, horse, "Horse", HorseName(base, 1)))) {
            if (Word(base, ctx.esp) == 0x9CE10 && story.riding[8] && NamedActor(base, horse, "Horse", HorseName(base, story.riding[8] - 1))) {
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
        story.riding[8] && story.riding[5] && story.riding_applied &&
        Component(base, horse, 0x41DA58, 0x1D4) == component &&
        NamedActor(base, horse, "Horse", HorseName(base, story.riding[8] - 1))) {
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

// ---- android: item 5, the partner's green reticle and cross in a LAN campaign (see also C244F in
// online_session_probe.cpp, which answers co-op for the HUD's teammate element, its teammate test and the
// FriendlyTeam cross). The element also has a multiplayer radar (+150, PlayerBlip, on when [game]+0C says online):
// local co-op has none, and in a LAN campaign it only drew a stray green dot in a corner, so it is turned off.
X86_EXTERN_FUNC(__imp__sub_000DBB4C);
X86_FUNC(sub_000DBB4C) {
    const uint32_t hud = ctx.ecx;
    __imp__sub_000DBB4C(ctx, base);
    const uint32_t game = Word(base, 0x4AC9A0);
    if (!game || !Span(base, uint64_t(game) + 0xF0, 4) || !Span(base, uint64_t(hud) + 0x158, 4)) return;
    const uint32_t element = Word(base, uint64_t(hud) + 0x154);
    if (!element || !Span(base, uint64_t(element) + 0x154, 4)) return;
    if (Word(base, uint64_t(game) + 0x0C) && Word(base, uint64_t(game) + 0x44) == 2 && Word(base, uint64_t(game) + 0x4C) == 1 &&
        !Word(base, uint64_t(game) + 0xEC) && base[element + 0x150]) {
        base[element + 0x150] = 0;
        LOGI("lan: the HUD's multiplayer radar is off in the campaign");
    }
}

// ---- android: a scourge totem's box (see TotemTick). These are the level scripts' own functions: they take the script
// on the stack and return how many values they give back. The box is made, filled, shown and read in one go.
X86_EXTERN_FUNC(__imp__sub_000F9226);
X86_FUNC(sub_000F9226) {  // CreateMessageBox(title, text, time)
    const uint32_t script = Word(base, ctx.esp + 4);
    const auto text = [&](uint32_t index) {
        X86Context call = ctx; call.esp -= 64;
        const uint32_t out = call.esp + 32;
        std::memset(base + out, 0, 4);
        std::string found;
        if (!kernel::CallGuest(call, 0x223898, {script, index, out, 0x409F36}) && Word(base, out))
            for (uint32_t at = Word(base, out); found.size() < 31 && Span(base, at, 1) && base[at]; ++at) found += char(base[at]);
        return found;
    };
    g_judge_box.clear(); g_judge_wait = false;
    uint32_t remote = 0; bool host = false;
    if (DarkwatchOnlineCampaignReady(ctx, base) && Context(ctx, base, remote, host)) {
        const auto body = text(2);
        g_box_body = body;
        if (g_totem_answer && !g_totem_there.empty() && !body.compare(0, 14, "Tainted Victim")) {
            g_totem_box = true; ctx.eax = 0; ctx.esp += 4;
            return;
        }
        if (!body.compare(0, 11, "Feed Event_")) g_judge_box = body;
        else if (text(1) == "GEN_ChooseBoss") g_judge_box = "GEN_ChooseBoss";
        g_judge_mission = MissionBox(body);
        g_box_both = !g_judge_box.empty();
        if (g_judge_mission) g_judge_box = (std::to_string(++g_mission_boxes[body]) + " " + body).substr(0, 31);
        if (!g_judge_box.empty()) LOGI("lan: choice %s: asked here", g_judge_box.c_str());
        g_judge_shown = Clock::now();
    }
    __imp__sub_000F9226(ctx, base);
}
// the box was answered here: the choice, before the script that waits for it is woken
X86_EXTERN_FUNC(__imp__sub_000F8BE5);
X86_FUNC(sub_000F8BE5) {
    uint32_t remote = 0; bool host = false;
    if (g_judge_replay || g_judge_box.empty() || !DarkwatchOnlineCampaignReady(ctx, base) || !Context(ctx, base, remote, host)) {
        __imp__sub_000F8BE5(ctx, base);
        return;
    }
    const uint32_t choice = Word(base, ctx.esp + 4);
    const auto known = g_judged.find(g_judge_box);
    if (choice > (g_judge_mission ? 2u : 1u)) { g_judge_box.clear(); __imp__sub_000F8BE5(ctx, base); return; }
    LOGI("lan: choice %s: %u made here", g_judge_box.c_str(), choice);
    if (host && (known == g_judged.end() || known->second.used)) {
        g_judged[g_judge_box] = {choice, Clock::now(), true};
        { const float zero[3]{}; PointWrite('J', "", g_judge_box.c_str(), zero, choice); }
        ChoiceSend(kStoryChoice, "Choice", g_judge_box, choice);
        g_judge_box.clear();
        __imp__sub_000F8BE5(ctx, base);
        return;
    }
    // the client's waits for the host's word; on the host the client's came first and JudgeTick ends it
    if (!host) ChoiceSend(kStoryChoice, "Choice", g_judge_box, choice);
    g_judge_wait = true; g_judge_mine = choice; g_judge_at = Clock::now();
    const uint32_t none = 0;
    std::memcpy(base + 0x4AD9A8, &none, 4);  // the box is closing, as the game's own answer notes
    ctx.eax = (ctx.eax & ~255u) | 1; ctx.esp += 4;
}
X86_EXTERN_FUNC(__imp__sub_000F8C17);
X86_FUNC(sub_000F8C17) {  // AddMessageBoxMenuEntry
    if (g_totem_box) { ctx.eax = 0; ctx.esp += 4; return; }
    __imp__sub_000F8C17(ctx, base);
}
X86_EXTERN_FUNC(__imp__sub_000F87DA);
X86_FUNC(sub_000F87DA) {  // ShowMessageBox
    if (g_totem_box) { ctx.eax = 0; ctx.esp += 4; return; }
    __imp__sub_000F87DA(ctx, base);
}
X86_EXTERN_FUNC(__imp__sub_000F8657);
X86_FUNC(sub_000F8657) {  // GetMessageBoxResult
    if (g_totem_box) {
        g_totem_box = g_totem_answer = false;
        const uint32_t kept = Word(base, 0x4AD9A4), choice = g_totem_there.empty() ? 0 : g_totem_there.front().choice;
        if (!g_totem_there.empty()) {
            LOGI("lan: totem %s: done here too (%s)", g_totem_there.front().name.c_str(), choice ? "evil" : "good");
            g_totem_there.pop_front();
        }
        std::memcpy(base + 0x4AD9A4, &choice, 4);
        __imp__sub_000F8657(ctx, base);
        std::memcpy(base + 0x4AD9A4, &kept, 4);
        return;
    }
    const uint32_t choice = Word(base, 0x4AD9A4);
    __imp__sub_000F8657(ctx, base);
    if (g_totem_here.empty()) return;
    const std::string name = std::exchange(g_totem_here, {});
    if (choice > 1) return;
    ChoiceSend(kTotemChoice, "ScourgeTotem", name, choice);
    { const float zero[3]{}; PointWrite('C', "", name.c_str(), zero, choice); }
    LOGI("lan: totem %s: %s chosen here, sent to the other player", name.c_str(), choice ? "evil" : "good");
}

// ---- the undead horses' riders (M02), solo and co-op. The horse makes its rider once (7E81D), after the game makes room in
// its list of loose characters (21F703, 8 at most). With the list full it takes the farthest out, alive or not: with the
// bodies of a wave still there, the next wave's riders came in far behind and one of them was taken out again before it
// was ever seen. Its horse stayed on without a rider and the wave never ended. Here only a body makes room for a rider.
// Over LAN the same for every loose character: each phone took out the one farthest from its own view, so an enemy could
// go on living on one phone only (M05 Hub_B). Only with 12 alive does the original's own choice come back.
constexpr unsigned kLooseAlive = 12;
X86_EXTERN_FUNC(__imp__sub_0021F703);
X86_FUNC(sub_0021F703) {
    const auto list = ctx.ecx;
    const bool rider = Word(base, ctx.esp) == 0x7E88D;
    uint32_t remote = 0; bool host = false;
    if (!Span(base, list, 0x18) || !Span(base, ctx.esp - 512, 512) || (!rider && !Context(ctx, base, remote, host))) {
        __imp__sub_0021F703(ctx, base); return;
    }
    X86Context call = ctx; call.esp = ctx.esp - 256; call.ecx = list;
    kernel::CallGuest(call, 0x21F60E, {});  // drops the rows of actors already gone, as the original does first
    const unsigned count = Word(base, list + 0x10) & 0xFFFF;
    const auto rows = Word(base, list + 0x14);
    if (count >= Word(base, list) && Span(base, rows, uint64_t(count) * 20)) {
        const auto player = Player(base, 0);
        int body = -1; float far = -1; unsigned alive = 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto actor = Word(base, rows + i * 20);
            if (!Span(base, actor, 0x94)) continue;
            if (!(Word(base, actor + 0x90) & 2)) { ++alive; continue; }
            float a[3], b[3]{}; std::memcpy(a, base + actor + 0x40, 12);
            if (Span(base, player, 0x4C)) std::memcpy(b, base + player + 0x40, 12);
            const float away = std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
            if (away > far) { far = away; body = int(i); }
        }
        if (!rider && body < 0 && alive >= kLooseAlive) {
            static unsigned full = 0;
            if (full++ < 60) LOGI("lan: %u loose characters alive, the game takes one out", alive);
            __imp__sub_0021F703(ctx, base); return;
        }
        if (body >= 0) {
            const auto actor = Word(base, rows + body * 20);
            call = ctx; call.esp = ctx.esp - 256;
            const auto world = kernel::CallGuest(call, 0x12731, {});
            call = ctx; call.esp = ctx.esp - 256; call.ecx = world;
            if (world) kernel::CallGuest(call, 0x215932, {actor});
            call = ctx; call.esp = ctx.esp - 256; call.ecx = list + 0x10;
            kernel::CallGuest(call, 0x21F57F, {uint32_t(body)});
        }
        static unsigned told = 0;
        if (told++ < 60) LOGI("%s: %u of %u characters, %s", rider ? "rider" : "lan: loose", count, Word(base, list), body >= 0 ? "a body makes room" : "all alive, none taken out");
    }
    ctx.eax = (ctx.eax & ~0xFFu) | 1; ctx.esp += 4 + 4;
}

// A new area writes down every player of the list; the one whose phone is gone is still in it, without a body.
X86_EXTERN_FUNC(__imp__sub_000F9474);
X86_FUNC(sub_000F9474) {
    if (!Word(base, uint64_t(ctx.ecx) + 0x118)) { LOGI("lan: a player without a body is left out of the new area"); ctx.esp += 4 + 4; return; }
    __imp__sub_000F9474(ctx, base);
}
// Scripts name actors in the world their "gWorldNode" holds. The other player's body, made again by the network after a
// death, runs its CoopRegulator_ACS without one, and that script calls the player back by name: the game closed (M17_B,
// every fall). The world is that of the script's own actor ("this"), or this phone's own player's
// while that actor is in none yet. Without either, the
// answer is the one for "no such actor".
static uint32_t g_script = 0;
static bool NamedOrTyped(const uint8_t* base, uint32_t actor) { return Span(base, actor, 0x9C) && Word(base, actor + 0x50) > 0x10000 && Word(base, actor + 0x64) > 0x10000; }
X86_EXTERN_FUNC(__imp__sub_0021EEF9);
X86_FUNC(sub_0021EEF9) { g_script = ctx.ecx; __imp__sub_0021EEF9(ctx, base); }
X86_EXTERN_FUNC(__imp__sub_002240D5);
X86_FUNC(sub_002240D5) {
    const auto state = Word(base, uint64_t(ctx.esp) + 4), out = Word(base, uint64_t(ctx.esp) + 12), text = Word(base, uint64_t(ctx.esp) + 16);
    const auto Ask = [&](uint32_t at, std::initializer_list<uint32_t> args) {
        X86Context call = ctx; call.esp = ctx.esp - 256;
        return kernel::CallGuest(call, at, args);
    };
    const auto index = Word(base, uint64_t(ctx.esp) + 8);
    if (Ask(0x221B03, {state, index}) || !Ask(0x221AE3, {state, index})) { __imp__sub_002240D5(ctx, base); return; }  // not by name
    const auto top = Ask(0x221946, {state});
    Ask(0x221D56, {state, 0x418F64}); Ask(0x221E92, {state, 0xFFFFD8EF});
    const auto world = Ask(0x221C7A, {state, top + 1});
    Ask(0x221954, {state, 0xFFFFFFFE});
    if (world) { __imp__sub_002240D5(ctx, base); return; }
    const auto Global = [&](uint32_t name) {
        const auto at = Ask(0x221946, {state});
        Ask(0x221D56, {state, name}); Ask(0x221E92, {state, 0xFFFFD8EF});
        const auto value = Ask(0x221C7A, {state, at + 1});
        Ask(0x221954, {state, 0xFFFFFFFE});
        return value;
    };
    auto self = Global(0x418F70);
    if (self && !NamedOrTyped(base, self) && Word(base, self) && NamedOrTyped(base, Word(base, self))) self = Word(base, self);
    uint32_t node = self && Word(base, uint64_t(self) + 0x68) ? Ask(0x2166C9, {self}) : 0;
    for (unsigned i = 0; !node && i < 2; ++i)  // not placed in any world yet: that of this phone's own player
        if (const auto actor = Player(base, i); actor && LocalPlayer(base, actor) && Word(base, actor + 0x68)) node = Ask(0x2166C9, {actor});
    if (node && Span(base, node, 0xF4) && g_script) {
        X86Context call = ctx; call.esp = ctx.esp - 256; call.ecx = g_script;
        kernel::CallGuest(call, 0x21F126, {0x418F64, node});
    }
    const bool found = Global(0x418F64) != 0;
    const auto label = Word(base, uint64_t(g_script) + 0x10);
    static unsigned told = 0;
    const auto asked = Ask(0x221BF3, {state, index});  // the name asked for
    // the file it comes from: the calling function's prototype (Lua 5.0: the call before this one)
    const auto caller = Word(base, uint64_t(Word(base, uint64_t(state) + 0x14)) - 24), closure = Word(base, uint64_t(caller) - 8);
    const auto source = uint64_t(Word(base, uint64_t(Word(base, uint64_t(closure) + 12)) + 0x20)) + 0x10;
    if (told++ < 100) LOGI("lan: script %.80s names an actor without a world%s: %.60s (from %X, file %.100s, this %08X)",
        Span(base, uint64_t(label) + 2, 80) ? reinterpret_cast<const char*>(base + label + 2) : "?", found ? ", given its actor's" : "",
        Span(base, asked, 60) ? reinterpret_cast<const char*>(base + asked) : "?", Word(base, ctx.esp),
        source > 0x10000 && Span(base, source, 100) ? reinterpret_cast<const char*>(base + source) : "?", self);
    if (found) { __imp__sub_002240D5(ctx, base); return; }
    if (Span(base, out, 4)) std::memset(base + out, 0, 4);
    ctx.eax = Ask(0x223773, {state, text}); ctx.esp += 4;
}
