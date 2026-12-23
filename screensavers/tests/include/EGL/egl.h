/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Test-only stand-in for <EGL/egl.h>. See carplay/tests/include/README.md. */
#ifndef TEST_EGL_H
#define TEST_EGL_H
#include <X11/Xlib.h>
typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef Display *EGLNativeDisplayType;
typedef Window EGLNativeWindowType;
#define EGL_DEFAULT_DISPLAY ((EGLNativeDisplayType)0)
#define EGL_NO_DISPLAY ((EGLDisplay)0)
#define EGL_NO_SURFACE ((EGLSurface)0)
#define EGL_NO_CONTEXT ((EGLContext)0)
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_WINDOW_BIT 0x0004
#define EGL_BLUE_SIZE 0x3022
#define EGL_GREEN_SIZE 0x3023
#define EGL_RED_SIZE 0x3024
#define EGL_SURFACE_TYPE 0x3033
#define EGL_NONE 0x3038
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
EGLDisplay eglGetDisplay(EGLNativeDisplayType d);
EGLBoolean eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor);
EGLBoolean eglTerminate(EGLDisplay d);
EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *want, EGLConfig *c, EGLint size, EGLint *n);
EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, EGLNativeWindowType w, const EGLint *a);
EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *a);
EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext c);
EGLBoolean eglSwapInterval(EGLDisplay d, EGLint n);
EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface s);
EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface s);
EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext c);
#endif
