/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Test-only stand-in for <libusb-1.0/libusb.h>. See ../README.md. */
#ifndef TEST_LIBUSB_H
#define TEST_LIBUSB_H
#include <stdint.h>
#include <sys/types.h>
typedef struct libusb_context libusb_context;
typedef struct libusb_device libusb_device;
typedef struct libusb_device_handle libusb_device_handle;
struct libusb_device_descriptor { uint16_t idVendor, idProduct; };
struct libusb_endpoint_descriptor { uint8_t bEndpointAddress; };
struct libusb_interface_descriptor {
    uint8_t bInterfaceClass, bNumEndpoints;
    const struct libusb_endpoint_descriptor *endpoint;
};
struct libusb_interface { const struct libusb_interface_descriptor *altsetting; int num_altsetting; };
struct libusb_config_descriptor { uint8_t bNumInterfaces; const struct libusb_interface *interface; };
#define LIBUSB_ENDPOINT_DIR_MASK 0x80
#define LIBUSB_ENDPOINT_IN 0x80
enum { LIBUSB_ERROR_IO = -1, LIBUSB_ERROR_ACCESS = -3, LIBUSB_ERROR_NO_DEVICE = -4,
       LIBUSB_ERROR_TIMEOUT = -7, LIBUSB_ERROR_INTERRUPTED = -10 };
int libusb_init(libusb_context **ctx);
void libusb_exit(libusb_context *ctx);
ssize_t libusb_get_device_list(libusb_context *ctx, libusb_device ***list);
void libusb_free_device_list(libusb_device **list, int unref);
libusb_device *libusb_ref_device(libusb_device *dev);
void libusb_unref_device(libusb_device *dev);
int libusb_get_device_descriptor(libusb_device *dev, struct libusb_device_descriptor *d);
int libusb_get_active_config_descriptor(libusb_device *dev, struct libusb_config_descriptor **c);
void libusb_free_config_descriptor(struct libusb_config_descriptor *c);
int libusb_open(libusb_device *dev, libusb_device_handle **h);
void libusb_close(libusb_device_handle *h);
libusb_device *libusb_get_device(libusb_device_handle *h);
int libusb_claim_interface(libusb_device_handle *h, int iface);
int libusb_release_interface(libusb_device_handle *h, int iface);
int libusb_bulk_transfer(libusb_device_handle *h, unsigned char ep, unsigned char *data, int len,
                         int *transferred, unsigned int timeout);
#endif
