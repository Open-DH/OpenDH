/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * projection - the screen behind the CarPlay and Android Auto apps.
 *
 * One program, two apps: `--mode carplay` and `--mode androidauto`. Each app keeps its own
 * settings folder. The video, audio and input work is done by one shared frontend
 * (genesis_carplay), so only one mode can own the adapter at a time; changing over is always
 * an explicit press. Nothing is sent to the vehicle from here. The OCBM rows talk only to the
 * SIMULATED peer (there is no USB transport for OCBM, and the frontend cannot show CarPlay
 * from an OCBM adapter).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include "odh_app.h"
#include "odh_guard.h"
#include "odh_input.h"
#include "odh_push.h"
#include "odh_ui.h"
#include "look.h"
#include "ocbm.h"

#define RUNTIME    "/home/meego/opendh/apps/projection"
#define FE_BIN     RUNTIME "/genesis_carplay"
#define KEYMAP     RUNTIME "/keys.map"
#define SETTINGS   "/home/meego/opendh/apps/projection-settings"
#define AA_DIRTY   SETTINGS "/adapter-android-mode"     /* the adapter was switched for Android Auto */
#define LEGACY_DIR "/home/meego/genesis_carplay"        /* run.log lives here: other apps read it */
#define STATE      "/tmp/genesis_carplay_state"
#define SHOW       "/tmp/genesis_carplay_show"
#define STOP       "/tmp/genesis_carplay_stop"

#define ROW_Y 132
#define ROW_STEP 66
#define ROW_H 58
#define BTN_Y 596
#define BTN_H 88
#define PRIMARY_X 290
#define PRIMARY_W 420
#define SECOND_X 750
#define SECOND_W 240
#define MAX_ROWS 9
/* The handshake sleeps under 4 s; an adapter still not through after this is shown as
 * failed, with the unplug hint. Not measured on the car. */
#define CONNECT_LIMIT_S 30.0

enum { R_OPEN, R_SETTINGS, R_BACK, R_MIC, R_NAV, R_ECHO, R_BACKEND, R_POLICY, R_APPLY,
       R_DIAG, R_RESET, R_DONE };

typedef struct {
    int running, hidden, foreign, other_mode;
    char link[24], stage[48];
    int init_failed;        /* the frontend could not start the adapter session */
    int stalled;            /* ... or is still not through it after CONNECT_LIMIT_S */
    int adapter;            /* 0 none, 1 stock CPC200, 2 OCBM USB id */
    int mic, nav, echo, use_ocbm;
    int ocbm;               /* 1: simulated OCBM peer answered hello */
    int ocbm_policy;        /* last value the peer accepted; -1 = never reported */
    char ocbm_note[64];
    pid_t pid;
} Snapshot;

typedef struct {
    Display *dpy;
    Window win;
    look ui;
    int switching;          /* the restart under way takes the adapter from the other app */
    char failure[128];      /* why the last start did not happen; "" when it did */
    int focus, dirty, confirm_reset, confirm_apply, settings_page;
    int android_auto;
    const char *title;
    char dir[96];           /* this app's settings folder */
    char note[128];
    Snapshot st;
    ocbm_link link;
    int starting;           /* stop the old frontend, then start ours */
    double connect_since;   /* when the adapter handshake was first seen; 0 outside it */
    int show_when_ready;    /* this screen started the session: go to the phone once it connects */
    double stop_deadline, started_at;
    double confirm_shown;   /* when "Press again to confirm" reached the glass */
    int acted;              /* one press per picture */
} App;

static int exists(const char *p) { return access(p, F_OK) == 0; }

static size_t slurp(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "r");
    size_t n = 0;
    if (f) { n = fread(out, 1, cap - 1, f); fclose(f); }
    out[n] = 0;
    return n;
}

