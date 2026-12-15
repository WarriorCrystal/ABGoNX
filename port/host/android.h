// Android NDK emulation (android.c): activity lifecycle, looper, input queue, assets.
#pragma once
#include "rt_host.h"

// ANativeActivityCallbacks slots
enum { AC_START, AC_RESUME, AC_SAVE_STATE, AC_PAUSE, AC_STOP, AC_DESTROY, AC_FOCUS, AC_WINDOW_CREATED,
       AC_WINDOW_RESIZED, AC_WINDOW_REDRAW, AC_WINDOW_DESTROYED, AC_INPUT_CREATED, AC_INPUT_DESTROYED,
       AC_CONTENT_RECT, AC_CONFIG_CHANGED, AC_LOW_MEMORY, AC_COUNT };

typedef struct {
    const char *assets_dir;      // host folder with the APK's assets/
    const char *internal_path;   // guest path, e.g. /data/data/<pkg>/files
    const char *external_path;
    const char *obb_path;
} AndroidPaths;

// Input event as the host layer produces it (from SDL)
typedef struct {
    int type;                    // 1 key, 2 motion
    int action;                  // AKEY_EVENT_ACTION_* / AMOTION_EVENT_ACTION_* (pointer index in bits 8-15)
    int keycode;
    int count;                   // pointers
    int id[10];
    float x[10], y[10];
    u64 time_ns, down_ns;
} AndroidEvent;

void android_init(void);
void android_create(Ctx *c, u32 on_create, const AndroidPaths *p);
void android_on_start(Ctx *c);
void android_on_resume(Ctx *c);
void android_on_pause(Ctx *c);
void android_on_stop(Ctx *c);
void android_on_destroy(Ctx *c);
void android_on_focus(Ctx *c, int focused);
void android_on_window_created(Ctx *c);
void android_on_window_destroyed(Ctx *c);
void android_on_input_queue_created(Ctx *c);
void android_push_event(const AndroidEvent *e);
void android_wake(void);
int android_finish_requested(void);
u32 android_activity(void);
u32 android_window(void);

#include <stddef.h>
int android_asset_path(const char *name, char *out, size_t n);   // host path of an APK asset, 0 if none
void android_dump_events(void);   // debugging: the last input events the guest took
