/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Host test for mic_mix.c. Built by run.py with
 *   -DMIC_MIX_DBUS_SEND=<fake script> -DMIC_MIX_MARKER=<tmp> -DSEND_TIMEOUT_MS=600 -DACK_TIMEOUT_MS=300
 * The fake dbus-send appends its argv to $FAKE_LOG (sleeps if $FAKE_HANG exists, exits $FAKE_RC).
 * A thread plays the MICOM: it acknowledges each new send when ack_mode is set. */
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
static volatile int ack_mode = 1, running = 1;
static const char *LOG;

#define CHECK(c, what) do { int ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", what); if (!ok_) fails++; } while (0)

static void ms(long v) { struct timespec t = { v / 1000, (v % 1000) * 1000000L }; nanosleep(&t, NULL); }

static int lines(char last[512])
{
    FILE *f = fopen(LOG, "r");
    char buf[512];
    int n = 0;
    if (last) last[0] = 0;
    if (!f) return 0;
    while (fgets(buf, sizeof(buf), f)) { n++; if (last) snprintf(last, 512, "%s", buf); }
    fclose(f);
    return n;
}

static void *micom(void *u)
{
    int seen = 0;
    (void)u;
    while (running) {
        char last[512];
        int n = lines(last);
        if (n > seen) {
            int ch = -1, on = -1;
            const char *p = strstr(last, "int32:274 int32:");
            if (p && sscanf(p, "int32:274 int32:%d int32:%d", &ch, &on) == 2 && ack_mode)
                mic_mix_on_ack(ch, on);
            seen = n;
        }
        ms(10);
    }
    return NULL;
}

static int wait_applied(int want, long max_ms)
{
    long t;
    for (t = 0; t < max_ms; t += 20) { if (mic_mix_applied() == want) return 1; ms(20); }
    return mic_mix_applied() == want;
}

static int alive_yes(void) { return 1; }
static int alive_no(void) { return 0; }

int main(void)
{
    pthread_t th;
    char last[512];
    int n0;
    const char *marker = MIC_MIX_MARKER;

    LOG = getenv("FAKE_LOG");
    if (!LOG) { fprintf(stderr, "FAKE_LOG unset\n"); return 2; }
    unlink(LOG); unlink(marker);
    pthread_create(&th, NULL, micom, NULL);

    mic_mix_configure(1);
    CHECK(mic_mix_start(alive_yes) == 0, "start");
    ms(300);
    CHECK(lines(NULL) == 0, "start sends nothing when no marker");
    mic_mix_want(1);
    CHECK(wait_applied(1, 2000), "want(1) -> applied on after MICOM ack");
    n0 = lines(last);
    CHECK(n0 == 1 && strstr(last, "--dest=com.lge.car.micom / com.lge.car.micom.audioif.ProcessAudioControlMessage int32:274 int32:1 int32:1"),
          "exactly one ProcessAudioControlMessage(274,1,1)");
    CHECK(access(marker, F_OK) == 0, "open marker written while mixing is on");
    mic_mix_want(1); ms(500);
    CHECK(lines(NULL) == 1, "repeat want(1) sends nothing");
    mic_mix_want(0);
    CHECK(wait_applied(0, 2000), "want(0) -> applied off");
    lines(last);
    CHECK(lines(NULL) == 2 && strstr(last, "int32:274 int32:1 int32:0"), "one (274,1,0)");
    CHECK(access(marker, F_OK) != 0, "marker removed after acknowledged off");

    ack_mode = 0;
    mic_mix_want(1);
    CHECK(wait_applied(-1, 4000), "no ack -> state UNKNOWN");
    n0 = lines(NULL);
    CHECK(n0 == 5, "no ack -> exactly 3 attempts");
    ms(800);
    CHECK(lines(NULL) == n0, "gives up: no further sends for the same request");
    CHECK(mic_mix_failures() == 1, "failure counted");
    ack_mode = 1;
    mic_mix_want(0);
    CHECK(wait_applied(0, 2000), "new request (off) gets fresh attempts and closes");
    CHECK(access(marker, F_OK) != 0, "marker gone after recovery");

    /* factory ends mixing while we hold it: logged, not re-asserted */
    mic_mix_want(1);
    CHECK(wait_applied(1, 2000), "on again");
    n0 = lines(NULL);
    mic_mix_on_ack(1, 0);
    ms(600);
    CHECK(lines(NULL) == n0, "factory [1,0] is not fought (no resend)");

    /* rapid toggles coalesce; the last request wins */
    mic_mix_want(0); mic_mix_want(1); mic_mix_want(0); mic_mix_want(1); mic_mix_want(0);
    ms(100);
    CHECK(wait_applied(0, 3000), "rapid toggles settle on the last request (off)");
    lines(last);
    CHECK(strstr(last, "int32:1 int32:0") != NULL, "last send is off");

    /* stop while open closes it */
    mic_mix_want(1);
    CHECK(wait_applied(1, 2000), "on before stop");
    mic_mix_stop();
    lines(last);
    CHECK(strstr(last, "int32:1 int32:0") && access(marker, F_OK) != 0, "stop() closes mixing and removes marker");
    mic_mix_want(1); ms(300);
    lines(last);
    CHECK(strstr(last, "int32:1 int32:0") != NULL, "want() after stop is ignored");

    /* crash recovery: a marker from a previous run is closed at start */
    { FILE *f = fopen(marker, "w"); if (f) fclose(f); }
    n0 = lines(NULL);
    mic_mix_start(alive_yes);
    CHECK(wait_applied(0, 2000) && lines(last) == n0 + 1 && strstr(last, "int32:1 int32:0"),
          "start with marker sends one (274,1,0)");
    CHECK(access(marker, F_OK) != 0, "marker cleared");

    /* hung dbus-send is killed; the worker keeps going */
    { FILE *f = fopen(getenv("FAKE_HANG"), "w"); if (f) fclose(f); }
    {
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        mic_mix_want(1);
        wait_applied(-1, 5000);
        clock_gettime(CLOCK_MONOTONIC, &b);
        CHECK(mic_mix_applied() == -1 && (b.tv_sec - a.tv_sec) < 5, "hung dbus-send killed, bounded, state UNKNOWN");
    }
    unlink(getenv("FAKE_HANG"));
    mic_mix_want(0);
    CHECK(wait_applied(0, 2000), "after a hang, off still works");
    mic_mix_stop();

    /* no bus monitor: one send per transition, reported unconfirmed */
    n0 = lines(NULL);
    mic_mix_start(alive_no);
    mic_mix_want(1);
    CHECK(wait_applied(1, 2000) && lines(NULL) == n0 + 1, "no monitor: single send, unconfirmed on");
    mic_mix_want(0);
    CHECK(wait_applied(0, 2000) && lines(NULL) == n0 + 2, "no monitor: single send off");
    mic_mix_stop();

    /* disabled channel never sends */
    n0 = lines(NULL);
    mic_mix_configure(-1);
    mic_mix_start(alive_yes);
    mic_mix_want(1); ms(400);
    CHECK(lines(NULL) == n0, "channel <0: nothing is ever sent");
    mic_mix_stop();

    running = 0;
    pthread_join(th, NULL);
    printf("%d failure(s)\n", fails);
    return fails ? 1 : 0;
}
