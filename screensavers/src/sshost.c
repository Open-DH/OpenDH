/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sshost - shared runtime of the River, Aurora and Topo screensavers; see sshost.h.
 *
 * One override-redirect window over the front panel and nothing else. A tap, the knob or any
 * physical button ends it. It also ends at once if the factory reverse-camera window
 * (AppCamera) is mapped or the CarPlay state file says camera=1, and when another window
 * covering a quarter of the panel is raised over it (after 2 s, while CarPlay unmaps).
 *
 * No vehicle controller, sound, CAN or D-Bus. The only files written are, with --carplay, the
 * frontend's hide and show requests. "show" is sent on exit only if CarPlay was in front when
 * the screensaver started and neither the camera nor a factory button ended it.
 */
#define _POSIX_C_SOURCE 200809L

#include "sshost.h"
#include "ss_rules.h"
#include "odh_guard.h"
#include "glsl.h"

#include <X11/Xlib.h>

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Settings: <dir>/<name>.conf, where name drops the "ss_" prefix (river.conf). Read again
 * every 2 s.
 *   reaction=1.0   scales every movement (0.5 .. 2.0)
 *   bright=1.0     overall brightness (0.5 .. 1.5)
 *   music=1        0: ignore the music signal (quiet stand-in) */
typedef struct { double reaction, bright; int music; } ss_conf_t;

static void conf_read(const char *name, ss_conf_t *c)
{
    char path[256], line[128];
    const char *dir = getenv("SS_CONF_DIR");
    FILE *f;
    c->reaction = 1.0; c->bright = 1.0; c->music = 1;
    if (!strncmp(name, "ss_", 3)) name += 3;
    snprintf(path, sizeof(path), "%s/%s.conf", dir ? dir : SS_HOME, name);
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        double v;
        if (sscanf(line, "reaction=%lf", &v) == 1 && v >= 0.0 && v <= 2.0) c->reaction = v;
        else if (sscanf(line, "bright=%lf", &v) == 1 && v >= 0.5 && v <= 1.5) c->bright = v;
        else if (sscanf(line, "music=%lf", &v) == 1) c->music = v != 0.0;
    }
    fclose(f);
}
#define SIGNAL_STALE 3.0

static const char *g_name = "ss";
#define MAX_OPTS 8
static const char *g_opts[MAX_OPTS];
static int g_nopts;

int ss_opt_int(const char *key, int def)
{
    size_t kl = strlen(key);
    int i;
    for (i = 0; i < g_nopts; i++)
        if (!strncmp(g_opts[i], key, kl) && g_opts[i][kl] == '=') return atoi(g_opts[i] + kl + 1);
    return def;
}

/* ------------------------------------------------------------- helpers --- */

static unsigned g_rng = 0x5eed2015u;
float ss_frand(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (float)((g_rng >> 8) & 0xFFFFFF) / 16777216.0f;
}

double ss_ease(double cur, double target, double dt, double tau)
{
    return cur + (target - cur) * (1.0 - exp(-dt / tau));
}

double ss_clamp(double x, double lo, double hi)
{
    return x < lo ? lo : (x > hi ? hi : x);
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    char log[1024];
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLsizei n = 0;
        glGetShaderInfoLog(s, (GLsizei)sizeof(log) - 1, &n, log);
        log[n > 0 ? n : 0] = 0;
        printf("%s: shader compile failed: %s\n", g_name, log);
        return 0;
    }
    return s;
}

GLuint ss_prog(const char *vs, const char *fs, const char *a0, const char *a1)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs), p;
    GLint ok = 0;
    if (!v || !f) return 0;
    p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, a0);
    if (a1) glBindAttribLocation(p, 1, a1);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    glDeleteShader(v);
    glDeleteShader(f);
    if (!ok) {
        char log[512];
        GLsizei n = 0;
        glGetProgramInfoLog(p, (GLsizei)sizeof(log) - 1, &n, log);
        log[n > 0 ? n : 0] = 0;
        printf("%s: link failed: %s\n", g_name, log);
        return 0;
    }
    return p;
}

GLuint ss_vbo(const void *data, int bytes, GLenum usage)
{
    GLuint b;
    glGenBuffers(1, &b);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    glBufferData(GL_ARRAY_BUFFER, bytes, data, usage);
    return b;
}

