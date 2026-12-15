// EGL + OpenGL ES 2.0 for the guest, on top of SDL2 (ANGLE on Windows, native GLES on Switch/Android).
// GL calls are forwarded with guest pointers translated; client-side arrays are translated only when
// no buffer object is bound (otherwise the "pointer" is a buffer offset).
#include "platform.h"
#include "compat.h"
#include "texconv.h"
#include <SDL.h>
#define SDL_USE_BUILTIN_OPENGL_DEFINITIONS 1
#include <SDL_opengles2.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define ARG(n) R(c, n)
#define SARG(n) MRD4(RD4(c, REG_sp) + 4u * (u32)((n) - 4))
#define FARG(n) F32(R(c, n))
#define FSARG(n) F32(SARG(n))
#define RET(v) SETR(c, 0, (u32)(v))
#define IMPL(name) static void imp_##name(Ctx *c)
static void *gp(u32 p) { return p ? G(p) : NULL; }
static const char *gs(u32 p) { return p ? (const char *)G(p) : NULL; }

// ---------------------------------------------------------------- GL entry points
#define GLFUNCS(X) \
    X(void, glActiveTexture, (GLenum)) X(void, glAttachShader, (GLuint, GLuint)) \
    X(void, glBindAttribLocation, (GLuint, GLuint, const GLchar *)) X(void, glBindBuffer, (GLenum, GLuint)) \
    X(void, glBindFramebuffer, (GLenum, GLuint)) X(void, glBindRenderbuffer, (GLenum, GLuint)) \
    X(void, glBindTexture, (GLenum, GLuint)) X(void, glBlendEquation, (GLenum)) X(void, glBlendFunc, (GLenum, GLenum)) \
    X(void, glBufferData, (GLenum, GLsizeiptr, const void *, GLenum)) X(void, glClear, (GLbitfield)) \
    X(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) X(void, glClearDepthf, (GLfloat)) X(void, glClearStencil, (GLint)) \
    X(void, glColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) X(void, glCompileShader, (GLuint)) \
    X(void, glCompressedTexImage2D, (GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *)) \
    X(void, glCompressedTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei, const void *)) \
    X(void, glCopyTexImage2D, (GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLsizei, GLint)) \
    X(GLuint, glCreateProgram, (void)) X(GLuint, glCreateShader, (GLenum)) \
    X(void, glDeleteBuffers, (GLsizei, const GLuint *)) X(void, glDeleteFramebuffers, (GLsizei, const GLuint *)) \
    X(void, glDeleteProgram, (GLuint)) X(void, glDeleteRenderbuffers, (GLsizei, const GLuint *)) \
    X(void, glDeleteShader, (GLuint)) X(void, glDeleteTextures, (GLsizei, const GLuint *)) X(void, glDepthFunc, (GLenum)) \
    X(void, glDepthMask, (GLboolean)) X(void, glDisable, (GLenum)) X(void, glDisableVertexAttribArray, (GLuint)) \
    X(void, glDrawArrays, (GLenum, GLint, GLsizei)) X(void, glDrawElements, (GLenum, GLsizei, GLenum, const void *)) \
    X(void, glEnable, (GLenum)) X(void, glEnableVertexAttribArray, (GLuint)) X(void, glFinish, (void)) X(void, glFlush, (void)) \
    X(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) \
    X(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) X(void, glFrontFace, (GLenum)) \
    X(void, glGenBuffers, (GLsizei, GLuint *)) X(void, glGenFramebuffers, (GLsizei, GLuint *)) \
    X(void, glGenRenderbuffers, (GLsizei, GLuint *)) X(void, glGenTextures, (GLsizei, GLuint *)) \
    X(void, glGenerateMipmap, (GLenum)) X(void, glGetFloatv, (GLenum, GLfloat *)) X(void, glGetIntegerv, (GLenum, GLint *)) \
    X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) X(void, glGetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) X(void, glGetShaderiv, (GLuint, GLenum, GLint *)) \
    X(const GLubyte *, glGetString, (GLenum)) X(void, glGetTexParameteriv, (GLenum, GLenum, GLint *)) \
    X(GLint, glGetUniformLocation, (GLuint, const GLchar *)) X(void, glLinkProgram, (GLuint)) \
    X(void, glPixelStorei, (GLenum, GLint)) X(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    X(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei)) X(void, glScissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, glStencilFunc, (GLenum, GLint, GLuint)) X(void, glStencilMask, (GLuint)) X(void, glStencilOp, (GLenum, GLenum, GLenum)) \
    X(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, glTexParameterf, (GLenum, GLenum, GLfloat)) X(void, glTexParameteri, (GLenum, GLenum, GLint)) \
    X(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, glUniform1i, (GLint, GLint)) X(void, glUniform1f, (GLint, GLfloat)) X(void, glUniform2f, (GLint, GLfloat, GLfloat)) X(void, glUniform3fv, (GLint, GLsizei, const GLfloat *)) \
    X(void, glUniform4fv, (GLint, GLsizei, const GLfloat *)) X(void, glUniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat *)) \
    X(void, glUseProgram, (GLuint)) X(void, glValidateProgram, (GLuint)) \
    X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, glViewport, (GLint, GLint, GLsizei, GLsizei)) X(GLenum, glGetError, (void))

#define DECL(ret, name, args) static ret (GL_APIENTRY *p_##name) args;
GLFUNCS(DECL)
#undef DECL
static int load_gl(void) {
    int ok = 1;
#define LOAD(ret, name, args) if (!(p_##name = (ret (GL_APIENTRY *) args)SDL_GL_GetProcAddress(#name))) { fprintf(stderr, "[gl] missing %s\n", #name); ok = 0; }
    GLFUNCS(LOAD)
#undef LOAD
    return ok;
}

// ---------------------------------------------------------------- EGL
#define DPY 1u
#define CFG 1u
#define SURF 2u
#define CTX 3u
static SDL_GLContext g_glctx;
static int g_current;
static u32 g_array_buf, g_elem_buf;          // bound buffer objects (client arrays when 0)

IMPL(eglGetDisplay) { RET(DPY); }
IMPL(eglInitialize) { if (ARG(1)) MWR4(ARG(1), 1); if (ARG(2)) MWR4(ARG(2), 4); RET(1); }
IMPL(eglTerminate) { RET(1); }
IMPL(eglBindAPI) { RET(1); }
IMPL(ret1) { RET(1); }
static void give_config(Ctx *c, u32 configs, u32 size, u32 num) {
    if (configs && size) MWR4(configs, CFG);
    if (num) MWR4(num, 1);
    RET(1);
}
IMPL(eglChooseConfig) {      // (dpy, attribs, configs, size, num)
    for (u32 a = ARG(1); a && MRD4(a) != 0x3038; a += 8)
        fprintf(stderr, "[egl] want %04x = %d\n", MRD4(a), (int)MRD4(a + 4));
    give_config(c, ARG(2), ARG(3), SARG(4));
}
IMPL(eglGetConfigs) { give_config(c, ARG(1), ARG(2), ARG(3)); }
IMPL(eglGetConfigAttrib) {   // (dpy, config, attribute, value*)
    u32 v = 0;
    switch (ARG(2)) {
    case 0x3020: v = 32; break;                           // BUFFER_SIZE
    case 0x3021: case 0x3022: case 0x3023: case 0x3024: v = 8; break;   // ALPHA/BLUE/GREEN/RED
    case 0x3025: v = 24; break;                           // DEPTH
    case 0x3026: v = 8; break;                            // STENCIL
    case 0x3028: v = 1; break;                            // CONFIG_ID
    case 0x302e: v = 1; break;                            // NATIVE_VISUAL_ID: WINDOW_FORMAT_RGBA_8888
    case 0x3033: v = 4; break;                            // SURFACE_TYPE: WINDOW
    case 0x3040: v = 4; break;                            // RENDERABLE_TYPE: ES2
    case 0x3042: v = 4; break;                            // CONFORMANT
    }
    if (ARG(3)) MWR4(ARG(3), v);
    RET(1);
}
IMPL(eglCreateWindowSurface) { RET(SURF); }
static void enable_gl_debug(void);
IMPL(eglCreateContext) {
    if (!g_glctx) {
        g_glctx = SDL_GL_CreateContext(platform_window());
        if (!g_glctx) { fprintf(stderr, "[egl] SDL_GL_CreateContext failed: %s\n", SDL_GetError()); RET(0); return; }
        if (!load_gl()) fprintf(stderr, "[egl] some GL functions are missing\n");
        fprintf(stderr, "[egl] context: %s / %s\n", p_glGetString(GL_RENDERER), p_glGetString(GL_VERSION));
        enable_gl_debug();
    }
    RET(CTX);
}
// ABGO_GL_DEBUG=1: ANGLE's KHR_debug messages (errors and warnings with the reason), each text once
typedef void (GL_APIENTRY *DebugProc)(GLenum, GLenum, GLuint, GLenum, GLsizei, const char *, const void *);
static void GL_APIENTRY on_gl_debug(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei len, const char *msg, const void *user) {
    (void)source; (void)id; (void)len; (void)user;
    static char seen[64][160]; static int nseen;
    for (int i = 0; i < nseen; i++) if (!strncmp(seen[i], msg, 159)) return;
    if (nseen < 64) snprintf(seen[nseen++], 160, "%s", msg);
    fprintf(stderr, "[gldebug] type %04x severity %04x: %s\n", type, severity, msg);
}
static void enable_gl_debug(void) {
    if (!ENV_ON("ABGO_GL_DEBUG")) return;
    void (GL_APIENTRY *cb)(DebugProc, const void *) = (void (GL_APIENTRY *)(DebugProc, const void *))SDL_GL_GetProcAddress("glDebugMessageCallbackKHR");
    if (!cb) { fprintf(stderr, "[gldebug] KHR_debug not available\n"); return; }
    p_glEnable(0x92E0);                       // GL_DEBUG_OUTPUT_KHR
    p_glEnable(0x8242);                       // GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR
    cb(on_gl_debug, NULL);
    fprintf(stderr, "[gldebug] enabled\n");
}

