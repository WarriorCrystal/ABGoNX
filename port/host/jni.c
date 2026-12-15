// Fake JNI (see jni.h).
#include "jni.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_OBJS 65536
#define HANDLE_BASE 0x1000u
static JObj g_objs[MAX_OBJS];
static u32 g_nobjs = 1;
static u32 g_vm, g_env;

JObj *jni_obj(u32 h) { return (h >= HANDLE_BASE && h - HANDLE_BASE < g_nobjs) ? &g_objs[h - HANDLE_BASE] : NULL; }

static u32 new_obj(JObjKind k, const char *cls) {
    if (g_nobjs == MAX_OBJS) { fprintf(stderr, "[jni] object table full\n"); abort(); }
    JObj *o = &g_objs[g_nobjs];
    memset(o, 0, sizeof *o);
    o->kind = k;
    o->cls = cls ? strdup(cls) : NULL;
    return HANDLE_BASE + g_nobjs++;
}

u32 jni_class(const char *name) {
    for (u32 i = 1; i < g_nobjs; i++)
        if (g_objs[i].kind == JO_CLASS && !strcmp(g_objs[i].cls, name)) return HANDLE_BASE + i;
    return new_obj(JO_CLASS, name);
}

u32 jni_new_string(const char *s) { u32 h = new_obj(JO_STRING, "java/lang/String"); jni_obj(h)->str = strdup(s ? s : ""); return h; }
const char *jni_string(u32 h) { JObj *o = jni_obj(h); return o && o->kind == JO_STRING ? o->str : NULL; }
u32 jni_new_object(const char *cls, void *host) { u32 h = new_obj(JO_OBJECT, cls); jni_obj(h)->host = host; return h; }
u32 jni_env(void) { return g_env; }

// ---------------------------------------------------------------- method IDs
typedef struct { char *cls, *name, *sig; int is_static; JavaImpl fn; int warned; } JMethod;
static JMethod g_methods[4096];
static u32 g_nmethods;

static u32 method_id(const char *cls, const char *name, const char *sig, int is_static) {
    for (u32 i = 0; i < g_nmethods; i++)
        if (!strcmp(g_methods[i].cls, cls) && !strcmp(g_methods[i].name, name) && !strcmp(g_methods[i].sig, sig)) return 0x100 + i;
    JMethod *m = &g_methods[g_nmethods];
    m->cls = strdup(cls); m->name = strdup(name); m->sig = strdup(sig); m->is_static = is_static;
    char key[1024];
    snprintf(key, sizeof key, "%s.%s%s", cls, name, sig);
    for (const JavaMethod *j = g_java_methods; j->key; j++) if (!strcmp(j->key, key)) m->fn = j->fn;
    return 0x100 + g_nmethods++;
}

// fields: same scheme, values stored per (class, name) for statics, ignored for instances
typedef struct { char *cls, *name, *sig; u64 value; } JField;
static JField g_fields[1024];
static u32 g_nfields;
static u32 field_id(const char *cls, const char *name, const char *sig) {
    for (u32 i = 0; i < g_nfields; i++) if (!strcmp(g_fields[i].cls, cls) && !strcmp(g_fields[i].name, name)) return 0x100 + i;
    JField *f = &g_fields[g_nfields];
    f->cls = strdup(cls); f->name = strdup(name); f->sig = strdup(sig);
    // android.os.Build fields and the like
    if (!strcmp(name, "SDK_INT")) f->value = 19;
    else if (!strcmp(name, "versionCode")) f->value = 226;                 // PackageInfo of 1.8.7
    else if (sig[0] == 'L' && !strcmp(sig, "Ljava/lang/String;")) {
        const char *v = !strcmp(name, "MODEL") ? "ABGoPort" : !strcmp(name, "MANUFACTURER") ? "ABGoPort"
                      : !strcmp(name, "RELEASE") ? "4.4" : !strcmp(name, "versionName") ? "1.8.7"
                      : !strcmp(name, "dataDir") ? "/data/data/com.rovio.angrybirdsgo" : "";
        f->value = jni_new_string(v);
    }
    return 0x100 + g_nfields++;
}

