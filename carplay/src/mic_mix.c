/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * mic_mix.c — MICOM mixing channel open/close around CarPlay voice. See mic_mix.h.
 *
 * Bounded by construction: each dbus-send child is killed after SEND_TIMEOUT_MS,
 * each transition is tried at most ATTEMPTS times, and a transition that never
 * acknowledges is not retried until the caller asks for something different.
 * The factory is never fought: while one of its channels has the voice path nothing is
 * sent; once it lets go, CarPlay voice that is still running gets its channel back after
 * a settle time, a bounded number of times.
 *
 * A close [ch,0] waits CLOSE_HOLD_MS first, and is dropped if
 * voice asks for mixing again inside that time. CarPlay restarts a call's audio as
 * PHONECALL_STOP, OUTPUT_STOP, INPUT_CONFIG, PHONECALL_START in quick succession; without the
 * hold the worker sent [1,0] then [1,1] and the car mic was cut for about a second (measured in
 * the car). mic_mix_stop() (unplug, session end, exit) still closes at once.
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "mic_mix.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef MIC_MIX_DBUS_SEND
#define MIC_MIX_DBUS_SEND "dbus-send"
#endif
#ifndef MIC_MIX_MARKER
#define MIC_MIX_MARKER "/tmp/genesis_carplay_mix_open"
#endif
#define MIX_CMD          274     /* 0x0112 Audio Mixing CH. Control */
#ifndef SEND_TIMEOUT_MS
#define SEND_TIMEOUT_MS  3000    /* dbus-send child is killed after this */
#endif
#ifndef ACK_TIMEOUT_MS
#define ACK_TIMEOUT_MS   1500    /* wait for LgeDBus_AudioMixCHCtrl per attempt */
#endif
#define ATTEMPTS         3
#ifndef CLOSE_HOLD_MS
#define CLOSE_HOLD_MS    1000    /* keep an open channel this long before closing it */
#endif
#ifndef REOPEN_SETTLE_MS
#define REOPEN_SETTLE_MS 1500    /* after the factory lets go: its own main-source select comes first */
#endif
#ifndef NAV_SETTLE_MS
#define NAV_SETTLE_MS    300     /* after a factory navigation alert closes */
#endif
#ifndef OWNER_STALE_MS
#define OWNER_STALE_MS   1800000L /* a new CarPlay voice session stops believing an older record */
#endif
#ifndef SAME_CH_STALE_MS
#define SAME_CH_STALE_MS 120000L /* factory VR on our own channel: never leave it open for longer */
#endif
#define ECHO_WINDOW_MS   10000   /* an ack this long after our send is still ours */
#define MAX_REOPENS      3       /* per voice session, after a factory takeover or close */
#define MAX_NAV_REPAIRS  60      /* per voice session, after factory navigation alerts */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cond = PTHREAD_COND_INITIALIZER;
static pthread_t g_thread;
static int g_started = 0, g_running = 0;
static int g_channel = -1;
static int g_want = 0, g_applied = 0, g_failed_target = -2;
static unsigned long g_own_acks[2];     /* acks attributed to our own [ch,0] / [ch,1] */
static int  g_out[2];                   /* our sends not acknowledged yet */
static long g_sent_at[2];
static int  g_busy = 0;                 /* a transition is running */
static int  g_owner = -1;               /* factory channel that has the voice path */
static long g_owner_at = 0;
static unsigned g_nav_open = 0;         /* bit 0/1/2: factory channel 0x00/0x70/0x15 open */
static long g_open_after = 0;           /* do not open before this time */
static long g_repair_at = 0;            /* ours is open but disturbed: send [ch,1] again then */
static int  g_reopen_used = 0, g_nav_used = 0, g_owner_told = 0;
static unsigned long g_reopens = 0;
static unsigned long g_sends = 0, g_acks = 0, g_failures = 0;
static int (*g_ack_alive)(void) = NULL;

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void abs_after(struct timespec *ts, long ms)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; }
}

