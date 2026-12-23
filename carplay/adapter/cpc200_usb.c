/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * cpc200_usb.c — CPC200-CCPA USB transport (libusb-1.0).
 */
#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "cpc200_usb.h"
#include "cpc200_protocol.h"

#include <libusb-1.0/libusb.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct cpc_usb {
    libusb_device_handle *handle;
    uint8_t ep_in;
    uint8_t ep_out;
    int last_error;
    pthread_mutex_t write_mu;   /* serialises OUT transfers (heartbeat + touch) */
};

static double cpc_now_s(void);

static int cpc_map_error(int lrc)
{
    if (lrc == 0) return CPC_USB_OK;
    switch (lrc) {
    case LIBUSB_ERROR_TIMEOUT:    return CPC_USB_ERROR_TIMEOUT;
    case LIBUSB_ERROR_ACCESS:     return CPC_USB_ERROR_ACCESS;
    case LIBUSB_ERROR_NO_DEVICE:  return CPC_USB_ERROR_NO_DEVICE;
    case LIBUSB_ERROR_INTERRUPTED: return CPC_USB_ERROR_TIMEOUT;   /* retryable */
    case LIBUSB_ERROR_IO:         return CPC_USB_ERROR_IO;
    default:                      return CPC_USB_ERROR_OTHER;
    }
}

/* libusb must be initialised before ANY other call. Without this guard a failed
 * libusb_init() left the default context NULL and the next
 * libusb_get_device_list(NULL, ...) dereferenced it - a segfault instead of a
 * retry, on any host where libusb cannot initialise. */
static int g_usb_ready = 0;

int cpc_usb_init(void)
{
    int rc;
    if (g_usb_ready) return CPC_USB_OK;
    rc = libusb_init(NULL);
    g_usb_ready = (rc == 0);
    return cpc_map_error(rc);
}

int cpc_usb_ready(void) { return g_usb_ready; }

void cpc_usb_exit(void)
{
    if (g_usb_ready) libusb_exit(NULL);
    g_usb_ready = 0;
}

static int cpc_device_matches(const struct libusb_device_descriptor *dd)
{
    if (dd->idVendor == CPC_VID &&
        (dd->idProduct == CPC_PID_STOCK_A || dd->idProduct == CPC_PID_STOCK_B ||
         dd->idProduct == CPC_PID_OCBM)) return 1;
    if (dd->idVendor == CPC_VID_ALT && dd->idProduct == CPC_PID_ALT) return 1;
    return 0;
}

static int cpc_discover_endpoints(cpc_usb *u, libusb_device *dev)
{
    struct libusb_config_descriptor *cfg = NULL;
    int rc = libusb_get_active_config_descriptor(dev, &cfg);
    if (rc < 0) return rc;

    u->ep_in  = 0;
    u->ep_out = 0;
    for (int i = 0; i < cfg->bNumInterfaces; i++) {
        const struct libusb_interface *iface = &cfg->interface[i];
        for (int a = 0; a < iface->num_altsetting; a++) {
            const struct libusb_interface_descriptor *ad = &iface->altsetting[a];
            if (ad->bInterfaceClass != 0xFF) continue;   /* vendor/accessory IF only */
            for (int e = 0; e < ad->bNumEndpoints; e++) {
                const struct libusb_endpoint_descriptor *ep = &ad->endpoint[e];
                unsigned char addr = ep->bEndpointAddress;
                if ((addr & LIBUSB_ENDPOINT_DIR_MASK) == LIBUSB_ENDPOINT_IN)
                    u->ep_in = addr;
                else
                    u->ep_out = addr;
            }
        }
    }
    libusb_free_config_descriptor(cfg);
    return (u->ep_in && u->ep_out) ? 0 : -1;
}

