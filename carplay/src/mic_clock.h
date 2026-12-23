/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
#ifndef GENESIS_MIC_CLOCK_H
#define GENESIS_MIC_CLOCK_H

/* Car-mic capture clock (GPIO230, "DH_GPIO_SW_CLOCK").
 *
 * The car's I2S mic clock comes up at the 11.2896 MHz setting after boot, so hw:1,0,3
 * delivers ~44,100 frames/s while hw_params report 16 kHz (measured in the car). The
 * factory switches it to 12.288 MHz before its own voice functions, through
 * /dev/gpio_ctl opened O_RDWR and the ioctl _IO('t',27) = 0x741b.
 *
 * mic_clock_ensure() reads GPIO230 (GET 0x80087400, 8 bytes {gpio, value}); only if it
 * reads 0 does it send 0x741b, then re-reads. At most MIC_CLOCK_TRIES writes per call.
 * It never sends the 11.2896 MHz ioctl (0x741c) and never touches another pin. If the
 * read fails it writes nothing. If MIC_CLOCK_OFF exists it does nothing at all.
 *
 * Returns 1 when GPIO230 reads 1 at the end, 0 when it still reads 0, -1 when it could
 * not be read or the kill-switch file exists. Each call logs one "[clock]" line. */
#define MIC_CLOCK_GPIO 230
#define MIC_CLOCK_DEV "/dev/gpio_ctl"
#define MIC_CLOCK_GET 0x80087400u
#define MIC_CLOCK_SET_12288 0x741bu
#define MIC_CLOCK_TRIES 3
#ifndef MIC_CLOCK_OFF
#define MIC_CLOCK_OFF "/home/meego/genesis_carplay/mic_clock_off"
#endif

int mic_clock_ensure(void);

#ifdef MIC_CLOCK_TEST
/* Test seam: replace open/ioctl/close/access. */
struct mic_clock_ops {
    int (*open_)(const char *path, int flags);
    int (*ioctl_)(int fd, unsigned long req, void *arg);
    int (*close_)(int fd);
    int (*exists_)(const char *path);
};
void mic_clock_set_ops(const struct mic_clock_ops *ops);
#endif

#endif
