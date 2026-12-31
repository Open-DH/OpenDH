/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ad_scene.c — Apps launcher scene: OpenDH look, GPU drawing, motion.
 *
 * Look: charcoal/graphite base, amber accent (the OpenDH
 * brand kit, branding/README.md), the factory NewHDB/NewHDR typefaces.
 *
 * Cost model (from ss_space, LIVE on the SGX535): one full-screen pass with
 * one texture fetch is affordable every frame; per-pixel maths over the whole
 * screen is not.  So:
 *   - the ambient background (gradient + two drifting glows) is drawn into a
 *     320x180 target and stretched with one fetch;
 *   - every card, shadow, ring and sheet is painted once on the CPU into a
 *     texture at its final size and drawn as a single textured quad;
 *   - text is rasterised once per string (Xft, factory fonts).
 * Idle frames run at 30 fps (ambient drift only); interaction runs at the
 * display rate.  --calm stops the ambient drift (no frames while idle).
 */
#include "ad_scene.h"
#include "ad_gl.h"
#include "ad_assets.h"

/* ---------------------------------------------------------------- palette */
#define C_SNOW     ADRGB_(0xF2, 0xF4, 0xF6)
#define C_DIM      ADRGB_(0x9A, 0xA4, 0xAF)
#define C_FAINT    ADRGB_(0x63, 0x6D, 0x78)
#define C_AMBER    ADRGB_(0xEB, 0x82, 0x03)
#define C_SIGNAL   ADRGB_(0xFD, 0xA8, 0x1C)
#define C_BLUE     ADRGB_(0x33, 0xA4, 0xF6)

#define F_HEAD "NewHDB"
#define F_BODY "NewHDR"

/* ----------------------------------------------------------------- layout */
#define GRID_X      76
#define GRID_W      1128
#define GRID_TOP    138
#define GRID_BOT    636
#define CARD_W      258
#define CARD_GAP    32
#define ROW_GAP     28
#define CARD_R      26
#define SHADOW_M    28          /* texture margin around a card for its shadow/glow */
#define BG_W        320
#define BG_H        180

#define MAX_N AD_MAX_APPLETS

typedef struct {
    ADTex name, sub, status;
    const char *icon_key;
    int installed;
} CardArt;

struct ADScene {
    ADGfx   *g;
    ADGl     gl;
    int      calm;
    int      ok;

    ADTarget bgt;
    ADTex    bg_base, glow, card_tall, card_short, card_dense, ring_tall, ring_short, ring_dense;
    ADTex    toast, sheet, scrim, mark;
    ADTex    icons[16];
    const char *icon_names[16];
    int      nicons;

    ADTex    title, subtitle, hint_l, hint_r;
    ADTex    clock, date;
    char     clock_str[16], date_str[40];
    ADTex    banner;
    char     banner_str[160];
    ADTex    sheet_title, sheet_note, sheet_note2, sheet_exec, sheet_close;
    int      sheet_for;
    int      hint_touch;

    CardArt  card[MAX_N];
    int      n;

    long long intro_ms;
    long long last_ms;
    int      launch_idx;
    long long launch_ms;

    float    ring_x, ring_y, ring_a;   /* animated selection ring */
    int      ring_init;
    float    press[MAX_N];            /* 0..1 animated press depth */
    int      press_down[MAX_N];
    float    banner_a, sheet_a;
};

/* ---------------------------------------------------------------- helpers */

static float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static float ease_out_cubic(float t) { t = clampf(t, 0, 1); t = 1 - t; return 1 - t * t * t; }
static float ease_out_back(float t)
{
    const float c1 = 1.20158f, c3 = c1 + 1;
    t = clampf(t, 0, 1);
    return 1 + c3 * (t - 1) * (t - 1) * (t - 1) + c1 * (t - 1) * (t - 1);
}
static float approach(float cur, float target, float rate, float dt)
{
    return cur + (target - cur) * (1.0f - expf(-rate * dt));
}
static float smooth01(float e0, float e1, float x)
{
    float t = clampf((x - e0) / (e1 - e0), 0, 1);
    return t * t * (3 - 2 * t);
}

/* Signed distance to a rounded box centred at the origin. */
static float rbox(float px, float py, float hw, float hh, float r)
{
    float qx = fabsf(px) - hw + r, qy = fabsf(py) - hh + r;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
}

