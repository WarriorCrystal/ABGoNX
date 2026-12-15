// ABGO runtime for recompiled libABK.so code.
// Recompiled functions are void f_XXXXXXXX(Ctx *c). They keep the ARM register file in c->regs
// (laid out exactly as Ghidra's register space, offsets in regs.h) and access 32-bit guest memory
// through g_mem. Guest addresses are Ghidra addresses (ELF vaddr + 0x10000).
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;
typedef unsigned __int128 v128;     // NEON q registers; Clang supports this on x86-64 and AArch64
typedef __int128 s128;

#include "regs.h"
#include "imports.h"

typedef struct Ctx {
    _Alignas(16) u8 regs[REG_SPACE_SIZE];
    u32 depth;                 // recursion depth, for diagnostics
    u32 unwind_pc;             // C++ exception in flight: the landing pad restore_core_regs chose
} Ctx;

typedef void (*GuestFn)(Ctx *c);
typedef struct { u32 addr; GuestFn fn; } FuncEntry;
extern const FuncEntry g_functab[];
extern const unsigned g_functab_count;
void rt_override(u32 addr, GuestFn fn);   // indirect calls to addr go to fn instead (debugging)

// Base of the 4 GB guest address space. Set once at startup (rt.c), so everywhere else it is declared const:
// the compiler may then keep it in a register instead of reloading it after every guest store.
#ifdef RT_GMEM_DEFINE
extern u8 *g_mem;
#else
extern u8 *const g_mem;
#endif
// Recompiled functions take their Ctx as restrict: guest memory (g_mem) never overlaps the register file,
// so the compiler can keep guest registers and flags in host registers across guest loads and stores.
// Build with -DRT_RESTRICT= to compare.
#ifndef RT_RESTRICT
#define RT_RESTRICT restrict
#endif

// ---- registers ----
#define RD1(c, o) (*(u8 *)((c)->regs + (o)))
static inline u16 RD2(Ctx *c, u32 o) { u16 v; memcpy(&v, c->regs + o, 2); return v; }
static inline u32 RD4(Ctx *c, u32 o) { u32 v; memcpy(&v, c->regs + o, 4); return v; }
static inline u64 RD8(Ctx *c, u32 o) { u64 v; memcpy(&v, c->regs + o, 8); return v; }
static inline v128 RD16(Ctx *c, u32 o) { v128 v; memcpy(&v, c->regs + o, 16); return v; }
#define WR1(c, o, v) (*(u8 *)((c)->regs + (o)) = (u8)(v))
static inline void WR2(Ctx *c, u32 o, u16 v) { memcpy(c->regs + o, &v, 2); }
static inline void WR4(Ctx *c, u32 o, u32 v) { memcpy(c->regs + o, &v, 4); }
static inline void WR8(Ctx *c, u32 o, u64 v) { memcpy(c->regs + o, &v, 8); }
static inline void WR16(Ctx *c, u32 o, v128 v) { memcpy(c->regs + o, &v, 16); }
#define R(c, n) RD4(c, REG_r0 + 4 * (n))
#define SETR(c, n, v) WR4(c, REG_r0 + 4 * (n), (v))

// ---- guest memory ----
static inline void *G(u32 a) { return g_mem + a; }
static inline u8 MRD1(u32 a) { return g_mem[a]; }
static inline u16 MRD2(u32 a) { u16 v; memcpy(&v, g_mem + a, 2); return v; }
static inline u32 MRD4(u32 a) { u32 v; memcpy(&v, g_mem + a, 4); return v; }
static inline u64 MRD8(u32 a) { u64 v; memcpy(&v, g_mem + a, 8); return v; }
static inline v128 MRD16(u32 a) { v128 v; memcpy(&v, g_mem + a, 16); return v; }
static inline void MWR1(u32 a, u8 v) { g_mem[a] = v; }
static inline void MWR2(u32 a, u16 v) { memcpy(g_mem + a, &v, 2); }
static inline void MWR4(u32 a, u32 v) { memcpy(g_mem + a, &v, 4); }
static inline void MWR8(u32 a, u64 v) { memcpy(g_mem + a, &v, 8); }
static inline void MWR16(u32 a, v128 v) { memcpy(g_mem + a, &v, 16); }

// ---- integer helpers (p-code semantics) ----
static inline u64 h_mask(int bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }
static inline u64 h_shl(u64 v, u64 s, int bits) { return s >= (u64)bits ? 0 : (v << s) & h_mask(bits); }
static inline u64 h_shr(u64 v, u64 s, int bits) { return s >= (u64)bits ? 0 : (v & h_mask(bits)) >> s; }
static inline u64 h_sar(u64 v, u64 s, int bits) {
    s64 x = (s64)(v << (64 - bits)) >> (64 - bits);           // sign-extend from bits
    if (s >= (u64)bits) s = bits - 1;
    return (u64)(x >> s) & h_mask(bits);
}
#define H_OVF(N, T, ST) \
    static inline u8 h_scarry##N(T a, T b) { T r = (T)(a + b); return (u8)((((a ^ r) & (b ^ r)) >> (N - 1)) & 1); } \
    static inline u8 h_sborrow##N(T a, T b) { T r = (T)(a - b); return (u8)((((a ^ b) & (a ^ r)) >> (N - 1)) & 1); }
