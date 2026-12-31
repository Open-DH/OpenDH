/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Weak bodies for every ALSA, Xlib, XInput and libusb function carplay/ calls. No device
 * exists: opens fail, lists are empty. A test overrides the ones it needs by defining them.
 * With this file the whole frontend links and starts on a development computer. */
#include <alsa/asoundlib.h>
#include <X11/Xlib.h>
#include <libusb-1.0/libusb.h>

#include "cluster_nav.h"

#define W __attribute__((weak))
#define NODEV(name, args) W int name args { return -ENODEV; }
#pragma GCC diagnostic ignored "-Wunused-parameter"

W const char *snd_strerror(int e) { return "no sound device (stub)"; }
NODEV(snd_pcm_open, (snd_pcm_t **p, const char *n, snd_pcm_stream_t s, int m))
NODEV(snd_pcm_close, (snd_pcm_t *p))
NODEV(snd_pcm_prepare, (snd_pcm_t *p))
NODEV(snd_pcm_drop, (snd_pcm_t *p))
NODEV(snd_pcm_drain, (snd_pcm_t *p))
NODEV(snd_pcm_delay, (snd_pcm_t *p, snd_pcm_sframes_t *f))
W snd_pcm_sframes_t snd_pcm_avail_update(snd_pcm_t *p) { return -ENODEV; }
NODEV(snd_pcm_recover, (snd_pcm_t *p, int e, int s))
W snd_pcm_sframes_t snd_pcm_readi(snd_pcm_t *p, void *b, snd_pcm_uframes_t n) { return -ENODEV; }
W snd_pcm_sframes_t snd_pcm_writei(snd_pcm_t *p, const void *b, snd_pcm_uframes_t n) { return -ENODEV; }
NODEV(snd_pcm_set_params, (snd_pcm_t *p, snd_pcm_format_t f, snd_pcm_access_t a, unsigned c, unsigned r, int s, unsigned l))
W size_t snd_pcm_hw_params_sizeof(void) { return 64; }
NODEV(snd_pcm_hw_params_malloc, (snd_pcm_hw_params_t **p))
W void snd_pcm_hw_params_free(snd_pcm_hw_params_t *p) { }
NODEV(snd_pcm_hw_params_any, (snd_pcm_t *d, snd_pcm_hw_params_t *p))
NODEV(snd_pcm_hw_params_current, (snd_pcm_t *d, snd_pcm_hw_params_t *p))
NODEV(snd_pcm_hw_params, (snd_pcm_t *d, snd_pcm_hw_params_t *p))
NODEV(snd_pcm_hw_params_set_access, (snd_pcm_t *d, snd_pcm_hw_params_t *p, snd_pcm_access_t v))
NODEV(snd_pcm_hw_params_set_format, (snd_pcm_t *d, snd_pcm_hw_params_t *p, snd_pcm_format_t v))
NODEV(snd_pcm_hw_params_set_channels, (snd_pcm_t *d, snd_pcm_hw_params_t *p, unsigned v))
NODEV(snd_pcm_hw_params_set_rate_near, (snd_pcm_t *d, snd_pcm_hw_params_t *p, unsigned *v, int *i))
NODEV(snd_pcm_hw_params_set_period_size_near, (snd_pcm_t *d, snd_pcm_hw_params_t *p, snd_pcm_uframes_t *v, int *i))
NODEV(snd_pcm_hw_params_get_access, (const snd_pcm_hw_params_t *p, snd_pcm_access_t *v))
NODEV(snd_pcm_hw_params_get_format, (const snd_pcm_hw_params_t *p, snd_pcm_format_t *v))
NODEV(snd_pcm_hw_params_get_channels, (const snd_pcm_hw_params_t *p, unsigned *v))
NODEV(snd_pcm_hw_params_get_channels_min, (const snd_pcm_hw_params_t *p, unsigned *v))
NODEV(snd_pcm_hw_params_get_channels_max, (const snd_pcm_hw_params_t *p, unsigned *v))
NODEV(snd_pcm_hw_params_get_rate, (const snd_pcm_hw_params_t *p, unsigned *v, int *i))
NODEV(snd_pcm_hw_params_get_rate_min, (const snd_pcm_hw_params_t *p, unsigned *v, int *i))
NODEV(snd_pcm_hw_params_get_rate_max, (const snd_pcm_hw_params_t *p, unsigned *v, int *i))
NODEV(snd_pcm_hw_params_get_period_size, (const snd_pcm_hw_params_t *p, snd_pcm_uframes_t *v, int *i))
NODEV(snd_pcm_hw_params_get_buffer_size, (const snd_pcm_hw_params_t *p, snd_pcm_uframes_t *v))

