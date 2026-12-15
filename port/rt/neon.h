// NEON (Advanced SIMD) for recompiled code.
//
// The recompiler emits neon_dp(c, word) / neon_ls(c, word) for every Advanced SIMD instruction instead of
// Ghidra's p-code (which mis-decodes some, e.g. vshr.s32 F2FF0070 as "vcvt.f16.s16", and drops operands of
// others). These decode the instruction word following the ARM ARM (ARMv7-A, A7.4 / A7.7). The word is a
// compile-time constant at every call site, so Clang reduces each call to the one operation it encodes.
//
// Coverage = what libABK.so uses (tools/scripts/neon_census.py). Anything else stops with the word printed.
#pragma once
// The decoders below are always inlined: every call site passes a constant instruction word, so after inlining
// only the one operation is left. Out of line, each NEON instruction was decoded at run time.
#include "rt.h"

void rt_neon_unknown(Ctx *c, u32 w);   // rt.c

static inline u8 *DREG(Ctx *c, int n) { return c->regs + REG_d0 + 8 * (n & 31); }
#define N_VD(w) ((int)((((w) >> 22) & 1) << 4 | (((w) >> 12) & 0xf)))
#define N_VN(w) ((int)((((w) >> 7) & 1) << 4 | (((w) >> 16) & 0xf)))
#define N_VM(w) ((int)((((w) >> 5) & 1) << 4 | ((w) & 0xf)))

static inline u64 lane_get(const u8 *v, int i, int es) { u64 x = 0; memcpy(&x, v + i * es, es); return x; }
static inline void lane_set(u8 *v, int i, int es, u64 x) { memcpy(v + i * es, &x, es); }
static inline s64 sx(u64 x, int es) { int sh = 64 - 8 * es; return sh ? (s64)(x << sh) >> sh : (s64)x; }
static inline u64 ones(int es) { return es >= 8 ? ~0ull : (1ull << (8 * es)) - 1; }
static inline float lane_f(const u8 *v, int i) { float f; memcpy(&f, v + 4 * i, 4); return f; }
static inline void lane_fset(u8 *v, int i, float f) { memcpy(v + 4 * i, &f, 4); }
static inline float n_max(float a, float b) { return (a != a || b != b) ? NAN : (a > b ? a : b); }
static inline float n_min(float a, float b) { return (a != a || b != b) ? NAN : (a < b ? a : b); }
// ARMv7 FPRecipEstimate / FPRSqrtEstimate (single precision, NEON standard FPSCR: flush-to-zero, default NaN)
static inline double n_recip_est(double a) {
    int q = (int)(a * 512.0);
    double r = 1.0 / (((double)q + 0.5) / 512.0);
    int s = (int)(256.0 * r + 0.5);
    return s / 256.0;
}
static inline double n_rsqrt_est(double a) {
    int q;
    if (a < 0.5) { q = (int)(a * 512.0); double r = 1.0 / sqrt(((double)q + 0.5) / 512.0); return (int)(256.0 * r + 0.5) / 256.0; }
    q = (int)(a * 256.0);
    double r = 1.0 / sqrt(((double)q + 0.5) / 256.0);
    return (int)(256.0 * r + 0.5) / 256.0;
}
static inline float n_vrecpe(float x) {
    u32 b; memcpy(&b, &x, 4);
    u32 sign = b & 0x80000000u, exp = (b >> 23) & 0xff, frac = b & 0x7fffffu;
    u32 r;
    if (exp == 0xff && frac) r = 0x7fc00000u;                         // NaN -> default NaN
    else if (exp == 0) r = sign | 0x7f800000u;                        // zero/denormal (flushed) -> inf
    else if (exp == 0xff) r = sign;                                   // inf -> 0
    else if (exp >= 253) r = sign;                                    // result underflows -> 0 (flush)
    else {
        u64 scaled = 0x3feull << 52 | (u64)frac << 29;
        double s; memcpy(&s, &scaled, 8);
        double e = n_recip_est(s);
        u64 eb; memcpy(&eb, &e, 8);
        r = sign | (253 - exp) << 23 | (u32)((eb >> 29) & 0x7fffff);
    }
    float f; memcpy(&f, &r, 4); return f;
}
static inline float n_vrsqrte(float x) {
    u32 b; memcpy(&b, &x, 4);
    u32 sign = b & 0x80000000u, exp = (b >> 23) & 0xff, frac = b & 0x7fffffu;
    u32 r;
    if (exp == 0xff && frac) r = 0x7fc00000u;
    else if (exp == 0) r = sign | 0x7f800000u;
    else if (sign) r = 0x7fc00000u;
    else if (exp == 0xff) r = 0;
    else {
        u64 scaled = (exp & 1) ? (0x3fdull << 52 | (u64)frac << 29) : (0x3feull << 52 | (u64)frac << 29);
        double s; memcpy(&s, &scaled, 8);
        double e = n_rsqrt_est(s);
        u64 eb; memcpy(&eb, &e, 8);
        r = ((380 - exp) / 2) << 23 | (u32)((eb >> 29) & 0x7fffff);
    }
    float f; memcpy(&f, &r, 4); return f;
}
static inline u32 n_f2s(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return 0x7fffffffu;
    if (f < -2147483648.0f) return 0x80000000u;
    return (u32)(s32)f;
}
static inline u32 n_f2u(float f) {
    if (f != f || f <= 0.0f) return 0;
    if (f >= 4294967296.0f) return 0xffffffffu;
    return (u32)f;
}

