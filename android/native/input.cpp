// Controllers through SDL on Android: as the SDK's runtime/core/input.cpp reads them, but the plug events come
// from the main thread's event loop (Android's input reaches SDL there), and port 0 also takes the touch controls
// and the loose controller (Android key/axis events without an SDL device). The PC model (bindings, capture,
// mouse-to-stick, wheel pulses, pointer, menu mode) is the SDK's, verbatim, except where noted below.
#include "core/input.h"

#include <jni.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <mutex>

#include <SDL3/SDL.h>

#include "app/app.h"
#include "common/debug_tools.h"
#include "common/darkwatch_host_input.h"
#include "common/darkwatch_sdl_keys.h"
#include "common/options.h"
#include "core/log.h"
#include "host.h"

namespace input {

namespace {

#ifdef XBE_RELEASE
// Keep SDL diagnostics out of the console/debugger, even with inherited SDL_LOGGING.
void SDLCALL ReportSdlError(void*, int, SDL_LogPriority priority, const char* message) {
    if (priority >= SDL_LOG_PRIORITY_ERROR) LOGE("SDL: %s", message);
}
#endif

// Slots stay fixed in multiplayer; single-player may promote the pad being used.
std::mutex g_lock;
bool g_sdl = false;
SDL_Gamepad* g_pads[4] = {};
bool g_pc_connected = false, g_pc_active = false;
bool g_foreground = false;
bool g_coop_keyboard = false;
bool g_single_player_controller = false;
bool g_selection_baseline = false;
Pad g_selection_previous[4] = {};
std::array<bool, 256> g_held{}, g_pressed{}, g_frame_keys{};
uint32_t g_wheel_remainder = 0, g_wheel_duration = 0;
uint64_t g_wheel_started = 0;
bool g_wheel_pending = false, g_frame_wheel = false;
int32_t g_directional_remainder = 0;
uint8_t g_directional_pending = 0, g_frame_directional = 0;
uint64_t g_directional_started[2]{};
int64_t g_mouse_x = 0, g_mouse_y = 0;
int16_t g_frame_rx = 0, g_frame_ry = 0;
uint64_t g_frame_time = 0;
bool g_frame_valid = false, g_mouse_to_stick = true;
MouseSnapshot g_mouse_snapshot;
bool g_menu_mode = false;
bool g_title_screen = false;
PointerSnapshot g_pointer;
std::array<bool, 3> g_pointer_held{};
std::array<bool, 256> g_menu_key_held{};
DeviceSnapshot g_device;
Pad g_previous_physical[4] = {};
int g_device_port = -1;
const PcBindings kDefaultBindings = {{
    {{0x26, 0}}, {{0x28, 0}}, {{0x25, 0}}, {{0x27, 0}}, {{0x0D, 0}}, {{0x09, 0}}, {{'C', 0}}, {{'F', 0}},
    {{0x20, 'E'}}, {{0x1B, 0}}, {{'R', 0}}, {{'Q', 0}}, {{'G', 0}}, {{0x10, 0}}, {{0x02, 0}}, {{0x01, 0}},
    {{'W', 0}}, {{'S', 0}}, {{'A', 0}}, {{'D', 0}},
    {{0xDD, 0}}, {{0xDB, 0}}, {{0x14, 0}}, {{'V', 0}}, {{'T', 0}},
}};
PcBindings g_pc_bindings = kDefaultBindings;
constexpr PadBindings kDefaultPadBindings{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
PadBindings g_pad_bindings[4]{kDefaultPadBindings, kDefaultPadBindings, kDefaultPadBindings, kDefaultPadBindings};
uint16_t g_pad_blocked[4]{};
uint64_t g_pad_revision = 0;
int g_pad_capture_port = -1, g_pad_capture_wait = -1;
bool g_pad_capture_ready = false;
uint32_t g_pad_captured = 0;

// v23: the Sight (aim) state, shared with the Vulkan backend (input::AimHeld()).
// Poll() sets it from the guest-visible pad each turn; Draw() reads it to
// gate the `aim: draw` log. Atomic because Poll runs on the main thread
// and Draw on the render thread.
std::atomic<bool> g_aim_held{false};

int PhysicalPort(int port) {
    if (port < 0 || port >= 4) return -1;
    return g_coop_keyboard ? port - 1 : port;
}

void Device(bool controller, ControllerFamily family = ControllerFamily::Xbox, int port = -1) {
    if (g_device.controller != controller || g_device.family != family || g_device_port != port) {
        LOGI("input: active device=%s family=%u physical_port=%d", controller ? "controller" : "keyboard/mouse", unsigned(family), port);
        g_device.controller = controller; g_device.family = family; g_device_port = port;
        ++g_device.revision;
    }
}

ControllerFamily Family(SDL_GamepadType type) {
    switch (type) {
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5: return ControllerFamily::PlayStation;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return ControllerFamily::Switch;
        default: return ControllerFamily::Xbox;
    }
}

void ResetPointer() {
    ++g_pointer.epoch;
    g_pointer_held.fill(false);
    g_pointer.active = g_pc_active && g_menu_mode;
}

void EnablePointer(bool enabled) {
    if (g_pointer.enabled == enabled) return;
    g_pointer.enabled = enabled;
    if (!enabled) {
        ResetPointer(); // Discard old edges, but keep the first returning mouse movement.
        if (g_menu_mode) for (unsigned key : {1u, 2u, 4u, 5u, 6u})
            g_held[key] = g_pressed[key] = g_frame_keys[key] = false;
    }
}

void PhysicalActivity(const Pad& p, int port) {
    // A held action on another port must not look like a new device each poll.
    auto& prior = g_previous_physical[port];
    bool changed = (p.buttons & ~prior.buttons) != 0;
    for (unsigned i = 0; i < 8; ++i)
        changed |= p.analog[i] > 30 && int(p.analog[i]) - prior.analog[i] > 8;
    const int current[] = {p.lx, p.ly, p.rx, p.ry};
    const int previous[] = {prior.lx, prior.ly, prior.rx, prior.ry};
    for (unsigned i = 0; i < 4; ++i)
        changed |= std::abs(current[i]) > 8000 && std::abs(current[i] - previous[i]) > 512;
    if (p.connected && changed) {
        Device(true, Family(SDL_GetGamepadType(g_pads[port])), port);
        if (!g_coop_keyboard && port == 0) EnablePointer(false);
    }
    prior = p;
}

uint16_t ButtonMask(const Pad& p, uint8_t threshold = 30) {
    uint16_t mask = p.buttons & 0xFF;
    for (unsigned i = 0; i < 8; ++i) if (p.analog[i] > threshold) mask |= uint16_t(1u << (i + 8));
    return mask;
}

Pad ReadPhysical(int physical) {
    Pad p;
    SDL_Gamepad* pad = physical >= 0 && physical < 4 ? g_pads[physical] : nullptr;
    if (!pad || !SDL_GamepadConnected(pad)) return p;
    p.connected = true;
    constexpr SDL_GamepadButton kButtons[] = {
        SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
        SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK,
        SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK};
    for (unsigned i = 0; i < 8; ++i) p.buttons |= uint16_t(SDL_GetGamepadButton(pad, kButtons[i]) << i);
    constexpr SDL_GamepadButton kAnalog[] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,
        SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER};
    for (unsigned i = 0; i < 6; ++i) p.analog[i] = SDL_GetGamepadButton(pad, kAnalog[i]) ? 0xFF : 0;
    auto axis = [&](SDL_GamepadAxis a) { return int(SDL_GetGamepadAxis(pad, a)); };
    p.analog[6] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER), 0) >> 7);
    p.analog[7] = uint8_t(std::max(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER), 0) >> 7);
    p.lx = int16_t(axis(SDL_GAMEPAD_AXIS_LEFTX));
    p.ly = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_LEFTY)); // SDL Y is down; -32768 has no positive int16.
    p.rx = int16_t(axis(SDL_GAMEPAD_AXIS_RIGHTX));
    p.ry = int16_t(-1 - axis(SDL_GAMEPAD_AXIS_RIGHTY));
    return p;
}

