/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ad_gl.c — EGL/GLES2 renderer: one textured-quad program, premultiplied
 * alpha, render targets, Xft text textures and a glReadPixels screenshot.
 *
 * The EGL setup copies the Space screensaver, which is PROVEN
 * LIVE on this unit: eglGetDisplay(EGL_DEFAULT_DISPLAY), an RGB888
 * window config, ES2 context, swap interval 1.
 */
#include "odh_gl.h"
#include <X11/Xutil.h>
#include <X11/Xft/Xft.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *VS =
    "attribute vec2 a_pos;\n"
    "uniform vec4 u_rect;\n"      /* x, y, w, h in target pixels, top-left origin */
    "uniform vec4 u_uv;\n"        /* u0, v0, u1, v1 */
    "uniform vec2 u_screen;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 p = u_rect.xy + a_pos * u_rect.zw;\n"
    "  v_uv = mix(u_uv.xy, u_uv.zw, a_pos);\n"
    "  gl_Position = vec4(p.x / u_screen.x * 2.0 - 1.0, 1.0 - p.y / u_screen.y * 2.0, 0.0, 1.0);\n"
    "}\n";

static const char *FS =
    "precision mediump float;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec4 u_color;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = texture2D(u_tex, v_uv) * u_color; }\n";

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "[ad] gl: shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