IMPL(eglMakeCurrent) {      // (dpy, draw, read, ctx)
    if (ARG(3) && g_glctx) { SDL_GL_MakeCurrent(platform_window(), g_glctx); g_current = 1; }
    else { SDL_GL_MakeCurrent(platform_window(), NULL); g_current = 0; }
    RET(1);
}
IMPL(eglGetCurrentContext) { RET(g_current ? CTX : 0); }
static int g_game_w, g_game_h;
IMPL(eglQuerySurface) {     // (dpy, surface, attribute, value*): the size at start-up (see window scaling)
    if (!g_game_w) SDL_GL_GetDrawableSize(platform_window(), &g_game_w, &g_game_h);
    int w = g_game_w, h = g_game_h;
    u32 v = ARG(2) == 0x3057 ? (u32)w : ARG(2) == 0x3056 ? (u32)h : 0;
    if (ARG(3)) MWR4(ARG(3), v);
    RET(1);
}
// ABGO_SCREENSHOT="300,1200": save those frames as screenshots/shot_<frame>.bmp (before the swap; F12 too)
static void maybe_screenshot(void) {
    static const char *spec; static int frame;
    if (!spec) { spec = getenv("ABGO_SCREENSHOT"); if (!spec) spec = ""; }
    frame++;
    { static int dump = -1; if (dump < 0) { const char *e = getenv("ABGO_DUMP_DEVCFG"); dump = e ? atoi(e) : 0; }
      if (dump && frame == dump) { void devcfg_dump(void); devcfg_dump(); } }
    int hit = platform_take_screenshot_request();
    if (!hit && !*spec) return;
    char want[16]; snprintf(want, sizeof want, "%d", frame);
    const char *q = spec;
    while (*q) { size_t n = strcspn(q, ","); if (n == strlen(want) && !strncmp(q, want, n)) hit = 1; q += n; if (*q) q++; }
    if (!hit) return;
    int w, h; SDL_GL_GetDrawableSize(platform_window(), &w, &h);
    unsigned char *px = malloc((size_t)w * h * 4);
    GLint fb = 0; p_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fb);
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    p_glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    p_glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fb);
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ABGR8888);
    for (int y = 0; y < h; y++) memcpy((unsigned char *)s->pixels + (size_t)y * s->pitch, px + (size_t)(h - 1 - y) * w * 4, (size_t)w * 4);
#ifdef __SWITCH__
    char name[64]; snprintf(name, sizeof name, "shot_%d.bmp", frame);
#else
    char name[64]; snprintf(name, sizeof name, "screenshots/shot_%d.bmp", frame);   /* next to abgo.exe */
    CreateDirectoryA("screenshots", NULL);
#endif
    SDL_SaveBMP(s, name);
    fprintf(stderr, "[gles] saved %s (%dx%d)\n", name, w, h);
    SDL_FreeSurface(s); free(px);
}

// ---------------------------------------------------------------- window scaling
// The engine sizes everything from the surface size it saw at start-up and never re-reads it, so after the
// window changes size (F11 fullscreen, resizing) the game keeps rendering at its first size. From then on
// "framebuffer 0" is an offscreen framebuffer of that size, drawn scaled (aspect kept, black bars) at each
// swap. Starting in fullscreen renders at the full desktop resolution directly.
                                                  // g_game_w/h: the surface size the game was given
static GLuint g_fbo, g_fbo_tex, g_fbo_ds, g_blit_prog, g_blit_vbo, g_blit_vao;
static GLuint g_bound_fb;                         // what the game bound (0 = its window)
typedef void (GL_APIENTRY *PFN_vao)(GLsizei, GLuint *);
typedef void (GL_APIENTRY *PFN_bindvao)(GLuint);
typedef GLboolean (GL_APIENTRY *PFN_isen)(GLenum);
typedef void (GL_APIENTRY *PFN_getb)(GLenum, GLboolean *);
static PFN_vao p_genvao; static PFN_bindvao p_bindvao; static PFN_isen p_isen; static PFN_getb p_getb;
static void (GL_APIENTRY *p_getiv)(GLenum, GLint *);

