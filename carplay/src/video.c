/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * video.c — Genesis CarPlay video sink.
 *
 * The factory decoder (MixVideoDecoderH264 → MixVideoSink) is driven through the
 * HU's own gst-launch-0.10, because the target rootfs ships no GStreamer/glib
 * development headers (runtime libraries only). The data path is identical to
 * the documented pipeline:
 *
 *     CPC200 H.264 Annex-B -> fdsrc -> h264parse -> MixVideoDecoderH264
 *                          -> MixVideoSink(WID of our X11 overlay)
 *
 * Two important behaviours:
 *
 *  1. LAZY DISPLAY. Nothing is shown until a genuinely decodable stream exists.
 *     The factory UI stays on screen while we wait for the phone, so the HU is
 *     never covered by a black window.
 *
 *  2. CLEAN STREAM BOUNDARY. h264parse can only fixate caps (and let the
 *     pipeline leave PREROLLING) once it has seen SPS/PPS. The CPC200 emits
 *     SPS/PPS/IDR only at stream start, so frames are suppressed until the first
 *     SPS arrives; the decoder is then handed the stream from that boundary.
 *
 * A bounded ring buffer + writer thread decouple the USB/session thread from the
 * pipe, so the session can never be stalled by the video path.
 */
#define _POSIX_C_SOURCE 200809L

#include "video.h"
#include "ringbuf.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define VIDEO_QUEUE_BYTES (4u * 1024u * 1024u)   /* ~4 MB ≈ 2 s of video */
#ifndef GST_LOG_PATH
#define GST_LOG_PATH "/tmp/genesis_carplay_gst.log"
#endif

static ringbuf_t  g_rb;
/* Serializes pipeline ownership across the session thread and the UI thread.
 * The writer takes a dup of the pipe under this lock, then writes unlocked so
 * a blocked decoder can still be killed by video_pause(). */
static pthread_mutex_t g_video_lock = PTHREAD_MUTEX_INITIALIZER;
static int        g_rb_ready = 0;
static pthread_t  g_writer;
static int        g_writer_started = 0;
static int        g_pipe_fd = -1;
static pid_t      g_pid = -1;
static pid_t      g_retired_pids[64];
static unsigned   g_retired_count = 0;
static volatile sig_atomic_t g_running = 0;
static unsigned long g_frames = 0, g_bytes = 0;

/* display */
static video_window_fn g_window_fn = NULL;
static void           *g_window_user = NULL;
static Window          g_wid = 0;
static int             g_pipeline_started = 0;
/* While CarPlay is hidden the decoder MUST be down: MixVideoSink drives a
 * hardware overlay plane, and on this EMGD setup the parked window keeps that
 * plane covering the screen - painting a black box over anything we draw on top
 * of the factory UI (proved by killing gst-launch: the return tile reappeared). */
static int             g_paused = 0;
/* Wall-clock of the last frame actually handed to the decoder. Lets the UI layer
 * tell "video is coming" from "the decoder is dead", which is the difference
 * between a working CarPlay window and a black rectangle over the factory UI. */
static double          g_last_frame_t = 0;
/* Instrumentation for the "CarPlay frozen with a live pipeline" investigation.
 * Three counters split the possible causes apart, because silent drops made them
 * indistinguishable: is the dongle still sending, is our SPS gate stuck, or is our
 * own pause gate eating everything? */
static unsigned long   g_drop_paused = 0;   /* eaten by the g_paused gate */
static unsigned long   g_pipe_write_failures = 0;
static char            g_pipe_errors[8][128];

/* stream state */
static int             g_saw_sps = 0;
static unsigned long   g_skipped = 0;
static unsigned long   g_nal[32];
static int             g_nal_logged[32];

/* gst-launch may exit just after a pause. Reap it on later UI ticks without
 * blocking the camera/HOME path while waiting for process teardown. */
static void reap_retired_locked(void)
{
    unsigned i = 0;
    while (i < g_retired_count) {
        int st;
        pid_t r = waitpid(g_retired_pids[i], &st, WNOHANG);
        if (r == g_retired_pids[i] || r < 0) {
            g_retired_pids[i] = g_retired_pids[--g_retired_count];
        } else {
            i++;
        }
    }
}