void SelectSinglePlayerController(bool updated) {
    if (!g_single_player_controller) return;
    const bool baseline = g_selection_baseline;
    if (updated) g_selection_baseline = false;
    int selected = -1;
    for (int port = 0; port < 4; ++port) {
        const Pad p = ReadPhysical(port), prior = g_selection_previous[port];
        g_selection_previous[port] = p;
        bool changed = (p.buttons & ~prior.buttons) != 0;
        for (unsigned i = 0; i < 6; ++i)
            changed |= p.analog[i] > 30 && int(p.analog[i]) - prior.analog[i] > 8;
        // Steam may initially report both triggers held; that is not a claim.
        if ((p.analog[6] > 30) != (p.analog[7] > 30))
            for (unsigned i = 6; i < 8; ++i)
                changed |= p.analog[i] > 30 && int(p.analog[i]) - prior.analog[i] > 8;
        const int current[] = {p.lx, p.ly, p.rx, p.ry};
        const int previous[] = {prior.lx, prior.ly, prior.rx, prior.ry};
        for (unsigned i = 0; i < 4; ++i)
            changed |= std::abs(current[i]) > 8000 && std::abs(current[i] - previous[i]) > 512;
        if (!baseline && selected < 0 && p.connected && changed) selected = port;
    }
    if (selected < 0 || !g_foreground || g_coop_keyboard || g_pad_capture_port >= 0) return;
    if (selected != 0) {
        for (int port : {0, selected}) if (g_pads[port]) SDL_RumbleGamepad(g_pads[port], 0, 0, 0);
        std::swap(g_pads[0], g_pads[selected]);
        std::swap(g_previous_physical[0], g_previous_physical[selected]);
        std::swap(g_selection_previous[0], g_selection_previous[selected]);
        std::swap(g_pad_blocked[0], g_pad_blocked[selected]);
        if (g_device_port == 0) g_device_port = selected;
        else if (g_device_port == selected) g_device_port = 0;
        ++g_pad_revision;
    }
    Device(true, Family(SDL_GetGamepadType(g_pads[0])), 0);
    EnablePointer(false);
}

void FinishPadCapture(uint32_t result) {
    const int physical = PhysicalPort(g_pad_capture_port);
    if (physical >= 0) g_pad_blocked[physical] |= ButtonMask(ReadPhysical(physical), 0);
    g_pad_capture_port = g_pad_capture_wait = -1;
    g_pad_capture_ready = false;
    g_pad_captured = result;
    g_selection_baseline = true;
}

bool CapturePad(int port, const Pad& raw) {
    if (port != g_pad_capture_port) return false;
    if (!raw.connected) { FinishPadCapture(kPadCaptureCancelled); return true; }
    const uint16_t mask = ButtonMask(raw);
    if (!g_pad_capture_ready) { if (!mask) g_pad_capture_ready = true; return true; }
    if ((mask & 0x30) == 0x30) { FinishPadCapture(kPadCaptureCancelled); return true; }
    // Defer Start/Back until release so either order of the cancellation chord works.
    if (g_pad_capture_wait >= 0) {
        if (!(mask & (1u << g_pad_capture_wait))) FinishPadCapture(uint32_t(g_pad_capture_wait + 1));
    } else for (unsigned i = 0; i < 16; ++i) if (mask & (1u << i)) {
        if (i == 4 || i == 5) g_pad_capture_wait = int(i);
        else FinishPadCapture(i + 1);
        break;
    }
    return true;
}

void FilterPad(int port, int physical, Pad& p) {
    if (physical < 0) return;
    g_pad_blocked[physical] &= ButtonMask(p, 0);
    for (unsigned i = 0; i < 16; ++i) if (g_pad_blocked[physical] & (1u << i)) {
        if (i < 8) p.buttons &= uint16_t(~(1u << i)); else p.analog[i - 8] = 0;
    }
    if (g_menu_mode || port < 0 || port >= 4) return;
    const Pad raw = p;
    if (g_pc_active) p.physical_buttons = ButtonMask(raw);
    p.buttons = 0;
    for (unsigned action = 0; action < 16; ++action) {
        const auto source = g_pad_bindings[port][action];
        const uint8_t strength = source < 8 ? uint8_t((raw.buttons & (1u << source)) ? 255 : 0) : raw.analog[source - 8];
        if (action < 8) { if (strength > 30) p.buttons |= uint16_t(1u << action); }
        else p.analog[action - 8] = strength;
    }
}

void ResetWheel() {
    g_wheel_remainder = 0; g_wheel_started = 0;
    g_wheel_pending = g_frame_wheel = false;
    g_directional_remainder = 0; g_directional_pending = g_frame_directional = 0;
    g_directional_started[0] = g_directional_started[1] = 0;
}

