/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * audio_route.c — Genesis amplifier input selection for CarPlay.
 *
 * Sends the verified MICOM request and watches LgeDBus_AudioMainCHCtrl for the
 * acknowledgement. Uses the HU's own dbus-send / dbus-monitor (no libdbus dev
 * headers exist on the target rootfs).
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "audio_route.h"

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

#define MICOM_SERVICE "com.lge.car.micom"
#define MONITOR_TMP   "/tmp/genesis_carplay_route_mon.txt"

static pthread_t       g_mon_thread;
static int             g_mon_started = 0;
static volatile int    g_running = 0;
static volatile int    g_monitor_alive = 0;
static volatile int    g_channel = -1;      /* last channel seen on the signal  */
static volatile int    g_baseline = -1;     /* what to restore to               */
static volatile int    g_last_other = -1;   /* last non-CarPlay source observed */
static volatile int    g_holding = 0;       /* we selected a channel            */
static int             g_mon_pid = -1;
static FILE           *g_mon_stdout = NULL;
static pthread_mutex_t g_observation_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned long g_factory_seq;
static int g_factory_channel = -1;
static int hexval(char c);
static void (*g_mix_hook)(int channel, int on) = NULL;

void audio_route_set_mix_hook(void (*hook)(int channel, int on)) { g_mix_hook = hook; }

/* Every standalone two-hex-digit token in line, appended to v (up to max). */
static int collect_hex(const char *line, int *v, int n, int max)
{
    const char *p = line;
    while (*p && n < max) {
        int hi, lo;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        hi = hexval(p[0]);
        lo = p[0] ? hexval(p[1]) : -1;
        if (hi >= 0 && lo >= 0 && (p[2] == 0 || p[2] == ' ' || p[2] == '\t' || p[2] == '\n' || p[2] == '\r')) {
            v[n++] = (hi << 4) | lo;
            p += 2;
        } else {
            while (*p && *p != ' ' && *p != '\t') p++;
        }
    }
    return n;
}

