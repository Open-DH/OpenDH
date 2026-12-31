/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ss_app — the Screensavers app: one card in the Apps dashboard that
 * opens a picker of every screensaver, plays the one you tap, and gives each
 * one a settings page.
 *
 *   picker    four cards (Space, River, Aurora, Topo) with a still of each.
 *             The curated consumer build (-DODH_NO_TOPO) omits Topo: three
 *             cards (Space, River, Aurora), no ss_topo program or settings.
 *             Tap: play.  Hold a card, or tap its Settings button: settings.
 *             Knob: turn to choose, press to play, hold the knob for settings.
 *   playing   the screensaver runs as our child and owns the panel; we unmap.
 *             It exits 0 on a tap or the knob (back to the picker), 30 on a
 *             long press (that screensaver's settings page), 20 on HOME, a
 *             factory button, the camera or a factory screen (we exit 20 too,
 *             so the dashboard does not come back over the factory screen).
 *   settings  one row per setting, each a row of choices.  A change is written
 *             to the screensaver's conf file at once.  "Back to <name>" plays it
 *             again; "< Screensavers" returns to the picker.
 *
 * Exit codes (the Apps applet contract, ad_applets.c): 0 back to the
 * dashboard, 20 leave to the factory.
 *
 * Settings files live beside the programs (/home/meego/genesis_space/<id>.conf),
 * key=value, re-read by the screensavers (Space every 2 s, the others at start
 * and every 2 s). Unknown keys in a file are kept.
 *
 * Drawing: the Apps GL helpers (ad_gl.c: EGL + ES2 textured quads, factory
 * fonts through Xft). We draw only when something changes; idle costs a poll().
 */
#define _GNU_SOURCE
#include "ad_gl.h"
#include "odh_hardkeys.h"
#include "odh_guard.h"
#include "odh_input.h"
#include "ss_thumbs.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PW 1280
#define PH 720
#define RC_FACTORY AD_RC_FACTORY      /* 20 */
#define RC_SETTINGS 30                /* a screensaver asks for its settings */
#define HOLD_MS 600                   /* long press on a card                */

/* --------------------------------------------------------------- model --- */

typedef struct {
    const char *key, *label;
    int n;
    const char *val[4], *lab[4];
    int def;
} opt_t;

static const opt_t REACTION = { "reaction", "Reaction to driving", 4,
    { "0.5", "1.0", "1.5", "2.0" }, { "Gentle", "Normal", "Strong", "Wild" }, 1 };
static const opt_t BRIGHT = { "bright", "Brightness", 3,
    { "0.7", "1.0", "1.2" }, { "Dim", "Normal", "Bright" }, 1 };
static const opt_t MUSIC = { "music", "Move with the music", 2,
    { "1", "0" }, { "On", "Off" }, 0 };

static const opt_t SPACE_OPTS[] = {
    { "clock", "Clock", 2, { "1", "0" }, { "On", "Off" }, 0 },
    { "clock_style", "Clock style", 3, { "glow", "stars", "corner" },
      { "Glow", "Constellation", "Corner" }, 0 },
    { "clock24", "Clock format", 2, { "0", "1" }, { "12-hour", "24-hour" }, 0 },
    { "color", "Colours", 4, { "auto", "night", "twilight", "day" },
      { "By time", "Night", "Dusk", "Day" }, 0 },
    { "reaction", "Reaction to driving", 4, { "0.5", "1.0", "1.5", "2.0" },
      { "Gentle", "Normal", "Strong", "Wild" }, 1 },
    { "events", "Comets and nebulae", 2, { "1", "0" }, { "On", "Off" }, 0 },
};

typedef struct {
    const char *id, *name, *sub, *exec, *args;
    const opt_t *opts[8];
    int nopts;
    const unsigned char *thumb;
} saver_t;

static saver_t SAVERS[] = {
    { "space", "Space", "Drift through the stars", "launch", "", { 0 }, 0, thumb_space },
    { "river", "River", "Moonlit currents", "ss_river", "--carplay",
      { &REACTION, &BRIGHT, &MUSIC }, 3, thumb_river },
    { "aurora", "Aurora", "Northern lights", "ss_aurora", "--carplay",
      { &REACTION, &BRIGHT, &MUSIC }, 3, thumb_aurora },
#ifndef ODH_NO_TOPO
    { "topo", "Topo", "Your route on a map", "ss_topo", "--carplay",
      { &REACTION, &BRIGHT }, 2, thumb_topo },
#endif
};
#define NSAVERS ((int)(sizeof(SAVERS) / sizeof(SAVERS[0])))

static const char *g_dir = "/home/meego/genesis_space";

/* ---------------------------------------------------------- conf files --- */

#define CONF_MAX 48

static int conf_load(const char *id, char keys[][40], char vals[][80])
{
    char path[256], line[160];
    int n = 0;
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s.conf", g_dir, id);
    f = fopen(path, "r");
    if (!f) return 0;
    while (n < CONF_MAX && fgets(line, sizeof(line), f)) {
        char *v = strchr(line, '='), *e;
        if (!v || line[0] == '#') continue;
        *v++ = 0;
        for (e = v + strlen(v); e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '); ) *--e = 0;
        snprintf(keys[n], 40, "%.39s", line);
        snprintf(vals[n], 80, "%.79s", v);
        n++;
    }
    fclose(f);
    return n;
}

/* index of the current choice for opt in the saver's file (default if unset) */
static int conf_choice(const saver_t *s, const opt_t *o)
{
    char keys[CONF_MAX][40], vals[CONF_MAX][80];
    int n = conf_load(s->id, keys, vals), i, k;
    for (i = 0; i < n; i++) {
        if (strcmp(keys[i], o->key)) continue;
        for (k = 0; k < o->n; k++) {
            char *end;
            double a = strtod(vals[i], &end), b = atof(o->val[k]);
            if (!strcmp(vals[i], o->val[k])) return k;
            if (end != vals[i] && !*end && fabs(a - b) < 1e-6) return k;
        }
    }
    return o->def;
}

/* set key=val, keeping every other line; tmp + rename so a reader never sees half */
static int conf_set(const saver_t *s, const char *key, const char *val)
{
    char keys[CONF_MAX][40], vals[CONF_MAX][80], path[256], tmp[264];
    int n = conf_load(s->id, keys, vals), i, found = 0;
    FILE *f;
    for (i = 0; i < n; i++)
        if (!strcmp(keys[i], key)) { snprintf(vals[i], 80, "%s", val); found = 1; }
    if (!found && n < CONF_MAX) {
        snprintf(keys[n], 40, "%s", key);
        snprintf(vals[n], 80, "%s", val);
        n++;
    }
    snprintf(path, sizeof(path), "%s/%s.conf", g_dir, s->id);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "w");
    if (!f) { printf("ss_app: cannot write %s: %s\n", tmp, strerror(errno)); return -1; }
    fprintf(f, "# %s settings, written by the Screensavers app\n", s->name);
    for (i = 0; i < n; i++) fprintf(f, "%s=%s\n", keys[i], vals[i]);
    if (fclose(f) != 0 || rename(tmp, path) != 0) {
        printf("ss_app: cannot save %s: %s\n", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    printf("ss_app: %s %s=%s\n", s->id, key, val);
    return 0;
}

/* ------------------------------------------------------------- drawing --- */

#define C_SNOW   ADRGB_(0xF2, 0xF4, 0xF6)
#define C_DIM    ADRGB_(0x9A, 0xA4, 0xAF)
#define C_FAINT  ADRGB_(0x63, 0x6D, 0x78)
#define C_INK    ADRGB_(0x14, 0x18, 0x1D)
#define F_HEAD   "NewHDB"
#define F_BODY   "NewHDR"

typedef struct { char s[64]; const char *fam; int px; ADTex t; } txt_t;
static txt_t g_txt[160];
static int g_ntxt;
static ADGl g_gl;

static const ADTex *text(const char *s, const char *fam, int px)
{
    int i;
    for (i = 0; i < g_ntxt; i++)
        if (g_txt[i].px == px && g_txt[i].fam == fam && !strcmp(g_txt[i].s, s)) return &g_txt[i].t;
    if (g_ntxt >= (int)(sizeof(g_txt) / sizeof(g_txt[0]))) return NULL;
    snprintf(g_txt[g_ntxt].s, sizeof(g_txt[0].s), "%s", s);
    g_txt[g_ntxt].fam = fam;
    g_txt[g_ntxt].px = px;
    if (adgl_text_tex(&g_gl, &g_txt[g_ntxt].t, s, fam, px) != 0) return NULL;
    return &g_txt[g_ntxt++].t;
}

/* align: 0 left, 1 centre, 2 right */
static void put_text(const char *s, const char *fam, int px, float x, float base, int align,
                     ADRGB c, float a)
{
    const ADTex *t = text(s, fam, px);
    if (!t) return;
    if (align == 1) x -= t->adv * 0.5f;
    else if (align == 2) x -= t->adv;
    adgl_text(&g_gl, t, x, base, 1.0f, c, a);
}

static float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }

/* signed distance to a rounded box centred at 0 */
static float rbox(float x, float y, float hw, float hh, float r)
{
    float qx = fabsf(x) - hw + r, qy = fabsf(y) - hh + r;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
}

/* Rounded shapes, painted once per size on the CPU (premultiplied):
 *   kind 0  graphite panel with a hairline and a brighter top edge
 *   kind 1  amber pill (selected choice, primary button)
 *   kind 2  dark inset track (a row of choices)
 *   kind 3  amber focus ring with a soft glow (m px margin)
 *   kind 4  a back chevron, white, 2.5 px stroke (the factory fonts are
 *           Latin-1 only through XftDrawString8, so no U+2039)  */
typedef struct { int w, h, r, kind; ADTex t; } shape_t;
static shape_t g_shape[48];
static int g_nshape;

#define RING_M 14

static const ADTex *shape(int w, int h, int r, int kind)
{
    int i, x, y, m = kind == 3 ? RING_M : 0, tw = w + 2 * m, th = h + 2 * m;
    unsigned char *px;
    for (i = 0; i < g_nshape; i++)
        if (g_shape[i].w == w && g_shape[i].h == h && g_shape[i].r == r && g_shape[i].kind == kind)
            return &g_shape[i].t;
    if (g_nshape >= (int)(sizeof(g_shape) / sizeof(g_shape[0]))) return NULL;
    px = calloc((size_t)tw * th, 4);
    if (!px) return NULL;
    for (y = 0; y < th; y++)
        for (x = 0; x < tw; x++) {
            unsigned char *p = px + ((size_t)y * tw + x) * 4;
            float cx = x + .5f - tw / 2.f, cy = y + .5f - th / 2.f, v = clampf((cy + h / 2.f) / h, 0, 1);
            float d = rbox(cx, cy, w / 2.f, h / 2.f, (float)r), cov = clampf(.5f - d, 0, 1);
            float R = 0, G = 0, B = 0, A = 0;
            if (kind == 0) {
                float edge = clampf(1.f - fabsf(d + .75f), 0, 1), top = edge * clampf(1.f - (cy + h / 2.f) / 18.f, 0, 1);
                R = (0x2A + (0x1B - 0x2A) * v) / 255.f; G = (0x33 + (0x21 - 0x33) * v) / 255.f;
                B = (0x3E + (0x29 - 0x3E) * v) / 255.f;
                R += edge * .05f + top * .16f; G += edge * .05f + top * .16f; B += edge * .05f + top * .16f;
                A = cov;
            } else if (kind == 1) {
                float top = clampf(1.f - (cy + h / 2.f) / 10.f, 0, 1) * clampf(1.f - fabsf(d + 1.f), 0, 1);
                R = (0xFD + (0xEB - 0xFD) * v) / 255.f + top * .1f; G = (0xA8 + (0x82 - 0xA8) * v) / 255.f + top * .1f;
                B = (0x1C + (0x03 - 0x1C) * v) / 255.f + top * .1f;
                A = cov;
            } else if (kind == 2) {
                float edge = clampf(1.f - fabsf(d + .75f), 0, 1);
                R = 0x0D / 255.f + edge * .07f; G = 0x11 / 255.f + edge * .07f; B = 0x16 / 255.f + edge * .08f;
                A = cov;
            } else if (kind == 4) {
                /* two segments (w-3, 3) -> (3, h/2) -> (w-3, h-3), distance to the nearer */
                float px0 = x + .5f, py0 = y + .5f, ax = w - 3.f, ay = 3.f, bx = 3.f, by = h / 2.f, best = 1e9f;
                int seg;
                for (seg = 0; seg < 2; seg++) {
                    float ex = seg ? w - 3.f : ax, ey = seg ? h - 3.f : ay;
                    float dx = bx - ex, dy = by - ey, t = ((px0 - ex) * dx + (py0 - ey) * dy) / (dx * dx + dy * dy);
                    float qx, qy, dd;
                    t = clampf(t, 0, 1);
                    qx = ex + dx * t - px0; qy = ey + dy * t - py0;
                    dd = sqrtf(qx * qx + qy * qy);
                    if (dd < best) best = dd;
                }
                R = G = B = 1.f;
                A = clampf(1.75f - best, 0, 1);
            } else {
                float dr = rbox(cx, cy, w / 2.f + 3.f, h / 2.f + 3.f, r + 3.f);
                float ring = clampf(1.75f - fabsf(dr), 0, 1);
                float glow = dr > 0 ? .40f * expf(-dr / 9.f) : .08f * expf(dr / 6.f);
                R = 0xFD / 255.f; G = 0xA8 / 255.f; B = 0x1C / 255.f;
                A = ring > glow ? ring : glow;
            }
            R = R > 1 ? 1 : R;
            G = G > 1 ? 1 : G;
            B = B > 1 ? 1 : B;
            p[0] = (unsigned char)(R * A * 255 + .5f);
            p[1] = (unsigned char)(G * A * 255 + .5f);
            p[2] = (unsigned char)(B * A * 255 + .5f);
            p[3] = (unsigned char)(A * 255 + .5f);
        }
    g_shape[g_nshape].w = w; g_shape[g_nshape].h = h; g_shape[g_nshape].r = r; g_shape[g_nshape].kind = kind;
    adgl_tex_rgba(&g_shape[g_nshape].t, px, tw, th, 1);
    free(px);
    return &g_shape[g_nshape++].t;
}

static void draw_shape(float x, float y, int w, int h, int r, int kind, float a)
{
    const ADTex *t = shape(w, h, r, kind);
    int m = kind == 3 ? RING_M : 0;
    if (t) adgl_quad(&g_gl, t, x - m, y - m, (float)(w + 2 * m), (float)(h + 2 * m), a, a, a, a, 0);
}

static ADTex g_bg, g_thumb[NSAVERS];

/* deep graphite to near black, with a faint blue lift at the top */
static void make_bg(void)
{
    unsigned char px[256 * 4];
    int i;
    for (i = 0; i < 256; i++) {
        float v = i / 255.f;
        px[i * 4 + 0] = (unsigned char)(0x13 + (0x06 - 0x13) * v);
        px[i * 4 + 1] = (unsigned char)(0x19 + (0x08 - 0x19) * v);
        px[i * 4 + 2] = (unsigned char)(0x22 + (0x0B - 0x22) * v);
        px[i * 4 + 3] = 255;
    }
    adgl_tex_rgba(&g_bg, px, 1, 256, 1);
}

/* -------------------------------------------------------------- layout --- */

typedef struct { int x, y, w, h; } rect_t;

static int inside(rect_t r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

#define CARD_W 288
#define CARD_H 340
#define CARD_Y 138
static rect_t card_rect(int i)
{
    int gap = 24, x0 = (PW - (NSAVERS * CARD_W + (NSAVERS - 1) * gap)) / 2;
    rect_t r = { x0 + i * (CARD_W + gap), CARD_Y, CARD_W, CARD_H };
    return r;
}
static rect_t card_settings_rect(int i)
{
    rect_t c = card_rect(i), r = { c.x + 18, c.y + c.h - 66, c.w - 36, 50 };
    return r;
}
static const rect_t BACK = { 0, 0, 330, 104 };

#define ROW_Y0 124
#define ROW_H 76
#define SEG_X 500
#define SEG_W 720
#define SEG_H 54
static rect_t seg_rect(int row) { rect_t r = { SEG_X, ROW_Y0 + row * ROW_H + (ROW_H - SEG_H) / 2, SEG_W, SEG_H }; return r; }
static rect_t choice_rect(const opt_t *o, int row, int k)
{
    rect_t s = seg_rect(row);
    int pad = 5, w = (s.w - 2 * pad) / o->n;
    rect_t r = { s.x + pad + k * w, s.y + pad, w, s.h - 2 * pad };
    return r;
}
static rect_t play_rect(void) { rect_t r = { (PW - 440) / 2, 618, 440, 72 }; return r; }

static int saver_nopts(const saver_t *s) { return s->nopts; }
static const opt_t *saver_opt(const saver_t *s, int i) { return s->opts[i]; }

/* ---------------------------------------------------------------- state --- */

enum { PG_PICKER, PG_SETTINGS };
static int g_page = PG_PICKER, g_saver = 0, g_focus = 0, g_dirty = 1;
/* On the car the first swaps after a map can be lost (measured: the picker
   stayed black until a tap), so keep drawing for a moment after every map and
   repaint once a second while idle. */
static double g_fresh_until;
#define FRESH_SECS 1.5
#define IDLE_REPAINT 1.0
static double g_page_t0;                 /* fade-in start                 */
static int g_press = 0, g_press_x, g_press_y, g_press_card = -1, g_held = 0;
static double g_press_t;
static unsigned int g_press_ms; /* X server event clock, modulo 2^32 */
static char g_toast[96];
static double g_toast_until;

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void go(int page, int saver, int focus)
{
    g_page = page;
    g_saver = saver;
    g_focus = focus;
    g_page_t0 = now_s();
    g_dirty = 1;
    printf("ss_app: page %s%s%s\n", page == PG_PICKER ? "picker" : "settings",
           page == PG_PICKER ? "" : " ", page == PG_PICKER ? "" : SAVERS[saver].id);
}

static void toast(const char *msg)
{
    snprintf(g_toast, sizeof(g_toast), "%s", msg);
    g_toast_until = now_s() + 3.0;
    g_dirty = 1;
}

/* --------------------------------------------------------------- pages --- */

static void draw_header(const char *back, const char *title, const char *hint)
{
    const ADTex *t = shape(16, 28, 0, 4);
    if (t) adgl_quad(&g_gl, t, 44, 42, 16, 28, .62f, .65f, .69f, 1, 0);
    put_text(back, F_BODY, 26, 74, 66, 0, C_DIM, 1.0f);
    put_text(title, F_HEAD, 38, PW / 2.0f, 70, 1, C_SNOW, 1.0f);
    if (hint) put_text(hint, F_BODY, 20, PW - 44, 66, 2, C_FAINT, 1.0f);
}

static void draw_picker(double now)
{
    int i;
    draw_header("Apps", "Screensavers", "Tap to play  \xB7  Hold for settings");
    for (i = 0; i < NSAVERS; i++) {
        rect_t c = card_rect(i), b = card_settings_rect(i);
        float lift = (g_press && g_press_card == i && !g_held) ? 3.f : 0.f;
        double held = (g_press && g_press_card == i && !g_held) ? now - g_press_t : 0.0;
        if (g_focus == i) draw_shape(c.x, c.y, c.w, c.h, 18, 3, 1.0f);
        draw_shape(c.x, c.y + lift, c.w, c.h, 18, 0, 1.0f);
        adgl_quad(&g_gl, &g_thumb[i], c.x, c.y + lift, THUMB_W, THUMB_H, 1, 1, 1, 1, 0);
        put_text(SAVERS[i].name, F_HEAD, 30, c.x + 20, c.y + THUMB_H + 46 + lift, 0, C_SNOW, 1.0f);
        put_text(SAVERS[i].sub, F_BODY, 19, c.x + 20, c.y + THUMB_H + 76 + lift, 0, C_DIM, 1.0f);
        draw_shape(b.x, b.y + lift, b.w, b.h, 25, 2, 1.0f);
        put_text("Settings", F_BODY, 21, b.x + b.w / 2.0f, b.y + 33 + lift, 1, C_DIM, 1.0f);
        /* hold feedback: the settings button fills amber as the hold completes */
        if (held > 0.15) {
            float k = (float)clampf((float)((held - 0.15) / (HOLD_MS / 1000.0 - 0.15)), 0, 1);
            int w = (int)(b.w * k);
            if (w > 50) draw_shape(b.x, b.y + lift, w, b.h, 25, 1, 0.9f);
        }
    }
    put_text("Knob: turn to choose, press to play, hold to open settings", F_BODY, 19,
             PW / 2.0f, 548, 1, C_FAINT, 1.0f);
    put_text("While a screensaver plays: tap to come back here, hold for its settings", F_BODY, 19,
             PW / 2.0f, 580, 1, C_FAINT, 1.0f);
}

static void draw_settings(void)
{
    const saver_t *s = &SAVERS[g_saver];
    int r, k, n = saver_nopts(s);
    char title[64], play[64];
    rect_t p = play_rect();
    snprintf(title, sizeof(title), "%s settings", s->name);
    draw_header("Screensavers", title, NULL);
    for (r = 0; r < n; r++) {
        const opt_t *o = saver_opt(s, r);
        rect_t sr = seg_rect(r);
        int cur = conf_choice(s, o);
        if (r > 0) adgl_fill(&g_gl, 60, ROW_Y0 + r * ROW_H, PW - 120, 1, 1, 1, 1, 0.06f);
        put_text(o->label, F_BODY, 26, 70, sr.y + 37, 0, C_SNOW, 1.0f);
        if (g_focus == r) draw_shape(sr.x, sr.y, sr.w, sr.h, 27, 3, 1.0f);
        draw_shape(sr.x, sr.y, sr.w, sr.h, 27, 2, 1.0f);
        for (k = 0; k < o->n; k++) {
            rect_t c = choice_rect(o, r, k);
            if (k == cur) draw_shape(c.x, c.y, c.w, c.h, 22, 1, 1.0f);
            put_text(o->lab[k], k == cur ? F_HEAD : F_BODY, 22, c.x + c.w / 2.0f, c.y + 30, 1,
                     k == cur ? C_INK : C_DIM, 1.0f);
        }
    }
    if (g_focus == n) draw_shape(p.x, p.y, p.w, p.h, 36, 3, 1.0f);
    draw_shape(p.x, p.y, p.w, p.h, 36, 1, 1.0f);
    snprintf(play, sizeof(play), "Back to %s", s->name);
    put_text(play, F_HEAD, 28, p.x + p.w / 2.0f, p.y + 46, 1, C_INK, 1.0f);
}

static void render(double now)
{
    float fade = (float)clampf((float)((now - g_page_t0) / 0.18), 0, 1);
    adgl_bind(&g_gl, NULL);
    adgl_blend(&g_gl, ADGL_BLEND_OFF);
    adgl_quad(&g_gl, &g_bg, 0, 0, PW, PH, 1, 1, 1, 1, 0);
    adgl_blend(&g_gl, ADGL_BLEND_OVER);
    if (g_page == PG_PICKER) draw_picker(now);
    else draw_settings();
    if (now < g_toast_until) {
        const ADTex *t = text(g_toast, F_BODY, 22);
        int w = t ? t->adv + 60 : 400;
        draw_shape((PW - w) / 2.0f, 646, w, 50, 25, 0, 1.0f);
        put_text(g_toast, F_BODY, 22, PW / 2.0f, 678, 1, C_SNOW, 1.0f);
    }
    if (fade < 1.0f) adgl_fill(&g_gl, 0, 0, PW, PH, 0.024f, 0.031f, 0.043f, 1.0f - fade);
    adgl_swap(&g_gl);
}

/* ------------------------------------------------------ child (playing) --- */

static Display *g_dpy;
static Window g_win;
static odh_input g_keys;
static odh_guard g_guard;
static int g_testing;                    /* --shot: never fork */

/* The factory camera window itself, as sshost.c checks it: the state file below is
 * written by the CarPlay frontend and says nothing when that is not running. */
static int camera_window(void)
{
    Window rr, pr, *kids = NULL;
    unsigned n = 0, i;
    int up = 0;
    if (!g_dpy || !XQueryTree(g_dpy, DefaultRootWindow(g_dpy), &rr, &pr, &kids, &n)) return 0;
    for (i = 0; i < n && !up; i++) {
        XWindowAttributes ka;
        char *nm = NULL;
        if (kids[i] == g_win) continue;
        if (!XGetWindowAttributes(g_dpy, kids[i], &ka) || ka.map_state != IsViewable) continue;
        if (XFetchName(g_dpy, kids[i], &nm) && nm) {
            up = strstr(nm, "AppCamera") != NULL;
            XFree(nm);
        }
    }
    if (kids) XFree(kids);
    return up;
}

static int camera_up(void)
{
    char line[128];
    int cam = camera_window();
    FILE *f = fopen("/tmp/genesis_carplay_state", "r");
    if (!f) return cam;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, "camera=1", 8)) cam = 1;
    fclose(f);
    return cam;
}

/* drain key events that arrived while the child owned the panel */
static int keys_drain(void)
{
    odh_key k;
    int best = HK_NONE;
    while (odh_input_poll(&g_keys, &k))
        if (k.cls > best) best = k.cls;
    return best;
}

/* run saver i; returns the page to show next, or -1 to exit with *rc */
static int play(int i, int *rc)
{
    const saver_t *s = &SAVERS[i];
    char exe[256], args[128], *argv[8], *tok;
    int n = 0, status = 0, keys = HK_NONE;
    double keys_t = 0.0;
    pid_t pid;

    snprintf(exe, sizeof(exe), "%s/%s", g_dir, s->exec);
    if (access(exe, X_OK) != 0) {
        char msg[96];
        snprintf(msg, sizeof(msg), "%s is not installed", s->name);
        toast(msg);
        return PG_PICKER;
    }
    snprintf(args, sizeof(args), "%s", s->args);
    argv[n++] = exe;
    for (tok = strtok(args, " "); tok && n < 7; tok = strtok(NULL, " ")) argv[n++] = tok;
    argv[n] = NULL;

    XUnmapWindow(g_dpy, g_win);
    XSync(g_dpy, False);
    keys_drain();
    printf("ss_app: play %s\n", s->id);
    pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        setenv("SS_APP", "1", 1);
        execv(exe, argv);
        _exit(127);
    }
    if (pid < 0) {
        XMapRaised(g_dpy, g_win);
        toast("Could not start it");
        return PG_PICKER;
    }
    for (;;) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        int c;
        if (w == pid) break;
        if (w < 0 && errno != EINTR) { status = 0; break; }
        c = keys_drain();
        if (c != HK_NONE) { if (c > keys) keys = c; keys_t = now_s(); }
        usleep(50000);
    }
    *rc = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    printf("ss_app: %s exited %d (keys seen: %s)\n", s->id, *rc, hk_name(keys));
    /* HOME or a factory button: the factory owns the screen now. Screensavers
       older than the hard-key sweep exit 0 on any button, so judge the key too. */
    if (*rc == RC_FACTORY || *rc == 6 || camera_up() ||
        (keys >= HK_NAV && now_s() - keys_t < 2.0)) {
        *rc = RC_FACTORY;
        return -1;
    }
    XMapRaised(g_dpy, g_win);
    XSync(g_dpy, False);
    g_fresh_until = now_s() + FRESH_SECS;
    keys_drain();
    if (*rc == RC_SETTINGS) return PG_SETTINGS;
    if (*rc != 0) {
        char msg[96];
        snprintf(msg, sizeof(msg), "%s stopped (code %d)", s->name, *rc);
        toast(msg);
    }
    return PG_PICKER;
}

