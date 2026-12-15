// Platform layer (window, GL context, input, timing). platform_sdl.c implements it with SDL2;
// the Switch and Android builds use the same SDL2 API.
#pragma once
#include "rt_host.h"

typedef struct SDL_Window SDL_Window;
int platform_init(int width, int height);   // window + GL attributes (main thread)
SDL_Window *platform_window(void);
int platform_pump(void);                     // translate pending events; 0 when the user closed the window
void platform_frame(void);                   // called after each presented frame (game thread)
void gles_init(void);                        // bind EGL/GLES imports (gles.c)
void platform_request_screenshot(void);   // F12: the render thread saves the next frame
int platform_take_screenshot_request(void);
void platform_note_race(void);            // the player's race input ran this frame (mods/input.c)
void platform_note_hud(void);             // the race HUD took input this frame (mods/input.c)
int platform_steer(float *out);           // keyboard / controller steering, -1 (left) .. 1; 0 when none held
void platform_note_slingshot(void);       // the player's slingshot launch is being processed (mods/input.c)
int platform_take_ability(void);          // RT / E was pressed since the last call
void platform_note_ingame(void);          // the race screen is processing (mods/input.c)
int platform_take_pause(void);           // Start was pressed in the race screen since the last call
void platform_limit_frame(void);          // frame-rate cap: sleep until the next frame is due (no GIL held)
int platform_fps_cap(void);
void gles_game_size(int *w, int *h);      // the resolution the game renders at (host/gles.c)
void gles_present_rect(int dw, int dh, int *x, int *y, int *w, int *h);   // where it is shown in the window
int platform_cursor(int *x, int *y);       // a pointer to draw over the frame (drawable pixels), if any
int platform_frame_count(void);           // frames presented so far
int platform_accel(float a[3]);           // accelerometer as on Android (m/s^2, landscape screen axes); 0: none
int platform_tilt_invert(void);
int platform_performance(void);   // settings.ini performance=0|1|2 (mods/devcfg.c)
int platform_show_fps(void);              // the fps to show in the corner, -1 when the counter is off           // settings.ini tilt_invert=1
#ifdef __SWITCH__
void switch_motion_init(void);             // host/switch_motion.c
int switch_motion_accel(float a[3]);      // six-axis -> Android accelerometer reading, 0 if no sensor
#endif
