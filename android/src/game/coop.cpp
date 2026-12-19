#include "common/coop.h"
#include "core/input.h"
#include "cpu/x86_context.h"
#include "kernel/memory.h"
#include "kernel/kernel.h"
#include "common/language.h"
#include "core/log.h"
#include <cstring>

namespace {
bool HasLiteral(const X86Context& ctx, const uint8_t* base, uint32_t expected) {
    if (!base || !ctx.esp || uint64_t(ctx.esp)+4 > (uint64_t(1)<<32) ||
        !mem::IsCommitted(ctx.esp) || !mem::IsCommitted(ctx.esp+3)) return false;
    uint32_t value;
    std::memcpy(&value,base+ctx.esp,4);
    return value == expected;
}
void ReplaceLiteral(X86Context& ctx, uint8_t* base, uint32_t expected, uint32_t replacement) {
    if (HasLiteral(ctx,base,expected)) std::memcpy(base+ctx.esp,&replacement,4);
}
}

// v2.0 coop.ips frontend edits, applied before the original owned-string APIs.
void DarkwatchCoopLabel(X86Context& ctx, uint8_t* base) {
    ReplaceLiteral(ctx,base,0x429868,0x42A688); // XBL_XboxLive -> GEN_COOP
}
void DarkwatchCoopProfile(X86Context& ctx, uint8_t* base) {
    if (HasLiteral(ctx,base,0x4298F8)) {
        // Reserve the PC slot before versus scans devices, including later hot-plugs.
        input::SetSinglePlayerController(false);
        input::SetCoopKeyboard(!input::GetLastDevice().controller);
    }
    ReplaceLiteral(ctx,base,0x4298F8,0x429918); // Xbox local profile-selection page.
}
void DarkwatchCoopCallback(X86Context& ctx, uint8_t*) {
    if(ctx.esi==0xEA88F) ctx.esi=0xEA939;
}
void DarkwatchCoopEnter(X86Context& ctx, uint8_t* base) {
    if (HasLiteral(ctx,base,0x4298B8)) {
        input::SetSinglePlayerController(false);
        input::SetCoopKeyboard(!input::GetLastDevice().controller);
    }
}
void DarkwatchCoopTextureQuality(X86Context& ctx, uint8_t* base) {
    // Keep the full single-player dictionary; the optional HD pack still overrides it.
    if (ctx.esi == 1) ReplaceLiteral(ctx,base,1,0);
}
void DarkwatchCoopParticipants(X86Context& ctx, uint8_t* base) {
    if (!base || ctx.ebp < 0x84 || !ctx.esi || ctx.esi > 0xFFFFFFFC ||
        ctx.ebx != 0 || (ctx.edi != 0 && ctx.edi != 0x20) ||
        ctx.eax != ctx.ebp-0xC || ctx.esp != ctx.ebp-0x84 ||
        !mem::IsCommitted(ctx.esi) || !mem::IsCommitted(ctx.esi+3) ||
        !mem::IsCommitted(ctx.ebp-0xC) || !mem::IsCommitted(ctx.ebp-5)) return;
    uint32_t vtable, count;
    std::memcpy(&vtable,base+ctx.esi,4);
    std::memcpy(&count,base+ctx.ebp-8,4);
    if (vtable != 0x429D38 || base[ctx.ebp-0xC] != 0xF || count != 4) return;
    // This page creates two players; unused ports must not trigger disconnect prompts.
    base[ctx.ebp-0xC] = 3;
    count = 2;
    std::memcpy(base+ctx.ebp-8,&count,4);
}
namespace darkwatch {
void ResetCoopInput() {
    input::SetCoopKeyboard(false);
    input::SetSinglePlayerController(true);
}
}

// android: COOPERATIVE LAN, the Select Mode popup's third option. EA939 already serves both
// authored options by index (0 split screen, 1 co-op); index 2 falls through it untouched.
uint32_t DarkwatchCharacterMenuOwnerForLan(const uint8_t* base);
void DarkwatchCoopLanOpen(uint32_t owner);
namespace {
constexpr char kLanLabel[] = "~COOPERATIVE LAN";
}
void DarkwatchCoopLanOption(X86Context& ctx, uint8_t* base) {
    // EAB0E: both authored options are in, before the popup's cancel callback
    if (!base || ctx.esi != 0xEA939 || !ctx.ebx || !mem::IsCommitted(ctx.ebx) ||
        ctx.esp < 0x1000 || !mem::IsCommitted(ctx.esp - 0x200) || !mem::IsCommitted(ctx.esp - 1)) return;
    X86Context call = ctx;
    const uint32_t scratch = ctx.esp - 0x100;  // label text and its owned reference, below the caller's frame
    std::memset(base + scratch, 0, 0x60);
    // the game's own option names come from the text catalogue; this literal follows the same language
    constexpr char kLanLabelPt[] = "~COOPERATIVO LAN";
    if (darkwatch::language::Portuguese()) std::memcpy(base + scratch, kLanLabelPt, sizeof(kLanLabelPt));
    else std::memcpy(base + scratch, kLanLabel, sizeof(kLanLabel));
    const uint32_t ref = scratch + 0x40;
    call.esp = scratch - 0x10;
    call.ecx = ref;
    kernel::CallGuest(call, 0x138FA, {scratch});
    // the option callback, by value as EA8D3 builds it: {vtable, owner, function, 0, enabled}
    call.ecx = ctx.ebx;
    kernel::CallGuest(call, 0x1EC330, {ref, 0x42A65C, ctx.edi, ctx.esi, 0, 1});
    call.ecx = ref;
    kernel::CallGuest(call, 0x11C1A, {});
}
void DarkwatchCoopLanChosen(X86Context& ctx, uint8_t* base) {
    // EA972, inside EA939 once index 0 is ruled out: [ebp+8] is the chosen option
    if (!base || ctx.ebp < 0x10 || !mem::IsCommitted(ctx.ebp + 8)) return;
    uint32_t index;
    std::memcpy(&index, base + ctx.ebp + 8, 4);
    if (index != 2) return;
    // the popup is still up here, so Main is not the active page yet: EA939's this ([ebp-4], the
    // pushed ecx) names the owner, and the window opens once the popup has gone
    uint32_t owner = 0, type = 0;
    if (mem::IsCommitted(ctx.ebp - 4)) std::memcpy(&owner, base + ctx.ebp - 4, 4);
    if (!owner || !mem::IsCommitted(owner) || (std::memcpy(&type, base + owner, 4), type != 0x42A608))
        owner = DarkwatchCharacterMenuOwnerForLan(base);
    LOGI("lan: chosen from Select Mode, owner %08X type %08X", owner, type);
    DarkwatchCoopLanOpen(owner);
}
