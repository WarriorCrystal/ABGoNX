// Offline conveniences.
// Free purchases: CXGSFE_BaseScreen::MakePurchase(product) checks debug setting 95 first; when it is on, the
// engine grants the product at once with CPaymentManager::AddPurchase instead of going to the store.
// Jenga: normally unlocked by a purchase (CPlayerInfo byte 0x2864); it is set on first query, so it is also saved.
#include "rt.h"
#include "decls.h"
#include <stdio.h>

#define DEBUG_FREE_PURCHASES 95

void f_0025ba3c(Ctx *c) {               /* CDebugManager::GetDebugBool(EDebugSetting_Bool) */
    u32 which = R(c, 0);
    f_0025ba3c_orig(c);
    if (which == DEBUG_FREE_PURCHASES) SETR(c, 0, 1);
}

void f_00177b24(Ctx *c) {               /* CPlayerInfo::IsJengaUnlocked() const */
    MWR1(R(c, 0) + 0x2864, 1);
    SETR(c, 0, 1);
}

// Cheaper gem karts. Kart table (CMetagameManager, filled from XML): groups 0x1488 bytes apart, kart count at
// group+0xcc; kart k at group + 0x150 + k*0xa0: name tag +0, cost type +0x24 (0 coins, 1 gems, 2 special),
// coin cost +0x44, gem cost +0x48. Gem prices become a tenth, rounded to 5 (2500 -> 250, 349 -> 35).
#define GEM_PRICE_DIVISOR 10

void f_0013f438(Ctx *c) {               /* CMetagameManager::ReadKartTypeDataFromXML() */
    u32 m = R(c, 0);
    f_0013f438_orig(c);
    int groups = (int)MRD4(m + 0xc4), changed = 0;
    for (int g = 0; g < groups && g < 64; g++) {
        int n = (int)MRD4(m + (u32)g * 0x1488 + 0xcc);
        for (int k = 0; k < n && k < 64; k++) {
            u32 e = m + (u32)g * 0x1488 + 0x150 + (u32)k * 0xa0;
            int gems = (int)MRD4(e + 0x48);
            if (MRD4(e + 0x24) != 1 || gems <= 0) continue;
            int cheap = (gems + GEM_PRICE_DIVISOR * 5 / 2) / (GEM_PRICE_DIVISOR * 5) * 5;
            if (cheap < 5) cheap = 5;
            MWR4(e + 0x48, (u32)cheap);
            changed++;
        }
    }
    fprintf(stderr, "[mods] gem karts: %d prices divided by %d\n", changed, GEM_PRICE_DIVISOR);
}
