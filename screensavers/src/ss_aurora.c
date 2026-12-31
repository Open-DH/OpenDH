/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ss_aurora — northern-lights curtains over a dark ridge.
 *
 * Three ribbons fold and drift across a starry sky behind two ridge silhouettes.
 * Music brightens them, makes them taller and quickens their shimmering rays;
 * speed quickens their drift; turns lean their tops.
 *
 * GPU budget (SGX535, measured): the ribbons are the only translucent area,
 * about 0.9 of the screen in total (1.1 when loud), so right at the measured
 * one-layer budget (~9.4 ms). Sky and ridges are opaque; 600 small star points.
 * measured: that ran at 13 fps (16 with two ribbons). The sky and ribbons are
 * soft, so they are now drawn at 1/4 size (--opt rdiv=N) and stretched; the stars
 * and the ridges, which need crisp edges, are drawn at full size after it.
 * Shaders: src/glsl/aurora.vs, aurora.fs, star.vs, dot.fs, quad.vs, sky.fs, flat.fs.
 */
#include "sshost.h"
#include "glsl.h"

#include <math.h>

#define COLS 180
#define N_STAR 600
#define RIDGE_N 201

typedef struct { float base, h, ph, c1[3], c2[3]; } ribbon_t;
static const ribbon_t RIB[3] = {
    { -0.18f, 0.80f, 0.0f, { 0.25f, 0.95f, 0.55f }, { 0.55f, 0.35f, 0.85f } },
    {  0.10f, 0.55f, 2.1f, { 0.20f, 0.80f, 0.70f }, { 0.30f, 0.40f, 0.90f } },
    { -0.34f, 0.45f, 4.3f, { 0.40f, 0.95f, 0.45f }, { 0.85f, 0.40f, 0.70f } },
};

static GLuint g_mesh, g_stars, g_quad, g_far, g_near, g_rib, g_star, g_sky, g_flat;
static double g_drift, g_sway;
static ss_rt_t g_rt;
static int g_have_rt;
static int g_nrib = 3;   /* --opt ribbons=N: fewer ribbons if the car runs slow */

static GLuint ridge(float amp, float base, float seed)
{
    GLfloat r[RIDGE_N * 4];
    int i;
    for (i = 0; i < RIDGE_N; i++) {
        float x = (float)i / 100.0f - 1.0f;
        float y = base + amp * (0.55f * sinf(x * 2.1f + seed) + 0.30f * sinf(x * 5.3f + seed * 2.0f) +
                                0.12f * sinf(x * 13.0f + seed * 3.0f) + 0.05f * sinf(x * 31.0f + seed));
        r[i * 4] = x; r[i * 4 + 1] = -1.0f; r[i * 4 + 2] = x; r[i * 4 + 3] = y;
    }
    return ss_vbo(r, (int)sizeof(r), GL_STATIC_DRAW);
}