static void put(unsigned char *p, float r, float g, float b, float a)
{
    /* premultiplied, straight colour in */
    a = clampf(a, 0, 1);
    p[0] = (unsigned char)(clampf(r, 0, 1) * a * 255 + 0.5f);
    p[1] = (unsigned char)(clampf(g, 0, 1) * a * 255 + 0.5f);
    p[2] = (unsigned char)(clampf(b, 0, 1) * a * 255 + 0.5f);
    p[3] = (unsigned char)(a * 255 + 0.5f);
}

/* Composite straight-alpha colour (r,g,b,a) over a premultiplied pixel. */
static void over(unsigned char *p, float r, float g, float b, float a)
{
    float dr = p[0] / 255.f, dg = p[1] / 255.f, db = p[2] / 255.f, da = p[3] / 255.f;
    a = clampf(a, 0, 1);
    dr = r * a + dr * (1 - a);
    dg = g * a + dg * (1 - a);
    db = b * a + db * (1 - a);
    da = a + da * (1 - a);
    p[0] = (unsigned char)(clampf(dr, 0, 1) * 255 + .5f);
    p[1] = (unsigned char)(clampf(dg, 0, 1) * 255 + .5f);
    p[2] = (unsigned char)(clampf(db, 0, 1) * 255 + .5f);
    p[3] = (unsigned char)(clampf(da, 0, 1) * 255 + .5f);
}

/*
 * A raised graphite panel: soft drop shadow, vertical gradient body, a hairline
 * border and a brighter top edge.  The texture is (w+2m)x(h+2m).
 */
static int paint_panel(ADTex *t, int w, int h, int radius, int m,
                       ADRGB top, ADRGB bot, float body_a, float shadow_a)
{
    int tw = w + 2 * m, th = h + 2 * m, x, y;
    unsigned char *px = calloc((size_t)tw * th, 4);
    float hw = w / 2.f, hh = h / 2.f;
    if (!px) return -1;
    for (y = 0; y < th; y++)
        for (x = 0; x < tw; x++) {
            unsigned char *p = px + ((size_t)y * tw + x) * 4;
            float cx = x + .5f - tw / 2.f, cy = y + .5f - th / 2.f;
            float d = rbox(cx, cy, hw, hh, (float)radius);
            float ds = rbox(cx, cy - 10.f, hw - 4, hh - 4, (float)radius);
            float sh = shadow_a * (1.f - smooth01(-8.f, (float)m - 2.f, ds));
            float cov = clampf(.5f - d, 0, 1);
            if (sh > 0) put(p, 0, 0, 0, sh * sh);
            if (cov > 0) {
                float v = clampf((cy + hh) / (float)h, 0, 1);
                float r = (top.r + (bot.r - top.r) * v) / 255.f;
                float g = (top.g + (bot.g - top.g) * v) / 255.f;
                float b = (top.b + (bot.b - top.b) * v) / 255.f;
                float edge = clampf(1.f - fabsf(d + .75f) / 1.0f, 0, 1);
                float topedge = edge * clampf(1.f - (cy + hh) / 18.f, 0, 1);
                over(p, r, g, b, cov * body_a);
                over(p, 1, 1, 1, cov * (edge * 0.06f + topedge * 0.14f));
            }
        }
    adgl_tex_rgba(t, px, tw, th, 1);
    free(px);
    return 0;
}

/* The amber focus ring with a soft outer glow, same geometry as paint_panel. */
static int paint_ring(ADTex *t, int w, int h, int radius, int m)
{
    int tw = w + 2 * m, th = h + 2 * m, x, y;
    unsigned char *px = calloc((size_t)tw * th, 4);
    float hw = w / 2.f + 3.f, hh = h / 2.f + 3.f;
    if (!px) return -1;
    for (y = 0; y < th; y++)
        for (x = 0; x < tw; x++) {
            unsigned char *p = px + ((size_t)y * tw + x) * 4;
            float cx = x + .5f - tw / 2.f, cy = y + .5f - th / 2.f;
            float d = rbox(cx, cy, hw, hh, radius + 3.f);
            float ring = clampf(1.75f - fabsf(d), 0, 1);
            float glow = d > 0 ? 0.40f * expf(-d / 9.f) : 0.10f * expf(d / 6.f);
            float v = clampf((cy + hh) / (2 * hh), 0, 1);
            float r = (0xFD + (0xEB - 0xFD) * v) / 255.f;
            float g = (0xA8 + (0x82 - 0xA8) * v) / 255.f;
            float b = (0x1C + (0x03 - 0x1C) * v) / 255.f;
            put(p, r, g, b, glow);
            over(p, r, g, b, ring);
        }
    adgl_tex_rgba(t, px, tw, th, 1);
    free(px);
    return 0;
}