void ResetMouse() {
    ResetWheel();
    g_mouse_x = g_mouse_y = 0; g_frame_rx = g_frame_ry = 0;
    g_frame_time = 0; g_frame_valid = false;
    ++g_mouse_snapshot.active_epoch;
    g_mouse_snapshot.published_us = 0;
    g_mouse_snapshot.accumulated_x = g_mouse_snapshot.accumulated_y = 0;
    g_mouse_snapshot.dx = g_mouse_snapshot.dy = 0;
    g_mouse_snapshot.active = g_pc_active && !g_menu_mode;
}

bool KeyDown(uint32_t key) {
    if (key == kMouseWheel) return g_frame_wheel;
    if (key == kMouseWheelUp) return (g_frame_directional & 1) != 0;
    if (key == kMouseWheelDown) return (g_frame_directional & 2) != 0;
    return key && key < g_frame_keys.size() && g_frame_keys[key];
}

void MergePc(Pad& p) {
    p.connected |= g_pc_connected;
    if (!g_pc_active) return;
    auto held = [](unsigned action) {
        const auto& b = g_pc_bindings[action];
        return KeyDown(b.keys[0]) || KeyDown(b.keys[1]);
    };
    for (unsigned i = 0; i < 8; ++i)
        if (!(g_title_screen && i == unsigned(PcAction::Start)) && held(i)) p.buttons |= uint16_t(1u << i);
    for (unsigned i = 0; i < 8; ++i) if (held(i + 8)) p.analog[i] = 255;
    const bool forward = held(unsigned(PcAction::MoveForward)), backward = held(unsigned(PcAction::MoveBackward));
    const bool left = held(unsigned(PcAction::MoveLeft)), right = held(unsigned(PcAction::MoveRight));
    if (forward || backward || left || right) {
        int x = int(right) - int(left);
        int y = int(forward) - int(backward);
        int scale = x && y ? 23170 : 32767;
        p.lx = int16_t(x * scale); p.ly = int16_t(y * scale);
    }
    if (g_mouse_to_stick && (g_frame_rx || g_frame_ry)) { p.rx = g_frame_rx; p.ry = g_frame_ry; }
}

void AddPad(SDL_JoystickID id) {
    for (SDL_Gamepad* pad : g_pads)
        if (pad && SDL_GetGamepadID(pad) == id) return;
    SDL_Gamepad** slot = std::find(std::begin(g_pads), std::end(g_pads), nullptr);
    if (slot == std::end(g_pads)) return;
    *slot = SDL_OpenGamepad(id);
    g_previous_physical[slot - g_pads] = {};
    g_selection_previous[slot - g_pads] = ReadPhysical(int(slot - g_pads));
    g_pad_blocked[slot - g_pads] = 0;
    const char* name = *slot ? SDL_GetGamepadName(*slot) : SDL_GetError();
    LOGI("input: controller %d %s: %s", int(slot - g_pads) + 1, *slot ? "plugged in" : "failed to open", name ? name : "");
}

void RemovePad(SDL_JoystickID id) {
    for (int i = 0; i < 4; i++) {
        if (!g_pads[i] || SDL_GetGamepadID(g_pads[i]) != id) continue;
        SDL_CloseGamepad(g_pads[i]);
        g_pads[i] = nullptr;
        g_previous_physical[i] = {};
        g_selection_previous[i] = {};
        g_pad_blocked[i] = 0;
        if (PhysicalPort(g_pad_capture_port) == i) FinishPadCapture(kPadCaptureCancelled);
        if (g_device_port == i) Device(false);
        LOGI("input: controller %d unplugged", i + 1);
    }
}

// Android: no pump here. The game thread must not SDL_PumpEvents/SDL_PeepEvents: the main thread owns the SDL
// event loop (main.cpp Dispatch) and plug/unplug arrive through OnPadEvent. Pad state is read live from SDL on
// every Poll, so from the model's point of view the state is always fresh.
bool UpdatePads() { return true; }

// A controller Android hands over without its device: some phones' game services (MIUI's on a Redmi Note 8 Pro)
// take a DualShock 4 and pass its buttons and sticks on as a virtual device, which SDL takes for no controller.
// DarkwatchActivity sends those here as Android's key codes and axes; they play port 0.
struct Loose {
    uint16_t buttons = 0;
    uint8_t analog[8] = {};
    float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0, hx = 0, hy = 0;
    bool seen = false;
};
std::mutex g_loose_lock;
Loose g_loose;

// Android's key code as the pad's: a button bit (dpad, start, back, thumbs) or an analog button, -1 for neither
void LooseKey(int code, int& bit, int& analog) {
    bit = analog = -1;
    switch (code) {
        case 19: bit = 0; break;    // DPAD_UP
        case 20: bit = 1; break;    // DPAD_DOWN
        case 21: bit = 2; break;    // DPAD_LEFT
        case 22: bit = 3; break;    // DPAD_RIGHT
        case 108: bit = 4; break;   // BUTTON_START (Options)
        case 109: bit = 5; break;   // BUTTON_SELECT (Share)
        case 106: bit = 6; break;   // BUTTON_THUMBL
        case 107: bit = 7; break;   // BUTTON_THUMBR
        case 96: analog = 0; break;   // BUTTON_A (cross)
        case 97: analog = 1; break;   // BUTTON_B (circle)
        case 99: analog = 2; break;   // BUTTON_X (square)
        case 100: analog = 3; break;  // BUTTON_Y (triangle)
        case 103: analog = 4; break;  // BUTTON_R1: black
        case 102: analog = 5; break;  // BUTTON_L1: white
        case 104: analog = 6; break;  // BUTTON_L2
        case 105: analog = 7; break;  // BUTTON_R2
        default: break;
    }
}

int16_t Axis(float v) { return int16_t(std::clamp(v, -1.0f, 1.0f) * 32767.0f); }
uint8_t Trigger(float v) { return uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f); }

