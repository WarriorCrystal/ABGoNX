// OpenSL ES for the guest, on SDL audio.
// Objects and interfaces live in guest memory: an interface is the address of a word holding a
// vtable pointer, and every vtable entry is a host function (rt_hostfn). Players:
//   PCM  - source: Android simple buffer queue (PCM), sink: output mix   -> mixed to the speakers
//   FILE - source: asset file descriptor (MP3),      sink: output mix   -> decoded with dr_mp3, mixed
//   DEC  - source: asset file descriptor (MP3),      sink: buffer queue -> decoded into guest buffers
// Guest callbacks (buffer done, end of stream) run on a guest "audio" thread under the global lock.
#include "audio.h"
#include "compat.h"
#include "posix.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#ifdef _WIN32
#include <io.h>
#endif
#define DR_MP3_IMPLEMENTATION
#include "../third_party/dr_mp3.h"

#define ARG(n) R(c, n)
#define SARG(n) MRD4(RD4(c, REG_sp) + 4u * (u32)((n) - 4))
#define RET(v) SETR(c, 0, (u32)(v))
#define OK 0
#define SL_RESULT_PARAMETER_INVALID 2
#define SL_RESULT_FEATURE_UNSUPPORTED 12

#define OUT_RATE 44100

enum { IF_OBJECT, IF_ENGINE, IF_PLAY, IF_BQ, IF_VOLUME, IF_RATE, IF_SEEK, IF_COUNT };
static const char *const k_iid_names[IF_COUNT] = {
    NULL, "SL_IID_ENGINE", "SL_IID_PLAY", "SL_IID_ANDROIDSIMPLEBUFFERQUEUE", "SL_IID_VOLUME", "SL_IID_PLAYBACKRATE", "SL_IID_SEEK"};
static u32 g_iid[IF_COUNT];          // guest SLInterfaceID values
static u32 g_vtbl[IF_COUNT];         // guest vtables

enum { K_ENGINE, K_MIX, K_PCM, K_FILE, K_DEC };
#define MAXQ 32
typedef struct Obj {
    int used, kind;
    u32 g;                           // guest block: IF_COUNT words, each holding a vtable pointer
    // play state
    volatile int state;              // 1 stopped, 2 paused, 3 playing
    u32 play_cb, play_ctx, play_mask;
    float vol, pan;                  // linear volume, -1..1
    int mute;
    float rate;                      // playback rate (1.0 = normal)
    int loop;
    // buffer queue
    u32 bq_cb, bq_ctx;
    u32 q_ptr[MAXQ], q_len[MAXQ];
    volatile int q_head, q_tail;     // ring
    volatile u32 q_done_total;       // buffers finished (GetState index)
    volatile int pending_bq;         // buffer-done callbacks owed to the guest
    volatile int pending_end;        // end-of-stream callback owed
    u32 q_pos;                       // byte position in the front buffer
    // PCM format of the source (PCM) or decoded data (FILE/DEC)
    int channels, bits, src_rate;
    // decoded MP3
    s16 *pcm; volatile u64 frames; double cursor;
    u64 dec_pos;                     // DEC: frames written so far
    // background decoding (load_mp3): pcm[0 .. decoded) is ready
    volatile u64 decoded;
    volatile int dec_cancel, dec_running;
    pthread_t dec_thread;
    u8 *mp3_data; drmp3 mp3;
} Obj;
#define MAXOBJ 256
static Obj g_objs[MAXOBJ];
static SDL_mutex *g_lock;            // protects queues against the mixer thread
static SDL_AudioDeviceID g_dev;

static int trace_audio(void) { static int t = -1; if (t < 0) t = getenv("ABGO_TRACE_AUDIO") != NULL; return t; }
#define ATRACE(...) do { if (trace_audio()) fprintf(stderr, "[audio] " __VA_ARGS__); } while (0)
static Obj *obj_from_itf(u32 itf) {
    for (int i = 0; i < MAXOBJ; i++)
        if (g_objs[i].used && itf >= g_objs[i].g && itf < g_objs[i].g + 4 * IF_COUNT) return &g_objs[i];
    return NULL;
}
static u32 itf_addr(Obj *o, int which) { return o->g + 4u * (u32)which; }
static Obj *new_obj(int kind) {
    for (int i = 0; i < MAXOBJ; i++) if (!g_objs[i].used) {
        Obj *o = &g_objs[i];
        memset(o, 0, sizeof *o);
        o->used = 1; o->kind = kind; o->state = 1; o->vol = 1; o->rate = 1;
        o->g = g_malloc(4 * IF_COUNT);
        for (int k = 0; k < IF_COUNT; k++) MWR4(o->g + 4u * (u32)k, g_vtbl[k]);
        return o;
    }
    fprintf(stderr, "[audio] too many objects\n");
    return NULL;
}