H_OVF(8, u8, s8) H_OVF(16, u16, s16) H_OVF(32, u32, s32) H_OVF(64, u64, s64)
static inline u64 h_clz(u64 v, int bits) {
    v &= h_mask(bits);
    if (!v) return bits;
    return (u64)(__builtin_clzll(v) - (64 - bits));
}
static inline u64 h_popcount(u64 v) { return (u64)__builtin_popcountll(v); }

// ---- 128-bit values (NEON q registers) ----
static inline v128 h_shl128(v128 v, u64 s) { return s >= 128 ? 0 : v << s; }
static inline v128 h_shr128(v128 v, u64 s) { return s >= 128 ? 0 : v >> s; }
static inline v128 h_sar128(v128 v, u64 s) { return (v128)((s128)v >> (s >= 128 ? 127 : s)); }

// ---- floats: values are IEEE bit patterns ----
static inline float F32(u32 x) { float f; memcpy(&f, &x, 4); return f; }
static inline double F64(u64 x) { double f; memcpy(&f, &x, 8); return f; }
static inline u32 B32(float f) { u32 x; memcpy(&x, &f, 4); return x; }
static inline u64 B64(double f) { u64 x; memcpy(&x, &f, 8); return x; }
#define H_FBIN(op, expr) \
    static inline u32 h_f##op##32(u32 a, u32 b) { float x = F32(a), y = F32(b); return B32(expr); } \
    static inline u64 h_f##op##64(u64 a, u64 b) { double x = F64(a), y = F64(b); return B64(expr); }
H_FBIN(add, x + y) H_FBIN(sub, x - y) H_FBIN(mul, x * y) H_FBIN(div, x / y)
#define H_FCMP(op, expr) \
    static inline u8 h_f##op##32(u32 a, u32 b) { float x = F32(a), y = F32(b); return (u8)(expr); } \
    static inline u8 h_f##op##64(u64 a, u64 b) { double x = F64(a), y = F64(b); return (u8)(expr); }
H_FCMP(eq, x == y) H_FCMP(ne, x != y) H_FCMP(lt, x < y) H_FCMP(le, x <= y)
static inline u32 h_fneg32(u32 a) { return a ^ 0x80000000u; }
static inline u64 h_fneg64(u64 a) { return a ^ 0x8000000000000000ull; }
static inline u32 h_fabs32(u32 a) { return a & 0x7fffffffu; }
static inline u64 h_fabs64(u64 a) { return a & 0x7fffffffffffffffull; }
static inline u32 h_fsqrt32(u32 a) { return B32(sqrtf(F32(a))); }
static inline u64 h_fsqrt64(u64 a) { return B64(sqrt(F64(a))); }
static inline u8 h_fnan32(u32 a) { return (u8)__builtin_isnan(F32(a)); }    // newlib's isnan is a call
static inline u8 h_fnan64(u64 a) { return (u8)__builtin_isnan(F64(a)); }
static inline u32 h_fceil32(u32 a) { return B32(ceilf(F32(a))); }
static inline u64 h_fceil64(u64 a) { return B64(ceil(F64(a))); }
static inline u32 h_ffloor32(u32 a) { return B32(floorf(F32(a))); }
static inline u64 h_ffloor64(u64 a) { return B64(floor(F64(a))); }
static inline u32 h_fround32(u32 a) { return B32(roundf(F32(a))); }
static inline u64 h_fround64(u64 a) { return B64(round(F64(a))); }
static inline u64 h_f32to64(u32 a) { return B64((double)F32(a)); }
static inline u32 h_f64to32(u64 a) { return B32((float)F64(a)); }
static inline u32 h_f32to32(u32 a) { return a; }
static inline u64 h_f64to64(u64 a) { return a; }
static inline u32 h_i32tof32(u32 a) { return B32((float)(s32)a); }
static inline u64 h_i32tof64(u32 a) { return B64((double)(s32)a); }
static inline u32 h_i64tof32(u64 a) { return B32((float)(s64)a); }
static inline u64 h_i64tof64(u64 a) { return B64((double)(s64)a); }
static inline s64 h_sat(double d) {             // ARM VCVT: truncate toward zero, saturate, NaN -> 0
    if (d != d) return 0;
    if (d >= 9.2233720368547758e18) return INT64_MAX;
    if (d <= -9.2233720368547758e18) return INT64_MIN;
    return (s64)d;
}
static inline s64 h_f32toi(u32 a) { return h_sat(F32(a)); }
static inline s64 h_f64toi(u64 a) { return h_sat(F64(a)); }