#define X0(ret, name, args) W ret name args { return 0; }
W Status XInitThreads(void) { return 1; }
X0(Display *, XOpenDisplay, (const char *n))
X0(XErrorHandler, XSetErrorHandler, (XErrorHandler h))
X0(int, XCloseDisplay, (Display *d))
X0(Window, XDefaultRootWindow, (Display *d))
X0(Window, XCreateWindow, (Display *d, Window p, int x, int y, unsigned w, unsigned h, unsigned b, int z, unsigned k, Visual *v, unsigned long m, XSetWindowAttributes *a))
X0(Window, XCreateSimpleWindow, (Display *d, Window p, int x, int y, unsigned w, unsigned h, unsigned b, unsigned long c, unsigned long g))
X0(int, XDestroyWindow, (Display *d, Window w))
X0(int, XStoreName, (Display *d, Window w, const char *n))
X0(Status, XFetchName, (Display *d, Window w, char **n))
X0(int, XMapWindow, (Display *d, Window w))
X0(int, XMapRaised, (Display *d, Window w))
X0(int, XUnmapWindow, (Display *d, Window w))
X0(int, XMoveWindow, (Display *d, Window w, int x, int y))
X0(Status, XGetWindowAttributes, (Display *d, Window w, XWindowAttributes *a))
X0(Status, XQueryTree, (Display *d, Window w, Window *r, Window *p, Window **k, unsigned *n))
X0(Bool, XTranslateCoordinates, (Display *d, Window f, Window t, int x, int y, int *a, int *b, Window *c))
X0(int, XPending, (Display *d))
X0(int, XNextEvent, (Display *d, XEvent *e))
X0(int, XFlush, (Display *d))
X0(int, XSync, (Display *d, Bool b))
X0(int, XFree, (void *p))
X0(int, XDisplayKeycodes, (Display *d, int *a, int *b))
X0(KeySym *, XGetKeyboardMapping, (Display *d, KeyCode f, int c, int *p))
X0(char *, XKeysymToString, (KeySym k))
X0(int, XQueryKeymap, (Display *d, char k[32]))
X0(void *, XListInputDevices, (Display *d, int *n))
X0(int, XFreeDeviceList, (void *l))

W int libusb_init(libusb_context **c) { return LIBUSB_ERROR_NO_DEVICE; }
W void libusb_exit(libusb_context *c) { }
W ssize_t libusb_get_device_list(libusb_context *c, libusb_device ***l) { return 0; }
W void libusb_free_device_list(libusb_device **l, int u) { }
X0(libusb_device *, libusb_ref_device, (libusb_device *d))
W void libusb_unref_device(libusb_device *d) { }
NODEV(libusb_get_device_descriptor, (libusb_device *d, struct libusb_device_descriptor *s))
NODEV(libusb_get_active_config_descriptor, (libusb_device *d, struct libusb_config_descriptor **c))
W void libusb_free_config_descriptor(struct libusb_config_descriptor *c) { }
NODEV(libusb_open, (libusb_device *d, libusb_device_handle **h))
W void libusb_close(libusb_device_handle *h) { }
X0(libusb_device *, libusb_get_device, (libusb_device_handle *h))
NODEV(libusb_claim_interface, (libusb_device_handle *h, int i))
NODEV(libusb_release_interface, (libusb_device_handle *h, int i))
NODEV(libusb_bulk_transfer, (libusb_device_handle *h, unsigned char e, unsigned char *b, int n, int *t, unsigned o))

/* The instrument-cluster component, for tests that link main.c without cluster_nav.c: off. */
W int cluster_nav_optin_present(void) { return 0; }
W int cluster_nav_start(void) { return -1; }
W int cluster_nav_units_file_metric(void) { return 0; }
W void cluster_nav_set_metric(int metric) { }
W void cluster_nav_push(const uint8_t *payload, uint32_t len) { }
W void cluster_nav_session_end(void) { }
W void cluster_nav_stop(void) { }