void ss_attribs(GLuint vbo, int stride, int s0, int o0, int s1, int o1, int s2, int o2)
{
    int sz[3] = { s0, s1, s2 }, of[3] = { o0, o1, o2 }, i, on = 1;
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    for (i = 0; i < 3; i++) {
        if (on && sz[i] > 0) {
            glEnableVertexAttribArray((GLuint)i);
            glVertexAttribPointer((GLuint)i, sz[i], GL_FLOAT, GL_FALSE, stride * (int)sizeof(GLfloat),
                                  (const void *)(of[i] * sizeof(GLfloat)));
        } else {
            on = 0;
            glDisableVertexAttribArray((GLuint)i);
        }
    }
}

/* ------------------------------------------------------ render targets --- */

static int g_pw = 1280, g_ph = 720;
static GLuint g_blit_prog, g_blit_vbo;

int ss_panel_w(void) { return g_pw; }
int ss_panel_h(void) { return g_ph; }

int ss_rt_make(ss_rt_t *rt, int w, int h)
{
    memset(rt, 0, sizeof(*rt));
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (!g_blit_prog) {
        g_blit_prog = ss_prog(GLSL_ssblit_vs, GLSL_ssblit_fs, "a_p", "a_q");
        g_blit_vbo = ss_vbo(NULL, 16 * (int)sizeof(GLfloat), GL_DYNAMIC_DRAW);
        if (!g_blit_prog) return 0;
    }
    glGenTextures(1, &rt->tex);
    glBindTexture(GL_TEXTURE_2D, rt->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, w, h, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &rt->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, rt->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt->tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        printf("%s: %dx%d render target incomplete; drawing directly\n", g_name, w, h);
        memset(rt, 0, sizeof(*rt));
        return 0;
    }
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    rt->w = w;
    rt->h = h;
    printf("%s: render target %dx%d\n", g_name, w, h);
    return 1;
}

void ss_rt_bind(const ss_rt_t *rt)
{
    glBindFramebuffer(GL_FRAMEBUFFER, rt ? rt->fbo : 0);
    if (rt) glViewport(0, 0, rt->w, rt->h);
    else glViewport(0, 0, g_pw, g_ph);
}