// ---------------------------------------------------------------- mixer (SDL audio thread)
static u64 ready_frames(Obj *o) { return __atomic_load_n(&o->decoded, __ATOMIC_ACQUIRE); }
static float sample(Obj *o, u64 frame, int ch) {        // one decoded MP3 sample as float
    if (frame >= o->frames || frame >= ready_frames(o)) return 0;
    int c = o->channels == 1 ? 0 : ch;
    return o->pcm[frame * (u64)o->channels + (u64)c] / 32768.0f;
}
static int pcm_frame(Obj *o, float out[2]) {             // next frame of a buffer-queue source; 0 if starved
    while (o->q_head != o->q_tail) {
        u32 len = o->q_len[o->q_head], ptr = o->q_ptr[o->q_head];
        int fb = o->channels * (o->bits / 8);
        if (o->q_pos + (u32)fb <= len) {
            u8 *p = G(ptr + o->q_pos);
            for (int ch = 0; ch < 2; ch++) {
                int c = o->channels == 1 ? 0 : ch;
                out[ch] = o->bits == 8 ? ((int)p[c] - 128) / 128.0f : ((s16)(p[2 * c] | p[2 * c + 1] << 8)) / 32768.0f;
            }
            o->q_pos += (u32)fb;
            return 1;
        }
        o->q_head = (o->q_head + 1) % MAXQ; o->q_pos = 0;
        o->q_done_total++; o->pending_bq++;
    }
    return 0;
}
static void SDLCALL mix(void *ud, Uint8 *stream, int len) {
    (void)ud;
    float *out = (float *)stream;
    int frames = len / 8;
    memset(stream, 0, (size_t)len);
    SDL_LockMutex(g_lock);
    for (int i = 0; i < MAXOBJ; i++) {
        Obj *o = &g_objs[i];
        if (!o->used || o->state != 3 || (o->kind != K_PCM && o->kind != K_FILE)) continue;
        float gain = o->mute ? 0 : o->vol;
        float gl = gain * (o->pan > 0 ? 1 - o->pan : 1), gr = gain * (o->pan < 0 ? 1 + o->pan : 1);
        double step = (double)o->src_rate * o->rate / OUT_RATE;
        if (o->kind == K_PCM) {
            // buffer queues: nearest-sample resampling with a fractional accumulator
            static float hold[MAXOBJ][2];
            for (int f = 0; f < frames; f++) {
                o->cursor += step;
                while (o->cursor >= 1.0) { o->cursor -= 1.0; if (!pcm_frame(o, hold[i])) { hold[i][0] = hold[i][1] = 0; break; } }
                out[2 * f] += hold[i][0] * gl; out[2 * f + 1] += hold[i][1] * gr;
            }
        } else {
            u64 ready = ready_frames(o);
            if (ready < o->frames && (u64)o->cursor + (u64)(frames * step) + 2 >= ready) continue;   // still decoding here: wait
            for (int f = 0; f < frames; f++) {
                u64 fr = (u64)o->cursor;
                if (fr >= o->frames) {
                    if (o->loop) { o->cursor = 0; fr = 0; }
                    else { o->state = 1; o->pending_end = 1; break; }
                }
                double t = o->cursor - (double)fr;
                for (int ch = 0; ch < 2; ch++) {
                    float a = sample(o, fr, ch), b = sample(o, fr + 1, ch);
                    out[2 * f + ch] += (float)(a + (b - a) * t) * (ch ? gr : gl);
                }
                o->cursor += step;
            }
        }
    }
    SDL_UnlockMutex(g_lock);
    for (int f = 0; f < 2 * frames; f++) { if (out[f] > 1) out[f] = 1; else if (out[f] < -1) out[f] = -1; }
}

