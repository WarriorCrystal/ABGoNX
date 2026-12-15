// CXGSTextureAtlas::GetTilePosition(const char *name): the tile index of a texture name in an atlas, or 0xffff.
// The original copies the name into a 1 KB stack buffer with strncpy (which zero-fills all of it), lower-cases
// it, hashes it and binary-searches the atlas's sorted tile keys. Sprites look their textures up by name every
// frame, across each atlas in turn: about 600 calls a frame in a race. The result only depends on the name's
// text and the atlas's tile table, so it is cached by (atlas, tile table, name address, name text); a hit is a
// short compare. Anything else (long names, misses in the cache) runs the original.
#include "rt.h"
#include "rt_host.h"
#include "decls.h"
#include <string.h>

#define TC_TEXT 56
typedef struct { u32 atlas, tiles, count, name, len, result; char text[TC_TEXT]; } TileCache;
static TileCache g_tc[2048];

void f_0044a038(Ctx *c) {
    u32 atlas = R(c, 0), name = R(c, 1);
    if (ENV_ON("ABGO_NO_TILE_CACHE") || !name) { f_0044a038_orig(c); return; }
    u32 tiles = MRD4(atlas + 0x2c), count = MRD2(atlas + 40);
    const char *s = (const char *)G(name);
    u32 len = 0, h = 2166136261u;
    while (len < TC_TEXT && s[len]) { h = (h ^ (u8)s[len]) * 16777619u; len++; }
    if (len >= TC_TEXT) { f_0044a038_orig(c); return; }
    h ^= atlas * 2654435761u ^ name;
    TileCache *e = &g_tc[(h ^ (h >> 15)) & 2047];
    if (e->atlas == atlas && e->name == name && e->tiles == tiles && e->count == count && e->len == len &&
        !memcmp(e->text, s, len)) { SETR(c, 0, e->result); return; }
    char text[TC_TEXT]; memcpy(text, s, len);      // the original may run other threads' code (imports)
    f_0044a038_orig(c);
    e->atlas = atlas; e->name = name; e->tiles = tiles; e->count = count; e->len = len; e->result = R(c, 0);
    memcpy(e->text, text, len);
}