static cpc_usb *cpc_usb_open_once(void)
{
    libusb_device **list = NULL;
    ssize_t n = libusb_get_device_list(NULL, &list);
    libusb_device *target = NULL;
    cpc_usb *u = NULL;

    for (ssize_t i = 0; i < n && !target; i++) {
        struct libusb_device_descriptor dd;
        if (libusb_get_device_descriptor(list[i], &dd) == 0 && cpc_device_matches(&dd))
            target = libusb_ref_device(list[i]);
    }
    libusb_free_device_list(list, 1);
    if (!target) return NULL;

    u = (cpc_usb *)calloc(1, sizeof(*u));
    if (!u) { libusb_unref_device(target); return NULL; }
    pthread_mutex_init(&u->write_mu, NULL);

    int rc = libusb_open(target, &u->handle);
    libusb_unref_device(target);
    if (rc < 0) { u->last_error = cpc_map_error(rc); free(u); return NULL; }

    rc = libusb_claim_interface(u->handle, 0);
    if (rc < 0) { u->last_error = cpc_map_error(rc); libusb_close(u->handle); free(u); return NULL; }

    if (cpc_discover_endpoints(u, libusb_get_device(u->handle)) < 0) {
        u->last_error = CPC_USB_ERROR_OTHER;
        libusb_release_interface(u->handle, 0);
        libusb_close(u->handle);
        free(u);
        return NULL;
    }
    u->last_error = CPC_USB_OK;
    return u;
}

cpc_usb *cpc_usb_open_with_retry(double timeout_s)
{
    double end = cpc_now_s() + timeout_s;
    for (;;) {
        cpc_usb *u;
        if (!g_usb_ready) {
            cpc_usb_init();            /* retry: a transient failure self-heals */
            if (!g_usb_ready) {
                if (cpc_now_s() >= end) return NULL;
                sleep(1);
                continue;
            }
        }
        u = cpc_usb_open_once();
        if (u) return u;
        if (cpc_now_s() >= end) return NULL;
        /* the dongle re-enumerates every few seconds while unhheld */
        usleep(300000);
    }
}

void cpc_usb_close(cpc_usb *u)
{
    if (!u) return;
    if (u->handle) {
        libusb_release_interface(u->handle, 0);
        libusb_close(u->handle);
    }
    pthread_mutex_destroy(&u->write_mu);
    free(u);
}

int cpc_usb_bulk_read(cpc_usb *u, void *buf, int len, int timeout_ms, int *transferred)
{
    if (!u || !u->handle) return CPC_USB_ERROR_NO_DEVICE;
    int t = 0;
    int rc = libusb_bulk_transfer(u->handle, u->ep_in, (unsigned char *)buf, len, &t, timeout_ms);
    rc = cpc_map_error(rc);
    u->last_error = rc;
    if (transferred) *transferred = t;
    return rc; /* OUT diagnostics cannot overwrite this IN result. */
}

int cpc_usb_bulk_write(cpc_usb *u, const void *buf, int len, int timeout_ms)
{
    int t = 0, rc;
    if (!u || !u->handle) return CPC_USB_ERROR_NO_DEVICE;
    /* serialise OUT transfers: the heartbeat thread and the touch input thread
     * both write to the same endpoint. */
    pthread_mutex_lock(&u->write_mu);
    rc = libusb_bulk_transfer(u->handle, u->ep_out, (unsigned char *)buf, len, &t, timeout_ms);
    rc = (rc == 0 && t != len) ? CPC_USB_ERROR_IO : cpc_map_error(rc);
    u->last_error = rc;
    pthread_mutex_unlock(&u->write_mu);
    return rc; /* A concurrent IN completion cannot overwrite our result. */
}

uint8_t cpc_usb_ep_in(const cpc_usb *u)  { return u ? u->ep_in  : 0; }
uint8_t cpc_usb_ep_out(const cpc_usb *u) { return u ? u->ep_out : 0; }
int cpc_usb_last_error(const cpc_usb *u) { return u ? u->last_error : CPC_USB_ERROR_NO_DEVICE; }

static double cpc_now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