static void state_value(const char *text, const char *key, char *out, size_t cap)
{
    const char *p = text;
    size_t k = strlen(key);
    out[0] = 0;
    while (p) {
        if (!strncmp(p, key, k) && p[k] == '=') {
            size_t n = strcspn(p + k + 1, "\n");
            if (n >= cap) n = cap - 1;
            memcpy(out, p + k + 1, n);
            out[n] = 0;
            return;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
}

static const char *in_dir(const App *a, const char *name, char *out, size_t n)
{
    snprintf(out, n, "%s/%s", a->dir, name);
    return out;
}

static int has_setting(const App *a, const char *name)
{
    char p[192];
    return exists(in_dir(a, name, p, sizeof(p)));
}

/* Turning a marker off renames it, so hand-edited contents (mic gain etc.) survive. */
static int set_setting(const App *a, const char *name, const char *content, int on)
{
    char p[192], off[200];
    FILE *f;
    in_dir(a, name, p, sizeof(p));
    snprintf(off, sizeof(off), "%s.off", p);
    if (!on) return !exists(p) || rename(p, off) == 0;
    if (exists(p) || rename(off, p) == 0) return 1;
    f = fopen(p, "w");
    if (!f) return 0;
    fputs(content, f);
    return fclose(f) == 0;
}

static int copy_file(const char *from, const char *to)
{
    char buf[512];
    size_t n = slurp(from, buf, sizeof(buf));
    FILE *f = fopen(to, "w");
    if (!f) return 0;
    fwrite(buf, 1, n, f);
    return fclose(f) == 0;
}

/* First run of this app: start from the microphone and prompt choices already on the unit. */
static int settings_dir(App *a)
{
    static const char *const keep[] = { "mic_source_car", "nav_audio_enable" };
    char from[192], to[192];
    size_t i;
    mkdir("/home/meego/opendh/apps", 0755);
    mkdir(SETTINGS, 0755);
    if (mkdir(a->dir, 0755) != 0) return errno == EEXIST;
    for (i = 0; i < sizeof(keep) / sizeof(keep[0]); i++) {
        snprintf(from, sizeof(from), LEGACY_DIR "/%s", keep[i]);
        if (exists(from)) copy_file(from, in_dir(a, keep[i], to, sizeof(to)));
    }
    return 1;
}

static int read_adapter(void)
{
    DIR *d = opendir("/sys/bus/usb/devices");
    struct dirent *e;
    int found = 0;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        char p[384], v[8], id[8];
        snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/idVendor", e->d_name);
        if (!slurp(p, v, sizeof(v)) || strncmp(v, "1314", 4)) continue;
        snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/idProduct", e->d_name);
        if (!slurp(p, id, sizeof(id))) continue;
        if (!strncmp(id, "152", 3)) found = 1;
        else if (!strncmp(id, "2d00", 4)) found = 2;
    }
    closedir(d);
    return found;
}

/* The one running frontend, whoever started it: the factory shows one CarPlay at a time. */
static pid_t find_frontend(int *foreign, int *android_auto)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    pid_t found = 0;
    char ours[PATH_MAX];
    *foreign = *android_auto = 0;
    if (!d) return 0;
    if (!realpath(RUNTIME, ours)) snprintf(ours, sizeof(ours), "%s", RUNTIME);
    strncat(ours, "/genesis_carplay", sizeof(ours) - strlen(ours) - 1);
    while (!found && (e = readdir(d)) != NULL) {
        char p[64], exe[256], cmd[2048];
        ssize_t n;
        size_t len, i;
        const char *base;
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(p, sizeof(p), "/proc/%s/exe", e->d_name);
        n = readlink(p, exe, sizeof(exe) - 1);
        if (n <= 0) continue;
        exe[n] = 0;
        base = strrchr(exe, '/');
        if (!base || strncmp(base, "/genesis_carplay", 16)) continue;
        found = (pid_t)atoi(e->d_name);
        /* /home is a link on this unit, and a replaced file reads "... (deleted)". */
        *foreign = strncmp(exe, ours, strlen(ours)) != 0;
        snprintf(p, sizeof(p), "/proc/%s/cmdline", e->d_name);
        len = slurp(p, cmd, sizeof(cmd));
        for (i = 0; i < len; i += strlen(cmd + i) + 1)
            if (!strcmp(cmd + i, "--android-auto")) *android_auto = 1;
    }
    closedir(d);
    return found;
}

static void ocbm_connect(App *a)
{
    static char json[OCBM_INFO_MAX];
    char path[192], line[200];
    int rc;
    ocbm_close(&a->link);
    a->st.ocbm = 0;
    a->st.ocbm_note[0] = 0;
    if (!has_setting(a, "backend_ocbm")) return;
    if (!slurp(in_dir(a, "ocbm_enable", path, sizeof(path)), line, sizeof(line))) {
        snprintf(a->st.ocbm_note, sizeof(a->st.ocbm_note), "%s",
                 read_adapter() == 2 ? "USB control is not built" : "no OCBM adapter found");
        return;
    }
    line[strcspn(line, "\r\n")] = 0;
    if (strncmp(line, "sim:", 4)) return;
    if ((rc = ocbm_open_unix(&a->link, line + 4)) == OCBM_OK &&
        (rc = ocbm_hello(&a->link, (uint32_t)getpid())) == OCBM_OK)
        rc = ocbm_get_info(&a->link, json, sizeof(json));
    if (rc == OCBM_OK) a->st.ocbm = 1;
    else {
        ocbm_close(&a->link);
        snprintf(a->st.ocbm_note, sizeof(a->st.ocbm_note), "%s", ocbm_error(rc));
    }
}