void gles_game_size(int *w, int *h) { *w = g_game_w; *h = g_game_h; }
// where the game image goes in a dw x dh drawable
void gles_present_rect(int dw, int dh, int *x, int *y, int *w, int *h) {
    if (!g_fbo || !g_game_w || !g_game_h) { *x = 0; *y = 0; *w = g_game_w ? g_game_w : dw; *h = g_game_h ? g_game_h : dh; return; }
    double s = (double)dw / g_game_w; if ((double)dh / g_game_h < s) s = (double)dh / g_game_h;
    *w = (int)(g_game_w * s + 0.5); *h = (int)(g_game_h * s + 0.5);
    *x = (dw - *w) / 2; *y = (dh - *h) / 2;
}
static int gl_helpers(void);
static GLuint blit_shader(GLenum type, const char *src) {
    GLuint sh = p_glCreateShader(type); p_glShaderSource(sh, 1, &src, NULL); p_glCompileShader(sh); return sh;
}
static int scaler_create(void) {
    if (!gl_helpers()) return 0;
    GLint tex0, rb0;
    p_getiv(GL_TEXTURE_BINDING_2D, &tex0); p_getiv(GL_RENDERBUFFER_BINDING, &rb0);
    p_glGenTextures(1, &g_fbo_tex); p_glBindTexture(GL_TEXTURE_2D, g_fbo_tex);
    p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, g_game_w, g_game_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    p_glGenRenderbuffers(1, &g_fbo_ds); p_glBindRenderbuffer(GL_RENDERBUFFER, g_fbo_ds);
    p_glRenderbufferStorage(GL_RENDERBUFFER, 0x88F0 /* DEPTH24_STENCIL8_OES */, g_game_w, g_game_h);
    p_glGenFramebuffers(1, &g_fbo); p_glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_fbo_tex, 0);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_fbo_ds);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_fbo_ds);
    p_glBindTexture(GL_TEXTURE_2D, (GLuint)tex0); p_glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)rb0);
    g_blit_prog = p_glCreateProgram();
    p_glAttachShader(g_blit_prog, blit_shader(GL_VERTEX_SHADER,
        "attribute vec2 p; varying vec2 t; void main() { t = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }"));
    p_glAttachShader(g_blit_prog, blit_shader(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec2 t; uniform sampler2D s; void main() { gl_FragColor = vec4(texture2D(s, t).rgb, 1.0); }"));
    p_glBindAttribLocation(g_blit_prog, 0, "p");
    p_glLinkProgram(g_blit_prog);
    GLint ab; p_getiv(GL_ARRAY_BUFFER_BINDING, &ab);
    static const float quad[8] = {-1, -1, 1, -1, -1, 1, 1, 1};
    p_genvao(1, &g_blit_vao); p_bindvao(g_blit_vao);
    p_glGenBuffers(1, &g_blit_vbo); p_glBindBuffer(GL_ARRAY_BUFFER, g_blit_vbo);
    p_glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    p_bindvao(0); p_glBindBuffer(GL_ARRAY_BUFFER, (GLuint)ab);
    fprintf(stderr, "[gles] window scaling on: game renders at %dx%d\n", g_game_w, g_game_h);
    return 1;
}
IMPL(glBindFramebuffer) {
    g_bound_fb = ARG(1);
    p_glBindFramebuffer(ARG(0), ARG(1) == 0 && g_fbo ? g_fbo : ARG(1));
}
// GL state that the port's own drawing (scaling, cursor) touches, saved and put back so that the engine's
// state cache stays right
typedef struct { GLint prog, tex, unit, ab, vp[4]; GLboolean mask[4], on[6]; GLfloat cc[4]; } SavedGL;
static const GLenum k_caps[6] = {GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_SCISSOR_TEST, GL_STENCIL_TEST, GL_DITHER};
static void gl_save(SavedGL *g) {
    p_getiv(GL_CURRENT_PROGRAM, &g->prog); p_getiv(GL_ACTIVE_TEXTURE, &g->unit); p_getiv(GL_ARRAY_BUFFER_BINDING, &g->ab);
    p_getiv(GL_VIEWPORT, g->vp); p_getb(GL_COLOR_WRITEMASK, g->mask);
    for (int i = 0; i < 6; i++) { g->on[i] = p_isen(k_caps[i]); if (g->on[i]) p_glDisable(k_caps[i]); }
    p_glActiveTexture(GL_TEXTURE0); p_getiv(GL_TEXTURE_BINDING_2D, &g->tex);
    p_glGetFloatv(GL_COLOR_CLEAR_VALUE, g->cc);
    p_glColorMask(1, 1, 1, 1);
}
static void gl_restore(SavedGL *g) {
    p_glBindTexture(GL_TEXTURE_2D, (GLuint)g->tex); p_glActiveTexture((GLenum)g->unit);
    p_glUseProgram((GLuint)g->prog); p_glBindBuffer(GL_ARRAY_BUFFER, (GLuint)g->ab);
    p_glViewport(g->vp[0], g->vp[1], g->vp[2], g->vp[3]); p_glColorMask(g->mask[0], g->mask[1], g->mask[2], g->mask[3]);
    p_glClearColor(g->cc[0], g->cc[1], g->cc[2], g->cc[3]);
    for (int i = 0; i < 6; i++) if (g->on[i]) p_glEnable(k_caps[i]);
    p_glBindFramebuffer(GL_FRAMEBUFFER, g_bound_fb == 0 && g_fbo ? g_fbo : g_bound_fb);
}
static int gl_helpers(void) {        // entry points the port's drawing needs (not part of the engine's set)
    static int state;                // 0 unknown, 1 ok, -1 missing
    if (state) return state > 0;
    p_genvao = (PFN_vao)SDL_GL_GetProcAddress("glGenVertexArraysOES");
    p_bindvao = (PFN_bindvao)SDL_GL_GetProcAddress("glBindVertexArrayOES");
    p_isen = (PFN_isen)SDL_GL_GetProcAddress("glIsEnabled");
    p_getb = (PFN_getb)SDL_GL_GetProcAddress("glGetBooleanv");
    p_getiv = p_glGetIntegerv;
    state = p_genvao && p_bindvao && p_isen && p_getb ? 1 : -1;
    if (state < 0) fprintf(stderr, "[gles] no VAO support: no scaling or cursor\n");
    return state > 0;
}

// The controller pointer where the system shows no mouse cursor (Switch): a ring drawn over the frame.
static GLuint g_cur_prog, g_cur_vao;
static void draw_cursor(int dw, int dh) {
    int x, y;
    if (!platform_cursor(&x, &y) || !gl_helpers()) return;
    if (!g_cur_prog) {
        g_cur_prog = p_glCreateProgram();
        p_glAttachShader(g_cur_prog, blit_shader(GL_VERTEX_SHADER,
            "uniform vec2 pos; uniform float size; void main() { gl_Position = vec4(pos, 0.0, 1.0); gl_PointSize = size; }"));
        p_glAttachShader(g_cur_prog, blit_shader(GL_FRAGMENT_SHADER,
            "precision mediump float; void main() { float d = length(gl_PointCoord - vec2(0.5));"
            " if (d > 0.5 || d < 0.22) discard;"
            " gl_FragColor = d > 0.42 || d < 0.3 ? vec4(0.0, 0.0, 0.0, 1.0) : vec4(1.0); }"));
        p_glLinkProgram(g_cur_prog);
        p_genvao(1, &g_cur_vao);             // empty: no attribute arrays are read
    }
    SavedGL st; gl_save(&st);
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    p_glViewport(0, 0, dw, dh);
    p_glUseProgram(g_cur_prog);
    p_glUniform2f(p_glGetUniformLocation(g_cur_prog, "pos"), 2.0f * (x + 0.5f) / dw - 1.0f, 1.0f - 2.0f * (y + 0.5f) / dh);
    p_glUniform1f(p_glGetUniformLocation(g_cur_prog, "size"), (float)(dh / 22 > 16 ? dh / 22 : 16));
    p_bindvao(g_cur_vao); p_glDrawArrays(GL_POINTS, 0, 1); p_bindvao(0);
    gl_restore(&st);
}

// FPS counter (R3 / F3, settings.ini show_fps=1): three seven-segment digits in the top-left corner, each a
// point sprite whose fragment shader lights the segments given as uniforms (placed from gl_FragCoord). Only the
// middle 70% of each square is drawn, so the squares can sit closer than their size without covering a digit. Drawn on the window, after scaling.
static GLuint g_fps_prog, g_fps_vao;
static void draw_fps(int dw, int dh) {
    int fps = platform_show_fps();
    if (fps < 0 || !gl_helpers()) return;
    if (!g_fps_prog) {
        g_fps_prog = p_glCreateProgram();
        p_glAttachShader(g_fps_prog, blit_shader(GL_VERTEX_SHADER,
            "uniform vec2 pos; uniform float size; void main() { gl_Position = vec4(pos, 0.0, 1.0); gl_PointSize = size; }"));
        p_glAttachShader(g_fps_prog, blit_shader(GL_FRAGMENT_SHADER,
            "precision mediump float; uniform vec4 s1; uniform vec3 s2; uniform vec3 box;\n"
            "float h(vec2 p, float y) { return step(0.22, p.x) * step(p.x, 0.78) * step(abs(p.y - y), 0.045); }\n"
            "float v(vec2 p, float x, float y0, float y1) { return step(abs(p.x - x), 0.055) * step(y0, p.y) * step(p.y, y1); }\n"
            "void main() { vec2 p = (gl_FragCoord.xy - box.xy) / box.z + 0.5; p.y = 1.0 - p.y;\n"
            " if (p.x < 0.15 || p.x > 0.85) discard;\n"
            " float on = s1.x * h(p, 0.12) + s1.y * v(p, 0.75, 0.12, 0.5) + s1.z * v(p, 0.75, 0.5, 0.88)\n"
            "  + s1.w * h(p, 0.88) + s2.x * v(p, 0.25, 0.5, 0.88) + s2.y * v(p, 0.25, 0.12, 0.5) + s2.z * h(p, 0.5);\n"
            " gl_FragColor = on > 0.5 ? vec4(1.0, 0.92, 0.2, 1.0) : vec4(0.0, 0.0, 0.0, 1.0); }"));
        p_glLinkProgram(g_fps_prog);
        p_genvao(1, &g_fps_vao);
    }
    static const unsigned char seg[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};   // gfedcba
    if (fps > 999) fps = 999;
    char txt[4]; snprintf(txt, sizeof txt, "%3d", fps);
    float size = (float)(dh / 20 > 14 ? dh / 20 : 14);
    SavedGL st; gl_save(&st);
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    p_glViewport(0, 0, dw, dh);
    p_glUseProgram(g_fps_prog);
    p_glUniform1f(p_glGetUniformLocation(g_fps_prog, "size"), size);
    GLint lb = p_glGetUniformLocation(g_fps_prog, "box"), lp = p_glGetUniformLocation(g_fps_prog, "pos"), l1 = p_glGetUniformLocation(g_fps_prog, "s1"), l2 = p_glGetUniformLocation(g_fps_prog, "s2");
    p_bindvao(g_fps_vao);
    for (int i = 0; i < 3; i++) {
        unsigned m = txt[i] == ' ' ? 0 : seg[txt[i] - '0'];
        // 0.7 apart: each digit's box is the middle 0.15..0.85 of its square
        float cx = size * (0.6f + 0.7f * i) + size * 0.2f, cy = size * 0.6f + size * 0.2f;
        p_glUniform2f(lp, 2.0f * cx / dw - 1.0f, 1.0f - 2.0f * cy / dh);
        GLfloat box[3] = {cx, (GLfloat)dh - cy, size};       // centre in window pixels (GL: y up), size
        p_glUniform3fv(lb, 1, box);
        GLfloat a[4] = {(GLfloat)(m & 1), (GLfloat)((m >> 1) & 1), (GLfloat)((m >> 2) & 1), (GLfloat)((m >> 3) & 1)};
        GLfloat b[3] = {(GLfloat)((m >> 4) & 1), (GLfloat)((m >> 5) & 1), (GLfloat)((m >> 6) & 1)};
        p_glUniform4fv(l1, 1, a); p_glUniform3fv(l2, 1, b);
        p_glDrawArrays(GL_POINTS, 0, 1);
    }
    p_bindvao(0);
    gl_restore(&st);
}

// called before each swap
static void scaler_present(void) {
    int dw, dh; SDL_GL_GetDrawableSize(platform_window(), &dw, &dh);
    if (!g_fbo) {
        if (!g_game_w || (dw == g_game_w && dh == g_game_h) || dw <= 0 || dh <= 0) { draw_cursor(dw, dh); draw_fps(dw, dh); return; }
        static int failed; if (failed) return;
        if (!scaler_create()) { failed = 1; return; }
        p_glBindFramebuffer(GL_FRAMEBUFFER, g_bound_fb == 0 ? g_fbo : g_bound_fb);
        return;                                   // this frame went to the window as before
    }
    SavedGL st; gl_save(&st);
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    p_glViewport(0, 0, dw, dh); p_glClearColor(0, 0, 0, 1); p_glClear(GL_COLOR_BUFFER_BIT);
    int x, y, w, h; gles_present_rect(dw, dh, &x, &y, &w, &h);
    p_glViewport(x, y, w, h);
    p_glUseProgram(g_blit_prog); p_glUniform1i(p_glGetUniformLocation(g_blit_prog, "s"), 0);
    p_glBindTexture(GL_TEXTURE_2D, g_fbo_tex);
    p_bindvao(g_blit_vao); p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); p_bindvao(0);
    gl_restore(&st);
    draw_cursor(dw, dh);
    draw_fps(dw, dh);
}