// ---------------------------------------------------------------- arguments
u32 jarg_u32(JArgs *a) {
    if (a->mode == 0) { if (a->reg < 4) return R(a->c, a->reg++); u32 v = MRD4(a->sp); a->sp += 4; return v; }
    if (a->mode == 1) { u32 v = MRD4(a->sp); a->sp += 4; return v; }
    u32 v = MRD4(a->sp); a->sp += 8; return v;
}
u64 jarg_u64(JArgs *a) {
    if (a->mode == 0) {
        if (a->reg & 1) a->reg++;
        if (a->reg < 4) { u64 v = R(a->c, a->reg) | (u64)R(a->c, a->reg + 1) << 32; a->reg += 2; return v; }
        a->sp = (a->sp + 7) & ~7u; u64 v = MRD8(a->sp); a->sp += 8; return v;
    }
    if (a->mode == 1) { a->sp = (a->sp + 7) & ~7u; u64 v = MRD8(a->sp); a->sp += 8; return v; }
    u64 v = MRD8(a->sp); a->sp += 8; return v;
}
double jarg_double(JArgs *a) { return F64(jarg_u64(a)); }
float jarg_float(JArgs *a) { return a->mode == 2 ? F32(jarg_u32(a)) : (float)jarg_double(a); }

// ---------------------------------------------------------------- calls
static u64 call_method(Ctx *c, u32 obj, u32 mid, JArgs *a) {
    if (mid < 0x100 || mid - 0x100 >= g_nmethods) { fprintf(stderr, "[jni] bad method id %x\n", mid); return 0; }
    JMethod *m = &g_methods[mid - 0x100];
    if (m->fn) return m->fn(c, obj, a);
    if (!m->warned) { fprintf(stderr, "[jni] unimplemented %s.%s%s -> 0\n", m->cls, m->name, m->sig); m->warned = 1; }
    return 0;
}

static void ret64(Ctx *c, u64 v) { SETR(c, 0, (u32)v); SETR(c, 1, (u32)(v >> 32)); }
// Call<T>Method(env, obj, mid, ...), V: (env, obj, mid, va_list), A: (env, obj, mid, jvalue*)
#define CALLS(kind, first)                                                                  \
    static void j_call_##kind(Ctx *c) { JArgs a = {c, 0, first, RD4(c, REG_sp)}; ret64(c, call_method(c, R(c, 1), R(c, 2), &a)); } \
    static void j_callv_##kind(Ctx *c) { JArgs a = {c, 1, 4, R(c, 3)}; ret64(c, call_method(c, R(c, 1), R(c, 2), &a)); }        \
    static void j_calla_##kind(Ctx *c) { JArgs a = {c, 2, 4, R(c, 3)}; ret64(c, call_method(c, R(c, 1), R(c, 2), &a)); }
CALLS(m, 3)
// nonvirtual: (env, obj, clazz, mid, ...)
static void j_call_nv(Ctx *c) { JArgs a = {c, 0, 4, RD4(c, REG_sp)}; ret64(c, call_method(c, R(c, 1), R(c, 3), &a)); }
static void j_callv_nv(Ctx *c) { JArgs a = {c, 1, 4, MRD4(RD4(c, REG_sp))}; ret64(c, call_method(c, R(c, 1), R(c, 3), &a)); }
static void j_calla_nv(Ctx *c) { JArgs a = {c, 2, 4, MRD4(RD4(c, REG_sp))}; ret64(c, call_method(c, R(c, 1), R(c, 3), &a)); }
static void j_new_object(Ctx *c) {                 // NewObject(env, clazz, mid, ...): run <init>, return a new object
    JObj *k = jni_obj(R(c, 1));
    u32 h = jni_new_object(k ? k->cls : "?", NULL);
    JArgs a = {c, 0, 3, RD4(c, REG_sp)};
    call_method(c, h, R(c, 2), &a);
    SETR(c, 0, h);
}
static void j_new_objectv(Ctx *c) { JObj *k = jni_obj(R(c, 1)); u32 h = jni_new_object(k ? k->cls : "?", NULL); JArgs a = {c, 1, 4, R(c, 3)}; call_method(c, h, R(c, 2), &a); SETR(c, 0, h); }
static void j_new_objecta(Ctx *c) { JObj *k = jni_obj(R(c, 1)); u32 h = jni_new_object(k ? k->cls : "?", NULL); JArgs a = {c, 2, 4, R(c, 3)}; call_method(c, h, R(c, 2), &a); SETR(c, 0, h); }