static int paint_glow(ADTex *t, int s)
{
    int x, y;
    unsigned char *px = calloc((size_t)s * s, 4);
    if (!px) return -1;
    for (y = 0; y < s; y++)
        for (x = 0; x < s; x++) {
            float dx = (x + .5f) / s * 2 - 1, dy = (y + .5f) / s * 2 - 1;
            float d = sqrtf(dx * dx + dy * dy);
            float a = clampf(1 - d, 0, 1);
            a = a * a * (3 - 2 * a);
            put(px + ((size_t)y * s + x) * 4, 1, 1, 1, a);
        }
    adgl_tex_rgba(t, px, s, s, 1);
    free(px);
    return 0;
}

/* Charcoal base: a cool vertical gradient with a darker vignette, lightly
 * dithered so the 4x stretch does not band. */
static int paint_bg(ADTex *t)
{
    int x, y;
    unsigned char *px = malloc((size_t)BG_W * BG_H * 4);
    static const float bayer[4][4] = {
        { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    if (!px) return -1;
    for (y = 0; y < BG_H; y++)
        for (x = 0; x < BG_W; x++) {
            float v = (float)y / (BG_H - 1);
            float u = (float)x / (BG_W - 1);
            float r = 0x14 + (0x0A - 0x14) * v, g = 0x1A + (0x0E - 0x1A) * v, b = 0x22 + (0x13 - 0x22) * v;
            float dx = u - .5f, dy = v - .45f;
            float vig = 1.f - 0.55f * clampf((dx * dx * 1.4f + dy * dy * 2.2f), 0, 1);
            float dth = (bayer[y & 3][x & 3] / 16.f - .5f);
            unsigned char *p = px + ((size_t)y * BG_W + x) * 4;
            p[0] = (unsigned char)clampf(r * vig + dth, 0, 255);
            p[1] = (unsigned char)clampf(g * vig + dth, 0, 255);
            p[2] = (unsigned char)clampf(b * vig + dth, 0, 255);
            p[3] = 255;
        }
    adgl_tex_rgba(t, px, BG_W, BG_H, 1);
    free(px);
    return 0;
}

static const ADTex *icon_for(ADScene *s, const char *key)
{
    int i;
    for (i = 0; i < s->nicons; i++)
        if (!strcmp(s->icon_names[i], key)) return &s->icons[i];
    for (i = 0; i < s->nicons; i++)
        if (!strcmp(s->icon_names[i], "grid")) return &s->icons[i];
    return NULL;
}

/* Halos are amber; only the Space illustration keeps its blue. */
static ADRGB halo_for(const char *key)
{
    return strcmp(key, "space") ? C_AMBER : C_BLUE;
}

static void text(ADScene *s, ADTex *t, const char *str, const char *fam, int px)
{
    adgl_tex_free(t);
    if (str && str[0]) adgl_text_tex(&s->gl, t, str, fam, px);
}

/* ----------------------------------------------------------------- layout */

static int card_h_for(int n) { return n <= 4 ? 300 : n <= 8 ? 232 : 146; }

/* A label that stays inside `maxw` pixels, measured by the renderer itself:
 * smaller first, down to `min_px`, then shortened with "...". */
#define TILE_TEXT_W (CARD_W - 2 * 18)

static void text_fitted(ADScene *s, ADTex *t, const char *str, const char *fam,
                        int px, int min_px, int maxw)
{
    char cut[AD_APPLET_NAME_MAX + 4];
    int size = px;
    size_t n, full;
    text(s, t, str, fam, size);
    while (t->id && t->adv > maxw && size > min_px) {
        size = size - 2 < min_px ? min_px : size - 2;
        text(s, t, str, fam, size);
    }
    full = str ? strlen(str) : 0;
    n = full < AD_APPLET_NAME_MAX ? full : AD_APPLET_NAME_MAX - 1;
    while (t->id && t->adv > maxw && n > 1) {
        n--;
        while (n && ((unsigned char)str[n] & 0xc0) == 0x80) n--;
        while (n > 1 && str[n - 1] == ' ') n--;
        snprintf(cut, sizeof cut, "%.*s...", (int)n, str);
        text(s, t, cut, fam, size);
    }
    if (size != px || n < full)
        printf("[ad] fit: \"%s\" px=%d width=%d/%d%s\n", str, size, t->adv, maxw,
               n < full ? " shortened" : "");
}

int ad_scene_layout(int n, ADRect *tiles, int *cols)
{
    int i, ch = card_h_for(n), rows, top;
    if (n > MAX_N) n = MAX_N;
    if (cols) *cols = 4;
    if (n <= 0) return 0;
    rows = (n + 3) / 4;
    top = GRID_TOP + ((GRID_BOT - GRID_TOP) - (rows * ch + (rows - 1) * ROW_GAP)) / 2;
    for (i = 0; i < n; i++) {
        int r = i / 4, c = i % 4;
        int in_row = (r == rows - 1) ? n - r * 4 : 4;
        /* a short last row is centred, like a dock */
        int x0 = GRID_X + (GRID_W - (in_row * CARD_W + (in_row - 1) * CARD_GAP)) / 2;
        if (rows > 1 && r < rows - 1) x0 = GRID_X;
        tiles[i].x = x0 + c * (CARD_W + CARD_GAP);
        tiles[i].y = top + r * (ch + ROW_GAP);
        tiles[i].w = CARD_W;
        tiles[i].h = ch;
    }
    return n;
}

/* ------------------------------------------------------------------- life */

ADScene *ad_scene_new(ADGfx *g, int calm)
{
    ADScene *s = calloc(1, sizeof *s);
    const ADAsset *a;
    if (!s) return NULL;
    s->g = g;
    s->calm = calm;
    s->launch_idx = -1;
    s->sheet_for = -2;
    s->hint_touch = -1;
    if (adgl_init(&s->gl, g->dpy, g->screen, g->win, g->panel_w, g->panel_h)) {
        free(s);
        return NULL;
    }
    if (adgl_target(&s->bgt, BG_W, BG_H)) {
        fprintf(stderr, "[ad] gl: render target unavailable\n");
        adgl_free(&s->gl); free(s); return NULL;
    }
    paint_bg(&s->bg_base);
    paint_glow(&s->glow, 128);
    paint_panel(&s->card_tall, CARD_W, card_h_for(4), CARD_R, SHADOW_M,
                ADRGB_(0x28, 0x31, 0x3C), ADRGB_(0x1A, 0x20, 0x28), 0.94f, 0.55f);
    paint_panel(&s->card_short, CARD_W, card_h_for(8), CARD_R, SHADOW_M,
                ADRGB_(0x28, 0x31, 0x3C), ADRGB_(0x1A, 0x20, 0x28), 0.94f, 0.55f);
    paint_panel(&s->card_dense, CARD_W, card_h_for(12), CARD_R, SHADOW_M,
                ADRGB_(0x28, 0x31, 0x3C), ADRGB_(0x1A, 0x20, 0x28), 0.94f, 0.55f);
    paint_ring(&s->ring_dense, CARD_W, card_h_for(12), CARD_R, SHADOW_M);
    paint_ring(&s->ring_tall, CARD_W, card_h_for(4), CARD_R, SHADOW_M);
    paint_ring(&s->ring_short, CARD_W, card_h_for(8), CARD_R, SHADOW_M);
    paint_panel(&s->toast, 760, 64, 32, 24,
                ADRGB_(0x2C, 0x36, 0x42), ADRGB_(0x20, 0x28, 0x31), 0.97f, 0.6f);
    paint_panel(&s->sheet, 760, 380, 30, 32,
                ADRGB_(0x2A, 0x33, 0x3E), ADRGB_(0x1B, 0x21, 0x29), 1.0f, 0.7f);
    {
        static const unsigned char black[4] = { 0, 0, 0, 255 };
        adgl_tex_rgba(&s->scrim, black, 1, 1, 0);
    }
    for (a = ad_assets; a->name && s->nicons < 16; a++) {
        if (!strcmp(a->name, "mark")) {
            adgl_tex_rgba(&s->mark, a->px, a->w, a->h, 1);
            continue;
        }
        adgl_tex_rgba(&s->icons[s->nicons], a->px, a->w, a->h, 1);
        s->icon_names[s->nicons++] = a->name;
    }
    text(s, &s->title, "Apps", F_HEAD, 40);
    text(s, &s->subtitle, "Apps \xB7 OpenDH", F_BODY, 17);
    s->ok = 1;
    return s;
}

void ad_scene_free(ADScene *s)
{
    if (!s) return;
    adgl_free(&s->gl);  /* the context owns every texture */
    free(s);
}

void ad_scene_bind(ADScene *s, const ADApplet *ap, int n)
{
    int i;
    if (n > MAX_N) n = MAX_N;
    for (i = 0; i < s->n; i++) {
        adgl_tex_free(&s->card[i].name);
        adgl_tex_free(&s->card[i].sub);
        adgl_tex_free(&s->card[i].status);
    }
    s->n = n;
    for (i = 0; i < n; i++) {
        CardArt *c = &s->card[i];
        memset(c, 0, sizeof *c);
        c->icon_key = ap[i].icon;
        c->installed = ap[i].installed;
        text_fitted(s, &c->name, ap[i].name, F_HEAD, n <= 4 ? 30 : 26, 20, TILE_TEXT_W);
        text_fitted(s, &c->sub, ap[i].installed ? ap[i].sub : "Not installed", F_BODY,
                    18, 15, TILE_TEXT_W);
    }
}

void ad_scene_intro(ADScene *s, long long now_ms)
{
    s->intro_ms = now_ms;
    s->launch_idx = -1;
    s->ring_init = 0;
    memset(s->press, 0, sizeof s->press);
    memset(s->press_down, 0, sizeof s->press_down);
}

void ad_scene_press(ADScene *s, int idx, int down)
{
    int i;
    for (i = 0; i < MAX_N; i++) s->press_down[i] = 0;
    if (idx >= 0 && idx < MAX_N) s->press_down[idx] = down;
}

void ad_scene_launch(ADScene *s, int idx, long long now_ms)
{
    s->launch_idx = idx;
    s->launch_ms = now_ms;
}

#define LAUNCH_MS 280

int ad_scene_launch_done(const ADScene *s, long long now_ms)
{
    return s->launch_idx >= 0 && now_ms - s->launch_ms >= LAUNCH_MS;
}

void ad_scene_cancel_launch(ADScene *s) { s->launch_idx = -1; }

long long ad_scene_frames(const ADScene *s) { return s->gl.frames; }

int ad_scene_shot(ADScene *s, const char *path) { return adgl_shot(&s->gl, path); }

/* ------------------------------------------------------------------ frame */

static void quad_scaled(ADGl *gl, const ADTex *t, float cx, float cy, float w, float h,
                        float s, float a)
{
    adgl_quad(gl, t, cx - w * s / 2, cy - h * s / 2, w * s, h * s, a, a, a, a, 0);
}

static void draw_background(ADScene *s, float t_s, float fade)
{
    ADGl *gl = &s->gl;
    float t = s->calm ? 0 : t_s;
    adgl_bind(gl, &s->bgt);
    adgl_blend(gl, ADGL_BLEND_OFF);
    adgl_quad(gl, &s->bg_base, 0, 0, BG_W, BG_H, 1, 1, 1, 1, 0);
    adgl_blend(gl, ADGL_BLEND_ADD);
    {
        /* amber drifts along the top left, graphite along the bottom right:
         * slow (≈40 s and ≈55 s periods), low intensity, never in sync */
        float ax = BG_W * (0.12f + 0.10f * sinf(t * 0.157f));
        float ay = BG_H * (0.02f + 0.08f * sinf(t * 0.113f + 1.3f));
        float bx = BG_W * (0.82f + 0.08f * sinf(t * 0.121f + 2.1f));
        float by = BG_H * (0.92f + 0.08f * cosf(t * 0.097f));
        float as = BG_W * 0.95f, bs = BG_W * 1.05f;
        float ia = 0.11f, ib = 0.13f;
        adgl_quad(gl, &s->glow, ax - as / 2, ay - as / 2, as, as,
                  0xEB / 255.f * ia, 0x82 / 255.f * ia, 0x03 / 255.f * ia, 0, 0);
        adgl_quad(gl, &s->glow, bx - bs / 2, by - bs / 2, bs, bs,
                  0x8A / 255.f * ib, 0x98 / 255.f * ib, 0xA6 / 255.f * ib, 0, 0);
    }
    adgl_bind(gl, NULL);
    adgl_blend(gl, ADGL_BLEND_OFF);
    adgl_quad(gl, &s->bgt.tex, 0, 0, (float)gl->w, (float)gl->h,
              fade, fade, fade, 1, 1);
}

static void format_clock(const ADUi *ui, char *clk, size_t cn, char *date, size_t dn)
{
    static const char *wd[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *mo[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    time_t now = time(NULL);
    struct tm tm = *localtime(&now);
    int h12 = ui->clock_hh % 12;
    if (h12 == 0) h12 = 12;
    snprintf(clk, cn, "%d:%02d", h12, ui->clock_mm);
    snprintf(date, dn, "%s, %s %d  \xB7  %s", wd[tm.tm_wday], mo[tm.tm_mon], tm.tm_mday,
             ui->clock_hh < 12 ? "AM" : "PM");
}

int ad_scene_frame(ADScene *s, const ADUi *ui, const ADApplet *ap, int n, long long now)
{
    ADGl *gl = &s->gl;
    ADRect r[MAX_N];
    int cols, i, busy = 0;
    float t_in = (float)(now - s->intro_ms);
    float dt = s->last_ms ? (float)(now - s->last_ms) / 1000.f : 0.016f;
    float fade_in = ease_out_cubic(t_in / 420.f);
    float launch_t = s->launch_idx >= 0 ? clampf((now - s->launch_ms) / (float)LAUNCH_MS, 0, 1) : 0;
    float content_a;
    int tall = n <= 4, dense = n > 8;
    const ADTex *cardtex = dense ? &s->card_dense : tall ? &s->card_tall : &s->card_short;
    const ADTex *ringtex = dense ? &s->ring_dense : tall ? &s->ring_tall : &s->ring_short;
    char clk[16], date[40];

    if (dt > 0.1f) dt = 0.1f;
    s->last_ms = now;
    if (n > MAX_N) n = MAX_N;
    ad_scene_layout(n, r, &cols);

    /* strings that change: clock, date, banner, hints, details sheet */
    format_clock(ui, clk, sizeof clk, date, sizeof date);
    if (strcmp(clk, s->clock_str)) {
        snprintf(s->clock_str, sizeof s->clock_str, "%s", clk);
        text(s, &s->clock, clk, F_BODY, 58);
    }
    if (strcmp(date, s->date_str)) {
        snprintf(s->date_str, sizeof s->date_str, "%s", date);
        text(s, &s->date, date, F_BODY, 17);
    }
    if (ui->banner[0] && strcmp(ui->banner, s->banner_str)) {
        snprintf(s->banner_str, sizeof s->banner_str, "%s", ui->banner);
        text(s, &s->banner, ui->banner, F_BODY, 21);
    }
    if (s->hint_touch != ui->touch_only) {
        s->hint_touch = ui->touch_only;
        text(s, &s->hint_l, ui->touch_only ? "Tap an app to open it"
                                           : "Turn to choose  \xB7  Press to open  \xB7  Hold for details",
             F_BODY, 17);
        text(s, &s->hint_r, "HOME returns to the car", F_BODY, 17);
    }
    if (ui->help && s->sheet_for != ui->selected && ui->selected < n) {
        const ADApplet *a = &ap[ui->selected];
        char exec[340];
        s->sheet_for = ui->selected;
        text_fitted(s, &s->sheet_title, a->name, F_HEAD, 34, 24, 540);
        {
            /* one or two lines inside the 680 px text column */
            const char *note = a->note[0] ? a->note : a->sub;
            text(s, &s->sheet_note, note, F_BODY, 20);
            adgl_tex_free(&s->sheet_note2);
            if (s->sheet_note.adv > 680) {
                char l1[128];
                int len = (int)strlen(note), cut = len * 680 / s->sheet_note.adv;
                if (cut > (int)sizeof l1 - 1) cut = (int)sizeof l1 - 1;
                while (cut > 0 && note[cut] != ' ') cut--;
                if (cut > 0) {
                    snprintf(l1, sizeof l1, "%.*s", cut, note);
                    text(s, &s->sheet_note, l1, F_BODY, 20);
                    text(s, &s->sheet_note2, note + cut + 1, F_BODY, 20);
                }
            }
        }
        snprintf(exec, sizeof exec, "%s%s", a->route[0] ? "launcher route /launch/" : "",
                 a->route[0] ? a->route : (a->exec[0] ? a->exec : "no exec"));
        text(s, &s->sheet_exec, exec, F_BODY, 16);
        text(s, &s->sheet_close, ui->touch_only ? "Tap anywhere to close" : "Press to close",
             F_BODY, 17);
    }

    content_a = fade_in * (1.f - ease_out_cubic(launch_t) * 0.85f);

    /* ---- background ---- */
    draw_background(s, now / 1000.f, 0.25f + 0.75f * fade_in);

    adgl_blend(gl, ADGL_BLEND_OVER);

    /* ---- header ---- */
    {
        float hp = ease_out_cubic((t_in - 60) / 480.f);
        float a = hp * content_a, dy = (1 - hp) * -14;
        if (s->mark.id) adgl_quad(gl, &s->mark, 64, 34 + dy, 60, 60, a, a, a, a, 0);
        adgl_text(gl, &s->title, 138, 72 + dy, 1, C_SNOW, a);
        adgl_text(gl, &s->subtitle, 140, 96 + dy, 1, C_DIM, a);
        if (s->clock.id)
            adgl_text(gl, &s->clock, 1216 - s->clock.adv, 78 + dy, 1, C_SNOW, a);
        if (s->date.id)
            adgl_text(gl, &s->date, 1216 - s->date.adv, 104 + dy, 1, C_DIM, a);
        adgl_fill(gl, 64, 124 + dy, 1152, 1, 1, 1, 1, 0.06f * a);
        if (hp < 1) busy = 1;
    }

    /* ---- selection ring target ---- */
    if (n > 0 && ui->selected < n) {
        ADRect sr = r[ui->selected];
        float tx = sr.x + sr.w / 2.f, ty = sr.y + sr.h / 2.f;
        float want = (ui->focus_visible && !ui->help) ? 1.f : 0.f;
        if (!s->ring_init) { s->ring_x = tx; s->ring_y = ty; s->ring_init = 1; }
        s->ring_x = approach(s->ring_x, tx, 16.f, dt);
        s->ring_y = approach(s->ring_y, ty, 16.f, dt);
        s->ring_a = approach(s->ring_a, want, 10.f, dt);
        if (fabsf(s->ring_x - tx) > 0.3f || fabsf(s->ring_y - ty) > 0.3f ||
            fabsf(s->ring_a - want) > 0.01f) busy = 1;
    }

    /* ---- cards ---- */
    for (i = 0; i < n; i++) {
        const CardArt *c = &s->card[i];
        float p = (t_in - 140 - 70 * i) / 520.f;
        float e = ease_out_back(p), a = ease_out_cubic(p);
        float cx = r[i].x + r[i].w / 2.f, cy = r[i].y + r[i].h / 2.f + (1 - e) * 36;
        float sc = 0.92f + 0.08f * e;
        float dim = c->installed ? 1.f : 0.45f;
        float ca;
        const ADTex *ic = icon_for(s, c->icon_key);
        float icon_sz = dense ? 56.f : tall ? 112.f : 92.f;
        float icon_y, name_y, sub_y;

        s->press[i] = approach(s->press[i], s->press_down[i] ? 1.f : 0.f, 22.f, dt);
        if (fabsf(s->press[i] - (s->press_down[i] ? 1.f : 0.f)) > 0.01f) busy = 1;
        sc *= 1.f - 0.045f * s->press[i];
        if (p < 1) busy = 1;

        ca = a * content_a;
        if (s->launch_idx >= 0) {
            if (i == s->launch_idx) {
                sc *= 1.f + 0.07f * ease_out_cubic(launch_t);
                ca = a * fade_in;
            } else {
                ca *= 1.f - launch_t;
            }
        }
        if (ca <= 0.003f) continue;

        quad_scaled(gl, cardtex, cx, cy, (float)cardtex->w, (float)cardtex->h, sc, ca);

        /* ring under the content so it frames the card */
        if (i == ui->selected && s->ring_a > 0.01f) {
            float ra = s->ring_a * content_a;
            float rsc = 0.92f + 0.08f * e;
            quad_scaled(gl, ringtex, s->ring_x, s->ring_y + (1 - e) * 36,
                        (float)ringtex->w, (float)ringtex->h, rsc * (1.f - 0.045f * s->press[i]), ra);
        }

        icon_y = cy + (-r[i].h / 2.f + (dense ? 12 : tall ? 50 : 36)) * sc;
        if (ic) {
            float is = icon_sz * sc;
            float ia = ca * dim;
            /* soft halo in the glyph's colour; the focused card's breathes */
            ADRGB hc = halo_for(c->icon_key);
            float focus = (i == ui->selected) ? s->ring_a : 0.f;
            float breathe = s->calm ? 0.f : 0.5f + 0.5f * sinf(now / 1000.f * 2.1f);
            float ha = ca * dim * (0.20f + focus * (0.14f + 0.10f * breathe) + 0.20f * s->press[i]);
            float hs = (icon_sz * 2.3f + focus * 14.f * breathe) * sc;
            float hy = icon_y + is / 2;
            adgl_blend(gl, ADGL_BLEND_ADD);
            adgl_quad(gl, &s->glow, cx - hs / 2, hy - hs / 2, hs, hs,
                      hc.r / 255.f * ha, hc.g / 255.f * ha, hc.b / 255.f * ha, 0, 0);
            adgl_blend(gl, ADGL_BLEND_OVER);
            adgl_quad(gl, ic, cx - is / 2, icon_y, is, is, ia, ia, ia, ia, 0);
            if (focus > 0.01f && !s->calm) busy |= 2;
        }
        name_y = icon_y + (icon_sz + (dense ? 32 : tall ? 58 : 44)) * sc;
        sub_y = name_y + (dense ? 24 : tall ? 30 : 26) * sc;
        if (c->name.id)
            adgl_text(gl, &c->name, cx - c->name.adv * sc / 2, name_y, sc,
                      c->installed ? C_SNOW : C_DIM, ca);
        if (c->sub.id)
            adgl_text(gl, &c->sub, cx - c->sub.adv * sc / 2, sub_y, sc,
                      c->installed ? C_DIM : C_FAINT, ca);
    }
    if (s->launch_idx >= 0) busy = 1;

    /* ---- footer ---- */
    {
        float fa = ease_out_cubic((t_in - 360) / 500.f) * content_a;
        adgl_text(gl, &s->hint_l, 76, 690, 1, C_FAINT, fa);
        adgl_text(gl, &s->hint_r, 1204 - s->hint_r.adv, 690, 1, C_FAINT, fa);
        if (fa < content_a) busy = 1;
    }

    /* ---- banner toast ---- */
    {
        float want = ui->banner[0] ? 1.f : 0.f;
        s->banner_a = approach(s->banner_a, want, 12.f, dt);
        if (fabsf(s->banner_a - want) > 0.01f) busy = 1;
        if (s->banner_a > 0.01f && s->banner.id) {
            float a = s->banner_a;
            float y = 632 + (1 - a) * 24;
            /* group = amber dot + gap + text, centred; the pill hugs it */
            float group = 10.f + 14.f + (float)s->banner.adv;
            float inner = group + 64.f;
            float th = (float)s->toast.h, m = 24.f;     /* toast texture margin */
            float gx = 640.f - group / 2;
            if (inner > 760) inner = 760;
            adgl_quad(gl, &s->toast, 640 - inner / 2 - m, y - th / 2, inner + 2 * m, th, a, a, a, a, 0);
            adgl_quad(gl, &s->glow, gx - 3, y - 8, 16, 16,
                      0xFD / 255.f * a, 0xA8 / 255.f * a, 0x1C / 255.f * a, a, 0);
            adgl_text(gl, &s->banner, gx + 24, y + 7, 1, C_SNOW, a);
        }
    }

    /* ---- details sheet ---- */
    {
        float want = ui->help ? 1.f : 0.f;
        s->sheet_a = approach(s->sheet_a, want, 14.f, dt);
        if (fabsf(s->sheet_a - want) > 0.01f) busy = 1;
        if (s->sheet_a > 0.01f && s->sheet_for >= 0) {
            float a = s->sheet_a, sc = 0.94f + 0.06f * a;
            float cx = 640, cy = 380;
            const ADTex *ic = ui->selected < n ? icon_for(s, s->card[ui->selected].icon_key) : NULL;
            adgl_quad(gl, &s->scrim, 0, 0, (float)gl->w, (float)gl->h, 0, 0, 0, 0.55f * a, 0);
            quad_scaled(gl, &s->sheet, cx, cy, (float)s->sheet.w, (float)s->sheet.h, sc, a);
            if (ic) adgl_quad(gl, ic, cx - 380 * sc + 40 * sc, cy - 190 * sc + 40 * sc,
                              96 * sc, 96 * sc, a, a, a, a, 0);
            adgl_text(gl, &s->sheet_title, cx - 380 * sc + 160 * sc, cy - 190 * sc + 92 * sc, sc, C_SNOW, a);
            adgl_text(gl, &s->sheet_note, cx - 380 * sc + 40 * sc, cy - 190 * sc + 180 * sc, sc, C_DIM, a);
            adgl_text(gl, &s->sheet_note2, cx - 380 * sc + 40 * sc, cy - 190 * sc + 210 * sc, sc, C_DIM, a);
            adgl_text(gl, &s->sheet_exec, cx - 380 * sc + 40 * sc, cy - 190 * sc + 252 * sc, sc, C_FAINT, a);
            adgl_fill(gl, cx - 340 * sc, cy - 190 * sc + 284 * sc, 680 * sc, 1, 1, 1, 1, 0.07f * a);
            adgl_text(gl, &s->sheet_close, cx - s->sheet_close.adv * sc / 2, cy - 190 * sc + 330 * sc,
                      sc, C_SIGNAL, a);
        }
    }

    adgl_swap(gl);

    if (busy & 1) return 0;
    if (s->calm) return -1;
    return 33;   /* ambient drift at ~30 fps */
}
