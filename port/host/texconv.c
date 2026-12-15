// Texture conversions for GPUs that lack a format the game uses (the Switch's: Mesa on nouveau decodes ETC1
// and repacks 16-bit RGBA texel by texel on the CPU, slowly enough to freeze the game while a race loads).
// These produce plain RGBA8, which the driver copies as is.
#include <stdint.h>
#include <string.h>
#include "texconv.h"

static const int k_etc1_mod[8][2] = { {2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183} };

static inline uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

// one 4x4 block (8 bytes, big-endian bit order) into 16 RGBA texels, written to out[y * 4 + x]
static void etc1_block(const uint8_t *b, uint32_t out[16]) {
    uint32_t hi = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    uint32_t lo = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7];
    int flip = hi & 1, diff = hi >> 1 & 1;
    int c[2][3];
    if (diff) {
        for (int k = 0; k < 3; k++) {
            int base = hi >> (27 - 8 * k) & 31, d = hi >> (24 - 8 * k) & 7;
            if (d & 4) d -= 8;
            int second = (base + d) & 31;
            c[0][k] = base << 3 | base >> 2;
            c[1][k] = second << 3 | second >> 2;
        }
    } else {
        for (int k = 0; k < 3; k++) {
            c[0][k] = (hi >> (28 - 8 * k) & 15) * 17;
            c[1][k] = (hi >> (24 - 8 * k) & 15) * 17;
        }
    }
    const int *m[2] = { k_etc1_mod[hi >> 5 & 7], k_etc1_mod[hi >> 2 & 7] };
    for (int x = 0; x < 4; x++)
        for (int y = 0; y < 4; y++) {
            int i = x * 4 + y, sub = flip ? y >= 2 : x >= 2;
            int msb = lo >> (i + 16) & 1, lsb = lo >> i & 1;
            int delta = m[sub][lsb];
            if (msb) delta = -delta;
            out[y * 4 + x] = (uint32_t)clamp8(c[sub][0] + delta) | (uint32_t)clamp8(c[sub][1] + delta) << 8
                           | (uint32_t)clamp8(c[sub][2] + delta) << 16 | 0xff000000u;
        }
}

size_t etc1_size(int w, int h) { return (size_t)((w + 3) / 4) * (size_t)((h + 3) / 4) * 8; }

void etc1_to_rgba8(const void *src, int w, int h, void *dst) {
    const uint8_t *s = src; uint32_t *d = dst, t[16];
    for (int by = 0; by < h; by += 4)
        for (int bx = 0; bx < w; bx += 4, s += 8) {
            etc1_block(s, t);
            int cw = w - bx < 4 ? w - bx : 4, ch = h - by < 4 ? h - by : 4;
            for (int y = 0; y < ch; y++) memcpy(d + (size_t)(by + y) * (size_t)w + bx, t + y * 4, (size_t)cw * 4);
        }
}

// GL_UNSIGNED_SHORT_4_4_4_4 (R in the top nibble) and _5_5_5_1 (R in the top five bits, A in bit 0)
static uint32_t g_lut4444[65536], g_lut5551[65536];
static int g_lut_ready;
static void make_luts(void) {
    for (uint32_t v = 0; v < 65536; v++) {
        g_lut4444[v] = (v >> 12 & 15) * 17 | (v >> 8 & 15) * 17 << 8 | (v >> 4 & 15) * 17 << 16 | (v & 15) * 17u << 24;
        uint32_t r = v >> 11 & 31, g = v >> 6 & 31, b = v >> 1 & 31;
        g_lut5551[v] = (r << 3 | r >> 2) | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2) << 16 | (v & 1 ? 0xff000000u : 0);
    }
    g_lut_ready = 1;
}
void rgba16_to_rgba8(const void *src, int w, int h, int src_stride, int is5551, void *dst) {
    if (!g_lut_ready) make_luts();
    const uint32_t *lut = is5551 ? g_lut5551 : g_lut4444;
    uint32_t *d = dst;
    for (int y = 0; y < h; y++) {
        const uint16_t *s = (const uint16_t *)((const uint8_t *)src + (size_t)y * (size_t)src_stride);
        for (int x = 0; x < w; x++) *d++ = lut[s[x]];
    }
}