// ---------------------------------------------------------------- MP3 sources
// The file is read and its length found here (a scan of the frame headers); a thread decodes it while it
// starts playing. Decoding a whole music track at once froze the game for a moment, worst on the Switch.
static void *decode_thread(void *arg) {
    Obj *o = arg;
    host_thread_core(-1);
    u64 done = 0, total = o->frames;
    while (done < total && !o->dec_cancel) {
        u64 want = total - done < 16384 ? total - done : 16384;
        u64 got = drmp3_read_pcm_frames_s16(&o->mp3, want, o->pcm + done * (u64)o->channels);
        if (!got) break;
        done += got;
        __atomic_store_n(&o->decoded, done, __ATOMIC_RELEASE);
    }
    if (done < total && !o->dec_cancel) o->frames = done;         // shorter than the headers said
    drmp3_uninit(&o->mp3);
    free(o->mp3_data); o->mp3_data = NULL;
    return NULL;
}
static void stop_decoding(Obj *o) {
    if (!o->dec_running) return;
    o->dec_cancel = 1;
    pthread_join(o->dec_thread, NULL);
    o->dec_running = 0;
}
static int load_mp3(Obj *o, u32 loc) {      // SLDataLocator_AndroidFD {type, fd, s64 offset, s64 length}
    int fd = (int)MRD4(loc + 4);
    s64 off = (s64)MRD8(loc + 8), len = (s64)MRD8(loc + 16);
    rt_gil_release();                         // file reading and the header scan: without the engine lock
    if (len <= 0) { _lseek(fd, 0, SEEK_END); len = _tell(fd) - off; }
    u8 *buf = malloc((size_t)len);
    _lseek(fd, (long)off, SEEK_SET);
    s64 got = 0;
    while (got < len) { int n = _read(fd, buf + got, (unsigned)(len - got)); if (n <= 0) break; got += n; }
    u64 frames = 0;
    int ok = drmp3_init_memory(&o->mp3, buf, (size_t)got, NULL);
    if (ok) { frames = drmp3_get_pcm_frame_count(&o->mp3); drmp3_seek_to_pcm_frame(&o->mp3, 0); }
    rt_gil_acquire();
    if (!ok || !frames) {
        if (ok) drmp3_uninit(&o->mp3);
        free(buf);
        fprintf(stderr, "[audio] MP3 decode failed (fd %d)\n", fd); return 0;
    }
    o->channels = (int)o->mp3.channels; o->src_rate = (int)o->mp3.sampleRate; o->bits = 16;
    o->pcm = calloc((size_t)frames * (size_t)o->channels, sizeof(s16));
    o->mp3_data = buf; o->decoded = 0; o->dec_cancel = 0; o->frames = frames;
    if (pthread_create(&o->dec_thread, NULL, decode_thread, o)) { decode_thread(o); return 1; }   // no thread: decode here
    o->dec_running = 1;
    return 1;
}

// DEC players: fill enqueued guest buffers with decoded PCM (called on the audio guest thread)
static void decode_step(Obj *o) {
    while (o->q_head != o->q_tail && o->dec_pos < o->frames) {
        u32 ptr = o->q_ptr[o->q_head], len = o->q_len[o->q_head];
        u32 fb = (u32)o->channels * 2, n = len / fb;
        if ((u64)n > o->frames - o->dec_pos) n = (u32)(o->frames - o->dec_pos);
        u64 ready = ready_frames(o);
        if (ready < o->frames && o->dec_pos + n > ready) break;        // still decoding: fill it later
        memcpy(G(ptr), o->pcm + o->dec_pos * (u64)o->channels, (size_t)n * fb);
        o->dec_pos += n;
        o->q_head = (o->q_head + 1) % MAXQ;
        o->q_done_total++; o->pending_bq++;
    }
    if (o->dec_pos >= o->frames && o->state == 3 && !o->pending_end) { o->pending_end = 2; }
}

