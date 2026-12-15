// VFP conversions decoded from the instruction word (ARM ARM A8.8.306 / A8.8.307).
#pragma once
#include "rt.h"

static inline s64 sx_bits(u64 x, int bits) { int sh = 64 - bits; return (s64)(x << sh) >> sh; }

// ARM condition codes from the flag registers
static inline int h_cond(Ctx *c, int cond) {
    int n = RD1(c, REG_NG), z = RD1(c, REG_ZR), cy = RD1(c, REG_CY), v = RD1(c, REG_OV);
    switch (cond) {
    case 0: return z;            case 1: return !z;
    case 2: return cy;           case 3: return !cy;
    case 4: return n;            case 5: return !n;
    case 6: return v;            case 7: return !v;
    case 8: return cy && !z;     case 9: return !cy || z;
    case 10: return n == v;      case 11: return n != v;
    case 12: return !z && n == v; case 13: return z || n != v;
    default: return 1;
    }
}

// the same with the flags as values (functions that keep the flags in locals: tools/scripts/regcache.py)
static inline int h_cond4(int n, int z, int cy, int v, int cond) {
    switch (cond) {
    case 0: return z;            case 1: return !z;
    case 2: return cy;           case 3: return !cy;
    case 4: return n;            case 5: return !n;
    case 6: return v;            case 7: return !v;
    case 8: return cy && !z;     case 9: return !cy || z;
    case 10: return n == v;      case 11: return n != v;
    case 12: return !z && n == v; case 13: return z || n != v;
    default: return 1;
    }
}

static inline u32 *SREG(Ctx *c, int n) { return (u32 *)(c->regs + REG_s0 + 4 * n); }
static inline double vfp_read(Ctx *c, int dp, int n) {
    if (dp) { u64 b; memcpy(&b, c->regs + REG_d0 + 8 * n, 8); return F64(b); }
    u32 b; memcpy(&b, c->regs + REG_s0 + 4 * n, 4); return F32(b);
}
static inline void vfp_write(Ctx *c, int dp, int n, double v) {
    if (dp) { u64 b = B64(v); memcpy(c->regs + REG_d0 + 8 * n, &b, 8); }
    else { u32 b = B32((float)v); memcpy(c->regs + REG_s0 + 4 * n, &b, 4); }
}

// float -> integer of `bits` bits, round toward zero (or nearest), saturating like ARM; NaN -> 0
static inline u64 vfp_to_int(double x, int bits, int is_unsigned, int round_zero) {
    if (x != x) return 0;
    double r = round_zero ? trunc(x) : nearbyint(x);
    if (is_unsigned) {
        double max = ldexp(1.0, bits) - 1;
        if (r <= 0) return 0;
        if (r >= max) return (u64)max;
        return (u64)r;
    }
    double max = ldexp(1.0, bits - 1) - 1, min = -ldexp(1.0, bits - 1);
    if (r >= max) return (u64)(s64)max;
    if (r <= min) return (u64)(s64)min;
    return (u64)(s64)r;
}

static inline __attribute__((always_inline)) void vfp_cvt(Ctx *c, u32 w) {
    int opc2 = (w >> 16) & 0xf, sz = (w >> 8) & 1, op = (w >> 7) & 1;
    int Vd = (w >> 12) & 0xf, D = (w >> 22) & 1, Vm = w & 0xf, M = (w >> 5) & 1;
    if (opc2 == 8) {                                   // integer (S register) -> float
        int d = sz ? (D << 4 | Vd) : (Vd << 1 | D), m = Vm << 1 | M;
        u32 x = *SREG(c, m);
        vfp_write(c, sz, d, op ? (double)(s32)x : (double)x);
    } else if ((opc2 & 0xe) == 0xc) {                  // float -> integer (S register)
        int d = Vd << 1 | D, m = sz ? (M << 4 | Vm) : (Vm << 1 | M);
        int is_unsigned = !(opc2 & 1);
        *SREG(c, d) = (u32)vfp_to_int(vfp_read(c, sz, m), 32, is_unsigned, op);
    } else {                                           // fixed point <-> float, in place
        int to_fixed = (opc2 >> 2) & 1, is_unsigned = opc2 & 1, sx = op, size = sx ? 32 : 16;   // opc2 = 1 op 1 U
        int fbits = size - (int)((w & 0xf) << 1 | ((w >> 5) & 1));
        int d = sz ? (D << 4 | Vd) : (Vd << 1 | D);
        if (to_fixed) {
            u64 r = vfp_to_int(ldexp(vfp_read(c, sz, d), fbits), size, is_unsigned, 1);
            if (!is_unsigned) r = (u64)sx_bits(r, size);
            if (sz) { memcpy(c->regs + REG_d0 + 8 * d, &r, 8); }
            else { u32 r32 = (u32)r; memcpy(c->regs + REG_s0 + 4 * d, &r32, 4); }
        } else {
            u64 raw;
            if (sz) memcpy(&raw, c->regs + REG_d0 + 8 * d, 8); else { u32 t; memcpy(&t, c->regs + REG_s0 + 4 * d, 4); raw = t; }
            raw &= size == 32 ? 0xffffffffull : 0xffffull;
            double v = is_unsigned ? (double)raw : (double)sx_bits(raw, size);
            vfp_write(c, sz, d, ldexp(v, -fbits));
        }
    }
}