static void retire_child_locked(pid_t pid)
{
    reap_retired_locked();
    if (g_retired_count < sizeof(g_retired_pids) / sizeof(g_retired_pids[0]))
        g_retired_pids[g_retired_count++] = pid;
    else
        fprintf(stdout, "[video] retired child tracking full (pid=%d)\n", (int)pid);
}

static void count_nals(const unsigned char *p, unsigned int len)
{
    unsigned int i;
    for (i = 0; i + 3 < len; i++) {
        int sc = 0;
        if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 1) sc = 3;
        else if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 0 && p[i+3] == 1) sc = 4;
        if (sc) {
            unsigned char nt = p[i+sc] & 0x1f;
            if (nt < 32) {
                g_nal[nt]++;
                if (nt != 1 && !g_nal_logged[nt]) {
                    g_nal_logged[nt] = 1;
                    fprintf(stdout, "[video] NAL type %u first seen (after %lu frames)\n",
                            (unsigned)nt, g_frames + g_skipped);
                }
            }
            i += (unsigned)sc;
        }
    }
}

static int has_nal(const unsigned char *p, unsigned int len, int want)
{
    unsigned int i;
    for (i = 0; i + 3 < len; i++) {
        int sc = 0;
        if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 1) sc = 3;
        else if (p[i] == 0 && p[i+1] == 0 && p[i+2] == 0 && p[i+3] == 1) sc = 4;
        if (sc) {
            if ((p[i+sc] & 0x1f) == want) return 1;
            i += (unsigned)sc;
        }
    }
    return 0;
}

static void *writer_thread(void *arg)
{
    unsigned char tmp[64 * 1024];
    (void)arg;
    for (;;) {
        size_t n;
        int fd;
        /* Take bytes and their destination in one critical section. Pause can
         * never move an old chunk into a newly created decoder pipe. */
        pthread_mutex_lock(&g_video_lock);
        if (!g_running) { pthread_mutex_unlock(&g_video_lock); break; }
        n = rb_try_read(&g_rb, tmp, sizeof(tmp));
        fd = n && g_pipe_fd >= 0 ? dup(g_pipe_fd) : -1;
        pthread_mutex_unlock(&g_video_lock);
        if (!n) {
            struct timespec idle = {0, 10000000L};
            nanosleep(&idle, NULL);
            continue;
        }
        if (fd < 0) continue;                   /* paused: decoder is down */
        size_t off = 0;
        while (off < n) {
            ssize_t w = write(fd, tmp + off, n - off);
            if (w <= 0) {
                int e = errno;
                fprintf(stdout, "[video] pipe write failed (%d) - dropping %u bytes\n",
                        (int)w, (unsigned)(n - off));
                pthread_mutex_lock(&g_video_lock);
                snprintf(g_pipe_errors[g_pipe_write_failures % 8],
                         sizeof(g_pipe_errors[0]), "time=%ld result=%d errno=%d bytes=%u",
                         (long)time(NULL), (int)w, e, (unsigned)(n - off));
                g_pipe_write_failures++;
                pthread_mutex_unlock(&g_video_lock);
                off = n;
                break;
            }
            off += (size_t)w;
        }
        close(fd);
    }
    return NULL;
}