static void refresh(App *a)
{
    Snapshot before = a->st, *s = &a->st;
    char text[4096];
    int foreign, aa;
    s->pid = find_frontend(&foreign, &aa);
    s->running = s->pid > 0;
    s->foreign = s->running && foreign;
    s->other_mode = s->running && !foreign && aa != a->android_auto;
    text[0] = 0;
    if (s->running) slurp(STATE, text, sizeof(text));
    {
        char v[16];
        state_value(text, "pid", v, sizeof(v));
        if (atoi(v) != (int)s->pid) text[0] = 0;     /* left over from an earlier frontend */
        state_value(text, "hidden", v, sizeof(v));
        s->hidden = v[0] == '1';
    }
    state_value(text, "carplay", s->link, sizeof(s->link));
    state_value(text, "transport_stage", s->stage, sizeof(s->stage));
    {
        char v[16];
        state_value(text, "init_result", v, sizeof(v));
        s->init_failed = atoi(v) != 0;
    }
    s->adapter = read_adapter();
    s->mic = has_setting(a, "mic_source_car");
    s->nav = has_setting(a, "nav_audio_enable");
    s->echo = has_setting(a, "echo_cancel_enable");
    s->use_ocbm = has_setting(a, "backend_ocbm");
    if (!a->android_auto && s->running && !s->foreign && !s->other_mode && !strcmp(s->link, "active"))
        unlink(AA_DIRTY);                            /* the CarPlay-only handoff reached the adapter */
    /* Never carry "Try again" over to a CarPlay we did not start, or to a phone that is
     * connecting or connected: one press would stop it. */
    if (s->foreign || (s->running && !s->other_mode &&
                       (!strcmp(s->link, "active") || !strcmp(s->link, "connecting")))) {
        if (a->failure[0]) printf("[projection] failure cleared\n");
        a->failure[0] = 0;
    }
    if (s->running && !s->foreign && !s->other_mode && !a->starting && s->adapter && !s->use_ocbm &&
        !s->init_failed && strcmp(s->link, "active") && strcmp(s->link, "connecting") &&
        strcmp(s->stage, "reading") && strcmp(s->stage, "backoff")) {
        if (!a->connect_since) a->connect_since = odh_ui_now();
    } else {
        a->connect_since = 0;
    }
    s->stalled = a->connect_since && odh_ui_now() - a->connect_since > CONNECT_LIMIT_S;
    if (memcmp(&before, s, sizeof(before))) a->dirty = 1;
}

/* ---- the shared frontend ------------------------------------------------------ */

static int spawn_frontend(App *a)
{
    const char *argv[24];
    char snapshot[] = "/tmp/genesis_carplay_stall.log";
    int n = 0;
    pid_t pid;
    argv[n++] = FE_BIN;
    argv[n++] = "--audio-route";
    argv[n++] = "--native-source";      /* as on the car: a factory screen takes audio back and keeps it */
    argv[n++] = "--keys";
    argv[n++] = "--mic";
    argv[n++] = "--mic-source"; argv[n++] = "phone";
    argv[n++] = "--keys-grab";
    argv[n++] = "--keys-grab-mech"; argv[n++] = "xtest";
    argv[n++] = "--keys-grab-seconds"; argv[n++] = "0";
    argv[n++] = "--keys-keymap"; argv[n++] = KEYMAP;
    argv[n++] = "--settings-dir"; argv[n++] = a->dir;
    argv[n++] = "--snapshot-log"; argv[n++] = snapshot;
    if (a->android_auto) {
        FILE *f = fopen(AA_DIRTY, "w");
        if (!f || fclose(f) != 0) return 0;          /* without this CarPlay could not undo it */
        argv[n++] = "--android-auto";
    } else if (exists(AA_DIRTY)) {
        argv[n++] = "--android-auto-off";
    }
    argv[n] = NULL;
    unlink(STOP);
    unlink(SHOW);
    mkdir(LEGACY_DIR, 0755);
    pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        if (fork() != 0) _exit(0);                   /* nothing of ours to wait for */
        setsid();
        signal(SIGPIPE, SIG_DFL);                    /* odh_app ignores it; exec would inherit that */
        int in = open("/dev/null", O_RDONLY), out = open(LEGACY_DIR "/run.log", O_WRONLY | O_APPEND | O_CREAT, 0644);
        int fd;
        if (in >= 0) dup2(in, 0);
        if (out >= 0) { dup2(out, 1); dup2(out, 2); }
        for (fd = 3; fd < 256; fd++) close(fd);
        setenv("DISPLAY", ":0", 0);
        setenv("HOME", "/home/meego", 1);
        if (chdir(RUNTIME) != 0) _exit(127);
        execv(FE_BIN, (char *const *)argv);
        _exit(127);
    }
    waitpid(pid, NULL, 0);
    a->st.link[0] = 0;                  /* the old session's, until the new one is read */
    a->started_at = odh_ui_now();
    a->show_when_ready = 1;
    printf("[projection] started the frontend for %s\n", a->title);
    fflush(stdout);
    return 1;
}

static void start_failed(App *a, const char *why)
{
    snprintf(a->failure, sizeof(a->failure), "%s", why);
    printf("[projection] start failed: %s\n", why);
    fflush(stdout);
}

/* Ask our own frontend to stop; the main loop starts the new one once it is gone. */
static void restart_frontend(App *a)
{
    FILE *f;
    char why[128];
    if (a->starting) return;
    a->failure[0] = a->note[0] = 0;
    a->switching = a->st.other_mode;
    if (a->st.running) {
        f = fopen(STOP, "w");
        if (!f || fclose(f) != 0) { start_failed(a, "The running session could not be closed."); return; }
        a->starting = 1;
        a->stop_deadline = odh_ui_now() + 10.0;
    } else if (!spawn_frontend(a)) {
        snprintf(why, sizeof(why), "%s could not start. Use HOME, then Repair.", a->title);
        start_failed(a, why);
    }
}

static void finish_restart(App *a)
{
    int foreign, aa;
    char why[128];
    if (!a->starting) return;
    if (find_frontend(&foreign, &aa)) {
        if (odh_ui_now() < a->stop_deadline) return;
        unlink(STOP);
        a->starting = 0;
        start_failed(a, "The old session did not close. Restart the car, then try again.");
    } else {
        a->starting = 0;
        if (!spawn_frontend(a)) {
            snprintf(why, sizeof(why), "%s could not start. Use HOME, then Repair.", a->title);
            start_failed(a, why);
        }
    }
    a->dirty = 1;
}