// ---------------------------------------------------------------- classes, methods, fields
static const char *gstr(u32 p) { return p ? (const char *)G(p) : ""; }
static void j_get_version(Ctx *c) { SETR(c, 0, 0x00010006); }
static void j_find_class(Ctx *c) { SETR(c, 0, jni_class(gstr(R(c, 1)))); }
static void j_get_object_class(Ctx *c) { JObj *o = jni_obj(R(c, 1)); SETR(c, 0, jni_class(o && o->cls ? o->cls : "java/lang/Object")); }
static void j_get_superclass(Ctx *c) { SETR(c, 0, jni_class("java/lang/Object")); }
static void j_is_instance_of(Ctx *c) { SETR(c, 0, 1); }
static void j_is_assignable(Ctx *c) { SETR(c, 0, 1); }
static void j_get_method_id(Ctx *c) { JObj *k = jni_obj(R(c, 1)); SETR(c, 0, method_id(k ? k->cls : "?", gstr(R(c, 2)), gstr(R(c, 3)), 0)); }
static void j_get_static_method_id(Ctx *c) { JObj *k = jni_obj(R(c, 1)); SETR(c, 0, method_id(k ? k->cls : "?", gstr(R(c, 2)), gstr(R(c, 3)), 1)); }
static void j_get_field_id(Ctx *c) { JObj *k = jni_obj(R(c, 1)); SETR(c, 0, field_id(k ? k->cls : "?", gstr(R(c, 2)), gstr(R(c, 3)))); }
static JField *fld(u32 id) { return id >= 0x100 && id - 0x100 < g_nfields ? &g_fields[id - 0x100] : NULL; }
static void j_get_field(Ctx *c) { JField *f = fld(R(c, 2)); ret64(c, f ? f->value : 0); }         // (env, obj|clazz, fid)
static void j_set_field32(Ctx *c) { JField *f = fld(R(c, 2)); if (f) f->value = R(c, 3); }
static void j_set_field64(Ctx *c) { JField *f = fld(R(c, 2)); if (f) f->value = MRD8(RD4(c, REG_sp)); }

// ---------------------------------------------------------------- references, exceptions
static void j_ret_arg1(Ctx *c) { SETR(c, 0, R(c, 1)); }
static void j_ret0(Ctx *c) { SETR(c, 0, 0); }
static void j_nop(Ctx *c) { (void)c; }
static void j_is_same(Ctx *c) { SETR(c, 0, R(c, 1) == R(c, 2)); }
static void j_fatal(Ctx *c) { fprintf(stderr, "[jni] FatalError: %s\n", gstr(R(c, 1))); abort(); }
static void j_throw_new(Ctx *c) { fprintf(stderr, "[jni] ThrowNew: %s\n", gstr(R(c, 2))); SETR(c, 0, 0); }
static void j_get_java_vm(Ctx *c) { MWR4(R(c, 1), g_vm); SETR(c, 0, 0); }
static void j_ref_type(Ctx *c) { SETR(c, 0, 2); }

