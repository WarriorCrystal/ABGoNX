// AES in the host.
// Rovio's Skynest code keeps its registry (install id, tokens, analytics; ~100 KB) AES-encrypted and decrypts
// and re-encrypts all of it each time it is opened, several times a second while it retries logins offline.
// The recompiled cipher (fully unrolled, 32 KB per block function) needs 0.2-0.7 s per pass on a PC and many
// seconds on Switch, holding the Identity lock meanwhile: the front end then waits on it forever (Start does
// nothing). AES::Encrypt / Decrypt are replaced by a native AES with the same semantics (ECB, or CBC with a zero
// IV), used when the block is 128 bits and the object's key schedule matches the native one; else the original.
//
// class AES { int Nb, Nk, Nr; u8 schedule[]; }   (words; the schedule starts with the raw key)
// AES::Encrypt(this, const u8 *in, u8 *out, unsigned nblocks, BlockMode mode /* stack */), mode 0 ECB, 1 CBC
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../rt/rt.h"
#include "../gen/decls.h"

static const u8 sbox[256] = {
0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};
static u8 isbox[256];
static u8 xt(u8 x) { return (u8)((x << 1) ^ ((x >> 7) * 0x1b)); }
static u8 mul(u8 a, u8 b) { u8 r = 0; while (b) { if (b & 1) r ^= a; a = xt(a); b >>= 1; } return r; }

typedef struct { int nr; u8 rk[240]; } Key;
static void expand(Key *k, const u8 *key, int nk) {
    static const u8 rcon[11] = {0, 1, 2, 4, 8, 16, 32, 64, 128, 27, 54};
    static int inited; if (!inited) { inited = 1; for (int i = 0; i < 256; i++) isbox[sbox[i]] = (u8)i; }
    k->nr = nk + 6;
    int words = 4 * (k->nr + 1);
    memcpy(k->rk, key, (size_t)nk * 4);
    for (int i = nk; i < words; i++) {
        u8 t[4]; memcpy(t, k->rk + 4 * (i - 1), 4);
        if (i % nk == 0) { u8 a = t[0]; t[0] = (u8)(sbox[t[1]] ^ rcon[i / nk]); t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[a]; }
        else if (nk > 6 && i % nk == 4) for (int j = 0; j < 4; j++) t[j] = sbox[t[j]];
        for (int j = 0; j < 4; j++) k->rk[4 * i + j] = k->rk[4 * (i - nk) + j] ^ t[j];
    }
}
static void enc(const Key *k, const u8 *in, u8 *out) {
    u8 s[16]; for (int i = 0; i < 16; i++) s[i] = in[i] ^ k->rk[i];
    for (int r = 1; r <= k->nr; r++) {
        u8 t[16];
        for (int c = 0; c < 4; c++) for (int j = 0; j < 4; j++) t[4 * c + j] = sbox[s[4 * ((c + j) & 3) + j]];   // SubBytes+ShiftRows
        if (r < k->nr)
            for (int c = 0; c < 4; c++) {
                u8 *a = t + 4 * c, a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3], x = a0 ^ a1 ^ a2 ^ a3;
                a[0] ^= x ^ xt(a0 ^ a1); a[1] ^= x ^ xt(a1 ^ a2); a[2] ^= x ^ xt(a2 ^ a3); a[3] ^= x ^ xt(a3 ^ a0);
            }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ k->rk[16 * r + i];
    }
    memcpy(out, s, 16);
}
static void dec(const Key *k, const u8 *in, u8 *out) {
    u8 s[16]; for (int i = 0; i < 16; i++) s[i] = in[i] ^ k->rk[16 * k->nr + i];
    for (int r = k->nr - 1; r >= 0; r--) {
        u8 t[16];
        for (int c = 0; c < 4; c++) for (int j = 0; j < 4; j++) t[4 * ((c + j) & 3) + j] = isbox[s[4 * c + j]];  // InvShiftRows+InvSubBytes
        for (int i = 0; i < 16; i++) t[i] ^= k->rk[16 * r + i];
        if (r > 0)
            for (int c = 0; c < 4; c++) {
                u8 *a = t + 4 * c, a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
                a[0] = mul(a0, 14) ^ mul(a1, 11) ^ mul(a2, 13) ^ mul(a3, 9);
                a[1] = mul(a0, 9) ^ mul(a1, 14) ^ mul(a2, 11) ^ mul(a3, 13);
                a[2] = mul(a0, 13) ^ mul(a1, 9) ^ mul(a2, 14) ^ mul(a3, 11);
                a[3] = mul(a0, 11) ^ mul(a1, 13) ^ mul(a2, 9) ^ mul(a3, 14);
            }
        memcpy(s, t, 16);
    }
    memcpy(out, s, 16);
}

