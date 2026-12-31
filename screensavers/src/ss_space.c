/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ss_space — a deep-space starfield screensaver for the Genesis Premium head unit.
 *
 * Three star layers over a slow two-layer nebula. Parked, every star floats and
 * twinkles in place. Moving, the field pours toward you with the car's speed:
 * the nearest stars stretch into streaks, the view widens and cools toward
 * blue-white, and turns slide the sky sideways and bank it. Nearer layers move
 * more (parallax) and react a little later (inertia), so it feels like gliding
 * through space rather than a screen effect.
 *
 * GPU budget (measured on a car): an empty swap paces at
 * ~60 Hz, opaque layers are nearly free, each extra full-screen translucent layer
 * costs ~9.4 ms, ~2,000 point sprites hold 60 fps. So: one opaque background,
 * ~1,930 small points and ~120 thin streak lines. All motion is computed in the
 * vertex shader; the CPU only smooths the inputs and sets uniforms.
 *
 * Inputs: --demo plays a synthetic drive. Otherwise, if --input FILE exists, it
 * is re-read a few times a second for "speed_kmh yaw_deg_per_s" (the telemetry
 * provider is not installed yet; anything that writes the file can drive it).
 * No input means parked: everything just floats.
 *
 * Safety: draws one override-redirect window over the front panel and nothing
 * else. Any touch or key ends it. It also ends at once if the factory reverse
 * camera window (AppCamera) is mapped or the CarPlay state file says camera=1,
 * and when any other window is raised over it (factory screens, popups). No
 * MICOM, no audio, no files written except, with --carplay, the frontend's own
 * hide/show control files; "show" is sent on exit only if CarPlay was in the
 * foreground when the screensaver started and the exit was not the camera.
 *
 * The GLSL below is also the source of the web preview
 * (tools/make_preview.py extracts it), so the preview shows these exact shaders.
 */
#define _POSIX_C_SOURCE 200809L

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <EGL/egl.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/time.h>
#include <GLES2/gl2.h>

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------- shaders --- */

/* Stars: one vertex shader for points and streaks; per-layer uniforms. A streak
   is a line from the star (a_e = 0) to where it was u_trail of depth and u_dlat
   of sideways travel ago (a_e = 1), so its length is the motion itself. */
static const char *PART_VS =
    "attribute vec4 a_p;\n"      /* x, y (-1..1), z0 (0..1), seed (0..1)       */
    "attribute vec4 a_q;\n"      /* base size px, brightness, hue, wobble rate */
    "attribute float a_e;\n"     /* 0 = the star, 1 = the far end of its streak */
    "uniform float u_t;\n"       /* seconds, wrapped                           */
    "uniform float u_dist;\n"    /* forward travel, mod 1                      */
    "uniform float u_lat;\n"     /* sideways travel, mod 4                     */
    "uniform float u_roll;\n"    /* bank into the turn, radians                */
    "uniform float u_aspect;\n"
    "uniform float u_zoom;\n"    /* lens: smaller = wider, stars rush outward  */
    "uniform float u_wander;\n"  /* sway amplitude, world units                */
    "uniform float u_maxsize;\n"
    "uniform float u_bright;\n"
    "uniform float u_rush;\n"    /* 0..1 with speed: twinkle steadies, colours stay natural */
    "uniform vec3 u_pal;\n"      /* time-of-day tint of the star colours       */
    "uniform float u_trail;\n"   /* streak depth                               */
    "uniform float u_dlat;\n"    /* streak sideways                            */
    "varying vec3 v_col;\n"
    "varying float v_a;\n"
    "varying float v_e;\n"
    "void main() {\n"
    "  float s = a_p.w * 6.2831;\n"
    "  float f = a_q.w;\n"
    "  vec2 w = vec2(sin(u_t * (0.11 + 0.17 * f) + s) + 0.5 * sin(u_t * (0.29 + 0.13 * f) + s * 3.1),\n"
    "                cos(u_t * (0.09 + 0.15 * f) + s * 1.7) + 0.5 * sin(u_t * (0.23 + 0.17 * f) + s * 2.3));\n"
    "  w *= u_wander;\n"
    "  float z = fract(a_p.z - u_dist);\n"
    "  float zt = min(z + u_trail * a_e, 1.0);\n"
    "  float d = mix(0.12, 1.0, zt);\n"
    "  float xw = mod(a_p.x * 2.0 + w.x + u_lat + 2.0, 4.0) - 2.0 + u_dlat * a_e;\n"
    "  float yw = a_p.y * 1.25 + w.y;\n"
    "  vec2 sc = vec2(xw / (d * u_zoom * u_aspect), yw / (d * u_zoom));\n"
    "  float c = cos(u_roll), sn = sin(u_roll);\n"
    "  sc = vec2(c * sc.x - sn * sc.y, sn * sc.x + c * sc.y);\n"
    "  gl_Position = vec4(sc, 0.0, 1.0);\n"
    "  gl_PointSize = min(a_q.x / d, u_maxsize);\n"
    "  float fade = smoothstep(0.0, 0.08, z) * (1.0 - smoothstep(0.72, 1.0, z));\n"
    "  float tw = 0.70 + 0.30 * sin(u_t * (0.9 + 2.2 * f) + s * 5.0);\n"
    "  vec3 col = mix(vec3(0.62, 0.76, 1.0), vec3(1.0, 0.86, 0.70), a_q.z) * u_pal;\n"
    "  v_col = col;\n"
    "  v_a = a_q.y * fade * mix(tw, 1.0, u_rush) * u_bright;\n"
    "  v_e = a_e;\n"
    "}\n";

/* Points: a soft glow with a bright core and a faint four-point glint on the
   brightest stars. No discard (it defeats the tiler). */
static const char *STAR_FS =
    "precision mediump float;\n"
    "varying vec3 v_col;\n"
    "varying float v_a;\n"
    "varying float v_e;\n"
    "void main() {\n"
    "  vec2 p = gl_PointCoord * 2.0 - 1.0;\n"
    "  float r2 = dot(p, p);\n"
    "  float g = exp(-r2 * 10.0) + 0.20 * exp(-r2 * 2.6);\n"
    "  float x = max(0.0, 1.0 - abs(p.x) * 9.0) + max(0.0, 1.0 - abs(p.y) * 9.0);\n"
    "  g += 0.35 * x * (1.0 - r2) * smoothstep(0.55, 1.0, v_a);\n"
    "  g *= 1.0 - smoothstep(0.8, 1.0, r2);\n"
    "  gl_FragColor = vec4(v_col * (g * v_a), 1.0);\n"
    "}\n";

/* Streaks: bright at the star, fading along the tail, in the star's own colour. */
static const char *STREAK_FS =
    "precision mediump float;\n"
    "varying vec3 v_col;\n"
    "varying float v_a;\n"
    "varying float v_e;\n"
    "uniform float u_streak;\n"
    "void main() {\n"
    "  float k = 1.0 - v_e;\n"
    "  gl_FragColor = vec4(v_col * (v_a * v_a * u_streak * k * k), 1.0);\n"
    "}\n";

/* Background: a tileable nebula texture drifting very slowly, tinted, with a
   vignette. Drawn opaque, so on this GPU it is close to free. */
static const char *BG_VS =
    "attribute vec2 a_pos;\n"
    "varying vec2 v_uv;\n"
    "varying vec2 v_sc;\n"
    "varying vec2 v_uv2;\n"
    "uniform vec2 u_off;\n"
    "uniform vec2 u_off2;\n"
    "uniform float u_aspect;\n"
    "void main() {\n"
    "  v_sc = a_pos;\n"
    "  v_uv = vec2(a_pos.x * u_aspect, a_pos.y) * 0.62 + u_off;\n"
    "  v_uv2 = vec2(a_pos.x * u_aspect, a_pos.y) * 1.35 + u_off2;\n"
    "  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "}\n";

static const char *BG_FS =
    "precision mediump float;\n"
    "varying vec2 v_uv;\n"
    "varying vec2 v_sc;\n"
    "varying vec2 v_uv2;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec3 u_tint;\n"
    "uniform float u_bright;\n"
    "uniform vec4 u_blob;\n"    /* drifting nebula event: centre xy, radius, strength */
    "uniform vec3 u_blobc;\n"
    "uniform float u_aspect2;\n"
    "void main() {\n"
    "  vec3 a = texture2D(u_tex, v_uv).rgb;\n"
    "  vec3 b = texture2D(u_tex, v_uv2).rgb;\n"
    "  vec3 n = a * 0.9 + b * (0.25 + 1.2 * a);\n"
    "  vec2 q = (v_sc - u_blob.xy) * vec2(u_aspect2, 1.0) / u_blob.z;\n"
    "  float g = exp(-dot(q, q)) * u_blob.w;\n"
    "  n += u_blobc * g * (0.35 + 2.2 * b.g + 1.4 * a.b);\n"
    "  float vig = 1.0 - 0.45 * dot(v_sc * vec2(0.8, 1.0), v_sc * vec2(0.8, 1.0));\n"
    "  gl_FragColor = vec4(n * u_tint * vig * u_bright, 1.0);\n"
    "}\n";