/* ---------------------------------------------------------------- input --- */

static int g_rc = 0, g_quit = 0;

static void start(int i)
{
    int rc = 0, next = play(i, &rc);
    if (next < 0) { g_rc = rc; g_quit = 1; return; }
    go(next, i, next == PG_SETTINGS ? 0 : i);
}

static void change(int row, int k)
{
    const saver_t *s = &SAVERS[g_saver];
    const opt_t *o = saver_opt(s, row);
    k = (k % o->n + o->n) % o->n;
    conf_set(s, o->key, o->val[k]);
    g_dirty = 1;
}

static void tap(int x, int y)
{
    int i, r, k;
    if (inside(BACK, x, y)) {
        if (g_page == PG_SETTINGS) go(PG_PICKER, g_saver, g_saver);
        else { g_rc = 0; g_quit = 1; }
        return;
    }
    if (g_page == PG_PICKER) {
        for (i = 0; i < NSAVERS; i++) {
            if (inside(card_settings_rect(i), x, y)) { go(PG_SETTINGS, i, 0); return; }
            if (inside(card_rect(i), x, y)) { g_focus = i; start(i); return; }
        }
        return;
    }
    if (inside(play_rect(), x, y)) { start(g_saver); return; }
    for (r = 0; r < saver_nopts(&SAVERS[g_saver]); r++)
        for (k = 0; k < saver_opt(&SAVERS[g_saver], r)->n; k++)
            if (inside(choice_rect(saver_opt(&SAVERS[g_saver], r), r, k), x, y)) {
                g_focus = r;
                change(r, k);
                return;
            }
}