// ---------------------------------------------------------------- strings
static void j_new_string_utf(Ctx *c) { SETR(c, 0, R(c, 1) ? jni_new_string(gstr(R(c, 1))) : 0); }
static void j_get_string_utf_chars(Ctx *c) {
    const char *s = jni_string(R(c, 1));
    if (R(c, 2)) MWR1(R(c, 2), 1);
    SETR(c, 0, g_strdup_host(s ? s : ""));
}
static void j_release_string_utf_chars(Ctx *c) { g_free(R(c, 2)); }
static void j_get_string_utf_length(Ctx *c) { const char *s = jni_string(R(c, 1)); SETR(c, 0, s ? (u32)strlen(s) : 0); }
static u32 utf8_to_utf16(const char *s, u16 *out) {     // out may be NULL (count only)
    u32 n = 0;
    while (*s) {
        u32 cp; u8 b = (u8)*s++;
        if (b < 0x80) cp = b;
        else if ((b & 0xe0) == 0xc0) { cp = (b & 0x1f) << 6 | (*s++ & 0x3f); }
        else if ((b & 0xf0) == 0xe0) { cp = (b & 0x0f) << 12; cp |= (*s++ & 0x3f) << 6; cp |= (*s++ & 0x3f); }
        else { cp = (b & 0x07) << 18; cp |= (*s++ & 0x3f) << 12; cp |= (*s++ & 0x3f) << 6; cp |= (*s++ & 0x3f); }
        if (cp >= 0x10000) { if (out) { out[n] = (u16)(0xd800 + ((cp - 0x10000) >> 10)); out[n + 1] = (u16)(0xdc00 + (cp & 0x3ff)); } n += 2; }
        else { if (out) out[n] = (u16)cp; n++; }
    }
    return n;
}
static void j_get_string_length(Ctx *c) { const char *s = jni_string(R(c, 1)); SETR(c, 0, s ? utf8_to_utf16(s, NULL) : 0); }
static void j_get_string_chars(Ctx *c) {
    const char *s = jni_string(R(c, 1)); if (!s) s = "";
    u32 n = utf8_to_utf16(s, NULL), p = g_malloc(2 * n + 2);
    utf8_to_utf16(s, (u16 *)G(p)); MWR2(p + 2 * n, 0);
    if (R(c, 2)) MWR1(R(c, 2), 1);
    SETR(c, 0, p);
}
static void j_release_string_chars(Ctx *c) { g_free(R(c, 2)); }
static void j_new_string(Ctx *c) {                    // NewString(env, const jchar*, len) -> UTF-8
    u32 p = R(c, 1), n = R(c, 2);
    char *buf = malloc(4 * n + 1), *o = buf;
    for (u32 i = 0; i < n; i++) {
        u32 cp = MRD2(p + 2 * i);
        if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < n) { cp = 0x10000 + ((cp - 0xd800) << 10) + (MRD2(p + 2 * ++i) - 0xdc00); }
        if (cp < 0x80) *o++ = (char)cp;
        else if (cp < 0x800) { *o++ = (char)(0xc0 | cp >> 6); *o++ = (char)(0x80 | (cp & 0x3f)); }
        else if (cp < 0x10000) { *o++ = (char)(0xe0 | cp >> 12); *o++ = (char)(0x80 | ((cp >> 6) & 0x3f)); *o++ = (char)(0x80 | (cp & 0x3f)); }
        else { *o++ = (char)(0xf0 | cp >> 18); *o++ = (char)(0x80 | ((cp >> 12) & 0x3f)); *o++ = (char)(0x80 | ((cp >> 6) & 0x3f)); *o++ = (char)(0x80 | (cp & 0x3f)); }
    }
    *o = 0;
    SETR(c, 0, jni_new_string(buf));
    free(buf);
}
static void j_get_string_utf_region(Ctx *c) {         // (env, str, start, len, char *buf) - start/len in UTF-16 units; ASCII approx
    const char *s = jni_string(R(c, 1)); u32 st = R(c, 2), n = R(c, 3), buf = MRD4(RD4(c, REG_sp));
    if (!s) s = "";
    u32 l = (u32)strlen(s);
    if (st > l) st = l;
    if (st + n > l) n = l - st;
    memcpy(G(buf), s + st, n); MWR1(buf + n, 0);
}

