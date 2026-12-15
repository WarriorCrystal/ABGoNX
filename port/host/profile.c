// ABGO_PROFILE=1: a sampling profiler for stalls. A watchdog thread samples the host thread that holds the
// GIL (it runs all guest code) whenever a frame is late, and writes return addresses to build/stalls.txt.
// tools: python ../tools/scripts/stall_report.py symbolizes them against the exe's symbol table.
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "rt_host.h"

volatile DWORD g_gil_owner_tid;                 // set by rt_gil_acquire
static volatile unsigned long long g_frame_ms;  // GetTickCount64 of the last presented frame
static volatile unsigned g_frames, g_from_frame;  // ABGO_PROFILE_FRAME: start sampling at that frame
void profile_frame(void) { g_frame_ms = GetTickCount64(); g_frames++; }

static DWORD WINAPI watchdog(LPVOID arg) {
    (void)arg;
    FILE *out = fopen("build/stalls.txt", "w");
    if (!out) return 0;
    const char *e = getenv("ABGO_PROFILE_MS");      // late-frame threshold; 0 samples all the time (race profiles)
    unsigned long long late = e ? strtoull(e, NULL, 10) : 60;
    e = getenv("ABGO_PROFILE_FRAME"); g_from_frame = e ? (unsigned)strtoul(e, NULL, 10) : 0;
    fprintf(out, "base %llx\n", (unsigned long long)(size_t)GetModuleHandleA(NULL));
    for (;;) {
        Sleep(2);
        unsigned long long f = g_frame_ms, now = GetTickCount64();
        if (!f || now - f < late || g_frames < g_from_frame) continue;
        DWORD tid = g_gil_owner_tid;
        if (!tid) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
        if (!h) continue;
        if (SuspendThread(h) != (DWORD)-1) {
            CONTEXT ctx; ctx.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(h, &ctx)) {
                fprintf(out, "%llu %lu", f, tid);
                for (int i = 0; i < 24 && ctx.Rip; i++) {
                    fprintf(out, " %llx", (unsigned long long)ctx.Rip);
                    DWORD64 base; PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
                    if (!fn) { ctx.Rip = *(DWORD64 *)ctx.Rsp; ctx.Rsp += 8; continue; }
                    PVOID hd; DWORD64 est;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &hd, &est, NULL);
                }
                fputc('\n', out);
            }
            ResumeThread(h);
        }
        CloseHandle(h);
        fflush(out);
    }
}
void profile_start(void) {
    if (!getenv("ABGO_PROFILE")) return;
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
}
#else
void profile_frame(void) {}
void profile_start(void) {}
#endif