/* the knob: a push acts when it comes up, a long push while still held, and never both */
static void knob(int code, int value)
{
    int n = g_page == PG_PICKER ? NSAVERS : saver_nopts(&SAVERS[g_saver]) + 1, dir = 0;
    if (code == -1) dir = value % n;                                  /* every detent */
    else if (code == 77 || code == 80) dir = 1;                       /* right/down */
    else if (code == 75 || code == 72) dir = -1;                      /* left/up    */
    if (g_page == PG_SETTINGS && g_focus < n - 1 && (code == 75 || code == 77)) {
        const opt_t *o = saver_opt(&SAVERS[g_saver], g_focus);
        change(g_focus, conf_choice(&SAVERS[g_saver], o) + (code == 77 ? 1 : -1));
        return;
    }
    if (dir) { g_focus = ((g_focus + dir) % n + n) % n; g_dirty = 1; return; }
    if (code == 82) {                                                 /* push       */
        if (g_page == PG_PICKER) start(g_focus);
        else if (g_focus == n - 1) start(g_saver);
        else change(g_focus, conf_choice(&SAVERS[g_saver], saver_opt(&SAVERS[g_saver], g_focus)) + 1);
    } else if (code == 69) {                                          /* long push  */
        if (g_page == PG_PICKER) go(PG_SETTINGS, g_focus, 0);
        else go(PG_PICKER, g_saver, g_saver);
    }
}

