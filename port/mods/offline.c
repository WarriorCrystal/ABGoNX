// Offline play (same change as patches/offline.json on Android):
// CGameUpdater::OnCheckForUpdateComplete(int &result, list) sets result = 1 ("up to date") and returns,
// so the download screen goes straight on; all content is already installed.
#include "rt.h"
#include "decls.h"

void f_0023c2b8(Ctx *c) {
    MWR4(R(c, 0), 1);
}

// Skynest analytics: processPendingEvents (a worker thread, every 0.8 s) writes the queued events into the
// encrypted registry and uploads the stored logs, each upload asking for an access token, i.e. a full offline
// login attempt that decrypts and re-encrypts the whole registry. Offline that never succeeds and only burns
// CPU while holding the Identity lock the front end needs. Skip it: the (few, small) events stay queued in memory.
void f_00818e94(Ctx *c) {
    (void)c;
}
