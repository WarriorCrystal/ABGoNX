// SDL2 platform layer: window, events -> Android input events, frame stats.
#include "platform.h"
#include "compat.h"
#include "android.h"
#include <SDL.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

static SDL_Window *g_win;
SDL_Window *platform_window(void) { return g_win; }

// ---------------------------------------------------------------- settings (settings.ini next to run.ps1)
// fullscreen=0|1 (borderless, desktop resolution), fps=30|60|90|120|144|165|180|240|0 (0 = unlimited).
// F11 or Alt+Enter toggles fullscreen, Ctrl+F cycles the frame-rate cap; both are saved.
static const int k_fps[] = {30, 60, 90, 120, 144, 165, 180, 240, 0};
static int g_fullscreen, g_fps_cap = 60;
static int g_tilt_invert;
static int g_show_fps;                              // settings.ini show_fps=1; R3 / F3 toggles
// performance=0|1|2: the engine's own options for slower devices (mods/devcfg.c). 0 = as on a fast phone;
// 1 = no "wobbly bits" (the springy loose parts) on the other racers' karts; 2 = also physics at 60 Hz, not 120.
#ifdef __SWITCH__
static int g_perf = 1;
#else
static int g_perf = 0;
#endif
int platform_performance(void) { return g_perf; }
int platform_tilt_invert(void) { return g_tilt_invert; }
int platform_accel(float a[3]) {
#ifdef __SWITCH__
    return switch_motion_accel(a);
#else
    (void)a; return 0;
#endif
}
static void settings_load(void) {
#ifdef __SWITCH__
    g_fps_cap = 60;                                 // the console runs at the display's 60 Hz, always
#endif
    FILE *f = fopen("settings.ini", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        int v;
        if (sscanf(line, "fullscreen=%d", &v) == 1) g_fullscreen = v != 0;
        else if (sscanf(line, "fps=%d", &v) == 1 && v >= 0) g_fps_cap = v;
        else if (sscanf(line, "tilt_invert=%d", &v) == 1) g_tilt_invert = v != 0;
        else if (sscanf(line, "show_fps=%d", &v) == 1) g_show_fps = v != 0;
        else if (sscanf(line, "performance=%d", &v) == 1 && v >= 0 && v <= 2) g_perf = v;
    }
    fclose(f);
#ifdef __SWITCH__
    g_fps_cap = 60;
#endif
}
static void settings_save(void) {
    FILE *f = fopen("settings.ini", "w");
    if (!f) return;
    fprintf(f, "# Angry Birds Go! port settings. F11 / Alt+Enter: fullscreen, Ctrl+F: frame-rate cap.\n");
    fprintf(f, "fullscreen=%d\nfps=%d\ntilt_invert=%d\nshow_fps=%d\n", g_fullscreen, g_fps_cap, g_tilt_invert, g_show_fps);
    fprintf(f, "# performance: 0 = full detail, 1 = no wobbly parts on the other racers' karts, 2 = also physics at 60 Hz\n");
    fprintf(f, "performance=%d\n", g_perf);
    fclose(f);
}
static void update_title(void);
static int g_title_dirty;
static void set_fullscreen(int on) {
    g_fullscreen = on;
    SDL_SetWindowFullscreen(g_win, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    settings_save();
}
static void cycle_fps(void) {
#ifdef __SWITCH__
    return;                                         // locked at 60
#endif
    int n = (int)(sizeof k_fps / sizeof k_fps[0]), i = 0;
    while (i < n && k_fps[i] != g_fps_cap) i++;
    g_fps_cap = k_fps[(i + 1) % n];
    fprintf(stderr, "[sdl] frame-rate cap: %d\n", g_fps_cap);
    g_title_dirty = 1;
    settings_save();
}
int platform_fps_cap(void) { return g_fps_cap; }

#ifdef __SWITCH__
// SDL resizes the console's window when the console is docked (1920x1080) or undocked (1280x720), from inside
// SDL_PumpEvents. Changing the window's size while the render thread draws is a system fatal error (libnx
// 0xF59; the user saw Atmosphere's fatal screen on undocking). The game keeps the size it started with,
// 1280x720 (docked, the console scales it up), so the link sends SDL's calls here (--wrap, build_switch.sh)
// and all are refused: even the same size, since SDL passes it on and the window's buffers are set up again
// (undocking a game started docked asks for 1280x720). ABGO_ALLOW_RESIZE=1 lets them through, for testing.
void __real_SDL_SetWindowSize(SDL_Window *w, int width, int height);
void __wrap_SDL_SetWindowSize(SDL_Window *w, int width, int height) {
    if (!getenv("ABGO_ALLOW_RESIZE")) {
        fprintf(stderr, "[sdl] window resize to %dx%d refused (console docked or undocked): the game stays at 1280x720\n", width, height);
        return;
    }
    __real_SDL_SetWindowSize(w, width, height);
}
#endif

// Frame limiter (the engine's own 30 fps limiter is turned off, see mods/perf.c). Called after the swap,
// without the GIL: sleeps until the next frame is due.
#ifdef _WIN32
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#endif
#endif
static u64 now_ns(void);
void platform_limit_frame(void) {
    static u64 due;
    int cap = g_fps_cap;
#ifdef __SWITCH__
    return;                                       // locked at 60: vsync paces the frames (gles.c)
#endif
    u64 t = now_ns();
    if (cap <= 0) { due = 0; return; }
    u64 period = 1000000000ull / (u64)cap;
    if (!due || t > due + period) due = t;        // first frame, or fell behind: don't try to catch up
    due += period;
    if (t >= due) return;
#ifdef _WIN32
    static HANDLE timer;
    if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(NULL, TRUE, NULL);
    u64 left = due - t;
    if (timer && left > 1500000) {                // sleep to ~1 ms before, then spin
        LARGE_INTEGER li; li.QuadPart = -(LONGLONG)((left - 1000000) / 100);
        if (SetWaitableTimer(timer, &li, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
    }
    while (now_ns() < due) YieldProcessor();
#else
    u64 left = due - t;
    struct timespec ts = { (time_t)(left / 1000000000ull), (long)(left % 1000000000ull) };
    nanosleep(&ts, NULL);
#endif
}

int platform_init(int width, int height) {
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");        // touch screens: finger events only (handled below)
    SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");          // use libEGL/libGLESv2 (ANGLE) on desktop
    SDL_SetHint(SDL_HINT_VIDEO_EXTERNAL_CONTEXT, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "[sdl] init failed: %s\n", SDL_GetError());
        return 0;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    settings_load();
    g_win = SDL_CreateWindow("Angry Birds Go! (port)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height,
                             SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                             (g_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!g_win) { fprintf(stderr, "[sdl] window failed: %s\n", SDL_GetError()); return 0; }
    fprintf(stderr, "[sdl] %s, frame-rate cap %d\n", g_fullscreen ? "fullscreen" : "windowed", g_fps_cap);
#ifdef __SWITCH__
    // devkitPro's SDL maps the Switch buttons by position, Xbox style (SDL "A" = the bottom button, labelled B).
    // On PC, SDL maps a Nintendo controller by its labels; do the same here so A confirms on both.
    int mapped = SDL_GameControllerAddMapping("000038f853776974636820436f6e7400,Switch Controller,a:b0,b:b1,x:b2,y:b3,"
        "back:b11,start:b10,dpdown:b15,dpleft:b12,dpright:b14,dpup:b13,leftshoulder:b6,rightshoulder:b7,"
        "lefttrigger:b8,righttrigger:b9,leftstick:b4,rightstick:b5,leftx:a0,lefty:a1,rightx:a2,righty:a3,");
    fprintf(stderr, "[input] Switch button labels: %s\n", mapped >= 0 ? "A confirms, B goes back" : SDL_GetError());
    switch_motion_init();
#endif
    return 1;
}

static u64 now_ns(void) { return host_mono_ns(); }   // the guest's clock_gettime(CLOCK_MONOTONIC) (event times)
static int g_down;
static u64 g_down_ns;
static void touch(int action, int x, int y) {
    int ww, wh, dw, dh;
    SDL_GetWindowSize(g_win, &ww, &wh);
    SDL_GL_GetDrawableSize(g_win, &dw, &dh);
    AndroidEvent e = {0};
    e.type = 2; e.action = action; e.count = 1; e.id[0] = 0;
    // window -> drawable pixels -> the game's own resolution (the image may be scaled with bars, see gles.c)
    float px = (float)x * (float)dw / (float)(ww ? ww : 1), py = (float)y * (float)dh / (float)(wh ? wh : 1);
    int rx, ry, rw, rh, gw, gh;
    gles_present_rect(dw, dh, &rx, &ry, &rw, &rh);
    gles_game_size(&gw, &gh);
    if (gw && rw && rh) { px = (px - (float)rx) * (float)gw / (float)rw; py = (py - (float)ry) * (float)gh / (float)rh; }
    e.x[0] = px;
    e.y[0] = py;
    static int trace = -1; if (trace < 0) trace = getenv("ABGO_TRACE_INPUT") != NULL;
    if (trace) fprintf(stderr, "[input] touch %d at %d,%d -> %.0f,%.0f (window %dx%d, drawable %dx%d, game %dx%d)\n",
                       action, x, y, px, py, ww, wh, dw, dh, gw, gh);
    e.time_ns = now_ns();
    if (action == 0) g_down_ns = e.time_ns;
    e.down_ns = g_down_ns;
    android_push_event(&e);
}
static void key(int action, int keycode) {
    AndroidEvent e = {0};
    e.type = 1; e.action = action; e.keycode = keycode; e.time_ns = now_ns();
    android_push_event(&e);
}

// ABGO_TAPS="1600:640,480;2400:100,650": at those frame numbers, tap at (x,y) in window pixels.
// "frame:x,y>x2,y2" drags instead: down at (x,y), moved to (x2,y2) over the hold, released there.
// ABGO_TAP_HOLD: frames between down and up (default 6; drags at least 30). For automated tests with ABGO_SCREENSHOT.
static volatile int g_frames;
int platform_frame_count(void) { return g_frames; }
static void scripted_taps(void) {
    static const char *spec; static int next_frame = -1, x0, y0, x1, y1, down_at = -1, up_at = -1;
    static int hold = -1;
    if (!spec) { spec = getenv("ABGO_TAPS"); if (!spec) spec = ""; }
    if (hold < 0) { const char *h = getenv("ABGO_TAP_HOLD"); hold = h ? atoi(h) : 6; }
    if (up_at >= 0) {
        if (g_frames >= up_at) { touch(1, x1, y1); up_at = -1; }
        else if (x1 != x0 || y1 != y0) {
            float f = (float)(g_frames - down_at) / (float)(up_at - down_at);
            touch(2, x0 + (int)((x1 - x0) * f), y0 + (int)((y1 - y0) * f));
        }
        return;
    }
    if (next_frame < 0 && *spec) {
        if (sscanf(spec, "%d:%d,%d", &next_frame, &x0, &y0) != 3) { spec = ""; next_frame = -1; return; }
        x1 = x0; y1 = y0;
        const char *end = spec + strcspn(spec, ";"), *gt = strchr(spec, '>');
        if (gt && gt < end) sscanf(gt + 1, "%d,%d", &x1, &y1);
        spec = *end ? end + 1 : end;
    }
    if (next_frame >= 0 && g_frames >= next_frame) {
        fprintf(stderr, "[input] scripted %s at %d,%d (frame %d)\n", x1 != x0 || y1 != y0 ? "drag" : "tap", x0, y0, g_frames);
        touch(0, x0, y0); down_at = g_frames;
        up_at = g_frames + (x1 != x0 || y1 != y0 ? (hold > 30 ? hold : 30) : hold); next_frame = -1;
    }
}

static volatile int g_shot_req;
void platform_request_screenshot(void) { g_shot_req = 1; }
int platform_take_screenshot_request(void) { if (!g_shot_req) return 0; g_shot_req = 0; return 1; }

// ---------------------------------------------------------------- keyboard steering and game controllers
// Races: A/D (or the left stick / d-pad) steer; CPlayer::ProcessInput (mods/input.c) asks platform_steer()
// after the game's own touch steering and overrides it while one of them is held.
// Menus: the stick moves the mouse pointer, A taps where it points (hold A to drag), B/Start = back.
// In a race the left stick steers, so the right stick moves the pointer (abilities, pause button).
static SDL_GameController *g_pads[8];               // every connected controller drives the game
static int g_key_left, g_key_right;                 // A / D held
static float g_lx, g_ly, g_rx, g_ry;                // sticks, -1..1 after the dead zone
static int g_dl, g_dr, g_du, g_dd;                  // d-pad
static int g_pad_touch;                             // A holds a touch
static volatile u64 g_race_ns;                      // last CPlayer::ProcessInput
static volatile u64 g_sling_ns;                     // last CPlayer::UpdateSlingshotLaunch
static volatile int g_ability_req;                  // RT / E pressed, taken by the race HUD
static volatile u64 g_hud_ns;                       // last CXGSFE_HUDPlayerElements::ProcessInput
void platform_note_race(void) { g_race_ns = now_ns(); }
void platform_note_hud(void) { g_hud_ns = now_ns(); }
void platform_note_slingshot(void) { g_sling_ns = now_ns(); }
int platform_take_ability(void) { if (!g_ability_req) return 0; g_ability_req = 0; return 1; }
static int in_slingshot(void) { u64 t = g_sling_ns; return t && now_ns() - t < 250000000ull; }

// Slingshot: A puts a finger on the kart; the finger then follows the left stick: down = how far back
// (power), left/right = aim. Letting go of A throws. The finger moves smoothly towards where the stick points.
// (Keyboard players use the mouse, as on a touch screen.)
static int g_pull;                                  // 0 idle, 1 pad
static u64 g_pull_last;
static float g_fx, g_fy;                            // finger position
static void pull_target(float *tx, float *ty) {
    int ww, wh; SDL_GetWindowSize(g_win, &ww, &wh);
    float aim = g_lx, back = g_ly > 0 ? g_ly : 0;
    *tx = ww * (0.5f + 0.25f * aim);
    *ty = wh * (0.62f + 0.32f * back);
}
static void pull_begin(int mode) {
    if (g_pull || g_down) return;
    int ww, wh; SDL_GetWindowSize(g_win, &ww, &wh);
    g_pull = mode; g_pull_last = now_ns(); g_down = 1;
    g_fx = ww * 0.5f; g_fy = wh * 0.62f;
    touch(0, (int)g_fx, (int)g_fy);
}
static void pull_update(void) {
    if (!g_pull) return;
    u64 t = now_ns(); float dt = (float)(t - g_pull_last) / 1e9f; g_pull_last = t;
    float tx, ty; pull_target(&tx, &ty);
    float k = dt / 0.06f; if (k > 1) k = 1;           // ~60 ms smoothing
    g_fx += (tx - g_fx) * k; g_fy += (ty - g_fy) * k;
    touch(2, (int)g_fx, (int)g_fy);
}
static void pull_end(void) {
    if (!g_pull) return;
    g_pull = 0; g_down = 0;
    touch(1, (int)g_fx, (int)g_fy);
}
static volatile u64 g_ingame_ns;                    // last CXGSFE_InGameScreen::Process (race HUD, also while paused)
static volatile int g_pause_req;
void platform_note_ingame(void) { g_ingame_ns = now_ns(); }
int platform_take_pause(void) { if (!g_pause_req) return 0; g_pause_req = 0; return 1; }
static int in_game_screen(void) { u64 t = g_ingame_ns; return t && now_ns() - t < 250000000ull; }
// In a race: the player's race input and the race HUD both ran lately. The player's input keeps running under
// the screens shown over a race (power-up unlocks before it, the results after it), the HUD does not; those
// screens get the menu controls and the pointer.
static int in_race(void) {
    u64 t = g_race_ns, h = g_hud_ns, n = now_ns();
    return t && h && n - t < 250000000ull && n - h < 250000000ull;
}
int platform_steer(float *out) {
    float s = 0; int on = 0;
    if (g_key_left != g_key_right) { s = g_key_left ? -1.f : 1.f; on = 1; }
    else if (g_dl != g_dr) { s = g_dl ? -1.f : 1.f; on = 1; }
    else if (g_lx != 0) { s = g_lx; on = 1; }
    if (on) *out = s;
    return on;
}
static float axis(Sint16 v) {                       // dead zone, then rescale to 0..1
    float f = v / 32767.0f, a = f < 0 ? -f : f;
    if (a < 0.2f) return 0;
    if (a > 1) a = 1;
    a = (a - 0.2f) / 0.8f;
    return f < 0 ? -a : a;
}
// The pointer the controller moves. On a desktop it is the mouse cursor (moving it makes SDL_MOUSEMOTION,
// which drags while A holds a touch); without one (Switch) the port keeps it and draws it (gles.c).
#ifdef __SWITCH__
static float g_ptr_x = 640, g_ptr_y = 360;
static u64 g_ptr_ns;                                // last time the controller moved it or tapped with it
static void get_pointer(int *x, int *y) { *x = (int)g_ptr_x; *y = (int)g_ptr_y; }
static void set_pointer(int x, int y) {
    g_ptr_x = (float)x; g_ptr_y = (float)y; g_ptr_ns = now_ns();
    if (g_down && g_pad_touch) touch(2, x, y);
}
// Shown for 4 s after the controller moved it or tapped with it, races included: there the right stick moves it
// and RB taps (the power-up picks at the start of a race, the HUD buttons); steering doesn't move it.
int platform_cursor(int *x, int *y) {
    if (ENV_ON("ABGO_TRACE_STATE")) {
        static u64 last; u64 t = now_ns();
        if (t - last > 500000000ull) {
            last = t;
            fprintf(stderr, "[state] race input %lld ms ago, race HUD %lld ms ago\n",
                    g_race_ns ? (long long)((t - g_race_ns) / 1000000) : -1, g_hud_ns ? (long long)((t - g_hud_ns) / 1000000) : -1);
        }
    }
    if (!g_ptr_ns || now_ns() - g_ptr_ns > 4000000000ull) return 0;
    int ww, wh, dw, dh; SDL_GetWindowSize(g_win, &ww, &wh); SDL_GL_GetDrawableSize(g_win, &dw, &dh);
    *x = (int)(g_ptr_x * dw / (ww ? ww : 1)); *y = (int)(g_ptr_y * dh / (wh ? wh : 1));
    return 1;
}
#else
static void get_pointer(int *x, int *y) { SDL_GetMouseState(x, y); }
static void set_pointer(int x, int y) { SDL_WarpMouseInWindow(g_win, x, y); }
int platform_cursor(int *x, int *y) { (void)x; (void)y; return 0; }
#endif
static void move_pointer(void) {
    static u64 last; static float px = -1, py = -1;
    u64 t = now_ns(); float dt = last ? (float)(t - last) / 1e9f : 0; last = t;
    if (dt > 0.05f) dt = 0.05f;
    float vx, vy;
    if (in_race()) { vx = g_rx; vy = g_ry; }
    else {
        vx = g_lx + (float)(g_dr - g_dl); vy = g_ly + (float)(g_dd - g_du);           // right stick scrolls (below)
        if (vx > 1) vx = 1; if (vx < -1) vx = -1; if (vy > 1) vy = 1; if (vy < -1) vy = -1;
    }
    if (vx == 0 && vy == 0) { px = -1; return; }
    int mx, my, ww, wh;
    get_pointer(&mx, &my);
    SDL_GetWindowSize(g_win, &ww, &wh);
    if (px < 0 || (int)px != mx || (int)py != my) { px = (float)mx; py = (float)my; }   // the mouse moved it
    float speed = 1.1f * (float)(ww > wh ? ww : wh);                                      // pixels per second
    px += vx * (vx < 0 ? -vx : vx) * speed * dt;                                          // squared: fine control near center
    py += vy * (vy < 0 ? -vy : vy) * speed * dt;
    if (px < 0) px = 0; if (py < 0) py = 0; if (px > ww - 1) px = (float)(ww - 1); if (py > wh - 1) py = (float)(wh - 1);
    set_pointer((int)px, (int)py);
}
// Menus: the right stick swipes, as a finger would, starting where the pointer is (lists, the kart showroom,
// the event map); the touch ends when the stick returns to the centre.
static int g_swipe; static float g_sx, g_sy;
static void swipe_update(void) {
    static u64 last;
    u64 t = now_ns(); float dt = last ? (float)(t - last) / 1e9f : 0; last = t;
    if (dt > 0.05f) dt = 0.05f;
    int active = !in_race() && (g_rx != 0 || g_ry != 0);
    if (!g_swipe) {
        if (!active || g_down) return;
        int x, y; get_pointer(&x, &y);
        g_swipe = 1; g_sx = (float)x; g_sy = (float)y; g_down = 1;
        touch(0, x, y);
        return;
    }
    if (!active) { g_swipe = 0; g_down = 0; touch(1, (int)g_sx, (int)g_sy); return; }
    int ww, wh; SDL_GetWindowSize(g_win, &ww, &wh);
    float speed = 0.9f * (float)(ww > wh ? ww : wh);
    g_sx -= g_rx * speed * dt;                       // content follows the stick: the finger moves the other way
    g_sy -= g_ry * speed * dt;
    if (g_sx < 0) g_sx = 0; if (g_sy < 0) g_sy = 0; if (g_sx > ww - 1) g_sx = (float)(ww - 1); if (g_sy > wh - 1) g_sy = (float)(wh - 1);
    touch(2, (int)g_sx, (int)g_sy);
}
static void pointer_tap(int down) {                 // touch where the pointer is (A in menus, RB in races)
    int x, y; get_pointer(&x, &y);
#ifdef __SWITCH__
    g_ptr_ns = now_ns();
#endif
    if (down && !g_down) { g_down = 1; g_pad_touch = 1; touch(0, x, y); }
    else if (!down && g_pad_touch) { g_pad_touch = 0; if (g_down) { g_down = 0; touch(1, x, y); } }
}
static void toggle_fps_counter(void) { g_show_fps = !g_show_fps; settings_save(); fprintf(stderr, "[sdl] fps counter %s\n", g_show_fps ? "on" : "off"); }
static void pad_button(int button, int down) {
    switch (button) {
    case SDL_CONTROLLER_BUTTON_A:
        if (down && in_race() && in_slingshot()) pull_begin(1);
        else if (!down && g_pull) pull_end();
        else pointer_tap(down);
        break;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: pointer_tap(down); break;
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: if (down) toggle_fps_counter(); break;                   // R3: fps counter
    case SDL_CONTROLLER_BUTTON_START:                                                     // ≡: pause / resume in races
        if (in_game_screen()) { if (down) g_pause_req = 1; break; }
        /* fall through: elsewhere it is back */
    case SDL_CONTROLLER_BUTTON_B: case SDL_CONTROLLER_BUTTON_BACK:     // B, Select / -: back
        key(down ? 0 : 1, 4); break;                                                      // AKEYCODE_BACK
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: g_dl = down; break;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: g_dr = down; break;
    case SDL_CONTROLLER_BUTTON_DPAD_UP: g_du = down; break;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: g_dd = down; break;
    }
}
static void pad_trigger(int right, Sint16 v) {      // RT: ability (on the press)
    static int held[2];
    int on = v > 16000;
    if (on && !held[right] && right && in_race()) g_ability_req = 1;
    held[right] = on;
}

static volatile u64 g_last_frame_ns;
static void stall_watch(void) {                     // ABGO_TRACE_SLOW: show what the guest threads do during a stall
    static int on = -1, dumped, dump_at = -2;
    if (dump_at == -2) { const char *d = getenv("ABGO_DUMP_AT"); dump_at = d ? atoi(d) : -1; }   // ABGO_DUMP_AT=frame
    if (dump_at > 0 && g_frames >= dump_at) { dump_at = -1; fprintf(stderr, "[debug] thread dump at frame %d:\n", g_frames); rt_debug_dump(); android_dump_events(); }
    if (on < 0) on = getenv("ABGO_TRACE_SLOW") != NULL;
    u64 t = g_last_frame_ns;
    if (!on || !t || g_frames < 300) return;
    if (now_ns() - t > 150000000ull) { if (!dumped) { dumped = 1; fprintf(stderr, "[perf] stall at frame %d:\n", g_frames); rt_debug_dump(); } }
    else dumped = 0;
}
static void update_title(void);
int platform_pump(void) {                           // main thread
    static int resize_at = -2, rw, rh;              // ABGO_TEST_RESIZE="frame,w,h" (testing)
    if (resize_at == -2) { const char *e = getenv("ABGO_TEST_RESIZE"); resize_at = -1; if (e) sscanf(e, "%d,%d,%d", &resize_at, &rw, &rh); }
    if (resize_at >= 0 && g_frames >= resize_at) { resize_at = -1; SDL_SetWindowSize(g_win, rw, rh); }
    stall_watch();
    update_title();
    scripted_taps();
    move_pointer();
    swipe_update();
    pull_update();
    SDL_Event ev;
    static int slow = -1; if (slow < 0) slow = getenv("ABGO_TRACE_SLOW") != NULL;
    u64 tp = now_ns();
    // Pump without the engine lock: the system can take 100 ms and more here (device rescans on Windows),
    // and the game can't draw while this thread holds the lock. Then take the queued events.
    rt_gil_release();
    SDL_PumpEvents();
    rt_gil_acquire();
    if (slow && now_ns() - tp > 30000000ull) fprintf(stderr, "[perf] SDL_PumpEvents took %.0f ms\n", (double)(now_ns() - tp) / 1e6);
    int got = SDL_PeepEvents(&ev, 1, SDL_GETEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) > 0;
    if (got) do {
        switch (ev.type) {
        case SDL_QUIT: return 0;
        case SDL_MOUSEBUTTONDOWN: if (ev.button.which != SDL_TOUCH_MOUSEID && ev.button.button == SDL_BUTTON_LEFT) { g_down = 1; touch(0, ev.button.x, ev.button.y); } break;
        case SDL_FINGERDOWN: case SDL_FINGERMOTION: case SDL_FINGERUP: {    // touch screen: the first finger is the touch
            static SDL_FingerID finger; static int held;
            int ww, wh; SDL_GetWindowSize(g_win, &ww, &wh);
            int x = (int)(ev.tfinger.x * ww), y = (int)(ev.tfinger.y * wh);
#ifdef __SWITCH__
            g_ptr_ns = 0;                                                    // touching hides the controller pointer
#endif
            if (ev.type == SDL_FINGERDOWN) { if (held || g_down) break; held = 1; finger = ev.tfinger.fingerId; g_down = 1; touch(0, x, y); }
            else if (!held || ev.tfinger.fingerId != finger) break;
            else if (ev.type == SDL_FINGERMOTION) touch(2, x, y);
            else { held = 0; g_down = 0; touch(1, x, y); }
            break;
        }
        case SDL_CONTROLLERDEVICEADDED:
            for (int i = 0; i < 8; i++) if (!g_pads[i]) {
                g_pads[i] = SDL_GameControllerOpen(ev.cdevice.which);
                if (g_pads[i]) {
                    fprintf(stderr, "[input] controller %d: %s\n", i + 1, SDL_GameControllerName(g_pads[i]));
                    if (getenv("ABGO_TRACE_INPUT")) { char *m = SDL_GameControllerMapping(g_pads[i]); fprintf(stderr, "[input]   mapping %s\n", m ? m : "?"); SDL_free(m); }
                }
                break;
            }
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            for (int i = 0; i < 8; i++)
                if (g_pads[i] && ev.cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[i]))) {
                    fprintf(stderr, "[input] controller %d removed\n", i + 1);
                    SDL_GameControllerClose(g_pads[i]); g_pads[i] = NULL;
                    g_lx = g_ly = g_rx = g_ry = 0; g_dl = g_dr = g_du = g_dd = 0;
                    if (g_pad_touch) pointer_tap(0);
                    if (g_pull) pull_end();
                }
            break;
        case SDL_CONTROLLERBUTTONDOWN: case SDL_CONTROLLERBUTTONUP:
            pad_button(ev.cbutton.button, ev.type == SDL_CONTROLLERBUTTONDOWN); break;
        case SDL_CONTROLLERAXISMOTION:
            switch (ev.caxis.axis) {
            case SDL_CONTROLLER_AXIS_LEFTX: g_lx = axis(ev.caxis.value); break;
            case SDL_CONTROLLER_AXIS_LEFTY: g_ly = axis(ev.caxis.value); break;
            case SDL_CONTROLLER_AXIS_RIGHTX: g_rx = axis(ev.caxis.value); break;
            case SDL_CONTROLLER_AXIS_RIGHTY: g_ry = axis(ev.caxis.value); break;
            case SDL_CONTROLLER_AXIS_TRIGGERLEFT: pad_trigger(0, ev.caxis.value); break;
            case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: pad_trigger(1, ev.caxis.value); break;
            }
            break;
        case SDL_MOUSEBUTTONUP: if (ev.button.which != SDL_TOUCH_MOUSEID && ev.button.button == SDL_BUTTON_LEFT && g_down && !g_pad_touch && !g_pull && !g_swipe) { g_down = 0; touch(1, ev.button.x, ev.button.y); } break;
        case SDL_MOUSEMOTION: if (ev.motion.which != SDL_TOUCH_MOUSEID && g_down && !g_swipe && !g_pull) touch(2, ev.motion.x, ev.motion.y); break;
        case SDL_KEYDOWN: case SDL_KEYUP: {
            int down = ev.type == SDL_KEYDOWN, code = 0;
            if (ev.key.repeat) break;
            if (down && (ev.key.keysym.sym == SDLK_F11 || (ev.key.keysym.sym == SDLK_RETURN && (ev.key.keysym.mod & KMOD_ALT)))) {
                set_fullscreen(!g_fullscreen); break;
            }
            if (down && ev.key.keysym.sym == SDLK_f && (ev.key.keysym.mod & KMOD_CTRL)) { cycle_fps(); break; }
            switch (ev.key.keysym.sym) {
            case SDLK_a: g_key_left = down; break;                         // steering (races)
            case SDLK_d: g_key_right = down; break;
            case SDLK_e: if (down && in_race()) g_ability_req = 1; break;               // ability (races)
            case SDLK_ESCAPE: case SDLK_BACKSPACE: code = 4; break;      // AKEYCODE_BACK
            case SDLK_LEFT: code = 21; break; case SDLK_RIGHT: code = 22; break;
            case SDLK_UP: code = 19; break; case SDLK_DOWN: code = 20; break;
            case SDLK_RETURN: code = 66; break; case SDLK_SPACE: code = 62; break;
            case SDLK_m: code = 82; break;                                 // AKEYCODE_MENU
            case SDLK_F12: if (down) platform_request_screenshot(); break;  // save build/shot_<frame>.bmp
            case SDLK_F3: if (down) toggle_fps_counter(); break;            // fps counter
            }
            if (code) key(down ? 0 : 1, code);
            break;
        }
        }
    } while (SDL_PeepEvents(&ev, 1, SDL_GETEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) > 0);
    return 1;
}

// Called by the render thread after each swap. Window calls stay on the main thread: on Windows,
// changing a window from another thread waits for the window's own thread, which may be waiting
// for the guest lock that the render thread holds.
static volatile int g_fps = -1;
int platform_show_fps(void) {
    static int env = -1; if (env < 0) env = getenv("ABGO_SHOW_FPS") != NULL;
    return g_show_fps || env ? (g_fps < 0 ? 0 : g_fps) : -1;
}
void platform_frame(void) {
    static u64 last; static int frames;
    u64 t = now_ns();
    frames++; g_frames++;
    g_last_frame_ns = t;
    profile_frame();
    static u64 prev;
    static int slow = -1; if (slow < 0) slow = getenv("ABGO_TRACE_SLOW") != NULL;
    if (slow && prev && t - prev > 50000000ull && g_frames > 300)
        fprintf(stderr, "[perf] frame %d took %.0f ms\n", g_frames, (double)(t - prev) / 1e6);
    prev = t;
    if (!last) last = t;
    if (t - last >= 1000000000ull) { g_fps = frames; frames = 0; last = t; if (slow) fprintf(stderr, "[perf] %d fps\n", g_fps); }
}
static void update_title(void) {
    static int shown = -1;
    if (g_fps == shown && !g_title_dirty) return;
    shown = g_fps; g_title_dirty = 0;
    char title[128], cap[32];
    if (g_fps_cap > 0) snprintf(cap, sizeof cap, "cap %d", g_fps_cap); else snprintf(cap, sizeof cap, "no cap");
    snprintf(title, sizeof title, "Angry Birds Go! (port) - %d fps (%s; Ctrl+F cap, F11 fullscreen)", shown, cap);
    SDL_SetWindowTitle(g_win, title);
}
