/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* See fake_x.h. */
#define _POSIX_C_SOURCE 200809L
#include "fake_x.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXW 32
#define ROOT 1UL
typedef struct { Window id; int x, y, w, h, mapped; char name[64]; } win;
static win stack[MAXW];           /* bottom to top, as XQueryTree returns them */
static int count;
static Window next_id = 100;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int server;

/* A request about a window that is gone answers BadWindow. Like Xlib, the default handler
 * ends the program. */
static int default_error(Display *d, XErrorEvent *e)
{ (void)d; printf("X Error of failed request: %d (request %d)\n", e->error_code, e->request_code); fflush(stdout); exit(1); }
static XErrorHandler handler = default_error;
XErrorHandler XSetErrorHandler(XErrorHandler h) { XErrorHandler old = handler; handler = h ? h : default_error; return old; }
static void bad_window(Display *d, Window w, int request)
{ XErrorEvent e; memset(&e, 0, sizeof(e)); e.display = d; e.resourceid = w; e.error_code = 3; e.request_code = (unsigned char)request; handler(d, &e); }
static Window closing;
static int answers_left;

static int find(Window w) { int i; for (i = 0; i < count; i++) if (stack[i].id == w) return i; return -1; }
static void raise_top(int i);
/* find() for a read-only request: counts down to the close asked for by fake_x_close_after(). */
static int ask(Window w)
{
    int i = find(w);
    if (i >= 0 && w == closing && answers_left-- <= 0) { raise_top(i); count--; closing = 0; i = -1; }
    return i;
}
void fake_x_close_after(Window w, int requests)
{ pthread_mutex_lock(&mu); closing = w; answers_left = requests; pthread_mutex_unlock(&mu); }
static void raise_top(int i) { win t = stack[i]; memmove(&stack[i], &stack[i + 1], (count - i - 1) * sizeof(win)); stack[count - 1] = t; }

Display *XOpenDisplay(const char *n) { (void)n; return (Display *)&server; }
int XCloseDisplay(Display *d) { (void)d; return 0; }
Window XDefaultRootWindow(Display *d) { (void)d; return ROOT; }
Window XCreateWindow(Display *d, Window p, int x, int y, unsigned w, unsigned h, unsigned b, int z,
                     unsigned k, Visual *v, unsigned long m, XSetWindowAttributes *a)
{
    Window id = 0;
    (void)d; (void)p; (void)b; (void)z; (void)k; (void)v; (void)m; (void)a;
    pthread_mutex_lock(&mu);
    if (count < MAXW) {
        win *n = &stack[count++];
        memset(n, 0, sizeof(*n));
        n->id = id = next_id++; n->x = x; n->y = y; n->w = (int)w; n->h = (int)h;
    }
    pthread_mutex_unlock(&mu);
    return id;
}
Window XCreateSimpleWindow(Display *d, Window p, int x, int y, unsigned w, unsigned h, unsigned b,
                           unsigned long c, unsigned long g)
{ (void)c; (void)g; return XCreateWindow(d, p, x, y, w, h, b, 0, 0, NULL, 0, NULL); }
int XStoreName(Display *d, Window w, const char *n)
{ int i; (void)d; pthread_mutex_lock(&mu); i = find(w); if (i >= 0) { strncpy(stack[i].name, n, 63); } pthread_mutex_unlock(&mu); return 1; }
Status XFetchName(Display *d, Window w, char **n)
{ int i; (void)d; *n = NULL; pthread_mutex_lock(&mu); i = ask(w); if (i >= 0 && stack[i].name[0]) *n = strdup(stack[i].name); pthread_mutex_unlock(&mu); if (i < 0) bad_window(d, w, 20); return *n != NULL; }
static int set(Window w, int mapped, int up)
{ int i; pthread_mutex_lock(&mu); i = find(w); if (i >= 0) { stack[i].mapped = mapped; if (up) raise_top(i); } pthread_mutex_unlock(&mu); return 1; }
int XMapWindow(Display *d, Window w) { (void)d; return set(w, 1, 0); }
int XMapRaised(Display *d, Window w) { (void)d; return set(w, 1, 1); }
int XUnmapWindow(Display *d, Window w) { (void)d; return set(w, 0, 0); }
int XMoveWindow(Display *d, Window w, int x, int y)
{ int i; (void)d; pthread_mutex_lock(&mu); i = find(w); if (i >= 0) { stack[i].x = x; stack[i].y = y; } pthread_mutex_unlock(&mu); return 1; }
int XDestroyWindow(Display *d, Window w)
{ int i; (void)d; pthread_mutex_lock(&mu); i = find(w); if (i >= 0) { raise_top(i); count--; } pthread_mutex_unlock(&mu); return 1; }
Status XGetWindowAttributes(Display *d, Window w, XWindowAttributes *a)
{
    int i; (void)d;
    pthread_mutex_lock(&mu); i = ask(w);
    if (i >= 0) { a->x = stack[i].x; a->y = stack[i].y; a->width = stack[i].w; a->height = stack[i].h;
                  a->map_state = stack[i].mapped ? IsViewable : 0; }
    pthread_mutex_unlock(&mu);
    if (i < 0) bad_window(d, w, 3);
    return i >= 0;
}
Status XQueryTree(Display *d, Window w, Window *r, Window *p, Window **k, unsigned *n)
{
    int i; (void)d; (void)w;
    pthread_mutex_lock(&mu);
    *r = ROOT; *p = 0; *n = (unsigned)count; *k = malloc(sizeof(Window) * (count + 1));
    for (i = 0; i < count; i++) (*k)[i] = stack[i].id;
    pthread_mutex_unlock(&mu);
    return 1;
}
Bool XTranslateCoordinates(Display *d, Window f, Window t, int x, int y, int *dx, int *dy, Window *c)
{ XWindowAttributes a; (void)t; *c = 0; if (!XGetWindowAttributes(d, f, &a)) return 0; *dx = a.x + x; *dy = a.y + y; return 1; }
int XFree(void *p) { free(p); return 1; }

Window fake_x_window(const char *name, int w, int h, int mapped)
{
    Display *d = XOpenDisplay(NULL);
    Window x = XCreateSimpleWindow(d, ROOT, 0, 0, (unsigned)w, (unsigned)h, 0, 0, 0);
    XStoreName(d, x, name);
    if (mapped) XMapRaised(d, x);
    return x;
}
