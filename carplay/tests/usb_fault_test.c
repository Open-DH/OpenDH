/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Exercise the production OUT completion handling, without opening devices. */
#include "cpc200_usb.c"
#include <assert.h>
#include <stdio.h>
static int result, bytes;
int libusb_bulk_transfer(libusb_device_handle *h, unsigned char ep,
                        unsigned char *b, int n, int *got, unsigned int timeout)
{ (void)h; (void)ep; (void)b; (void)n; (void)timeout; *got=bytes; return result; }
int main(void)
{
    cpc_usb u;
    char data[16]={0};
    memset(&u,0,sizeof(u)); u.handle=(libusb_device_handle *)1;
    pthread_mutex_init(&u.write_mu,NULL);
    result=0; bytes=15;
    assert(cpc_usb_bulk_write(&u,data,16,2000)==CPC_USB_ERROR_IO);
    bytes=16;
    assert(cpc_usb_bulk_write(&u,data,16,2000)==CPC_USB_OK);
    result=LIBUSB_ERROR_NO_DEVICE;
    assert(cpc_usb_bulk_write(&u,data,16,2000)==CPC_USB_ERROR_NO_DEVICE);
    pthread_mutex_destroy(&u.write_mu);
    puts("production USB short/full/failed OUT transfer: PASS");
}
