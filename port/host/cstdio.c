// stdio and the printf/scanf family for guest code.
// Guest FILE* values are guest addresses: bionic's __sF[0..2] for stdin/out/err, otherwise small
// blocks we allocate, mapped to host FILE*s. Formatting reads guest arguments (AAPCS varargs or va_list).
#include "posix.h"
#include "compat.h"
#include "jni.h"     // JArgs: guest argument reader
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARG(n) R(c, n)
#define RET(v) SETR(c, 0, (u32)(v))
#define IMPL(name) static void imp_##name(Ctx *c)
static const char *gs(u32 p) { return p ? (const char *)G(p) : NULL; }

// ---------------------------------------------------------------- formatting
typedef struct { char *p; size_t n, cap; } Buf;
static void bput(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2 + 64; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}

// Format like printf, with arguments from the guest. Returns a malloc'd string (length in *len).
char *guest_format(const char *f, JArgs *a, size_t *len) {
    Buf b = {0};
    bput(&b, "", 0);
    while (*f) {
        if (*f != '%') { const char *e = strchr(f, '%'); size_t n = e ? (size_t)(e - f) : strlen(f); bput(&b, f, n); f += n; continue; }
        const char *start = f++;
        if (*f == '%') { bput(&b, "%", 1); f++; continue; }
        char spec[64]; int sp = 0;
        spec[sp++] = '%';
        while (*f && strchr("-+ #0'", *f)) { if (*f != '\'') spec[sp++] = *f; f++; }
        if (*f == '*') { sp += snprintf(spec + sp, 16, "%d", (int)jarg_u32(a)); f++; }
        else while (*f >= '0' && *f <= '9') spec[sp++] = *f++;
        if (*f == '.') {
            spec[sp++] = *f++;
            if (*f == '*') { sp += snprintf(spec + sp, 16, "%d", (int)jarg_u32(a)); f++; }
            else while (*f >= '0' && *f <= '9') spec[sp++] = *f++;
        }
        int lng = 0;                                   // 0 int, 1 long (32-bit on ARM), 2 long long
        for (;;) {
            if (*f == 'h') f++;
            else if (*f == 'l') { lng++; f++; }
            else if (*f == 'L' || *f == 'q' || *f == 'j') { lng = 2; f++; }
            else if (*f == 'z' || *f == 't') f++;
            else break;
        }
        char conv = *f++;
        char out[512];
        int n = 0;
        switch (conv) {
        case 'd': case 'i': {
            long long v = lng >= 2 ? (long long)jarg_u64(a) : (long long)(s32)jarg_u32(a);
            strcpy(spec + sp, "lld"); n = snprintf(out, sizeof out, spec, v); break;
        }
        case 'u': case 'o': case 'x': case 'X': {
            unsigned long long v = lng >= 2 ? jarg_u64(a) : jarg_u32(a);
            spec[sp] = 'l'; spec[sp + 1] = 'l'; spec[sp + 2] = conv; spec[sp + 3] = 0;
            n = snprintf(out, sizeof out, spec, v); break;
        }
        case 'c': spec[sp] = 'c'; spec[sp + 1] = 0; n = snprintf(out, sizeof out, spec, (int)jarg_u32(a)); break;
        case 'p': n = snprintf(out, sizeof out, "0x%x", jarg_u32(a)); break;
        case 's': {
            u32 p = jarg_u32(a);
            const char *s = p ? (const char *)G(p) : "(null)";
            char *tmp = NULL;
            if (lng && p) {                            // %ls: wide (4-byte) string, narrowed
                u32 k = 0; while (MRD4(p + 4 * k)) k++;
                tmp = malloc(k + 1);
                for (u32 i = 0; i < k; i++) tmp[i] = (char)MRD4(p + 4 * i);
                tmp[k] = 0; s = tmp;
            }
            spec[sp] = 's'; spec[sp + 1] = 0;
            int need = snprintf(NULL, 0, spec, s);
            char *o = malloc((size_t)need + 1);
            snprintf(o, (size_t)need + 1, spec, s);
            bput(&b, o, (size_t)need);
            free(o); free(tmp);
            continue;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            spec[sp] = conv; spec[sp + 1] = 0; n = snprintf(out, sizeof out, spec, jarg_double(a)); break;
        case 'n': { u32 p = jarg_u32(a); if (p) MWR4(p, (u32)b.n); continue; }
        default:                                          // unknown: copy literally
            bput(&b, start, (size_t)(f - start)); continue;
        }
        if (n > (int)sizeof out - 1) n = sizeof out - 1;
        bput(&b, out, (size_t)n);
    }
    *len = b.n;
    return b.p;
}

static void store(u32 dst, u32 size, const char *s, size_t len) {     // snprintf semantics
    if (!dst || !size) return;
    size_t n = len < size - 1 ? len : size - 1;
    memcpy(G(dst), s, n); MWR1(dst + (u32)n, 0);
}
#define VARARGS(first) JArgs a = {c, 0, first, RD4(c, REG_sp)}
#define VALIST(reg) JArgs a = {c, 1, 4, R(c, reg)}

IMPL(sprintf) { VARARGS(2); size_t n; char *s = guest_format(gs(ARG(1)), &a, &n); memcpy(G(ARG(0)), s, n + 1); free(s); RET(n); }
IMPL(vsprintf) { VALIST(2); size_t n; char *s = guest_format(gs(ARG(1)), &a, &n); memcpy(G(ARG(0)), s, n + 1); free(s); RET(n); }
IMPL(snprintf) { VARARGS(3); size_t n; char *s = guest_format(gs(ARG(2)), &a, &n); store(ARG(0), ARG(1), s, n); free(s); RET(n); }
IMPL(vsnprintf) { VALIST(3); size_t n; char *s = guest_format(gs(ARG(2)), &a, &n); store(ARG(0), ARG(1), s, n); free(s); RET(n); }
IMPL(printf) { VARARGS(1); size_t n; char *s = guest_format(gs(ARG(0)), &a, &n); fwrite(s, 1, n, stdout); free(s); RET(n); }
IMPL(android_log_print) {
    VARARGS(3); size_t n; char *s = guest_format(gs(ARG(2)), &a, &n);
    fprintf(stderr, "[%s] %s\n", gs(ARG(1)) ? gs(ARG(1)) : "", s);
    free(s); RET(n);
}

// sscanf: pass translated guest pointers to the host sscanf (all conversions take pointers)
IMPL(sscanf) {
    VARARGS(2);
    const char *f = gs(ARG(1));
    void *p[24] = {0};
    int np = 0;
    for (const char *s = f; *s && np < 24; s++) {
        if (*s != '%') continue;
        s++;
        if (*s == '%') continue;
        if (*s == '*') continue;
        u32 g = jarg_u32(&a);
        p[np++] = g ? G(g) : NULL;
        if (*s == '[') { while (*s && *s != ']') s++; }
    }
    RET(sscanf(gs(ARG(0)), f, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11],
               p[12], p[13], p[14], p[15], p[16], p[17], p[18], p[19], p[20], p[21], p[22], p[23]));
}

