/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * odh_gl.h — the App Kit GPU renderer (EGL 1.4 + OpenGL ES 2.0), M6.
 *
 * Shared with the AO Drive renderer; the adgl_* / ADGl names stay for that reason
 * (even one extra declaration here renumbers GCC's static-local symbols). New apps
 * include odh_ui.h, which adds the kit names (odh_gl, odh_tex, odh_target, odh_rgb),
 * frame pacing and the design tokens.
 *
 * Original header text:
 * the GPU renderer for AO Drive (EGL 1.4 + OpenGL ES 2.0).
 *
 * Same stack as the Space screensaver (57 fps LIVE on the SGX535):
 * EGL on the dashboard's existing X window, one textured-quad program,
 * premultiplied alpha everywhere.  Text is rasterised once per string with
 * Xft (the factory fonts) and uploaded as a texture.
 */
#ifndef AO_DRIVE_GL_H
#define AO_DRIVE_GL_H

#include <X11/Xlib.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

/* The AO Drive colour type. */
#ifndef AD_RGB_T
#define AD_RGB_T
typedef struct { unsigned char r, g, b; } ADRGB;
#endif

typedef struct {
    GLuint id;
    int    w, h;          /* texture size in pixels */
    int    baseline;      /* text: baseline offset from the top */
    int    ox;            /* text: pen origin offset from the left edge */
    int    adv;           /* text: advance width (layout width) */
} ADTex;

typedef struct {
    Display   *dpy;
    int        screen;
    Window     win;
    int        w, h;

    EGLDisplay ed;
    EGLSurface es;
    EGLContext ctx;

    GLuint prog;
    GLint  u_rect, u_uv, u_screen, u_color, u_tex;
    GLuint vbo;
    ADTex  white;          /* 1x1 opaque white for solid fills */

    int    fb_w, fb_h;     /* current target size (screen or FBO) */
    long long frames;
} ADGl;

int  adgl_init(ADGl *gl, Display *dpy, int screen, Window win, int w, int h);
void adgl_free(ADGl *gl);

/* Upload premultiplied RGBA.  linear=1 for bilinear filtering. */
int  adgl_tex_rgba(ADTex *t, const unsigned char *px, int w, int h, int linear);
void adgl_tex_free(ADTex *t);

/* Render-to-texture target (bilinear, clamped). */
typedef struct { ADTex tex; GLuint fbo; } ADTarget;
int  adgl_target(ADTarget *t, int w, int h);
void adgl_target_free(ADTarget *t);
void adgl_bind(ADGl *gl, ADTarget *t);      /* NULL = the window */

/* Blend modes */
#define ADGL_BLEND_OFF   0
#define ADGL_BLEND_OVER  1   /* premultiplied over */
#define ADGL_BLEND_ADD   2
void adgl_blend(ADGl *gl, int mode);
void adgl_clear(ADGl *gl, float r, float g, float b);

/* Draw texture t into (x,y,w,h) in target pixels (top-left origin), multiplied
 * by premultiplied colour (r,g,b,a).  flip_v samples the texture upside down
 * (render targets are stored bottom-up). */
void adgl_quad(ADGl *gl, const ADTex *t, float x, float y, float w, float h,
               float r, float g, float b, float a, int flip_v);
/* Solid colour rectangle (straight alpha in, premultiplied internally). */
void adgl_fill(ADGl *gl, float x, float y, float w, float h,
               float r, float g, float b, float a);
/* Text texture in colour c with opacity a, at its baseline-anchored position. */
void adgl_text(ADGl *gl, const ADTex *t, float x, float baseline_y, float scale,
               ADRGB c, float a);

void adgl_swap(ADGl *gl);
/* glReadPixels of the window into a binary PPM (top-down). */
int  adgl_shot(ADGl *gl, const char *path);

/* Rasterise s with Xft into an alpha texture.  family: fontconfig family
 * ("NewHDB", "NewHDR", ...), px: pixel size.  Returns 0 on success. */
int  adgl_text_tex(ADGl *gl, ADTex *t, const char *s, const char *family, int px);

#endif
