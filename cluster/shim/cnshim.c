/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* AppNavi shim for the CarPlay -> cluster/HUD adapter (v5 option 1).
 *
 * v2: loaded into the whole UI session through uxlaunch's AMOS hook
 * (/etc/lgeconfig/uxlaunch_amos -> LD_PRELOAD=/usr_data/MEEGO/libamos.so), because UISH's
 * CheckSign refuses a wrapper over /navi/Bin/AppNavi (LIVE). So it lives in every UI
 * process: it needs nothing but libdl (libdbus is looked up only inside AppNavi, the lock is a
 * spinlock, no libpthread) and is inert in every process but /navi/Bin/AppNavi.
 *
 * (v3, cluster/HUD v5.2): the state file's first line is a heartbeat (`beat <CLOCK_MONOTONIC
 * ms>`, refreshed each second); a state whose beat is older than CNSHIM_BEAT_MAX_MS, or whose pid is
 * gone, is not live: AppNavi's own blanks pass, and once per such file the shim sends the factory
 * clear frames on AppNavi's CAN socket (a crashed or hung frontend no longer leaves its picture up).
 * A state file that was removed means the frontend cleared on purpose (route end, factory route):
 * nothing is sent. While it swaps an idle frame it writes the factory heading to CNSHIM_HEADING so
 * the frontend's stale-guidance rule still sees the car turn.
 *
 * Loaded into the factory navigation process (/navi/Bin/AppNavi) with LD_PRELOAD. While the
 * CarPlay frontend is drawing a route on the cluster (its state file names a live pid), it
 * replaces AppNavi's own "nothing to show" output with the adapter's current output, so the
 * cluster never receives a blank between them:
 *   - LgeDBus_CANTPSendMsg with the empty DestInfo 04 9B 04 F4 00 00 00 or the CrossName clear
 *     04 9B 03 F0 00 00 -> the adapter's DestInfo / CrossName bytes (AppNavi then repeats our
 *     text once a second, as it does for its own route);
 *   - a CAN_RAW write of an idle 0x115 (08/09/0A ..), 0x506 (FF FF FF ..) or 0x123 clear frame
 *     -> the adapter's current frame for that ID.
 * Everything else passes through untouched: factory guidance frames and texts, other D-Bus
 * calls, other fds. Without a live state file the shim does nothing. In any process other than
 * AppNavi it does nothing (checked once at load).
 *
 * State file (written by the frontend, text, replaced atomically):
 *   pid <frontend pid>
 *   can 115 <16 hex>      (and/or 123, 506)
 *   tp <hex of 04 9B len F4|F0 ...>
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <sys/syscall.h>
#include <sched.h>
#include <unistd.h>

#ifndef CNSHIM_STATE
#define CNSHIM_STATE "/tmp/genesis_carplay_cluster_state"
#endif
#ifndef CNSHIM_HEADING
#define CNSHIM_HEADING "/tmp/genesis_carplay_cluster_heading"
#endif
#ifndef CNSHIM_BEAT_MAX_MS
#define CNSHIM_BEAT_MAX_MS 3000
#endif
#ifndef CNSHIM_EXE
#define CNSHIM_EXE "/navi/Bin/AppNavi"     /* started by UISH from the SD card, file untouched */
#endif
#ifndef PF_CAN
#define PF_CAN 29
#endif
#define MAXFD 4096

/* ---- libdbus, declared here (no headers on the target sysroot); ABI of libdbus-1.so.3 ---- */
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef struct DBusPendingCall DBusPendingCall;
typedef struct DBusError DBusError;
typedef struct { void *p[4]; int i[12]; void *pad[4]; } DBusMessageIter;   /* >= the real 56 bytes */
typedef uint32_t dbus_bool_t;
#define DBUS_TYPE_INVALID 0
#define DBUS_TYPE_ARRAY ((int)'a')
#define DBUS_TYPE_BYTE ((int)'y')
#define DBUS_MESSAGE_TYPE_METHOD_CALL 1

/* libdbus entry points, looked up at first use inside AppNavi only (no DT_NEEDED on libdbus) */
static struct {
    int (*get_type)(DBusMessage *);
    const char *(*get_member)(DBusMessage *);
    const char *(*get_destination)(DBusMessage *);
    const char *(*get_path)(DBusMessage *);
    const char *(*get_interface)(DBusMessage *);
    dbus_bool_t (*get_no_reply)(DBusMessage *);
    void (*set_no_reply)(DBusMessage *, dbus_bool_t);
    dbus_bool_t (*get_auto_start)(DBusMessage *);
    void (*set_auto_start)(DBusMessage *, dbus_bool_t);
    dbus_bool_t (*iter_init)(DBusMessage *, DBusMessageIter *);
    int (*iter_get_arg_type)(DBusMessageIter *);
    int (*iter_get_element_type)(DBusMessageIter *);
    void (*iter_recurse)(DBusMessageIter *, DBusMessageIter *);
    void (*iter_get_fixed_array)(DBusMessageIter *, void *, int *);
    dbus_bool_t (*iter_next)(DBusMessageIter *);
    DBusMessage *(*new_method_call)(const char *, const char *, const char *, const char *);
    dbus_bool_t (*append_args)(DBusMessage *, int, ...);
    void (*unref)(DBusMessage *);
} D;
static int g_dbus = -1;              /* -1 not looked up, 0 missing, 1 ready */

static int dbus_ready(void)
{
    if (g_dbus < 0) {
        void **f = (void **)&D;
        static const char *const names[] = {
            "dbus_message_get_type", "dbus_message_get_member", "dbus_message_get_destination",
            "dbus_message_get_path", "dbus_message_get_interface", "dbus_message_get_no_reply",
            "dbus_message_set_no_reply", "dbus_message_get_auto_start", "dbus_message_set_auto_start",
            "dbus_message_iter_init", "dbus_message_iter_get_arg_type", "dbus_message_iter_get_element_type",
            "dbus_message_iter_recurse", "dbus_message_iter_get_fixed_array", "dbus_message_iter_next",
            "dbus_message_new_method_call", "dbus_message_append_args", "dbus_message_unref"};
        unsigned i;
        int ok = 1;
        for (i = 0; i < sizeof(names) / sizeof(*names); i++)
            if (!(f[i] = dlsym(RTLD_DEFAULT, names[i]))) ok = 0;
        g_dbus = ok;
    }
    return g_dbus;
}

static int g_active = -1;            /* -1 unknown, 0 inert, 1 AppNavi */
static unsigned char g_can_fd[MAXFD];
static volatile int g_lock;
static struct {
    time_t mtime; long mtime_ns; off_t size; ino_t ino;
    long pid, beat;
    int have[3]; uint8_t can[3][8];
    int dest_len, cross_len; uint8_t dest[80], cross[80];
} g_st;
static unsigned long g_swaps, g_cleared;
static unsigned long g_dead_ino;     /* v3: state file (inode + 1) already found dead or hung */
static int g_inject;                 /* v3: a dead or hung state was just found: send the clear */
static int g_last_can = -1;          /* v3: AppNavi's CAN socket, for that clear */

static long mono_ms(void)
{
    struct timespec ts;                  /* the raw system call: clock_gettime is in librt on glibc 2.15 */
    if (syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &ts)) return 0;
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const uint8_t CLR_123[8] = {0, 0, 0, 0xC0, 0xFF, 0xFF, 0x0F, 0x64};
static const uint8_t TP_DEST_EMPTY[7] = {0x04, 0x9B, 0x04, 0xF4, 0, 0, 0};
static const uint8_t TP_CROSS_CLEAR[6] = {0x04, 0x9B, 0x03, 0xF0, 0, 0};

static void lock(void) { while (__sync_lock_test_and_set(&g_lock, 1)) sched_yield(); }
static void unlock(void) { __sync_lock_release(&g_lock); }

static int active(void)
{
    if (g_active < 0) {
        char exe[256];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        int e = errno;
        exe[n > 0 ? n : 0] = 0;
        g_active = !strcmp(exe, CNSHIM_EXE);
#ifdef CNSHIM_TEST
        if (getenv("CNSHIM_TEST_ANY_EXE")) g_active = 1;
#endif
        errno = e;
    }
    return g_active;
}

static int hexbytes(const char *s, uint8_t *out, int cap)
{
    int n = 0;
    while (s[0] && s[1] && s[0] != '\n') {
        unsigned v;
        if (sscanf(s, "%2x", &v) != 1 || n >= cap) return -1;
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

/* Reload the state file when it changed; 1 if a live adapter state is present. Caller holds g_lock. */
static int state_live(void)
{
    struct stat sb;
    FILE *f;
    char line[256];
    if (stat(CNSHIM_STATE, &sb) != 0) { g_st.pid = 0; g_dead_ino = 0; return 0; }
    if (sb.st_mtime != g_st.mtime || sb.st_mtim.tv_nsec != g_st.mtime_ns || sb.st_size != g_st.size
        || sb.st_ino != g_st.ino) {
        memset(&g_st, 0, sizeof(g_st));
        g_st.mtime = sb.st_mtime; g_st.mtime_ns = sb.st_mtim.tv_nsec; g_st.size = sb.st_size; g_st.ino = sb.st_ino;
        if (!(f = fopen(CNSHIM_STATE, "r"))) return 0;
        while (fgets(line, sizeof(line), f)) {
            unsigned id;
            char hex[200];
            if (sscanf(line, "pid %ld", &g_st.pid) == 1) continue;
            if (sscanf(line, "beat %ld", &g_st.beat) == 1) continue;
            if (sscanf(line, "can %x %199s", &id, hex) == 2) {
                int k = id == 0x115 ? 0 : id == 0x123 ? 1 : id == 0x506 ? 2 : -1;
                if (k >= 0 && hexbytes(hex, g_st.can[k], 8) == 8) g_st.have[k] = 1;
            } else if (sscanf(line, "tp %199s", hex) == 1) {
                uint8_t b[80];
                int n = hexbytes(hex, b, sizeof(b));
                if (n >= 5 && b[0] == 0x04 && b[1] == 0x9B && b[2] == n - 3 && (b[3] == 0xF4 || b[3] == 0xF0)) {
                    if (b[3] == 0xF4) { memcpy(g_st.dest, b, (size_t)n); g_st.dest_len = n; }
                    else { memcpy(g_st.cross, b, (size_t)n); g_st.cross_len = n; }
                }
            }
        }
        fclose(f);
    }
    /* A state without a heartbeat comes from a frontend older than v5.2 (v5.1): it is
     * judged as v2 did, by its pid alone, so installing this library before that frontend, or
     * rolling the frontend back while this library stays, never adds a clear or a blink. */
    if (g_st.pid > 0 && kill((pid_t)g_st.pid, 0) == 0 && (g_st.beat <= 0 || mono_ms() - g_st.beat <= CNSHIM_BEAT_MAX_MS))
        return 1;
    if (g_dead_ino != (unsigned long)sb.st_ino + 1) {           /* present but dead or hung: clear once */
        g_dead_ino = (unsigned long)sb.st_ino + 1;
        g_inject = 1;
    }
    return 0;
}

/* v3: the factory clear frames AppNavi itself sends when its route ends, on AppNavi's CAN socket. */
static void inject_clear(ssize_t (*real)(int, const void *, size_t))
{
    static const uint8_t ids[3][2] = {{0x23, 0x01}, {0x15, 0x01}, {0x06, 0x05}};
    static const uint8_t data[3][8] = {{0, 0, 0, 0xC0, 0xFF, 0xFF, 0x0F, 0x64}, {0x08, 0, 0, 0, 0, 0x0A, 0, 0xF0},
                                       {0xFF, 0xFF, 0xFF, 0x02, 0xFF, 0xFF, 0x0F, 0}};
    int i;
    if (g_last_can < 0) return;
    for (i = 0; i < 3; i++) {
        uint8_t f[16] = {0};
        f[0] = ids[i][0];
        f[1] = ids[i][1];
        f[4] = 8;
        memcpy(f + 8, data[i], 8);
        if (real(g_last_can, f, 16) == 16) g_cleared++;
    }
}

/* v3: the heading byte of an idle frame we swapped, for the frontend ("<hex> <count>"). */
static void export_heading(uint8_t h)
{
    static unsigned long count;
    static int last = -1;
    char tmp[256], buf[32];
    FILE *f;
    if (h == last) return;
    last = h;
    count++;
    snprintf(tmp, sizeof(tmp), "%s.tmp", CNSHIM_HEADING);
    if (!(f = fopen(tmp, "w"))) return;
    snprintf(buf, sizeof(buf), "%x %lu\n", (unsigned)h, count);
    fputs(buf, f);
    if (fclose(f) == 0) rename(tmp, CNSHIM_HEADING);
}

/* ------------------------------------------------------------------ CAN writes */

int socket(int domain, int type, int protocol)
{
    static int (*real)(int, int, int);
    int fd;
    if (!real) real = (int (*)(int, int, int))dlsym(RTLD_NEXT, "socket");
    fd = real(domain, type, protocol);
    if (fd >= 0 && fd < MAXFD) g_can_fd[fd] = (domain == PF_CAN);
#ifdef CNSHIM_TEST
    if (fd >= 0 && fd < MAXFD && domain == AF_UNIX && getenv("CNSHIM_TEST_UNIX_IS_CAN")) g_can_fd[fd] = 1;
#endif
    return fd;
}

int close(int fd)
{
    static int (*real)(int);
    if (!real) real = (int (*)(int))dlsym(RTLD_NEXT, "close");
    if (fd >= 0 && fd < MAXFD) g_can_fd[fd] = 0;
    return real(fd);
}

static int idle_frame(uint32_t id, const uint8_t *d)
{
    if (id == 0x115) return d[0] == 0x08 || d[0] == 0x09 || d[0] == 0x0A;
    if (id == 0x506) return d[0] == 0xFF && d[1] == 0xFF && d[2] == 0xFF;
    if (id == 0x123) return !memcmp(d, CLR_123, 8);
    return 0;
}

ssize_t write(int fd, const void *buf, size_t count)
{
    static ssize_t (*real)(int, const void *, size_t);
    if (!real) real = (ssize_t (*)(int, const void *, size_t))dlsym(RTLD_NEXT, "write");
    if (count == 16 && fd >= 0 && fd < MAXFD && g_can_fd[fd] && active() > 0) {
        uint8_t frame[16];
        uint32_t id;
        memcpy(frame, buf, 16);
        memcpy(&id, frame, 4);                      /* struct can_frame: can_id, dlc, pad, data[8] */
        g_last_can = fd;
        if ((id == 0x115 || id == 0x123 || id == 0x506) && frame[4] == 8 && idle_frame(id, frame + 8)) {
            int e = errno, swapped = 0;
            lock();
            if (state_live()) {
                int k = id == 0x115 ? 0 : id == 0x123 ? 1 : 2;
                if (id == 0x115) export_heading(frame[11]);   /* the heading byte the frontend counts */
                if (g_st.have[k]) { memcpy(frame + 8, g_st.can[k], 8); swapped = 1; g_swaps++; }
            }
            if (g_inject) { g_inject = 0; inject_clear(real); }
            unlock();
            errno = e;
            if (swapped) return real(fd, frame, 16);
        }
    }
    return real(fd, buf, count);
}

/* ------------------------------------------------------------------ D-Bus calls */

/* A replacement for AppNavi's blank DestInfo / CrossName call, or NULL to send it unchanged. */
DBusMessage *cnshim_rewrite(DBusMessage *msg)
{
    DBusMessageIter it, sub;
    const char *member;
    const uint8_t *arr = NULL, *ours = NULL;
    int n = 0, ours_len = 0;
    DBusMessage *rep;
    if (active() <= 0 || !dbus_ready() || D.get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) return NULL;
    member = D.get_member(msg);
    if (!member || strcmp(member, "LgeDBus_CANTPSendMsg")) return NULL;
    if (!D.iter_init(msg, &it) || D.iter_get_arg_type(&it) != DBUS_TYPE_ARRAY
        || D.iter_get_element_type(&it) != DBUS_TYPE_BYTE) return NULL;
    D.iter_recurse(&it, &sub);
    D.iter_get_fixed_array(&sub, &arr, &n);
    if (D.iter_next(&it)) return NULL;                  /* exactly one ay argument */
    if (!((n == 7 && !memcmp(arr, TP_DEST_EMPTY, 7)) || (n == 6 && !memcmp(arr, TP_CROSS_CLEAR, 6)))) return NULL;
    {
        uint8_t buf[80];
        int e = errno;
        lock();
        if (!state_live()) {
            if (g_inject) {                             /* v3: dead or hung frontend: clear once */
                static ssize_t (*w)(int, const void *, size_t);
                if (!w) w = (ssize_t (*)(int, const void *, size_t))dlsym(RTLD_NEXT, "write");
                g_inject = 0;
                inject_clear(w);
            }
        } else {
            if (n == 7 && g_st.dest_len) { memcpy(buf, g_st.dest, (size_t)g_st.dest_len); ours_len = g_st.dest_len; }
            if (n == 6 && g_st.cross_len) { memcpy(buf, g_st.cross, (size_t)g_st.cross_len); ours_len = g_st.cross_len; }
        }
        unlock();
        errno = e;
        if (!ours_len) return NULL;
        ours = buf;
        rep = D.new_method_call(D.get_destination(msg), D.get_path(msg),
                                           D.get_interface(msg), member);
        if (!rep) return NULL;
        if (!D.append_args(rep, DBUS_TYPE_ARRAY, DBUS_TYPE_BYTE, &ours, ours_len, DBUS_TYPE_INVALID)) {
            D.unref(rep);
            return NULL;
        }
    }
    D.set_no_reply(rep, D.get_no_reply(msg));
    D.set_auto_start(rep, D.get_auto_start(msg));
    lock();
    g_swaps++;
    unlock();
    return rep;
}

/* The library behind us. RTLD_NEXT sees only the program's own libraries, but a program can bring
 * libdbus in later through a plug-in (tracker-store does): then RTLD_NEXT finds nothing, and the
 * call through it ended that program at address 0 in every session (QEMU). */
static void *next_dbus(const char *name)
{
    void *f = dlsym(RTLD_NEXT, name), *h;
    if (!f && (h = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_NOLOAD))) f = dlsym(h, name);
    return f;
}

dbus_bool_t dbus_connection_send(DBusConnection *c, DBusMessage *m, uint32_t *serial)
{
    static dbus_bool_t (*real)(DBusConnection *, DBusMessage *, uint32_t *);
    DBusMessage *rep;
    dbus_bool_t r;
    if (!real) real = (dbus_bool_t (*)(DBusConnection *, DBusMessage *, uint32_t *))next_dbus("dbus_connection_send");
    if (!(rep = cnshim_rewrite(m))) return real(c, m, serial);
    r = real(c, rep, serial);
    D.unref(rep);
    return r;
}

dbus_bool_t dbus_connection_send_with_reply(DBusConnection *c, DBusMessage *m, DBusPendingCall **p, int timeout)
{
    static dbus_bool_t (*real)(DBusConnection *, DBusMessage *, DBusPendingCall **, int);
    DBusMessage *rep;
    dbus_bool_t r;
    if (!real) real = (dbus_bool_t (*)(DBusConnection *, DBusMessage *, DBusPendingCall **, int))
                   next_dbus("dbus_connection_send_with_reply");
    if (!(rep = cnshim_rewrite(m))) return real(c, m, p, timeout);
    r = real(c, rep, p, timeout);
    D.unref(rep);
    return r;
}

DBusMessage *dbus_connection_send_with_reply_and_block(DBusConnection *c, DBusMessage *m, int timeout, DBusError *err)
{
    static DBusMessage *(*real)(DBusConnection *, DBusMessage *, int, DBusError *);
    DBusMessage *rep, *r;
    if (!real) real = (DBusMessage *(*)(DBusConnection *, DBusMessage *, int, DBusError *))
                   next_dbus("dbus_connection_send_with_reply_and_block");
    if (!(rep = cnshim_rewrite(m))) return real(c, m, timeout, err);
    r = real(c, rep, timeout, err);
    D.unref(rep);
    return r;
}

unsigned long cnshim_swaps(void) { return g_swaps; }
unsigned long cnshim_cleared(void) { return g_cleared; }