// shift a lane value left by a signed amount (VSHL register form semantics)
static inline __attribute__((always_inline)) u64 n_shl_signed(u64 x, int sh, int es, int is_unsigned) {
    int bits = 8 * es;
    if (sh >= bits) return 0;
    if (sh >= 0) return (x << sh) & ones(es);
    if (-sh >= bits) return is_unsigned ? 0 : ((sx(x, es) < 0) ? ones(es) : 0);
    return is_unsigned ? (x >> -sh) : ((u64)(sx(x, es) >> -sh) & ones(es));
}

// ---------------------------------------------------------------- three registers of the same length
static inline __attribute__((always_inline)) void neon_3same(Ctx *c, u32 w) {
    int U = (w >> 24) & 1, op = (w >> 8) & 0xf, b4 = (w >> 4) & 1, size = (w >> 20) & 3, Q = (w >> 6) & 1;
    int bytes = Q ? 16 : 8, es = 1 << size, nl = bytes / es, fop = (w >> 21) & 1, fl = bytes / 4;
    u8 a[16], b[16], d[16], r[16];
    memcpy(a, DREG(c, N_VN(w)), bytes); memcpy(b, DREG(c, N_VM(w)), bytes); memcpy(d, DREG(c, N_VD(w)), bytes);
    switch (op) {
    case 0x1:
        if (!b4) goto bad;
        for (int i = 0; i < bytes; i++) {
            u8 x = a[i], y = b[i], z = d[i];
            if (!U) r[i] = size == 0 ? (x & y) : size == 1 ? (x & ~y) : size == 2 ? (x | y) : (x | ~y);     // VAND VBIC VORR VORN
            else r[i] = size == 0 ? (x ^ y) : size == 1 ? ((x & z) | (y & ~z))                            // VEOR VBSL
                      : size == 2 ? ((z & ~y) | (x & y)) : ((z & y) | (x & ~y));                           // VBIT VBIF
        }
        break;
    case 0x3:                                                     // VCGT / VCGE (integer)
        for (int i = 0; i < nl; i++) {
            u64 x = lane_get(a, i, es), y = lane_get(b, i, es);
            int t = U ? (b4 ? x >= y : x > y) : (b4 ? sx(x, es) >= sx(y, es) : sx(x, es) > sx(y, es));
            lane_set(r, i, es, t ? ones(es) : 0);
        }
        break;
    case 0x4:                                                     // VSHL (register): Vd = Vm << (s8)Vn
        if (b4) goto bad;
        for (int i = 0; i < nl; i++)
            lane_set(r, i, es, n_shl_signed(lane_get(b, i, es), (s8)lane_get(a, i, es), es, U));
        break;
    case 0x8:
        for (int i = 0; i < nl; i++) {
            u64 x = lane_get(a, i, es), y = lane_get(b, i, es), v;
            if (!b4) v = U ? x - y : x + y;                          // VSUB / VADD
            else v = U ? (x == y ? ones(es) : 0) : ((x & y) ? ones(es) : 0);   // VCEQ / VTST
            lane_set(r, i, es, v & ones(es));
        }
        break;
    case 0x9:
        if (b4 && U) goto bad;                                    // polynomial multiply: unused
        for (int i = 0; i < nl; i++) {
            u64 p = lane_get(a, i, es) * lane_get(b, i, es), v;
            v = b4 ? p : U ? lane_get(d, i, es) - p : lane_get(d, i, es) + p;   // VMUL / VMLS / VMLA
            lane_set(r, i, es, v & ones(es));
        }
        break;
    case 0xb:                                                     // VPADD (integer)
        if (!b4 || U || Q) goto bad;
        for (int i = 0; i < nl / 2; i++) {
            lane_set(r, i, es, (lane_get(a, 2 * i, es) + lane_get(a, 2 * i + 1, es)) & ones(es));
            lane_set(r, nl / 2 + i, es, (lane_get(b, 2 * i, es) + lane_get(b, 2 * i + 1, es)) & ones(es));
        }
        break;
    case 0xd:
        if (size & 1) goto bad;
        for (int i = 0; i < fl; i++) {
            float x = lane_f(a, i), y = lane_f(b, i), z = lane_f(d, i), v;
            if (!b4) {
                if (!U) v = fop ? x - y : x + y;                     // VSUB.F32 / VADD.F32
                else if (fop) v = fabsf(x - y);                      // VABD.F32
                else { v = 0; goto vpadd_f; }
            } else {
                if (!U) v = fop ? z - x * y : z + x * y;             // VMLS.F32 / VMLA.F32
                else if (!fop) v = x * y;                            // VMUL.F32
                else goto bad;
            }
            lane_fset(r, i, v);
        }
        break;
    vpadd_f:                                                      // VPADD.F32 (D only)
        if (Q) goto bad;
        lane_fset(r, 0, lane_f(a, 0) + lane_f(a, 1));
        lane_fset(r, 1, lane_f(b, 0) + lane_f(b, 1));
        break;
    case 0xe:
        if (size & 1) goto bad;
        for (int i = 0; i < fl; i++) {
            float x = lane_f(a, i), y = lane_f(b, i);
            int t;
            if (!b4) {
                if (!U && !fop) t = x == y;                         // VCEQ.F32
                else if (U) t = fop ? x > y : x >= y;                // VCGT.F32 / VCGE.F32
                else goto bad;
            } else {
                if (!U) goto bad;
                t = fop ? fabsf(x) > fabsf(y) : fabsf(x) >= fabsf(y);   // VACGT / VACGE
            }
            lane_set(r, i, 4, t ? 0xffffffffu : 0);
        }
        break;
    case 0xf:
        if (size & 1) goto bad;
        if (!b4) {
            if (!U) {                                             // VMAX.F32 / VMIN.F32
                for (int i = 0; i < fl; i++) lane_fset(r, i, fop ? n_min(lane_f(a, i), lane_f(b, i)) : n_max(lane_f(a, i), lane_f(b, i)));
            } else {                                              // VPMAX.F32 / VPMIN.F32 (D only)
                if (Q) goto bad;
                float (*f)(float, float) = fop ? n_min : n_max;
                lane_fset(r, 0, f(lane_f(a, 0), lane_f(a, 1)));
                lane_fset(r, 1, f(lane_f(b, 0), lane_f(b, 1)));
            }
        } else {
            if (U) goto bad;
            for (int i = 0; i < fl; i++) {                        // VRECPS / VRSQRTS
                float x = lane_f(a, i), y = lane_f(b, i);
                lane_fset(r, i, fop ? (3.0f - x * y) / 2.0f : 2.0f - x * y);
            }
        }
        break;
    default:
    bad:
        rt_neon_unknown(c, w);
        return;
    }
    memcpy(DREG(c, N_VD(w)), r, bytes);
}