// the loose controller's state on top of what SDL read: buttons added, the stick pushed further taken
void MergeLoose(Pad& p) {
    std::lock_guard lock(g_loose_lock);
    const Loose& l = g_loose;
    if (!l.seen) return;
    p.connected = true;
    p.buttons |= l.buttons;
    // the hat as the dpad: x left -1 right 1, y up -1 down 1
    if (l.hy < -0.5f) p.buttons |= 1 << 0;
    if (l.hy > 0.5f) p.buttons |= 1 << 1;
    if (l.hx < -0.5f) p.buttons |= 1 << 2;
    if (l.hx > 0.5f) p.buttons |= 1 << 3;
    for (int i = 0; i < 8; i++) p.analog[i] = std::max(p.analog[i], l.analog[i]);
    p.analog[6] = std::max(p.analog[6], Trigger(l.lt));
    p.analog[7] = std::max(p.analog[7], Trigger(l.rt));
    // Android's y is down, the pad's up
    auto further = [](int16_t& to, int16_t v) { if (std::abs(int(v)) > std::abs(int(to))) to = v; };
    further(p.lx, Axis(l.lx));
    further(p.ly, Axis(-l.ly));
    further(p.rx, Axis(l.rx));
    further(p.ry, Axis(-l.ry));
}

// A stick's dead zone is radial: a push in any direction counts once it is deadzone percent of the way out, and
// the travel past it runs from rest to full again, times the sensitivity. Axial dead zones (each axis on its own)
// would make a slow turn snap to the axes. The game keeps its own dead zone: at 0 and 1 the stick passes as it is,
// each axis clamped to its range rather than the pair to a circle, as the console's sticks reach the corners.
void Shape(int16_t& x, int16_t& y, uint32_t deadzone, float sensitivity) {
    if (!deadzone && sensitivity == 1.0f) return;
    constexpr float kFull = 32767.0f;
    float fx = float(x) / kFull, fy = float(y) / kFull;
    float m = std::sqrt(fx * fx + fy * fy);
    float dz = std::min(float(deadzone), 90.0f) / 100.0f;
    if (m <= dz) {
        x = y = 0;
        return;
    }
    float k = (m - dz) / (1.0f - dz) * sensitivity / m;
    x = Axis(fx * k);
    y = Axis(fy * k);
}

void ShapeSticks(Pad& p) {
    const game::Options& o = game::Opt();
    Shape(p.lx, p.ly, o.left_deadzone, o.left_sensitivity);
    Shape(p.rx, p.ry, o.right_deadzone, o.right_sensitivity);
}

}  // namespace

PcBindings DefaultPcBindings() { return kDefaultBindings; }

PadBindings DefaultPadBindings() { return kDefaultPadBindings; }
PadBindings GetPadBindings(int port) {
    std::lock_guard lock(g_lock);
    return port >= 0 && port < 4 ? g_pad_bindings[port] : kDefaultPadBindings;
}
bool SetPadBindings(int port, const PadBindings& bindings) {
    if (port < 0 || port >= 4) return false;
    uint32_t mask = 0;
    for (auto button : bindings) {
        if (button >= bindings.size() || (mask & (1u << button))) return false;
        mask |= 1u << button;
    }
    std::lock_guard lock(g_lock);
    if (g_pad_bindings[port] == bindings) return true;
    UpdatePads();
    if (g_pad_capture_port == port) FinishPadCapture(kPadCaptureCancelled);
    const int physical = PhysicalPort(port);
    if (physical >= 0) g_pad_blocked[physical] |= ButtonMask(ReadPhysical(physical), 0);
    g_pad_bindings[port] = bindings;
    ++g_pad_revision;
    return true;
}
bool BeginPadCapture(int port) {
    std::lock_guard lock(g_lock);
    UpdatePads();
    FinishPadCapture(0);
    const int physical = PhysicalPort(port);
    const Pad raw = ReadPhysical(physical);
    if (port < 0 || port >= 4 || !raw.connected) return false;
    g_pad_capture_port = port;
    g_pad_capture_ready = !ButtonMask(raw);
    return true;
}
void CancelPadCapture() {
    std::lock_guard lock(g_lock);
    FinishPadCapture(g_pad_capture_port >= 0 ? kPadCaptureCancelled : 0);
}
bool PadCapturing() { std::lock_guard lock(g_lock); return g_pad_capture_port >= 0; }
uint32_t TakePadCapture() {
    std::lock_guard lock(g_lock);
    const auto result = g_pad_captured;
    g_pad_captured = 0;
    return result;
}

DeviceSnapshot GetLastDevice() { std::lock_guard lock(g_lock); return g_device; }
ControllerPromptSnapshot GetControllerPromptSnapshot() {
    return GetControllerPromptSnapshot(-1);
}
ControllerPromptSnapshot GetControllerPromptSnapshot(int owner) {
    std::lock_guard lock(g_lock);
    ControllerPromptSnapshot result{g_device, kDefaultPadBindings};
    result.device.revision += g_pad_revision;
    if (!g_menu_mode && owner >= 0 && owner < 4) {
        const int physical = PhysicalPort(owner);
        const bool connected = physical >= 0 && g_pads[physical] && SDL_GamepadConnected(g_pads[physical]);
        result.device.controller = physical >= 0 && (owner != 0 || connected || !g_pc_connected);
        result.device.family = connected ? Family(SDL_GetGamepadType(g_pads[physical])) : ControllerFamily::Xbox;
        if (result.device.controller) result.bindings = g_pad_bindings[owner];
        return result;
    }
    const int port = g_device_port < 0 ? -1 : g_device_port + int(g_coop_keyboard);
    if (!g_menu_mode && g_device.controller && port >= 0 && port < 4) result.bindings = g_pad_bindings[port];
    return result;
}
ControllerFamily GetControllerFamily(int port) {
    std::lock_guard lock(g_lock);
    UpdatePads();
    port = PhysicalPort(port);
    if (port < 0 || !g_pads[port] || !SDL_GamepadConnected(g_pads[port]))
        return ControllerFamily::Xbox;
    return Family(SDL_GetGamepadType(g_pads[port]));
}
void NotePcActivity(bool pointer_motion) {
    std::lock_guard lock(g_lock);
    if (pointer_motion) EnablePointer(true);
    Device(false);
}
PointerSnapshot GetPointerSnapshot() { std::lock_guard lock(g_lock); return g_pointer; }