// ABGO_TRACE_HITCH=1: for every slow frame (over 40 ms), what it spent its time on; every 5 s, the averages.
// The GL calls that can stall (shader compile and link, texture and buffer uploads, draws: Mesa compiles a
// shader for the hardware at its first draw) are timed through wrappers bound over the plain ones.
enum { H_COMPILE, H_LINK, H_TEX, H_BUF, H_DRAW, H_N };
static const char *const k_hname[H_N] = {"compile", "link", "texture", "buffer", "draw"};
static u64 g_h_ns[H_N], g_h_bytes[H_N]; static u32 g_h_n[H_N];
static u64 hnow(void) { return host_mono_ns(); }
#define TIMED(slot, name, bytes) IMPL(name); static void timed_##name(Ctx *c) { \
    u64 b_ = (bytes), t_ = hnow(); imp_##name(c); g_h_ns[slot] += hnow() - t_; g_h_n[slot]++; g_h_bytes[slot] += b_; }
TIMED(H_COMPILE, glCompileShader, 0)
TIMED(H_LINK, glLinkProgram, 0)
// per texture format (internal format, or format | type << 16): total time, calls and pixels, printed every 5 s
static struct { u32 key; u32 n; u64 ns, px; } g_tf[32]; static int g_ntf;
static void tf_note(u32 key, u64 ns, u64 px) {
    int i = 0; while (i < g_ntf && g_tf[i].key != key) i++;
    if (i == g_ntf) { if (g_ntf == 32) return; g_tf[g_ntf++].key = key; }
    g_tf[i].n++; g_tf[i].ns += ns; g_tf[i].px += px;
}
#define TIMED_TEX(name, key, w, h, bytes) IMPL(name); static void timed_##name(Ctx *c) { \
    u32 k_ = (key); u64 px_ = (u64)(w) * (u64)(h), b_ = (bytes), t_ = hnow(); imp_##name(c); u64 d_ = hnow() - t_; \
    g_h_ns[H_TEX] += d_; g_h_n[H_TEX]++; g_h_bytes[H_TEX] += b_; tf_note(k_, d_, px_); }