/* The nebula is drawn at a quarter of the panel's size into a texture, then
   stretched over the screen with one fetch: measured the full-size nebula pass
   alone held the SGX535 to 29 fps, the three star layers alone ran at 64; at a
   quarter size the nebula alone ran at 49, at an eighth 57. The clouds are soft,
   so the low resolution barely shows, and they drift slowly, so the target is
   redrawn every other frame. */
static const char *BLIT_VS =
    "attribute vec2 a_pos;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  v_uv = a_pos * 0.5 + 0.5;\n"
    "  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "}\n";

static const char *BLIT_FS =
    "precision mediump float;\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_tex;\n"
    "void main() {\n"
    "  gl_FragColor = vec4(texture2D(u_tex, v_uv).rgb, 1.0);\n"
    "}\n";

#define NEB_DIV 8   /* nebula render target = panel / NEB_DIV            */
#define NEB_EVERY 2 /* redraw the nebula target every Nth frame (it drifts slowly) */

/* Clock: thin strokes in screen space, faint, drawn behind the stars. Comet:
   the same program, a fading tail strip plus a glowing head point. */
static const char *FLAT_VS =
    "attribute vec2 a_pos;\n"
    "attribute float a_a;\n"
    "uniform float u_size;\n"
    "varying float v_a;\n"
    "void main() {\n"
    "  v_a = a_a;\n"
    "  gl_PointSize = u_size * (0.45 + 0.55 * a_a);\n"
    "  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "}\n";

static const char *FLAT_FS =
    "precision mediump float;\n"
    "varying float v_a;\n"
    "uniform vec3 u_col;\n"
    "uniform float u_point;\n"  /* 1: round glowing point (comet head), 0: line */
    "void main() {\n"
    "  float g = 1.0;\n"
    "  if (u_point > 0.5) {\n"
    "    vec2 p = gl_PointCoord * 2.0 - 1.0;\n"
    "    float r2 = dot(p, p);\n"
    "    g = (exp(-r2 * 8.0) + 0.3 * exp(-r2 * 2.0)) * (1.0 - smoothstep(0.8, 1.0, r2));\n"
    "  }\n"
    "  gl_FragColor = vec4(u_col * (v_a * g), 1.0);\n"
    "}\n";

/* --------------------------------------------------------------- scene --- */

/* Shared with tools/make_preview.py: keep the numbers in one place there too. */
#define N_DUST    1300
#define N_STARS    520
#define N_NEAR     110
#define NEB_SIZE   256
#define VSTRIDE      9   /* floats per vertex: a_p(4) a_q(4) a_e(1) */

typedef struct {
    GLuint p;
    GLint  u_t, u_dist, u_lat, u_roll, u_aspect, u_zoom, u_wander, u_maxsize, u_bright,
           u_rush, u_pal, u_trail, u_dlat, u_streak;
} prog_t;

typedef struct {
    const char *name;
    int    n;
    float  size_min, size_max, maxsize;
    float  bright_min, bright_max;
    float  wander;
    float  tau;          /* input smoothing, seconds: nearer layers lag more  */
    float  flow;         /* how strongly speed moves this layer               */
    int    streaks;      /* 1 = also draw speed streaks                       */
    GLuint vbo;
    prog_t pts, lines;
    /* smoothed state */
    double speed, yaw, dist, lat;
} layer_t;

static layer_t g_layers[3] = {
    { "dust",  N_DUST,  1.0f, 2.0f,  4.0f, 0.22f, 0.50f, 0.025f, 0.5f, 1.00f, 0, 0, {0}, {0}, 0, 0, 0, 0 },
    { "stars", N_STARS, 2.0f, 6.5f, 16.0f, 0.40f, 0.95f, 0.050f, 0.8f, 0.90f, 0, 0, {0}, {0}, 0, 0, 0, 0 },
    { "near",  N_NEAR,  3.0f, 9.0f, 26.0f, 0.60f, 1.00f, 0.080f, 1.1f, 1.00f, 1, 0, {0}, {0}, 0, 0, 0, 0 },
};

/* The motion model, in one place (make_preview.py mirrors it).
   sp = speed / 130 km/h, capped at 1.5.  */
#define FLOW_IDLE    0.012   /* depth/s drift when parked                     */
#define FLOW_SPEED   0.48    /* depth/s added at sp = 1                       */
#define SLIDE_YAW    1.50    /* sideways world units per radian of yaw        */
#define ROLL_YAW     0.010   /* bank radians per deg/s of yaw                 */
#define ROLL_MAX     0.22
#define ZOOM_BASE    1.50
#define ZOOM_SPEED   0.45    /* lens widens by this fraction at sp = 1        */
#define RUSH_SPEED   0.60    /* twinkle steadies with speed (no hue change)   */
#define TRAIL_SEC    0.22    /* streak = where the star was this long ago     */

static unsigned g_rng = 0x5eed2015u;
static float frand(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (float)((g_rng >> 8) & 0xFFFFFF) / 16777216.0f;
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
        fprintf(stderr, "ss_space: shader compile failed: %s\n", log);
        return 0;
    }
    return s;
}

static GLuint link2(const char *vs, const char *fs, const char *a0, const char *a1)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs), p;
    GLint ok = 0;
    if (!v || !f) return 0;
    p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, a0);
    if (a1) glBindAttribLocation(p, 1, a1);
    if (a1) glBindAttribLocation(p, 2, "a_e");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    glDeleteShader(v);
    glDeleteShader(f);
    if (!ok) { fprintf(stderr, "ss_space: link failed\n"); return 0; }
    return p;
}

/* Tileable value noise for the nebula (periodic lattice, so REPEAT is seamless). */
static float lattice(int x, int y, int period, unsigned salt)
{
    unsigned h;
    x = ((x % period) + period) % period;
    y = ((y % period) + period) % period;
    h = (unsigned)x * 374761393u + (unsigned)y * 668265263u + salt * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFF) / 65535.0f;
}

static float vnoise(float x, float y, int period, unsigned salt)
{
    int xi = (int)floorf(x), yi = (int)floorf(y);
    float fx = x - (float)xi, fy = y - (float)yi;
    float ux = fx * fx * (3.0f - 2.0f * fx), uy = fy * fy * (3.0f - 2.0f * fy);
    float a = lattice(xi, yi, period, salt), b = lattice(xi + 1, yi, period, salt);
    float c = lattice(xi, yi + 1, period, salt), d = lattice(xi + 1, yi + 1, period, salt);
    return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uy;
}

static float fbm(float x, float y, unsigned salt)
{
    float v = 0.0f, amp = 0.5f;
    int period = 4, o;
    for (o = 0; o < 5; o++) {
        v += amp * vnoise(x * (float)period, y * (float)period, period, salt + (unsigned)o);
        period *= 2;
        amp *= 0.5f;
    }
    return v;
}

static GLuint make_nebula(void)
{
    unsigned char *px = (unsigned char *)malloc(NEB_SIZE * NEB_SIZE * 3);
    GLuint tex;
    int x, y;
    if (!px) return 0;
    for (y = 0; y < NEB_SIZE; y++) {
        for (x = 0; x < NEB_SIZE; x++) {
            float u = (float)x / NEB_SIZE, v = (float)y / NEB_SIZE;
            float a = fbm(u, v, 11u), b = fbm(u + 0.37f, v + 0.11f, 29u);
            float cloud = powf(fmaxf(a - 0.38f, 0.0f) * 2.2f, 1.6f);
            float wisp = powf(fmaxf(b - 0.45f, 0.0f) * 2.6f, 2.0f);
            /* deep indigo base, teal clouds, a little magenta in the wisps */
            float r = 0.012f + 0.04f * cloud + 0.34f * wisp;
            float g = 0.016f + 0.26f * cloud + 0.05f * wisp;
            float bl = 0.045f + 0.36f * cloud + 0.30f * wisp;
            px[(y * NEB_SIZE + x) * 3 + 0] = (unsigned char)(fminf(r, 1.0f) * 255.0f);
            px[(y * NEB_SIZE + x) * 3 + 1] = (unsigned char)(fminf(g, 1.0f) * 255.0f);
            px[(y * NEB_SIZE + x) * 3 + 2] = (unsigned char)(fminf(bl, 1.0f) * 255.0f);
        }
    }
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, NEB_SIZE, NEB_SIZE, 0, GL_RGB, GL_UNSIGNED_BYTE, px);
    free(px);
    return tex;
}