void SetMenuMode(bool enabled) {
    std::lock_guard lock(g_lock);
    if (g_menu_mode == enabled) return;
    if (g_pad_capture_port >= 0) FinishPadCapture(kPadCaptureCancelled);
    for (int port = 0; port < 4; ++port) if (g_pad_bindings[port] != kDefaultPadBindings) {
        const int physical = PhysicalPort(port);
        if (physical >= 0) g_pad_blocked[physical] |= ButtonMask(ReadPhysical(physical), 0);
    }
    g_menu_mode = enabled;
    ++g_pad_revision;
    g_held.fill(false); g_pressed.fill(false); g_frame_keys.fill(false);
    ResetMouse(); ResetPointer();
}

void SetTitleScreen(bool enabled) {
    std::lock_guard lock(g_lock);
    g_title_screen = enabled;
}

void PointerPosition(int32_t x, int32_t y, uint32_t width, uint32_t height, bool motion) {
    std::lock_guard lock(g_lock);
    if (g_pointer.x == x && g_pointer.y == y && g_pointer.width == width && g_pointer.height == height) return;
    const bool moved = g_pointer.x != x || g_pointer.y != y;
    const bool resized = g_pointer.width != width || g_pointer.height != height;
    if (resized) ResetPointer();
    g_pointer.x = x; g_pointer.y = y; g_pointer.width = width; g_pointer.height = height;
    ++g_pointer.sequence;
    if (g_pc_active && motion && moved && !resized) { EnablePointer(true); Device(false); }
}

void PointerButton(uint32_t key, bool down) {
    std::lock_guard lock(g_lock);
    if (!g_pointer.active || (key != 1 && key != 2 && key != 0x1B)) return;
    if (!g_pointer.enabled && key != 0x1B) return;
    unsigned slot = key == 1 ? 0 : key == 2 ? 1 : 2;
    if (down && !g_pointer_held[slot]) {
        if (slot == 0) {
            ++g_pointer.left_presses;
            g_pointer.left_x = g_pointer.x; g_pointer.left_y = g_pointer.y;
            g_pointer.left_width = g_pointer.width; g_pointer.left_height = g_pointer.height;
        }
        else if (slot == 1) ++g_pointer.right_presses;
        else ++g_pointer.back_presses;
        ++g_pointer.sequence; Device(false);
    }
    g_pointer_held[slot] = down;
}

void PointerWheel(int32_t delta) {
    std::lock_guard lock(g_lock);
    if (!g_pointer.active || !g_pointer.enabled || !delta) return;
    g_pointer.wheel = std::clamp(g_pointer.wheel, INT64_MIN + int64_t(INT32_MAX) + 1,
                               INT64_MAX - int64_t(INT32_MAX)) + delta;
    ++g_pointer.sequence; Device(false);
}

bool BindingKeysOverlap(uint32_t a, uint32_t b) {
    return a && b && (a == b || (a == kMouseWheel && b >= kMouseWheel && b <= kMouseWheelDown) ||
                     (b == kMouseWheel && a >= kMouseWheel && a <= kMouseWheelDown));
}

bool PcActionDown(PcAction action) {
    std::lock_guard lock(g_lock);
    const auto index = unsigned(action);
    if (!g_pc_active || g_menu_mode || g_title_screen || index >= g_pc_bindings.size()) return false;
    const auto& keys = g_pc_bindings[index].keys;
    return KeyDown(keys[0]) || KeyDown(keys[1]);
}

bool PcKeyDown(uint32_t key) {
    std::lock_guard lock(g_lock);
    return g_pc_active && !g_menu_mode && !g_title_screen && KeyDown(key);
}

PcBindings GetPcBindings() {
    std::lock_guard lock(g_lock);
    return g_pc_bindings;
}

bool SetPcBindings(const PcBindings& bindings) {
    for (unsigned i = 0; i < bindings.size(); ++i) {
        for (uint32_t key : bindings[i].keys) {
            if (!key) continue;
            if (key > kMouseWheelDown || key == 0x70 || key == 0x72 || key == 0x5B || key == 0x5C) return false;
            for (unsigned j = 0; j < i; ++j)
                for (uint32_t other : bindings[j].keys) if (BindingKeysOverlap(key, other)) return false;
        }
    }
    std::lock_guard lock(g_lock);
    g_pc_bindings = bindings;
    g_held.fill(false); g_pressed.fill(false); g_frame_keys.fill(false);
    ResetMouse();
    return true;
}

void SetCoopKeyboard(bool enabled) {
    std::lock_guard lock(g_lock);
    if (g_coop_keyboard == enabled) return;
    for (auto* pad : g_pads) if (pad) SDL_RumbleGamepad(pad, 0, 0, 0);
    if (g_pad_capture_port >= 0) FinishPadCapture(kPadCaptureCancelled);
    for (int physical = 0; physical < 4; ++physical) {
        const int old_port = physical + int(g_coop_keyboard), new_port = physical + int(enabled);
        if ((old_port < 4 && g_pad_bindings[old_port] != kDefaultPadBindings) ||
            (new_port < 4 && g_pad_bindings[new_port] != kDefaultPadBindings))
            g_pad_blocked[physical] |= ButtonMask(ReadPhysical(physical), 0);
    }
    g_coop_keyboard = enabled;
    ++g_pad_revision;
    g_held.fill(false); g_pressed.fill(false); g_frame_keys.fill(false);
    ResetMouse(); ResetPointer();
}

void SetSinglePlayerController(bool enabled) {
    std::lock_guard lock(g_lock);
    if (g_single_player_controller == enabled) return;
    g_single_player_controller = enabled;
    g_selection_baseline = true;
}

void SetActive(bool active) {
    std::lock_guard lock(g_lock);
    bool changed = active != g_pc_active;
    g_pc_active = active;
    if (changed) { ResetMouse(); ResetPointer(); }
    if (!active) {
        g_held.fill(false); g_pressed.fill(false); g_frame_keys.fill(false);
        g_menu_key_held.fill(false); // Key-up can belong to another window after focus loss.
    }
}

void SetForeground(bool foreground) {
    std::lock_guard lock(g_lock);
    if (g_foreground == foreground) return;
    g_foreground = foreground;
    g_selection_baseline = true; // Sample after SDL pumps any queued background input.
}

MouseSnapshot GetMouseSnapshot() {
    std::lock_guard lock(g_lock);
    return g_mouse_snapshot;
}

void SetMouseToStick(bool enabled) {
    std::lock_guard lock(g_lock);
    if (g_mouse_to_stick == enabled) return;
    g_mouse_to_stick = enabled;
    ResetMouse();
}

