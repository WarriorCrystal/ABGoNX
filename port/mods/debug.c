// Debugging aids switched on by environment variables (env.txt on Switch).
// ABGO_TRACE_LANDING: log the main menu's (CXGSFE_LandingScreen) state and selected option when they change.
#include <stdio.h>
#include <stdlib.h>
#include "../rt/rt.h"
#include "../gen/decls.h"

static void landing_process(Ctx *c) {
    u32 self = R(c, 0);
    static u32 last_state = ~0u, last_opt = ~0u, last_dlg = ~0u, last_busy = ~0u;
    u32 st = MRD4(self + 0x39a4), opt = MRD4(self + 0x39ac), dlg = MRD4(self + 0xcc9c), busy = MRD1(self + 0xcca4);
    if (st != last_state || opt != last_opt || dlg != last_dlg || busy != last_busy) {
        if (getenv("ABGO_TRACE_LANDING")[0] != '2') fprintf(stderr, "[debug] landing %08x: state %u option %d dialog %08x busy %u\n", self, st, (int)opt, dlg, busy);
        last_state = st; last_opt = opt; last_dlg = dlg; last_busy = busy;
    }
    f_002a34a4(c);
}
static void landing_touch(Ctx *c) {
    u32 self = R(c, 0), ev = R(c, 1);
    if (getenv("ABGO_TRACE_LANDING")[0] == '2') { f_002a48c4(c); return; }   // =2: silent
    fprintf(stderr, "[debug] landing touch: type %u, state %u option %d dialog %08x\n", MRD4(ev + 0x18), MRD4(self + 0x39a4), (int)MRD4(self + 0x39ac), MRD4(self + 0xcc9c));
    f_002a48c4(c);
    fprintf(stderr, "[debug]   -> %u, option %d\n", R(c, 0), (int)MRD4(self + 0x39ac));
}

void mods_debug_init(void) {
    if (getenv("ABGO_TRACE_LANDING")) { rt_override(0x2a34a4, landing_process); rt_override(0x2a48c4, landing_touch); }
}