static int prog_init(prog_t *P, const char *fs)
{
    P->p = link2(PART_VS, fs, "a_p", "a_q");
    if (!P->p) return 0;
    /* looked up once: the CPU is shared with a busy CarPlay frontend */
    P->u_t       = glGetUniformLocation(P->p, "u_t");
    P->u_dist    = glGetUniformLocation(P->p, "u_dist");
    P->u_lat     = glGetUniformLocation(P->p, "u_lat");
    P->u_roll    = glGetUniformLocation(P->p, "u_roll");
    P->u_aspect  = glGetUniformLocation(P->p, "u_aspect");
    P->u_zoom    = glGetUniformLocation(P->p, "u_zoom");
    P->u_wander  = glGetUniformLocation(P->p, "u_wander");
    P->u_maxsize = glGetUniformLocation(P->p, "u_maxsize");
    P->u_bright  = glGetUniformLocation(P->p, "u_bright");
    P->u_rush    = glGetUniformLocation(P->p, "u_rush");
    P->u_pal     = glGetUniformLocation(P->p, "u_pal");
    P->u_trail   = glGetUniformLocation(P->p, "u_trail");
    P->u_dlat    = glGetUniformLocation(P->p, "u_dlat");
    P->u_streak  = glGetUniformLocation(P->p, "u_streak");
    return 1;
}

/* Each star is one vertex, or for a streak layer two (star, then tail) that
   share every value except a_e. Points then read every other vertex. */
static int layer_init(layer_t *L)
{
    int per = L->streaks ? 2 : 1, i, k;
    GLfloat *v = (GLfloat *)malloc((size_t)L->n * per * VSTRIDE * sizeof(GLfloat));
    if (!v) return 0;
    for (i = 0; i < L->n; i++) {
        GLfloat *e = v + i * per * VSTRIDE;
        e[0] = frand() * 2.0f - 1.0f;
        e[1] = frand() * 2.0f - 1.0f;
        e[2] = frand();
        e[3] = frand();
        e[4] = L->size_min + (L->size_max - L->size_min) * frand() * frand();
        e[5] = L->bright_min + (L->bright_max - L->bright_min) * frand();
        e[6] = frand();                    /* colour: cool .. warm */
        e[7] = frand();                    /* wobble rate */
        e[8] = 0.0f;
        if (per == 2) {
            for (k = 0; k < 8; k++) e[VSTRIDE + k] = e[k];
            e[VSTRIDE + 8] = 1.0f;
        }
    }
    glGenBuffers(1, &L->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, L->vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)L->n * per * VSTRIDE * sizeof(GLfloat), v, GL_STATIC_DRAW);
    free(v);
    if (!prog_init(&L->pts, STAR_FS)) return 0;
    if (L->streaks && !prog_init(&L->lines, STREAK_FS)) return 0;
    return 1;
}

/* --------------------------------------------------------------- input --- */

typedef struct { double speed_kmh, yaw_dps; } drive_t;

static void demo_drive(double t, drive_t *d)
{
    /* 90 s loop: parked, pull away hard, highway with sweeping curves, a city
       stretch with sharper turns, slow, stop. */
    double ph = fmod(t, 90.0);
    if (ph < 10.0)      d->speed_kmh = 0.0;
    else if (ph < 20.0) d->speed_kmh = 120.0 * (ph - 10.0) / 10.0;
    else if (ph < 52.0) d->speed_kmh = 120.0 + 20.0 * sin((ph - 20.0) * 0.2);
    else if (ph < 58.0) d->speed_kmh = 120.0 - 75.0 * (ph - 52.0) / 6.0;
    else if (ph < 76.0) d->speed_kmh = 45.0 + 10.0 * sin((ph - 58.0) * 0.5);
    else if (ph < 84.0) d->speed_kmh = 45.0 * (84.0 - ph) / 8.0;
    else                d->speed_kmh = 0.0;
    if (ph > 24.0 && ph < 50.0)      d->yaw_dps = 10.0 * sin((ph - 24.0) * 0.24);
    else if (ph > 60.0 && ph < 74.0) d->yaw_dps = 22.0 * sin((ph - 60.0) * 0.45);
    else                             d->yaw_dps = 0.0;
}

static void file_drive(const char *path, drive_t *d)
{
    FILE *f = fopen(path, "r");
    double s = 0.0, y = 0.0;
    if (!f) return;
    if (fscanf(f, "%lf %lf", &s, &y) >= 1) {
        if (s < 0.0) s = 0.0;
        if (s > 250.0) s = 250.0;
        if (y < -60.0) y = -60.0;
        if (y > 60.0) y = 60.0;
        d->speed_kmh = s;
        d->yaw_dps = y;
    }
    fclose(f);
}

/* ---------------------------------------------------------------- main --- */

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int s) { (void)s; g_stop = 1; }
static int on_xerr(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }

#define CP_STATE "/tmp/genesis_carplay_state"

static void touch_file(const char *p)
{
    FILE *f = fopen(p, "a");
    if (f) fclose(f);
}

/* Value of "key=" in the CarPlay frontend's state file, or -1. */
static int state_flag(const char *key)
{
    char line[128];
    size_t kl = strlen(key);
    int v = -1;
    FILE *f = fopen(CP_STATE, "r");
    if (!f) return -1;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, key, kl) && line[kl] == '=') { v = atoi(line + kl + 1); break; }
    fclose(f);
    return v;
}

/* 0 = ours is on top; 1 = reverse camera is up (anywhere in the stack);
   2 = another viewable window covers a quarter of the panel above ours. */
static int stack_check(Display *dpy, Window self, int W, int H, char *who, size_t wl)
{
    Window rr, pr, *kids = NULL;
    unsigned n = 0, i;
    int above = 0, res = 0;
    who[0] = 0;
    if (!XQueryTree(dpy, DefaultRootWindow(dpy), &rr, &pr, &kids, &n)) return 0;
    for (i = 0; i < n && res != 1; i++) {      /* bottom to top */
        XWindowAttributes ka;
        char *nm = NULL;
        long ix, iy;
        if (kids[i] == self) { above = 1; continue; }
        if (!XGetWindowAttributes(dpy, kids[i], &ka) || ka.map_state != IsViewable) continue;
        if (XFetchName(dpy, kids[i], &nm) && nm) {
            if (strstr(nm, "AppCamera")) { res = 1; snprintf(who, wl, "%s", nm); }
            else if (above && res == 0) snprintf(who, wl, "%s", nm);
            XFree(nm);
        }
        if (res == 1 || !above || res == 2) continue;
        ix = (long)(ka.x + ka.width < W ? ka.x + ka.width : W) - (ka.x > 0 ? ka.x : 0);
        iy = (long)(ka.y + ka.height < H ? ka.y + ka.height : H) - (ka.y > 0 ? ka.y : 0);
        if (ix > 0 && iy > 0 && ix * iy * 4 >= (long)W * H) {
            res = 2;
            if (!who[0]) snprintf(who, wl, "0x%lx", (unsigned long)kids[i]);
        } else {
            who[0] = 0;
        }
    }
    if (kids) XFree(kids);
    return res;
}

/* ---------------------------------------------------------- hard keys --- */

/* Physical buttons and the knob, from the shared rule in hu_hardkeys.h: the MICOM
 * evdev nodes plus the CarPlay frontend's run.log, read through odh_input (ss_keys.h).
 * Volume is handled by the MICOM in hardware and reaches neither, so turning the
 * volume does not end the screensaver. Any class ends it; HOME or a factory button
 * also tells the Apps dashboard not to come back (exit code 20). */
#include "odh_hardkeys.h"
#include "odh_guard.h"

#include "ss_keys.h"

/* ------------------------------------------------------------ settings --- */

/* Owner settings, written by the AO dashboard (or by hand), re-read every 2 s:
 *   clock=1           big faint clock behind the stars (0 = off)
 *   clock24=0         24-hour clock
 *   clock_style=glow  glow (big, thin, light sweep) | stars (constellation) | corner
 *   color=auto        auto (by time of day) | night | twilight | day
 *   reaction=1.0      how strongly speed and turns move the field, 0.0 .. 2.0
 *   events=1          comets, drifting nebulae and the warp jump (0 = off)
 *   utc_offset_min=   minutes east of UTC for the clock and colours; empty = the
 *                     HU's own local time
 * Unknown keys and bad values are ignored; a missing file means the defaults. */
#define SPACE_CONF "/home/meego/genesis_space/space.conf"

typedef struct {
    int clock, clock24, clock_style, color, events, have_offset, offset_min;   /* color: 0 auto 1 night 2 twilight 3 day */
    double reaction;
} conf_t;