static int write_diagnostics(const App *a)
{
    /* Whitelist: no names, addresses, serials, logs or call data. */
    static const char *keys[] = { "projection", "hidden", "carplay", "video", "frames", "window_mapped",
        "covered_by", "display_yield_reason", "video_age_s", "pkt_in", "transport_stage",
        "init_result", "transport_attempts", "camera", "native_source", "mic_effective", "mic_rejected" };
    char text[4096], v[64], tmp[192], out[192];
    FILE *f = fopen(in_dir(a, "diagnostics.tmp", tmp, sizeof(tmp)), "w");
    size_t i;
    if (!f) return 0;
    slurp(STATE, text, sizeof(text));
    fprintf(f, "frontend_running=%d\nforeign=%d\nadapter=%d\nmic_source_car=%d\nnav_audio=%d\necho_cancel=%d\nocbm_selected=%d\n",
            a->st.running, a->st.foreign, a->st.adapter, a->st.mic, a->st.nav, a->st.echo, a->st.use_ocbm);
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        state_value(text, keys[i], v, sizeof(v));
        fprintf(f, "%s=%s\n", keys[i], v);
    }
    return fclose(f) == 0 && rename(tmp, in_dir(a, "diagnostics.txt", out, sizeof(out))) == 0;
}

/* ---- what is on screen ------------------------------------------------------ */

enum { TONE_WAIT, TONE_OK, TONE_BAD, TONE_OFF };

/* The connection screen: one headline, what to do, and the main button. */
typedef struct {
    int tone, usable;
    char head[64], body[240], tip[128], action[48];
} View;

#define SAY(field, ...) snprintf(v->field, sizeof(v->field), __VA_ARGS__)

static void view(const App *a, View *v)
{
    const Snapshot *s = &a->st;
    const char *me = a->title, *other = a->android_auto ? "CarPlay" : "Android Auto";
    const char *phone = a->android_auto ? "Android phone" : "iPhone";
    memset(v, 0, sizeof(*v));
    v->usable = 1;
    if (a->android_auto) SAY(tip, "Android Auto has not been tried in a car yet.");
    if (s->use_ocbm) {
        v->tone = TONE_OFF;
        SAY(head, "OCBM adapter selected");
        SAY(body, "It is simulated: it manages settings only and cannot show a phone on this screen.");
        SAY(action, "Use the standard adapter");
    } else if (a->starting) {
        SAY(head, "%s %s", a->switching ? "Switching to" : "Restarting", me);
        SAY(body, "Closing the %s session first.", a->switching ? other : me);
        SAY(action, "Please wait");
        v->usable = 0;
    } else if (a->failure[0]) {
        v->tone = TONE_BAD;
        SAY(head, "%s did not start", me);
        SAY(body, "%s", a->failure);
        SAY(action, "Try again");
    } else if (s->foreign && a->android_auto) {
        v->tone = TONE_OFF;
        SAY(head, "Android Auto is off for now");
        SAY(body, "A CarPlay installed outside OpenDH is running and starts with the car. Android "
                  "Auto would change an adapter setting that the other CarPlay cannot change "
                  "back. Whoever installed it has to turn it off.");
        SAY(action, "Open Android Auto");
        v->usable = 0;
    } else if (s->foreign) {
        v->tone = TONE_OK;
        SAY(head, "CarPlay is already running");
        SAY(body, "It was installed outside OpenDH, which leaves it as it is.");
        SAY(action, "Show CarPlay");
    } else if (s->other_mode) {
        SAY(head, "%s is open", other);
        if (s->adapter) SAY(body, "One of the two uses the adapter at a time. Switching ends %s.", other);
        else SAY(body, "No adapter is plugged in. Switching ends %s.", other);
        SAY(action, "Switch to %s", me);
    } else if (!s->adapter) {
        v->tone = TONE_OFF;
        SAY(head, "Plug in the adapter");
        SAY(body, "Connect the CarlinKit CPC200-CCPA adapter to the front USB port.%s",
            s->running ? " The connection starts by itself." : "");
        SAY(action, s->running ? "Waiting for adapter" : "Connect");
        v->usable = !s->running;
    } else if (!s->running) {
        SAY(head, "Not connected");
        SAY(body, "The adapter is plugged in.");
        SAY(action, "Connect");
    } else if (!strcmp(s->link, "active")) {
        v->tone = TONE_OK;
        SAY(head, "%s connected", phone);
        SAY(body, "%s is ready.", me);
        SAY(action, "Show %s", me);
    } else if (!strcmp(s->link, "connecting")) {
        SAY(head, "Connecting your %s", phone);
        SAY(body, "%s opens by itself when the connection is ready.", me);
        SAY(action, "Please wait");
        v->usable = 0;
    } else if (s->init_failed || s->stalled) {
        v->tone = TONE_BAD;
        SAY(head, "Connection failed");
        SAY(body, "The adapter did not answer. Unplug it, plug it back in, then try again.");
        SAY(action, "Try again");
    } else if (strcmp(s->stage, "reading") && strcmp(s->stage, "backoff")) {
        SAY(head, "Connecting");
        SAY(body, "Starting %s on the adapter.", me);
        SAY(action, "Please wait");
        v->usable = 0;
    } else {
        SAY(head, "Waiting for your %s", phone);
        if (a->android_auto)
            SAY(body, "Turn on Bluetooth and Wi-Fi on the phone, pair it with the adapter, then "
                      "allow Android Auto.");
        else
            SAY(body, "Turn on Bluetooth and Wi-Fi on the iPhone, pair it with the adapter, then "
                      "allow CarPlay.");
        SAY(action, "Please wait");
        v->usable = 0;
    }
}

