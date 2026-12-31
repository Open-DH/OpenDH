/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* EGL and OpenGL ES that draw nothing. fake_frame() runs at every buffer swap;
 * fake_egl_fails and fake_shader_fails make the start fail. */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include "odh_guard.h"
int fake_guard_starts;
void odh_guard_init(odh_guard *g, Display *dpy, Window own) { fake_guard_starts++; }

int fake_egl_fails, fake_shader_fails, fake_draws;
void fake_frame(void);
static int handle;
static GLuint next_name = 1;
#define V(name, args) void name args { }

EGLDisplay eglGetDisplay(EGLNativeDisplayType d) { return &handle; }
EGLBoolean eglInitialize(EGLDisplay d, EGLint *a, EGLint *b) { return !fake_egl_fails; }
EGLBoolean eglTerminate(EGLDisplay d) { return 1; }
EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *w, EGLConfig *c, EGLint s, EGLint *n) { *c = &handle; *n = 1; return 1; }
EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, EGLNativeWindowType w, const EGLint *a) { return &handle; }
EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext s, const EGLint *a) { return &handle; }
EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface a, EGLSurface b, EGLContext c) { return 1; }
EGLBoolean eglSwapInterval(EGLDisplay d, EGLint n) { return 1; }
EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface s) { fake_frame(); return 1; }
EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface s) { return 1; }
EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext c) { return 1; }

static void names(GLsizei n, GLuint *o) { while (n-- > 0) *o++ = next_name++; }
void glGenBuffers(GLsizei n, GLuint *b) { names(n, b); }
void glGenFramebuffers(GLsizei n, GLuint *b) { names(n, b); }
void glGenTextures(GLsizei n, GLuint *b) { names(n, b); }
GLuint glCreateProgram(void) { return next_name++; }
GLuint glCreateShader(GLenum t) { return next_name++; }
void glGetShaderiv(GLuint s, GLenum k, GLint *v) { *v = !fake_shader_fails; }
void glGetProgramiv(GLuint s, GLenum k, GLint *v) { *v = 1; }
void glGetShaderInfoLog(GLuint p, GLsizei n, GLsizei *l, GLchar *s) { *l = 0; }
void glGetProgramInfoLog(GLuint p, GLsizei n, GLsizei *l, GLchar *s) { *l = 0; }
GLint glGetUniformLocation(GLuint p, const GLchar *n) { return 1; }
GLenum glCheckFramebufferStatus(GLenum t) { return GL_FRAMEBUFFER_COMPLETE; }
void glDrawArrays(GLenum m, GLint f, GLsizei n) { fake_draws++; }
V(glActiveTexture, (GLenum t))
V(glAttachShader, (GLuint p, GLuint s))
V(glBindAttribLocation, (GLuint p, GLuint i, const GLchar *n))
V(glBindBuffer, (GLenum t, GLuint b))
V(glBindFramebuffer, (GLenum t, GLuint f))
V(glBindTexture, (GLenum t, GLuint x))
V(glBlendFunc, (GLenum s, GLenum d))
V(glBufferData, (GLenum t, GLsizeiptr n, const void *p, GLenum u))
V(glBufferSubData, (GLenum t, GLintptr o, GLsizeiptr n, const void *p))
V(glClear, (GLbitfield m))
V(glClearColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a))
V(glCompileShader, (GLuint s))
V(glDeleteShader, (GLuint s))
V(glDisable, (GLenum c))
V(glDisableVertexAttribArray, (GLuint i))
V(glEnable, (GLenum c))
V(glEnableVertexAttribArray, (GLuint i))
V(glFramebufferTexture2D, (GLenum t, GLenum a, GLenum tt, GLuint x, GLint l))
V(glLineWidth, (GLfloat w))
V(glLinkProgram, (GLuint p))
V(glPixelStorei, (GLenum k, GLint v))
V(glReadPixels, (GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p))
V(glScissor, (GLint x, GLint y, GLsizei w, GLsizei h))
V(glShaderSource, (GLuint s, GLsizei n, const GLchar *const *src, const GLint *len))
V(glTexImage2D, (GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum k, const void *p))
V(glTexParameteri, (GLenum t, GLenum k, GLint v))
V(glUniform1f, (GLint l, GLfloat a))
V(glUniform1i, (GLint l, GLint a))
V(glUniform2f, (GLint l, GLfloat a, GLfloat b))
V(glUniform3f, (GLint l, GLfloat a, GLfloat b, GLfloat c))
V(glUniform4f, (GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d))
V(glUseProgram, (GLuint p))
V(glVertexAttrib1f, (GLuint i, GLfloat a))
V(glVertexAttribPointer, (GLuint i, GLint n, GLenum t, GLboolean norm, GLsizei stride, const void *p))
V(glViewport, (GLint x, GLint y, GLsizei w, GLsizei h))