void Key(uint32_t key, bool down, bool repeat, bool modified) {
    std::lock_guard lock(g_lock);
    if (key >= g_held.size()) return;
    g_pc_connected = true;  // a real key event proves a physical keyboard is present
    const bool fresh = down && !repeat && !g_menu_key_held[key];
    g_menu_key_held[key] = down;
    if (!g_pc_active) return;
    if (g_menu_mode && !g_pointer.enabled && (key == 1 || key == 2 || key == 4 || key == 5 || key == 6)) {
        g_held[key] = g_pressed[key] = g_frame_keys[key] = false;
        return;
    }
    const bool ordinary = key == 8 || key == 9 || key == 13 || key == 27 ||
        (key >= 0x20 && key <= 0x28) || key == 0x2D || key == 0x2E ||
        (key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z') ||
        (key >= 0x60 && key <= 0x87 && key != 0x70 && key != 0x72) ||
        (key >= 0xBA && key <= 0xC0) || (key >= 0xDB && key <= 0xDF) || key == 0xE2;
    const bool shortcut = modified || g_menu_key_held[0x10] || g_menu_key_held[0x11] || g_menu_key_held[0x12] ||
        g_menu_key_held[0x5B] || g_menu_key_held[0x5C] ||
        std::any_of(g_menu_key_held.begin() + 0xA0, g_menu_key_held.begin() + 0xA6, [](bool held) {return held;});
    if (g_pointer.active && fresh && ordinary && !shortcut) ++g_pointer.key_presses;
    if (down) Device(false);
    if (g_menu_mode && (key == 1 || key == 2 || key == 0x1B)) return;
    if (down && !g_held[key]) g_pressed[key] = true;
    g_held[key] = down;
}

void Mouse(int32_t dx, int32_t dy) {
    std::lock_guard lock(g_lock);
    g_pc_connected = true;  // a real mouse event proves a physical mouse is present
    if (!g_pc_active || g_menu_mode) return;
    if (dx || dy) { EnablePointer(true); Device(false); }
    g_mouse_x = std::clamp(g_mouse_x + dx, int64_t(INT32_MIN), int64_t(INT32_MAX));
    g_mouse_y = std::clamp(g_mouse_y + dy, int64_t(INT32_MIN), int64_t(INT32_MAX));
}

void Wheel(int32_t delta) {
    std::lock_guard lock(g_lock);
    g_pc_connected = true;  // a real wheel event proves a physical mouse is present
    if (!g_pc_active || g_menu_mode || !delta) return;
    Device(false);
    const uint64_t counts = g_wheel_remainder + uint64_t(std::abs(int64_t(delta)));
    g_wheel_remainder = uint32_t(counts % 120);
    if (counts >= 120) g_wheel_pending = true; // Coalesce bursts instead of queuing delayed switches.
    const int64_t directional = int64_t(g_directional_remainder) + delta;
    if (directional >= 120) g_directional_pending |= 1;
    if (directional <= -120) g_directional_pending |= 2;
    g_directional_remainder = int32_t(directional % 120);
}

void SetWheelPulseDuration(uint32_t microseconds) {
    std::lock_guard lock(g_lock);
    const uint32_t duration = std::min(microseconds, 1000000u);
    if (g_wheel_duration == duration) return;
    g_wheel_duration = duration; ResetWheel();
}

void AdvanceFrame(uint64_t now_us) {
    std::lock_guard lock(g_lock);
    if (!g_pc_active || (g_frame_valid && now_us <= g_frame_time)) return;
    for (size_t i = 0; i < g_held.size(); ++i) g_frame_keys[i] = g_held[i] || g_pressed[i];
    g_pressed.fill(false);
    uint64_t elapsed = g_frame_valid ? now_us - g_frame_time : 0;
    if (elapsed > 250000) ResetWheel();
    // Each direction uses the same native minimum-hold contract as legacy wheel bindings.
    for (unsigned i = 0; i < 2; ++i) {
        const uint8_t bit = uint8_t(1u << i);
        if (g_frame_directional & bit) {
            if (now_us - g_directional_started[i] >= g_wheel_duration) g_frame_directional &= uint8_t(~bit);
        } else if (g_directional_pending & bit) {
            g_frame_directional |= bit; g_directional_pending &= uint8_t(~bit); g_directional_started[i] = now_us;
        }
    }
    if (g_frame_wheel) {
        // Publish a released frame before another pulse, including one queued while held.
        if (now_us - g_wheel_started >= g_wheel_duration) g_frame_wheel = false;
    } else if (g_wheel_pending) {
        g_frame_wheel = true; g_wheel_pending = false; g_wheel_started = now_us;
    }
    auto axis = [&](int64_t delta) {
        // shortcut: mouse velocity drives the original stick; calibrate against the game's dead zone/camera limits.
        if (!elapsed || elapsed > 250000) return int16_t(0);
        return int16_t(std::clamp(double(delta) * 17066667.0 / double(elapsed), -32768.0, 32767.0));
    };
    g_frame_rx = axis(g_mouse_x); g_frame_ry = axis(-g_mouse_y);
    ++g_mouse_snapshot.generation;
    if (elapsed > 250000) {
        ++g_mouse_snapshot.active_epoch;
        g_mouse_snapshot.accumulated_x = g_mouse_snapshot.accumulated_y = 0;
    }
    g_mouse_snapshot.published_us = now_us;
    g_mouse_snapshot.dx = elapsed && elapsed <= 250000 ? int32_t(g_mouse_x) : 0;
    g_mouse_snapshot.dy = elapsed && elapsed <= 250000 ? int32_t(g_mouse_y) : 0;
    g_mouse_snapshot.accumulated_x += uint64_t(int64_t(g_mouse_snapshot.dx));
    g_mouse_snapshot.accumulated_y += uint64_t(int64_t(g_mouse_snapshot.dy));
    g_mouse_snapshot.active = !g_menu_mode;
    g_mouse_x = g_mouse_y = 0; g_frame_time = now_us; g_frame_valid = true;
}

void Init() {
#ifdef XBE_RELEASE
    SDL_SetLogOutputFunction(ReportSdlError, nullptr);
    SDL_SetHintWithPriority(SDL_HINT_LOGGING, "error", SDL_HINT_OVERRIDE);
#endif
    {
        std::lock_guard lock(g_lock);
        // Android: a phone may have no keyboard or mouse at all. The PC is not connected until the first real
        // key, mouse or wheel event proves one is present (Key/Mouse/Wheel set it); the SDK's Windows host sets
        // it here because a PC always has a keyboard.
        g_pc_connected = false;
        // The activity launches in the foreground, so PC input starts active; focus events maintain it after.
        g_pc_active = true;
        g_foreground = true;
    }
    // No SDL_Init here: main.cpp already started SDL (video, events, gamepad, audio, sensor). No joystick hints
    // either: the Windows-only WGI/XINPUT/DIRECTINPUT/RAWINPUT ones do not apply, and the joystick thread must
    // stay off so plug events keep arriving on the main thread's event loop (OnPadEvent).
    int v = SDL_GetVersion();
    LOGI("input: SDL %d.%d.%d", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v));
    std::lock_guard lock(g_lock);
    g_sdl = true;
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; i++) AddPad(ids[i]);
        SDL_free(ids);
    }
}