static int page_rows(const App *a, int *ids)
{
    int n = 0;
    if (!a->settings_page) {
        ids[n++] = R_OPEN; ids[n++] = R_SETTINGS; ids[n++] = R_BACK;
        return n;
    }
    ids[n++] = R_MIC; ids[n++] = R_NAV; ids[n++] = R_ECHO; ids[n++] = R_BACKEND;
    if (a->st.use_ocbm) ids[n++] = R_POLICY;
    ids[n++] = R_APPLY; ids[n++] = R_DIAG; ids[n++] = R_RESET; ids[n++] = R_DONE;
    return n;
}

/* Where row r of a page is drawn and touched; i is its position on the page. */
static void row_rect(int r, int i, int *x, int *y, int *w, int *h)
{
    if (r == R_BACK || r == R_DONE) { *x = 32; *y = 28; *w = 96; *h = 76; }
    else if (r == R_OPEN) { *x = PRIMARY_X; *y = BTN_Y; *w = PRIMARY_W; *h = BTN_H; }
    else if (r == R_SETTINGS) { *x = SECOND_X; *y = BTN_Y; *w = SECOND_W; *h = BTN_H; }
    else { *x = 40; *y = ROW_Y + i * ROW_STEP; *w = 1200; *h = ROW_H; }
}

/* Row text and whether it can be used now. */
static int row(const App *a, int r, char *label, size_t ln, char *value, size_t cap)
{
    const Snapshot *s = &a->st;
    const char *on_off[] = { "Off", "On" };
    value[0] = 0;
    switch (r) {
    case R_OPEN: {
        View v;
        view(a, &v);
        snprintf(label, ln, "%s", v.action);
        if (!v.usable) snprintf(value, cap, "%s", v.head);
        return v.usable;
    }
    case R_SETTINGS: snprintf(label, ln, "Settings"); return 1;
    case R_BACK: snprintf(label, ln, "Back"); return 1;
    case R_DONE: snprintf(label, ln, "Back"); return 1;
    case R_MIC:
        snprintf(label, ln, "Car microphone for calls and voice");
        snprintf(value, cap, "%s", s->mic ? "On" : "Off (phone or adapter)");
        return 1;
    case R_NAV:
        snprintf(label, ln, "Navigation voice over music");
        snprintf(value, cap, "%s", on_off[s->nav]);
        return 1;
    case R_ECHO:
        snprintf(label, ln, "Call echo reduction (experimental)");
        if (!s->mic) snprintf(value, cap, "Needs car microphone");
        else snprintf(value, cap, "%s", on_off[s->echo]);
        return s->mic;
    case R_BACKEND:
        snprintf(label, ln, "Adapter type");
        snprintf(value, cap, "%s", s->use_ocbm ? "OCBM: simulated, no video" : "Standard CarlinKit");
        return 1;
    case R_POLICY:
        snprintf(label, ln, "OCBM auto-connect");
        if (s->ocbm)
            snprintf(value, cap, "SIMULATED: %s", s->ocbm_policy < 0 ? "not reported" : on_off[s->ocbm_policy]);
        else snprintf(value, cap, "Unavailable: %s", s->ocbm_note[0] ? s->ocbm_note : "not connected");
        return s->ocbm;
    case R_APPLY:
        snprintf(label, ln, "Restart %s to apply", a->title);
        if (s->other_mode)
            snprintf(value, cap, "%s %s", a->confirm_apply ? "Press again: ends" : "Ends",
                     a->android_auto ? "CarPlay" : "Android Auto");
        return !s->foreign && !s->use_ocbm && !a->starting;
    case R_DIAG:
        snprintf(label, ln, "Save diagnostics");
        snprintf(value, cap, "No names or logs");
        return 1;
    default:
        snprintf(label, ln, "Reset %s settings", a->title);
        snprintf(value, cap, "%s", a->confirm_reset ? "Press again to confirm" : "Microphone kept");
        return 1;
    }
}

static void open_session(odh_app *app)
{
    FILE *f = fopen(SHOW, "w");
    if (f) fclose(f);
    odh_app_leave(app, ODH_LEAVE_COVERED, "showing the phone");
}

static void show_page(App *a, int settings)
{
    a->settings_page = settings;
    a->focus = 0;
    a->note[0] = 0;
    a->dirty = 1;
}