// ---------------------------------------------------------------- the audio guest thread
static void *audio_thread(void *arg) {
    (void)arg;
    host_thread_core(2);
    rt_gil_acquire();
    Ctx *c = rt_new_ctx(1u << 20);
    rt_set_current(c);
    for (;;) {
        rt_gil_wait(4000000);
        for (int i = 0; i < MAXOBJ; i++) {
            Obj *o = &g_objs[i];
            if (!o->used) continue;
            if (o->kind == K_DEC && o->state == 3) decode_step(o);
            while (o->pending_bq > 0) {
                o->pending_bq--;
                if (o->bq_cb) rt_guest_call(c, o->bq_cb, 2, (u32[]){itf_addr(o, IF_BQ), o->bq_ctx});
                if (o->kind == K_DEC && o->state == 3) decode_step(o);
            }
            if (o->pending_end) {
                if (o->pending_end == 2) o->state = 2;          // decoder: paused at end, like Android
                o->pending_end = 0;
                if (o->play_cb && (o->play_mask & 1))            // SL_PLAYEVENT_HEADATEND
                    rt_guest_call(c, o->play_cb, 3, (u32[]){itf_addr(o, IF_PLAY), o->play_ctx, 1});
            }
        }
    }
    return NULL;
}

// ---------------------------------------------------------------- object interface
static void o_realize(Ctx *c) { RET(OK); }
static void o_get_state(Ctx *c) { MWR4(ARG(1), 2); RET(OK); }       // SL_OBJECT_STATE_REALIZED
static void o_get_interface(Ctx *c) {       // (self, iid, void *pInterface)
    Obj *o = obj_from_itf(ARG(0));
    u32 iid = ARG(1);
    for (int k = 1; k < IF_COUNT; k++)
        if (g_iid[k] && iid == g_iid[k]) { MWR4(ARG(2), itf_addr(o, k)); RET(OK); return; }
    fprintf(stderr, "[audio] GetInterface: unknown interface %08x\n", iid);
    RET(SL_RESULT_FEATURE_UNSUPPORTED);
}
static void o_destroy(Ctx *c) {
    Obj *o = obj_from_itf(ARG(0));
    if (!o) return;
    SDL_LockMutex(g_lock);
    o->used = 0;
    stop_decoding(o);
    free(o->pcm); o->pcm = NULL;
    SDL_UnlockMutex(g_lock);
}
static void ok(Ctx *c) { RET(OK); }
static void unsupported(Ctx *c) {
    static int n; if (n++ < 30) fprintf(stderr, "[audio] unsupported OpenSL call from %08x (r0=%08x)\n", R(c, 14), ARG(0));
    RET(SL_RESULT_FEATURE_UNSUPPORTED);
}

// ---------------------------------------------------------------- engine interface
static void e_create_output_mix(Ctx *c) { Obj *o = new_obj(K_MIX); MWR4(ARG(1), itf_addr(o, IF_OBJECT)); RET(OK); }
static void e_create_audio_player(Ctx *c) {  // (self, pPlayer, pAudioSrc, pAudioSnk, n, ids, req)
    u32 src = ARG(2), snk = ARG(3);
    u32 src_loc = MRD4(src), src_fmt = MRD4(src + 4), snk_loc = MRD4(snk), snk_fmt = MRD4(snk + 4);
    u32 st = MRD4(src_loc), kt = MRD4(snk_loc);
    Obj *o = NULL;
    if (st == 0x800007BDu || st == 0x00000002u) {          // Android simple buffer queue / buffer queue
        o = new_obj(K_PCM);
        // SLDataFormat_PCM {formatType, numChannels, samplesPerSec (mHz), bitsPerSample, containerSize, mask, endian}
        o->channels = (int)MRD4(src_fmt + 4);
        o->src_rate = (int)(MRD4(src_fmt + 8) / 1000);
        o->bits = (int)MRD4(src_fmt + 12);
    } else if (st == 0x800007BCu) {                         // Android file descriptor (MP3)
        o = new_obj(kt == 0x800007BDu ? K_DEC : K_FILE);
        if (!load_mp3(o, src_loc)) { o->used = 0; RET(SL_RESULT_PARAMETER_INVALID); return; }
    } else {
        fprintf(stderr, "[audio] CreateAudioPlayer: source locator %08x not supported\n", st);
        RET(SL_RESULT_FEATURE_UNSUPPORTED); return;
    }
    (void)snk_fmt;
    ATRACE("player %d kind %s: src %08x sink %08x, %d ch, %d Hz, %d bits, %llu frames\n", (int)(o - g_objs),
           o->kind == K_PCM ? "PCM" : o->kind == K_FILE ? "FILE" : "DEC", st, kt, o->channels, o->src_rate, o->bits,
           (unsigned long long)o->frames);
    MWR4(ARG(1), itf_addr(o, IF_OBJECT));
    RET(OK);
}

