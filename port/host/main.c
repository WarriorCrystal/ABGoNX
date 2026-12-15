// ABGo host program. Stage 1: load the recompiled engine, run its static constructors and JNI_OnLoad.
// Next stages: ANativeActivity lifecycle, window/GL (SDL2), input, audio.
#include "jni.h"
#include "posix.h"
#include "android.h"
#include "platform.h"
#include "audio.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

#define A_JNI_OnLoad               0x006bc200u
#define A_ANativeActivity_onCreate 0x00482678u
#define A_INIT_ARRAY               0x009f758cu
#define N_INIT_ARRAY               137

#include <pthread.h>
#include <unistd.h>
// watchdog: if no thread makes an import call for 3 s, show where each one is
static void *watchdog(void *p) {
    (void)p;
    u64 last = 0; int last_frame = -1, told = 0;
    for (;;) {
        sleep(3);
        u64 now = rt_debug_calls();
        int frame = platform_frame_count();
        if (now == last) { fprintf(stderr, "[host] no progress for 3 s:\n"); rt_debug_dump(); }
        else if (frame == last_frame && frame > 0 && told < 2) { told++; fprintf(stderr, "[host] no frame for 3 s (frame %d):\n", frame); rt_debug_dump(); }
        last = now; last_frame = frame;
    }
    return NULL;
}

#include <signal.h>
#ifdef _WIN32
#include <windows.h>
static LONG CALLBACK on_exception(EXCEPTION_POINTERS *e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW
        && code != EXCEPTION_INT_DIVIDE_BY_ZERO) return EXCEPTION_CONTINUE_SEARCH;
    void *addr = e->ExceptionRecord->ExceptionAddress;
    HMODULE mod = NULL; char name[MAX_PATH] = "?";
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &mod);
    if (mod) GetModuleFileNameA(mod, name, sizeof name);
    fprintf(stderr, "[host] exception %08lx at %p (%s+0x%llx), data address %p, thread %lu\n", code, addr, name,
            (unsigned long long)((char *)addr - (char *)mod), (void *)e->ExceptionRecord->ExceptionInformation[1],
            GetCurrentThreadId());
    rt_crash_report();
    _exit(3);
}
#endif
static void on_crash(int sig) { fprintf(stderr, "[host] signal %d\n", sig); rt_crash_report(); _exit(3); }

