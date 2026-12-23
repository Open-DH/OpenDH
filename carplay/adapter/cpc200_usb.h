/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * cpc200_usb.h — CPC200-CCPA USB transport layer (libusb-1.0).
 *
 * Responsible ONLY for: enumerate, open, claim interface 0, discover the
 * vendor (0xFF) interface's bulk endpoints, and do bulk transfers. No protocol
 * knowledge beyond VID/PID and "interface 0 / vendor-specific".
 *
 * Endpoints are discovered dynamically. On the physical A15W this resolves to
 * IN 0x81 / OUT 0x01; do not hardcode them.
 */
#ifndef CPC200_USB_H
#define CPC200_USB_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cpc_usb cpc_usb;

/* neutral transport error codes (libusb is fully abstracted behind this layer) */
#define CPC_USB_OK              0
#define CPC_USB_ERROR_IO        1
#define CPC_USB_ERROR_TIMEOUT   2
#define CPC_USB_ERROR_ACCESS    3
#define CPC_USB_ERROR_NO_DEVICE 4
#define CPC_USB_ERROR_OTHER     5

/* process-wide libusb init / exit */
int  cpc_usb_init(void);
int  cpc_usb_ready(void);
void cpc_usb_exit(void);

/*
 * Find + open the dongle, claim interface 0, discover endpoints.
 * Retries for `timeout_s` seconds (the dongle re-enumerates its gadget when no
 * host holds the session). Returns NULL on failure.
 */
cpc_usb *cpc_usb_open_with_retry(double timeout_s);
void cpc_usb_close(cpc_usb *u);

int cpc_usb_bulk_read (cpc_usb *u, void *buf, int len, int timeout_ms, int *transferred);
int cpc_usb_bulk_write(cpc_usb *u, const void *buf, int len, int timeout_ms);

uint8_t cpc_usb_ep_in (const cpc_usb *u);
uint8_t cpc_usb_ep_out(const cpc_usb *u);

/* last libusb error code (LIBUSB_ERROR_*) */
int cpc_usb_last_error(const cpc_usb *u);

#ifdef __cplusplus
}
#endif

#endif /* CPC200_USB_H */