// ---------------------------------------------------------------- three registers of different lengths
static inline __attribute__((always_inline)) void neon_3diff(Ctx *c, u32 w) {
    int U = (w >> 24) & 1, op = (w >> 8) & 0xf, size = (w >> 20) & 3, es = 1 << size, nl = 8 / es;
    u8 a[8], b[8], d[16], r[16];
    memcpy(a, DREG(c, N_VN(w)), 8); memcpy(b, DREG(c, N_VM(w)), 8); memcpy(d, DREG(c, N_VD(w)), 16);
    if (op != 0xc && op != 0x8 && op != 0xa) { rt_neon_unknown(c, w); return; }
    for (int i = 0; i < nl; i++) {
        u64 x = lane_get(a, i, es), y = lane_get(b, i, es);
        u64 p = U ? x * y : (u64)(sx(x, es) * sx(y, es));
        u64 acc = lane_get(d, i, 2 * es);
        u64 v = op == 0xc ? p : op == 0x8 ? acc + p : acc - p;      // VMULL / VMLAL / VMLSL
        lane_set(r, i, 2 * es, v & ones(2 * es));
    }
    memcpy(DREG(c, N_VD(w)), r, 16);
}

// ---------------------------------------------------------------- two registers and a scalar
static inline __attribute__((always_inline)) void neon_scalar(Ctx *c, u32 w) {
    int Q = (w >> 24) & 1, op = (w >> 8) & 0xf, size = (w >> 20) & 3, bytes = Q ? 16 : 8;
    int es = 1 << size, nl = bytes / es, mreg, idx;
    if (size == 2) { mreg = w & 0xf; idx = (w >> 5) & 1; }
    else { mreg = w & 7; idx = (int)(((w >> 5) & 1) << 1 | ((w >> 3) & 1)); }
    u8 a[16], d[16], r[16];
    memcpy(a, DREG(c, N_VN(w)), bytes); memcpy(d, DREG(c, N_VD(w)), bytes);
    u64 s = lane_get(DREG(c, mreg), idx, es);
    switch (op) {
    case 0x1: case 0x5: case 0x9:                               // VMLA / VMLS / VMUL by scalar, float
        if (size != 2) goto bad;
        for (int i = 0; i < nl; i++) {
            float x = lane_f(a, i), y; memcpy(&y, &s, 4);
            float z = lane_f(d, i);
            lane_fset(r, i, op == 0x9 ? x * y : op == 0x1 ? z + x * y : z - x * y);
        }
        break;
    case 0x0: case 0x4: case 0x8:                               // VMLA / VMLS / VMUL by scalar, integer
        for (int i = 0; i < nl; i++) {
            u64 p = lane_get(a, i, es) * s, z = lane_get(d, i, es);
            lane_set(r, i, es, (op == 0x8 ? p : op == 0x0 ? z + p : z - p) & ones(es));
        }
        break;
    default:
    bad:
        rt_neon_unknown(c, w);
        return;
    }
    memcpy(DREG(c, N_VD(w)), r, bytes);
}