/* The launcher names the app that has the knob in this file, some before starting us and some
   after. The first name we see is the one we go by. */
static void keys_name(void)
{
    static int named;
    FILE *f = named ? NULL : fopen("/tmp/opendh/foreground", "r");
    char id[32];
    if (!f) return;
    if (fscanf(f, "%31s", id) == 1) { strcpy(g_keys.id, id); named = 1; }
    fclose(f);
}

static void poll_keys(void)
{
    odh_key k;
    int acted = 0;                 /* one press per picture: the next one has not seen the result */
    keys_name();
    while (!g_quit && odh_input_poll(&g_keys, &k)) {
        if (k.cls >= HK_NAV) { g_rc = RC_FACTORY; g_quit = 1; }
        else if (k.cls == HK_KNOB && !acted) {
            knob(k.code < 16 ? -1 : k.code, k.value);     /* < 16: a dial axis */
            if (k.code == 82 || k.code == 69) acted = 1;
        }
    }
}

/* ----------------------------------------------------------------- main --- */

static volatile sig_atomic_t g_sig;
static void on_sig(int s) { g_sig = s; }
static int on_xerr(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }

static int save_shot(const char *path)
{
    render(now_s() + 10.0);
    return adgl_shot(&g_gl, path);
}

int main(int argc, char **argv)
{
    const char *shot = NULL, *runlog = NULL;
    int i, start_page = PG_PICKER, start_saver = 0, focus = -1;
    double next_cam = 0.0, last_draw = 0.0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dir") && i + 1 < argc) g_dir = argv[++i];
        else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
        else if (!strcmp(argv[i], "--runlog") && i + 1 < argc) runlog = argv[++i];
        else if (!strcmp(argv[i], "--page") && i + 1 < argc) {
            const char *p = argv[++i];
            int k;
            for (k = 0; k < NSAVERS; k++)
                if (!strcmp(p, SAVERS[k].id)) { start_page = PG_SETTINGS; start_saver = k; }
        } else if (!strcmp(argv[i], "--focus") && i + 1 < argc) focus = atoi(argv[++i]);
        else {
            printf("usage: ss_app [--dir DIR] [--page ID] [--focus N] [--shot FILE.ppm]\n"
                   "  --dir    where the screensavers and their .conf files are (%s)\n"
                   "  --page   open that screensaver's settings instead of the picker\n"
                   "  --shot   draw one frame to a PPM and exit (offline preview)\n", g_dir);
            return strcmp(argv[i], "--help") ? 2 : 0;
        }
    }
    g_testing = shot != NULL;
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGCHLD, SIG_DFL);
    SAVERS[0].nopts = (int)(sizeof(SPACE_OPTS) / sizeof(SPACE_OPTS[0]));
    for (i = 0; i < SAVERS[0].nopts; i++) SAVERS[0].opts[i] = &SPACE_OPTS[i];

    if (!g_testing && camera_up()) { printf("ss_app: reverse camera active, not starting\n"); return RC_FACTORY; }
    XInitThreads();
    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) { printf("ss_app: no X display\n"); return 1; }
    XSetErrorHandler(on_xerr);
    {
        XSetWindowAttributes swa;
        memset(&swa, 0, sizeof(swa));
        swa.override_redirect = True;
        swa.background_pixel = BlackPixel(g_dpy, DefaultScreen(g_dpy));
        swa.event_mask = ButtonPressMask | ButtonReleaseMask | ExposureMask | StructureNotifyMask | VisibilityChangeMask;
        g_win = XCreateWindow(g_dpy, DefaultRootWindow(g_dpy), 0, 0, PW, PH, 0, CopyFromParent,
                              InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
        XStoreName(g_dpy, g_win, "ss_app");
        XMapRaised(g_dpy, g_win);
        XSync(g_dpy, False);
        if (!g_testing) odh_guard_init(&g_guard, g_dpy, g_win);     /* keeps the knob's push from the factory */
    }
    if (adgl_init(&g_gl, g_dpy, DefaultScreen(g_dpy), g_win, PW, PH) != 0) {
        printf("ss_app: GL init failed\n");
        return 1;
    }
    make_bg();
    for (i = 0; i < NSAVERS; i++) adgl_tex_rgba(&g_thumb[i], SAVERS[i].thumb, THUMB_W, THUMB_H, 1);
    go(start_page, start_saver, focus >= 0 ? focus : start_saver * (start_page == PG_PICKER));
    if (shot) {
        int rc = save_shot(shot);
        printf("ss_app: shot %s %s\n", shot, rc == 0 ? "written" : "failed");
        return rc == 0 ? 0 : 1;
    }
    odh_input_open(&g_keys, "screensavers", stdout);
    if (runlog) {
        hk_close(&g_keys.rl);
        hk_open(&g_keys.rl, 0, runlog, stdout);
    }
    printf("ss_app: running (dir %s)\n", g_dir);
    g_fresh_until = now_s() + FRESH_SECS;

    while (!g_quit && !g_sig) {
        double now = now_s();
        struct timeval tv;
        fd_set fds;
        int xfd = ConnectionNumber(g_dpy), maxfd = xfd, animating;

        while (XPending(g_dpy)) {
            XEvent ev;
            XNextEvent(g_dpy, &ev);
            if (ev.type == Expose || ev.type == MapNotify || ev.type == VisibilityNotify) {
                g_dirty = 1;
                if (ev.type != Expose) g_fresh_until = now_s() + FRESH_SECS;
            }
            else if (ev.type == ButtonPress) {
                int k;
                g_press = 1; g_held = 0;
                g_press_x = ev.xbutton.x; g_press_y = ev.xbutton.y; g_press_t = now_s();
                g_press_ms = (unsigned int)ev.xbutton.time;
                g_press_card = -1;
                if (g_page == PG_PICKER)
                    for (k = 0; k < NSAVERS; k++)
                        if (inside(card_rect(k), g_press_x, g_press_y) &&
                            !inside(card_settings_rect(k), g_press_x, g_press_y)) g_press_card = k;
                g_dirty = 1;
            } else if (ev.type == ButtonRelease) {
                /* a release without our own press (the finger that held a
                   screensaver for its settings) is ignored */
                if (g_press && !g_held) {
                    /* A slow frame can queue both events before the hold timer runs.
                       Use their server times even when this loop sees one frame. */
                    unsigned int elapsed = (unsigned int)ev.xbutton.time - g_press_ms;
                    if (g_press_card >= 0 && elapsed >= HOLD_MS)
                        go(PG_SETTINGS, g_press_card, 0);
                    else if (elapsed < HOLD_MS && abs(ev.xbutton.x - g_press_x) <= 40 &&
                             abs(ev.xbutton.y - g_press_y) <= 40)
                        tap(g_press_x, g_press_y);     /* a resting or dragged finger is no press */
                }
                g_press = 0; g_held = 0; g_press_card = -1;
                g_dirty = 1;
            }
            if (g_quit) break;
        }
        if (g_quit) break;
        if (g_press && !g_held && g_press_card >= 0 && (now - g_press_t) * 1000.0 >= HOLD_MS) {
            g_held = 1;
            go(PG_SETTINGS, g_press_card, 0);
        }
        poll_keys();
        if (g_quit) break;
        if (now >= next_cam) {
            next_cam = now + 0.5;
            if (camera_up()) { g_rc = RC_FACTORY; break; }
        }
        animating = now < g_fresh_until || now - g_page_t0 < 0.25 || (g_press && !g_held && g_press_card >= 0) ||
                    (g_toast_until > 0 && now < g_toast_until + 0.1);
        if (g_toast_until > 0 && now > g_toast_until + 0.1) { g_toast_until = 0; g_dirty = 1; }
        if (g_dirty || animating || now - last_draw >= IDLE_REPAINT) { render(now); g_dirty = 0; last_draw = now; }

        FD_ZERO(&fds);
        FD_SET(xfd, &fds);
        for (i = 0; i < g_keys.ev.nfd; i++) { FD_SET(g_keys.ev.fd[i], &fds); if (g_keys.ev.fd[i] > maxfd) maxfd = g_keys.ev.fd[i]; }
        tv.tv_sec = 0;
        tv.tv_usec = animating ? 0 : 100000;     /* run.log and the camera are polled */
        if (!animating) select(maxfd + 1, &fds, NULL, NULL, &tv);
    }
    printf("ss_app: exit %d\n", g_rc);
    odh_input_close(&g_keys);
    adgl_free(&g_gl);
    XDestroyWindow(g_dpy, g_win);
    XCloseDisplay(g_dpy);
    return g_rc;
}