// v23: the Sight (aim) state for the aim/fog diagnostic — vulkan.cpp
// reads it to gate the `aim: draw` log. Set in Poll() below.
bool AimHeld() { return g_aim_held.load(std::memory_order_relaxed); }

// android debug: a scripted controller. /storage/emulated/0/Darkwatch/pad.txt holds lines "<port> <buttons hex>
// <lx> <ly> <rx> <ry>", buttons as the input: log's mask (low byte digital, high byte A B X Y RB LB LT RT). A port
// with a line is connected and plays it; with no file nothing changes. Written over adb to test co-op unattended.
struct ScriptPad { bool on = false; uint16_t buttons = 0; int16_t lx = 0, ly = 0, rx = 0, ry = 0; };
ScriptPad g_script[4];
void ReadScript() {
    if constexpr (!kDebugTools) return;
    static auto last = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::milliseconds(30)) return;
    last = now;
    ScriptPad next[4];
    if (FILE* f = std::fopen("/storage/emulated/0/Darkwatch/pad.txt", "r")) {
        int port, lx, ly, rx, ry; unsigned buttons;
        char line[128];
        while (std::fgets(line, sizeof(line), f))
            if (std::sscanf(line, "%d %x %d %d %d %d", &port, &buttons, &lx, &ly, &rx, &ry) == 6 && port >= 0 && port < 4)
                next[port] = {true, uint16_t(buttons), int16_t(lx), int16_t(ly), int16_t(rx), int16_t(ry)};
        std::fclose(f);
    }
    for (int i = 0; i < 4; ++i) g_script[i] = next[i];
}
void ApplyScript(int port, Pad& p) {
    if constexpr (!kDebugTools) return;
    if (port < 0 || port >= 4 || !g_script[port].on) return;
    const auto& s = g_script[port];
    p.connected = true;
    p.buttons |= s.buttons & 0xFF;
    for (unsigned i = 0; i < 8; ++i) if (s.buttons & (1u << (i + 8))) p.analog[i] = 0xFF;
    if (s.lx) p.lx = s.lx;
    if (s.ly) p.ly = s.ly;
    if (s.rx) p.rx = s.rx;
    if (s.ry) p.ry = s.ry;
}

Pad Poll(int port, bool notify_title) {
    Pad p;
    bool captured = false;
    {
        std::lock_guard lock(g_lock);
        const bool updated = UpdatePads();
        if (port == 0) SelectSinglePlayerController(updated);
        const int physical = PhysicalPort(port);
        p = ReadPhysical(physical);
        ReadScript();
        ApplyScript(port, p);
        if (logx::SessionEnabled() && port >= 0 && port < 4) {
            static uint32_t previous[4]{~0u, ~0u, ~0u, ~0u};
            const uint32_t state = ButtonMask(p) | (uint32_t(p.connected) << 16);
            if (state != previous[port]) {
                LOGI("input: guest_port=%d physical_port=%d connected=%u buttons=%04X menu=%u pc_active=%u capture_port=%d", port, physical, unsigned(p.connected), ButtonMask(p), unsigned(g_menu_mode), unsigned(g_pc_active), g_pad_capture_port);
                previous[port] = state;
            }
        }
        if (physical >= 0 && (!g_single_player_controller || physical == 0)) PhysicalActivity(p, physical);
        if (CapturePad(port, p)) { const bool connected = p.connected; p = {}; p.connected = connected; captured = true; }
        else { FilterPad(port, physical, p); if (port == 0) MergePc(p); }
    }
    if (!captured) {
        // Port 0 also takes the loose controller (Android key/axis events without an SDL device) and the touch
        // controls. Skipped while a pad capture owns the poll: the capture reads the physical pad alone.
        if (port == 0) MergeLoose(p);
        ShapeSticks(p);
        // a controller pushed past a rest, not just plugged in
        constexpr int16_t kStickPushed = 16000;
        auto pushed = [](int16_t v) { return v > kStickPushed || v < -kStickPushed; };
        bool analog = std::any_of(std::begin(p.analog), std::end(p.analog), [](uint8_t a) { return a > 0x20; });
        if (p.buttons || analog || pushed(p.lx) || pushed(p.ly) || pushed(p.rx) || pushed(p.ry)) touch::PadUsed();
        touch::Apply(port, p);
        // v5: the touch controls ARE port 0's controller. A real pad stays connected between presses,
        // but Apply only sets connected while a button is held, so the 250 ms UpdatePorts sampler and
        // the game's open/close logic (sub_001FCD9F) saw port 0 flicker and short taps often never
        // reached the guest (XInputGetState returned 1167 between presses). Keep the port open.
        if (port == 0) p.connected = true;
        if (logx::SessionEnabled() && port >= 0 && port < 4) {
            // v5: the input: line above logs before Apply, so it never showed touch presses; log the
            // guest-visible state (after Apply) so the next log proves a tap reaches the game.
            static uint32_t previous_touch[4]{~0u, ~0u, ~0u, ~0u};
            const uint32_t touch_state = ButtonMask(p) | (uint32_t(p.connected) << 16);
            if (touch_state != previous_touch[port]) {
                LOGI("input: touch guest_port=%d connected=%u buttons=%04X menu=%u", port, unsigned(p.connected), ButtonMask(p), unsigned(g_menu_mode));
                previous_touch[port] = touch_state;
            }
        }
    }
    // v23: track the Sight (aim) state from the FINAL guest-visible pad
    // (after Apply/MergePc/capture), port 0 only. The game's Default preset
    // binds SIGHT MODE to button bit 7 (RightThumb, 0x0080 in ButtonMask) —
    // that is what the touch "Aim" button sends (touch.cpp kBit+7) and what
    // a physical pad's right-stick click sends. CORRECTION to the session-23
    // reading: LT (0x4000) is Throw, not aim — the 12x 4000 lines in
    // session 23 are grenade throws; the real aim presses are the 6x 0080
    // lines (200.985, 202.774, 271.520, 272.917, 273.825, 278.083 s).
    // Transitions log here so the next log correlates aim periods with fog
    // values and draws by timestamp (same session clock as every LOGI).
    if (port == 0) {
        const bool aiming = (ButtonMask(p) & 0x0080u) != 0;
        const bool was = g_aim_held.exchange(aiming, std::memory_order_relaxed);
        // Two literal lines (not "aim: %s") so the shipped binary carries
        // the exact tags the next log is grepped for.
        if (aiming != was && logx::SessionEnabled()) {
            if (aiming) LOGI("aim: on");
            else LOGI("aim: off");
        }
    }
    if (notify_title && app::kGame.pad) app::kGame.pad(port, p);
    return p;
}

