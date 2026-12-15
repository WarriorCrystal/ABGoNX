// Switch motion sensors (libnx six-axis) -> an Android accelerometer reading, for the game's own tilt steering
// (CXGSMotion, through ASensor in android.c). The game turns the sensor on only when its tilt steering mode is
// picked (first race, or the pause menu), so tilting does nothing in touch mode.
//
// Axes. The Switch SDK reports a controller's acceleration in G with x to the right, y forward and z up
// (resting flat: z = +1, the push against gravity, as a phone reports it); the console in handheld mode is a
// controller whose "up" comes out of the screen. Android reports m/s^2 relative to the screen: x right,
// y towards the top edge, z out of the screen. Treating the console as a tablet whose natural orientation is
// landscape (the port reports display rotation 0):
//   handheld:                  android = (x, y, z)
//   Pro Controller / Joy-Con:  the controller held flat in front of you is the tablet held upright facing you,
//                              android = (x, z, -y)
// So turning either like a steering wheel moves gravity into android x, which is what the game steers with.
// settings.ini tilt_invert=1 flips the steering direction if a controller reports it mirrored.
#ifdef __SWITCH__
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include "platform.h"

static HidSixAxisSensorHandle g_handheld, g_fullkey, g_dual[2];
static int g_ready;

void switch_motion_init(void) {
    if (g_ready) return;
    Result r[4];
    hidGetSixAxisSensorHandles(&g_handheld, 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
    hidGetSixAxisSensorHandles(&g_fullkey, 1, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey);
    hidGetSixAxisSensorHandles(g_dual, 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual);
    r[0] = hidStartSixAxisSensor(g_handheld);
    r[1] = hidStartSixAxisSensor(g_fullkey);
    r[2] = hidStartSixAxisSensor(g_dual[0]);
    r[3] = hidStartSixAxisSensor(g_dual[1]);
    g_ready = 1;
    fprintf(stderr, "[motion] six-axis sensors started (handheld %x, pro %x, joy-con %x %x)\n", r[0], r[1], r[2], r[3]);
}

// The current reading as an Android accelerometer (m/s^2); 0 when no controller with a sensor is active.
static int g_trace = -1, g_calls;
static int why(const char *msg, u32 hs, u32 s1, int n) {    // ABGO_TRACE_MOTION: why there is no reading
    if (g_trace && g_calls % 60 == 1) fprintf(stderr, "[motion] no reading: %s (handheld styles %x, player 1 styles %x, states %d)\n", msg, hs, s1, n);
    return 0;
}
int switch_motion_accel(float a[3]) {
    if (g_trace < 0) g_trace = getenv("ABGO_TRACE_MOTION") != NULL;
    g_calls++;
    if (!g_ready) return 0;
    u32 hs = hidGetNpadStyleSet(HidNpadIdType_Handheld), s1 = hidGetNpadStyleSet(HidNpadIdType_No1);
    HidSixAxisSensorHandle h; int pad = 1;
    if (hs & HidNpadStyleTag_NpadHandheld) { h = g_handheld; pad = 0; }
    else if (s1 & HidNpadStyleTag_NpadFullKey) h = g_fullkey;
    else if (s1 & HidNpadStyleTag_NpadJoyDual) h = g_dual[1];             // the right Joy-Con
    else return why("no handheld, Pro Controller or Joy-Con pair as player 1", hs, s1, 0);
    HidSixAxisSensorState st;
    int n = hidGetSixAxisSensorStates(h, &st, 1);
    if (n < 1) return why("no sensor state", hs, s1, n);
    float x = st.acceleration.x, y = st.acceleration.y, z = st.acceleration.z;
    if (x * x + y * y + z * z < 0.09f) return why("all-zero reading (no motion source?)", hs, s1, n);
    const float G = 9.80665f;
    if (pad) { a[0] = x * G; a[1] = z * G; a[2] = -y * G; }
    else     { a[0] = x * G; a[1] = y * G; a[2] = z * G; }
    if (platform_tilt_invert()) a[0] = -a[0];
    if (g_trace && g_calls % 60 == 1) fprintf(stderr, "[motion] %s raw %.2f %.2f %.2f -> android %.1f %.1f %.1f\n", pad ? "pad" : "handheld", x, y, z, a[0], a[1], a[2]);
    return 1;
}

#endif