/* What a factory request does to our channel, read from MICOM firmware (docs/AUDIO.md). */
enum { K_IGNORED, K_NAV, K_SUSPENDS, K_REPLACES };
static int kind_of(int ch)
{
    if (ch == 0x00 || ch == 0x70 || ch == 0x15) return K_NAV;
    if ((ch >= 0x30 && ch <= 0x35) || ch == 0x71 || ch == 0x50) return K_SUSPENDS;
    if ((ch >= 0x01 && ch <= 0x08) || ch == 0x20 || ch == 0x2a) return K_REPLACES;
    return K_IGNORED;
}

static unsigned nav_bit(int ch) { return ch == 0x00 ? 1u : ch == 0x70 ? 2u : 4u; }

/* Does `owner` survive an acknowledged [closed,0]? The MICOM answers these without touching
 * the active channel; every other close drops all the voice channels. */
static int owner_survives(int owner, int closed)
{
    int late = owner == 4 || owner == 5 || owner == 6;
    int early = owner == 2 || owner == 8 || owner == 0x20 || owner == 3;
    if (kind_of(owner) == K_SUSPENDS) return owner != closed;
    if (closed == 2 || closed == 8 || closed == 0x20) return late;
    if (closed == 4 || closed == 5) return early;
    if (closed == 3) return owner == 6;
    if (closed == 6) return owner == 3;
    return 0;
}

/* Same discovery as audio_route.c (the frontend may start without the GUI env). */
static void ensure_bus(void)
{
    FILE *p;
    char buf[512];
    if (getenv("DBUS_SESSION_BUS_ADDRESS")) return;
    p = popen("sh -c 'for f in /proc/[0-9]*/environ; do "
              "tr \"\\0\" \"\\n\" < $f 2>/dev/null | "
              "grep -m1 ^DBUS_SESSION_BUS_ADDRESS= && break; done'", "r");
    if (!p) return;
    if (fgets(buf, sizeof(buf), p)) {
        size_t n = strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
        if (n > 25) setenv("DBUS_SESSION_BUS_ADDRESS", buf + strlen("DBUS_SESSION_BUS_ADDRESS="), 1);
    }
    pclose(p);
}

