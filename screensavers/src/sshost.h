/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * sshost - the shared runtime of the GLES2 screensavers ss_river, ss_aurora and
 * ss_topo (ss_space predates it and keeps its own copy).
 *
 * It owns everything that is not the picture: the override-redirect window over
 * the front panel, EGL, the exit rules (touch or key, the reverse camera, a
 * factory screen raised over us), CarPlay hide/show, the inputs and the fps log.
 * A scene supplies init/step/draw; step runs before draw every frame.
 */
#ifndef SSHOST_H
#define SSHOST_H

#include <EGL/egl.h>
#include <GLES2/gl2.h>

/* What the car is doing, smoothed nowhere: scenes do their own easing.
 *  - speed and yaw: /tmp/ss_space_input "speed_kmh yaw_deg_per_s", or the demo
 *    drive. Nothing in this repository writes the file.
 *  - music: /tmp/ss_signals, a "music=0..1" line, optional. A file older than
 *    3 s, or no line, is unknown; the host then fills a quiet stand-in and clears
 *    have_music so a scene can tell. */
typedef struct {
    double speed_kmh, yaw_dps;
    double music;        /* 0..1 loudness of what is playing                 */
    int have_music;
    double motion;       /* 1, or 0.45 with --calm: scale every movement     */
    double bright;       /* 1, or 0.70 with --calm                           */
} ss_in_t;

typedef struct {
    const char *name;                        /* program name, log prefix        */
    const char *about;                       /* one line for --help             */
    int (*init)(int w, int h);               /* GL is current; 0 = failed       */
    void (*step)(double dt, const ss_in_t *in);
    void (*draw)(double t, const ss_in_t *in);
} ss_scene_t;

int ss_run(const ss_scene_t *scene, int argc, char **argv);

/* scene options: --opt KEY=N on the command line (repeatable); def if absent.
   Read them in init. Used for on-car tuning without a rebuild. */
int ss_opt_int(const char *key, int def);

/* helpers for scenes */
float ss_frand(void);                        /* 0..1, fixed seed: same sky each run */
double ss_ease(double cur, double target, double dt, double tau);
double ss_clamp(double x, double lo, double hi);
GLuint ss_prog(const char *vs, const char *fs, const char *a0, const char *a1);
GLuint ss_vbo(const void *data, int bytes, GLenum usage);
/* bind vbo and up to 3 float attributes at locations 0..2: sizes[i] floats at
   offs[i] floats into a vertex of stride floats; a size of 0 ends the list */
void ss_attribs(GLuint vbo, int stride, int s0, int o0, int s1, int o1, int s2, int o2);

/* Render targets: draw a costly, smooth layer at a fraction of the panel and
 * stretch it over the panel in one opaque single-fetch pass. On the SGX535 a full
 * panel of per-pixel arithmetic costs 25-130 ms (measured on the car); the
 * stretch costs about what Space's nebula pass does (it holds 57 fps). Draw crisp
 * points and lines after the stretch, at full size. */
typedef struct { GLuint fbo, tex; int w, h; } ss_rt_t;
int ss_rt_make(ss_rt_t *rt, int w, int h);   /* 1 = ready; 0 = draw directly    */
void ss_rt_bind(const ss_rt_t *rt);          /* NULL: the panel; sets viewport  */
/* opaque stretch over the panel; uv: s,t for the corners (-1,-1) (1,-1) (-1,1)
   (1,1), or NULL for the whole target */
void ss_rt_blit(const ss_rt_t *rt, const GLfloat *uv);
int ss_panel_w(void);
int ss_panel_h(void);

#endif
