/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ss_topo — an abstract topographic map that scrolls under the car, heading up.
 *
 * The terrain is invented but shaped like real land: tools/make_terrain.c builds it
 * offline from warped ridges and droplet erosion (dendritic valleys, open lowlands),
 * the same 8 km tile every run, baked into the binary. The route is real:
 * the car's path is dead-reckoned from speed and turn rate and drawn behind the
 * "you are here" mark. The line is thicker where you drove slowly and grows where
 * you stopped. The map zooms out with speed so the motion stays slow on screen
 * (about 1.4 % of the screen height per second at 100 km/h).
 *
 * GPU budget (SGX535, measured): the map is one opaque full-screen pass with two
 * bilinear fetches from a 512x512 RGB texture (height in r, slope in g and b, so
 * contour lines keep a steady pixel width without derivatives). The route is a
 * thin additive strip of at most 1,202 vertices rebuilt on the CPU each frame. No
 * full-screen translucent layer. measured: drawn straight to the panel the map
 * pass ran at 7.5 fps (about 130 ms a frame), at half size 23 fps.
 *
 * So the map is now cached: it is drawn at --opt mapres=67 % of the panel into a
 * target that covers MAP_K times the panel, one band of --opt mapstrips=12 per
 * frame, into the back of two targets with the camera frozen for that build. The
 * finished one is shown by a single-fetch stretch whose corner texture
 * coordinates carry it from the camera it was drawn with to the camera now
 * (rotation, zoom and travel are affine, so four corners are exact). Turning and
 * driving stay smooth at the panel rate; the map detail refreshes about every
 * mapstrips frames, which at its slow scroll is not visible. The route and the
 * car mark are drawn at full size on top.
 * Shaders: src/glsl/topo.fs, mapq.vs, trail.vs, trail.fs, car.vs, car.fs.
 */
#include "sshost.h"
#include "glsl.h"
#include "terrain.h"   /* built by tools/make_terrain.c */

#include <math.h>
#include <stdio.h>
#include <string.h>

#define MAXP 600        /* route points kept, one every 20 m: 12 km             */
#define STEP_KM 0.02
#define CAR_Y (-0.45f)  /* where "you" sit on screen, in clip space             */

typedef struct { double x, y; float slow, dwell; } pt_t;

static GLuint g_tex, g_quad, g_trail, g_car, g_map, g_tp, g_cp;
#define MAP_K 1.2       /* map target covers 1.2x the panel each way           */

typedef struct { double x, y, hd, scale; } cam_t;
static ss_rt_t g_rt[2];
static int g_cache, g_front, g_strip, g_strips = 8, g_built;
static double g_linemin = 0.7;   /* --opt mapline=70: percent of a target pixel */
static cam_t g_cf, g_cb;  /* camera of the front target, of the one being built */
static int g_w = 1280, g_h = 720;
static double g_x, g_y, g_hd, g_scale = 1.0;
static pt_t g_pts[MAXP];
static int g_np;
static GLfloat g_tv[(MAXP + 1) * 2 * 4];

static GLuint make_terrain(void)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, TERRAIN_N, TERRAIN_N, 0, GL_RGB, GL_UNSIGNED_BYTE, TERRAIN);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    return t;
}

