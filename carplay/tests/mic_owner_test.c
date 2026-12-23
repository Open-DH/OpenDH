/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Who holds the MICOM voice path: factory voice functions, phone calls and navigation prompts
 * against mic_mix.c. Same harness as mic_mix_test.c, with short settle times. A thread plays
 * the MICOM with the channel rules of docs/AUDIO.md: what each request clears, the microphone
 * gate, the mute of the mix input, the acknowledgements, and no word to anybody whose channel
 * was dropped. SIMULATED: it proves the worker against those rules, not against a car. */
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
static const char *LOG;
#define CHECK(c, what) do { int ok_ = (c); printf("%s %s\n", ok_ ? "PASS" : "FAIL", what); if (!ok_) fails++; } while (0)
static void ms(long v) { struct timespec t = { v / 1000, (v % 1000) * 1000000L }; nanosleep(&t, NULL); }

/* ---- the MICOM ---- */
static pthread_mutex_t fw = PTHREAD_MUTEX_INITIALIZER;
static int flag[256], gate, voice_muted = 1;
static volatile int running = 1, answer = 1, ack_delay = 0, chase_nav = 0, monitor = 1;

static int late(void)  { return flag[4] || flag[5] || flag[6]; }
static int early(void) { return flag[2] || flag[8] || flag[0x20] || flag[3]; }

static void micom_apply(int ch, int on)
{
    static const int voice[] = { 1, 0x50, 0x2a, 2, 8, 3, 4, 5, 6, 7, 0x20 };
    unsigned i;
    int keep = -1;
    if (ch == 0 || ch == 0x70 || ch == 0x15) {              /* navigation: the mix input only */
        flag[ch] = on; voice_muted = !on; return;
    }
    if ((ch >= 0x30 && ch <= 0x35) || ch == 0x71) {
        flag[ch] = on;
        if (on) gate = 0;
        voice_muted = 1;
        return;
    }
    flag[ch] = on;
    if (!on && ((((ch == 2) || ch == 8 || ch == 0x20) && late()) || ((ch == 4 || ch == 5) && early())
                || (ch == 3 && flag[6]) || (ch == 6 && flag[3]))) return;   /* answered, nothing touched */
    if (ch == 1) keep = 0x50;
    if (ch == 0x50) keep = 1;
    for (i = 0; i < sizeof(voice) / sizeof(voice[0]); i++)
        if (voice[i] != ch && voice[i] != keep) flag[voice[i]] = 0;
    gate = on && (ch == 1 || ch == 0x50 || ch == 0x2a || ch == 2 || ch == 8 || ch == 0x20);
    voice_muted = !(on && (ch == 1 || ch == 0x50 || ch == 0x2a));
}

static void request(int ch, int on)       /* the factory asks, the MICOM answers on the bus */
{
    pthread_mutex_lock(&fw); micom_apply(ch, on); pthread_mutex_unlock(&fw);
    if (monitor) mic_mix_on_ack(ch, on);
}

static int sends(const char *needle)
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
        while (f && fgets(buf, sizeof(buf), f)) {
            int ch, on;
            const char *p;
            if (++n <= seen) continue;
            p = strstr(buf, "int32:274 ");
            if (p && answer && sscanf(p, "int32:274 int32:%d int32:%d", &ch, &on) == 2) {
                pthread_mutex_lock(&fw); micom_apply(ch, on); pthread_mutex_unlock(&fw);
                ms(ack_delay);
                if (monitor) mic_mix_on_ack(ch, on);
                if (chase_nav) { request(0x70, 1); request(0x70, 0); }
            }
        }
        if (f) fclose(f);
        if (n > seen) seen = n;
        ms(5);
    }
    return NULL;
}

/* ---- helpers ---- */
#define ON  "int32:1 int32:1"
#define OFF "int32:1 int32:0"
static int alive(void) { return monitor; }
static int until(int *v, int want, long max) { long t; for (t = 0; t < max; t += 10) { if (*v == want) return 1; ms(10); } return *v == want; }
static int applied(int want) { long t; for (t = 0; t < 2500; t += 10) { if (mic_mix_applied() == want) return 1; ms(10); } return 0; }
static void fresh(void)
{
    answer = monitor = 1; ack_delay = 0; chase_nav = 0;
    pthread_mutex_lock(&fw); memset(flag, 0, sizeof(flag)); gate = 0; voice_muted = 1; pthread_mutex_unlock(&fw);
    unlink(MIC_MIX_MARKER);
    mic_mix_start(alive);
}
static int marker(void) { return access(MIC_MIX_MARKER, F_OK) == 0; }
#define OWNER(v) (mic_mix_factory_owner() == (v))