// ---- control flow into the runtime ----
void rt_call(Ctx *c, u32 addr);                 // indirect call (function pointer, vtable, import slot)
void rt_jump(Ctx *c, u32 addr);                 // indirect tail jump
void rt_import(Ctx *c, int idx);                // call a host implementation of an imported function
void rt_missing(Ctx *c, u32 addr);              // direct call to a function that was not recompiled
void rt_unimplemented(Ctx *c, const char *what);
GuestFn rt_lookup(u32 addr);

// ---- CALLOTHER user ops (name_outsize_insizes...) ----
static inline void UOP_setISAMode_0_1(Ctx *c, u8 m) { (void)c; (void)m; }
static inline void UOP_DataMemoryBarrier_0_1(Ctx *c, u8 m) { (void)c; (void)m; __atomic_thread_fence(__ATOMIC_SEQ_CST); }
static inline void UOP_hasExclusiveAccess_1_4(Ctx *c, u8 *o, u32 a) { (void)c; (void)a; *o = 1; }
static inline void UOP_HintPreloadData_0_4(Ctx *c, u32 a) { (void)c; (void)a; }
// USAT: saturate a signed value to n unsigned bits
static inline void UOP_UnsignedSaturate_4_4_2(Ctx *c, u32 *o, u32 v, u16 n) {
    (void)c; s64 x = (s32)v, max = (n >= 32) ? 0xffffffffll : (1ll << n) - 1;
    *o = (u32)(x < 0 ? 0 : x > max ? max : x);
}
static inline void UOP_UnsignedDoesSaturate_1_4_2(Ctx *c, u8 *o, u32 v, u16 n) {
    (void)c; s64 x = (s32)v, max = (n >= 32) ? 0xffffffffll : (1ll << n) - 1;
    *o = x < 0 || x > max;
}
// coprocessor loads/stores (ldc/stc) only appear in data Ghidra disassembled as code
#define UOP_coprocessor_load2_0_4_4_4(c, ...) rt_unimplemented(c, "ldc2")
#define UOP_coprocessor_loadlong_0_4_4_4(c, ...) rt_unimplemented(c, "ldcl")
#define UOP_coprocessor_store2_0_4_4_4(c, ...) rt_unimplemented(c, "stc2")
#define UOP_coprocessor_storelong_0_4_4_4(c, ...) rt_unimplemented(c, "stcl")

// Calls from recompiled code. AAPCS requires a callee to restore sp. One exception is legal ARM:
// hand-written code (libgcc soft-float, "bleq Lml_s") calls a tail that pops the *caller's* frame
// and returns to the caller's caller. Then sp is higher after the call and the caller must return
// at once. Any other mismatch is a translation bug: with -DRT_CHECK_SP it is reported.
int rt_sp_after_call(Ctx *c, u32 callee, u32 sp_before);   // 1: leave the caller now
//
// C++ exceptions: the guest's own unwinder runs, and its last step (restore_core_regs, hooked)
// loads the landing pad's registers and stores the pad in c->unwind_pc. Every call then returns
// until it reaches the frame whose sp matches; functions with landing pads use CALLE/CALLIE,
// which jump to their L_unwind dispatch there.
#ifdef RT_CHECK_SP
#define RT_LEAVE(c, a, s) (RD4(c, 0x54) != (s) || (c)->unwind_pc) && rt_sp_after_call(c, a, s)
#else
#define RT_LEAVE(c, a, s) (RD4(c, 0x54) > (s) || (c)->unwind_pc)
#endif
#define CALL(c, fn, addr) do { u32 _sp = RD4(c, 0x54); fn(c); if (__builtin_expect(RT_LEAVE(c, addr, _sp), 0)) return; } while (0)
#define CALLI(c, addr) do { u32 _sp = RD4(c, 0x54), _a = (addr); rt_call(c, _a); if (__builtin_expect(RT_LEAVE(c, _a, _sp), 0)) return; } while (0)
#define RT_LEAVE_E(c, a, s) if (__builtin_expect(RT_LEAVE(c, a, s), 0)) { if ((c)->unwind_pc && RD4(c, 0x54) == (s)) goto L_unwind; return; }
#define CALLE(c, fn, addr) do { u32 _sp = RD4(c, 0x54); fn(c); RT_LEAVE_E(c, addr, _sp) } while (0)
#define CALLIE(c, addr) do { u32 _sp = RD4(c, 0x54), _a = (addr); rt_call(c, _a); RT_LEAVE_E(c, _a, _sp) } while (0)

#include "neon.h"
#include "vfp.h"
// Host-side runtime API (loader, heap, threads, host callbacks): rt_host.h. Generated code only
// needs this header, so runtime changes there don't force recompiling gen/.
#include "rt_host.h"
