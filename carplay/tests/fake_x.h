/* A small in-memory X server for foreground tests: root children in stacking order, map
 * state, geometry and names. Nothing is drawn. */
#ifndef FAKE_X_H
#define FAKE_X_H
#include <X11/Xlib.h>
/* Create a window as a factory application would. */
Window fake_x_window(const char *name, int w, int h, int mapped);
#endif