static int aurora_init(int w, int h)
{
    static GLfloat m[(COLS + 1) * 4], st[N_STAR * 4];
    static const GLfloat QUAD[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    int i;
    for (i = 0; i <= COLS; i++) {
        m[i * 4] = (float)i / COLS; m[i * 4 + 1] = 0.0f;
        m[i * 4 + 2] = (float)i / COLS; m[i * 4 + 3] = 1.0f;
    }
    for (i = 0; i < N_STAR; i++) {
        float x = ss_frand() * 2.0f - 1.0f, y = ss_frand() * 1.6f - 0.5f, z = ss_frand();
        float b = (0.15f + 0.6f * ss_frand()) * (float)ss_clamp((y + 0.4) / 0.6, 0.0, 1.0);
        st[i * 4] = x; st[i * 4 + 1] = y; st[i * 4 + 2] = 1.0f + 2.2f * z * ss_frand(); st[i * 4 + 3] = b;
    }
    g_mesh = ss_vbo(m, (int)sizeof(m), GL_STATIC_DRAW);
    g_stars = ss_vbo(st, (int)sizeof(st), GL_STATIC_DRAW);
    g_quad = ss_vbo(QUAD, (int)sizeof(QUAD), GL_STATIC_DRAW);
    g_far = ridge(0.10f, -0.52f, 0.4f);
    g_near = ridge(0.07f, -0.68f, 2.2f);
    g_nrib = (int)ss_clamp(ss_opt_int("ribbons", 3), 1, 3);
    {
        int d = (int)ss_clamp(ss_opt_int("rdiv", 4), 1, 16);
        g_have_rt = d > 1 && ss_rt_make(&g_rt, w / d, h / d);
    }
    g_rib = ss_prog(GLSL_aurora_vs, GLSL_aurora_fs, "a_r", NULL);
    g_star = ss_prog(GLSL_star_vs, GLSL_dot_fs, "a_p", NULL);
    g_sky = ss_prog(GLSL_quad_vs, GLSL_sky_fs, "a_p", NULL);
    g_flat = ss_prog(GLSL_quad_vs, GLSL_flat_fs, "a_p", NULL);
    return g_rib && g_star && g_sky && g_flat;
}

static void aurora_step(double dt, const ss_in_t *in)
{
    double sp = in->speed_kmh / 100.0;
    g_drift += dt * (0.06 + 0.22 * (sp < 1.5 ? sp : 1.5)) * in->motion;
    g_sway = ss_ease(g_sway, ss_clamp(in->yaw_dps / 30.0, -1.0, 1.0) * 0.18 * in->motion, dt, 1.6);
}

static void aurora_draw(double t, const ss_in_t *in)
{
    float b = (float)in->bright, mus = (float)(in->music * in->motion);
    int i;
    glDisable(GL_BLEND);
    if (g_have_rt) ss_rt_bind(&g_rt);
    glUseProgram(g_sky);
    glUniform1f(glGetUniformLocation(g_sky, "u_bright"), b);
    ss_attribs(g_quad, 2, 2, 0, 0, 0, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glUseProgram(g_rib);
    glUniform1f(glGetUniformLocation(g_rib, "u_drift"), (float)fmod(g_drift, 6283.0));
    glUniform1f(glGetUniformLocation(g_rib, "u_sway"), (float)g_sway);
    glUniform1f(glGetUniformLocation(g_rib, "u_energy"), mus);
    glUniform1f(glGetUniformLocation(g_rib, "u_time"), (float)t);
    glUniform1f(glGetUniformLocation(g_rib, "u_music"), mus);
    glUniform1f(glGetUniformLocation(g_rib, "u_bright"), b * 0.85f);
    ss_attribs(g_mesh, 2, 2, 0, 0, 0, 0, 0);
    for (i = 0; i < g_nrib; i++) {
        glUniform1f(glGetUniformLocation(g_rib, "u_base"), RIB[i].base);
        glUniform1f(glGetUniformLocation(g_rib, "u_h"), RIB[i].h);
        glUniform1f(glGetUniformLocation(g_rib, "u_ph"), RIB[i].ph);
        glUniform3f(glGetUniformLocation(g_rib, "u_c1"), RIB[i].c1[0], RIB[i].c1[1], RIB[i].c1[2]);
        glUniform3f(glGetUniformLocation(g_rib, "u_c2"), RIB[i].c2[0], RIB[i].c2[1], RIB[i].c2[2]);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, (COLS + 1) * 2);
    }
    if (g_have_rt) {
        ss_rt_bind(NULL);
        ss_rt_blit(&g_rt, NULL);           /* opaque: replaces the panel */
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
    }

    /* stars are additive, so drawing them after the ribbons looks the same */
    glUseProgram(g_star);
    glUniform1f(glGetUniformLocation(g_star, "u_t"), (float)t);
    glUniform1f(glGetUniformLocation(g_star, "u_bright"), b);
    ss_attribs(g_stars, 4, 4, 0, 0, 0, 0, 0);
    glDrawArrays(GL_POINTS, 0, N_STAR);

    glDisable(GL_BLEND);
    glUseProgram(g_flat);
    glUniform1f(glGetUniformLocation(g_flat, "u_bright"), b);
    glUniform3f(glGetUniformLocation(g_flat, "u_col"), 0.022f, 0.035f, 0.045f);
    ss_attribs(g_far, 2, 2, 0, 0, 0, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, RIDGE_N * 2);
    glUniform3f(glGetUniformLocation(g_flat, "u_col"), 0.004f, 0.008f, 0.012f);
    ss_attribs(g_near, 2, 2, 0, 0, 0, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, RIDGE_N * 2);
}

static const ss_scene_t SCENE = {
    "ss_aurora", "northern lights over a dark ridge; music, speed and steering move them",
    aurora_init, aurora_step, aurora_draw
};

int main(int argc, char **argv) { return ss_run(&SCENE, argc, argv); }