static void mixcol(u8 *a) { u8 a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3], x = a0 ^ a1 ^ a2 ^ a3;
    a[0] ^= x ^ xt(a0 ^ a1); a[1] ^= x ^ xt(a1 ^ a2); a[2] ^= x ^ xt(a2 ^ a3); a[3] ^= x ^ xt(a3 ^ a0); }
static void invmixcol(u8 *a) { u8 a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3];
    a[0] = mul(a0, 14) ^ mul(a1, 11) ^ mul(a2, 13) ^ mul(a3, 9); a[1] = mul(a0, 9) ^ mul(a1, 14) ^ mul(a2, 11) ^ mul(a3, 13);
    a[2] = mul(a0, 13) ^ mul(a1, 9) ^ mul(a2, 14) ^ mul(a3, 11); a[3] = mul(a0, 11) ^ mul(a1, 13) ^ mul(a2, 9) ^ mul(a3, 14); }

// the native key for a guest AES object, if its parameters are supported and its whole schedule agrees.
// StartDecryption turns the schedule into the equivalent inverse cipher's: rounds in reverse order, with
// InvMixColumns applied to rounds 1..Nr-1. The raw key is then the last stored round plus, past 128 bits,
// MixColumns of the one before; expand it and compare every round.
static int native_key(u32 self, Key *k, int decrypt) {
    s32 nb = (s32)MRD4(self), nk = (s32)MRD4(self + 4), nr = (s32)MRD4(self + 8);
    if (nb != 4 || (nk != 4 && nk != 6 && nk != 8) || nr != nk + 6) return 0;
    const u8 *sched = G(self + 12);
    u8 key[32];
    if (!decrypt) memcpy(key, sched, (size_t)nk * 4);
    else {
        u8 r1[16]; memcpy(r1, sched + 16 * (nr - 1), 16);
        for (int c = 0; c < 4; c++) mixcol(r1 + 4 * c);
        memcpy(key, sched + 16 * nr, 16); memcpy(key + 16, r1, (size_t)(nk - 4) * 4);
    }
    expand(k, key, nk);
    for (int r = 0; r <= nr; r++)
        for (int c = 0; c < 4; c++) {
            int er = decrypt ? nr - r : r;
            u8 w[4]; memcpy(w, k->rk + 16 * er + 4 * c, 4);
            if (decrypt && r > 0 && r < nr) invmixcol(w);
            if (memcmp(w, sched + 16 * r + 4 * c, 4)) return 0;
        }
    return 1;
}

static int check(void) { static int on = -1; if (on < 0) on = getenv("ABGO_AES_CHECK") != NULL; return on; }
static void verdict(const char *what, u32 mode, u32 n, const u8 *ref, const u8 *mine) {
    static int shown;
    int bad = memcmp(ref, mine, (size_t)n * 16) != 0;
    if (bad || shown++ < 6) fprintf(stderr, "[aes-check] %s mode %u, %u blocks: %s\n", what, mode, n, bad ? "MISMATCH" : "same");
}
static void dec_run(const Key *k, u32 in, u32 out, u32 n, u32 mode);
static void report(const char *what, u32 self, int ok) {
    static int n; if (n++ < 4) fprintf(stderr, "[mods] AES::%s: Nb %d Nk %d Nr %d: %s\n", what, (int)MRD4(self), (int)MRD4(self + 4),
                                        (int)MRD4(self + 8), ok ? "native" : "recompiled (unsupported parameters)");
}