// ---------------------------------------------------------------- two registers and a shift amount
static inline __attribute__((always_inline)) void neon_shift(Ctx *c, u32 w) {
    int U = (w >> 24) & 1, op = (w >> 8) & 0xf, L = (w >> 7) & 1, Q = (w >> 6) & 1, imm6 = (w >> 16) & 0x3f;
    int ebits = L ? 64 : imm6 >= 32 ? 32 : imm6 >= 16 ? 16 : 8, es = ebits / 8;
    int bytes = Q ? 16 : 8, nl = bytes / es;
    int rsh = (L ? 64 : 2 * ebits) - imm6, lsh = imm6 - (L ? 0 : ebits);
    u8 m[16], d[16], r[16];
    memcpy(m, DREG(c, N_VM(w)), 16); memcpy(d, DREG(c, N_VD(w)), 16);
    switch (op) {
    case 0x0: case 0x1:                                          // VSHR / VSRA
        for (int i = 0; i < nl; i++) {
            u64 x = lane_get(m, i, es);
            u64 v = rsh >= ebits ? (U ? 0 : (sx(x, es) < 0 ? ones(es) : 0))
                                 : (U ? x >> rsh : (u64)(sx(x, es) >> rsh));
            if (op == 1) v += lane_get(d, i, es);
            lane_set(r, i, es, v & ones(es));
        }
        break;
    case 0x4:                                                     // VSRI
        if (!U) goto bad;
        for (int i = 0; i < nl; i++) {
            u64 mask = rsh >= ebits ? 0 : ones(es) >> rsh;
            u64 v = (lane_get(d, i, es) & ~mask) | ((rsh >= ebits ? 0 : lane_get(m, i, es) >> rsh) & mask);
            lane_set(r, i, es, v & ones(es));
        }
        break;
    case 0x5:                                                     // VSHL (immediate) / VSLI
        for (int i = 0; i < nl; i++) {
            u64 x = (lane_get(m, i, es) << lsh) & ones(es);
            if (U) { u64 mask = (ones(es) << lsh) & ones(es); x = (lane_get(d, i, es) & ~mask) | x; }
            lane_set(r, i, es, x);
        }
        break;
    case 0xa: {                                                   // VSHLL / VMOVL: D -> Q, double width
        if (Q || L) goto bad;
        int sh = imm6 - ebits;
        for (int i = 0; i < 8 / es; i++) {
            u64 x = lane_get(m, i, es);
            u64 v = (U ? x : (u64)sx(x, es)) << sh;
            lane_set(r, i, 2 * es, v & ones(2 * es));
        }
        memcpy(DREG(c, N_VD(w)), r, 16);
        return;
    }
    case 0x8: {                       // VSHRN (bit 6 = 0) / VRSHRN (bit 6 = 1): Q -> D; es is the narrow size
        if (U || L) goto bad;
        u8 r8[8];
        for (int i = 0; i < 8 / es; i++) {
            u64 x = lane_get(m, i, 2 * es);
            if (Q) x += 1ull << (rsh - 1);
            lane_set(r8, i, es, (x >> rsh) & ones(es));
        }
        memcpy(DREG(c, N_VD(w)), r8, 8);
        return;
    }
    default:
    bad:
        rt_neon_unknown(c, w);
        return;
    }
    memcpy(DREG(c, N_VD(w)), r, bytes);
}

