// Keyboard and controller steering. CPlayer::ProcessInput(this, dt) reads touches (or tilt) and calls
// CCar::SetSteering(car, s), s in -1 (left) .. 1 (right), car = this+0x28. After it has run, steering
// held on the keyboard or controller replaces the touch value; with nothing held the game's own wins.
#include "rt.h"
#include "decls.h"
#include "platform.h"
#include <string.h>

void f_0016f5f4(Ctx *c) {               /* CPlayer::ProcessInput(float) */
    u32 self = R(c, 0);
    f_0016f5f4_orig(c);
    platform_note_race();
    float s;
    if (!platform_steer(&s)) return;
    u32 car = MRD4(self + 0x28), bits;
    if (!car) return;
    memcpy(&bits, &s, 4);
    SETR(c, 0, car); SETR(c, 1, bits);  /* softfp: the float goes in r1 */
    f_001ad89c(c);                      /* CCar::SetSteering(float) */
}

void f_0016fea0(Ctx *c) {               /* CPlayer::UpdateSlingshotLaunch(float): A / Space pull the slingshot now */
    platform_note_slingshot();
    f_0016fea0_orig(c);
}

// The race HUD sets "ability pressed" (byte 0x54bd) from a tap on the ability button; RT / E set it too,
// so the game's own checks, costs and button update all run as for a tap.
void f_003548d4(Ctx *c) {               /* CXGSFE_HUDPlayerElements::ProcessInput() */
    u32 self = R(c, 0);
    f_003548d4_orig(c);
    platform_note_hud();
    if (platform_take_ability()) MWR1(self + 0x54bd, 1);
}

// Start (the controller's menu button) toggles pause the way the HUD's pause button does. Byte 0x3a40 of
// the race screen is its "paused" flag (set by PauseGame, cleared by UnpauseGame).
void f_0029e53c(Ctx *c) {               /* CXGSFE_InGameScreen::Process(float) */
    u32 self = R(c, 0);
    f_0029e53c_orig(c);
    platform_note_ingame();
    if (!platform_take_pause()) return;
    if (MRD1(self + 0x3a40)) { SETR(c, 0, self); SETR(c, 1, 0); f_0029b5ec(c); return; }   /* UnpauseGame(false) */
    SETR(c, 0, self); f_002968d4(c);                                                        /* IsPauseGameAvailable */
    if (R(c, 0) & 0xff) { SETR(c, 0, self); f_0029bb64(c); }                                /* PauseGame */
}