// the motors run until set again
void Rumble(int port, uint16_t left, uint16_t right) {
    if (app::kGame.rumble) app::kGame.rumble(port, left, right);
    std::lock_guard lock(g_lock);
    UpdatePads();
    port = PhysicalPort(port);
    if (port >= 0 && port < 4 && g_pads[port] && SDL_GamepadConnected(g_pads[port]))
        SDL_RumbleGamepad(g_pads[port], left, right, 0);
}

void OnPadEvent(const SDL_Event& e) {
    std::lock_guard lock(g_lock);
    if (e.type == SDL_EVENT_GAMEPAD_ADDED) AddPad(e.gdevice.which);
    else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) RemovePad(e.gdevice.which);
}

// DarkwatchActivity: the loose controller's buttons, sticks and triggers, and its letting go when the app loses the focus
extern "C" JNIEXPORT void JNICALL Java_com_cowkillers_darkwatch_DarkwatchActivity_nativeLooseKey(JNIEnv*, jclass, jint code,
                                                                                     jboolean down) {
    int bit, analog;
    LooseKey(code, bit, analog);
    if (bit < 0 && analog < 0) return;
    std::lock_guard lock(g_loose_lock);
    g_loose.seen = true;
    if (bit >= 0) g_loose.buttons = uint16_t(down ? g_loose.buttons | (1u << bit) : g_loose.buttons & ~(1u << bit));
    if (analog >= 0) g_loose.analog[analog] = down ? 0xFF : 0;
}

extern "C" JNIEXPORT void JNICALL Java_com_cowkillers_darkwatch_DarkwatchActivity_nativeLooseAxes(JNIEnv*, jclass, jfloat lx,
                                                                                      jfloat ly, jfloat rx, jfloat ry,
                                                                                      jfloat lt, jfloat rt, jfloat hx,
                                                                                      jfloat hy) {
    std::lock_guard lock(g_loose_lock);
    g_loose.seen = true;
    g_loose.lx = lx, g_loose.ly = ly, g_loose.rx = rx, g_loose.ry = ry;
    g_loose.lt = lt, g_loose.rt = rt, g_loose.hx = hx, g_loose.hy = hy;
}

extern "C" JNIEXPORT void JNICALL Java_com_cowkillers_darkwatch_DarkwatchActivity_nativeLooseRelease(JNIEnv*, jclass) {
    std::lock_guard lock(g_loose_lock);
    bool seen = g_loose.seen;
    g_loose = {};
    g_loose.seen = seen;
}

// SDL intake for the main thread's event loop (main.cpp Dispatch): keyboard, mouse, wheel and focus events, as the
// SDK's Windows host feeds them from its window proc (runtime/app/main.cpp WndProc/SyncInput/Pace). The game thread
// never sees SDL events directly; it reads the published snapshot through Poll/PcActionDown/GetMouseSnapshot.
// Gamepad add/remove delegate to OnPadEvent (idempotent: AddPad/RemovePad ignore repeats).
// SyncInput, as on Windows: every input event re-asserts the foreground state before the event is fed, so a
// menu's SetActive(false) (the hooks call it on every Poll while a menu owns the pad) only suppresses input until
// the next event instead of killing the keyboard for good. There is no ImGui WantCaptureKeyboard gate here, as
// the Windows host has: if an ImGui panel ever needs exclusive keys, gate the OnSdlEvent call in Dispatch.
void OnSdlEvent(const SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            const bool down = e.type == SDL_EVENT_KEY_DOWN;
            const uint32_t vk = uint32_t(darkwatch::SdlScancodeToVk(e.key.scancode));
            if (!vk) return;
            // A modifier held with the key, as the Windows host passes from GetKeyState.
            const bool modified = (e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0;
            if (g_foreground) SetActive(true);
            if (down) NotePcActivity();
            Key(vk, down, e.key.repeat, modified);
            if (vk == VK_ESCAPE) PointerButton(VK_ESCAPE, down);
            break;
        }
        case SDL_EVENT_MOUSE_MOTION:
            if (g_foreground) SetActive(true);
            Mouse(int32_t(e.motion.xrel), int32_t(e.motion.yrel));
            if (SDL_Window* w = SDL_GetWindowFromID(e.motion.windowID)) {
                int ww = 0, hh = 0;
                SDL_GetWindowSize(w, &ww, &hh);
                PointerPosition(int32_t(e.motion.x), int32_t(e.motion.y), uint32_t(ww), uint32_t(hh));
            }
            NotePcActivity(true);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            const uint32_t vk = uint32_t(darkwatch::SdlMouseButtonToVk(e.button.button));
            if (!vk) return;
            if (g_foreground) SetActive(true);
            if (down) NotePcActivity();
            Key(vk, down);
            PointerButton(vk, down);
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            const int32_t delta = int32_t(e.wheel.y * 120.0f);
            if (!delta) return;
            if (g_foreground) SetActive(true);
            NotePcActivity();
            Wheel(delta);
            PointerWheel(delta);
            break;
        }
        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED:
            OnPadEvent(e);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            SetForeground(true);
            SetActive(true);
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
            SetActive(false);
            SetForeground(false);
            break;
        default: break;
    }
}

}  // namespace input
