/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Car-mic capture clock: see mic_clock.h. */
#include "mic_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int real_open(const char *path, int flags) { return open(path, flags); }
static int real_ioctl(int fd, unsigned long req, void *arg) { return ioctl(fd, req, arg); }
static int real_close(int fd) { return close(fd); }
static int real_exists(const char *path) { return access(path, F_OK) == 0; }

static int (*op_open)(const char *, int) = real_open;
static int (*op_ioctl)(int, unsigned long, void *) = real_ioctl;
static int (*op_close)(int) = real_close;
static int (*op_exists)(const char *) = real_exists;

#ifdef MIC_CLOCK_TEST
void mic_clock_set_ops(const struct mic_clock_ops *ops)
{
    op_open = ops->open_ ? ops->open_ : real_open;
    op_ioctl = ops->ioctl_ ? ops->ioctl_ : real_ioctl;
    op_close = ops->close_ ? ops->close_ : real_close;
    op_exists = ops->exists_ ? ops->exists_ : real_exists;
}
#endif

/* GET: O_RDONLY, 8-byte {gpio, value} in/out. */
static int clock_get(int *value, int *err)
{
    int io[2] = { MIC_CLOCK_GPIO, -1 };
    int fd = op_open(MIC_CLOCK_DEV, O_RDONLY), rc;
    if (fd < 0) { *err = errno; return -1; }
    rc = op_ioctl(fd, MIC_CLOCK_GET, io);
    *err = errno;
    op_close(fd);
    if (rc < 0) return -1;
    if (io[0] != MIC_CLOCK_GPIO || (io[1] != 0 && io[1] != 1)) { *err = EPROTO; return -1; }
    *value = io[1];
    return 0;
}

/* SET as the factory set_gpio does: O_RDWR, forward the ioctl number, close. */
static int clock_set_12288(int *err)
{
    int fd = op_open(MIC_CLOCK_DEV, O_RDWR), rc;
    if (fd < 0) { *err = errno; return -1; }
    rc = op_ioctl(fd, MIC_CLOCK_SET_12288, 0);
    *err = errno;
    op_close(fd);
    return rc < 0 ? -1 : 0;
}

int mic_clock_ensure(void)
{
    int before = -1, now = -1, err = 0, tries = 0, set_err = 0;
    if (op_exists(MIC_CLOCK_OFF)) {
        fprintf(stdout, "[clock] %s present: GPIO230 left as it is\n", MIC_CLOCK_OFF);
        return -1;
    }
    if (clock_get(&before, &err) < 0) {
        fprintf(stdout, "[clock] GPIO230 read failed (%s): nothing written\n", strerror(err));
        return -1;
    }
    if (before == 1) {
        fprintf(stdout, "[clock] GPIO230=1 (12.288 MHz): mic clock already set\n");
        return 1;
    }
    now = before;
    while (now != 1 && tries < MIC_CLOCK_TRIES) {
        tries++;
        if (clock_set_12288(&set_err) < 0) continue;
        if (clock_get(&now, &err) < 0) {
            fprintf(stdout, "[clock] GPIO230 read after write failed (%s)\n", strerror(err));
            return -1;
        }
    }
    if (now == 1)
        fprintf(stdout, "[clock] GPIO230 was 0: sent 12.288 MHz (0x741b), now 1 (%d write%s)\n",
                tries, tries == 1 ? "" : "s");
    else
        fprintf(stdout, "[clock] GPIO230 still 0 after %d write%s (last error %s): mic cadence stays wrong\n",
                tries, tries == 1 ? "" : "s", set_err ? strerror(set_err) : "none");
    return now == 1 ? 1 : 0;
}