// ---------------------------------------------------------------- one register and a modified immediate
static inline __attribute__((always_inline)) u64 n_expand_imm(int op, int cmode, u32 imm8) {
    u64 i = imm8;
    switch (cmode >> 1) {
    case 0: return i | i << 32;
    case 1: return (i << 8) | (i << 40);
    case 2: return (i << 16) | (i << 48);
    case 3: return (i << 24) | (i << 56);
    case 4: return i * 0x0001000100010001ull;
    case 5: return (i << 8) * 0x0001000100010001ull;
    case 6: { u64 v = (cmode & 1) ? ((i << 16) | 0xffff) : ((i << 8) | 0xff); return v | v << 32; }
    default:
        if (!(cmode & 1) && !op) return i * 0x0101010101010101ull;
        if (!(cmode & 1) && op) { u64 v = 0; for (int b = 0; b < 8; b++) if (i >> b & 1) v |= 0xffull << (8 * b); return v; }
        {   // float: a:NOT(b):bbbbb:cdefgh:0(19)
            u32 a = (imm8 >> 7) & 1, b = (imm8 >> 6) & 1, cdefgh = imm8 & 0x3f;
            u32 f = a << 31 | (b ^ 1) << 30 | (b ? 0x1f : 0) << 25 | cdefgh << 19;
            return (u64)f | (u64)f << 32;
        }
    }
}

static inline __attribute__((always_inline)) void neon_modimm(Ctx *c, u32 w) {
    int cmode = (w >> 8) & 0xf, op = (w >> 5) & 1, Q = (w >> 6) & 1, bytes = Q ? 16 : 8;
    u32 imm8 = ((w >> 24) & 1) << 7 | ((w >> 16) & 7) << 4 | (w & 0xf);
    u64 imm = n_expand_imm(op, cmode, imm8);
    u8 *dst = DREG(c, N_VD(w));
    for (int k = 0; k < bytes / 8; k++) {
        u64 v; memcpy(&v, dst + 8 * k, 8);
        int orr_bic = (cmode < 12) && (cmode & 1);
        if (orr_bic) v = op ? (v & ~imm) : (v | imm);           // VBIC / VORR
        else if (op && cmode != 0xe && cmode != 0xf) v = ~imm;  // VMVN
        else v = imm;                                           // VMOV
        memcpy(dst + 8 * k, &v, 8);
    }
}