int adgl_init(ADGl *gl, Display *dpy, int screen, Window win, int w, int h)
{
    EGLConfig cfg;
    EGLint n = 0;
    EGLint want[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    EGLint cattr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    GLuint vs, fs;
    GLint ok = 0;
    static const float quad[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
    static const unsigned char white[4] = { 255, 255, 255, 255 };

    memset(gl, 0, sizeof *gl);
    gl->dpy = dpy; gl->screen = screen; gl->win = win; gl->w = w; gl->h = h;

    gl->ed = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (gl->ed == EGL_NO_DISPLAY || !eglInitialize(gl->ed, NULL, NULL)) {
        fprintf(stderr, "[ad] gl: EGL init failed\n");
        gl->ed = EGL_NO_DISPLAY;
        return -1;
    }
    if (!eglChooseConfig(gl->ed, want, &cfg, 1, &n) || n < 1) {
        fprintf(stderr, "[ad] gl: no ES2 window config\n");
        adgl_free(gl); return -1;
    }
    gl->es = eglCreateWindowSurface(gl->ed, cfg, (EGLNativeWindowType)win, NULL);
    gl->ctx = eglCreateContext(gl->ed, cfg, EGL_NO_CONTEXT, cattr);
    if (gl->es == EGL_NO_SURFACE || gl->ctx == EGL_NO_CONTEXT ||
        !eglMakeCurrent(gl->ed, gl->es, gl->es, gl->ctx)) {
        fprintf(stderr, "[ad] gl: surface/context failed (0x%x)\n", (unsigned)eglGetError());
        adgl_free(gl); return -1;
    }
    eglSwapInterval(gl->ed, 1);

    vs = compile(GL_VERTEX_SHADER, VS);
    fs = compile(GL_FRAGMENT_SHADER, FS);
    if (!vs || !fs) { adgl_free(gl); return -1; }
    gl->prog = glCreateProgram();
    glAttachShader(gl->prog, vs);
    glAttachShader(gl->prog, fs);
    glBindAttribLocation(gl->prog, 0, "a_pos");
    glLinkProgram(gl->prog);
    glDeleteShader(vs); glDeleteShader(fs);
    glGetProgramiv(gl->prog, GL_LINK_STATUS, &ok);
    if (!ok) { fprintf(stderr, "[ad] gl: link failed\n"); adgl_free(gl); return -1; }
    glUseProgram(gl->prog);
    gl->u_rect = glGetUniformLocation(gl->prog, "u_rect");
    gl->u_uv = glGetUniformLocation(gl->prog, "u_uv");
    gl->u_screen = glGetUniformLocation(gl->prog, "u_screen");
    gl->u_color = glGetUniformLocation(gl->prog, "u_color");
    gl->u_tex = glGetUniformLocation(gl->prog, "u_tex");
    glUniform1i(gl->u_tex, 0);

    glGenBuffers(1, &gl->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, gl->vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glActiveTexture(GL_TEXTURE0);
    adgl_tex_rgba(&gl->white, white, 1, 1, 0);
    adgl_bind(gl, NULL);
    fprintf(stdout, "[ad] gl: %s / %s\n", (const char *)glGetString(GL_RENDERER),
            (const char *)glGetString(GL_VERSION));
    return 0;
}

void adgl_free(ADGl *gl)
{
    if (gl->ed == EGL_NO_DISPLAY || !gl->ed) return;
    if (gl->ctx != EGL_NO_CONTEXT && gl->ctx) {
        adgl_tex_free(&gl->white);
        if (gl->vbo) glDeleteBuffers(1, &gl->vbo);
        if (gl->prog) glDeleteProgram(gl->prog);
    }
    eglMakeCurrent(gl->ed, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (gl->ctx && gl->ctx != EGL_NO_CONTEXT) eglDestroyContext(gl->ed, gl->ctx);
    if (gl->es && gl->es != EGL_NO_SURFACE) eglDestroySurface(gl->ed, gl->es);
    eglTerminate(gl->ed);
    gl->ed = EGL_NO_DISPLAY;
    gl->ctx = EGL_NO_CONTEXT;
    gl->es = EGL_NO_SURFACE;
}

int adgl_tex_rgba(ADTex *t, const unsigned char *px, int w, int h, int linear)
{
    memset(t, 0, sizeof *t);
    glGenTextures(1, &t->id);
    glBindTexture(GL_TEXTURE_2D, t->id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    t->w = w; t->h = h;
    return t->id ? 0 : -1;
}

void adgl_tex_free(ADTex *t)
{
    if (t->id) glDeleteTextures(1, &t->id);
    memset(t, 0, sizeof *t);
}

int adgl_target(ADTarget *t, int w, int h)
{
    memset(t, 0, sizeof *t);
    if (adgl_tex_rgba(&t->tex, NULL, w, h, 1)) return -1;
    glGenFramebuffers(1, &t->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex.id, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        adgl_target_free(t);
        return -1;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return 0;
}

void adgl_target_free(ADTarget *t)
{
    if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
    adgl_tex_free(&t->tex);
    t->fbo = 0;
}

void adgl_bind(ADGl *gl, ADTarget *t)
{
    glBindFramebuffer(GL_FRAMEBUFFER, t ? t->fbo : 0);
    gl->fb_w = t ? t->tex.w : gl->w;
    gl->fb_h = t ? t->tex.h : gl->h;
    glViewport(0, 0, gl->fb_w, gl->fb_h);
    glUniform2f(gl->u_screen, (float)gl->fb_w, (float)gl->fb_h);
}

void adgl_blend(ADGl *gl, int mode)
{
    (void)gl;
    if (mode == ADGL_BLEND_OFF) { glDisable(GL_BLEND); return; }
    glEnable(GL_BLEND);
    if (mode == ADGL_BLEND_ADD) glBlendFunc(GL_ONE, GL_ONE);
    else glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

void adgl_clear(ADGl *gl, float r, float g, float b)
{
    (void)gl;
    glClearColor(r, g, b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

void adgl_quad(ADGl *gl, const ADTex *t, float x, float y, float w, float h,
               float r, float g, float b, float a, int flip_v)
{
    if (!t || !t->id || w <= 0 || h <= 0) return;
    glBindTexture(GL_TEXTURE_2D, t->id);
    glUniform4f(gl->u_rect, x, y, w, h);
    if (flip_v) glUniform4f(gl->u_uv, 0, 1, 1, 0);
    else        glUniform4f(gl->u_uv, 0, 0, 1, 1);
    glUniform4f(gl->u_color, r, g, b, a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void adgl_fill(ADGl *gl, float x, float y, float w, float h,
               float r, float g, float b, float a)
{
    adgl_quad(gl, &gl->white, x, y, w, h, r * a, g * a, b * a, a, 0);
}

void adgl_text(ADGl *gl, const ADTex *t, float x, float baseline_y, float scale,
               ADRGB c, float a)
{
    float r = c.r / 255.0f, g = c.g / 255.0f, b = c.b / 255.0f;
    if (!t || !t->id || a <= 0.0f) return;
    adgl_quad(gl, t, x - t->ox * scale, baseline_y - t->baseline * scale,
              t->w * scale, t->h * scale, r * a, g * a, b * a, a, 0);
}

void adgl_swap(ADGl *gl)
{
    eglSwapBuffers(gl->ed, gl->es);
    gl->frames++;
}

int adgl_shot(ADGl *gl, const char *path)
{
    int w = gl->w, h = gl->h, y;
    unsigned char *px = malloc((size_t)w * h * 4);
    FILE *f;
    if (!px) return -1;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    f = fopen(path, "wb");
    if (!f) { free(px); return -1; }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (y = h - 1; y >= 0; y--) {
        int x;
        for (x = 0; x < w; x++) fwrite(px + ((size_t)y * w + x) * 4, 1, 3, f);
    }
    fclose(f);
    free(px);
    return 0;
}

/* ------------------------------------------------------------------ text */

int adgl_text_tex(ADGl *gl, ADTex *t, const char *s, const char *family, int px)
{
    char pat[160];
    XftFont *f;
    XGlyphInfo gi;
    int pad = 2, w, h, depth, x, y;
    Pixmap pm;
    XftDraw *d;
    XftColor col;
    XRenderColor rc;
    XImage *img;
    unsigned char *buf;
    Visual *vis = DefaultVisual(gl->dpy, gl->screen);
    Colormap cmap = DefaultColormap(gl->dpy, gl->screen);
    GC gc;
    int len = (int)strlen(s);

    memset(t, 0, sizeof *t);
    if (!len) return -1;
    snprintf(pat, sizeof pat, "%s:pixelsize=%d:antialias=true:rgba=none:hinting=true:hintstyle=hintslight",
             family, px);
    f = XftFontOpenName(gl->dpy, gl->screen, pat);
    if (!f) {
        snprintf(pat, sizeof pat, "Droid Sans:pixelsize=%d:antialias=true:rgba=none", px);
        f = XftFontOpenName(gl->dpy, gl->screen, pat);
    }
    if (!f) { fprintf(stderr, "[ad] gl: no font for \"%s\"\n", pat); return -1; }
    XftTextExtents8(gl->dpy, f, (const FcChar8 *)s, len, &gi);
    w = gi.width + 2 * pad;
    if (gi.xOff + 2 * pad > w) w = gi.xOff + 2 * pad;
    if (gi.x > 0) w += gi.x;
    h = f->ascent + f->descent + 2 * pad;
    if (w < 1) w = 1;

    depth = DefaultDepth(gl->dpy, gl->screen);
    pm = XCreatePixmap(gl->dpy, gl->win, (unsigned)w, (unsigned)h, (unsigned)depth);
    gc = XCreateGC(gl->dpy, pm, 0, NULL);
    XSetForeground(gl->dpy, gc, BlackPixel(gl->dpy, gl->screen));
    XFillRectangle(gl->dpy, pm, gc, 0, 0, (unsigned)w, (unsigned)h);
    d = XftDrawCreate(gl->dpy, pm, vis, cmap);
    rc.red = rc.green = rc.blue = rc.alpha = 0xffff;
    XftColorAllocValue(gl->dpy, vis, cmap, &rc, &col);
    {
        int ox = pad + (gi.x > 0 ? gi.x : 0);
        XftDrawString8(d, &col, f, ox, pad + f->ascent, (const FcChar8 *)s, len);
        t->ox = ox;
    }
    XSync(gl->dpy, False);
    img = XGetImage(gl->dpy, pm, 0, 0, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
    buf = img ? malloc((size_t)w * h * 4) : NULL;
    if (buf) {
        /* XImages of pixmaps may carry no channel masks: use the visual's */
        unsigned long gm = img->green_mask ? img->green_mask : vis->green_mask;
        int sh = 0;
        if (!gm) gm = 0xff00;
        while (!(gm & 1UL)) { gm >>= 1; sh++; }
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                unsigned long p = XGetPixel(img, x, y);
                unsigned v = (unsigned)(((p >> sh) & gm) * 255 / gm);
                buf[((size_t)y * w + x) * 4 + 0] = (unsigned char)v;
                buf[((size_t)y * w + x) * 4 + 1] = (unsigned char)v;
                buf[((size_t)y * w + x) * 4 + 2] = (unsigned char)v;
                buf[((size_t)y * w + x) * 4 + 3] = (unsigned char)v;
            }
        {
            int ox = t->ox;
            adgl_tex_rgba(t, buf, w, h, 1);
            t->ox = ox;
        }
        t->baseline = pad + f->ascent;
        t->adv = gi.xOff;
        free(buf);
    }
    if (getenv("AD_DEBUG_TEXT"))
        fprintf(stderr, "[ad] text '%s' %s/%d -> %dx%d tex=%u img=%p asc=%d\n", s, family, px,
                w, h, t->id, (void *)img, f->ascent);
    if (img) XDestroyImage(img);
    XftColorFree(gl->dpy, vis, cmap, &col);
    XftDrawDestroy(d);
    XFreeGC(gl->dpy, gc);
    XFreePixmap(gl->dpy, pm);
    XftFontClose(gl->dpy, f);
    return t->id ? 0 : -1;
}