static void activate(App *a, odh_app *app, int index)
{
    char label[64], value[64];
    int ids[MAX_ROWS], n, r, confirm = a->confirm_reset, confirm_apply = a->confirm_apply, ok = 1;
    a->confirm_reset = a->confirm_apply = 0;
    a->dirty = 1;
    refresh(a);
    n = page_rows(a, ids);
    if (index < 0 || index >= n) return;
    r = ids[index];
    if (!row(a, r, label, sizeof(label), value, sizeof(value))) {
        if (r != R_OPEN) snprintf(a->note, sizeof(a->note), "%s: %s", label, value);
        /* An attempt under way is never restarted from here: that takes Settings. */
        else if (a->st.running && !a->st.foreign && !a->st.other_mode && !a->starting) {
            snprintf(a->note, sizeof(a->note),
                     "It connects by itself. To start over, open Settings, then Restart.");
            printf("[projection] still connecting: press ignored\n");
            fflush(stdout);
        }
        if (r == R_OPEN && a->st.foreign && a->android_auto) {
            snprintf(a->note, sizeof(a->note), "Android Auto stays off while that CarPlay is running.");
            printf("[projection] Android Auto held: another CarPlay install is running\n");
            fflush(stdout);
        }
        return;
    }
    switch (r) {
    case R_OPEN:
        if (a->st.use_ocbm) {
            ok = set_setting(a, "backend_ocbm", "", 0);
            ocbm_connect(a);
            snprintf(a->note, sizeof(a->note), "%s", ok ? "Standard adapter selected." : "Could not save.");
        } else if (!a->failure[0] && (a->st.foreign ||
                   (a->st.running && !a->st.other_mode && !strcmp(a->st.link, "active")))) {
            open_session(app);
        } else {
            restart_frontend(a);
        }
        break;
    case R_SETTINGS: show_page(a, 1); ocbm_connect(a); break;
    case R_BACK: odh_app_leave(app, ODH_LEAVE_BACK, "back row"); return;
    case R_DONE: show_page(a, 0); break;
    case R_MIC: ok = set_setting(a, "mic_source_car", "ch=1 voice=tts\n", !a->st.mic); goto saved;
    case R_NAV: ok = set_setting(a, "nav_audio_enable", "", !a->st.nav); goto saved;
    case R_ECHO: ok = set_setting(a, "echo_cancel_enable", "", !a->st.echo);
    saved:
        snprintf(a->note, sizeof(a->note), "%s", ok ? "Saved for this app. Restart it to apply." : "Could not save.");
        break;
    case R_BACKEND:
        ok = set_setting(a, "backend_ocbm", "", !a->st.use_ocbm);
        ocbm_connect(a);
        snprintf(a->note, sizeof(a->note), "%s", !ok ? "Could not save."
                 : a->st.use_ocbm ? "Standard adapter selected."
                 : "OCBM manages settings only: it cannot show a phone on this screen.");
        break;
    case R_POLICY: {
        int want = a->st.ocbm_policy != 1 ? 1 : 0;
        int rc = ocbm_set_autoconnect(&a->link, want);
        const char *now;
        if (rc == OCBM_OK) a->st.ocbm_policy = want;
        else if (rc == OCBM_EIO) {
            ocbm_close(&a->link);
            a->st.ocbm = 0;
            snprintf(a->st.ocbm_note, sizeof(a->st.ocbm_note), "disconnected");
        }
        now = a->st.ocbm_policy < 0 ? "not reported" : a->st.ocbm_policy ? "On" : "Off";
        if (rc == OCBM_OK) snprintf(a->note, sizeof(a->note), "Simulated adapter accepted: %s.", now);
        else snprintf(a->note, sizeof(a->note), "Simulated adapter: %s. Setting in effect: %s.", ocbm_error(rc), now);
        ok = rc == OCBM_OK;
        break;
    }
    case R_APPLY:
        if (a->st.other_mode && !confirm_apply) {
            a->confirm_apply = 1;
            return;
        }
        restart_frontend(a);
        break;
    case R_DIAG:
        ok = write_diagnostics(a);
        snprintf(a->note, sizeof(a->note), "%s", ok ? "Saved in this app's settings folder." : "Could not save diagnostics.");
        break;
    case R_RESET:
        /* The second press counts only once the question has been readable. */
        if (!confirm || !a->confirm_shown || odh_ui_now() - a->confirm_shown < 0.6) {
            a->confirm_reset = 1;
            if (!confirm) a->confirm_shown = 0;
            return;
        }
        /* The car microphone stays: it is part of the installed setup, not an extra. */
        ok = set_setting(a, "nav_audio_enable", "", 0) & set_setting(a, "echo_cancel_enable", "", 0)
             & set_setting(a, "backend_ocbm", "", 0);
        ocbm_connect(a);
        snprintf(a->note, sizeof(a->note), "%s", ok ? "Defaults restored. Restart the app to apply."
                                                    : "Could not reset every option.");
        break;
    }
    printf("[projection] row=%d ok=%d note=%s\n", r, ok, a->note);
    fflush(stdout);
    refresh(a);
}