// ---------------------------------------------------------------- two registers, miscellaneous
static inline __attribute__((always_inline)) void neon_zip(Ctx *c, int vd, int vm, int es, int bytes) {
    u8 a[16], b[16], r[32];
    memcpy(a, DREG(c, vd), bytes); memcpy(b, DREG(c, vm), bytes);
    int n = bytes / es;
    for (int i = 0; i < n; i++) { lane_set(r, 2 * i, es, lane_get(a, i, es)); lane_set(r, 2 * i + 1, es, lane_get(b, i, es)); }
    memcpy(DREG(c, vd), r, bytes); memcpy(DREG(c, vm), r + bytes, bytes);
}

static inline __attribute__((always_inline)) void neon_uzp(Ctx *c, int vd, int vm, int es, int bytes) {
    u8 cat[32], a[16], b[16];
    memcpy(cat, DREG(c, vd), bytes); memcpy(cat + bytes, DREG(c, vm), bytes);
    int n = bytes / es;
    for (int i = 0; i < n; i++) { lane_set(a, i, es, lane_get(cat, 2 * i, es)); lane_set(b, i, es, lane_get(cat, 2 * i + 1, es)); }
    memcpy(DREG(c, vd), a, bytes); memcpy(DREG(c, vm), b, bytes);
}

static inline __attribute__((always_inline)) void neon_misc(Ctx *c, u32 w) {
    int A = (w >> 16) & 3, B = (w >> 6) & 0x1f, size = (w >> 18) & 3, Q = (w >> 6) & 1;
    int bytes = Q ? 16 : 8, es = 1 << size, nl = bytes / es;
    u8 m[16], r[16];
    memcpy(m, DREG(c, N_VM(w)), 16);
    if (A == 0 && (B >> 1) == 0xb) {                              // VMVN
        for (int i = 0; i < bytes; i++) r[i] = (u8)~m[i];
    } else if (A == 1) {
        int F = (B >> 4) & 1, opc = (B >> 1) & 7;
        if (opc == 5) { rt_neon_unknown(c, w); return; }
        for (int i = 0; i < (F ? bytes / 4 : nl); i++) {
            if (F) {
                float x = lane_f(m, i);
                if (opc == 6) { lane_fset(r, i, fabsf(x)); continue; }
                if (opc == 7) { lane_fset(r, i, -x); continue; }
                int t = opc == 0 ? x > 0 : opc == 1 ? x >= 0 : opc == 2 ? x == 0 : opc == 3 ? x <= 0 : x < 0;
                lane_set(r, i, 4, t ? 0xffffffffu : 0);
            } else {
                s64 x = sx(lane_get(m, i, es), es);
                u64 v;
                if (opc == 6) v = (u64)(x < 0 ? -x : x);
                else if (opc == 7) v = (u64)(-x);
                else { int t = opc == 0 ? x > 0 : opc == 1 ? x >= 0 : opc == 2 ? x == 0 : opc == 3 ? x <= 0 : x < 0; v = t ? ones(es) : 0; }
                lane_set(r, i, es, v & ones(es));
            }
        }
    } else if (A == 2 && (B >> 1) == 2) {                         // VUZP
        neon_uzp(c, N_VD(w), N_VM(w), es, bytes);
        return;
    } else if (A == 2 && (B >> 1) == 3) {                         // VZIP
        neon_zip(c, N_VD(w), N_VM(w), es, bytes);
        return;
    } else if (A == 2 && (B >> 1) == 1) {                         // VTRN
        u8 d[16]; memcpy(d, DREG(c, N_VD(w)), bytes);
        for (int i = 0; i < nl; i += 2) {
            u64 t = lane_get(d, i + 1, es);
            lane_set(d, i + 1, es, lane_get(m, i, es));
            lane_set(m, i, es, t);
        }
        memcpy(DREG(c, N_VD(w)), d, bytes); memcpy(DREG(c, N_VM(w)), m, bytes);
        return;
    } else if (A == 2 && B == 8) {                                // VMOVN: Q -> D, half width
        int nes = es;                                             // size field = narrow element size
        for (int i = 0; i < 8 / nes; i++) lane_set(r, i, nes, lane_get(m, i, 2 * nes) & ones(nes));
        memcpy(DREG(c, N_VD(w)), r, 8);
        return;
    } else if (A == 2 && B == 0xc) {                              // VSHLL #esize (max shift)
        for (int i = 0; i < 8 / es; i++) lane_set(r, i, 2 * es, (lane_get(m, i, es) << (8 * es)) & ones(2 * es));
        memcpy(DREG(c, N_VD(w)), r, 16);
        return;
    } else if (A == 3 && (B >> 3) == 2) {                         // 10Fxq: VRECPE (x=0) / VRSQRTE (x=1)
        if (!((B >> 2) & 1)) { rt_neon_unknown(c, w); return; }  // integer estimates: unused
        for (int i = 0; i < bytes / 4; i++)
            lane_fset(r, i, (B & 2) ? n_vrsqrte(lane_f(m, i)) : n_vrecpe(lane_f(m, i)));
    } else if (A == 3 && (B >> 3) == 3) {                         // VCVT between float and integer
        int op = (B >> 1) & 3;
        for (int i = 0; i < bytes / 4; i++) {
            u32 x = (u32)lane_get(m, i, 4);
            float f; memcpy(&f, &x, 4);
            switch (op) {
            case 0: lane_fset(r, i, (float)(s32)x); break;      // F32.S32
            case 1: lane_fset(r, i, (float)x); break;           // F32.U32
            case 2: lane_set(r, i, 4, n_f2s(f)); break;         // S32.F32 (round to zero, saturate)
            default: lane_set(r, i, 4, n_f2u(f)); break;        // U32.F32
            }
        }
    } else {
        rt_neon_unknown(c, w);
        return;
    }
    memcpy(DREG(c, N_VD(w)), r, bytes);
}