static void conf_defaults(conf_t *c)
{
    memset(c, 0, sizeof(*c));
    c->clock = 1;
    c->events = 1;
    c->reaction = 1.0;
}

static void conf_read(const char *path, conf_t *c)
{
    char line[160];
    FILE *f = fopen(path, "r");
    conf_defaults(c);
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *v = strchr(line, '='), *e;
        if (!v || line[0] == '#') continue;
        *v++ = 0;
        for (e = v + strlen(v); e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '); ) *--e = 0;
        if (!strcmp(line, "clock")) c->clock = atoi(v) != 0;
        else if (!strcmp(line, "clock24")) c->clock24 = atoi(v) != 0;
        else if (!strcmp(line, "clock_style"))
            c->clock_style = !strcmp(v, "stars") ? 1 : !strcmp(v, "corner") ? 2 : 0;
        else if (!strcmp(line, "events")) c->events = atoi(v) != 0;
        else if (!strcmp(line, "reaction")) {
            double r = atof(v);
            if (r >= 0.0 && r <= 2.0) c->reaction = r;
        } else if (!strcmp(line, "color")) {
            c->color = !strcmp(v, "night") ? 1 : !strcmp(v, "twilight") ? 2 : !strcmp(v, "day") ? 3 : 0;
        } else if (!strcmp(line, "utc_offset_min") && *v) {
            int m = atoi(v);
            if (m >= -14 * 60 && m <= 14 * 60) { c->have_offset = 1; c->offset_min = m; }
        }
    }
    fclose(f);
}

static void local_hm(const conf_t *c, int *h, int *m, double *hour)
{
    time_t now = time(NULL);
    struct tm tmv;
    if (c->have_offset) {
        now += (time_t)c->offset_min * 60;
        gmtime_r(&now, &tmv);
    } else {
        localtime_r(&now, &tmv);
    }
    *h = tmv.tm_hour;
    *m = tmv.tm_min;
    *hour = tmv.tm_hour + tmv.tm_min / 60.0 + tmv.tm_sec / 3600.0;
}

/* ------------------------------------------------------------- palette --- */

/* Time-of-day looks: nebula tint, star tint, brightness, clock colour. */
static const float PAL[3][10] = {
    /* night: deep navy, cool white stars */
    { 0.80f, 0.92f, 1.18f,  0.95f, 0.98f, 1.06f,  1.00f,  0.45f, 0.60f, 0.95f },
    /* dawn / dusk: violet-pink */
    { 1.28f, 0.78f, 1.12f,  1.06f, 0.95f, 1.00f,  1.05f,  0.95f, 0.55f, 0.85f },
    /* day: brighter blue */
    { 0.78f, 1.08f, 1.50f,  1.00f, 1.00f, 1.03f,  1.22f,  0.55f, 0.80f, 1.00f },
};
static float g_pal_star[3] = { 1.0f, 1.0f, 1.0f };

static double ramp(double x, double a, double b)
{
    double k = (x - a) / (b - a);
    return k < 0.0 ? 0.0 : k > 1.0 ? 1.0 : k * k * (3.0 - 2.0 * k);
}

/* weights night/twilight/day for an hour of the day, smooth across dawn and dusk */
static void pal_weights(double h, double w[3])
{
    double day = ramp(h, 6.8, 8.0) * (1.0 - ramp(h, 17.2, 18.6));
    double tw = (1.0 - ramp(fabs(h - 6.6), 0.6, 1.6)) + (1.0 - ramp(fabs(h - 18.4), 0.7, 1.8));
    double sum;
    if (tw > 1.0) tw = 1.0;
    tw *= 1.0 - day;
    w[2] = day;
    w[1] = tw;
    w[0] = 1.0 - day - tw;
    if (w[0] < 0.0) w[0] = 0.0;
    sum = w[0] + w[1] + w[2];
    w[0] /= sum; w[1] /= sum; w[2] /= sum;
}

static void pal_mix(int mode, double hour, float out[10])
{
    double w[3] = { 0, 0, 0 };
    int i, k;
    if (mode >= 1 && mode <= 3) w[mode - 1] = 1.0;
    else pal_weights(hour, w);
    for (k = 0; k < 10; k++) {
        out[k] = 0.0f;
        for (i = 0; i < 3; i++) out[k] += (float)w[i] * PAL[i][k];
    }
}

/* --------------------------------------------------------------- clock --- */

/* A thin geometric digit font built from lines and elliptical arcs on a unit
   cell (x 0..ADV, y 0..1 up), tessellated at build time:
     1 x0 y0 x1 y1             line
     2 cx cy rx ry a0 a1       arc, degrees, swept linearly from a0 to a1
     3 x y                     dot (the colon)
     0                         end
   Glyphs 0-9, then 10 = colon. */
static const float GLYPH[11][32] = {
    { 2, .5f,.5f,.5f,.5f, 90,450, 0 },
    { 1, .42f,0,.42f,1, 1, .42f,1,.06f,.76f, 0 },
    { 2, .5f,.72f,.47f,.28f, 165,-38, 1, .87f,.548f,0,0, 1, 0,0,1,0, 0 },
    { 2, .49f,.77f,.43f,.23f, 155,-90, 2, .5f,.27f,.5f,.27f, 90,-155, 0 },
    { 1, .74f,0,.74f,1, 1, .74f,1,0,.3f, 1, 0,.3f,1,.3f, 0 },
    { 1, .9f,1,.15f,1, 1, .15f,1,.146f,.563f, 2, .5f,.33f,.5f,.33f, 135,-150, 0 },
    { 2, .5f,.32f,.5f,.32f, 180,540, 1, 0,.32f,0,.46f, 2, .55f,.46f,.55f,.54f, 180,72, 0 },
    { 1, 0,1,1,1, 1, 1,1,.34f,0, 0 },
    { 2, .5f,.77f,.4f,.23f, 270,630, 2, .5f,.27f,.5f,.27f, 90,450, 0 },
    { 2, .5f,.68f,.5f,.32f, 0,360, 1, 1,.68f,1,.54f, 2, .45f,.54f,.55f,.54f, 0,-108, 0 },
    { 3, .5f,.28f, 3, .5f,.72f, 0 },
};
static const float ADV[11] = { 1, .62f, 1, 1, 1, 1, 1, 1, 1, 1, .34f };

#define CLK_MAX_SEG 480
#define CLK_MAX_DOT 4
#define CLK_MAX_STAR 220

typedef struct {
    int nseg, ndot, nstar;
    float seg[CLK_MAX_SEG][4];          /* clip-space segments */
    float dot[CLK_MAX_DOT][2];
    float star[CLK_MAX_STAR][4];        /* x, y, phase, size 0..1 (constellation) */
    float x0, x1;                       /* horizontal extent, for the light sweep */
} clockgeo_t;

static void clk_seg(clockgeo_t *g, float ax, float ay, float bx, float by)
{
    if (g->nseg < CLK_MAX_SEG) {
        g->seg[g->nseg][0] = ax; g->seg[g->nseg][1] = ay;
        g->seg[g->nseg][2] = bx; g->seg[g->nseg][3] = by;
        g->nseg++;
    }
}

/* Lay out text centred at (cx, cy) with digit height gh (clip units) and build
   the segments; constellation stars sit on the strokes about `spacing` apart. */
