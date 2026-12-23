/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* mic_clock.c against a fake /dev/gpio_ctl. Build with -DMIC_CLOCK_TEST. */
#include "mic_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

static int g_pin;            /* fake GPIO230 */
static int g_other;          /* any other pin: must never change */
static int g_get_fail, g_set_fail_n, g_open_fail, g_off, g_set_noop, g_bad_reply;
static int g_gets, g_sets, g_open_rdwr, g_bad_req, g_open_fds, g_set_11289;
static int g_fails;

#define CHECK(c, what) do { if (c) printf("PASS %s\n", what); else { printf("FAIL %s\n", what); g_fails++; } } while (0)

static int f_open(const char *path, int flags)
{
    if (strcmp(path, MIC_CLOCK_DEV)) { g_bad_req++; errno = ENOENT; return -1; }
    if (g_open_fail) { errno = EACCES; return -1; }
    if ((flags & O_ACCMODE) == O_RDWR) g_open_rdwr++;
    g_open_fds++;
    return 7;
}

static int f_ioctl(int fd, unsigned long req, void *arg)
{
    if (fd != 7) { errno = EBADF; return -1; }
    if (req == MIC_CLOCK_GET) {
        int *io = arg;
        g_gets++;
        if (g_get_fail) { errno = ENOTTY; return -1; }
        if (io[0] != 230) { g_bad_req++; io[1] = g_other; return 0; }
        io[1] = g_bad_reply ? 7 : g_pin;
        return 0;
    }
    if (req == MIC_CLOCK_SET_12288) {
        g_sets++;
        if (g_set_fail_n > 0) { g_set_fail_n--; errno = EIO; return -1; }
        if (!g_set_noop) g_pin = 1;
        return 0;
    }
    if (req == 0x741c) { g_set_11289++; g_pin = 0; return 0; }
    g_bad_req++;
    errno = ENOTTY;
    return -1;
}

static int f_close(int fd) { if (fd == 7) g_open_fds--; return 0; }
static int f_exists(const char *path) { return g_off && !strcmp(path, MIC_CLOCK_OFF); }

static void reset(int pin)
{
    g_pin = pin; g_other = 5;
    g_get_fail = g_set_fail_n = g_open_fail = g_off = g_set_noop = g_bad_reply = 0;
    g_gets = g_sets = g_open_rdwr = g_bad_req = g_open_fds = g_set_11289 = 0;
}

int main(void)
{
    struct mic_clock_ops ops = { f_open, f_ioctl, f_close, f_exists };
    int r;
    mic_clock_set_ops(&ops);

    reset(0);
    r = mic_clock_ensure();
    CHECK(r == 1 && g_pin == 1 && g_sets == 1 && g_gets == 2 && g_open_rdwr == 1,
          "after boot (GPIO230=0): one 0x741b write, read back 1");

    reset(1);
    r = mic_clock_ensure();
    CHECK(r == 1 && g_sets == 0 && g_open_rdwr == 0 && g_gets == 1,
          "already 12.288 MHz (after factory voice recognition): read only, no write, no O_RDWR open");

    reset(0); g_set_fail_n = 2;
    r = mic_clock_ensure();
    CHECK(r == 1 && g_sets == 3 && g_pin == 1, "two failed writes then success: 3 writes, read back 1");

    reset(0); g_set_fail_n = 99;
    r = mic_clock_ensure();
    CHECK(r == 0 && g_sets == MIC_CLOCK_TRIES && g_pin == 0, "write always fails: stops after 3 writes, returns 0");

    reset(0); g_set_noop = 1;
    r = mic_clock_ensure();
    CHECK(r == 0 && g_sets == MIC_CLOCK_TRIES, "write accepted but pin stays 0: 3 writes, returns 0");

    reset(0); g_get_fail = 1;
    r = mic_clock_ensure();
    CHECK(r == -1 && g_sets == 0 && g_open_rdwr == 0, "read fails: nothing written");

    reset(0); g_bad_reply = 1;
    r = mic_clock_ensure();
    CHECK(r == -1 && g_sets == 0, "read returns a value other than 0/1: nothing written");

    reset(0); g_open_fail = 1;
    r = mic_clock_ensure();
    CHECK(r == -1 && g_sets == 0, "device cannot be opened: nothing written");

    reset(0); g_off = 1;
    r = mic_clock_ensure();
    CHECK(r == -1 && g_gets == 0 && g_sets == 0 && g_open_fds == 0, "kill-switch file present: device not even opened");

    reset(0);
    for (int i = 0; i < 5; i++) mic_clock_ensure();
    CHECK(g_sets == 1 && g_gets == 6, "five voice sessions after boot: one write, then reads only");

    CHECK(g_bad_req == 0 && g_set_11289 == 0 && g_other == 5,
          "never another pin, never 0x741c (11.2896 MHz), no unknown ioctl");
    reset(0); mic_clock_ensure(); g_set_fail_n = 99; reset(0); g_set_fail_n = 99; mic_clock_ensure();
    CHECK(g_open_fds == 0, "every open is closed, also on failures");

    printf("%d failure(s)\n", g_fails);
    return g_fails ? 1 : 0;
}