// ---------------------------------------------------------------- VEXT, VTBL, VDUP (scalar)
static inline __attribute__((always_inline)) void neon_ext(Ctx *c, u32 w) {
    int Q = (w >> 6) & 1, bytes = Q ? 16 : 8, imm = (w >> 8) & 0xf;
    u8 cat[32];
    memcpy(cat, DREG(c, N_VN(w)), bytes); memcpy(cat + bytes, DREG(c, N_VM(w)), bytes);
    memcpy(DREG(c, N_VD(w)), cat + imm, bytes);
}

static inline __attribute__((always_inline)) void neon_tbl(Ctx *c, u32 w) {
    int len = ((w >> 8) & 3) + 1, tbx = (w >> 6) & 1, vn = N_VN(w);
    u8 table[32], idx[8], r[8];
    for (int i = 0; i < len; i++) memcpy(table + 8 * i, DREG(c, vn + i), 8);
    memcpy(idx, DREG(c, N_VM(w)), 8); memcpy(r, DREG(c, N_VD(w)), 8);
    for (int i = 0; i < 8; i++) r[i] = idx[i] < 8 * len ? table[idx[i]] : (tbx ? r[i] : 0);
    memcpy(DREG(c, N_VD(w)), r, 8);
}

static inline __attribute__((always_inline)) void neon_vdup_scalar(Ctx *c, u32 w) {
    int imm4 = (w >> 16) & 0xf, Q = (w >> 6) & 1, bytes = Q ? 16 : 8, es, idx;
    if (imm4 & 1) { es = 1; idx = imm4 >> 1; } else if (imm4 & 2) { es = 2; idx = imm4 >> 2; } else { es = 4; idx = imm4 >> 3; }
    u64 v = lane_get(DREG(c, N_VM(w)), idx, es);
    u8 r[16];
    for (int i = 0; i < bytes / es; i++) lane_set(r, i, es, v);
    memcpy(DREG(c, N_VD(w)), r, bytes);
}

// ---------------------------------------------------------------- data-processing dispatcher
static inline __attribute__((always_inline)) void neon_dp(Ctx *c, u32 w) {
    u32 U = (w >> 24) & 1, A = (w >> 19) & 0x1f, B = (w >> 8) & 0xf, C = (w >> 4) & 0xf;
    if (!(A & 0x10)) { neon_3same(c, w); return; }
    if ((A & 0x17) == 0x10 && (C & 9) == 1) { neon_modimm(c, w); return; }
    if ((C & 1) && ((C & 8) || (A & 0x17) != 0x10)) { neon_shift(c, w); return; }   // C=1xx1: 64-bit shifts
    if ((A & 0x16) != 0x16 && (C & 5) == 0) { neon_3diff(c, w); return; }
    if ((A & 0x16) != 0x16 && (C & 5) == 4) { neon_scalar(c, w); return; }
    if (!U && (A & 0x16) == 0x16 && !(C & 1)) { neon_ext(c, w); return; }
    if (U && (A & 0x16) == 0x16 && !(C & 1)) {
        if (!(B & 8)) { neon_misc(c, w); return; }
        if ((B & 0xc) == 8) { neon_tbl(c, w); return; }
        if (B == 0xc && !(C & 8)) { neon_vdup_scalar(c, w); return; }
    }
    rt_neon_unknown(c, w);
}