void ss_rt_blit(const ss_rt_t *rt, const GLfloat *uv)
{
    static const GLfloat WHOLE[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
    static const GLfloat POS[8] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    GLfloat v[16];
    int i;
    if (!uv) uv = WHOLE;
    for (i = 0; i < 4; i++) {
        v[i * 4] = POS[i * 2]; v[i * 4 + 1] = POS[i * 2 + 1];
        v[i * 4 + 2] = uv[i * 2]; v[i * 4 + 3] = uv[i * 2 + 1];
    }
    glDisable(GL_BLEND);
    glUseProgram(g_blit_prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, rt->tex);
    glUniform1i(glGetUniformLocation(g_blit_prog, "u_tex"), 0);
    glBindBuffer(GL_ARRAY_BUFFER, g_blit_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, (int)sizeof(v), v);
    ss_attribs(g_blit_vbo, 4, 2, 0, 2, 2, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* -------------------------------------------------------------- inputs --- */

/* 90 s loop, the same drive as ss_space's --demo: parked, pull away, highway with
   sweeping curves, a town stretch with sharper turns, slow, stop. */
static void demo_drive(double t, ss_in_t *in)
{
    double ph = fmod(t, 90.0), s, y = 0.0;
    if (ph < 10.0)      s = 0.0;
    else if (ph < 20.0) s = 120.0 * (ph - 10.0) / 10.0;
    else if (ph < 52.0) s = 120.0 + 20.0 * sin((ph - 20.0) * 0.2);
    else if (ph < 58.0) s = 120.0 - 75.0 * (ph - 52.0) / 6.0;
    else if (ph < 76.0) s = 45.0 + 10.0 * sin((ph - 58.0) * 0.5);
    else if (ph < 84.0) s = 45.0 * (84.0 - ph) / 8.0;
    else                s = 0.0;
    if (ph > 24.0 && ph < 50.0)      y = 10.0 * sin((ph - 24.0) * 0.24);
    else if (ph > 60.0 && ph < 74.0) y = 22.0 * sin((ph - 60.0) * 0.45);
    in->speed_kmh = s;
    in->yaw_dps = y;
}

/* music for --demo: a slow swell with a beat at 96 bpm */
static double demo_music(double t)
{
    double env = exp(-fmod(t * 1.6, 1.0) * 4.0), swell = 0.5 + 0.5 * sin(t * 0.13);
    return ss_clamp(0.15 + 0.45 * swell + 0.35 * env * swell, 0.0, 1.0);
}

static void file_drive(const char *path, ss_in_t *in)
{
    FILE *f = fopen(path, "r");
    double s = 0.0, y = 0.0;
    if (!f) return;
    if (fscanf(f, "%lf %lf", &s, &y) >= 1) {
        in->speed_kmh = ss_clamp(s, 0.0, 250.0);
        in->yaw_dps = ss_clamp(y, -60.0, 60.0);
    }
    fclose(f);
}

/* the signals file: music= (0..1). Unknown keys ignored. */
static void file_signals(const char *path, ss_in_t *in)
{
    struct stat st;
    char line[96];
    FILE *f;
    if (stat(path, &st) != 0 || difftime(time(NULL), st.st_mtime) > SIGNAL_STALE) return;
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        double v;
        if (!eq) continue;
        *eq = 0;
        v = atof(eq + 1);
        if (!strcmp(line, "music")) { in->music = ss_clamp(v, 0.0, 1.0); in->have_music = 1; }
    }
    fclose(f);
}

/* Without a music level, a slow quiet swell with no beat. */
static void stand_ins(ss_in_t *in, double t)
{
    if (!in->have_music) in->music = 0.22 + 0.08 * sin(t * 0.13);
}

/* --------------------------------------------------------------- safety --- */

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s) { (void)s; g_stop = 1; }
static int on_xerr(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }

/* ----------------------------------------------------------------- run --- */

int ss_run(const ss_scene_t *scene, int argc, char **argv)
{
    int W = 1280, H = 720, i, demo = 0, carplay = 0, calm = 0, bring_back = 0, by_camera = 0, jank = 0;
    int by_key = HK_NONE, pressed = 0, held = 0, factory, in_app = getenv("SS_APP") && !strcmp(getenv("SS_APP"), "1");
    double max_seconds = 0.0, t0, tprev, next_input = 0.0, next_log, next_watch, next_state;
    double next_keys = 0.0, next_conf = 0.0, press_t = 0.0, base_motion, base_bright;
    hk_watch keys;
    ss_conf_t conf;
    double frames_log = 0, worst = 0.0;
    const char *input = SS_TMP "/ss_space_input", *signals = SS_TMP "/ss_signals", *why = "stopped", *shot = NULL;
    char who[64] = "";
    Display *dpy;
    Window win;
    EGLDisplay ed;
    EGLConfig cfg;
    EGLSurface es;
    EGLContext ctx;
    EGLint n = 0;
    ss_in_t in;

    g_name = scene->name;
    memset(&in, 0, sizeof(in));
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--demo")) demo = 1;
        else if (!strcmp(argv[i], "--calm")) calm = 1;
        else if (!strcmp(argv[i], "--carplay")) carplay = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) max_seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) input = argv[++i];
        else if (!strcmp(argv[i], "--signals") && i + 1 < argc) signals = argv[++i];
        else if (!strcmp(argv[i], "--opt") && i + 1 < argc && g_nopts < MAX_OPTS) g_opts[g_nopts++] = argv[++i];
        else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
        else if (!strcmp(argv[i], "--panel") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &W, &H) != 2) return 2;
        } else {
            printf("%s: %s\n"
                   "usage: %s [--demo] [--calm] [--carplay] [--input FILE] [--signals FILE]\n"
                   "       [--seconds N] [--panel WxH] [--opt KEY=N]... [--shot FILE.ppm]\n"
                   "  --demo     synthetic drive and music instead of the input files\n"
                   "  --calm     slower, dimmer motion\n"
                   "  --carplay  hide CarPlay on start; bring it back on exit if it was showing\n"
                   "  input:   \"speed_kmh yaw_deg_per_s\", default /tmp/ss_space_input\n"
                   "  signals: a music=0..1 line, default /tmp/ss_signals (optional)\n",
                   scene->name, scene->about, scene->name);
            return strcmp(argv[i], "--help") ? 2 : 0;
        }
    }
    base_motion = calm ? 0.45 : 1.0;
    base_bright = calm ? 0.70 : 1.0;
    conf_read(scene->name, &conf);
    in.motion = base_motion * conf.reaction;
    in.bright = base_bright * conf.bright;
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    if (state_flag("camera") == 1) { printf("%s: reverse camera active, not starting\n", g_name); return 6; }
    if (carplay) bring_back = (state_flag("hidden") == 0);

    dpy = XOpenDisplay(NULL);
    if (!dpy) { printf("%s: no X display\n", g_name); return 3; }
    XSetErrorHandler(on_xerr);
    if (stack_check(dpy, None, W, H, who, sizeof(who)) == 1) {
        printf("%s: reverse camera window up, not starting\n", g_name);
        XCloseDisplay(dpy);
        return 6;
    }
    {
        XSetWindowAttributes swa;
        memset(&swa, 0, sizeof(swa));
        swa.override_redirect = True;
        swa.background_pixel = BlackPixel(dpy, DefaultScreen(dpy));
        swa.event_mask = ButtonPressMask | ButtonReleaseMask | KeyPressMask;
        win = XCreateWindow(dpy, DefaultRootWindow(dpy), 0, 0, (unsigned)W, (unsigned)H, 0,
                            CopyFromParent, InputOutput, CopyFromParent,
                            CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
        XStoreName(dpy, win, scene->name);
        odh_guard guard;
        XMapRaised(dpy, win);
        XSync(dpy, False);
        odh_guard_init(&guard, dpy, win);
    }
    if (carplay) touch_file(CP_HIDE);

    ed = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (ed == EGL_NO_DISPLAY || !eglInitialize(ed, NULL, NULL)) {
        printf("%s: EGL init failed\n", g_name);
        return ss_fail(bring_back, 4);
    }
    {
        EGLint want[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
        EGLint cattr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
        if (!eglChooseConfig(ed, want, &cfg, 1, &n) || n < 1) {
            printf("%s: no config\n", g_name);
            return ss_fail(bring_back, 4);
        }
        es = eglCreateWindowSurface(ed, cfg, (EGLNativeWindowType)win, NULL);
        ctx = eglCreateContext(ed, cfg, EGL_NO_CONTEXT, cattr);
        if (es == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(ed, es, es, ctx)) {
            printf("%s: EGL surface/context failed\n", g_name);
            return ss_fail(bring_back, 4);
        }
        eglSwapInterval(ed, 1);
    }
    glViewport(0, 0, W, H);
    g_pw = W;
    g_ph = H;
    glDisable(GL_DEPTH_TEST);
    if (!scene->init(W, H)) {
        printf("%s: scene init failed\n", g_name);
        why = "init failed";
        g_stop = 1;
    } else {
        printf("%s: running %dx%d demo=%d calm=%d carplay=%d was_visible=%d (touch or key to exit)\n",
               g_name, W, H, demo, calm, carplay, bring_back);
        for (i = 0; i < g_nopts; i++) printf("%s: opt %s\n", g_name, g_opts[i]);
    }

    hk_open(&keys, stdout);
    t0 = tprev = now_s();
    next_log = t0 + 10.0;
    next_watch = t0 + 0.1;
    next_state = t0 + 0.5;
    while (!g_stop) {
        double now = now_s(), dt = now - tprev, t = now - t0;
        tprev = now;
        if (dt > 0.1) dt = 0.1;
        if (dt * 1000.0 > 25.0 && frames_log > 0) jank++;
        if (dt > worst) worst = dt;

        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == KeyPress) { g_stop = 1; why = "touch"; }
            /* a tap ends it on release; with SS_APP=1 a hold asks for settings */
            else if (ev.type == ButtonPress) { pressed = 1; press_t = now; }
            else if (ev.type == ButtonRelease && pressed) { g_stop = 1; why = "touch"; }
        }
        if (pressed && !g_stop && now - press_t >= HOLD_SECS) {
            g_stop = 1;
            if (in_app) { held = 1; why = "hold"; } else why = "touch";
        }
        if (max_seconds > 0.0 && t >= max_seconds) { g_stop = 1; why = "time"; }
        if (now >= next_keys) {
            int kc = -1, cls = hk_poll(&keys, &kc);
            next_keys = now + 0.05;
            if (cls != HK_NONE && t > 0.4) {
                g_stop = 1; by_key = cls; why = hk_name(cls);
                printf("%s: %s (code %d)\n", g_name, why, kc);
            }
        }
        if (now >= next_conf) {
            next_conf = now + 2.0;
            conf_read(scene->name, &conf);
            in.motion = base_motion * conf.reaction;
            in.bright = base_bright * conf.bright;
        }
        if (now >= next_watch) {
            int s = stack_check(dpy, win, W, H, who, sizeof(who));
            next_watch = now + 0.1;
            if (s == 1) { g_stop = 1; by_camera = 1; why = "reverse camera"; }
            else if (s == 2 && t > 2.0) { g_stop = 1; why = "covered"; }
        }
        if (now >= next_state) {
            next_state = now + 0.5;
            if (state_flag("camera") == 1) { g_stop = 1; by_camera = 1; why = "camera=1"; }
        }
        if (g_stop) break;

        if (demo) {
            demo_drive(t, &in);
            in.music = demo_music(t);
            in.have_music = 1;
        } else if (now >= next_input) {
            in.have_music = 0;
            file_drive(input, &in);
            file_signals(signals, &in);
            if (!conf.music) in.have_music = 0;
            next_input = now + 0.2;
        }
        stand_ins(&in, t);

        glClear(GL_COLOR_BUFFER_BIT);
        scene->step(dt, &in);
        scene->draw(fmod(t, 3600.0), &in);
        /* --shot: the last frame before --seconds, as a PPM */
        if (shot && max_seconds > 0.0 && t + 0.06 >= max_seconds) {
            static unsigned char px[4 * 1280 * 720];
            FILE *f = (W * H <= 1280 * 720) ? fopen(shot, "wb") : NULL;
            int y;
            if (f) {
                glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
                fprintf(f, "P6\n%d %d\n255\n", W, H);
                for (y = H - 1; y >= 0; y--)
                    for (i = 0; i < W; i++) fwrite(px + (y * W + i) * 4, 1, 3, f);
                fclose(f);
            }
            g_stop = 1;
            why = "time";
        }
        eglSwapBuffers(ed, es);
        frames_log++;
        if (now >= next_log) {
            printf("%s: fps=%.1f jank=%d worst=%.1fms speed=%.0f yaw=%.1f music=%.2f%s\n",
                   g_name, frames_log / 10.0, jank, worst * 1000.0, in.speed_kmh, in.yaw_dps,
                   in.music, in.have_music ? "" : "~");
            frames_log = 0; jank = 0; worst = 0.0;
            next_log = now + 10.0;
        }
    }

    /* HOME, a factory button, the camera or another window raised over us: the factory has
       the screen now, and neither CarPlay nor a launcher may come back over it. */
    factory = by_key >= HK_NAV || by_camera || !strcmp(why, "covered");
    eglMakeCurrent(ed, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(ed, ctx);
    eglDestroySurface(ed, es);
    eglTerminate(ed);
    XDestroyWindow(dpy, win);
    XSync(dpy, False);
    XCloseDisplay(dpy);
    hk_close(&keys);
    /* Never ask CarPlay back over the camera, over what a button opened, over a screen
       that covered us, or if it was not showing before. */
    if (bring_back && !factory) touch_file(CP_SHOW);
    printf("%s: exit (%s%s%s)\n", g_name, why, who[0] && !strcmp(why, "covered") ? " by " : "",
           !strcmp(why, "covered") ? who : "");
    if (!strcmp(why, "init failed")) return 5;
    if (factory && ss_launched()) {
        printf("%s: leaving to the factory (exit %d)\n", g_name, RC_FACTORY);
        return RC_FACTORY;
    }
    if (held) { printf("%s: settings requested (exit %d)\n", g_name, RC_SETTINGS); return RC_SETTINGS; }
    return 0;
}