// ---------------------------------------------------------------- arrays
static u32 new_array(u32 n, u32 elem) {
    u32 h = new_obj(JO_ARRAY, NULL);
    JObj *o = jni_obj(h);
    o->len = n; o->elem = elem;
    if (elem) { o->data = g_malloc(n * elem + 8); memset(G(o->data), 0, n * elem + 8); }
    else o->objs = calloc(n + 1, 4);
    return h;
}
u32 jni_new_byte_array(const void *data, u32 n) {
    u32 h = new_array(n, 1);
    if (n) memcpy(G(jni_obj(h)->data), data, n);
    return h;
}
static const u32 k_prim_size[8] = {1, 1, 2, 2, 4, 8, 4, 8};   // boolean byte char short int long float double
#define NEWARR(i) static void j_new_arr##i(Ctx *c) { SETR(c, 0, new_array(R(c, 1), k_prim_size[i])); }
NEWARR(0) NEWARR(1) NEWARR(2) NEWARR(3) NEWARR(4) NEWARR(5) NEWARR(6) NEWARR(7)
static void j_new_object_array(Ctx *c) {
    u32 h = new_array(R(c, 1), 0);
    JObj *o = jni_obj(h);
    for (u32 i = 0; i < o->len; i++) o->objs[i] = R(c, 3);
    SETR(c, 0, h);
}
static void j_array_length(Ctx *c) { JObj *o = jni_obj(R(c, 1)); SETR(c, 0, o ? o->len : 0); }
static void j_get_obj_elem(Ctx *c) { JObj *o = jni_obj(R(c, 1)); SETR(c, 0, o && o->objs && R(c, 2) < o->len ? o->objs[R(c, 2)] : 0); }
static void j_set_obj_elem(Ctx *c) { JObj *o = jni_obj(R(c, 1)); if (o && o->objs && R(c, 2) < o->len) o->objs[R(c, 2)] = R(c, 3); }
static void j_get_arr_elems(Ctx *c) { JObj *o = jni_obj(R(c, 1)); if (R(c, 2)) MWR1(R(c, 2), 0); SETR(c, 0, o ? o->data : 0); }
static void j_get_arr_region(Ctx *c) {                // (env, arr, start, len, buf)
    JObj *o = jni_obj(R(c, 1)); u32 buf = MRD4(RD4(c, REG_sp));
    if (o && o->data) memcpy(G(buf), G(o->data + R(c, 2) * o->elem), R(c, 3) * o->elem);
}
static void j_set_arr_region(Ctx *c) {
    JObj *o = jni_obj(R(c, 1)); u32 buf = MRD4(RD4(c, REG_sp));
    if (o && o->data) memcpy(G(o->data + R(c, 2) * o->elem), G(buf), R(c, 3) * o->elem);
}
static void j_get_critical(Ctx *c) { JObj *o = jni_obj(R(c, 1)); SETR(c, 0, o ? o->data : 0); }

// ---------------------------------------------------------------- natives registration
static void j_register_natives(Ctx *c) {
    JObj *k = jni_obj(R(c, 1));
    u32 tab = R(c, 2), n = R(c, 3);
    for (u32 i = 0; i < n; i++)
        fprintf(stderr, "[jni] RegisterNatives %s.%s%s -> %08x\n", k ? k->cls : "?",
                gstr(MRD4(tab + 12 * i)), gstr(MRD4(tab + 12 * i + 4)), MRD4(tab + 12 * i + 8));
    SETR(c, 0, 0);
}

// ---------------------------------------------------------------- JavaVM
static void vm_get_env(Ctx *c) { MWR4(R(c, 1), g_env); SETR(c, 0, 0); }
static void vm_attach(Ctx *c) { if (R(c, 1)) MWR4(R(c, 1), g_env); SETR(c, 0, 0); }

static void j_unimplemented(Ctx *c) { (void)c; fprintf(stderr, "[jni] unimplemented JNI function called (lr=%08x)\n", R(c, 14)); abort(); }

