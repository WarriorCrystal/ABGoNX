// Fake JNI for the recompiled engine: JavaVM / JNIEnv function tables in guest memory whose entries
// are host functions. Java objects are handles into a host table. Java methods the engine calls are
// implemented in java.c, looked up by "class.method(signature)".
#pragma once
#include "rt_host.h"

typedef enum { JO_NONE, JO_CLASS, JO_STRING, JO_ARRAY, JO_OBJECT } JObjKind;

typedef struct JObj {
    JObjKind kind;
    char *cls;          // class name (for CLASS: the class itself; for OBJECT: its class)
    char *str;          // STRING: UTF-8 value
    u32 data, len, elem; // ARRAY: guest buffer, element count, element size (0 = object array)
    u32 *objs;          // object array elements (handles)
    void *host;         // OBJECT: host-side state
} JObj;

// Argument reader for Call*Method / Call*MethodV / Call*MethodA
typedef struct {
    Ctx *c;
    int mode;           // 0: AAPCS varargs (reg index + stack), 1: va_list (guest pointer), 2: jvalue array
    int reg;            // next core register (varargs)
    u32 sp;             // next stack slot (varargs) or va_list / jvalue pointer
} JArgs;
u32 jarg_u32(JArgs *a);
u64 jarg_u64(JArgs *a);
float jarg_float(JArgs *a);     // floats arrive promoted to double in varargs/va_list, as float in jvalue
double jarg_double(JArgs *a);

typedef u64 (*JavaImpl)(Ctx *c, u32 self, JArgs *args);    // returns the value (as raw bits)
typedef struct { const char *key; JavaImpl fn; } JavaMethod; // key: "com/x/Y.method(sig)"

u32 jni_init(void);                     // returns the guest JavaVM*
u32 jni_vm(void);                       // guest JavaVM*
u32 jni_env(void);                      // guest JNIEnv* (same for every thread)
u32 jni_new_string(const char *utf8);   // handle
const char *jni_string(u32 handle);     // UTF-8 of a string handle, or NULL
u32 jni_new_object(const char *cls, void *host);
u32 jni_new_byte_array(const void *data, u32 n);   // byte[] with a copy of data
JObj *jni_obj(u32 handle);
u32 jni_class(const char *name);

extern const JavaMethod g_java_methods[];   // java.c
