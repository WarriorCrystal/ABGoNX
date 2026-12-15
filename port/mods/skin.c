// CXGSModel::ProcessPhysiqueVert, native. The engine skins its characters and karts on the CPU, one call per
// vertex; in a race with a full grid this is the biggest single cost (about a third of the busy time), and the
// recompiled version pays for emulated NEON loads and the per-call stack checks on every vertex.
// Same operations in the same order as the original (vmla = multiply, then add, each rounded: no fused ops).
// ABGO_SKIN_CHECK=1 runs the recompiled original as well for the first 200000 vertices and counts differences.
#include "rt.h"
#include "rt_host.h"
#include "decls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline float fl(u32 a) { float f; memcpy(&f, G(a), 4); return f; }
static inline void stf(u32 a, float f) { memcpy(G(a), &f, 4); }

// r = m[12..14] + m[0..2]*x + m[4..6]*y + m[8..10]*z (the matrix's rows; the 4th lane is never stored)
static inline void xform(u32 m, const float p[3], float r[3], int translate) {
    float a[16]; memcpy(a, G(m), 64);
    for (int k = 0; k < 3; k++) {
        float v = translate ? a[12 + k] : 0.f;
        v = translate ? v + a[k] * p[0] : a[k] * p[0];
        v = v + a[4 + k] * p[1];
        v = v + a[8 + k] * p[2];
        r[k] = v;
    }
}

// (this, CXGSMatrix32 *normalMatrix, CXGSMatrix32 *bones, float *outPos, float *outNormal, int mesh, int vertex)
static void skin(u32 self, u32 nmat, u32 bones, u32 outp, u32 outn, u32 mesh, u32 v) {
    u32 phys_tab = MRD4(self + 0xf4);
    u32 md = MRD4(MRD4(self + 0x138) + 4 * mesh);              // the mesh: positions at +0x1c, normals at +0x20
    u32 pos = MRD4(md + 0x1c) + 12 * v;
    float p[3] = {fl(pos), fl(pos + 4), fl(pos + 8)};
    u32 phys = phys_tab ? MRD4(phys_tab + 12 * mesh + 8) : 0;
    if (phys) {
        u32 e = phys + 40 * v;                                  // float weight[8]; u8 bone[8] (255 ends the list)
        float t[3], o[3];
        xform(bones + 64u * MRD1(e + 0x20), p, t, 1);
        float w = fl(e);
        for (int k = 0; k < 3; k++) o[k] = t[k] * w;
        for (int i = 1; i < 8; i++) {
            u32 b = MRD1(e + 0x20 + i);
            if (b == 255) break;
            xform(bones + 64u * b, p, t, 1);
            w = fl(e + 4 * i);
            for (int k = 0; k < 3; k++) o[k] = o[k] + w * t[k];
        }
        stf(outp, o[0]); stf(outp + 4, o[1]); stf(outp + 8, o[2]);
    } else if (nmat) {                                          // no skin: the object's matrix
        float o[3]; xform(nmat, p, o, 1);
        stf(outp, o[0]); stf(outp + 4, o[1]); stf(outp + 8, o[2]);
    } else memcpy(G(outp), G(pos), 12);
    if (outn) {
        u32 n = MRD4(md + 0x20) + 12 * v;
        if (nmat) {
            float q[3] = {fl(n), fl(n + 4), fl(n + 8)}, o[3];
            xform(nmat, q, o, 0);
            stf(outn, o[0]); stf(outn + 4, o[1]); stf(outn + 8, o[2]);
        } else memcpy(G(outn), G(n), 12);
    }
}

void f_004028a0(Ctx *c) {
    u32 sp = RD4(c, REG_sp);
    u32 self = R(c, 0), nmat = R(c, 1), bones = R(c, 2), outp = R(c, 3);
    u32 outn = MRD4(sp), mesh = MRD4(sp + 4), v = MRD4(sp + 8);
    static int check = -1; static long checked, bad;
    if (check < 0) check = getenv("ABGO_SKIN_CHECK") != NULL;
    if (!check || checked >= 200000) { skin(self, nmat, bones, outp, outn, mesh, v); return; }
    skin(self, nmat, bones, outp, outn, mesh, v);
    unsigned char mine[24]; memcpy(mine, G(outp), 12); if (outn) memcpy(mine + 12, G(outn), 12);
    f_004028a0_orig(c);
    int diff = memcmp(mine, G(outp), 12) || (outn && memcmp(mine + 12, G(outn), 12));
    if (diff && bad++ < 5) fprintf(stderr, "[mods] skin check: vertex %u of mesh %u differs\n", v, mesh);
    if (++checked % 50000 == 0 || checked == 200000) fprintf(stderr, "[mods] skin check: %ld vertices, %ld differ\n", checked, bad);
}