static int topo_init(int w, int h)
{
    static const GLfloat QUAD[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static const GLfloat CAR[] = { 0.0f, CAR_Y };
    g_w = w;
    g_h = h;
    g_tex = make_terrain();
    g_quad = ss_vbo(QUAD, (int)sizeof(QUAD), GL_STATIC_DRAW);
    g_car = ss_vbo(CAR, (int)sizeof(CAR), GL_STATIC_DRAW);
    g_trail = ss_vbo(NULL, (int)sizeof(g_tv), GL_DYNAMIC_DRAW);
    g_map = ss_prog(GLSL_mapq_vs, GLSL_topo_fs, "a_p", NULL);
    g_tp = ss_prog(GLSL_trail_vs, GLSL_trail_fs, "a_p", "a_q");
    g_cp = ss_prog(GLSL_car_vs, GLSL_car_fs, "a_p", NULL);
    {
        int res = (int)ss_clamp(ss_opt_int("mapres", 67), 10, 100);
        int mw = (int)(w * MAP_K * res / 100.0), mh = (int)(h * MAP_K * res / 100.0);
        g_strips = (int)ss_clamp(ss_opt_int("mapstrips", 12), 1, 64);
        g_linemin = ss_clamp(ss_opt_int("mapline", 70), 10, 200) / 100.0;
        g_cache = ss_rt_make(&g_rt[0], mw, mh) && ss_rt_make(&g_rt[1], mw, mh);
        printf("ss_topo: map %s, %d%% x %.1f, %d strips\n", g_cache ? "cached" : "direct",
               res, MAP_K, g_strips);
    }
    return g_tex && g_map && g_tp && g_cp;
}

static void topo_step(double dt, const ss_in_t *in)
{
    double v = in->speed_kmh / 3600.0, sp = in->speed_kmh / 100.0;   /* km/s */
    pt_t *L = g_np ? &g_pts[g_np - 1] : NULL;
    g_hd += in->yaw_dps * 3.14159265 / 180.0 * dt;
    g_x += sin(g_hd) * v * dt;
    g_y += cos(g_hd) * v * dt;
    g_scale = ss_ease(g_scale, 0.75 + 0.9 * (sp < 1.5 ? sp : 1.5), dt, 3.0);
    if (!L || hypot(g_x - L->x, g_y - L->y) > STEP_KM) {
        if (g_np == MAXP) { memmove(g_pts, g_pts + 1, sizeof(pt_t) * (MAXP - 1)); g_np--; }
        g_pts[g_np].x = g_x;
        g_pts[g_np].y = g_y;
        g_pts[g_np].slow = (float)(1.0 - ss_clamp(in->speed_kmh / 60.0, 0.0, 1.0));
        g_pts[g_np].dwell = 0.0f;
        g_np++;
    } else if (in->speed_kmh < 5.0) {
        L->dwell = (float)ss_clamp(L->dwell + dt / 25.0, 0.0, 1.0);
    }
}

/* Draw the map with camera k into whatever is bound; k covers kk times the panel
   and px_h is the bound target's height in pixels (contour widths stay in pixels). */
static void map_pass(const cam_t *k, double kk, int px_h, float b)
{
    double A = (double)g_w / g_h;
    glDisable(GL_BLEND);
    glUseProgram(g_map);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_tex);
    glUniform1i(glGetUniformLocation(g_map, "u_tex"), 0);
    /* every texture and grid period divides 8 km, so wrapping keeps mediump exact */
    glUniform2f(glGetUniformLocation(g_map, "u_c"), (float)(k->x - 8.0 * floor(k->x / 8.0)),
                (float)(k->y - 8.0 * floor(k->y / 8.0)));
    glUniform2f(glGetUniformLocation(g_map, "u_rot"), (float)cos(k->hd), (float)sin(k->hd));
    glUniform1f(glGetUniformLocation(g_map, "u_scale"), (float)k->scale);
    glUniform1f(glGetUniformLocation(g_map, "u_aspect"), (float)A);
    glUniform1f(glGetUniformLocation(g_map, "u_bright"), b);
    glUniform1f(glGetUniformLocation(g_map, "u_k"), (float)kk);
    /* contour widths in panel pixels, as drawn straight to the panel, but never
       under g_linemin target pixels (thinner lines break up when stretched) */
    {
        double panel = k->scale * 2.0 / g_h, target = k->scale * 2.0 * kk / px_h;
        double px = panel > target * g_linemin ? panel : target * g_linemin;
        glUniform1f(glGetUniformLocation(g_map, "u_px"), (float)px);
    }
    glUniform1f(glGetUniformLocation(g_map, "u_gk"), (float)(15.0 * TERRAIN_GK));
    ss_attribs(g_quad, 2, 2, 0, 0, 0, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* where panel corner (px, py) of camera now lands in the target drawn with camera f */
static void corner_uv(const cam_t *now, const cam_t *f, double px, double py, GLfloat *uv)
{
    double A = (double)g_w / g_h, c = cos(now->hd), s = sin(now->hd);
    double sx = px * A * now->scale, sy = (py + 0.45) * now->scale;
    double wx = sx * c + sy * s + now->x, wy = -sx * s + sy * c + now->y;
    double dx = wx - f->x, dy = wy - f->y, cf = cos(f->hd), sf = sin(f->hd);
    double qx = (dx * cf - dy * sf) / (f->scale * A), qy = (dx * sf + dy * cf) / f->scale - 0.45;
    uv[0] = (GLfloat)(qx / MAP_K * 0.5 + 0.5);
    uv[1] = (GLfloat)(qy / MAP_K * 0.5 + 0.5);
}

/* 0 until the first map is complete */
static int draw_map(float b)
{
    cam_t now;
    const ss_rt_t *back;
    GLfloat uv[8];
    int i, y0, y1;
    now.x = g_x; now.y = g_y; now.hd = g_hd; now.scale = g_scale;
    if (!g_cache) {
        map_pass(&now, 1.0, g_h, b);
        return 1;
    }
    back = &g_rt[!g_front];
    /* One band of the back target per frame, the first map too: the camera, a key or a tap is
       only seen between frames, so no frame may cost a whole map. */
    if (g_strip == 0) g_cb = now;
    ss_rt_bind(back);
    glEnable(GL_SCISSOR_TEST);
    y0 = back->h * g_strip / g_strips;
    y1 = back->h * (g_strip + 1) / g_strips;
    glScissor(0, y0, back->w, y1 - y0);
    map_pass(&g_cb, MAP_K, back->h, b);
    g_strip++;
    glDisable(GL_SCISSOR_TEST);
    ss_rt_bind(NULL);
    if (g_strip >= g_strips) {
        g_front = !g_front;
        g_cf = g_cb;
        g_strip = 0;
        g_built = 1;
    }
    if (!g_built) return 0;
    for (i = 0; i < 4; i++) corner_uv(&now, &g_cf, i & 1 ? 1.0 : -1.0, i & 2 ? 1.0 : -1.0, uv + i * 2);
    ss_rt_blit(&g_rt[g_front], uv);
    return 1;
}

static void topo_draw(double t, const ss_in_t *in)
{
    double c = cos(g_hd), s = sin(g_hd), A = (double)g_w / g_h;
    float b = (float)in->bright;
    int n = g_np + 1, i;
    static float sx[MAXP + 1], sy[MAXP + 1];

    if (!draw_map(b)) return;        /* black for the first g_strips frames */

    /* route: points to screen (heading up, car at CAR_Y), then a strip around them */
    for (i = 0; i < n; i++) {
        double px = i < g_np ? g_pts[i].x : g_x, py = i < g_np ? g_pts[i].y : g_y;
        double dx = px - g_x, dy = py - g_y;
        sx[i] = (float)((dx * c - dy * s) / g_scale / A);
        sy[i] = (float)((dx * s + dy * c) / g_scale + CAR_Y);
    }
    for (i = 0; i < n; i++) {
        int a = i > 0 ? i - 1 : 0, z = i < n - 1 ? i + 1 : n - 1;
        double tx = (sx[z] - sx[a]) * A, ty = sy[z] - sy[a], l = hypot(tx, ty);
        float slow = i < g_np ? g_pts[i].slow : 0.0f, dwell = i < g_np ? g_pts[i].dwell : 0.0f;
        double hw = (2.2 + 3.5 * slow + 9.0 * dwell) / g_h, nx, ny;
        float age = n > 1 ? (float)i / (float)(n - 1) : 1.0f, al = (0.15f + 0.85f * age) * 0.9f;
        if (l <= 0.0) l = 1.0;
        nx = -ty / l * hw / A;
        ny = tx / l * hw;
        g_tv[i * 8 + 0] = sx[i] + (float)nx; g_tv[i * 8 + 1] = sy[i] + (float)ny;
        g_tv[i * 8 + 2] = -1.0f;              g_tv[i * 8 + 3] = al;
        g_tv[i * 8 + 4] = sx[i] - (float)nx; g_tv[i * 8 + 5] = sy[i] - (float)ny;
        g_tv[i * 8 + 6] = 1.0f;               g_tv[i * 8 + 7] = al;
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glUseProgram(g_tp);
    glUniform1f(glGetUniformLocation(g_tp, "u_bright"), b);
    glBindBuffer(GL_ARRAY_BUFFER, g_trail);
    glBufferSubData(GL_ARRAY_BUFFER, 0, n * 8 * (int)sizeof(GLfloat), g_tv);
    ss_attribs(g_trail, 4, 2, 0, 2, 2, 0, 0);
    if (n > 1) glDrawArrays(GL_TRIANGLE_STRIP, 0, n * 2);

    glUseProgram(g_cp);
    glUniform1f(glGetUniformLocation(g_cp, "u_t"), (float)t);
    glUniform1f(glGetUniformLocation(g_cp, "u_bright"), b);
    ss_attribs(g_car, 2, 2, 0, 0, 0, 0, 0);
    glDrawArrays(GL_POINTS, 0, 1);
}

static const ss_scene_t SCENE = {
    "ss_topo", "a contour map that scrolls under you, heading up, drawing your route",
    topo_init, topo_step, topo_draw
};

int main(int argc, char **argv) { return ss_run(&SCENE, argc, argv); }
