/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* When does a screensaver leave, and what does it tell CarPlay? The whole real program on an
 * in-memory X server and a GL that draws nothing. Every buffer swap moves the clock 20 ms, so
 * each case is quick and exact. The four programs run the same cases. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include "ss_rules.h"
#include "fake_x.h"
#undef main
int saver_main(int argc, char **argv);
extern int fake_egl_fails, fake_shader_fails, fake_draws;

typedef struct {
    const char *name;
    const char *env;            /* variable set to 1                            */
    const char *state;          /* the frontend's state file, NULL: no frontend */
    const char *start;          /* a window already up, or "egl", "shader"      */
    double at;                  /* seconds after the first frame                */
    const char *what;           /* what happens then                            */
    int rc, show;               /* expected exit code; CarPlay asked back?      */
    double by;                  /* must have ended this long after `at`         */
    int hide;                   /* CarPlay asked to hide?                       */
} test_case;

#define SHOWN "carplay=active\nhidden=0\ncamera=0\n"
#define HIDDEN "carplay=active\nhidden=1\ncamera=0\n"
#define LOG(s) "log:[keys] " s "\n"
static const test_case CASES[] = {
    { "tap, CarPlay was shown",        NULL, SHOWN, NULL, 1, "tap", 0, 1, 0.3, 1 },
    { "tap, CarPlay was hidden",       NULL, HIDDEN, NULL, 1, "tap", 0, 0, 0.3, 1 },
    { "tap, no frontend",              NULL, NULL, NULL, 1, "tap", 0, 0, 0.3, 1 },
    { "tap, from a launcher",          "AO_DRIVE", SHOWN, NULL, 1, "tap", 0, 1, 0.3, 1 },
    { "hold, from a picker",           "SS_APP", HIDDEN, NULL, 1, "press", RC_SETTINGS, 0, 0.9, 1 },
    { "hold, on its own",              NULL, SHOWN, NULL, 1, "press", 0, 1, 0.9, 1 },
    { "X key",                         NULL, SHOWN, NULL, 1, "key", 0, 1, 0.1, 1 },
    { "HOME",                          NULL, SHOWN, NULL, 1, LOG("physical HOME pressed -> yielding to the factory UI"), 0, 0, 0.1, 1 },
    { "HOME, from a launcher",         "AO_DRIVE", SHOWN, NULL, 1, LOG("physical HOME pressed -> yielding to the factory UI"), RC_FACTORY, 0, 0.1, 1 },
    { "factory button, from a picker", "SS_APP", HIDDEN, NULL, 1, LOG("key 50 (native UI in control - forwarded)"), RC_FACTORY, 0, 0.1, 1 },
    { "knob push",                     "AO_DRIVE", SHOWN, NULL, 1, LOG("key 82 -> command 105"), 0, 1, 0.1, 1 },
    { "wheel button",                  "AO_DRIVE", SHOWN, NULL, 1, LOG("key 64 -> command 204"), 0, 1, 0.1, 1 },
    { "camera window",                 NULL, SHOWN, NULL, 1, "win:AppCamera", 0, 0, 0.2, 1 },
    { "camera window, from a launcher", "AO_DRIVE", SHOWN, NULL, 1, "win:AppCamera", RC_FACTORY, 0, 0.2, 1 },
    { "camera=1 from the frontend",    "SS_APP", SHOWN, NULL, 1, "state:hidden=1\ncamera=1\n", RC_FACTORY, 0, 0.6, 1 },
    { "factory screen over it",        "AO_DRIVE", SHOWN, NULL, 3, "win:AppRadio", RC_FACTORY, 0, 0.2, 1 },
    { "factory screen in the first 2 s", NULL, SHOWN, NULL, 0.5, "win:AppRadio", 0, 0, 1.7, 1 },
    { "small window over it, then stop", NULL, SHOWN, NULL, 3, "small+term", 0, 1, 1.2, 1 },
    { "SIGTERM",                       NULL, SHOWN, NULL, 1, "term", 0, 1, 0.1, 1 },
    { "camera window before the start", NULL, SHOWN, "AppCamera", 0, NULL, 6, 0, 0, 0 },
    { "camera=1 before the start",     NULL, "hidden=0\ncamera=1\n", NULL, 0, NULL, 6, 0, 0, 0 },
    { "no EGL",                        NULL, SHOWN, "egl", 0, NULL, 4, 1, 0, 1 },
    { "a shader does not compile",     NULL, SHOWN, "shader", 0, NULL, 5, 1, 0, 1 },
};

static const test_case *now_case;
static double now = 100.0, first = -1.0, done_at;
static int events[4], nevents, acted, small_done, first_draws, most_draws;

/* compiled with -Dclock_gettime=fake_clock_gettime */
int clock_gettime(clockid_t id, struct timespec *ts)
{ (void)id; ts->tv_sec = (time_t)now; ts->tv_nsec = (long)((now - (double)ts->tv_sec) * 1e9); return 0; }
int XPending(Display *d) { (void)d; return nevents; }
int XNextEvent(Display *d, XEvent *e)
{ (void)d; e->type = events[0]; memmove(events, events + 1, sizeof(events) - sizeof(events[0])); nevents--; return 0; }
XErrorHandler XSetErrorHandler(XErrorHandler h) { (void)h; return NULL; }