TIMED_TEX(glTexImage2D, ARG(2) | (u32)SARG(7) << 16, ARG(3), SARG(4), 0)
TIMED_TEX(glTexSubImage2D, (u32)SARG(6) | (u32)SARG(7) << 16 | 0x80000000u, SARG(4), SARG(5), 0)
TIMED_TEX(glCompressedTexImage2D, ARG(2), ARG(3), SARG(4), (u64)SARG(6))
TIMED_TEX(glCompressedTexSubImage2D, (u32)SARG(6) | 0x80000000u, SARG(4), SARG(5), (u64)SARG(7))
TIMED(H_BUF, glBufferData, ARG(1))
TIMED(H_DRAW, glDrawElements, 0)
TIMED(H_DRAW, glDrawArrays, 0)
void posix_disk_stats(u64 *ns, u64 *bytes);       // posix.c: time and bytes of file reads so far
static u64 g_conv_ns;                            // time spent converting texels (texconv)
static void hitch_frame(u64 game_ns, u64 swap_ns) {
    static u64 last_disk_ns, last_disk_b, acc_game, acc_swap, acc_draw, acc_draws, frames, since;
    u64 dns, db; posix_disk_stats(&dns, &db);
    u64 d_ns = dns - last_disk_ns, d_b = db - last_disk_b; last_disk_ns = dns; last_disk_b = db;
    u64 total = game_ns + swap_ns;
    int f = platform_frame_count();
    if (total > 40000000ull && f > 60) {
        char line[512]; int n = snprintf(line, sizeof line, "[hitch] frame %d: %llu ms (game %llu, swap %llu)", f,
            (unsigned long long)(total / 1000000), (unsigned long long)(game_ns / 1000000), (unsigned long long)(swap_ns / 1000000));
        for (int i = 0; i < H_N; i++)
            if (g_h_n[i] && (g_h_ns[i] > 1000000 || i == H_DRAW))
                n += snprintf(line + n, sizeof line - (size_t)n, " | %s %u: %.1f ms%s", k_hname[i], g_h_n[i], g_h_ns[i] / 1e6,
                              g_h_bytes[i] ? "" : "");
        if (g_h_bytes[H_TEX] >> 10) n += snprintf(line + n, sizeof line - (size_t)n, " | texture data %llu KB", (unsigned long long)(g_h_bytes[H_TEX] >> 10));
        if (d_b) n += snprintf(line + n, sizeof line - (size_t)n, " | disk %llu KB: %.1f ms", (unsigned long long)(d_b >> 10), d_ns / 1e6);
        fprintf(stderr, "%s\n", line);
    }
    acc_game += game_ns; acc_swap += swap_ns; acc_draw += g_h_ns[H_DRAW]; acc_draws += g_h_n[H_DRAW]; frames++;
    u64 now = hnow();
    if (!since) since = now;
    if (now - since > 5000000000ull && frames) {
        fprintf(stderr, "[hitch] average over %llu frames: game %.1f ms, swap %.1f ms, draws %llu taking %.1f ms\n", (unsigned long long)frames,
                acc_game / 1e6 / frames, acc_swap / 1e6 / frames, (unsigned long long)(acc_draws / frames), acc_draw / 1e6 / frames);
        for (int i = 0; i < g_ntf; i++)
            if (g_tf[i].n) fprintf(stderr, "[hitch]   texture format %08x: %u uploads, %llu Kpixels, %.1f ms\n", g_tf[i].key, g_tf[i].n,
                                   (unsigned long long)(g_tf[i].px >> 10), g_tf[i].ns / 1e6);
        if (g_conv_ns) fprintf(stderr, "[hitch]   of which converting texels: %.1f ms\n", g_conv_ns / 1e6);
        { void rt_import_time_report(u64, u64); rt_import_time_report(frames, now - since); }
#ifdef _WIN32
        {   // the whole process (all threads), per frame: what the console's cores would have to run
            static u64 last_cpu;
            FILETIME cr, ex, k, u; GetProcessTimes(GetCurrentProcess(), &cr, &ex, &k, &u);
            u64 cpu = (((u64)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((u64)u.dwHighDateTime << 32 | u.dwLowDateTime)) * 100;
            if (last_cpu) fprintf(stderr, "[hitch]   process CPU per frame: %.2f ms (%.0f%% of one core)\n",
                                  (cpu - last_cpu) / 1e6 / frames, 100.0 * (cpu - last_cpu) / (now - since));
            last_cpu = cpu;
        }
#endif
        g_conv_ns = 0;
        memset(g_tf, 0, sizeof g_tf); g_ntf = 0;
        acc_game = acc_swap = acc_draw = acc_draws = frames = 0; since = now;
    }
    memset(g_h_ns, 0, sizeof g_h_ns); memset(g_h_n, 0, sizeof g_h_n); memset(g_h_bytes, 0, sizeof g_h_bytes);
}

static u64 swap_now(void) { return (u64)SDL_GetPerformanceCounter() * 1000000ull / SDL_GetPerformanceFrequency(); }
IMPL(eglSwapBuffers) {
    static int trace = -1; static u64 t_frame, t_swap, t_gil, t_last, n;   // ABGO_TRACE_SWAP: where frame time goes (us)
    if (trace < 0) trace = getenv("ABGO_TRACE_SWAP") != NULL;
    int hitch = ENV_ON("ABGO_TRACE_HITCH");
    static u64 h_last; u64 h0 = hitch ? hnow() : 0;
    u64 t0 = trace ? swap_now() : 0;
    scaler_present();
    maybe_screenshot();
    rt_gil_release();                         // vsync wait: let other guest threads run
    u64 t1 = trace ? swap_now() : 0, h1 = hitch ? hnow() : 0;
    SDL_GL_SwapWindow(platform_window());
    platform_limit_frame();
    u64 t2 = trace ? swap_now() : 0, h2 = hitch ? hnow() : 0;
    rt_gil_acquire();
    platform_frame();
    if (hitch) { if (h_last) hitch_frame(h1 - h_last, h2 - h1); h_last = h2; (void)h0; }
    if (trace) {
        u64 t3 = swap_now();
        if (t_last) { t_frame += t0 - t_last; t_swap += t2 - t1; t_gil += t3 - t2; n++; }
        t_last = t3;
        if (n == 120) { fprintf(stderr, "[swap] per frame: game %llu us, swap %llu us, GIL wait %llu us\n", (unsigned long long)(t_frame / n), (unsigned long long)(t_swap / n), (unsigned long long)(t_gil / n)); t_frame = t_swap = t_gil = n = 0; }
    }
    RET(1);
}
IMPL(eglSwapInterval) {     // the port paces frames itself (settings.ini fps=): no vsync wait on top
#ifdef __SWITCH__
    static int done; if (!done) { done = 1; SDL_GL_SetSwapInterval(1); }   // vsync: 60 fps on the console
#else
    static int done; if (!done) { done = 1; SDL_GL_SetSwapInterval(0); }
#endif
    RET(1);
}
static u32 g_eglstr[4];
IMPL(eglQueryString) {
    static const char *s[4] = {"ABGo port (SDL2)", "1.4", "", "OpenGL_ES"};
    int i = ARG(1) == 0x3053 ? 0 : ARG(1) == 0x3054 ? 1 : ARG(1) == 0x3055 ? 2 : 3;
    if (!g_eglstr[i]) g_eglstr[i] = g_strdup_host(s[i]);
    RET(g_eglstr[i]);
}
IMPL(eglGetProcAddress) { fprintf(stderr, "[egl] eglGetProcAddress(%s) -> NULL\n", gs(ARG(0))); RET(0); }

// ---------------------------------------------------------------- GL wrappers
// straight forwards (integer arguments only)
#define F0(name) IMPL(name) { p_##name(); }
#define F1(name) IMPL(name) { p_##name(ARG(0)); }
#define F2(name) IMPL(name) { p_##name(ARG(0), ARG(1)); }
#define F3(name) IMPL(name) { p_##name(ARG(0), ARG(1), ARG(2)); }
#define F4(name) IMPL(name) { p_##name(ARG(0), ARG(1), ARG(2), ARG(3)); }
F2(glAttachShader) F2(glBindRenderbuffer)
F1(glBlendEquation) F2(glBlendFunc) F1(glClearStencil) F4(glColorMask)
F1(glDeleteProgram) F1(glDeleteShader) F1(glDepthFunc) F1(glDepthMask) F1(glDisable) F1(glDisableVertexAttribArray)
F1(glEnable) F1(glEnableVertexAttribArray) F0(glFinish) F0(glFlush) F4(glFramebufferRenderbuffer)
F1(glFrontFace) F1(glGenerateMipmap) F4(glRenderbufferStorage) F4(glScissor)
F3(glStencilFunc) F1(glStencilMask) F3(glStencilOp) F3(glTexParameteri) F2(glUniform1i)
F1(glValidateProgram) F4(glViewport)
IMPL(glCreateProgram) { RET(p_glCreateProgram()); }
IMPL(glCreateShader) { RET(p_glCreateShader(ARG(0))); }
IMPL(glClearColor) { p_glClearColor(FARG(0), FARG(1), FARG(2), FARG(3)); }
IMPL(glClearDepthf) { p_glClearDepthf(FARG(0)); }
IMPL(glTexParameterf) { p_glTexParameterf(ARG(0), ARG(1), FARG(2)); }
IMPL(glBindBuffer) {
    if (ARG(0) == GL_ARRAY_BUFFER) g_array_buf = ARG(1);
    else if (ARG(0) == GL_ELEMENT_ARRAY_BUFFER) g_elem_buf = ARG(1);
    p_glBindBuffer(ARG(0), ARG(1));
}
IMPL(glDeleteBuffers) {
    for (u32 i = 0; i < ARG(0); i++) {
        u32 b = MRD4(ARG(1) + 4 * i);
        if (b == g_array_buf) g_array_buf = 0;
        if (b == g_elem_buf) g_elem_buf = 0;
    }
    p_glDeleteBuffers(ARG(0), gp(ARG(1)));
}
IMPL(glBindAttribLocation) { p_glBindAttribLocation(ARG(0), ARG(1), gs(ARG(2))); }
IMPL(glBufferData) {
    if (ENV_ON("ABGO_DUMP_VB") && ARG(0) == GL_ARRAY_BUFFER && ARG(2) && ARG(1) >= 4096 && ARG(1) != 16368) {   // raw dumps of a few vertex buffers
        static int n;
        if (n < 8) {
            char name[64]; snprintf(name, sizeof name, "build/vb_%d_%u.bin", n++, ARG(1));
            FILE *f = fopen(name, "wb"); if (f) { fwrite(gp(ARG(2)), 1, ARG(1), f); fclose(f); }
        }
    }
    p_glBufferData(ARG(0), (GLsizeiptr)ARG(1), gp(ARG(2)), ARG(3));
}
// ABGO_TRACE_TEX=1: log texture uploads (format, size, GL error)
static int trace_tex(void) { static int t = -1; if (t < 0) t = getenv("ABGO_TRACE_TEX") != NULL; return t; }
static void tex_log(const char *what, u32 fmt, u32 type, int w, int h, int level) {
    if (!trace_tex()) return;
    GLenum e = p_glGetError();
    fprintf(stderr, "[tex] %s fmt=%04x type=%04x %dx%d level %d%s%x\n", what, fmt, type, w, h, level,
            e ? " ERROR " : "", e);
}
// Texture bookkeeping for ABGO_TRACE_TEX: which texture each unit has, which textures got data.
static u32 g_unit, g_bound[16];
static unsigned char g_has_data[65536];
IMPL(glActiveTexture) { g_unit = (ARG(0) - GL_TEXTURE0) & 15; p_glActiveTexture(ARG(0)); }
IMPL(glBindTexture) { if (ARG(0) == GL_TEXTURE_2D) g_bound[g_unit] = ARG(1); p_glBindTexture(ARG(0), ARG(1)); }
static u32 g_tex_fmt[65536]; static u16 g_tex_w[65536], g_tex_h[65536];
static void note_upload(int level) { if (level == 0 && g_bound[g_unit] < 65536) g_has_data[g_bound[g_unit]] = 1; }
static void note_upload_info(u32 fmt, int w, int h, int level) {
    u32 t = g_bound[g_unit];
    if (level == 0 && t < 65536) { g_tex_fmt[t] = fmt; g_tex_w[t] = (u16)w; g_tex_h[t] = (u16)h; }
}
static u32 g_program;
static void check_draw(void) {
    if (!trace_tex()) return;
    {   // which textures each program draws with (first 60 distinct pairs)
        static u32 pairs[60][2]; static int np;
        u32 t = g_bound[0]; int found = 0;
        for (int i = 0; i < np; i++) if (pairs[i][0] == g_program && pairs[i][1] == t) found = 1;
        if (!found && np < 60) {
            pairs[np][0] = g_program; pairs[np][1] = t; np++;
            fprintf(stderr, "[tex] program %u draws with texture %u (fmt %04x %ux%u)\n", g_program, t,
                    t < 65536 ? g_tex_fmt[t] : 0, t < 65536 ? g_tex_w[t] : 0, t < 65536 ? g_tex_h[t] : 0);
        }
    }
    static int reported;
    for (int u = 0; u < 8; u++) {
        u32 t = g_bound[u];
        if (t && t < 65536 && !g_has_data[t] && reported < 40) {
            reported++;
            fprintf(stderr, "[tex] draw samples texture %u (unit %d) that never got data\n", t, u);
        }
    }
}
// The first draw after a swap waits for a free frame buffer (on the Switch: the vsync wait, ~14 ms a
// frame). Only this thread uses GL and a clear reads no game memory: wait without the engine lock, so the
// game's other threads (loading) run meanwhile.
IMPL(glClear) { rt_gil_release(); p_glClear(ARG(0)); rt_gil_acquire(); }
IMPL(glDrawArrays) { check_draw(); p_glDrawArrays(ARG(0), ARG(1), ARG(2)); }

// ETC1 is a subset of ETC2 RGB8 (same bits): ANGLE on D3D11 takes ETC2 (ES 3.0 core) but not the
// GLES2 ETC1 extension enum.
#define GL_ETC1_RGB8_OES 0x8D64
#define GL_COMPRESSED_RGB8_ETC2 0x9274
static GLenum map_compressed(GLenum f) { return f == GL_ETC1_RGB8_OES ? GL_COMPRESSED_RGB8_ETC2 : f; }
// ETC1 (and on request 16-bit RGBA) as plain RGBA8 (texconv.c), where the driver would convert them texel by
// texel on the CPU: the Switch (Mesa on nouveau). ETC1 costs no memory (the driver keeps it as RGBA8 too);
// 16-bit RGBA doubles in size, so it is only converted with ABGO_TEXCONV=all. ABGO_TEXCONV=0 turns it all
// off on the Switch, =1 (ETC1) or =all turns it on elsewhere.
static int texconv_level(void) {       // 0 off, 1 ETC1, 2 ETC1 and 16-bit
    static int lv = -1;
    if (lv < 0) {
        const char *e = getenv("ABGO_TEXCONV");
        if (e && !strcmp(e, "all")) lv = 2;
        else if (e) lv = e[0] != '0';
        else {
#ifdef __SWITCH__
            lv = 1;
#else
            lv = 0;
#endif
        }
    }
    return lv;
}
static int texconv_on(void) { return texconv_level() >= 1; }
static GLint g_unpack_align = 4;
IMPL(glPixelStorei) { if (ARG(0) == GL_UNPACK_ALIGNMENT) g_unpack_align = (GLint)ARG(1); p_glPixelStorei(ARG(0), (GLint)ARG(1)); }
static void *conv_buf(size_t n) {                // scratch for converted texels (GL runs on one thread)
    static void *buf; static size_t cap;
    if (n > cap) { free(buf); cap = n + (n >> 2); buf = malloc(cap); }
    return buf;
}
// RGBA8 rows are a multiple of 4 bytes: upload them with alignment 4 whatever the game set
#define WITH_ALIGN4(call) do { if (g_unpack_align != 4) p_glPixelStorei(GL_UNPACK_ALIGNMENT, 4); call; \
    if (g_unpack_align != 4) p_glPixelStorei(GL_UNPACK_ALIGNMENT, g_unpack_align); } while (0)
