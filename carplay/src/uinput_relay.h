/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * uinput_relay.h — virtual input relay used by the bounded hard-key takeover.
 *
 * WHY THIS EXISTS (diagnostic only: use the XTEST path, keys_xtest.h)
 * -----------------------------------------------------------------------------
 * The factory hard-key device ("LGE IVI MICOM Hard Keys") is claimed by the
 * head unit's X server as a core keyboard: /etc/X11/xorg.conf.d/90-micom.conf
 * matches InputClass "LG IVI MICOM Hard Keys" on MatchTag "micom_buttons",
 * which /lib/udev/rules.d/10-micom.rules assigns from /lib/udev/is_micom when
 * id/vendor=016e and id/product=0002.  Xorg has the udev config backend with
 * runtime hot-plug enabled, so a uinput device that reuses those IDs should be
 * hot-added as a second core keyboard. In the car it was NOT, so this module stays
 * a bounded diagnostic.
 *
 * That is what makes EVIOCGRAB safe enough to attempt behind a bounded test:
 *  - create the relay FIRST and mirror the real device's capability bits,
 *  - wait until the X server has actually opened the relay (confirm),
 *  - only then grab the real device and re-inject everything the frontend does
 *    not deliberately consume,
 *  - always release after the bounded window, on any error, and on process
 *    exit (closing the fd releases the grab; destroying the uinput device
 *    removes the relay).
 *
 * Every kernel/ioctl/Xlib dependency sits behind relay_backend so the offline
 * host tests can substitute a fake device layer and assert ordering, the
 * consumed/forwarded partition, and the self-release guarantees without
 * needing /dev/uinput or root.
 */
#ifndef GENESIS_UINPUT_RELAY_H
#define GENESIS_UINPUT_RELAY_H

#include <stddef.h>

/* Defaults chosen to reproduce the factory device identity exactly. */
#define RELAY_NAME_DEFAULT    "LGE IVI MICOM Hard Keys"
#define RELAY_VENDOR_DEFAULT  0x016e   /* /lib/udev/is_micom */
#define RELAY_PRODUCT_DEFAULT 0x0002   /* IS_MICOM_KEYS -> ID_INPUT.tags=micom_buttons */
#define RELAY_SYMLINK_DEFAULT "/dev/input/micom/buttons"

typedef struct {
    const char *name;          /* uinput device name                       */
    unsigned short vendor;     /* id.vendor  (must stay 0x016e to be tagged) */
    unsigned short product;    /* id.product (must stay 0x0002 to be tagged) */
    const char *udev_symlink;  /* symlink udev re-points at the new device  */
    const char *devnode_dir;   /* "/dev/input"                             */
} relay_config;

/* how the relay was confirmed to be live inside the X server */
#define RELAY_CONFIRM_NONE   0
#define RELAY_CONFIRM_XINPUT 1   /* XListInputDevices shows the new device */
#define RELAY_CONFIRM_SYMLINK 2  /* udev symlink now points at the relay   */
#define RELAY_CONFIRM_PROC   3   /* some process holds the relay node open */

/*
 * Device layer. The default backend is the real Linux/uinput one; tests call
 * relay_set_backend() with their own table. Open mirrors the capability bits of
 * src_fd (the real evdev device) so X and udev classify the relay the same way.
 */
typedef struct relay_backend {
    /* Returns a relay handle >= 0, or -1. Writes the /dev/input/eventN node. */
    int  (*open)(const relay_config *cfg, int src_fd, char *node_out, size_t node_len);
    int  (*inject)(int handle, const void *ev, size_t len);
    void (*close)(int handle);
    int  (*grab)(int fd, int on);                     /* EVIOCGRAB on the real fd */
    /* Number of X input devices already carrying this name (never negative;
     * -1 when XInput is unavailable). */
    int  (*x_count)(const char *name);
    /* Wait up to wait_ms for the relay to appear to the X server. */
    int  (*confirm)(const relay_config *cfg, const char *node, unsigned wait_ms,
                    int baseline, int *how_out);
    long (*now_ms)(void);
    void (*sleep_ms)(long ms);
} relay_backend;

const relay_backend *relay_default_backend(void);
void relay_set_backend(const relay_backend *backend);   /* NULL restores default */
const relay_backend *relay_active_backend(void);

/* Thin wrappers over the active backend. */
int  relay_open(const relay_config *cfg, int src_fd, char *node_out, size_t node_len);
int  relay_inject(int handle, const void *ev, size_t len);
void relay_close(int handle);
int  relay_grab(int fd, int on);
int  relay_x_count(const char *name);
int  relay_confirm(const relay_config *cfg, const char *node, unsigned wait_ms,
                   int baseline, int *how_out);
long relay_now_ms(void);
void relay_sleep_ms(long ms);

const char *relay_confirm_name(int how);

#endif /* GENESIS_UINPUT_RELAY_H */
