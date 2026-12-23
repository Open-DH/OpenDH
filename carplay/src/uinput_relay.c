/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * uinput_relay.c — Linux/uinput relay backend and the X confirmation interlock.
 *
 * Everything here is offline-testable through relay_backend; the real backend
 * is deliberately thin (ioctl + write + readdir), because the car is the
 * only place its kernel behaviour can be finally proven.
 *
 * No Linux input headers are used: a build sysroot may differ from
 * the head unit's own build, so the few ABI constants we
 * need are defined locally (same approach as keys.c, which predates this file).
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "uinput_relay.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* The host offline tests build this file with -DRELAY_NO_X11: they replace the
 * whole backend anyway, and this keeps the test toolchain free of X11 headers. */
#ifndef RELAY_NO_X11
#include <X11/Xlib.h>
#else
typedef unsigned long XID;
typedef unsigned long Atom;
#endif

/* ------------------------------------------------------------------ ABI bits */

#define RELAY_EV_SYN 0x00
#define RELAY_EV_KEY 0x01
#define RELAY_EV_REL 0x02
#define RELAY_EV_ABS 0x03
#define RELAY_EV_MSC 0x04
#define RELAY_EV_SW  0x05
#define RELAY_EV_LED 0x11
#define RELAY_EV_SND 0x12
#define RELAY_BUS_USB 0x03

#define RELAY_EVIOCGRAB      _IOW('E', 0x90, int)
#define RELAY_EVIOCGBIT(ev, len) _IOC(_IOC_READ, 'E', 0x20 + (ev), len)

#define RELAY_UI_SET_EVBIT   _IOW('U', 100, int)
#define RELAY_UI_SET_KEYBIT  _IOW('U', 101, int)
#define RELAY_UI_SET_RELBIT  _IOW('U', 102, int)
#define RELAY_UI_SET_ABSBIT  _IOW('U', 103, int)
#define RELAY_UI_SET_MSCBIT  _IOW('U', 104, int)
#define RELAY_UI_SET_LEDBIT  _IOW('U', 105, int)
#define RELAY_UI_SET_SNDBIT  _IOW('U', 106, int)
#define RELAY_UI_SET_SWBIT   _IOW('U', 109, int)
#define RELAY_UI_DEV_CREATE  _IO('U', 1)
#define RELAY_UI_DEV_DESTROY _IO('U', 2)

#define RELAY_UINPUT_MAX_NAME 80
#define RELAY_ABS_CNT 64

struct relay_input_id {
    unsigned short bustype;
    unsigned short vendor;
    unsigned short product;
    unsigned short version;
};

struct relay_uinput_user_dev {
    char name[RELAY_UINPUT_MAX_NAME];
    struct relay_input_id id;
    int ff_effects_max;
    int absmax[RELAY_ABS_CNT];
    int absmin[RELAY_ABS_CNT];
    int absfuzz[RELAY_ABS_CNT];
    int absflat[RELAY_ABS_CNT];
};

struct relay_input_event {
    unsigned int sec;
    unsigned int usec;
    unsigned short type;
    unsigned short code;
    int value;
};

/* --------------------------------------------------------------- XInput 1 API
 * The staged headers only carry the XI protocol headers (no XInput.h), and the
 * target rootfs ships libXi.so.6. The XInput 1 device-list layout has been
 * stable since X11R6; it is used read-only here and only as an interlock. */
#ifndef RELAY_NO_X11
typedef struct {
    XID id;
    Atom type;
    char *name;
    int use;
    int num_classes;
    void *inputclassinfo;
} relay_x_device_info;

extern relay_x_device_info *XListInputDevices(Display *dpy, int *ndevices);
extern int XFreeDeviceList(relay_x_device_info *list);
#endif /* !RELAY_NO_X11 */

/* ----------------------------------------------------------------- defaults */

const char *relay_confirm_name(int how)
{
    switch (how) {
    case RELAY_CONFIRM_XINPUT:  return "xinput-list";
    case RELAY_CONFIRM_SYMLINK: return "udev-symlink";
    case RELAY_CONFIRM_PROC:    return "proc-fd";
    default:                    return "none";
    }
}

/* --------------------------------------------------------- default backend */