static const void *conv16(GLenum fmt, GLenum type, int w, int h, const void *src, GLenum *out_type) {
    if (texconv_level() < 2 || fmt != GL_RGBA || (type != 0x8033 && type != 0x8034) || w <= 0 || h <= 0) return NULL;
    *out_type = GL_UNSIGNED_BYTE;
    if (!src) return conv_buf(1);                // storage only: allocate it as RGBA8 too
    int a = g_unpack_align > 0 ? g_unpack_align : 4, stride = (w * 2 + a - 1) / a * a;
    void *d = conv_buf((size_t)w * (size_t)h * 4);
    u64 t0 = host_mono_ns();
    rgba16_to_rgba8(src, w, h, stride, type == 0x8034, d);
    g_conv_ns += host_mono_ns() - t0;
    return d;
}
IMPL(glCompressedTexImage2D) {
    if (ARG(2) == GL_ETC1_RGB8_OES && texconv_on()) {
        int w = (int)ARG(3), h = (int)SARG(4);
        void *d = w > 0 && h > 0 && (size_t)SARG(6) >= etc1_size(w, h) ? conv_buf((size_t)w * (size_t)h * 4) : NULL;
        if (d) {
            u64 t0 = host_mono_ns();
            etc1_to_rgba8(gp(SARG(7)), w, h, d);
            g_conv_ns += host_mono_ns() - t0;
            WITH_ALIGN4(p_glTexImage2D(ARG(0), ARG(1), GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, d));
            note_upload((int)ARG(1));
            note_upload_info(ARG(2), w, h, (int)ARG(1));
            return;
        }
    }
    p_glCompressedTexImage2D(ARG(0), ARG(1), map_compressed(ARG(2)), ARG(3), SARG(4), SARG(5), SARG(6), gp(SARG(7)));
    note_upload((int)ARG(1));
    note_upload_info(ARG(2), (int)ARG(3), (int)SARG(4), (int)ARG(1));
    if (trace_tex() && ARG(1) == 0 && SARG(4) >= 256) {        // keep a few for offline inspection
        static int dumped;
        if (dumped < 6) {
            char name[64]; snprintf(name, sizeof name, "build/tex_%d_%04x_%ux%d.bin", dumped++, ARG(2), ARG(3), (int)SARG(4));
            FILE *f = fopen(name, "wb"); if (f) { fwrite(gp(SARG(7)), 1, (size_t)SARG(6), f); fclose(f); }
        }
    }
    tex_log("compressed", ARG(2), 0, (int)ARG(3), (int)SARG(4), (int)ARG(1));
}
IMPL(glCompressedTexSubImage2D) {
    if (SARG(6) == GL_ETC1_RGB8_OES && texconv_on() && SARG(4) > 0 && SARG(5) > 0 && (size_t)SARG(7) >= etc1_size(SARG(4), SARG(5))) {
        void *d = conv_buf((size_t)SARG(4) * (size_t)SARG(5) * 4);
        etc1_to_rgba8(gp(SARG(8)), SARG(4), SARG(5), d);
        WITH_ALIGN4(p_glTexSubImage2D(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4), SARG(5), GL_RGBA, GL_UNSIGNED_BYTE, d));
        return;
    }
    p_glCompressedTexSubImage2D(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4), SARG(5), map_compressed(SARG(6)), SARG(7), gp(SARG(8))); }