static void draw_main(App *a)
{
    look *l = &a->ui;
    cv *c = &l->c;
    View v;
    int focus = a->focus;
    uint32_t tone;
    view(a, &v);
    tone = v.tone == TONE_OK ? C_OK : v.tone == TONE_BAD ? C_BAD : v.tone == TONE_OFF ? C_DIM : C_AMBER_HI;
    look_back(l, focus == 2);
    text_draw(c, 156, 80, T_TITLE, a->title, C_SNOW);
    look_chip(l, 1240, 46, a->st.use_ocbm ? "Simulated adapter" : a->st.adapter ? "Adapter connected"
                                                                              : "No adapter",
              a->st.use_ocbm ? C_DIM : a->st.adapter ? C_OK : C_FAINT);
    cv_light(c, 640, 198, 210, tone, v.tone == TONE_OFF ? 26 : 48);
    look_art(l, a->android_auto ? "androidauto" : "carplay", 576, 134, 128,
             v.tone == TONE_OFF ? 120 : 255);
    if (v.tone == TONE_BAD) look_art(l, "warning", 684, 222, 52, 255);
    if (v.tone == TONE_OK) look_art(l, "check", 684, 222, 52, 255);
    text_center(c, 640, 342, T_HERO, v.head, C_SNOW, 1160);
    text_wrap(c, 640, 396, T_BODY, v.body, v.tone == TONE_BAD ? C_SILVER : C_DIM, 920, 38, 3, 1);
    text_center(c, 640, 540, T_SMALL, v.tip, C_FAINT, 1160);
    look_button(l, PRIMARY_X, BTN_Y, PRIMARY_W, BTN_H, v.action,
                v.usable ? LOOK_PRIMARY : LOOK_OFF, focus == 0);
    look_button(l, SECOND_X, BTN_Y, SECOND_W, BTN_H, "Settings", LOOK_PLAIN, focus == 1);
}

static void draw_settings(App *a)
{
    look *l = &a->ui;
    cv *c = &l->c;
    char label[64], value[64];
    int ids[MAX_ROWS], n = page_rows(a, ids), i;
    look_back(l, a->focus == n - 1);
    snprintf(label, sizeof(label), "%s settings", a->title);
    text_draw(c, 156, 80, T_TITLE, label, C_SNOW);
    for (i = 0; i < n; i++) {
        int usable, x, y, w, h, on, right = 1208;
        if (ids[i] == R_DONE) continue;
        usable = row(a, ids[i], label, sizeof(label), value, sizeof(value));
        row_rect(ids[i], i, &x, &y, &w, &h);
        look_card(l, x, y, w, h, 16);
        if (i == a->focus) look_focus(l, x, y, w, h, 16);
        text_draw(c, x + 32, y + 38, T_BODY_B, label, usable ? C_SNOW : C_FAINT);
        if (usable && (ids[i] == R_MIC || ids[i] == R_NAV || ids[i] == R_ECHO)) {
            on = ids[i] == R_MIC ? a->st.mic : ids[i] == R_NAV ? a->st.nav : a->st.echo;
            cv_round(c, right - 76, y + 11, 76, 36, 18, on ? C_AMBER_TOP : C_GRAPHITE,
                     on ? C_AMBER : C_GRAPHITE, 255);
            cv_round(c, right - (on ? 33 : 73), y + 14, 30, 30, 15, C_SNOW, C_SILVER, 255);
            right -= 96;
            if (on) snprintf(value, sizeof(value), "On");
        }
        if (value[0])
            text_fit(c, right - text_width(T_SMALL, value), y + 37, T_SMALL, value,
                     usable ? C_AMBER_HI : C_FAINT, 560);
    }
    text_center(c, 640, 696, T_SMALL, a->note, C_SILVER, 1180);
}

static void draw(App *a)
{
    look_background(&a->ui);
    if (a->settings_page) draw_settings(a);
    else {
        draw_main(a);
        text_center(&a->ui.c, 640, 578, T_SMALL, a->note, C_SILVER, 1180);
    }
    look_present(&a->ui);
    a->dirty = 0;
    if (a->confirm_reset && !a->confirm_shown) a->confirm_shown = odh_ui_now();
}

static void on_key(App *a, odh_app *app, const odh_key *k)
{
    int step = 0, ids[MAX_ROWS], n = page_rows(a, ids);
    if (k->cls != HK_KNOB || a->acted) return;       /* the rest of the burst has not seen the result */
    if (k->code == 82 || k->code == 69) a->acted = 1;
    if (k->code == 82) { activate(a, app, a->focus); return; }
    if (k->code == 69) {
        if (a->settings_page) show_page(a, 0);
        else odh_app_leave(app, ODH_LEAVE_BACK, "long push");
        return;
    }
    if (k->code < 16) step = k->value;           /* every detent of a fast spin */
    else if (k->code == 80 || k->code == 77) step = 1;
    else if (k->code == 72 || k->code == 75) step = -1;
    a->focus += step;
    if (a->focus < 0) a->focus = 0;
    if (a->focus >= n) a->focus = n - 1;
    a->confirm_reset = a->confirm_apply = 0;
    a->dirty = 1;
}