void f_00871278(Ctx *c) {        /* AES::Encrypt */
    u32 self = R(c, 0), in = R(c, 1), out = R(c, 2), n = R(c, 3), mode = MRD4(RD4(c, REG_sp));
    Key k;
    int ok = native_key(self, &k, 0);
    static int said; if (!said) { said = 1; report("Encrypt", self, ok); }
    if (!ok) { rt_gil_release(); f_00871278_orig(c); rt_gil_acquire(); return; }
    if (check() && in != out && n) {         // ABGO_AES_CHECK: run both, compare
        u8 *mine = malloc((size_t)n * 16); u32 n0 = n, out0 = out;
        Ctx save = *c; f_00871278_orig(c); *c = save;
        u8 *ref = malloc((size_t)n * 16); memcpy(ref, G(out0), (size_t)n * 16);
        { if (mode == 0) { for (; n; n--, in += 16, out += 16) enc(&k, G(in), G(out)); }
        else if (mode == 1) { u8 buf[16] = {0};
            for (; n; n--, in += 16, out += 16) { for (int i = 0; i < 16; i++) buf[i] ^= MRD1(in + i); enc(&k, buf, G(out)); memcpy(buf, G(out), 16); } } }
        memcpy(mine, G(out0), (size_t)n0 * 16);
        verdict("Encrypt", mode, n0, ref, mine); memcpy(G(out0), ref, (size_t)n0 * 16); free(ref); free(mine); return;
    }
    int big = n >= 64;                   // touches only the buffers: let other threads run meanwhile
    if (big) rt_gil_release();
    if (mode == 0) { for (; n; n--, in += 16, out += 16) enc(&k, G(in), G(out)); }
    else if (mode == 1) { u8 buf[16] = {0};
        for (; n; n--, in += 16, out += 16) { for (int i = 0; i < 16; i++) buf[i] ^= MRD1(in + i); enc(&k, buf, G(out)); memcpy(buf, G(out), 16); } }
    if (big) rt_gil_acquire();
}
void f_008797f0(Ctx *c) {        /* AES::Decrypt */
    u32 self = R(c, 0), in = R(c, 1), out = R(c, 2), n = R(c, 3), mode = MRD4(RD4(c, REG_sp));
    Key k;
    int ok = native_key(self, &k, 1);
    static int said; if (!said) { said = 1; report("Decrypt", self, ok); }
    if (!ok) { rt_gil_release(); f_008797f0_orig(c); rt_gil_acquire(); return; }
    if (check() && in != out && n) {
        u32 n0 = n, out0 = out;
        Ctx save = *c; f_008797f0_orig(c); *c = save;
        u8 *ref = malloc((size_t)n * 16), *mine = malloc((size_t)n * 16); memcpy(ref, G(out0), (size_t)n * 16);
        dec_run(&k, in, out, n, mode);
        memcpy(mine, G(out0), (size_t)n0 * 16);
        verdict("Decrypt", mode, n0, ref, mine); memcpy(G(out0), ref, (size_t)n0 * 16); free(ref); free(mine); return;
    }
    static u64 calls, blocks; calls++; blocks += n;
    if (ENV_ON("ABGO_TRACE_AES") && (calls < 20 || !(calls & (calls - 1))))
        fprintf(stderr, "[aes] Decrypt #%llu: %u blocks, mode %u, in %08x out %08x lr %08x (total %llu blocks)\n",
                (unsigned long long)calls, n, mode, in, out, R(c, 14), (unsigned long long)blocks);
    int big = n >= 64;
    if (big) rt_gil_release();
    dec_run(&k, in, out, n, mode);
    if (big) rt_gil_acquire();
}
static void dec_run(const Key *k, u32 in, u32 out, u32 n, u32 mode) {
    if (mode == 0) { for (; n; n--, in += 16, out += 16) dec(k, G(in), G(out)); return; }
    if (mode != 1 || !n) return;
    dec(k, G(in), G(out));                       // first block: zero IV
    for (n--, out += 16; n; n--, out += 16) {
        in += 16;
        dec(k, G(in), G(out));
        for (int i = 0; i < 16; i++) MWR1(out + i, MRD1(out + i) ^ MRD1(in - 16 + i));
    }
}
