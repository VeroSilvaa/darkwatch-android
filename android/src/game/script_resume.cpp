#include "cpu/x86_ops.h"
#include "core/log.h"
#include "kernel/kernel.h"

X86_EXTERN_FUNC(__imp__sub_00222DBC);

X86_FUNC(sub_00222DBC) {
    // This protected call saves its resume ESP 0x58 bytes below the entry stack.
    const uint32_t resume_esp = ctx.esp - 0x58u;
    try {
        __imp__sub_00222DBC(ctx, base);
    } catch (const X86Resume& resume) {
        if (resume.target != 0x222DE4u || resume.esp != resume_esp) throw;
        x86_resume(ctx, base, resume);
    }
}

void DarkwatchScriptResume(X86Context& ctx, uint8_t* base) {
    // The original longjmp must discard nested host calls, not return to abort.
    const uint32_t target = x86_read32(ctx, base, ctx.edx + 0x14u);
    if (target == 0x222DE4u) throw X86Resume{target, ctx.esp};
}

#ifndef XBE_RELEASE
extern bool DarkwatchOnlineCampaignTriggerContext(const X86Context& ctx, const uint8_t* base);
#else
static bool DarkwatchOnlineCampaignTriggerContext(const X86Context&, const uint8_t*) { return false; }
#endif
X86_EXTERN_FUNC(__imp__sub_00223773);
X86_EXTERN_FUNC(__imp__sub_0021EDE3);

// A script's Exit. A message to an actor that is not there (2240D5, for the SendMsg calls through 8F1BE) ends the
// script with it. In LAN co-op the other player's body arrives after the level starts, and goes away for a moment
// when that player dies, while the scripts already ask GetPlayer(1) about it (M03_C_Damage_Cassidy_ACS, on its first
// frame): there the message is only not sent, as for an empty hand, and the script goes on.
X86_FUNC(sub_00223773) {
    if (x86_read32(ctx, base, ctx.esp) == 0x2241FBu && x86_read32(ctx, base, ctx.ebp + 4u) == 0x8F1D5u &&
        DarkwatchOnlineCampaignTriggerContext(ctx, base)) {
        static unsigned noted = 0;
        if (noted++ < 8) LOGI("lan: a level script asked about a player who is not here now; it goes on");
        ctx.eax = 0; ctx.esp += 4;
        return;
    }
    __imp__sub_00223773(ctx, base);
}

// Sleep's pause (script object in ecx: +8 Lua thread, +20 mark, 76123 running, 76125 ended). An ended script that
// still runs did not pause here, so an endless watch loop never gave the game back: let it go; it is not resumed.
X86_FUNC(sub_0021EDE3) {
    const uint32_t thread = x86_read32(ctx, base, ctx.ecx + 8u);
    if (thread && x86_read32(ctx, base, ctx.ecx + 0x20u) == 0x76125u) {
        static unsigned noted = 0;
        if (noted++ < 8) LOGI("script: an ended script reached its pause; released");
        X86Context call = ctx;
        const uint32_t result = kernel::CallGuest(call, 0x22346B, {thread, 0});
        ctx.eax = result; ctx.esp += 4;
        return;
    }
    __imp__sub_0021EDE3(ctx, base);
}
