/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Test-only stand-in for <X11/Xlib.h>. See ../README.md. */
#ifndef TEST_XLIB_H
#define TEST_XLIB_H
typedef unsigned long XID;
typedef unsigned long Atom;
typedef XID Window;
typedef XID KeySym;
typedef unsigned char KeyCode;
typedef int Bool;
typedef int Status;
typedef struct test_display Display;
typedef struct test_visual Visual;
typedef union { int type; long pad[24]; } XEvent;
typedef struct {
    int type; Display *display; XID resourceid; unsigned long serial;
    unsigned char error_code, request_code, minor_code;
} XErrorEvent;
typedef int (*XErrorHandler)(Display *, XErrorEvent *);
typedef struct { int x, y, width, height, map_state; } XWindowAttributes;
typedef struct {
    unsigned long background_pixel;
    int backing_store;
    long event_mask;
    Bool override_redirect;
} XSetWindowAttributes;
#define True 1
#define False 0
#define CopyFromParent 0L
#define InputOutput 1
#define Always 2
#define IsViewable 2
#define None 0L
#define NoSymbol 0L
#define KeyPress 2
#define ButtonPress 4
#define ButtonRelease 5
#define KeyPressMask (1L << 0)
#define ButtonPressMask (1L << 2)
#define ButtonReleaseMask (1L << 3)
#define ExposureMask (1L << 15)
#define StructureNotifyMask (1L << 17)
#define CWBackPixel (1L << 1)
#define CWBackingStore (1L << 6)
#define CWOverrideRedirect (1L << 9)
#define CWEventMask (1L << 11)
#define DefaultScreen(d) ((void)(d), 0)
#define RootWindow(d, s) ((void)(s), XDefaultRootWindow(d))
#define DefaultRootWindow(d) XDefaultRootWindow(d)
#define BlackPixel(d, s) ((void)(d), (void)(s), 0UL)
Status XInitThreads(void);
Display *XOpenDisplay(const char *name);
int XCloseDisplay(Display *d);
Window XDefaultRootWindow(Display *d);
Window XCreateWindow(Display *d, Window parent, int x, int y, unsigned int w, unsigned int h,
                     unsigned int border, int depth, unsigned int klass, Visual *visual,
                     unsigned long mask, XSetWindowAttributes *attrs);
Window XCreateSimpleWindow(Display *d, Window parent, int x, int y, unsigned int w, unsigned int h,
                           unsigned int border, unsigned long border_px, unsigned long bg);
int XDestroyWindow(Display *d, Window w);
int XStoreName(Display *d, Window w, const char *name);
Status XFetchName(Display *d, Window w, char **name);
int XMapWindow(Display *d, Window w);
int XMapRaised(Display *d, Window w);
int XUnmapWindow(Display *d, Window w);
int XMoveWindow(Display *d, Window w, int x, int y);
Status XGetWindowAttributes(Display *d, Window w, XWindowAttributes *a);
Status XQueryTree(Display *d, Window w, Window *root, Window *parent, Window **kids, unsigned int *n);
Bool XTranslateCoordinates(Display *d, Window from, Window to, int x, int y, int *dx, int *dy, Window *child);
int XPending(Display *d);
int XNextEvent(Display *d, XEvent *ev);
XErrorHandler XSetErrorHandler(XErrorHandler h);
int XFlush(Display *d);
int XSync(Display *d, Bool discard);
int XFree(void *p);
int XDisplayKeycodes(Display *d, int *min, int *max);
KeySym *XGetKeyboardMapping(Display *d, KeyCode first, int count, int *per);
char *XKeysymToString(KeySym k);
int XQueryKeymap(Display *d, char keys[32]);
#endif