int main(void)
{
    pthread_t th;
    int n, i;
    LOG = getenv("FAKE_LOG");
    if (!LOG) return 2;
    unlink(LOG);
    setvbuf(stdout, NULL, _IOLBF, 0);
    pthread_create(&th, NULL, micom, NULL);
    mic_mix_configure(1);

    fresh();
    mic_mix_want(1); applied(1);
    CHECK(gate && !voice_muted, "voice start: microphone and voice output open");
    request(1, 0); ms(100);
    CHECK(!gate && sends(ON) == 1, "factory closes our channel: not fought at once");
    CHECK(until(&gate, 1, 1500) && !voice_muted && sends(ON) == 2, "CarPlay voice still running: channel opened again after the settle time");
    mic_mix_want(0);
    CHECK(until(&gate, 0, 1500) && applied(0) && !marker(), "and closed normally at the end");
    mic_mix_stop();

    fresh();
    mic_mix_want(1); applied(1);
    mic_mix_want(0); ms(50); request(1, 0); ms(20); mic_mix_want(1);
    CHECK(until(&gate, 1, 1500), "factory closes during the close hold, voice resumes: microphone open again");
    mic_mix_stop();
    CHECK(!gate && !flag[1], "stop closes our channel");

    fresh();
    n = sends(NULL);
    mic_mix_want(1); applied(1);
    request(2, 1); ms(50);
    CHECK(OWNER(2) && !marker(), "factory Bluetooth call takes the channel during CarPlay voice: noticed");
    mic_mix_want(0); ms(700);
    CHECK(gate && flag[2] && sends(NULL) == n + 1, "CarPlay voice ends: the factory call keeps its microphone (no [1,0])");
    mic_mix_want(1); ms(700);
    CHECK(gate && flag[2] && sends(NULL) == n + 1, "new CarPlay voice waits while the factory call runs");
    request(2, 0);
    CHECK(until(&flag[1], 1, 1500) && gate && OWNER(-1), "factory call ends: waiting CarPlay voice gets the microphone");
    request(8, 1); ms(50);
    mic_mix_stop();
    CHECK(gate && flag[8] && !marker(), "unplug during a factory voice channel: its microphone is left alone");

    fresh();
    n = sends(NULL);
    request(1, 1); ms(50);
    CHECK(OWNER(1), "factory voice recognition on our own channel is not mistaken for ours");
    mic_mix_want(1); ms(300); mic_mix_want(0); ms(600);
    CHECK(gate && flag[1] && sends(NULL) == n, "short CarPlay voice inside it neither opens nor closes the channel");
    request(1, 0); ms(700);
    CHECK(!gate && sends(NULL) == n && OWNER(-1), "factory voice ends with no CarPlay voice: nothing sent");
    mic_mix_stop();

    fresh();
    n = sends(NULL);
    mic_mix_want(1); applied(1);
    request(0x70, 1); ms(300);
    CHECK(sends(NULL) == n + 1 && gate, "navigation alert during a call: nothing sent while it plays");
    request(0x70, 0);
    CHECK(voice_muted && until(&voice_muted, 0, 1000) && gate && sends(NULL) == n + 2, "alert over: the caller is audible again (one [1,1])");
    mic_mix_want(0); until(&gate, 0, 1500); applied(0);
    n = sends(NULL);
    request(0x70, 1); request(0x70, 0); ms(400);
    CHECK(sends(NULL) == n, "navigation alert without CarPlay voice: nothing sent");
    mic_mix_stop();

    fresh();
    n = sends(NULL);
    mic_mix_want(1); applied(1);
    request(0x30, 1); ms(600);
    CHECK(!gate && sends(NULL) == n + 1, "channel 0x30 switches the microphone off: not fought while it is open");
    request(0x30, 0);
    CHECK(until(&gate, 1, 1500), "channel 0x30 released: microphone back for the running CarPlay voice");
    request(0x31, 1); mic_mix_want(0); ms(600);
    CHECK(flag[0x31] && flag[1], "voice ends while channel 0x31 is open: our close waits for it");
    request(0x31, 0);
    CHECK(until(&flag[1], 0, 1500) && applied(0), "then our channel is closed");
    mic_mix_stop();

    fresh();
    request(2, 1); request(4, 0); ms(30);
    CHECK(OWNER(2) && flag[2], "close of an unrelated channel that the MICOM only answers: the call still owns the path");
    request(8, 0); ms(30);
    CHECK(OWNER(-1) && !gate, "close that drops every voice channel: the path is free");
    request(0x0e, 1); ms(30);
    CHECK(OWNER(-1), "unsupported channel is ignored");
    mic_mix_stop();

    fresh();
    n = sends(ON);
    mic_mix_want(1); applied(1);
    for (i = 0; i < 6; i++) { request(1, 0); ms(650); }
    CHECK(sends(ON) == n + 4, "factory closes six times: opened again three times, then left alone");
    mic_mix_want(0); ms(50); mic_mix_want(1);
    CHECK(until(&gate, 1, 1000), "the next voice session opens normally");
    mic_mix_stop();

    fresh();
    n = sends(NULL);
    ack_delay = 1100;                         /* all three attempts time out first */
    mic_mix_want(1);
    CHECK(applied(-1) && sends(NULL) == n + 3, "slow MICOM: state unknown after three attempts");
    CHECK(applied(1), "the late acknowledgement is ours: state known again");
    ms(2500); ack_delay = 0;
    mic_mix_want(0);
    CHECK(until(&gate, 0, 2500) && applied(0) && OWNER(-1), "and the channel closes at the end (never left open)");
    mic_mix_stop();

    fresh();
    n = sends(NULL);
    chase_nav = 1;                            /* 0x70 on+off right behind our acknowledgement */
    mic_mix_want(1); applied(1); chase_nav = 0;
    CHECK(until(&voice_muted, 0, 1000) && sends(ON) >= 1 && mic_mix_failures() <= 1, "another channel's answer right behind ours does not hide it");
    mic_mix_stop();

    fresh();
    n = sends(NULL);
    request(2, 1); monitor = 0; ms(300);
    mic_mix_want(1); ms(600);
    CHECK(sends(ON) > 0 && sends(NULL) == n + 1 && gate, "bus monitor lost: a stale factory record cannot block CarPlay's microphone");
    monitor = 1; mic_mix_stop();

    fresh();
    n = sends(NULL);
    answer = 0;                               /* our open is not acknowledged yet when the call starts */
    mic_mix_want(1); ms(100); request(2, 1); ms(1200);
    CHECK(sends(NULL) == n + 1, "factory call starts before our acknowledgement: no retries over it");
    mic_mix_stop();
    CHECK(gate && flag[2], "and its microphone stays on");

    running = 0;
    pthread_join(th, NULL);
    printf("%d failure(s)\n", fails);
    return fails ? 1 : 0;
}