// ---------------------------------------------------------------- play
static void p_set_state(Ctx *c) {
    Obj *o = obj_from_itf(ARG(0));
    SDL_LockMutex(g_lock);
    int s = (int)ARG(1);
    ATRACE("player %d state %d -> %d (queued %d)\n", (int)(o - g_objs), o->state, s, (o->q_tail - o->q_head + MAXQ) % MAXQ);
    if (s == 1 && o->kind != K_PCM) { o->cursor = 0; o->dec_pos = 0; }   // stop rewinds
    o->state = s;
    SDL_UnlockMutex(g_lock);
    rt_gil_broadcast();
    RET(OK);
}
static void p_get_state(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); MWR4(ARG(1), (u32)o->state); RET(OK); }
static void p_get_duration(Ctx *c) {
    Obj *o = obj_from_itf(ARG(0));
    MWR4(ARG(1), o->src_rate && o->kind != K_PCM ? (u32)(o->frames * 1000 / (u64)o->src_rate) : 0xffffffffu);
    RET(OK);
}
static void p_get_position(Ctx *c) {
    Obj *o = obj_from_itf(ARG(0));
    u64 f = o->kind == K_DEC ? o->dec_pos : (u64)o->cursor;
    MWR4(ARG(1), o->src_rate ? (u32)(f * 1000 / (u64)o->src_rate) : 0);
    RET(OK);
}
static void p_register_cb(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); o->play_cb = ARG(1); o->play_ctx = ARG(2); RET(OK); }
static void p_set_mask(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); o->play_mask = ARG(1); RET(OK); }
static void p_get_mask(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); MWR4(ARG(1), o->play_mask); RET(OK); }

// ---------------------------------------------------------------- buffer queue
static void q_enqueue(Ctx *c) {
    Obj *o = obj_from_itf(ARG(0));
    SDL_LockMutex(g_lock);
    int next = (o->q_tail + 1) % MAXQ;
    if (next == o->q_head) { SDL_UnlockMutex(g_lock); RET(14); return; }   // SL_RESULT_BUFFER_INSUFFICIENT
    o->q_ptr[o->q_tail] = ARG(1); o->q_len[o->q_tail] = ARG(2);
    { static int n; if (n++ < 200) ATRACE("player %d enqueue %u bytes (state %d)\n", (int)(o - g_objs), ARG(2), o->state); }
    o->q_tail = next;
    SDL_UnlockMutex(g_lock);
    rt_gil_broadcast();
    RET(OK);
}
static void q_clear(Ctx *c) {
    Obj *o = obj_from_itf(ARG(0));
    SDL_LockMutex(g_lock);
    o->q_head = o->q_tail = 0; o->q_pos = 0; o->pending_bq = 0;
    SDL_UnlockMutex(g_lock);
    RET(OK);
}
static void q_get_state(Ctx *c) {
    Obj *o = obj_from_itf(ARG(0));
    MWR4(ARG(1), (u32)((o->q_tail - o->q_head + MAXQ) % MAXQ));
    MWR4(ARG(1) + 4, o->q_done_total);
    RET(OK);
}
static void q_register_cb(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); o->bq_cb = ARG(1); o->bq_ctx = ARG(2); RET(OK); }