static void clock_build(clockgeo_t *g, const char *txt, float cx, float cy, float gh, float aspect,
                        float spacing, int right_align)
{
    float gw = gh * 0.50f / aspect, gap = gw * 0.38f, total = 0.0f, x, carry = 0.0f;
    const char *c;
    unsigned seed = 1234;
    memset(g, 0, sizeof(*g));
    for (c = txt; *c; c++) total += ADV[*c == ':' ? 10 : *c - '0'] * gw + gap;
    total -= gap;
    x = right_align ? cx - total : cx - total * 0.5f;
    g->x0 = x;
    g->x1 = x + total;
    for (c = txt; *c; c++) {
        int k = *c == ':' ? 10 : *c - '0', i = 0;
        const float *G = GLYPH[k];
#define PX(u) (x + (u) * gw)
#define PY(v) (cy + ((v) - 0.5f) * gh)
        while (G[i] != 0.0f) {
            float pts[64][2];
            int np = 0, j;
            if (G[i] == 1.0f) {
                pts[0][0] = PX(G[i + 1]); pts[0][1] = PY(G[i + 2]);
                pts[1][0] = PX(G[i + 3]); pts[1][1] = PY(G[i + 4]);
                np = 2;
                i += 5;
            } else if (G[i] == 2.0f) {
                float a0 = G[i + 5], a1 = G[i + 6];
                int steps = (int)(fabsf(a1 - a0) / 9.0f) + 2;
                if (steps > 63) steps = 63;
                for (j = 0; j <= steps; j++) {
                    float a = (a0 + (a1 - a0) * j / steps) * 0.0174533f;
                    pts[np][0] = PX(G[i + 1] + G[i + 3] * cosf(a));
                    pts[np][1] = PY(G[i + 2] + G[i + 4] * sinf(a));
                    np++;
                }
                i += 7;
            } else {
                if (g->ndot < CLK_MAX_DOT) {
                    g->dot[g->ndot][0] = PX(G[i + 1]);
                    g->dot[g->ndot][1] = PY(G[i + 2]);
                    g->ndot++;
                }
                if (g->nstar < CLK_MAX_STAR) {
                    seed = seed * 1103515245u + 12345u;
                    g->star[g->nstar][0] = PX(G[i + 1]);
                    g->star[g->nstar][1] = PY(G[i + 2]);
                    g->star[g->nstar][2] = (float)((seed >> 8) % 6283) / 1000.0f;
                    g->star[g->nstar][3] = 0.9f;
                    g->nstar++;
                }
                i += 3;
                continue;
            }
            /* segments, and stars walked along the stroke in screen proportion */
            carry = spacing * 0.5f;
            for (j = 0; j + 1 < np; j++) {
                float dx = (pts[j + 1][0] - pts[j][0]) * aspect, dy = pts[j + 1][1] - pts[j][1];
                float len = sqrtf(dx * dx + dy * dy), u = carry;
                clk_seg(g, pts[j][0], pts[j][1], pts[j + 1][0], pts[j + 1][1]);
                while (u < len && spacing > 0.0f) {
                    if (g->nstar < CLK_MAX_STAR) {
                        float f = u / len;
                        seed = seed * 1103515245u + 12345u;
                        g->star[g->nstar][0] = pts[j][0] + (pts[j + 1][0] - pts[j][0]) * f;
                        g->star[g->nstar][1] = pts[j][1] + (pts[j + 1][1] - pts[j][1]) * f;
                        g->star[g->nstar][2] = (float)((seed >> 8) % 6283) / 1000.0f;
                        g->star[g->nstar][3] = (float)((seed >> 4) % 1000) / 1000.0f;
                        g->nstar++;
                    }
                    u += spacing;
                }
                carry = u - len;
            }
        }
#undef PX
#undef PY
        x += ADV[k] * gw + gap;
    }
}

/* Clock styles (space.conf clock_style=):
     glow   large thin digits behind the stars, a soft halo, and a slow band of
            light that sweeps across them like light on glass
     stars  the digits drawn as a constellation: twinkling stars on the strokes,
            joined by hairlines
     corner a small, brighter clock in the lower right */
enum { CLOCK_GLOW, CLOCK_STARS, CLOCK_CORNER };

static void clock_echo(GLfloat *v, int n, float dx, float dy)
{
    int i;
    for (i = 0; i < n; i++) { v[i * 3] += dx; v[i * 3 + 1] += dy; }
}

/* -------------------------------------------------------------- events --- */

typedef struct { double t0, dur; float p[3][2]; float size; } comet_t;

static void bez(const comet_t *c, double u, float *x, float *y)
{
    float a = (float)((1 - u) * (1 - u)), b = (float)(2 * u * (1 - u)), d = (float)(u * u);
    *x = a * c->p[0][0] + b * c->p[1][0] + d * c->p[2][0];
    *y = a * c->p[0][1] + b * c->p[1][1] + d * c->p[2][1];
}

static void comet_new(comet_t *c, double now)
{
    float side = frand() < 0.5f ? -1.0f : 1.0f;
    c->t0 = now;
    c->dur = 5.0 + 3.0 * frand();
    c->p[0][0] = -1.25f * side;          c->p[0][1] = 0.2f + 0.7f * frand();
    c->p[1][0] = (frand() - 0.5f) * 0.6f; c->p[1][1] = 0.4f + 0.5f * frand();
    c->p[2][0] = 1.25f * side;           c->p[2][1] = -0.2f + 0.6f * frand();
    c->size = 9.0f + 5.0f * frand();
}

#define COMET_TAIL 28

typedef struct { double t0, dur; float x0, y0, x1, y1, r, rgb[3]; } blob_t;

static void blob_new(blob_t *b, double now)
{
    static const float C[3][3] = { { 0.55f, 0.10f, 0.45f }, { 0.05f, 0.45f, 0.45f }, { 0.50f, 0.32f, 0.08f } };
    int k = (int)(frand() * 3.0f) % 3;
    b->t0 = now;
    b->dur = 40.0 + 20.0 * frand();
    b->x0 = frand() < 0.5f ? -1.4f : 1.4f;
    b->x1 = -b->x0;
    b->y0 = -0.5f + frand();
    b->y1 = -0.5f + frand();
    b->r = 0.35f + 0.25f * frand();
    memcpy(b->rgb, C[k], sizeof(b->rgb));
}

/* Warp: a smooth 1.6 s pulse (sin^2), started by a hard acceleration. */
#define WARP_SECS 1.6

static void set_layer_uniforms(const prog_t *P, float t, const layer_t *L, float roll, float aspect,
                               float zoom, float bright, float rush, float trail, float dlat,
                               float streak)
{
    glUseProgram(P->p);
    glUniform1f(P->u_t, t);
    glUniform1f(P->u_dist, (float)L->dist);
    glUniform1f(P->u_lat, (float)L->lat);
    glUniform1f(P->u_roll, roll);
    glUniform1f(P->u_aspect, aspect);
    glUniform1f(P->u_zoom, zoom);
    glUniform1f(P->u_wander, L->wander);
    glUniform1f(P->u_maxsize, L->maxsize);
    glUniform1f(P->u_bright, bright);
    glUniform1f(P->u_rush, rush);
    glUniform3f(P->u_pal, g_pal_star[0], g_pal_star[1], g_pal_star[2]);
    glUniform1f(P->u_trail, trail);
    glUniform1f(P->u_dlat, dlat);
    if (P->u_streak >= 0) glUniform1f(P->u_streak, streak);
}

static void bind_layer(const layer_t *L, int stride_verts)
{
    GLsizei st = (GLsizei)(stride_verts * VSTRIDE * sizeof(GLfloat));
    glBindBuffer(GL_ARRAY_BUFFER, L->vbo);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, st, (const void *)0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, st, (const void *)(4 * sizeof(GLfloat)));
    if (stride_verts == 1 && L->streaks) {
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, st, (const void *)(8 * sizeof(GLfloat)));
    } else {
        glDisableVertexAttribArray(2);
        glVertexAttrib1f(2, 0.0f);
    }
}