int main(int argc, char **argv)
{
    odh_app app;
    odh_guard guard;
    odh_input in;
    App a;
    XSetWindowAttributes swa;
    double next_check = 0;

    const char *mode = argc == 3 && !strcmp(argv[1], "--mode") ? argv[2] : "";
    const char *id, *window;
    if (strcmp(mode, "carplay") && strcmp(mode, "androidauto")) {
        fprintf(stderr, "usage: projection --mode carplay|androidauto\n");
        return ODH_EXIT_ERROR;
    }
    memset(&a, 0, sizeof(a));
    a.android_auto = mode[0] == 'a';
    a.title = a.android_auto ? "Android Auto" : "CarPlay";
    id = a.android_auto ? "android-auto" : "carplay";
    window = a.android_auto ? "OpenDH Android Auto" : "OpenDH CarPlay";
    snprintf(a.dir, sizeof(a.dir), SETTINGS "/%s", id);
    if (odh_app_init(&app, id, ODH_APP_SINGLE | ODH_APP_PDEATHSIG, stdout) != 0) return ODH_EXIT_ERROR;
    if (!settings_dir(&a)) {
        odh_app_leave(&app, ODH_LEAVE_ERROR, "no settings folder");
        return odh_app_finish(&app);
    }
    a.link.fd = -1;
    a.st.ocbm_policy = -1;
    XInitThreads();
    a.dpy = XOpenDisplay(NULL);
    if (!a.dpy) { odh_app_leave(&app, ODH_LEAVE_ERROR, "no X display"); return odh_app_finish(&app); }
    if (odh_guard_camera_up(a.dpy)) {
        odh_app_leave(&app, ODH_LEAVE_CAMERA, "camera up at start");
        XCloseDisplay(a.dpy);
        return odh_app_finish(&app);
    }
    memset(&swa, 0, sizeof(swa));
    swa.override_redirect = True;
    swa.background_pixel = C_CHARCOAL;
    swa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | StructureNotifyMask;
    a.win = XCreateWindow(a.dpy, DefaultRootWindow(a.dpy), 0, 0, ODH_UI_W, ODH_UI_H, 0, CopyFromParent,
                          InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
    XStoreName(a.dpy, a.win, window);
    XMapRaised(a.dpy, a.win);
    XSync(a.dpy, False);
    odh_guard_init(&guard, a.dpy, a.win);
    if (look_open(&a.ui, a.dpy, a.win) != 0) {
        odh_app_leave(&app, ODH_LEAVE_ERROR, "cannot draw");
        XCloseDisplay(a.dpy);
        return odh_app_finish(&app);
    }
    printf("[odh] %s renderer: software (Heritage)\n", id);
    fflush(stdout);
    odh_input_open(&in, id, stdout);
    refresh(&a);
    ocbm_connect(&a);
    /* Opening the app starts its session. Taking the adapter from another mode needs a press. */
    if (!a.st.running && !a.st.use_ocbm) restart_frontend(&a);
    a.dirty = 1;
    odh_tap tap = {0};

    while (!odh_app_should_stop(&app)) {
        struct pollfd p = { ConnectionNumber(a.dpy), POLLIN, 0 };
        odh_key k;
        int recheck = 0;
        poll(&p, 1, 50);
        a.acted = 0;
        while (XPending(a.dpy)) {
            XEvent ev;
            XNextEvent(a.dpy, &ev);
            if (odh_guard_event(&guard, &ev)) recheck = 1;
            if (ev.type == Expose) a.dirty = 1;
            /* On release, so a held finger starts nothing. */
            if ((ev.type == ButtonPress || ev.type == ButtonRelease) && ev.xbutton.button == Button1 &&
                odh_tap_event(&tap, ev.type == ButtonPress, !a.acted, ev.xbutton.time, ev.xbutton.x,
                              ev.xbutton.y)) {
                int ids[MAX_ROWS], n = page_rows(&a, ids), i, x, y, w, h;
                for (i = 0; i < n; i++) {
                    row_rect(ids[i], i, &x, &y, &w, &h);
                    if (tap.x < x || tap.x >= x + w || tap.y < y || tap.y >= y + h) continue;
                    a.focus = i;
                    a.acted = 1;
                    activate(&a, &app, i);
                    break;
                }
            }
        }
        while (!app.reason && odh_input_poll(&in, &k))
            if (!odh_app_key(&app, k.cls, k.code)) on_key(&a, &app, &k);
        if (app.reason) break;
        if (recheck || odh_ui_now() >= next_check) {
            char detail[96];
            int v = odh_guard_check(&guard, detail, sizeof(detail));
            next_check = odh_ui_now() + 1.0;
            if (v != ODH_GUARD_OK) { odh_app_leave(&app, odh_guard_name(v), detail); break; }
            refresh(&a);
        }
        finish_restart(&a);
        if (a.started_at && odh_ui_now() - a.started_at > 3.0) {
            int foreign, aa;
            a.started_at = 0;
            if (!a.starting && !find_frontend(&foreign, &aa)) {
                char why[128];
                snprintf(why, sizeof(why), "%s stopped right after starting. Use HOME, then Repair.",
                         a.title);
                start_failed(&a, why);
                a.dirty = 1;
            }
        }
        /* A phone that connects while the driver is in Settings: leaving them must not jump. */
        if (a.settings_page && !a.starting && !strcmp(a.st.link, "active")) a.show_when_ready = 0;
        if (a.show_when_ready && !a.settings_page && !a.starting && a.st.running && !a.st.other_mode
                && !strcmp(a.st.link, "active")) {
            a.show_when_ready = 0;
            open_session(&app);
        }
        if (a.dirty) draw(&a);
    }

    odh_app_hide(&app, NULL, NULL, a.dpy, a.win);
    odh_input_close(&in);
    ocbm_close(&a.link);
    look_close(&a.ui);
    XDestroyWindow(a.dpy, a.win);
    XCloseDisplay(a.dpy);
    return odh_app_finish(&app);
}
