// CDeviceConfig: the engine's per-device settings (LOD distances, shadow map, depth pass, post-processing,
// batching, 30 fps target...). The engine fills them at start-up from a table built into the game, picked by the
// Android device name and GPU. ABGO_DUMP_DEVCFG=<frame> prints them at that frame.
// ABGO_DEVCFG=name=value,name=value overrides them after the engine has loaded its own (names as below, with or
// without the m_ prefix), for example ABGO_DEVCFG=m_iDisableWobblyBits=1,m_fCarLowLOD=10.
#include "rt.h"
#include "rt_host.h"
#include "decls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { u32 addr; const char *name; char kind; } DevField;
static const DevField k_fields[] = {
    {0xa2f394u, "m_fFogColourB", 'f'},
    {0xa2f39cu, "m_fCarLowLOD", 'f'},
    {0xa2f3a4u, "m_iAudioProfile", 'i'},
    {0xa2f3acu, "m_fCarMediumLOD", 'f'},
    {0xa2f3b4u, "m_fCarCullLOD", 'f'},
    {0xa2f3bcu, "m_bTarget30FPS", 'b'},
    {0xa2f3c0u, "m_bPostProcessDOFGame", 'b'},
    {0xa2f3c4u, "m_bLowQualityPhysics", 'b'},
    {0xa2f3c8u, "m_fFogExponent", 'f'},
    {0xa2f3d0u, "m_fFogStart", 'f'},
    {0xa2f3d8u, "m_fFogEnd", 'f'},
    {0xa2f3e0u, "m_iFEShaderLODDrop", 'i'},
    {0xa2f3e8u, "m_bBatchRenerGameItemsCPUTransform", 'b'},
    {0xa2f3ecu, "m_bFogAlternateDebug", 'b'},
    {0xa2f3f0u, "m_iShaderLODDrop", 'i'},
    {0xa2f3f8u, "m_bPostProcessDOFFE", 'b'},
    {0xa2f3fcu, "s_bBuggyPVRDriver", 'b'},
    {0xa2f400u, "m_bPostProcessRipple", 'b'},
    {0xa2f404u, "m_fVFXLimit", 'f'},
    {0xa2f40cu, "m_bFogMainDebug", 'b'},
    {0xa2f410u, "m_bRenderSkidmarks", 'b'},
    {0xa2f414u, "m_iDisableWobblyBits", 'i'},
    {0xa2f41cu, "m_bRenderImpactEffects", 'b'},
    {0xa2f420u, "m_fSmackableLODLow", 'f'},
    {0xa2f428u, "m_fFogIntensity", 'f'},
    {0xa2f430u, "m_bBatchRenderCoins", 'b'},
    {0xa2f434u, "m_bPostProcessDOFIntroPan", 'b'},
    {0xa2f438u, "m_fFogColourR", 'f'},
    {0xa2f440u, "m_bBatchRenderCharacters", 'b'},
    {0xa2f444u, "m_bDepthPass", 'b'},
    {0xa2f448u, "m_bDisableTopLOD", 'b'},
    {0xa2f44cu, "m_bBatchRenderCharactersCPUTransform", 'b'},
    {0xa2f450u, "m_bBatchRenderFruitRushTokens", 'b'},
    {0xa2f454u, "m_bPostProcessPauseBlur", 'b'},
    {0xa2f458u, "m_fFogColourG", 'f'},
    {0xa2f460u, "m_bPostProcessBloom", 'b'},
    {0xa2f464u, "m_bRestrictDrawDist", 'b'},
    {0xa2f468u, "m_bPostProcessMotionBlur", 'b'},
    {0xa2f46cu, "m_fScale3D_Y", 'f'},
    {0xa2f474u, "m_bSoftParticles", 'b'},
    {0xa2f478u, "m_fSmackableLODMed", 'f'},
    {0xa2f480u, "m_bRenderShadowMap", 'b'},
    {0xa2f484u, "m_iShadowMapSize", 'i'},
    {0xa2f48cu, "m_bDiscardMip", 'b'},
    {0xa2f490u, "m_bBatchRenderCharactersGarage", 'b'},
    {0xa2f494u, "m_fScale3D_X", 'f'},
    {0xa2f49cu, "m_bPostProcessBloomFE", 'b'},
    {0xa2f4a0u, "m_bTarget60FPSFE", 'b'},
    {0xa2f4a4u, "m_bPostProcessFEBlur", 'b'},
    {0xa2f4a8u, "m_bRenderLensflares", 'b'},
};
void devcfg_dump(void) {
    for (unsigned i = 0; i < sizeof k_fields / sizeof *k_fields; i++) {
        const DevField *f = &k_fields[i];
        // each setting is {u8 set; u8 value} (booleans) or {u8 set; pad; 4-byte value} (numbers)
        u32 v = MRD4(f->addr + 4);
        if (f->kind == 'f') fprintf(stderr, "[devcfg] %-40s set %u  %g\n", f->name, MRD1(f->addr), F32(v));
        else if (f->kind == 'i') fprintf(stderr, "[devcfg] %-40s set %u  %d\n", f->name, MRD1(f->addr), (int)v);
        else fprintf(stderr, "[devcfg] %-40s set %u  %u\n", f->name, MRD1(f->addr), MRD1(f->addr + 1));
    }
}

// The port's own choices, from settings.ini performance= (ABGO_DEVCFG comes after them). Both are options the
// engine has for slower phones:
// - m_iDisableWobblyBits: 1 = the other racers' and ghosts' karts get no wobbly-bit physics (the player's
//   kart keeps them; 2 would drop them there too). In an 8-racer race in Eden, about a fifth of the render
//   thread's game code.
// - m_bLowQualityPhysics: the physics step is 1/60 s instead of 1/120 s.
int platform_performance(void);
static const char *const k_perf[] = {"", "m_iDisableWobblyBits=1", "m_iDisableWobblyBits=1,m_bLowQualityPhysics=1"};

static void apply_list(const char *list, const char *from) {
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", list);
    for (char *tok = strtok(buf, ", ;"); tok; tok = strtok(NULL, ", ;")) {
        char *eq = strchr(tok, '=');
        if (!eq) continue;
        *eq = 0;
        const char *name = tok, *val = eq + 1;
        const DevField *f = NULL;
        for (unsigned i = 0; i < sizeof k_fields / sizeof *k_fields; i++) {
            const char *n = k_fields[i].name;
            if (!strcmp(n, name) || (!strncmp(n, "m_", 2) && !strcmp(n + 2, name))) { f = &k_fields[i]; break; }
        }
        if (!f) { fprintf(stderr, "[devcfg] %s: no setting %s\n", from, name); continue; }
        MWR1(f->addr, 1);
        if (f->kind == 'f') { float v = strtof(val, NULL); u32 u; memcpy(&u, &v, 4); MWR4(f->addr + 4, u); }
        else if (f->kind == 'i') MWR4(f->addr + 4, (u32)strtol(val, NULL, 0));
        else MWR1(f->addr + 1, atoi(val) != 0);
        fprintf(stderr, "[devcfg] %s: %s = %s\n", from, f->name, val);
    }
}

void f_00239dbc(Ctx *c) {             // CDeviceConfig::LoadDeviceConfigFile(const char *)
    f_00239dbc_orig(c);
    int lvl = platform_performance();
    if (lvl > 0 && lvl <= 2) apply_list(k_perf[lvl], "settings.ini performance");
    const char *e = getenv("ABGO_DEVCFG");
    if (e) apply_list(e, "ABGO_DEVCFG");
}