IMPL(glCopyTexImage2D) { p_glCopyTexImage2D(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4), SARG(5), SARG(6), SARG(7)); }
IMPL(glDeleteFramebuffers) { p_glDeleteFramebuffers(ARG(0), gp(ARG(1))); }
IMPL(glDeleteRenderbuffers) { p_glDeleteRenderbuffers(ARG(0), gp(ARG(1))); }
IMPL(glDeleteTextures) { p_glDeleteTextures(ARG(0), gp(ARG(1))); }
static void check_draw(void);
IMPL(glDrawElements) { check_draw(); p_glDrawElements(ARG(0), ARG(1), ARG(2), g_elem_buf ? (void *)(uintptr_t)ARG(3) : gp(ARG(3))); }
IMPL(glFramebufferTexture2D) { p_glFramebufferTexture2D(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4)); }
IMPL(glGenBuffers) { p_glGenBuffers(ARG(0), gp(ARG(1))); }
IMPL(glGenFramebuffers) { p_glGenFramebuffers(ARG(0), gp(ARG(1))); }
IMPL(glGenRenderbuffers) { p_glGenRenderbuffers(ARG(0), gp(ARG(1))); }
IMPL(glGenTextures) { p_glGenTextures(ARG(0), gp(ARG(1))); }
IMPL(glGetFloatv) { p_glGetFloatv(ARG(0), gp(ARG(1))); }
IMPL(glGetProgramInfoLog) { p_glGetProgramInfoLog(ARG(0), ARG(1), gp(ARG(2)), gp(ARG(3))); }
IMPL(glGetProgramiv) { p_glGetProgramiv(ARG(0), ARG(1), gp(ARG(2))); }
IMPL(glGetShaderInfoLog) { p_glGetShaderInfoLog(ARG(0), ARG(1), gp(ARG(2)), gp(ARG(3))); }
IMPL(glGetShaderiv) { p_glGetShaderiv(ARG(0), ARG(1), gp(ARG(2))); }
IMPL(glGetTexParameteriv) { p_glGetTexParameteriv(ARG(0), ARG(1), gp(ARG(2))); }
// ABGO_TRACE_UNIFORMS=name: log the values set for uniforms whose name contains it (first 20)
typedef struct { u32 prog; GLint loc; char name[48]; } UniName;
static UniName g_uninames[4096]; static int g_nuninames;
static const char *trace_uni(void) { static const char *t; if (!t) { t = getenv("ABGO_TRACE_UNIFORMS"); if (!t) t = ""; } return t; }
static const char *uni_name(GLint loc) {
    for (int i = 0; i < g_nuninames; i++) if (g_uninames[i].prog == g_program && g_uninames[i].loc == loc) return g_uninames[i].name;
    return NULL;
}
IMPL(glUseProgram) { g_program = ARG(0); p_glUseProgram(ARG(0)); }
IMPL(glGetUniformLocation) {
    GLint loc = p_glGetUniformLocation(ARG(0), gs(ARG(1)));
    if (*trace_uni() && g_nuninames < 4096) {
        UniName *u = &g_uninames[g_nuninames++];
        u->prog = ARG(0); u->loc = loc; snprintf(u->name, sizeof u->name, "%s", gs(ARG(1)));
    }
    RET(loc);
}
IMPL(glReadPixels) { p_glReadPixels(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4), SARG(5), gp(SARG(6))); }
IMPL(glTexImage2D) {
    GLenum t8; const void *cv = conv16(SARG(6), SARG(7), (int)ARG(3), (int)SARG(4), SARG(8) ? gp(SARG(8)) : NULL, &t8);
    if (cv) WITH_ALIGN4(p_glTexImage2D(ARG(0), ARG(1), GL_RGBA, ARG(3), SARG(4), SARG(5), GL_RGBA, t8, SARG(8) ? cv : NULL));
    else p_glTexImage2D(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4), SARG(5), SARG(6), SARG(7), gp(SARG(8)));
    note_upload((int)ARG(1));
    note_upload_info(SARG(6) == 0x8363 ? 0x8363 : ARG(2) | (SARG(7) == 0x8033 ? 0x40000 : SARG(7) == 0x8034 ? 0x50000 : 0), (int)ARG(3), (int)SARG(4), (int)ARG(1));
    tex_log("plain", ARG(2), SARG(7), (int)ARG(3), (int)SARG(4), (int)ARG(1));
}
IMPL(glTexSubImage2D) {
    if (ENV_ON("ABGO_TRACE_SUBTEX")) fprintf(stderr, "[subtex] frame %d tex %u level %u at %d,%d size %dx%d fmt %04x type %04x lr %08x\n", platform_frame_count(),
        g_bound[g_unit], ARG(1), (int)ARG(2), (int)ARG(3), (int)SARG(4), (int)SARG(5), SARG(6), SARG(7), R(c, 14));
    GLenum t8; const void *cv = conv16(SARG(6), SARG(7), SARG(4), SARG(5), SARG(8) ? gp(SARG(8)) : NULL, &t8);
    if (cv && SARG(8)) WITH_ALIGN4(p_glTexSubImage2D(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4), SARG(5), GL_RGBA, t8, cv));
    else p_glTexSubImage2D(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4), SARG(5), SARG(6), SARG(7), gp(SARG(8))); }
IMPL(glUniform3fv) { p_glUniform3fv(ARG(0), ARG(1), gp(ARG(2))); }
IMPL(glUniform4fv) {
    const float *v = gp(ARG(2));
    if (*trace_uni()) {
        static int logged;
        const char *n = uni_name((GLint)ARG(0));
        if (n && strstr(n, trace_uni()) && logged < 20) {
            logged++;
            fprintf(stderr, "[uniform] prog %u %s = %g %g %g %g\n", g_program, n, v[0], v[1], v[2], v[3]);
        }
    }
    p_glUniform4fv(ARG(0), ARG(1), v);
}
IMPL(glUniformMatrix4fv) { p_glUniformMatrix4fv(ARG(0), ARG(1), ARG(2), gp(ARG(3))); }
IMPL(glVertexAttribPointer) {
    u32 ptr = SARG(5);
    if (ENV_ON("ABGO_TRACE_ATTRIBS")) {          // distinct (index, size, type, normalized, stride) combinations
        static u32 seen[256]; static int n;
        u32 key = ARG(0) | ARG(1) << 4 | (ARG(2) & 0xffff) << 8 | (ARG(3) & 1) << 24 | (SARG(4) & 0x7f) << 25;
        int found = 0; for (int i = 0; i < n; i++) if (seen[i] == key) found = 1;
        if (!found && n < 256) {
            seen[n++] = key;
            fprintf(stderr, "[attrib] index %u size %u type %04x norm %u stride %d offset %u (buffer %u)\n", ARG(0), ARG(1), ARG(2), ARG(3), (int)SARG(4), ptr, g_array_buf);
        }
    }
    p_glVertexAttribPointer(ARG(0), ARG(1), ARG(2), ARG(3), SARG(4), g_array_buf ? (void *)(uintptr_t)ptr : gp(ptr));
}
// compile and link failures are always reported (the game only logs them in debug builds)
IMPL(glCompileShader) {
    p_glCompileShader(ARG(0));
    GLint ok = 0; p_glGetShaderiv(ARG(0), GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = ""; p_glGetShaderInfoLog(ARG(0), sizeof log, NULL, log);
        fprintf(stderr, "[gl] shader %u failed to compile:\n%s\n", ARG(0), log);
    }
}
IMPL(glLinkProgram) {
    p_glLinkProgram(ARG(0));
    GLint ok = 0; p_glGetProgramiv(ARG(0), GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = ""; p_glGetProgramInfoLog(ARG(0), sizeof log, NULL, log);
        fprintf(stderr, "[gl] program %u failed to link:\n%s\n", ARG(0), log);
    }
}
IMPL(glShaderSource) {      // (shader, count, const char **strings, const int *lengths)
    u32 n = ARG(1);
    const GLchar **src = calloc(n ? n : 1, sizeof *src);
    GLint *len = ARG(3) ? calloc(n ? n : 1, sizeof *len) : NULL;
    for (u32 i = 0; i < n; i++) {
        src[i] = gs(MRD4(ARG(2) + 4 * i));
        if (len) len[i] = (GLint)MRD4(ARG(3) + 4 * i);
    }
    if (ENV_ON("ABGO_DUMP_SHADERS")) for (u32 i = 0; i < n; i++) fprintf(stderr, "[gl] shader %u part %u:\n%s\n", ARG(0), i, src[i]);
    p_glShaderSource(ARG(0), (GLsizei)n, src, len);
    free(src); free(len);
}
// Report a GLES2 device: the version as 2.0, and only extensions that need no extra entry points
// (the engine would otherwise ask eglGetProcAddress for VAO/mapbuffer/marker functions).
static const char *const k_ext_whitelist[] = {
    "GL_OES_depth_texture", "GL_OES_packed_depth_stencil", "GL_EXT_packed_depth_stencil", "GL_OES_depth24",
    "GL_OES_rgb8_rgba8", "GL_OES_standard_derivatives", "GL_OES_element_index_uint", "GL_OES_texture_npot",
    "GL_EXT_texture_filter_anisotropic", "GL_OES_texture_half_float", "GL_OES_texture_float",
    "GL_EXT_texture_format_BGRA8888", NULL};
