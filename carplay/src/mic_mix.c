/*
 * mic_mix.c — MICOM mixing channel open/close around CarPlay voice. See mic_mix.h.
 *
 * Bounded by construction: each dbus-send child is killed after SEND_TIMEOUT_MS,
 * each transition is tried at most ATTEMPTS times, and a transition that never
 * acknowledges is not retried until the caller asks for something different.
 * The factory is never fought: an acknowledgement that disagrees with what we
 * want (e.g. factory VR ending) is logged, not re-asserted.
 *
 * A close [ch,0] waits CLOSE_HOLD_MS first, and is dropped if
 * voice asks for mixing again inside that time. CarPlay restarts a call's audio as
 * PHONECALL_STOP, OUTPUT_STOP, INPUT_CONFIG, PHONECALL_START in quick succession; without the
 * hold the worker sent [1,0] then [1,1] and the car mic was cut for about a second.
 * mic_mix_stop() (unplug, session end, exit) still closes at once.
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

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cond = PTHREAD_COND_INITIALIZER;
static pthread_t g_thread;
static int g_started = 0, g_running = 0;
static int g_channel = -1;
static int g_want = 0, g_applied = 0, g_failed_target = -2;
static int g_ack_ch = -1, g_ack_on = -1;
static unsigned long g_ack_seq = 0;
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

/* Called without g_lock. Returns 1 when the MICOM acknowledged [ch, target]. */
static int transition(int ch, int target)
{
    int attempt;
    int confirmable = !g_ack_alive || g_ack_alive();

    if (target) {
        int fd = open(MIC_MIX_MARKER, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);   /* a crashed run is closed by the next start */
    }
    for (attempt = 1; attempt <= ATTEMPTS; attempt++) {
        unsigned long seq0;
        int rc, acked = 0;
        struct timespec until;

        pthread_mutex_lock(&g_lock);
        seq0 = g_ack_seq;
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
            if (g_ack_seq != seq0 && g_ack_ch == ch && g_ack_on == target) { acked = 1; break; }
            if (pthread_cond_timedwait(&g_cond, &g_lock, &until) == ETIMEDOUT) {
                acked = g_ack_seq != seq0 && g_ack_ch == ch && g_ack_on == target;
                break;
            }
        }
        pthread_mutex_unlock(&g_lock);
        if (acked) {
            if (!target) unlink(MIC_MIX_MARKER);
            fprintf(stdout, "[mix] MICOM acknowledged [%d,%d]%s\n", ch, target,
                    target ? " - car mic routed" : " - mixing closed");
            return 1;
        }
    }
    return 0;
}

static void *worker(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&g_lock);
    for (;;) {
        int target, ch, ok;
        while (g_running && (g_want == g_applied || g_want == g_failed_target)) {
            struct timespec t;
            abs_after(&t, 200);
            pthread_cond_timedwait(&g_cond, &g_lock, &t);
        }
        if (!g_running && (g_want == g_applied || g_want == g_failed_target)) break;
        target = g_want;
        ch = g_channel;
        if (target == 0 && g_applied == 1 && g_running && CLOSE_HOLD_MS > 0) {
            struct timespec until;
            abs_after(&until, CLOSE_HOLD_MS);
            while (g_running && g_want == 0)
                if (pthread_cond_timedwait(&g_cond, &g_lock, &until) == ETIMEDOUT) break;
            if (g_running && g_want == 1) {
                fprintf(stdout, "[mix] voice resumed within %d ms; mixing ch %d kept open\n", CLOSE_HOLD_MS, ch);
                continue;
            }
            target = g_want;
        }
        pthread_mutex_unlock(&g_lock);
        ok = transition(ch, target);
        pthread_mutex_lock(&g_lock);
        if (ok) {
            g_applied = target;
            g_failed_target = -2;
        } else {
            g_applied = -1;
            g_failed_target = target;
            g_failures++;
            fprintf(stdout, "[mix] no MICOM ack for [%d,%d] after %d attempts; state UNKNOWN%s\n",
                    ch, target, ATTEMPTS,
                    target ? "" : " (fallback: one factory VR session closes it)");
        }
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
    if (g_want != on) g_failed_target = -2;   /* a new request gets fresh attempts */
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

void mic_mix_on_ack(int channel, int on)
{
    pthread_mutex_lock(&g_lock);
    g_ack_ch = channel;
    g_ack_on = on ? 1 : 0;
    g_ack_seq++;
    if (channel == g_channel) {
        g_acks++;
        if (g_started && g_applied != -1 && g_ack_on != g_applied && g_ack_on != g_want)
            fprintf(stdout, "[mix] factory changed mixing ch %d to %d (not re-asserted)\n", channel, g_ack_on);
    }
    pthread_cond_broadcast(&g_cond);
    pthread_mutex_unlock(&g_lock);
}

int mic_mix_channel(void) { return g_channel; }
int mic_mix_applied(void) { int v; pthread_mutex_lock(&g_lock); v = g_applied; pthread_mutex_unlock(&g_lock); return v; }
unsigned long mic_mix_sends(void) { return g_sends; }
unsigned long mic_mix_acks(void) { return g_acks; }
unsigned long mic_mix_failures(void) { return g_failures; }
