// Java methods the engine calls through JNI, implemented on the host.
// Key format: "<class>.<method><signature>". Anything not listed returns 0/null (logged once).
#include "jni.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static u64 ret_true(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return 1; }
static u64 ret_false(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return 0; }
static u64 ret_empty_string(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string(""); }
static u64 ret_lang(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("en"); }
static u64 ret_country(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("US"); }
static u64 locale_default(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_object("java/util/Locale", NULL); }
static u64 obj_to_string(Ctx *c, u32 self, JArgs *a) {
    (void)c; (void)a;
    const char *s = jni_string(self);
    return jni_new_string(s ? s : "");
}

#define ACT "com/rovio/angrybirdsgo/AngryBirdsGoActivity."
static u64 package_name(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("com.rovio.angrybirdsgo"); }
static u64 so_name(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("libABK.so"); }
static u64 null_obj(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return 0; }
static u64 class_loader(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_object("java/lang/ClassLoader", NULL); }
static u64 load_class(Ctx *c, u32 self, JArgs *a) {     // ClassLoader.loadClass("a.b.C") -> class a/b/C
    (void)c; (void)self;
    const char *n = jni_string(jarg_u32(a));
    char buf[256]; snprintf(buf, sizeof buf, "%s", n ? n : "?");
    for (char *p = buf; *p; p++) if (*p == '.') *p = '/';
    return jni_class(buf);
}
static u64 package_manager(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_object("android/content/pm/PackageManager", NULL); }
static u64 package_info(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_object("android/content/pm/PackageInfo", NULL); }
int g_screen_w = 1280, g_screen_h = 720;
static u64 dev_w(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return (u64)g_screen_w; }
static u64 dev_h(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return (u64)g_screen_h; }
#define DATA_DIR "/data/data/com.rovio.angrybirdsgo"
static u64 file_obj(const char *path) { return jni_new_object("java/io/File", strdup(path)); }
static u64 files_dir(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return file_obj(DATA_DIR "/files"); }
static u64 cache_dir(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return file_obj(DATA_DIR "/cache"); }
static u64 file_path(Ctx *c, u32 self, JArgs *a) {
    (void)c; (void)a;
    JObj *o = jni_obj(self);
    return jni_new_string(o && o->host ? (const char *)o->host : "");
}
static u64 expansion_name(Ctx *c, u32 self, JArgs *a) {
    (void)c; (void)self;
    const char *kind = jni_string(jarg_u32(a));
    char p[256];
    snprintf(p, sizeof p, "/sdcard/Android/obb/com.rovio.angrybirdsgo/%s.226.com.rovio.angrybirdsgo.obb", kind ? kind : "main");
    return jni_new_string(p);
}
static u64 app_info(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_object("android/content/pm/ApplicationInfo", NULL); }
static u64 runtime(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_object("java/lang/Runtime", NULL); }
static u64 cpus(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return 4; }
static u64 locale_string(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("en_US"); }
static u64 cache_path(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string(DATA_DIR "/cache"); }
static u64 device_id(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("abgo-port-0000000000000001"); }
static u64 free_space(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return 8ull << 30; }   // 8 GB
static u64 ret_zero(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return 0; }
// Offline answers for the online services (Skynest, Google Play, push notifications, ads).
static u64 str_none(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("none"); }
static u64 user_agent(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("ABGoPort/1.8.7 (Windows)"); }
static u64 installer(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return jni_new_string("com.android.vending"); }
static u64 ppi(Ctx *c, u32 self, JArgs *a) { (void)c; (void)self; (void)a; return 160; }
static u64 uuid_new(Ctx *c, u32 self, JArgs *a) {
    (void)c; (void)self; (void)a;
    char *u = malloc(40);
    snprintf(u, 40, "%08x-%04x-4%03x-a%03x-%04x%08x", rand() ^ (rand() << 16), rand() & 0xffff, rand() & 0xfff,
             rand() & 0xfff, rand() & 0xffff, rand() ^ (rand() << 16));
    return jni_new_object("java/util/UUID", u);
}
static u64 uuid_string(Ctx *c, u32 self, JArgs *a) {
    (void)c; (void)a;
    JObj *o = jni_obj(self);
    return jni_new_string(o && o->host ? (const char *)o->host : "00000000-0000-4000-a000-000000000000");
}

