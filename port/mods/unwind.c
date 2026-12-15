// C++ exceptions. The guest's own ARM EHABI unwinder (libgcc, recompiled) runs as-is; its final
// step, restore_core_regs, loads the landing pad's registers and "jumps" there. The recompiled
// version only loads the registers: this hook records the target so that the calls return up to
// the frame that owns the landing pad, which then resumes there (see CALLE in rt.h).
#include "../rt/rt.h"
#include "../gen/decls.h"

void f_008ebf74(Ctx *c) {
    f_008ebf74_orig(c);
    c->unwind_pc = RD4(c, 0x5c);
}