static long linux_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void linux_sleep_ms(long ms)
{
    struct timespec ts;
    if (ms <= 0) return;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static int is_event_name(const char *n)
{
    if (strncmp(n, "event", 5) != 0) return 0;
    if (n[5] == '\0') return 0;
    for (const char *p = n + 5; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

/* Snapshot the event nodes the kernel already exposes, so the node created by
 * our uinput device can be identified unambiguously (name+ID alone are shared
 * with the real MICOM device). */
static int list_event_nodes(char names[][16], int max)
{
    DIR *d = opendir("/sys/class/input");
    struct dirent *e;
    int n = 0;

    if (!d) return 0;
    while ((e = readdir(d)) != NULL && n < max) {
        if (!is_event_name(e->d_name)) continue;
        snprintf(names[n], 16, "%s", e->d_name);
        n++;
    }
    closedir(d);
    return n;
}

static int node_in_list(char names[][16], int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(names[i], name)) return 1;
    return 0;
}

static int max_bits_for(int type)
{
    switch (type) {
    case RELAY_EV_KEY: return 768;   /* covers 582 (voice) and MICOM codes     */
    case RELAY_EV_ABS: return 64;
    case RELAY_EV_REL: return 16;
    case RELAY_EV_MSC: return 8;
    case RELAY_EV_LED: return 16;
    case RELAY_EV_SND: return 8;
    case RELAY_EV_SW:  return 16;
    default:           return 0;
    }
}

static int setbit_ioctl_for(int type)
{
    switch (type) {
    case RELAY_EV_KEY: return RELAY_UI_SET_KEYBIT;
    case RELAY_EV_REL: return RELAY_UI_SET_RELBIT;
    case RELAY_EV_ABS: return RELAY_UI_SET_ABSBIT;
    case RELAY_EV_MSC: return RELAY_UI_SET_MSCBIT;
    case RELAY_EV_LED: return RELAY_UI_SET_LEDBIT;
    case RELAY_EV_SND: return RELAY_UI_SET_SNDBIT;
    case RELAY_EV_SW:  return RELAY_UI_SET_SWBIT;
    default:           return -1;
    }
}

/* Mirror the real device's capability bits so X, udev's input_id and any
 * consumer see the same class of device as the one being relayed. */
static void mirror_caps(int ufd, int src_fd)
{
    static const int types[] = {
        RELAY_EV_KEY, RELAY_EV_REL, RELAY_EV_ABS,
        RELAY_EV_MSC, RELAY_EV_LED, RELAY_EV_SND, RELAY_EV_SW
    };
    unsigned char bits[128];

    ioctl(ufd, RELAY_UI_SET_EVBIT, RELAY_EV_SYN);
    if (src_fd < 0) {
        /* No source device: advertise the key/rel codes the frontend acts on. */
        static const int fallback[] = { 37, 59, 62, 63, 64, 65, 76,
                                        113, 114, 115, 163, 164, 165, 166,
                                        168, 169, 172, 208, 226, 582 };
        ioctl(ufd, RELAY_UI_SET_EVBIT, RELAY_EV_KEY);
        ioctl(ufd, RELAY_UI_SET_EVBIT, RELAY_EV_REL);
        for (size_t i = 0; i < sizeof(fallback) / sizeof(fallback[0]); i++)
            ioctl(ufd, RELAY_UI_SET_KEYBIT, fallback[i]);
        return;
    }

    for (size_t t = 0; t < sizeof(types) / sizeof(types[0]); t++) {
        int type = types[t];
        int maxb = max_bits_for(type);
        int setbit = setbit_ioctl_for(type);
        int seen = 0;

        memset(bits, 0, sizeof(bits));
        if (ioctl(src_fd, RELAY_EVIOCGBIT(type, sizeof(bits)), bits) < 0)
            continue;
        for (int b = 0; b < maxb; b++) {
            if (bits[b / 8] & (1u << (b % 8))) {
                if (setbit >= 0) ioctl(ufd, setbit, b);
                seen = 1;
            }
        }
        if (seen) ioctl(ufd, RELAY_UI_SET_EVBIT, type);
    }
}

static int linux_open(const relay_config *cfg, int src_fd, char *node_out, size_t node_len)
{
    char before[64][16], after[64][16];
    int nbefore = list_event_nodes(before, 64);
    struct relay_uinput_user_dev uidev;
    int fd, tries;

    fd = open("/dev/uinput", O_RDWR | O_NONBLOCK);
    if (fd < 0) return -1;

    mirror_caps(fd, src_fd);

    memset(&uidev, 0, sizeof(uidev));
    snprintf(uidev.name, sizeof(uidev.name), "%s", cfg->name ? cfg->name : RELAY_NAME_DEFAULT);
    uidev.id.bustype = RELAY_BUS_USB;
    uidev.id.vendor  = cfg->vendor;
    uidev.id.product = cfg->product;
    uidev.id.version = 1;
    if (write(fd, &uidev, sizeof(uidev)) != (ssize_t)sizeof(uidev)) {
        close(fd);
        return -1;
    }
    if (ioctl(fd, RELAY_UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }

    /* The kernel registers the device synchronously; the new /sys node must be
     * the one that was not present before (retry for slow udev-less systems). */
    node_out[0] = '\0';
    for (tries = 0; tries < 20 && node_out[0] == '\0'; tries++) {
        int nafter = list_event_nodes(after, 64);
        for (int i = 0; i < nafter; i++) {
            if (!node_in_list(before, nbefore, after[i])) {
                snprintf(node_out, node_len, "%s/%s",
                         cfg->devnode_dir ? cfg->devnode_dir : "/dev/input", after[i]);
                break;
            }
        }
        if (node_out[0] == '\0') linux_sleep_ms(50);
    }

    if (node_out[0] == '\0') {
        ioctl(fd, RELAY_UI_DEV_DESTROY);
        close(fd);
        return -1;
    }
    return fd;
}

static int linux_inject(int handle, const void *ev, size_t len)
{
    ssize_t n;
    if (handle < 0) return -1;
    n = write(handle, ev, len);
    return n == (ssize_t)len ? 0 : -1;
}

static void linux_close(int handle)
{
    if (handle < 0) return;
    ioctl(handle, RELAY_UI_DEV_DESTROY);
    close(handle);
}

static int linux_grab(int fd, int on)
{
    if (fd < 0) return -1;
    /* EVIOCGRAB takes its flag as the ioctl argument itself: the kernel grabs on
     * any non-zero argument. Passing &v (always non-zero) made every release a
     * second grab (EBUSY), so the grab was never released and, with forwarding
     * stopped, factory buttons went dead until the process exited. */
    return ioctl(fd, RELAY_EVIOCGRAB, (unsigned long)(on ? 1 : 0));
}

static int x_count_with_display(void *display, const char *name)
{
#ifndef RELAY_NO_X11
    relay_x_device_info *devs;
    int ndev = 0, count = -1;

    devs = XListInputDevices((Display *)display, &ndev);
    if (devs) {
        count = 0;
        for (int i = 0; i < ndev; i++)
            if (devs[i].name && name && !strcmp(devs[i].name, name)) count++;
        XFreeDeviceList(devs);
    }
    return count;
#else
    (void)display; (void)name;
    return -1;
#endif
}

static int linux_x_count(const char *name)
{
#ifndef RELAY_NO_X11
    Display *dpy;
    int count;

    dpy = XOpenDisplay(NULL);
    if (!dpy) return -1;
    count = x_count_with_display(dpy, name);
    XCloseDisplay(dpy);
    return count;
#else
    (void)name;
    return -1;   /* XInput unavailable in the offline build */
#endif
}

/* Does any process hold `node` open? Works only when the reader may inspect the
 * other process (same uid or root); it is a bonus signal, never a requirement. */
static int proc_holds_node(const char *node)
{
    DIR *pd = opendir("/proc");
    struct dirent *pe;
    int found = 0;

    if (!pd || !node || !*node) return 0;
    while (!found && (pe = readdir(pd)) != NULL) {
        DIR *fd;
        struct dirent *fe;
        char dir[64];
        if (pe->d_name[0] < '0' || pe->d_name[0] > '9') continue;
        snprintf(dir, sizeof(dir), "/proc/%s/fd", pe->d_name);
        fd = opendir(dir);
        if (!fd) continue;
        while ((fe = readdir(fd)) != NULL) {
            char link[256], path[512];
            ssize_t n;
            if (fe->d_name[0] == '.') continue;
            snprintf(path, sizeof(path), "%s/%s", dir, fe->d_name);
            n = readlink(path, link, sizeof(link) - 1);
            if (n <= 0) continue;
            link[n] = '\0';
            if (!strcmp(link, node)) { found = 1; break; }
        }
        closedir(fd);
    }
    closedir(pd);
    return found;
}

static int symlink_points_at(const char *link, const char *node)
{
    char buf[256];
    ssize_t n;

    if (!link || !node || !*node) return 0;
    n = readlink(link, buf, sizeof(buf) - 1);
    if (n <= 0) return 0;
    buf[n] = '\0';
    return !strcmp(buf, node);
}

static int linux_confirm(const relay_config *cfg, const char *node, unsigned wait_ms,
                         int baseline, int *how_out)
{
    long deadline = linux_now_ms() + (long)wait_ms;
    int tick = 0;
#ifndef RELAY_NO_X11
    Display *dpy = XOpenDisplay(NULL);   /* one connection for the whole wait */
#else
    void *dpy = NULL;
#endif

    if (how_out) *how_out = RELAY_CONFIRM_NONE;
    for (;;) {
        /* Cheap checks every tick: the udev symlink is re-pointed as soon as the
         * rule runs, and a /proc fd scan costs little at this cadence. */
        if (symlink_points_at(cfg->udev_symlink, node)) {
            if (how_out) *how_out = RELAY_CONFIRM_SYMLINK;
#ifndef RELAY_NO_X11
            if (dpy) XCloseDisplay(dpy);
#endif
            return 1;
        }
        /* Heavier checks (XInput query, /proc scan) every ~500 ms. */
        if (tick % 5 == 0) {
            int count = dpy ? x_count_with_display(dpy, cfg->name) : -1;
            if (count >= 0 && baseline >= 0 && count > baseline) {
                if (how_out) *how_out = RELAY_CONFIRM_XINPUT;
#ifndef RELAY_NO_X11
                if (dpy) XCloseDisplay(dpy);
#endif
                return 1;
            }
            if (proc_holds_node(node)) {
                if (how_out) *how_out = RELAY_CONFIRM_PROC;
#ifndef RELAY_NO_X11
                if (dpy) XCloseDisplay(dpy);
#endif
                return 1;
            }
        }
        tick++;
        if (linux_now_ms() >= deadline) break;
        linux_sleep_ms(100);
    }
#ifndef RELAY_NO_X11
    if (dpy) XCloseDisplay(dpy);
#endif
    return 0;
}

static const relay_backend g_linux_backend = {
    linux_open, linux_inject, linux_close, linux_grab,
    linux_x_count, linux_confirm, linux_now_ms, linux_sleep_ms
};

const relay_backend *relay_default_backend(void) { return &g_linux_backend; }

/* --------------------------------------------------------------- dispatch */

static const relay_backend *g_backend = NULL;

const relay_backend *relay_active_backend(void)
{
    return g_backend ? g_backend : &g_linux_backend;
}

void relay_set_backend(const relay_backend *backend) { g_backend = backend; }

int relay_open(const relay_config *cfg, int src_fd, char *node_out, size_t node_len)
{
    const relay_backend *b = relay_active_backend();
    if (!b->open) return -1;
    if (node_out && node_len) node_out[0] = '\0';
    return b->open(cfg, src_fd, node_out, node_len);
}

int relay_inject(int handle, const void *ev, size_t len)
{
    const relay_backend *b = relay_active_backend();
    return b->inject ? b->inject(handle, ev, len) : -1;
}

void relay_close(int handle)
{
    const relay_backend *b = relay_active_backend();
    if (b->close) b->close(handle);
}

int relay_grab(int fd, int on)
{
    const relay_backend *b = relay_active_backend();
    return b->grab ? b->grab(fd, on) : -1;
}

int relay_x_count(const char *name)
{
    const relay_backend *b = relay_active_backend();
    return b->x_count ? b->x_count(name) : -1;
}

int relay_confirm(const relay_config *cfg, const char *node, unsigned wait_ms,
                  int baseline, int *how_out)
{
    const relay_backend *b = relay_active_backend();
    if (how_out) *how_out = RELAY_CONFIRM_NONE;
    return b->confirm ? b->confirm(cfg, node, wait_ms, baseline, how_out) : 0;
}

long relay_now_ms(void)
{
    const relay_backend *b = relay_active_backend();
    return b->now_ms ? b->now_ms() : 0;
}

void relay_sleep_ms(long ms)
{
    const relay_backend *b = relay_active_backend();
    if (b->sleep_ms) b->sleep_ms(ms);
}
