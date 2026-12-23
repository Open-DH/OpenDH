/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Test-only stand-in for <GLES2/gl2.h>. See carplay/tests/include/README.md. */
#ifndef TEST_GL2_H
#define TEST_GL2_H
#include <stddef.h>
typedef unsigned int GLenum, GLuint, GLbitfield;
typedef unsigned char GLboolean, GLubyte;
typedef unsigned short GLushort;
typedef int GLint, GLsizei;
typedef float GLfloat;
typedef char GLchar;
typedef ptrdiff_t GLintptr, GLsizeiptr;
#define GL_FALSE 0
#define GL_LINES 0x0001
#define GL_LINE_STRIP 0x0003
#define GL_TRIANGLE_STRIP 0x0005
#define GL_POINTS 0x0000
#define GL_ONE 1
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_DEPTH_TEST 0x0B71
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_TEXTURE_2D 0x0DE1
#define GL_UNSIGNED_BYTE 0x1401
#define GL_FLOAT 0x1406
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_LINEAR 0x2601
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_REPEAT 0x2901
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_UNSIGNED_SHORT_5_6_5 0x8363
#define GL_TEXTURE0 0x84C0
#define GL_ARRAY_BUFFER 0x8892
#define GL_STREAM_DRAW 0x88E0
#define GL_STATIC_DRAW 0x88E4
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER 0x8D40
void glActiveTexture(GLenum t);
void glAttachShader(GLuint p, GLuint s);
void glBindAttribLocation(GLuint p, GLuint i, const GLchar *n);
void glBindBuffer(GLenum t, GLuint b);
void glBindFramebuffer(GLenum t, GLuint f);
void glBindTexture(GLenum t, GLuint x);
void glBlendFunc(GLenum s, GLenum d);
void glBufferData(GLenum t, GLsizeiptr n, const void *p, GLenum u);
void glBufferSubData(GLenum t, GLintptr o, GLsizeiptr n, const void *p);
GLenum glCheckFramebufferStatus(GLenum t);
void glClear(GLbitfield m);
void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glCompileShader(GLuint s);
GLuint glCreateProgram(void);
GLuint glCreateShader(GLenum t);
void glDeleteShader(GLuint s);
void glDisable(GLenum c);
void glDisableVertexAttribArray(GLuint i);
void glDrawArrays(GLenum m, GLint first, GLsizei n);
void glEnable(GLenum c);
void glEnableVertexAttribArray(GLuint i);
void glFramebufferTexture2D(GLenum t, GLenum a, GLenum tt, GLuint x, GLint l);
void glGenBuffers(GLsizei n, GLuint *b);
void glGenFramebuffers(GLsizei n, GLuint *f);
void glGenTextures(GLsizei n, GLuint *t);
void glGetProgramInfoLog(GLuint p, GLsizei n, GLsizei *l, GLchar *s);
void glGetProgramiv(GLuint p, GLenum k, GLint *v);
void glGetShaderInfoLog(GLuint p, GLsizei n, GLsizei *l, GLchar *s);
void glGetShaderiv(GLuint s, GLenum k, GLint *v);
GLint glGetUniformLocation(GLuint p, const GLchar *n);
void glLineWidth(GLfloat w);
void glLinkProgram(GLuint p);
void glPixelStorei(GLenum k, GLint v);
void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p);
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h);
void glShaderSource(GLuint s, GLsizei n, const GLchar *const *src, const GLint *len);
void glTexImage2D(GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum k, const void *p);
void glTexParameteri(GLenum t, GLenum k, GLint v);
void glUniform1f(GLint l, GLfloat a);
void glUniform1i(GLint l, GLint a);
void glUniform2f(GLint l, GLfloat a, GLfloat b);
void glUniform3f(GLint l, GLfloat a, GLfloat b, GLfloat c);
void glUniform4f(GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d);
void glUseProgram(GLuint p);
void glVertexAttrib1f(GLuint i, GLfloat a);
void glVertexAttribPointer(GLuint i, GLint n, GLenum t, GLboolean norm, GLsizei stride, const void *p);
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
#endif