static void msleep(long ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* The CarPlay frontend may be started without the GUI session environment; find
 * DBUS_SESSION_BUS_ADDRESS from any running factory process if it is missing. */
static void ensure_session_bus_env(void)
{
    if (getenv("DBUS_SESSION_BUS_ADDRESS")) return;

    FILE *p = popen("sh -c 'for f in /proc/[0-9]*/environ; do "
                    "tr \"\\0\" \"\\n\" < $f 2>/dev/null | "
                    "grep -m1 ^DBUS_SESSION_BUS_ADDRESS= && break; done'", "r");
    if (p) {
        char buf[512];
        if (fgets(buf, sizeof(buf), p)) {
            size_t n = strlen(buf);
            while (n && (buf[n-1] == '\n' || buf[n-1] == '\r')) buf[--n] = 0;
            if (n > 20) {
                setenv("DBUS_SESSION_BUS_ADDRESS", buf + strlen("DBUS_SESSION_BUS_ADDRESS="), 1);
                fprintf(stdout, "[route] discovered session bus: %s\n",
                        getenv("DBUS_SESSION_BUS_ADDRESS"));
            }
        }
        pclose(p);
    }
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Parse one dbus-monitor line: returns the channel byte if this line carries it.
 *
 * dbus-monitor renders an "ay" body as a wrapper line followed by hex pairs:
 *      array of bytes [
 *         41 00
 *      ]
 * The wrapper must NOT be parsed: "array of bytes [" starts with 'a', so a
 * plain sscanf("%x") silently yields 0x0a and the real acknowledgement is never
 * recognised. Accept a token only when it is exactly two hex digits. */
static int parse_hex_bytes(const char *line, int *first)
{
    const char *p = line;
    int hi, lo;

    while (*p == ' ' || *p == '\t') p++;
    hi = hexval(p[0]);
    lo = hexval(p[1]);
    if (hi < 0 || lo < 0) return 0;
    /* the byte must stand alone - reject words like "array", "byte", "[" */
    if (p[2] != '\0' && p[2] != ' ' && p[2] != '\t' && p[2] != '\n' && p[2] != '\r')
        return 0;
    *first = (hi << 4) | lo;
    return 1;
}

static void *monitor_thread(void *arg)
{
    char line[1024];
    int in_signal = 0, in_mix = 0, mix_n = 0, mix_v[2];
    (void)arg;

    while (g_running && g_mon_stdout && fgets(line, sizeof(line), g_mon_stdout)) {
        if (!g_running) break;

        /* 0x8112 Audio Mixing CH. Control reply: "array of bytes [ ch on ]". */
        if (strstr(line, "LgeDBus_AudioMixCHCtrl")) {
            in_mix = 1; mix_n = 0; in_signal = 0;
            continue;
        }
        /* A reply cut short before its two bytes ends at the next message header. That
         * header line is NOT consumed here: it falls through so a main-channel signal that
         * follows a truncated mixing reply is still parsed. */
        if (in_mix && (strstr(line, "signal ") || strstr(line, "method call ") ||
                       strstr(line, "method return ") || strstr(line, "error "))) {
            fprintf(stdout, "[route] MICOM mixing reply truncated (%d byte(s)) - ignored\n", mix_n);
            in_mix = 0;
        }
        if (in_mix) {
            mix_n = collect_hex(line, mix_v, mix_n, 2);
            if (mix_n == 2) {
                fprintf(stdout, "[route] MICOM mixing ch %d -> %d\n", mix_v[0], mix_v[1]);
                if (g_mix_hook) g_mix_hook(mix_v[0], mix_v[1]);
                in_mix = 0;
            } else if (strchr(line, ']')) {
                in_mix = 0;
            }
            fflush(stdout);
            continue;
        }

        if (strstr(line, "LgeDBus_AudioMainCHCtrl")) {
            in_signal = 1;
            continue;
        }
        if (in_signal) {
            int ch = 0;
            if (parse_hex_bytes(line, &ch)) {
                g_channel = ch;
                /* Remember any source the factory UI selects that is not ours.
                 * If the user switches to radio while CarPlay runs, that is the
                 * source to go back to when CarPlay ends - learned from the
                 * hardware rather than assumed. */
                if (ch != AUDIO_ROUTE_IPOD_SPDIF) {
                    g_last_other = ch;
                    pthread_mutex_lock(&g_observation_lock);
                    g_factory_channel = ch;
                    ++g_factory_seq;
                    pthread_mutex_unlock(&g_observation_lock);
                }
                fprintf(stdout, "[route] MICOM main channel -> 0x%02x\n", ch);
                in_signal = 0;
            } else if (strstr(line, "signal ")) {
                in_signal = 0;   /* next message without payload */
            }
        }
        fflush(stdout);
    }
    g_monitor_alive = 0;
    return NULL;
}

static pid_t spawn_monitor(FILE **out)
{
    int fds[2];
    pid_t pid;

    if (pipe(fds) != 0) return -1;
    pid = fork();
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        execlp("dbus-monitor", "dbus-monitor", "--session", (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    if (pid < 0) { close(fds[0]); return -1; }
    if (out) {
        *out = fdopen(fds[0], "r");
        if (!*out) close(fds[0]);
    } else close(fds[0]);
    return pid;
}

int audio_route_init(void)
{
    ensure_session_bus_env();

    g_running = 1;
    g_mon_pid = spawn_monitor(&g_mon_stdout);
    if (g_mon_pid < 0 || !g_mon_stdout) {
        fprintf(stdout, "[route] cannot start dbus-monitor\n");
        g_running = 0;
        audio_route_shutdown();
        return -1;
    }
    g_monitor_alive = 1;
    if (pthread_create(&g_mon_thread, NULL, monitor_thread, NULL) != 0) {
        fprintf(stdout, "[route] cannot start monitor thread\n");
        g_running = 0;
        g_monitor_alive = 0;
        audio_route_shutdown();
        return -1;
    }
    g_mon_started = 1;
    fprintf(stdout, "[route] monitoring MICOM main-channel signal (pid %d)\n", (int)g_mon_pid);
    return 0;
}

/* send the verified ProcessAudioControlMessage(0x110, channel, 0) */
static int send_channel(int channel)
{
    pid_t pid;
    char chanarg[24];
    char *argv[10];

    snprintf(chanarg, sizeof(chanarg), "int32:%d", channel);

    argv[0] = (char *)"dbus-send";
    argv[1] = (char *)"--session";
    argv[2] = (char *)"--type=method_call";
    argv[3] = (char *)"--dest=" MICOM_SERVICE;
    argv[4] = (char *)"/";
    argv[5] = (char *)"com.lge.car.micom.audioif.ProcessAudioControlMessage";
    argv[6] = (char *)"int32:272";
    argv[7] = chanarg;
    argv[8] = (char *)"int32:0";
    argv[9] = NULL;

    pid = fork();
    if (pid == 0) {
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, STDOUT_FILENO); }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (pid < 0) return -1;
    {
        int st = 0;
        waitpid(pid, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            fprintf(stdout, "[route] dbus-send failed (rc=%d)\n", WEXITSTATUS(st));
            return -1;
        }
    }
    return 0;
}

int audio_route_acquire(int channel, int timeout_ms)
{
    int waited = 0;

    /* remember what to go back to (only if it is not already our target) */
    if (g_channel >= 0 && g_channel != channel && !g_holding)
        g_baseline = g_channel;

    fprintf(stdout, "[route] selecting amp channel 0x%02x (baseline 0x%02x)\n",
            channel, g_baseline);
    if (send_channel(channel) != 0) return -1;
    g_holding = 1;

    /* Wait for the MICOM acknowledgement. The audio is already audible as soon
     * as the request is accepted, so a missing signal must NOT be treated as a
     * failure: retrying would re-write the user's input selection every few
     * seconds and fight the factory UI. We therefore select once per session,
     * report whether the acknowledgement was seen, and hold. */
    while (waited < timeout_ms) {
        if (g_channel == channel) {
            fprintf(stdout, "[route] amp channel acknowledged: 0x%02x\n", g_channel);
            return 0;
        }
        msleep(100);
        waited += 100;
    }
    fprintf(stdout, "[route] amp channel 0x%02x selected; no ack signal within %dms "
                    "(last=0x%02x) - holding anyway, not re-sending\n",
            channel, timeout_ms, g_channel);
    return 0;
}

int audio_route_release(void)
{
    int base;
    if (!g_holding) return 0;
    base = g_baseline;
    g_holding = 0;
    if (base < 0) base = g_last_other;    /* learned from the factory UI, if seen */
    if (base < 0) {
        fprintf(stdout, "[route] no prior channel observed - leaving amp input as-is "
                        "(factory RADIO button is the manual fallback)\n");
        return 0;
    }
    fprintf(stdout, "[route] restoring amp channel 0x%02x\n", base);
    return send_channel(base);
}

void audio_route_shutdown(void)
{
    if (!g_running && g_mon_pid <= 0 && !g_mon_stdout) return;
    g_running = 0;
    /* Terminate the producer BEFORE joining the fgets reader. Closing its FILE
     * from another thread can wait for the stdio lock and hang shutdown. */
    if (g_mon_pid > 0) {
        int st = 0;
        kill(g_mon_pid, SIGTERM);
        waitpid(g_mon_pid, &st, 0);
        g_mon_pid = -1;
    }
    if (g_mon_started) {
        pthread_join(g_mon_thread, NULL);
        g_mon_started = 0;
    }
    if (g_mon_stdout) { fclose(g_mon_stdout); g_mon_stdout = NULL; }
}

int audio_route_current(void)  { return g_channel; }
int audio_route_baseline(void) { return g_baseline; }

void audio_route_factory_observation(int *channel, unsigned long *seq)
{
    pthread_mutex_lock(&g_observation_lock);
    *channel = g_factory_channel;
    *seq = g_factory_seq;
    pthread_mutex_unlock(&g_observation_lock);
}
void audio_route_forget(void)
{
    g_holding = 0;
    g_baseline = -1;
}
int audio_route_monitor_alive(void) { return g_monitor_alive; }