/* spawn the factory pipeline rendering into g_wid */
static int start_pipeline(void)
{
    int fds[2];
    char widarg[64];

    if (pipe(fds) != 0) return -1;

    g_pid = fork();
    if (g_pid < 0) { close(fds[0]); close(fds[1]); return -1; }

    if (g_pid == 0) {
        int logfd;
        dup2(fds[0], STDIN_FILENO);
        close(fds[0]);
        close(fds[1]);
        logfd = open(GST_LOG_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
        if (logfd >= 0) { dup2(logfd, STDOUT_FILENO); dup2(logfd, STDERR_FILENO); }
        snprintf(widarg, sizeof(widarg), "WID=%lu", (unsigned long)g_wid);
        execlp("gst-launch-0.10", "gst-launch-0.10",
               "fdsrc", "fd=0",
               "!", "h264parse",
               "!", "MixVideoDecoderH264",
               "!", "MixVideoSink", widarg,
               (char *)NULL);
        _exit(127);
    }

    close(fds[0]);
    g_pipe_fd = fds[1];
    /* ONE writer thread for the lifetime of the app. It follows g_pipe_fd, so a
     * pause/resume cycle must not spawn another one: a second writer would read
     * the same ring buffer and interleave its writes into the new pipe, which
     * corrupts the H.264 stream and freezes the picture. */
    if (!g_writer_started) {
        if (pthread_create(&g_writer, NULL, writer_thread, NULL) != 0) {
            close(g_pipe_fd);
            g_pipe_fd = -1;
            kill(g_pid, SIGTERM);
            retire_child_locked(g_pid);
            g_pid = -1;
            return -1;
        }
        g_writer_started = 1;
    }

    fprintf(stdout, "[video] gst-launch-0.10 pid=%d WID=%lu (log %s)\n",
            (int)g_pid, (unsigned long)g_wid, GST_LOG_PATH);
    return 0;
}

int video_start(video_window_fn window_fn, void *user)
{
    pthread_mutex_lock(&g_video_lock);
    if (g_rb_ready) { pthread_mutex_unlock(&g_video_lock); return -1; }
    unlink(GST_LOG_PATH);          /* never read a stale pipeline state */
    if (rb_init(&g_rb, VIDEO_QUEUE_BYTES) != 0) {
        pthread_mutex_unlock(&g_video_lock);
        return -1;
    }
    g_rb_ready = 1;
    g_running = 1;
    g_window_fn = window_fn;
    g_window_user = user;
    fprintf(stdout, "[video] armed - factory UI stays visible until a decodable stream arrives\n");
    pthread_mutex_unlock(&g_video_lock);
    return 0;
}

void video_push(const unsigned char *h264, unsigned int len)
{
    pthread_mutex_lock(&g_video_lock);
    if (!g_rb_ready || len == 0) goto out;
    /* Hidden: drop frames outright. Falling through would let the "first clean
     * boundary" branch restart the pipeline (and its overlay) while the native
     * UI is supposed to be on screen. */
    if (g_paused) { g_drop_paused++; goto out; }

    count_nals(h264, len);

    if (!g_saw_sps) {
        if (!has_nal(h264, len, 7)) {      /* 7 = SPS */
            g_skipped++;
            goto out;                      /* hold off until a clean boundary */
        }
        g_saw_sps = 1;
        g_skipped = 0;

        /* first clean boundary: bring up the display now */
        if (!g_pipeline_started) {
            g_wid = g_window_fn ? g_window_fn(g_window_user) : 0;
            if (!g_wid) {
                fprintf(stdout, "[video] no X11 window - not starting pipeline\n");
                goto out;
            }
            if (start_pipeline() != 0) {
                fprintf(stdout, "[video] failed to start factory pipeline\n");
                g_saw_sps = 0;
                goto out;
            }
            g_pipeline_started = 1;
        }
        fprintf(stdout, "[video] clean stream boundary reached - feeding decoder\n");
    }

    g_frames++;
    g_bytes += len;
    { struct timespec ts;
      clock_gettime(CLOCK_MONOTONIC, &ts);
      g_last_frame_t = ts.tv_sec + ts.tv_nsec / 1e9;
    }
    rb_write_record(&g_rb, h264, len);   /* drops (never blocks) when full */
out:
    pthread_mutex_unlock(&g_video_lock);
}

/* Release the decoder and its overlay plane while CarPlay is hidden. */
void video_pause(void)
{
    pthread_mutex_lock(&g_video_lock);
    g_paused = 1;
    g_saw_sps = 0;
    g_skipped = 0;
    if (g_pipeline_started) {
        g_pipeline_started = 0;
        if (g_pid > 0) {
            kill(g_pid, SIGTERM);
            retire_child_locked(g_pid);
            g_pid = -1;
        }
        if (g_pipe_fd >= 0) { close(g_pipe_fd); g_pipe_fd = -1; }
    }
    if (g_rb_ready) rb_reset(&g_rb);
    fprintf(stdout, "[video] decoder paused - overlay plane released\n");
    pthread_mutex_unlock(&g_video_lock);
}

/* Bring it back: the window already exists, so the next clean stream boundary
 * restarts the pipeline against the same WID. */
void video_resume(void)
{
    pthread_mutex_lock(&g_video_lock);
    if (!g_paused) { pthread_mutex_unlock(&g_video_lock); return; }
    g_paused = 0;
    g_saw_sps = 0;
    g_skipped = 0;
    if (g_rb_ready) rb_reset(&g_rb);
    fprintf(stdout, "[video] decoder resumed - waiting for a clean boundary\n");
    pthread_mutex_unlock(&g_video_lock);
}

int video_paused(void) { int v; pthread_mutex_lock(&g_video_lock); v = g_paused; pthread_mutex_unlock(&g_video_lock); return v; }
unsigned long video_dropped_paused(void) { unsigned long v; pthread_mutex_lock(&g_video_lock); v = g_drop_paused; pthread_mutex_unlock(&g_video_lock); return v; }

/* Seconds since the last frame was fed to the decoder; -1 if never. */
double video_last_frame_age(void)
{
    double t;
    struct timespec ts;
    pthread_mutex_lock(&g_video_lock);
    t = g_last_frame_t;
    pthread_mutex_unlock(&g_video_lock);
    if (t == 0) return -1.0;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9 - t;
}

/* Re-acquire from the next SPS (used when the CPC200 stream restarts). */
void video_reset_stream(void)
{
    pthread_mutex_lock(&g_video_lock);
    g_saw_sps = 0;
    g_skipped = 0;
    if (g_rb_ready) rb_reset(&g_rb);
    pthread_mutex_unlock(&g_video_lock);
}

void video_stop(void)
{
    pthread_mutex_lock(&g_video_lock);
    if (!g_rb_ready) { pthread_mutex_unlock(&g_video_lock); return; }
    g_running = 0;
    rb_stop(&g_rb);
    /* Stop the child first: this also unblocks a writer stuck in write(). */
    if (g_pid > 0) kill(g_pid, SIGTERM);
    if (g_pipe_fd >= 0) { close(g_pipe_fd); g_pipe_fd = -1; }
    pthread_mutex_unlock(&g_video_lock);
    if (g_writer_started) { pthread_join(g_writer, NULL); g_writer_started = 0; }
    pthread_mutex_lock(&g_video_lock);
    if (g_pid > 0) {
        int st = 0;
        waitpid(g_pid, &st, 0);
        g_pid = -1;
    }
    rb_free(&g_rb);
    g_rb_ready = 0;
    g_pipeline_started = 0;
    reap_retired_locked();
    pthread_mutex_unlock(&g_video_lock);
}

unsigned long video_frames(void)  { unsigned long v; pthread_mutex_lock(&g_video_lock); v = g_frames; pthread_mutex_unlock(&g_video_lock); return v; }
unsigned long video_bytes(void)   { unsigned long v; pthread_mutex_lock(&g_video_lock); v = g_bytes; pthread_mutex_unlock(&g_video_lock); return v; }
unsigned long video_dropped(void) { unsigned long v = 0; pthread_mutex_lock(&g_video_lock); if (g_rb_ready) { pthread_mutex_lock(&g_rb.m); v = g_rb.dropped; pthread_mutex_unlock(&g_rb.m); } pthread_mutex_unlock(&g_video_lock); return v; }
unsigned long video_skipped(void) { unsigned long v; pthread_mutex_lock(&g_video_lock); v = g_skipped; pthread_mutex_unlock(&g_video_lock); return v; }
unsigned long video_nal_count(int t) { unsigned long v = 0; pthread_mutex_lock(&g_video_lock); if (t >= 0 && t < 32) v = g_nal[t]; pthread_mutex_unlock(&g_video_lock); return v; }
Window video_window(void) { Window v; pthread_mutex_lock(&g_video_lock); v = g_wid; pthread_mutex_unlock(&g_video_lock); return v; }

/* 1 while resumed but not yet started: no decoder process exists because the
 * stream has not reached an SPS, not because one died. */
int video_boundary_wait(void)
{
    int wait;
    pthread_mutex_lock(&g_video_lock);
    wait = g_running && !g_paused && !g_pipeline_started;
    pthread_mutex_unlock(&g_video_lock);
    return wait;
}

int video_alive(void)
{
    int st = 0;
    int alive;
    pthread_mutex_lock(&g_video_lock);
    reap_retired_locked();
    alive = g_pid > 0;
    if (alive && waitpid(g_pid, &st, WNOHANG) == g_pid) {
        g_pid = -1;
        alive = 0;
    }
    pthread_mutex_unlock(&g_video_lock);
    return alive;
}

/* The factory gst-launch prints state changes to its log; "PLAYING" means it got
 * codec data and is actually rendering (otherwise it stalls in PREROLLING). */
int video_playing(void)
{
    char buf[8192];
    size_t n;
    FILE *f;
    pthread_mutex_lock(&g_video_lock);
    int started = g_pipeline_started;
    pthread_mutex_unlock(&g_video_lock);
    if (!started) return 0;                  /* nothing started yet */
    f = fopen(GST_LOG_PATH, "r");
    if (!f) return 0;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, "PLAYING") != NULL;
}