// Texture compression: the game's packs carry each texture for four GPU families (.xgt_dxt/_etc/_atc/_pvr),
// and the engine picks by the extensions reported. DXT when the driver has it (ANGLE, and Mesa on the Switch):
// the GPU reads it directly, where ETC1 is decoded on the CPU by the driver, slowly on the console. Textures
// that only exist as ETC1 are still uploaded as such (texconv.c decodes them on the Switch).
// ABGO_TEX_FORMATS=etc1 or =dxt forces one.
static char *filter_extensions(const char *all) {
    char *out = calloc(1, strlen(all) + 256);
    const char *fmt = getenv("ABGO_TEX_FORMATS");
    int dxt = fmt ? !strcmp(fmt, "dxt") : strstr(all, "texture_compression_s3tc") || strstr(all, "texture_compression_dxt1");
    if (dxt)
        strcat(out, "GL_EXT_texture_compression_dxt1 GL_EXT_texture_compression_s3tc GL_ANGLE_texture_compression_dxt3 GL_ANGLE_texture_compression_dxt5 ");
    else
        strcat(out, "GL_OES_compressed_ETC1_RGB8_texture ");
    fprintf(stderr, "[gl] textures: %s (the driver %s DXT)\n", dxt ? "DXT" : "ETC1",
            strstr(all, "texture_compression_s3tc") || strstr(all, "texture_compression_dxt1") ? "has" : "lacks");
    const char *p = all;
    while (*p) {
        while (*p == ' ') p++;
        const char *e = p; while (*e && *e != ' ') e++;
        for (int i = 0; k_ext_whitelist[i]; i++)
            if (strlen(k_ext_whitelist[i]) == (size_t)(e - p) && !strncmp(p, k_ext_whitelist[i], (size_t)(e - p))) {
                strncat(out, p, (size_t)(e - p)); strcat(out, " "); break;
            }
        p = e;
    }
    return out;
}
static u32 g_glstr[8];
IMPL(glGetString) {
    int i = ARG(0) - GL_VENDOR;     // VENDOR, RENDERER, VERSION, EXTENSIONS are 0x1f00..0x1f03
    if (ARG(0) == GL_SHADING_LANGUAGE_VERSION) i = 4;
    if (i < 0 || i > 4) { RET(0); return; }
    if (!g_glstr[i]) {
        const char *s = (const char *)p_glGetString(ARG(0));
        char *mine = NULL;
        if (ARG(0) == GL_EXTENSIONS) s = mine = filter_extensions(s ? s : "");
        else if (ARG(0) == GL_VERSION) s = "OpenGL ES 2.0 (ABGo port on ANGLE)";
        else if (ARG(0) == GL_SHADING_LANGUAGE_VERSION) s = "OpenGL ES GLSL ES 1.00";
        g_glstr[i] = g_strdup_host(s ? s : "");
        fprintf(stderr, "[gl] glGetString(%04x) = %.300s\n", ARG(0), s ? s : "(null)");
        free(mine);
    }
    RET(g_glstr[i]);
}

void gles_init(void) {
#define B(name) rt_bind_import(#name, imp_##name);
    B(eglGetDisplay) B(eglInitialize) B(eglTerminate) B(eglBindAPI) B(eglChooseConfig) B(eglGetConfigs)
    B(eglGetConfigAttrib) B(eglCreateWindowSurface) B(eglCreateContext) B(eglMakeCurrent) B(eglGetCurrentContext)
    B(eglQuerySurface) B(eglSwapBuffers) B(eglSwapInterval) B(eglQueryString) B(eglGetProcAddress)
    rt_bind_import("eglDestroyContext", imp_ret1); rt_bind_import("eglDestroySurface", imp_ret1);
    rt_bind_import("eglSurfaceAttrib", imp_ret1);
    B(glActiveTexture) B(glAttachShader) B(glBindAttribLocation) B(glBindBuffer) B(glBindFramebuffer)
    B(glBindRenderbuffer) B(glBindTexture) B(glBlendEquation) B(glBlendFunc) B(glBufferData) B(glClear)
    B(glClearColor) B(glClearDepthf) B(glClearStencil) B(glColorMask) B(glCompileShader) B(glCompressedTexImage2D)
    B(glCompressedTexSubImage2D) B(glCopyTexImage2D) B(glCreateProgram) B(glCreateShader) B(glDeleteBuffers)
    B(glDeleteFramebuffers) B(glDeleteProgram) B(glDeleteRenderbuffers) B(glDeleteShader) B(glDeleteTextures)
    B(glDepthFunc) B(glDepthMask) B(glDisable) B(glDisableVertexAttribArray) B(glDrawArrays) B(glDrawElements)
    B(glEnable) B(glEnableVertexAttribArray) B(glFinish) B(glFlush) B(glFramebufferRenderbuffer)
    B(glFramebufferTexture2D) B(glFrontFace) B(glGenBuffers) B(glGenFramebuffers) B(glGenRenderbuffers)
    B(glGenTextures) B(glGenerateMipmap) B(glGetFloatv) B(glGetProgramInfoLog) B(glGetProgramiv)
    B(glGetShaderInfoLog) B(glGetShaderiv) B(glGetString) B(glGetTexParameteriv) B(glGetUniformLocation)
    B(glLinkProgram) B(glPixelStorei) B(glReadPixels) B(glRenderbufferStorage) B(glScissor) B(glShaderSource)
    B(glStencilFunc) B(glStencilMask) B(glStencilOp) B(glTexImage2D) B(glTexParameterf) B(glTexParameteri)
    B(glTexSubImage2D) B(glUniform1i) B(glUniform3fv) B(glUniform4fv) B(glUniformMatrix4fv) B(glUseProgram)
    B(glValidateProgram) B(glVertexAttribPointer) B(glViewport)
#undef B
    if (ENV_ON("ABGO_TRACE_HITCH")) {
#define T(name) rt_bind_import(#name, timed_##name);
        T(glCompileShader) T(glLinkProgram) T(glTexImage2D) T(glTexSubImage2D) T(glCompressedTexImage2D)
        T(glCompressedTexSubImage2D) T(glBufferData) T(glDrawElements) T(glDrawArrays)
#undef T
    }
}