// com.rovio.fusion.FileReader.readFile(path): the whole file as byte[], null if it cannot be read
#include "posix.h"
#include "android.h"
static u64 fusion_read_file(Ctx *c, u32 self, JArgs *a) {
    (void)c; (void)self;
    const char *path = jni_string(jarg_u32(a));
    char host[1024]; posix_read_path(path ? path : "", host, sizeof host);
    FILE *f = fopen(host, "rb");
    if (!f && path && path[0] != '/' && android_asset_path(path, host, sizeof host)) f = fopen(host, "rb");   // an APK asset
    if (!f) { fprintf(stderr, "[java] FileReader.readFile(%s): not found (%s)\n", path ? path : "?", host); return 0; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    void *buf = malloc(n > 0 ? (size_t)n : 1);
    size_t got = fread(buf, 1, n > 0 ? (size_t)n : 0, f); fclose(f);
    u64 r = jni_new_byte_array(buf, (u32)got); free(buf);
    fprintf(stderr, "[java] FileReader.readFile(%s): %u bytes\n", path, (unsigned)got);
    return r;
}

const JavaMethod g_java_methods[] = {
    {"com/rovio/fusion/FileReader.readFile(Ljava/lang/String;)[B", fusion_read_file},
    {ACT "getPackageName()Ljava/lang/String;", package_name},
    {ACT "getSharedObjectFilename()Ljava/lang/String;", so_name},
    {ACT "getDebugSharedObjectSha1Digest()Ljava/lang/String;", null_obj},
    {ACT "getClassLoader()Ljava/lang/ClassLoader;", class_loader},
    {"java/lang/ClassLoader.loadClass(Ljava/lang/String;)Ljava/lang/Class;", load_class},
    {ACT "getPackageManager()Landroid/content/pm/PackageManager;", package_manager},
    {"android/content/pm/PackageManager.getPackageInfo(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;", package_info},
    {ACT "getDeviceWidth()I", dev_w},
    {ACT "getDeviceHeight()I", dev_h},
    {ACT "getRotationIndex()I", ret_zero},
    {ACT "getFilesDir()Ljava/io/File;", files_dir},
    {ACT "getCacheDir()Ljava/io/File;", cache_dir},
    {"java/io/File.getPath()Ljava/lang/String;", file_path},
    {"java/io/File.getAbsolutePath()Ljava/lang/String;", file_path},
    {ACT "getExpansionFileName(Ljava/lang/String;)Ljava/lang/String;", expansion_name},
    {"android/content/pm/PackageManager.getApplicationInfo(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;", app_info},
    {"java/lang/Runtime.getRuntime()Ljava/lang/Runtime;", runtime},
    {"java/lang/Runtime.availableProcessors()I", cpus},
    {"java/util/Locale.toString()Ljava/lang/String;", locale_string},
    {"com/rovio/fusion/DeviceIDCreator.getUniqueId()Ljava/lang/String;", device_id},
    {ACT "xgsGetFreeInternalDataDiskSpace()J", free_space},
    {ACT "shouldQueueInputEvent(FF)Z", ret_false},              // true diverts the touch to Java views (none here)
    {ACT "getTokensAreValid()Z", ret_false},
    {ACT "isGooglePlaySignedIn()Z", ret_false},
    {ACT "doGetDeviceIDForPushNotification()Ljava/lang/String;", ret_empty_string},
    {"com/rovio/skynest/Utils.networkType()Ljava/lang/String;", str_none},
    {"com/rovio/skynest/Utils.userAgentString()Ljava/lang/String;", user_agent},
    {"com/rovio/skynest/Utils.androidId()Ljava/lang/String;", device_id},
    {"com/rovio/skynest/Utils.packageName()Ljava/lang/String;", package_name},
    {"com/rovio/skynest/Utils.advertisingId()Ljava/lang/String;", ret_empty_string},
    {"com/rovio/skynest/Utils.getPPI()I", ppi},
    {"com/rovio/skynest/Utils.installerName()Ljava/lang/String;", installer},
    {"android/content/pm/PackageManager.hasSystemFeature(Ljava/lang/String;)Z", ret_false},
    {"java/util/UUID.randomUUID()Ljava/util/UUID;", uuid_new},
    {"java/util/UUID.toString()Ljava/lang/String;", uuid_string},
    {"com/rovio/fusion/Globals.getPathToFileCacheDirectory()Ljava/lang/String;", cache_path},
    {"java/util/Locale.getDefault()Ljava/util/Locale;", locale_default},
    {"java/util/Locale.getLanguage()Ljava/lang/String;", ret_lang},
    {"java/util/Locale.getCountry()Ljava/lang/String;", ret_country},
    {"java/lang/Object.toString()Ljava/lang/String;", obj_to_string},
    {"com/rovio/angrybirdsgo/AngryBirdsGoActivity.isDeviceAmazon()Z", ret_false},
    {"com/rovio/angrybirdsgo/AngryBirdsGoActivity.getAppStoreString()Ljava/lang/String;", ret_empty_string},
    {"com/rovio/angrybirdsgo/AngryBirdsGoActivity.isAdXTrackingOn()Z", ret_false},
    {"com/rovio/angrybirdsgo/AngryBirdsGoActivity.getDistributionBoolean(Ljava/lang/String;)Z", ret_false},
    {"com/exient/XGS/XGSAssert.Assert()Z", ret_true},
    {NULL, NULL},
};