// ---------------------------------------------------------------- FILE handles
#define MAX_FILES 256
static struct { u32 g; FILE *f; } g_files[MAX_FILES];
static u32 g_sF;
static FILE *hf(u32 g) {
    if (!g_sF) g_sF = rt_import_addr("__sF");
    if (g == g_sF) return stdin;
    if (g == g_sF + 84) return stdout;
    if (g == g_sF + 168) return stderr;
    for (int i = 0; i < MAX_FILES; i++) if (g_files[i].g == g) return g_files[i].f;
    return NULL;
}
static u32 wrap(FILE *f) {
    if (!f) return 0;
    for (int i = 0; i < MAX_FILES; i++)
        if (!g_files[i].g) {
            g_files[i].f = f; g_files[i].g = g_malloc(84); memset(G(g_files[i].g), 0, 84);
            // bionic FILE: short _flags at 12, short _file at 14. The engine reads _file directly
            // (CXGSFile_POSIX fstat()s it for the size), so it must be the real descriptor.
            MWR2(g_files[i].g + 12, 0x0010);                 // __SRW
            MWR2(g_files[i].g + 14, (u16)_fileno(f));
            return g_files[i].g;
        }
    fclose(f);
    return 0;
}
IMPL(fopen) {
    char p[1024];
    char mode[8]; snprintf(mode, sizeof mode, "%s", gs(ARG(1)));
    FILE *f;
    if (mode[0] == 'r' && !strchr(mode, '+')) {     // reading: look up and open without the engine lock
        char gpath[1024]; snprintf(gpath, sizeof gpath, "%s", gs(ARG(0)));
        if (!strchr(mode, 'b')) strcat(mode, "b");
        rt_gil_release();
        posix_read_path(gpath, p, sizeof p);
        f = fopen(p, mode);
        if (f) setvbuf(f, NULL, _IOFBF, 65536);     // small default buffers cost a file-system request each on Switch
        rt_gil_acquire();
    } else {
        if (mode[0] != 'w') posix_copy_up(gs(ARG(0)));
        posix_host_path(gs(ARG(0)), p, sizeof p);
        if (!strchr(mode, 'b')) strcat(mode, "b");
        if (strchr(mode, 'w') || strchr(mode, 'a')) posix_mkdirs_for(p);
        posix_map_invalidate(p);
        f = fopen(p, mode);
        if (f) setvbuf(f, NULL, _IOFBF, 65536);
    }
    { void trace_file(const char *, const char *, const char *, int); char op[16]; snprintf(op, sizeof op, "fopen(%s)", mode); trace_file(op, gs(ARG(0)), p, f != NULL); }
    if (!f) rt_set_errno(2);
    else {
        posix_note_fd(_fileno(f), p);
        if (strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+')) posix_upper_added(p);
    }              // the engine mmaps the descriptor (read-only mapping cache)
    RET(wrap(f));
}
IMPL(fdopen) { RET(wrap(_fdopen((int)ARG(0), gs(ARG(1))))); }
IMPL(fclose) {
    for (int i = 0; i < MAX_FILES; i++)
        if (g_files[i].g == ARG(0)) {
            posix_note_fd(_fileno(g_files[i].f), NULL);
            fclose(g_files[i].f); g_free(g_files[i].g); g_files[i].g = 0; g_files[i].f = NULL; RET(0); return; }
    RET(0);
}
IMPL(fread) {
    FILE *f = hf(ARG(3));
    if (!f) { RET(0); return; }
    u32 dst = ARG(0), size = ARG(1), n = ARG(2);
    int big = (u64)size * n >= 262144;                  // large reads wait on the disk without the GIL
    if (big) rt_gil_release();
    size_t got = fread(G(dst), size, n, f);
    if (big) rt_gil_acquire();
    RET((u32)got);
}
IMPL(fwrite) { FILE *f = hf(ARG(3)); RET(f ? fwrite(G(ARG(0)), ARG(1), ARG(2), f) : 0); }
IMPL(fseek) { FILE *f = hf(ARG(0)); RET(f ? fseek(f, (long)(s32)ARG(1), (int)ARG(2)) : -1); }
IMPL(ftell) { FILE *f = hf(ARG(0)); RET(f ? ftell(f) : -1); }
IMPL(feof) { FILE *f = hf(ARG(0)); RET(f ? feof(f) : 1); }
IMPL(ferror) { FILE *f = hf(ARG(0)); RET(f ? ferror(f) : 1); }
IMPL(fflush) { FILE *f = ARG(0) ? hf(ARG(0)) : NULL; RET(fflush(f)); }
IMPL(fgets) { FILE *f = hf(ARG(2)); RET(f && fgets(G(ARG(0)), (int)ARG(1), f) ? ARG(0) : 0); }
IMPL(fgetc) { FILE *f = hf(ARG(0)); RET(f ? fgetc(f) : -1); }
IMPL(ungetc) { FILE *f = hf(ARG(1)); RET(f ? ungetc((int)ARG(0), f) : -1); }
IMPL(fputc) { FILE *f = hf(ARG(1)); RET(f ? fputc((int)ARG(0), f) : -1); }
IMPL(fputs) { FILE *f = hf(ARG(1)); RET(f ? fputs(gs(ARG(0)), f) : -1); }
IMPL(fprintf) { VARARGS(2); size_t n; char *s = guest_format(gs(ARG(1)), &a, &n); FILE *f = hf(ARG(0)); if (f) fwrite(s, 1, n, f); free(s); RET(n); }
IMPL(vfprintf) { VALIST(2); size_t n; char *s = guest_format(gs(ARG(1)), &a, &n); FILE *f = hf(ARG(0)); if (f) fwrite(s, 1, n, f); free(s); RET(n); }
IMPL(setvbuf) { RET(0); }

void cstdio_init(void) {
#define B(name, fn) rt_bind_import(name, imp_##fn);
    B("sprintf", sprintf) B("vsprintf", vsprintf) B("snprintf", snprintf) B("vsnprintf", vsnprintf) B("printf", printf)
    B("__android_log_print", android_log_print) B("sscanf", sscanf)
    B("fopen", fopen) B("fdopen", fdopen) B("fclose", fclose) B("fread", fread) B("fwrite", fwrite) B("fseek", fseek)
    B("ftell", ftell) B("feof", feof) B("ferror", ferror) B("fflush", fflush) B("fgets", fgets) B("fgetc", fgetc)
    B("getc", fgetc) B("__srget", fgetc) B("getwc", fgetc) B("ungetc", ungetc) B("ungetwc", ungetc)
    B("fputc", fputc) B("putc", fputc) B("putwc", fputc) B("fputs", fputs) B("fprintf", fprintf) B("vfprintf", vfprintf)
    B("setvbuf", setvbuf)
#undef B
}
