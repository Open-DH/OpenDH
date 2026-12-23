/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ss_river - a slow river of moonlit particles across the head unit screen.
 *
 * 1,800 particles flow left to right along a meandering river. Speed makes it run
 * faster and draws short trails behind each particle; steering bends the river;
 * music sends ripples down it and swells it. Parked and silent, it just drifts.
 *
 * GPU budget (SGX535): an opaque 64-column background strip whose fragment shader
 * is two exp()s, 1,800 additive points (1.5-6.5 px) and, when moving, 1,800 thin
 * trail lines. On the car, drawn straight to the panel it ran at 24 fps; the
 * background is smooth, so it is now drawn at 1/8 size (--opt bgdiv=N) and
 * stretched, and only the particles are drawn at full size.
 * All particle motion is in the vertex shader; the CPU sets eight uniforms.
 * Shaders: src/glsl/river.vs, river_bg.vs, river_bg.fs, dot.fs, line.fs.
 */
#include "sshost.h"
#include "glsl.h"

#include <math.h>

#define N_PART 1800
#define ST 7          /* floats per vertex: a_p(4) a_q(3) */
#define BG_COLS 64

static GLuint g_part_vbo, g_bg_vbo, g_pts, g_lines, g_bg;
static double g_flow, g_bend, g_rate;
static ss_rt_t g_rt;
static int g_have_rt;

static int river_init(int w, int h)
{
    static GLfloat v[N_PART * 2 * ST], bg[(BG_COLS + 1) * 4];
    int i, k;
    for (i = 0; i < N_PART; i++) {
        float lane = (ss_frand() + ss_frand() + ss_frand() - 1.5f) * 0.9f;
        float rate = (0.7f + 0.6f * ss_frand()) * (1.2f - 0.35f * fabsf(lane));
        float r1 = ss_frand(), sz = 1.5f + 5.0f * ss_frand() * ss_frand();
        float a[ST];
        a[0] = lane; a[1] = r1; a[2] = rate; a[3] = sz;
        a[4] = ss_frand(); a[5] = ss_frand(); a[6] = 0.0f;
        for (k = 0; k < ST; k++) v[i * 2 * ST + k] = v[i * 2 * ST + ST + k] = a[k];
        v[i * 2 * ST + ST + 6] = 1.0f;             /* tail vertex */
    }
    for (i = 0; i <= BG_COLS; i++) {
        float x = -1.0f + 2.0f * (float)i / BG_COLS;
        bg[i * 4] = x; bg[i * 4 + 1] = -1.0f; bg[i * 4 + 2] = x; bg[i * 4 + 3] = 1.0f;
    }
    g_part_vbo = ss_vbo(v, (int)sizeof(v), GL_STATIC_DRAW);
    g_bg_vbo = ss_vbo(bg, (int)sizeof(bg), GL_STATIC_DRAW);
    g_pts = ss_prog(GLSL_river_vs, GLSL_dot_fs, "a_p", "a_q");
    g_lines = ss_prog(GLSL_river_vs, GLSL_line_fs, "a_p", "a_q");
    g_bg = ss_prog(GLSL_river_bg_vs, GLSL_river_bg_fs, "a_p", NULL);
    glLineWidth(1.0f);
    {
        int d = (int)ss_clamp(ss_opt_int("bgdiv", 8), 1, 16);
        g_have_rt = d > 1 && ss_rt_make(&g_rt, w / d, h / d);
    }
    return g_pts && g_lines && g_bg;
}

static void river_step(double dt, const ss_in_t *in)
{
    double sp = in->speed_kmh / 100.0;
    g_rate = ss_ease(g_rate, (0.018 + 0.09 * (sp < 1.6 ? sp : 1.6)) * in->motion, dt, 0.8);
    g_flow = fmod(g_flow + g_rate * dt, 1000.0);
    g_bend = ss_ease(g_bend, ss_clamp(-in->yaw_dps / 30.0, -1.0, 1.0) * 0.32 * in->motion, dt, 1.4);
}

static void set_part(GLuint p, float t, float energy, float bright, float trail, float streak)
{
    glUseProgram(p);
    glUniform1f(glGetUniformLocation(p, "u_t"), t);
    glUniform1f(glGetUniformLocation(p, "u_bend"), (float)g_bend);
    glUniform1f(glGetUniformLocation(p, "u_energy"), energy);
    glUniform1f(glGetUniformLocation(p, "u_flow"), (float)g_flow);
    glUniform1f(glGetUniformLocation(p, "u_trail"), trail);
    glUniform1f(glGetUniformLocation(p, "u_bright"), bright);
    glUniform1f(glGetUniformLocation(p, "u_streak"), streak);   /* -1 location in dot.fs: ignored */
}

static void river_draw(double t, const ss_in_t *in)
{
    float energy = (float)(in->music * in->motion), bright = (float)in->bright;
    double trail = g_rate * 2.8 * 0.45, streak = ss_clamp((trail - 0.01) / 0.03, 0.0, 1.0);

    glDisable(GL_BLEND);
    if (g_have_rt) ss_rt_bind(&g_rt);
    glUseProgram(g_bg);
    glUniform1f(glGetUniformLocation(g_bg, "u_t"), (float)t);
    glUniform1f(glGetUniformLocation(g_bg, "u_bend"), (float)g_bend);
    glUniform1f(glGetUniformLocation(g_bg, "u_glow"), 1.0f + 0.5f * energy);
    glUniform1f(glGetUniformLocation(g_bg, "u_bright"), bright);
    ss_attribs(g_bg_vbo, 2, 2, 0, 0, 0, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, (BG_COLS + 1) * 2);
    if (g_have_rt) {
        ss_rt_bind(NULL);
        ss_rt_blit(&g_rt, NULL);
    }

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    set_part(g_pts, (float)t, energy, bright, 0.0f, 0.0f);
    ss_attribs(g_part_vbo, ST * 2, 4, 0, 3, 4, 0, 0);     /* heads only */
    glDrawArrays(GL_POINTS, 0, N_PART);
    if (streak > 0.0) {
        set_part(g_lines, (float)t, energy, bright, (float)trail, (float)(streak * 0.8));
        ss_attribs(g_part_vbo, ST, 4, 0, 3, 4, 0, 0);
        glDrawArrays(GL_LINES, 0, N_PART * 2);
    }
}

static const ss_scene_t SCENE = {
    "ss_river", "a slow river of moonlit particles; speed, steering and music move it",
    river_init, river_step, river_draw
};

int main(int argc, char **argv) { return ss_run(&SCENE, argc, argv); }