/* One ProcessAudioControlMessage(274, ch, on). Returns the child's exit status, or -1. */
static int send_once(int ch, int on)
{
    char a_ch[24], a_on[24];
    pid_t pid;
    long deadline;
    int st = 0;

    snprintf(a_ch, sizeof(a_ch), "int32:%d", ch);
    snprintf(a_on, sizeof(a_on), "int32:%d", on ? 1 : 0);
    pid = fork();
    if (pid == 0) {
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); }
        execlp(MIC_MIX_DBUS_SEND, "dbus-send", "--session", "--type=method_call",
               "--dest=com.lge.car.micom", "/",
               "com.lge.car.micom.audioif.ProcessAudioControlMessage",
               "int32:274", a_ch, a_on, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return -1;
    deadline = now_ms() + SEND_TIMEOUT_MS;
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        if (r < 0 && errno != EINTR) return -1;
        if (now_ms() >= deadline) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            fprintf(stdout, "[mix] dbus-send timed out; killed\n");
            return -1;
        }
        { struct timespec t = {0, 20000000L}; nanosleep(&t, NULL); }
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void mark_open(void)       /* a crashed run is closed by the next start */
{
    int fd = open(MIC_MIX_MARKER, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
}

/* Called without g_lock. Returns 1 when the MICOM acknowledged [ch, target], -1 when a factory
 * channel took the voice path before that (nothing more is sent then). */
static int transition(int ch, int target)
{
    int attempt;
    int confirmable = !g_ack_alive || g_ack_alive();

    if (target) mark_open();
    for (attempt = 1; attempt <= ATTEMPTS; attempt++) {
        unsigned long seq0;
        int rc, acked = 0, taken = 0;
        struct timespec until;

        pthread_mutex_lock(&g_lock);
        if (g_running && g_owner >= 0) { pthread_mutex_unlock(&g_lock); return -1; }
        seq0 = g_own_acks[target];
        g_out[target]++;
        g_sent_at[target] = now_ms();
        g_sends++;
        pthread_mutex_unlock(&g_lock);
        rc = send_once(ch, target);
        fprintf(stdout, "[mix] sent 0x0112 [%d,%d] attempt %d rc=%d\n", ch, target, attempt, rc);
        if (!confirmable) {
            /* No monitor: cannot see the ack. One send, honestly reported. */
            fprintf(stdout, "[mix] no bus monitor: [%d,%d] unconfirmed\n", ch, target);
            if (!target && rc == 0) unlink(MIC_MIX_MARKER);
            return rc == 0;
        }
        abs_after(&until, ACK_TIMEOUT_MS);
        pthread_mutex_lock(&g_lock);
        for (;;) {
            if (g_own_acks[target] != seq0) { acked = 1; break; }
            if (g_running && g_owner >= 0) { taken = 1; break; }
            if (pthread_cond_timedwait(&g_cond, &g_lock, &until) == ETIMEDOUT) {
                acked = g_own_acks[target] != seq0;
                break;
            }
        }
        pthread_mutex_unlock(&g_lock);
        if (acked) {
            fprintf(stdout, "[mix] MICOM acknowledged [%d,%d]%s\n", ch, target,
                    target ? " - car mic routed" : " - mixing closed");
            return 1;
        }
        if (taken) return -1;
    }
    return 0;
}

/* A factory channel holds the voice path and we believe it. g_lock held. */
static int factory_holds(void)
{
    if (g_owner < 0) return 0;
    if (g_ack_alive && !g_ack_alive()) return 0;   /* nobody would tell us when it ends */
    return !(g_owner == g_channel && now_ms() - g_owner_at > SAME_CH_STALE_MS);
}

/* What to send now: 1 open, 0 close, -1 nothing. g_lock held. */
static int next_action(void)
{
    if (g_running && factory_holds()) return -1;
    if (g_owner >= 0 && g_running) {
        fprintf(stdout, "[mix] no longer trusting the record of factory ch 0x%02x\n", g_owner);
        if (g_owner == g_channel && !g_want) g_applied = -1;   /* make sure it is closed */
        g_owner = -1;
    }
    if (g_want == g_failed_target) return -1;
    if (!g_want) return g_applied == 0 ? -1 : 0;
    if (g_applied == 1 && !g_repair_at) return -1;
    if (g_nav_open && g_applied == 1) return -1;           /* our [ch,1] would cut the prompt */
    return now_ms() >= (g_applied == 1 ? g_repair_at : g_open_after) ? 1 : -1;
}

static void *worker(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        int target, ch, ok;
        while ((target = next_action()) < 0 && g_running) {
            struct timespec t;
            if (g_want && g_owner >= 0 && !g_owner_told) {
                g_owner_told = 1;
                fprintf(stdout, "[mix] CarPlay voice waits: factory ch 0x%02x has the voice path\n", g_owner);
            }
            abs_after(&t, g_open_after || g_repair_at ? 50 : 200);
            pthread_cond_timedwait(&g_cond, &g_lock, &t);
        }
        if (target < 0) break;
        ch = g_channel;
        if (target == 0 && g_applied == 1 && g_running && CLOSE_HOLD_MS > 0) {
            struct timespec until;
            abs_after(&until, CLOSE_HOLD_MS);
            while (g_running && g_want == 0 && g_applied == 1 && g_owner < 0)
                if (pthread_cond_timedwait(&g_cond, &g_lock, &until) == ETIMEDOUT) break;
            if (g_running && g_want == 1 && g_applied == 1)
                fprintf(stdout, "[mix] voice resumed within %d ms; mixing ch %d kept open\n", CLOSE_HOLD_MS, ch);
            if ((target = next_action()) != 0) continue;
        }
        if (target) {
            if (g_applied == 1) fprintf(stdout, "[mix] opening mixing ch %d again after a factory interruption\n", ch);
            g_open_after = g_repair_at = 0;
        }
        g_busy = 1;
        pthread_mutex_unlock(&g_lock);
        ok = transition(ch, target);
        pthread_mutex_lock(&g_lock);
        g_busy = 0;
        if (ok > 0) {
            g_failed_target = -2;
        } else if (ok < 0) {
            if (g_applied == 0) unlink(MIC_MIX_MARKER);
            continue;                    /* mic_mix_on_ack() recorded who took it */
        } else {
            g_applied = -1;
            g_failed_target = target;
            g_failures++;
            fprintf(stdout, "[mix] no MICOM ack for [%d,%d] after %d attempts; state UNKNOWN%s\n",
                    ch, target, ATTEMPTS,
                    target ? "" : " (fallback: one factory VR session closes it)");
        }
        /* Without a monitor there is no ack to record the state from. */
        if (ok > 0 && g_ack_alive && !g_ack_alive()) g_applied = target;
    }
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

void mic_mix_configure(int channel) { g_channel = (channel >= 0 && channel <= 31) ? channel : -1; }

int mic_mix_start(int (*ack_source_alive)(void))
{
    if (g_started || g_channel < 0) return 0;
    ensure_bus();
    g_ack_alive = ack_source_alive;
    g_running = 1;
    g_want = 0;
    g_applied = 0;
    g_failed_target = -2;
    g_owner = -1;
    g_nav_open = 0;
    g_open_after = g_repair_at = 0;
    g_out[0] = g_out[1] = 0;
    if (access(MIC_MIX_MARKER, F_OK) == 0) {
        fprintf(stdout, "[mix] previous run left mixing ch %d open; closing it\n", g_channel);
        g_applied = -1;      /* unknown -> the worker sends [ch,0] */
    }
    if (pthread_create(&g_thread, NULL, worker, NULL) != 0) {
        g_running = 0;
        fprintf(stdout, "[mix] cannot start worker; mixing disabled\n");
        return -1;
    }
    g_started = 1;
    fprintf(stdout, "[mix] mixing control armed: channel %d (0x0112)\n", g_channel);
    return 0;
}

void mic_mix_want(int on)
{
    if (!g_started) return;
    pthread_mutex_lock(&g_lock);
    on = on ? 1 : 0;
    if (g_want != on) {
        g_failed_target = -2;   /* a new request gets fresh attempts */
        if (on) {               /* a new voice session: open at once, with a fresh budget */
            g_open_after = 0;
            g_reopen_used = g_nav_used = g_owner_told = 0;
            if (g_owner >= 0 && now_ms() - g_owner_at > OWNER_STALE_MS) {
                fprintf(stdout, "[mix] factory ch 0x%02x has no recent sign of life; ignoring it\n", g_owner);
                g_owner = -1;
            }
        } else g_repair_at = 0;
    }
    g_want = on;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

void mic_mix_stop(void)
{
    if (!g_started) return;
    pthread_mutex_lock(&g_lock);
    if (g_want != 0) g_failed_target = -2;
    g_want = 0;
    g_running = 0;
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
    pthread_join(g_thread, NULL);
    g_started = 0;
    fprintf(stdout, "[mix] stopped: sends=%lu acks=%lu failures=%lu state=%d\n",
            g_sends, g_acks, g_failures, g_applied);
}

/* Our channel was dropped or closed by the factory. g_lock held. */
static void lost(int state)
{
    g_applied = state;
    g_repair_at = 0;
    if (state == 0) unlink(MIC_MIX_MARKER);     /* known closed: nothing for the next start to close */
}

static void reopen_later(const char *why, int ch)
{
    if (!g_want) return;
    if (g_reopen_used >= MAX_REOPENS) {
        g_failed_target = 1;
        fprintf(stdout, "[mix] %s 0x%02x; not opened again in this voice session\n", why, ch);
        return;
    }
    g_reopen_used++;
    g_reopens++;
    if (g_applied == 1) g_repair_at = now_ms() + REOPEN_SETTLE_MS;
    else g_open_after = now_ms() + REOPEN_SETTLE_MS;
    fprintf(stdout, "[mix] %s 0x%02x; CarPlay voice still runs, opening again in %d ms\n", why, ch, REOPEN_SETTLE_MS);
}

static void on_own_channel(int on)
{
    int ours = g_out[on] > 0 && now_ms() - g_sent_at[on] < ECHO_WINDOW_MS;
    g_acks++;
    if (!ours) g_out[on] = 0;
    if (ours) {
        g_out[on]--;
        g_own_acks[on]++;
        if (on && g_owner >= 0 && kind_of(g_owner) == K_REPLACES) {
            fprintf(stdout, "[mix] our open crossed factory ch 0x%02x and replaced it\n", g_owner);
            g_owner = -1;
        }
        if (g_applied == -1 && !g_busy) g_failed_target = -2;   /* late ack: act on the real state */
        g_applied = on;
        if (on) mark_open(); else unlink(MIC_MIX_MARKER);
    } else if (on) {
        fprintf(stdout, "[mix] factory opened mixing ch %d itself (factory voice)\n", g_channel);
        g_owner = g_channel;
        g_owner_at = now_ms();
        g_owner_told = 0;
        lost(0);
    } else {
        int theirs = g_owner == g_channel;
        int had = g_applied == 1;
        if (theirs) g_owner = -1;
        lost(had ? -1 : 0);          /* -1: one more close goes out when voice ends */
        if (had) fprintf(stdout, "[mix] factory closed mixing ch %d\n", g_channel);
        reopen_later("factory closed ch", g_channel);
    }
}

static void on_factory_channel(int ch, int on)
{
    int kind = kind_of(ch);
    if (kind == K_NAV) {
        if (on) { g_nav_open |= nav_bit(ch); return; }
        g_nav_open &= ~nav_bit(ch);
        /* Its close mutes the input that CarPlay voice plays on; the mic stays open. */
        if (g_applied == 1 && g_want && g_owner < 0 && g_nav_used < MAX_NAV_REPAIRS) {
            g_nav_used++;
            g_repair_at = now_ms() + NAV_SETTLE_MS;
        }
        return;
    }
    if (kind == K_IGNORED) return;
    if (on) {
        if (kind == K_REPLACES) lost(0);
        g_owner = ch;
        g_owner_at = now_ms();
        g_owner_told = 0;
        fprintf(stdout, "[mix] factory ch 0x%02x took the voice path%s\n", ch,
                g_want ? " during CarPlay voice" : "");
        return;
    }
    if (g_owner >= 0 && owner_survives(g_owner, ch)) return;
    g_owner = -1;
    if (kind == K_REPLACES) lost(0);
    reopen_later("factory released ch", ch);
}

void mic_mix_on_ack(int channel, int on)
{
    on = on ? 1 : 0;
    pthread_mutex_lock(&g_lock);
    if (g_started) {
        if (channel == g_channel) on_own_channel(on);
        else on_factory_channel(channel, on);
    }
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

int mic_mix_channel(void) { return g_channel; }
int mic_mix_applied(void) { int v; pthread_mutex_lock(&g_lock); v = g_applied; pthread_mutex_unlock(&g_lock); return v; }
unsigned long mic_mix_sends(void) { return g_sends; }
unsigned long mic_mix_acks(void) { return g_acks; }
unsigned long mic_mix_failures(void) { return g_failures; }
unsigned long mic_mix_reopens(void) { return g_reopens; }
int mic_mix_factory_owner(void) { int v; pthread_mutex_lock(&g_lock); v = g_started ? g_owner : -1; pthread_mutex_unlock(&g_lock); return v; }
int mic_mix_close_mutes_main(int channel) { return kind_of(channel) != K_NAV; }