#ifdef __SWITCH__
// Writable data lives in sdmc:/switch/abgo (fs/ = the game's files and saves, settings.ini, run.log, env.txt).
// The read-only data (gen/ = the engine image, assets/ = the APK's assets, fs/ = seeded downloaded content) comes
// from the RomFS when the title has one (an NSP, or an NRO built with build_switch.sh romfs), else from that
// same SD folder (a bare NRO: copy gen/, assets/ and fs/ there).
// The guest address space is a 1.5 GB block of the C heap (rt.c); libnx gives the heap all application memory.
#include <switch.h>
#include <sys/stat.h>
#include "compat.h"
static const char *g_assets_dir = "assets";
#define ASSETS_DIR g_assets_dir
static int game_main(int argc, char **argv);
typedef struct { int argc; char **argv; int ret; } MainArgs;
static void *main_thread(void *p) { MainArgs *a = p; host_thread_core(1); a->ret = game_main(a->argc, a->argv); return NULL; }
int main(int argc, char **argv) {
    mkdir("sdmc:/switch", 0777); mkdir("sdmc:/switch/abgo", 0777); mkdir("sdmc:/switch/abgo/fs", 0777);
    chdir("sdmc:/switch/abgo");
    freopen("sdmc:/switch/abgo/run.log", "w", stderr);
    freopen("sdmc:/switch/abgo/run.log", "a", stdout);
    setvbuf(stderr, NULL, _IOLBF, 0);
    fprintf(stderr, "[host] Angry Birds Go! (Switch homebrew)\n");
    FILE *env = fopen("env.txt", "r");            // debug switches, NAME=value per line (as environment variables on PC)
    if (env) {
        char line[512];
        while (fgets(line, sizeof line, env)) {
            line[strcspn(line, "\r\n")] = 0;
            char *eq = strchr(line, '=');
            if (line[0] == '#' || !eq) continue;
            *eq = 0; setenv(line, eq + 1, 1);
            fprintf(stderr, "[host] env %s=%s\n", line, eq + 1);
        }
        fclose(env);
    }
    static char *args[3]; static char genarg[] = "gen";
    struct stat st;
    if (R_SUCCEEDED(romfsInit()) && stat("romfs:/gen/image.bin", &st) == 0) {
        fprintf(stderr, "[host] data from the RomFS\n");
        g_assets_dir = "romfs:/assets";
        posix_set_lower("romfs:/fs");
        args[0] = argc > 0 ? argv[0] : genarg; args[1] = "romfs:/gen"; args[2] = NULL;
        argc = 2; argv = args;
    }
    MainArgs a = {argc, argv, 0};                 // recompiled frames are big: run on an 8 MB stack
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 8u << 20);
    pthread_t t;
    if (pthread_create(&t, &at, main_thread, &a)) { fprintf(stderr, "[host] no main thread\n"); return 1; }
    pthread_join(t, NULL);
    return a.ret;
}
static int game_main(int argc, char **argv) {
#else
#define ASSETS_DIR "assets"           /* next to the exe (dist/pc) */
int main(int argc, char **argv) {
#endif
#ifdef _WIN32
    AddVectoredExceptionHandler(1, on_exception);
#endif
    signal(SIGSEGV, on_crash);
    signal(SIGILL, on_crash);
    signal(SIGFPE, on_crash);
    const char *gen = argc > 1 ? argv[1] : "gen";
    char img[512], imp[512];
    snprintf(img, sizeof img, "%s/image.bin", gen);
    snprintf(imp, sizeof imp, "%s/imports.txt", gen);
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!rt_init(img, imp)) return 1;
    { void mods_debug_init(void); mods_debug_init(); }
    posix_init();
    cstdio_init();
    posix_set_root("fs");

    pthread_t wd; pthread_create(&wd, NULL, watchdog, NULL);
    Ctx *c = rt_new_ctx(8u << 20);
    rt_set_current(c);
    profile_start();
    rt_gil_acquire();

    for (int i = 0; i < N_INIT_ARRAY; i++) {
        u32 f = MRD4(A_INIT_ARRAY + 4 * i);
        if (f == 0 || f == 0xffffffffu) continue;
        rt_guest_call(c, f, 0, NULL);
    }
    printf("[host] %d static constructors done\n", N_INIT_ARRAY);

    u32 vm = jni_init();
    u32 ver = rt_guest_call(c, A_JNI_OnLoad, 2, (u32[]){vm, 0});
    printf("[host] JNI_OnLoad returned %08x\n", ver);

    // Stage 2: the activity lifecycle, as Android's main thread would drive it
    if (!platform_init(1280, 720)) return 1;
    gles_init();
    android_init();
    audio_init();
    AndroidPaths paths = {
        .assets_dir = ASSETS_DIR,
        .internal_path = "/data/data/com.rovio.angrybirdsgo/files",
        .external_path = "/sdcard/Android/data/com.rovio.angrybirdsgo/files",
        .obb_path = "/sdcard/Android/obb/com.rovio.angrybirdsgo",
    };
    android_create(c, A_ANativeActivity_onCreate, &paths);
    printf("[host] onCreate done\n");
    android_on_start(c);
    android_on_resume(c);
    android_on_input_queue_created(c);
    android_on_window_created(c);
    android_on_focus(c, 1);
    printf("[host] window and focus delivered\n");
    while (!android_finish_requested()) {
        if (!platform_pump()) break;
        rt_gil_wait(5000000);              // let the game thread run; wake every 5 ms for events
    }
    printf("[host] quitting\n");
    fflush(NULL);
    _exit(0);
    return 0;
}
