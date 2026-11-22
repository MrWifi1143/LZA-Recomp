// Legends: Arceus's boot logo ("Presented by GAME FREAK", ~3 s before the title) skipped (Settings.skip_logo, the
// launcher's "Skip the Game Freak logo at start"; larecomp.ini skip_logo, default on). Suggested on Discord.
//
// The logo is a scene of its own (boot module 0x70010e8000..; its layout bin/appli/boot/bin/glogo_00_lyt.bin) next
// to the boot background's, which goes on loading the title meanwhile. Its update PLA_GLOGO_UPDATE (scene) steps
// [scene+0x98]: 0 starts a fade in from black (0x7000c265c8) and moves on; 1 holds the logo for [scene+0x9c] updates,
// then starts a fade out to black (0x7000c264cc, 16 updates, from PLA_GLOGO_FADE_OUT_RET) and moves on; 2 waits for the
// fade and answers 1 (done) - the boot goes on to the title. Skipped: step 0 goes straight to 1 with nothing left to
// hold (the screen stays black - the fade in never starts), and the fade out takes one update. Nothing is loaded or
// set up by these steps: the title still waits for its own loading. LARECOMP_SKIP_LOGO=0/1 overrides the setting.
#include <stdlib.h>

#include "../hle.h"
#include "../settings.h"

void rt_register_fnhook_at(uint64_t addr, int (*fn)(Cpu *c, uint64_t addr));

#define PLA_GLOGO_UPDATE 0x70010ef300ull     // (scene) -> 1 when the logo is done
#define PLA_FADE_OUT 0x7000c264cc            // (fader, ..., w5 updates, ...)
#define PLA_GLOGO_FADE_OUT_RET 0x70010ef474  // (the logo's fade out: its return address)

static int glogo_update_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    uint32_t *step = (uint32_t *)(uintptr_t)(c->x[0] + 0x98);  // [0] step, [1] updates left to hold the logo
    if (step[0] == 0) {
        step[0] = 1, step[1] = 0;
        LOG("[bootlogo] the Game Freak logo skipped (skip_logo)\n");
        c->x[0] = 0;  // (not done yet: the next update starts the fade out)
        return 1;
    }
    if (step[0] == 1) step[1] = 0;
    return 0;
}
static int fade_out_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    if (c->x[30] == PLA_GLOGO_FADE_OUT_RET) c->x[5] = 1;  // (the logo's fade out: one update)
    return 0;
}

void pla_bootlogo_configure(void) {
    const char *e = getenv("LARECOMP_SKIP_LOGO");
    if (!(e ? atoi(e) != 0 : g_settings.skip_logo)) return;
    rt_register_fnhook_at(PLA_GLOGO_UPDATE, glogo_update_hook);
    rt_register_fnhook_at(PLA_FADE_OUT, fade_out_hook);
}
