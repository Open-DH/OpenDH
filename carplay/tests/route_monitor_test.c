/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Host test for the audio_route.c monitor. A fake dbus-monitor on PATH
 * prints real dbus-monitor renderings of LgeDBus_AudioMainCHCtrl and LgeDBus_AudioMixCHCtrl
 * (multi-line and one-line byte arrays) plus a decoy method call carrying int32 274/1/1,
 * then a mixing reply cut off after one byte followed by a main-channel signal (0x42). */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "audio_route.h"
#include <stdio.h>
#include <time.h>

static int got[8][2], n = 0, fails = 0;
static void hook(int ch, int on) { if (n < 8) { got[n][0] = ch; got[n][1] = on; } n++; }
#define CHECK(c, what) do { int ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", what); if (!ok_) fails++; } while (0)

int main(void)
{
    struct timespec t = {1, 500000000L};
    audio_route_set_mix_hook(hook);
    CHECK(audio_route_init() == 0, "route monitor starts (fake dbus-monitor)");
    nanosleep(&t, NULL);
    CHECK(n == 3, "three mixing replies reported, decoy and truncated reply ignored");
    CHECK(n >= 3 && got[0][0] == 1 && got[0][1] == 1, "multi-line [01 01] -> (1,1)");
    CHECK(n >= 3 && got[1][0] == 1 && got[1][1] == 0, "one-line [ 01 00 ] -> (1,0)");
    CHECK(n >= 3 && got[2][0] == 14 && got[2][1] == 1, "other channel [0e 01] -> (14,1)");
    CHECK(audio_route_current() == 0x42, "main-channel signal after a truncated mixing reply is parsed (0x42)");
    audio_route_shutdown();
    printf("%d failure(s)\n", fails);
    return fails ? 1 : 0;
}
