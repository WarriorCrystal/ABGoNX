// Frame-rate fixes.
#include "rt.h"
#include "rt_host.h"
#include "decls.h"
#include <stdio.h>

// AES::Encrypt / Decrypt (the Skynest registry): see mods/aes.c.

// XGSPresentScene sleeps until each frame lasted 16.67 ms x (interval + 1), interval being a global the
// game sets to 1 (30 fps); -1 skips that limiter. The port caps the frame rate itself (settings.ini, Ctrl+F).
#define XGS_SWAP_INTERVAL 0x00a6e43cu
void f_004283f0(Ctx *c) {               /* XGSPresentScene(bool) */
    static int logged;
    if (logged < 3) { logged++; fprintf(stderr, "[mods] engine swap interval was %d\n", (int)MRD4(XGS_SWAP_INTERVAL)); }
    MWR4(XGS_SWAP_INTERVAL, 0xffffffffu);
    f_004283f0_orig(c);
}

// CXGSSCUtil::DoesFileExist(name) opens the file through the engine's file system and asks IsOpen(): for a
// plain file that maps the whole file (CXGSFile_POSIXMemMap), and the sound setup checks every clip several
// times while loading (hundreds of MB read only to be thrown away). During the check a file mapping gets a
// placeholder instead of the file's bytes (posix.c); opening, and so the answer, is unchanged.
void posix_probe(int on);
void f_0044961c(Ctx *c) {
    posix_probe(1);
    f_0044961c_orig(c);
    posix_probe(0);
}