// ---------------------------------------------------------------- volume, rate, seek
static void v_set_level(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); o->vol = powf(10.0f, (float)(s16)ARG(1) / 2000.0f); RET(OK); }
static void v_get_level(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); MWR2(ARG(1), (u16)(s16)(2000.0f * log10f(o->vol > 1e-5f ? o->vol : 1e-5f))); RET(OK); }
static void v_get_max(Ctx *c) { MWR2(ARG(1), 0); RET(OK); }
static void v_set_mute(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); o->mute = ARG(1) != 0; RET(OK); }
static void v_get_mute(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); MWR4(ARG(1), (u32)o->mute); RET(OK); }
static void v_set_pos(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); o->pan = (float)(s16)ARG(1) / 1000.0f; RET(OK); }
static void v_get_pos(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); MWR2(ARG(1), (u16)(s16)(o->pan * 1000)); RET(OK); }
static void r_set(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); o->rate = (float)(s16)ARG(1) / 1000.0f; RET(OK); }
static void r_get(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); MWR2(ARG(1), (u16)(s16)(o->rate * 1000)); RET(OK); }
static void r_range(Ctx *c) {   // (self, index, minRate*, maxRate*, stepSize*, capabilities*)
    MWR2(ARG(2), 500); MWR2(ARG(3), 2000); MWR2(SARG(4), 1); MWR4(SARG(5), 0); RET(OK);
}
static void s_set_position(Ctx *c) {
    Obj *o = obj_from_itf(ARG(0));
    o->cursor = (double)ARG(1) * o->src_rate / 1000.0;
    RET(OK);
}
static void s_set_loop(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); o->loop = ARG(1) != 0; RET(OK); }
static void s_get_loop(Ctx *c) { Obj *o = obj_from_itf(ARG(0)); MWR4(ARG(1), (u32)o->loop); MWR4(ARG(2), 0); MWR4(ARG(3), 0xffffffffu); RET(OK); }

static void sl_create_engine(Ctx *c) {   // (SLObjectItf *pEngine, numOptions, options, numInterfaces, ids, required)
    Obj *o = new_obj(K_ENGINE);
    MWR4(ARG(0), itf_addr(o, IF_OBJECT));
    RET(OK);
}

static u32 vtable(const HostFn *fns, int n, const char *name) {
    u32 t = g_malloc(4u * (u32)n);
    for (int i = 0; i < n; i++) MWR4(t + 4u * (u32)i, rt_hostfn(fns[i] ? fns[i] : unsupported, name));
    return t;
}

void audio_init(void) {
    g_lock = SDL_CreateMutex();
    for (int k = 1; k < IF_COUNT; k++) {          // give each SLInterfaceID a distinct value
        u32 a = rt_import_addr(k_iid_names[k]);
        if (a) { MWR4(a, a + 4); g_iid[k] = a + 4; }
    }
    HostFn obj[10] = {o_realize, o_realize, o_get_state, o_get_interface, ok, ok, o_destroy, ok, unsupported, ok};
    HostFn eng[15] = {unsupported, unsupported, e_create_audio_player, unsupported, unsupported, unsupported, unsupported,
                      e_create_output_mix, unsupported, unsupported, unsupported, unsupported, unsupported, unsupported, unsupported};
    HostFn play[12] = {p_set_state, p_get_state, p_get_duration, p_get_position, p_register_cb, p_set_mask, p_get_mask,
                       ok, ok, unsupported, ok, unsupported};
    HostFn bq[4] = {q_enqueue, q_clear, q_get_state, q_register_cb};
    HostFn vol[9] = {v_set_level, v_get_level, v_get_max, v_set_mute, v_get_mute, ok, ok, v_set_pos, v_get_pos};
    HostFn rate[6] = {r_set, r_get, ok, unsupported, unsupported, r_range};
    HostFn seek[3] = {s_set_position, s_set_loop, s_get_loop};
    g_vtbl[IF_OBJECT] = vtable(obj, 10, "SLObject");
    g_vtbl[IF_ENGINE] = vtable(eng, 15, "SLEngine");
    g_vtbl[IF_PLAY] = vtable(play, 12, "SLPlay");
    g_vtbl[IF_BQ] = vtable(bq, 4, "SLBufferQueue");
    g_vtbl[IF_VOLUME] = vtable(vol, 9, "SLVolume");
    g_vtbl[IF_RATE] = vtable(rate, 6, "SLPlaybackRate");
    g_vtbl[IF_SEEK] = vtable(seek, 3, "SLSeek");
    rt_bind_import("slCreateEngine", sl_create_engine);

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) {
        SDL_AudioSpec want = {0}, have;
        want.freq = OUT_RATE; want.format = AUDIO_F32SYS; want.channels = 2; want.samples = 1024; want.callback = mix;
        g_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (g_dev) SDL_PauseAudioDevice(g_dev, 0);
        else fprintf(stderr, "[audio] no audio device: %s\n", SDL_GetError());
    }
    pthread_t t;
    pthread_create(&t, NULL, audio_thread, NULL);
}
