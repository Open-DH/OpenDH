/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Close-hold cases for mic_mix.c. Same harness as mic_mix_test.c: built with
 *   -DMIC_MIX_DBUS_SEND=<fake script> -DMIC_MIX_MARKER=<tmp> -DSEND_TIMEOUT_MS=600 -DACK_TIMEOUT_MS=300
 * and the default CLOSE_HOLD_MS (1000). A thread plays the MICOM and acknowledges each send. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "mic_mix.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fails = 0;
static volatile int running = 1;
static const char *LOG;

#define CHECK(c, what) do { int ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", what); if (!ok_) fails++; } while (0)

static void ms(long v) { struct timespec t = { v / 1000, (v % 1000) * 1000000L }; nanosleep(&t, NULL); }
static long now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000L + t.tv_nsec / 1000000L; }

static int count(const char *needle)
{
    FILE *f = fopen(LOG, "r");
    char buf[512];
    int n = 0;
    if (!f) return 0;
    while (fgets(buf, sizeof(buf), f)) if (!needle || strstr(buf, needle)) n++;
    fclose(f);
    return n;
}

static void *micom(void *u)
{
    int seen = 0;
    (void)u;
    while (running) {
        FILE *f = fopen(LOG, "r");
        char buf[512];
        int n = 0;
        if (f) {
            while (fgets(buf, sizeof(buf), f)) {
                if (++n > seen) {
                    int ch = -1, on = -1;
                    const char *p = strstr(buf, "int32:274 int32:");
                    if (p && sscanf(p, "int32:274 int32:%d int32:%d", &ch, &on) == 2) mic_mix_on_ack(ch, on);
                }
            }
            fclose(f);
            seen = n;
        }
        ms(10);
    }
    return NULL;
}

static int wait_applied(int want, long max_ms)
{
    long t;
    for (t = 0; t < max_ms; t += 10) { if (mic_mix_applied() == want) return 1; ms(10); }
    return mic_mix_applied() == want;
}

static int alive_yes(void) { return 1; }

#define ON  "int32:1 int32:1"
#define OFF "int32:1 int32:0"

int main(void)
{
    pthread_t th;
    long t0, t1;
    LOG = getenv("FAKE_LOG");
    if (!LOG) { fprintf(stderr, "FAKE_LOG unset\n"); return 2; }
    unlink(LOG); unlink(MIC_MIX_MARKER);
    pthread_create(&th, NULL, micom, NULL);
    mic_mix_configure(1);
    mic_mix_start(alive_yes);

    /* A call restart as seen in the car: off, then on again a few ms later. */
    mic_mix_want(1);
    CHECK(wait_applied(1, 2000) && count(ON) == 1, "voice start opens mixing once");
    mic_mix_want(0);            /* OUTPUT_STOP after PHONECALL_STOP */
    ms(30);
    mic_mix_want(1);            /* INPUT_CONFIG, PHONECALL_START */
    ms(1800);
    CHECK(count(OFF) == 0 && count(ON) == 1 && mic_mix_applied() == 1,
          "call audio restart within the hold: no [1,0], no second [1,1], mixing stays open");

    /* Restart just under the hold (900 ms) is still kept. */
    mic_mix_want(0);
    ms(900);
    mic_mix_want(1);
    ms(1500);
    CHECK(count(OFF) == 0 && count(NULL) == 1, "voice back after 900 ms: still kept open, nothing sent");

    /* A real end closes, but only after the hold. */
    t0 = now();
    mic_mix_want(0);
    ms(600);
    CHECK(count(OFF) == 0 && mic_mix_applied() == 1, "600 ms after voice end: not closed yet");
    CHECK(wait_applied(0, 3000) && count(OFF) == 1, "voice end: closes once after the hold");
    t1 = now() - t0;
    CHECK(t1 >= 950 && t1 < 2500, "close happens about 1 s after voice end");

    /* Voice back after the close: an ordinary re-open. */
    mic_mix_want(1);
    CHECK(wait_applied(1, 2000) && count(ON) == 2, "voice after a completed close re-opens normally");

    /* Rapid toggles inside the hold settle on the last request. */
    mic_mix_want(0); mic_mix_want(1); mic_mix_want(0); mic_mix_want(1); mic_mix_want(0);
    CHECK(wait_applied(0, 3000) && count(OFF) == 2 && count(ON) == 2, "toggles ending off: one close, no extra open");

    /* Stop during the hold closes at once (unplug / session end / exit). */
    mic_mix_want(1);
    CHECK(wait_applied(1, 2000), "open again");
    mic_mix_want(0);
    ms(100);
    t0 = now();
    mic_mix_stop();
    t1 = now() - t0;
    CHECK(count(OFF) == 3 && t1 < 800 && access(MIC_MIX_MARKER, F_OK) != 0,
          "stop inside the hold: closes at once, marker removed");

    /* Crash marker at start: closed without a hold (state unknown, not open). */
    { FILE *f = fopen(MIC_MIX_MARKER, "w"); if (f) fclose(f); }
    t0 = now();
    mic_mix_start(alive_yes);
    CHECK(wait_applied(0, 2000) && count(OFF) == 4 && now() - t0 < 800, "left-open marker: closed at start without waiting");
    mic_mix_stop();

    running = 0;
    pthread_join(th, NULL);
    printf("%d failure(s)\n", fails);
    return fails ? 1 : 0;
}