unsigned long video_pipe_write_failures(void)
{
    unsigned long v;
    pthread_mutex_lock(&g_video_lock);
    v = g_pipe_write_failures;
    pthread_mutex_unlock(&g_video_lock);
    return v;
}

void video_snapshot(FILE *out)
{
    unsigned long i, first, failures, fed, skipped, drop_paused;
    int pipe_fd, pipeline_started, paused, saw_sps;
    pid_t pid;
    char errors[8][128];
    pthread_mutex_lock(&g_video_lock);
    pid = g_pid;
    pipe_fd = g_pipe_fd;
    pipeline_started = g_pipeline_started;
    paused = g_paused;
    saw_sps = g_saw_sps;
    fed = g_frames;
    skipped = g_skipped;
    drop_paused = g_drop_paused;
    failures = g_pipe_write_failures;
    memcpy(errors, g_pipe_errors, sizeof(errors));
    pthread_mutex_unlock(&g_video_lock);
    fprintf(out, "gst_pid=%d pipe_fd=%d pipeline_started=%d paused=%d "
                 "saw_sps=%d fed=%lu skipped=%lu drop_paused=%lu "
                 "pipe_write_failures=%lu\n",
            (int)pid, pipe_fd, pipeline_started, paused,
            saw_sps, fed, skipped, drop_paused, failures);
    first = failures > 8 ? failures - 8 : 0;
    for (i = first; i < failures; i++)
        fprintf(out, "pipe_error[%lu]=%s\n", i, errors[i % 8]);
}

/* Retain the first8KiB (pipeline state marker) and one recent1MiB tail.
 * The child uses O_APPEND so truncation never creates a sparse offset hole. */
void video_bound_log(void)
{
    struct stat st;
    char backup[1024], buf[4096];
    int fd, out;
    ssize_t n;
    off_t remaining;
    pthread_mutex_lock(&g_video_lock);
    fd = open(GST_LOG_PATH, O_RDWR);
    if (fd < 0) goto done;
    if (fstat(fd, &st) != 0 || st.st_size < 1048576) goto close_log;
    snprintf(backup, sizeof(backup), "%s.1", GST_LOG_PATH);
    out = open(backup, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (out < 0) goto close_log;
    remaining = 1048576;
    if (lseek(fd, st.st_size - remaining, SEEK_SET) < 0) { close(out); goto close_log; }
    while (remaining > 0 && (n = read(fd, buf, remaining < (off_t)sizeof(buf) ? (size_t)remaining : sizeof(buf))) > 0) {
        if (write(out, buf, n) != n) break;
        remaining -= n;
    }
    close(out);
    if (!remaining) ftruncate(fd, 8192);
close_log:
    close(fd);
done:
    pthread_mutex_unlock(&g_video_lock);
}