int main(int argc, char **argv)
{
    int W = 1280, H = 720, i, demo = 0, carplay = 0, calm = 0, cp_was_visible = 0, by_camera = 0, by_key = 0,
        pressed = 0, held = 0, in_app = getenv("SS_APP") && !strcmp(getenv("SS_APP"), "1");
    double press_t = 0.0;
    double max_seconds = 0.0;
    const char *input = "/tmp/ss_space_input";
    const char *why = "stopped";
    char who[64] = "";
    Display *dpy;
    Window win;
    EGLDisplay ed;
    EGLConfig cfg;
    EGLSurface es;
    EGLContext ctx;
    EGLint n = 0;
    GLuint bg_prog, bg_vbo, neb, blit_prog, neb_fbo = 0, neb_rt = 0;
    GLint blit_tex;
    int bgmode = 0, NW, NH, nebdiv = NEB_DIV, neb565 = 0, nebevery = NEB_EVERY;
    unsigned long frame_no = 0;
    GLint bu_off, bu_off2, bu_aspect, bu_tex, bu_tint, bu_bright, bu_blob, bu_blobc, bu_aspect2;
    double t0, tprev, next_input = 0.0, next_log, next_watch, next_state, bg_u = 0.0, bg_v = 0.0;
    double frames_log = 0, worst = 0.0, zoom_sp = 0.0, bg_yaw = 0.0;
    int jank = 0, mask = 15;   /* --layers: 1 nebula, 2 dust, 4 stars, 8 near (diagnostics) */
    drive_t drive = { 0.0, 0.0 };
    conf_t conf;
    float pal[10];
    GLuint flat_prog, clock_vbo, comet_vbo;
    GLint fu_col, fu_point, fu_size;
    static GLfloat clock_vtx[3 * 2 * CLK_MAX_SEG];
    static clockgeo_t clk;
    GLfloat comet_buf[3 * COMET_TAIL];
    int clock_key = -1, comet_on = 0, blob_on = 0;
    comet_t comet = { 0, 1, { { 0, 0 }, { 0, 0 }, { 0, 0 } }, 1 };
    blob_t blob = { 0, 1, 0, 0, 0, 0, 1, { 0, 0, 0 } };
    double next_conf = 0.0, next_keys = 0.0, next_comet, next_blob, warp_t0 = -100.0, sp_hist_t = 0.0, sp_hist = 0.0;
    static const GLfloat QUAD[] = { -1, -1, 1, -1, -1, 1, 1, 1 };

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--demo")) demo = 1;
        else if (!strcmp(argv[i], "--calm")) calm = 1;
        else if (!strcmp(argv[i], "--carplay")) carplay = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) max_seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) input = argv[++i];
        else if (!strcmp(argv[i], "--layers") && i + 1 < argc) mask = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--bg-direct")) bgmode = 1;
        else if (!strcmp(argv[i], "--neb565")) neb565 = 1;
        else if (!strcmp(argv[i], "--nebevery") && i + 1 < argc) nebevery = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--nebdiv") && i + 1 < argc) nebdiv = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--panel") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &W, &H) != 2) return 2;
        } else {
            printf("usage: ss_space [--demo] [--calm] [--carplay] [--input FILE]\n"
                   "                [--seconds N] [--panel WxH]\n"
                   "  --demo     synthetic drive instead of the input file\n"
                   "  --calm     slower, dimmer motion\n"
                   "  --carplay  hide CarPlay on start; bring it back on exit if it was showing\n"
                   "  input file: \"speed_kmh yaw_deg_per_s\", default /tmp/ss_space_input\n");
            return strcmp(argv[i], "--help") ? 2 : 0;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    if (state_flag("camera") == 1) { printf("ss_space: reverse camera active, not starting\n"); return 6; }
    if (carplay) cp_was_visible = (state_flag("hidden") == 0);

    dpy = XOpenDisplay(NULL);
    if (!dpy) { printf("ss_space: no X display\n"); return 3; }
    XSetErrorHandler(on_xerr);
    if (stack_check(dpy, None, W, H, who, sizeof(who)) == 1) {
        printf("ss_space: reverse camera window up, not starting\n");
        XCloseDisplay(dpy);
        return 6;
    }
    {
        XSetWindowAttributes swa;
        odh_guard guard;
        memset(&swa, 0, sizeof(swa));
        swa.override_redirect = True;
        swa.background_pixel = BlackPixel(dpy, DefaultScreen(dpy));
        swa.event_mask = ButtonPressMask | ButtonReleaseMask | KeyPressMask;
        win = XCreateWindow(dpy, DefaultRootWindow(dpy), 0, 0, (unsigned)W, (unsigned)H, 0,
                            CopyFromParent, InputOutput, CopyFromParent,
                            CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
        XStoreName(dpy, win, "ss_space");
        XMapRaised(dpy, win);
        XSync(dpy, False);
        odh_guard_init(&guard, dpy, win);     /* the push that ends us must not reach the factory too */
    }
    if (carplay) touch_file("/tmp/genesis_carplay_hide");

    ed = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (ed == EGL_NO_DISPLAY || !eglInitialize(ed, NULL, NULL)) { printf("ss_space: EGL init failed\n"); return 4; }
    {
        EGLint want[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
        EGLint cattr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
        if (!eglChooseConfig(ed, want, &cfg, 1, &n) || n < 1) { printf("ss_space: no config\n"); return 4; }
        es = eglCreateWindowSurface(ed, cfg, (EGLNativeWindowType)win, NULL);
        ctx = eglCreateContext(ed, cfg, EGL_NO_CONTEXT, cattr);
        if (es == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(ed, es, es, ctx)) {
            printf("ss_space: EGL surface/context failed\n");
            return 4;
        }
        eglSwapInterval(ed, 1);
    }

    for (i = 0; i < 3; i++)
        if (!layer_init(&g_layers[i])) { printf("ss_space: layer %s failed\n", g_layers[i].name); return 5; }
    bg_prog = link2(BG_VS, BG_FS, "a_pos", NULL);
    neb = make_nebula();
    if (!bg_prog || !neb) { printf("ss_space: background failed\n"); return 5; }
    bu_off = glGetUniformLocation(bg_prog, "u_off");
    bu_off2 = glGetUniformLocation(bg_prog, "u_off2");
    bu_aspect = glGetUniformLocation(bg_prog, "u_aspect");
    bu_tex = glGetUniformLocation(bg_prog, "u_tex");
    bu_tint = glGetUniformLocation(bg_prog, "u_tint");
    bu_bright = glGetUniformLocation(bg_prog, "u_bright");
    bu_blob = glGetUniformLocation(bg_prog, "u_blob");
    bu_blobc = glGetUniformLocation(bg_prog, "u_blobc");
    bu_aspect2 = glGetUniformLocation(bg_prog, "u_aspect2");
    blit_prog = link2(BLIT_VS, BLIT_FS, "a_pos", NULL);
    if (!blit_prog) { printf("ss_space: blit failed\n"); return 5; }
    blit_tex = glGetUniformLocation(blit_prog, "u_tex");
    if (nebdiv < 1) nebdiv = 1;
    NW = W / nebdiv;
    NH = H / nebdiv;
    if (!bgmode) {
        glGenTextures(1, &neb_rt);
        glBindTexture(GL_TEXTURE_2D, neb_rt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, NW, NH, 0, GL_RGB,
                     neb565 ? GL_UNSIGNED_SHORT_5_6_5 : GL_UNSIGNED_BYTE, NULL);
        glGenFramebuffers(1, &neb_fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, neb_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, neb_rt, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            printf("ss_space: nebula target incomplete; drawing it directly\n");
            bgmode = 1;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    flat_prog = link2(FLAT_VS, FLAT_FS, "a_pos", "a_a");
    if (!flat_prog) { printf("ss_space: flat program failed\n"); return 5; }
    fu_col = glGetUniformLocation(flat_prog, "u_col");
    fu_point = glGetUniformLocation(flat_prog, "u_point");
    fu_size = glGetUniformLocation(flat_prog, "u_size");
    glGenBuffers(1, &clock_vbo);
    glGenBuffers(1, &comet_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, comet_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(comet_buf), NULL, GL_DYNAMIC_DRAW);
    conf_read(SPACE_CONF, &conf);
    glGenBuffers(1, &bg_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, bg_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(QUAD), QUAD, GL_STATIC_DRAW);
    glViewport(0, 0, W, H);
    glDisable(GL_DEPTH_TEST);
    glLineWidth(2.0f);
    printf("ss_space: running %dx%d demo=%d calm=%d carplay=%d was_visible=%d (touch or key to exit)\n",
           W, H, demo, calm, carplay, cp_was_visible);

    ss_keys_open();
    t0 = tprev = now_s();
    next_log = t0 + 10.0;
    next_watch = t0 + 0.1;
    next_state = t0 + 0.5;
    next_comet = t0 + 18.0 + 10.0 * frand();
    next_blob = t0 + 35.0 + 30.0 * frand();
    while (!g_stop) {
        double now = now_s(), dt = now - tprev, t = now - t0;
        double motion = calm ? 0.45 : 1.0, bright = calm ? 0.65 : 1.0, zk, sp0;
        float tw = (float)fmod(t, 20000.0), aspect = (float)W / (float)H, zoom, rush;
        double hour, warp = 0.0;
        int hh, mm;
        tprev = now;
        if (dt > 0.1) dt = 0.1;
        if (dt * 1000.0 > 25.0 && frames_log > 0) jank++;
        if (dt > worst) worst = dt;

        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == KeyPress) { g_stop = 1; why = "touch"; }
            /* a tap ends it on release; under the Screensavers app a hold of
               0.7 s asks for this screensaver's settings (exit 30) */
            else if (ev.type == ButtonPress) { pressed = 1; press_t = now; }
            else if (ev.type == ButtonRelease && pressed) { g_stop = 1; why = "touch"; }
        }
        if (pressed && !g_stop && now - press_t >= 0.7) {
            g_stop = 1;
            if (in_app) { held = 1; why = "hold"; } else why = "touch";
        }
        if (max_seconds > 0.0 && t >= max_seconds) { g_stop = 1; why = "time"; }
        /* a physical button: leave, and let the factory act on it (no CarPlay
           comeback, which would cover what the button opened) */
        if (now >= next_keys) {
            next_keys = now + 0.05;
            int kc = -1, cls = ss_keys_poll(&kc);
            if (cls != HK_NONE && t > 0.4) {
                g_stop = 1; by_key = cls; why = hk_name(cls);
                printf("ss_space: %s (code %d)\n", why, kc);
            }
        }
        /* Yield to the camera and to anything the factory raises over us. The
           first 2 s are a grace period while CarPlay unmaps itself. */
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

        if (demo) demo_drive(t, &drive);
        else if (now >= next_input) { file_drive(input, &drive); next_input = now + 0.2; }

        if (now >= next_conf) { conf_read(SPACE_CONF, &conf); next_conf = now + 2.0; }
        motion *= conf.reaction;
        local_hm(&conf, &hh, &mm, &hour);
        pal_mix(conf.color, hour, pal);
        g_pal_star[0] = pal[3]; g_pal_star[1] = pal[4]; g_pal_star[2] = pal[5];
        bright *= pal[6];

        /* lens follows a quick-smoothed speed */
        zk = 1.0 - exp(-dt / 0.7);
        zoom_sp += (drive.speed_kmh - zoom_sp) * zk;
        bg_yaw += (drive.yaw_dps - bg_yaw) * (1.0 - exp(-dt / 1.2));
        sp0 = zoom_sp / 130.0;
        if (sp0 > 1.5) sp0 = 1.5;

        /* warp jump: a hard acceleration (15 km/h within 2.5 s above 30 km/h,
           read off the smoothed speed) starts one smooth pulse; 25 s apart */
        if (now - sp_hist_t >= 2.5) {
            if (conf.events && sp_hist_t > 0.0 && zoom_sp >= 30.0 && zoom_sp - sp_hist >= 15.0 &&
                now - warp_t0 > 25.0)
                warp_t0 = now;
            sp_hist = zoom_sp;
            sp_hist_t = now;
        }
        if (now - warp_t0 < WARP_SECS) {
            double x = sin(3.14159265 * (now - warp_t0) / WARP_SECS);
            warp = x * x * (motion > 1.0 ? 1.0 : motion);
        }
        zoom = (float)(ZOOM_BASE / ((1.0 + ZOOM_SPEED * sp0 * motion) * (1.0 + 0.30 * warp)));
        rush = (float)((sp0 > 1.0 ? 1.0 : sp0) * RUSH_SPEED * (motion > 1.0 ? 1.0 : motion));

        glClear(GL_COLOR_BUFFER_BIT);

        /* background: opaque; the far sky turns with the car, slower than stars */
        bg_u += (0.0015 - 0.15 * bg_yaw * 0.0174533 * motion) * dt;
        bg_v += 0.0008 * dt;
        bg_u = fmod(bg_u + 1.0, 1.0);
        bg_v = fmod(bg_v, 1.0);
        glDisable(GL_BLEND);
        glUseProgram(bg_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, neb);
        glUniform1i(bu_tex, 0);
        glUniform2f(bu_off, (float)bg_u, (float)bg_v);
        /* the finer cloud layer drifts faster: depth in the background too */
        glUniform2f(bu_off2, (float)fmod(bg_u * 2.2 + 0.31, 1.0), (float)fmod(bg_v * 1.7 + 0.17, 1.0));
        glUniform1f(bu_aspect, aspect);
        glUniform3f(bu_tint, pal[0] * (0.95f + 0.05f * (float)sin(t * 0.05)), pal[1],
                    pal[2] * (1.0f + 0.06f * (float)sin(t * 0.037)));
        glUniform1f(bu_bright, (float)(bright * (1.0 - 0.15 * rush)));
        glUniform1f(bu_aspect2, aspect);
        /* drifting nebula event */
        if (!blob_on && conf.events && now >= next_blob) { blob_new(&blob, now); blob_on = 1; }
        if (blob_on) {
            double u = (now - blob.t0) / blob.dur, env = sin(3.14159265 * (u > 1.0 ? 1.0 : u));
            glUniform4f(bu_blob, blob.x0 + (blob.x1 - blob.x0) * (float)u, blob.y0 + (blob.y1 - blob.y0) * (float)u,
                        blob.r, (float)(env * env * 0.9));
            glUniform3f(bu_blobc, blob.rgb[0], blob.rgb[1], blob.rgb[2]);
            if (u >= 1.0) { blob_on = 0; next_blob = now + 60.0 + 90.0 * frand(); }
        } else {
            glUniform4f(bu_blob, 0.0f, 0.0f, 1.0f, 0.0f);
            glUniform3f(bu_blobc, 0.0f, 0.0f, 0.0f);
        }
        glBindBuffer(GL_ARRAY_BUFFER, bg_vbo);
        glEnableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
        glDisableVertexAttribArray(2);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (const void *)0);
        if ((mask & 1) && bgmode) {
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        } else if (mask & 1) {
            if (nebevery < 1 || frame_no % (unsigned long)nebevery == 0) {
                glBindFramebuffer(GL_FRAMEBUFFER, neb_fbo);
                glViewport(0, 0, NW, NH);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glViewport(0, 0, W, H);
            }
            glUseProgram(blit_prog);
            glBindTexture(GL_TEXTURE_2D, neb_rt);
            glUniform1i(blit_tex, 0);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }

        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);

        /* clock, behind the stars; geometry rebuilt when the minute or style changes */
        if (conf.clock) {
            int key = hh * 100 + mm + (conf.clock24 ? 10000 : 0) + conf.clock_style * 100000;
            float cr = pal[7], cg = pal[8], cb = pal[9], ox, sweep = -9.0f;
            int nv = 0, k;
            if (key != clock_key) {
                char txt[8];
                int h12 = hh % 12 == 0 ? 12 : hh % 12;
                if (conf.clock24) snprintf(txt, sizeof(txt), "%02d:%02d", hh, mm);
                else snprintf(txt, sizeof(txt), "%d:%02d", h12, mm);
                if (conf.clock_style == CLOCK_CORNER)
                    clock_build(&clk, txt, 0.93f, -0.80f, 0.13f, aspect, 0.0f, 1);
                else
                    clock_build(&clk, txt, 0.0f, 0.03f, 0.56f, aspect,
                                conf.clock_style == CLOCK_STARS ? 0.085f : 0.0f, 0);
                clock_key = key;
            }
            /* a touch of parallax: the clock sits between the nebula and the stars */
            ox = (float)(-bg_yaw * 0.0025 * motion);
            if (ox > 0.05f) ox = 0.05f;
            if (ox < -0.05f) ox = -0.05f;
            if (conf.clock_style == CLOCK_GLOW) {
                double ph = fmod(t, 15.0);
                if (ph < 5.0) sweep = clk.x0 - 0.35f + (clk.x1 - clk.x0 + 0.7f) * (float)(ph / 5.0);
            }
            for (k = 0; k < clk.nseg && nv + 2 <= CLK_MAX_SEG * 2; k++) {
                int e;
                for (e = 0; e < 2; e++) {
                    float x = clk.seg[k][e * 2], y = clk.seg[k][e * 2 + 1], a = 1.0f, d;
                    if (conf.clock_style == CLOCK_GLOW) {
                        float top = (y + 0.25f) / 0.56f;          /* lit from above */
                        a = 0.7f + 0.5f * (top < 0.0f ? 0.0f : top > 1.0f ? 1.0f : top);
                        d = (x - sweep) / 0.10f;
                        a *= 1.0f + 2.2f * expf(-d * d);
                    }
                    clock_vtx[nv * 3] = x + ox;
                    clock_vtx[nv * 3 + 1] = y;
                    clock_vtx[nv * 3 + 2] = a;
                    nv++;
                }
            }
            glUseProgram(flat_prog);
            glUniform1f(fu_point, 0.0f);
            glUniform1f(fu_size, 1.0f);
            glBindBuffer(GL_ARRAY_BUFFER, clock_vbo);
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nv * 3 * sizeof(GLfloat)), clock_vtx, GL_STREAM_DRAW);
            glEnableVertexAttribArray(0);
            glEnableVertexAttribArray(1);
            glDisableVertexAttribArray(2);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 3 * sizeof(GLfloat), (const void *)0);
            glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 3 * sizeof(GLfloat), (const void *)(2 * sizeof(GLfloat)));
            if (conf.clock_style == CLOCK_STARS) {
                /* hairlines between the stars */
                glUniform3f(fu_col, cr * 0.10f, cg * 0.10f, cb * 0.10f);
                glLineWidth(1.0f);
                glDrawArrays(GL_LINES, 0, nv);
            } else {
                float big = conf.clock_style == CLOCK_CORNER ? 0.10f : 0.05f;
                float line_k = conf.clock_style == CLOCK_CORNER ? 0.45f : 0.20f;
                glUniform3f(fu_col, cr * big, cg * big, cb * big);          /* soft halo */
                glLineWidth(conf.clock_style == CLOCK_CORNER ? 4.0f : 7.0f);
                glDrawArrays(GL_LINES, 0, nv);
                if (conf.clock_style == CLOCK_GLOW) {
                    /* depth: a dim echo of the strokes just below and behind */
                    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 3 * sizeof(GLfloat), (const void *)0);
                    glUniform3f(fu_col, cr * 0.06f, cg * 0.06f, cb * 0.06f);
                    glLineWidth(2.0f);
                    clock_echo(clock_vtx, nv, 0.006f / aspect, -0.010f);
                    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nv * 3 * sizeof(GLfloat)), clock_vtx, GL_STREAM_DRAW);
                    glDrawArrays(GL_LINES, 0, nv);
                    clock_echo(clock_vtx, nv, -0.006f / aspect, 0.010f);
                    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nv * 3 * sizeof(GLfloat)), clock_vtx, GL_STREAM_DRAW);
                }
                glUniform3f(fu_col, cr * line_k, cg * line_k, cb * line_k);       /* the hairline */
                glLineWidth(conf.clock_style == CLOCK_CORNER ? 1.5f : 2.0f);
                glDrawArrays(GL_LINES, 0, nv);
            }
            glLineWidth(2.0f);
            /* points: the colon's dots, or every star of the constellation */
            nv = 0;
            if (conf.clock_style == CLOCK_STARS) {
                for (k = 0; k < clk.nstar; k++) {
                    float sz = clk.star[k][3];
                    clock_vtx[nv * 3] = clk.star[k][0] + ox;
                    clock_vtx[nv * 3 + 1] = clk.star[k][1];
                    clock_vtx[nv * 3 + 2] = (0.35f + 0.65f * sz) *
                        (0.6f + 0.4f * (float)sin(t * (0.9 + 1.4 * sz) + clk.star[k][2]));
                    nv++;
                }
            } else {
                for (k = 0; k < clk.ndot; k++) {
                    clock_vtx[nv * 3] = clk.dot[k][0] + ox;
                    clock_vtx[nv * 3 + 1] = clk.dot[k][1];
                    clock_vtx[nv * 3 + 2] = 1.0f;
                    nv++;
                }
            }
            if (nv) {
                float pk = conf.clock_style == CLOCK_STARS ? 1.0f : conf.clock_style == CLOCK_CORNER ? 0.55f : 0.75f;
                glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nv * 3 * sizeof(GLfloat)), clock_vtx, GL_STREAM_DRAW);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 3 * sizeof(GLfloat), (const void *)0);
                glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 3 * sizeof(GLfloat), (const void *)(2 * sizeof(GLfloat)));
                glUniform1f(fu_point, 1.0f);
                glUniform1f(fu_size, conf.clock_style == CLOCK_STARS ? 14.0f : conf.clock_style == CLOCK_CORNER ? 8.0f : 18.0f);
                glUniform3f(fu_col, (0.7f + 0.3f * cr) * pk, (0.7f + 0.3f * cg) * pk, (0.7f + 0.3f * cb) * pk);
                glDrawArrays(GL_POINTS, 0, nv);
            }
        }

        for (i = 0; i < 3; i++) {
            layer_t *L = &g_layers[i];
            double k = 1.0 - exp(-dt / L->tau), sp, vz, vlat, roll, trail, dlat, streak, b;
            L->speed += (drive.speed_kmh - L->speed) * k;
            L->yaw   += (drive.yaw_dps - L->yaw) * k;
            sp = L->speed / 130.0;
            if (sp > 1.5) sp = 1.5;
            /* idle drift forward even when parked; speed pours the field at you */
            vz = (FLOW_IDLE + FLOW_SPEED * L->flow * sp) * motion;
            /* turning right slides the field left; nearer stars slide more via 1/d */
            vlat = -(L->yaw * 0.0174533) * SLIDE_YAW * motion;
            L->dist = fmod(L->dist + vz * dt, 1.0);
            L->lat  = fmod(L->lat + vlat * dt + 4.0, 4.0);
            roll = -L->yaw * ROLL_YAW * motion;
            if (roll > ROLL_MAX) roll = ROLL_MAX;
            if (roll < -ROLL_MAX) roll = -ROLL_MAX;
            trail = vz * TRAIL_SEC * (1.0 + 3.0 * warp);
            dlat = -vlat * TRAIL_SEC;
            streak = (fabs(trail) + fabs(dlat) - 0.006) / 0.03;
            if (streak < 0.0) streak = 0.0;
            if (streak > 1.0) streak = 1.0;
            b = bright * (1.0 + 0.25 * (sp > 1.0 ? 1.0 : sp)) * (1.0 + 0.3 * warp);

            if (!(mask & (2 << i))) continue;
            set_layer_uniforms(&L->pts, tw, L, (float)roll, aspect, zoom, (float)b, rush,
                               0.0f, 0.0f, 0.0f);
            bind_layer(L, L->streaks ? 2 : 1);
            glDrawArrays(GL_POINTS, 0, L->n);
            if (L->streaks && streak > 0.0) {
                set_layer_uniforms(&L->lines, tw, L, (float)roll, aspect, zoom, (float)b, rush,
                                   (float)trail, (float)dlat, (float)streak);
                bind_layer(L, 1);
                glDrawArrays(GL_LINES, 0, L->n * 2);
            }
        }

        /* comet: a glowing head and a fading tail along a gentle arc */
        if (!comet_on && conf.events && now >= next_comet) { comet_new(&comet, now); comet_on = 1; }
        if (comet_on) {
            double u = (now - comet.t0) / comet.dur;
            int k;
            if (u >= 1.0 + 0.5) {
                comet_on = 0;
                next_comet = now + 45.0 + 75.0 * frand();
            } else {
                for (k = 0; k < COMET_TAIL; k++) {
                    double uk = u - k * 0.012;
                    float x, y;
                    bez(&comet, uk < 0.0 ? 0.0 : uk, &x, &y);
                    comet_buf[k * 3] = x;
                    comet_buf[k * 3 + 1] = y;
                    comet_buf[k * 3 + 2] = (float)((1.0 - (double)k / COMET_TAIL) * (1.0 - (double)k / COMET_TAIL)) *
                                           (float)(bright > 1.2 ? 1.2 : bright);
                }
                glUseProgram(flat_prog);
                glBindBuffer(GL_ARRAY_BUFFER, comet_vbo);
                glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(comet_buf), comet_buf);
                glEnableVertexAttribArray(0);
                glEnableVertexAttribArray(1);
                glDisableVertexAttribArray(2);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 3 * sizeof(GLfloat), (const void *)0);
                glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 3 * sizeof(GLfloat), (const void *)(2 * sizeof(GLfloat)));
                glUniform1f(fu_point, 0.0f);
                glUniform3f(fu_col, 0.55f, 0.80f, 1.0f);
                glLineWidth(3.0f);
                glDrawArrays(GL_LINE_STRIP, 0, COMET_TAIL);
                glLineWidth(2.0f);
                if (u <= 1.0) {
                    glUniform1f(fu_point, 1.0f);
                    glUniform1f(fu_size, comet.size * 2.0f);
                    glUniform3f(fu_col, 0.95f, 0.98f, 1.0f);
                    glDrawArrays(GL_POINTS, 0, 1);
                }
            }
        }

        eglSwapBuffers(ed, es);
        frame_no++;
        frames_log++;
        if (now >= next_log) {
            printf("ss_space: fps=%.1f jank=%d worst=%.1fms speed=%.0f yaw=%.1f\n",
                   frames_log / 10.0, jank, worst * 1000.0, drive.speed_kmh, drive.yaw_dps);
            frames_log = 0; jank = 0; worst = 0.0;
            next_log = now + 10.0;
        }
    }

    eglMakeCurrent(ed, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(ed, ctx);
    eglDestroySurface(ed, es);
    eglTerminate(ed);
    XDestroyWindow(dpy, win);
    XSync(dpy, False);
    XCloseDisplay(dpy);
    /* Never ask CarPlay back over the camera, or if it was not showing before. */
    if (carplay && cp_was_visible && !by_camera && !by_key) touch_file("/tmp/genesis_carplay_show");
    printf("ss_space: exit (%s%s%s)\n", why, who[0] && !strcmp(why, "covered") ? " by " : "",
           !strcmp(why, "covered") ? who : "");
    /* Started from the Apps dashboard: HOME, a factory button, the camera or
       a factory screen raised over us all mean the factory has the screen now, so
       the dashboard must not map itself back over it (it exits on 20). A touch or
       the knob returns to the dashboard. */
    if (((getenv("AO_DRIVE") && !strcmp(getenv("AO_DRIVE"), "1")) || in_app) &&
        (by_key >= HK_NAV || by_camera || !strcmp(why, "covered"))) {
        printf("ss_space: leaving to the factory (exit %d)\n", AD_RC_FACTORY);
        return AD_RC_FACTORY;
    }
    if (held) { printf("ss_space: settings requested (exit 30)\n"); return 30; }
    return 0;
}