// ---------------------------------------------------------------- element and structure loads/stores
static inline __attribute__((always_inline)) void n_mem(u32 addr, u8 *reg, int es, int load) {
    if (load) memcpy(reg, G(addr), es); else memcpy(G(addr), reg, es);
}

static inline __attribute__((always_inline)) void neon_ls(Ctx *c, u32 w) {
    int A = (w >> 23) & 1, L = (w >> 21) & 1, rn = (w >> 16) & 0xf, rm = w & 0xf, d = N_VD(w);
    u32 addr = RD4(c, REG_r0 + 4 * rn), start = addr;
    if (!A) {                                                     // multiple elements
        int type = (w >> 8) & 0xf, size = (w >> 6) & 3, es = 1 << size, ne = 8 / es;
        int nstruct, regs, inc;
        switch (type) {
        case 0x7: nstruct = 1; regs = 1; inc = 1; break;
        case 0xa: nstruct = 1; regs = 2; inc = 1; break;
        case 0x6: nstruct = 1; regs = 3; inc = 1; break;
        case 0x2: nstruct = 1; regs = 4; inc = 1; break;
        case 0x8: nstruct = 2; regs = 1; inc = 1; break;
        case 0x9: nstruct = 2; regs = 1; inc = 2; break;
        case 0x3: nstruct = 2; regs = 2; inc = 2; break;
        case 0x4: nstruct = 3; regs = 1; inc = 1; break;
        case 0x5: nstruct = 3; regs = 1; inc = 2; break;
        case 0x0: nstruct = 4; regs = 1; inc = 1; break;
        case 0x1: nstruct = 4; regs = 1; inc = 2; break;
        default: rt_neon_unknown(c, w); return;
        }
        if (nstruct == 1) {
            for (int r = 0; r < regs; r++)
                for (int e = 0; e < ne; e++, addr += es) n_mem(addr, DREG(c, d + r) + e * es, es, L);
        } else {
            for (int r = 0; r < regs; r++)
                for (int e = 0; e < ne; e++)
                    for (int s = 0; s < nstruct; s++, addr += es)
                        n_mem(addr, DREG(c, d + r + s * inc) + e * es, es, L);
        }
    } else {
        int size = (w >> 10) & 3, n = ((w >> 8) & 3) + 1;
        if (size == 3) {                                          // VLDn to all lanes
            if (!L) { rt_neon_unknown(c, w); return; }
            int sz = (w >> 6) & 3, es = 1 << sz, T = (w >> 5) & 1;
            int regs = n == 1 ? T + 1 : 1, inc = n == 1 ? 1 : T + 1;
            for (int s = 0; s < n; s++, addr += es) {
                u64 v = 0; memcpy(&v, G(addr), es);
                for (int r = 0; r < regs; r++)
                    for (int e = 0; e < 8 / es; e++) lane_set(DREG(c, d + s * inc + r), e, es, v);
            }
        } else {                                                  // single lane
            int es = 1 << size, ia = (w >> 4) & 0xf, idx, inc;
            if (size == 0) { idx = ia >> 1; inc = 1; }
            else if (size == 1) { idx = ia >> 2; inc = (ia >> 1) & 1 ? 2 : 1; }
            else { idx = ia >> 3; inc = (ia >> 2) & 1 ? 2 : 1; }
            for (int s = 0; s < n; s++, addr += es) n_mem(addr, DREG(c, d + s * inc) + idx * es, es, L);
        }
    }
    if (rm == 15) return;
    WR4(c, REG_r0 + 4 * rn, rm == 13 ? addr : start + RD4(c, REG_r0 + 4 * rm));
}