u32 jni_vm(void) { return g_vm; }
u32 jni_init(void) {
    HostFn t[233];
    for (int i = 0; i < 233; i++) t[i] = j_unimplemented;
    t[4] = j_get_version; t[6] = j_find_class; t[10] = j_get_superclass; t[11] = j_is_assignable;
    t[14] = j_throw_new; t[15] = j_ret0; t[16] = j_nop; t[17] = j_nop; t[18] = j_fatal;
    t[19] = j_ret0; t[20] = j_ret_arg1; t[21] = j_ret_arg1; t[22] = j_nop; t[23] = j_nop; t[24] = j_is_same;
    t[25] = j_ret_arg1; t[26] = j_ret0; t[28] = j_new_object; t[29] = j_new_objectv; t[30] = j_new_objecta;
    t[31] = j_get_object_class; t[32] = j_is_instance_of; t[33] = j_get_method_id;
    for (int i = 34; i < 64; i += 3) { t[i] = j_call_m; t[i + 1] = j_callv_m; t[i + 2] = j_calla_m; }
    for (int i = 64; i < 94; i += 3) { t[i] = j_call_nv; t[i + 1] = j_callv_nv; t[i + 2] = j_calla_nv; }
    t[94] = j_get_field_id;
    for (int i = 95; i <= 103; i++) t[i] = j_get_field;
    for (int i = 104; i <= 112; i++) t[i] = (i == 110 || i == 112) ? j_set_field64 : j_set_field32;
    t[113] = j_get_static_method_id;
    for (int i = 114; i < 144; i += 3) { t[i] = j_call_m; t[i + 1] = j_callv_m; t[i + 2] = j_calla_m; }
    t[144] = j_get_field_id;
    for (int i = 145; i <= 153; i++) t[i] = j_get_field;
    for (int i = 154; i <= 162; i++) t[i] = (i == 160 || i == 162) ? j_set_field64 : j_set_field32;
    t[163] = j_new_string; t[164] = j_get_string_length; t[165] = j_get_string_chars; t[166] = j_release_string_chars;
    t[167] = j_new_string_utf; t[168] = j_get_string_utf_length; t[169] = j_get_string_utf_chars;
    t[170] = j_release_string_utf_chars; t[171] = j_array_length; t[172] = j_new_object_array;
    t[173] = j_get_obj_elem; t[174] = j_set_obj_elem;
    t[175] = j_new_arr0; t[176] = j_new_arr1; t[177] = j_new_arr2; t[178] = j_new_arr3;
    t[179] = j_new_arr4; t[180] = j_new_arr5; t[181] = j_new_arr6; t[182] = j_new_arr7;
    for (int i = 183; i <= 190; i++) t[i] = j_get_arr_elems;
    for (int i = 191; i <= 198; i++) t[i] = j_nop;
    for (int i = 199; i <= 206; i++) t[i] = j_get_arr_region;
    for (int i = 207; i <= 214; i++) t[i] = j_set_arr_region;
    t[215] = j_register_natives; t[216] = j_ret0; t[217] = j_ret0; t[218] = j_ret0; t[219] = j_get_java_vm;
    t[221] = j_get_string_utf_region; t[222] = j_get_critical; t[223] = j_nop;
    t[226] = j_ret_arg1; t[227] = j_nop; t[228] = j_ret0; t[232] = j_ref_type;

    u32 table = g_malloc(233 * 4);
    for (int i = 0; i < 233; i++) MWR4(table + 4 * i, i < 4 ? 0 : rt_hostfn(t[i], "jni"));
    g_env = g_malloc(4);
    MWR4(g_env, table);

    u32 vmt = g_malloc(8 * 4);
    HostFn v[8] = {0, 0, 0, j_ret0, vm_attach, j_ret0, vm_get_env, vm_attach};
    for (int i = 0; i < 8; i++) MWR4(vmt + 4 * i, v[i] ? rt_hostfn(v[i], "javavm") : 0);
    g_vm = g_malloc(4);
    MWR4(g_vm, vmt);
    return g_vm;
}