static void put(const char *path, const char *text, const char *mode)
{ FILE *f = fopen(path, mode); if (!f) { perror(path); _exit(98); } fputs(text, f); fclose(f); }

void fake_frame(void)
{
    static int last;
    const char *w = now_case->what;
    now += 0.02;
    if (first < 0) { first = now; first_draws = fake_draws; }
    else if (fake_draws - last > most_draws) most_draws = fake_draws - last;
    last = fake_draws;
    done_at = now - first;
    if (done_at > 15.0) { fprintf(stderr, "still running after 15 s\n"); _exit(99); }
    if (acted && !strcmp(w, "small+term") && !small_done && done_at > now_case->at + 1.0) { small_done = 1; raise(SIGTERM); }
    if (acted || done_at < now_case->at) return;
    acted = 1;
    if (!strcmp(w, "tap")) { events[nevents++] = ButtonPress; events[nevents++] = ButtonRelease; }
    else if (!strcmp(w, "press")) events[nevents++] = ButtonPress;
    else if (!strcmp(w, "key")) events[nevents++] = KeyPress;
    else if (!strcmp(w, "term")) raise(SIGTERM);
    else if (!strcmp(w, "small+term")) fake_x_window("AppVolume", 400, 200, 1);
    else if (!strncmp(w, "win:", 4)) fake_x_window(w + 4, 1280, 720, 1);
    else if (!strncmp(w, "log:", 4)) put(SS_RUNLOG, w + 4, "a");
    else if (!strncmp(w, "state:", 6)) put(CP_STATE, w + 6, "w");
}

/* In a child process: the programs keep their state in static variables. */
static int run_case(const test_case *c)
{
    char *argv[] = { "saver", "--carplay", "--demo", NULL };
    Window root, parent, *kids;
    unsigned before, after;
    int rc;
    now_case = c;
    unlink(CP_HIDE); unlink(CP_SHOW); unlink(CP_STATE);
    unsetenv("SS_APP"); unsetenv("AO_DRIVE");
    if (c->env) setenv(c->env, "1", 1);
    if (c->state) put(CP_STATE, c->state, "w");
    /* an old press must not count: the log is followed from its end */
    put(SS_RUNLOG, "[keys] physical HOME pressed\n", "w");
    fake_x_window("AppHomeMenu", 1280, 720, 1);
    if (c->start && !strcmp(c->start, "egl")) fake_egl_fails = 1;
    else if (c->start && !strcmp(c->start, "shader")) fake_shader_fails = 1;
    else if (c->start) fake_x_window(c->start, 1280, 720, 1);
    XQueryTree(NULL, 0, &root, &parent, &kids, &before);
    rc = saver_main(3, argv);
    fflush(stdout);
    if (rc != c->rc) { fprintf(stderr, "exit %d, expected %d\n", rc, c->rc); return 1; }
    if ((access(CP_HIDE, F_OK) == 0) != c->hide) { fprintf(stderr, "hide request: expected %d\n", c->hide); return 1; }
    if ((access(CP_SHOW, F_OK) == 0) != c->show) { fprintf(stderr, "show request: expected %d\n", c->show); return 1; }
    if (!c->what) return 0;
    XQueryTree(NULL, 0, &root, &parent, &kids, &after);
    if (after > before + (strstr(c->what, "win:") || strstr(c->what, "small") ? 1 : 0)) { fprintf(stderr, "its window is still there\n"); return 1; }
    if (!acted || done_at > c->at + c->by + 0.021) { fprintf(stderr, "ended %.2f s after the start, event at %.2f\n", done_at, c->at); return 1; }
    if (!strcmp(c->what, "win:AppRadio") && done_at < 1.9) { fprintf(stderr, "no grace period\n"); return 1; }
    /* The camera is only seen between frames, so the first one may not do extra work. */
    if (first_draws > most_draws) { fprintf(stderr, "the first frame draws %d times, later ones at most %d\n", first_draws, most_draws); return 1; }
    if (!fake_draws) { fprintf(stderr, "nothing was drawn\n"); return 1; }
    return 0;
}

int main(void)
{
    unsigned i, bad = 0, n = sizeof(CASES) / sizeof(CASES[0]);
    mkdir(SS_TMP, 0700); mkdir(SS_FRONTEND, 0700); mkdir(SS_HOME, 0700);
    for (i = 0; i < n; i++) {
        int st = 0;
        pid_t p;
        fflush(stdout);
        p = fork();
        if (p == 0) _exit(run_case(&CASES[i]));
        waitpid(p, &st, 0);
        if (st) { bad++; printf("FAILED: %s (status %x)\n", CASES[i].name, (unsigned)st); }
    }
    printf("%u cases, %u failed\n", n, bad);
    return bad != 0;
}
