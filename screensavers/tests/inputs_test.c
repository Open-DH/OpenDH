/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* Settings, input files, key classes and the frontend's log lines, on the real source. */
#undef NDEBUG
#include <assert.h>
#ifdef SPACE
#define main saver_main
#include "ss_space.c"
#undef main
#else
#include "sshost.c"
#endif

void fake_frame(void) { }
XErrorHandler XSetErrorHandler(XErrorHandler h) { (void)h; return NULL; }
static void put(const char *path, const char *text)
{ FILE *f = fopen(path, "w"); assert(f); fputs(text, f); fclose(f); }

#ifdef SPACE
static void inputs(void)
{
    conf_t c;
    drive_t d = { 7.0, 1.0 };
    file_drive("missing", &d);
    assert(d.speed_kmh == 7.0 && d.yaw_dps == 1.0);          /* no file: keep the last */
    put("in", "junk"); file_drive("in", &d);
    assert(d.speed_kmh == 7.0);
    put("in", "88.5 -3"); file_drive("in", &d);
    assert(d.speed_kmh == 88.5 && d.yaw_dps == -3.0);
    put("in", "9999 -9999"); file_drive("in", &d);
    assert(d.speed_kmh == 250.0 && d.yaw_dps == -60.0);
    put("c", "# x\nclock=0\nclock_style=corner\nreaction=1.5\ncolor=night\nutc_offset_min=-300\nother=1\n");
    conf_read("c", &c);
    assert(!c.clock && c.clock_style == 2 && c.reaction == 1.5 && c.color == 1 && c.have_offset && c.offset_min == -300);
    put("c", "reaction=99\nutc_offset_min=9999\n");
    conf_read("c", &c);
    assert(c.reaction <= 2.0 && !c.have_offset);             /* out of range: the default */
}
#else
static void inputs(void)
{
    ss_conf_t c;
    ss_in_t in;
    struct timeval old[2] = { { 1000, 0 }, { 1000, 0 } };
    memset(&in, 0, sizeof(in));
    file_drive("missing", &in);
    assert(in.speed_kmh == 0.0);
    put("in", "9999 9999"); file_drive("in", &in);
    assert(in.speed_kmh == 250.0 && in.yaw_dps == 60.0);
    put("sig", "other=1\nmusic=0.5\n"); file_signals("sig", &in);
    assert(in.have_music && in.music == 0.5);
    in.have_music = 0;
    assert(!utimes("sig", old)); file_signals("sig", &in);
    assert(!in.have_music);                                  /* a stale file is unknown */
    setenv("SS_CONF_DIR", ".", 1);
    put("river.conf", "reaction=0.5\nbright=9\nmusic=0\n");
    conf_read("ss_river", &c);
    assert(c.reaction == 0.5 && c.bright == 1.0 && !c.music);
}
#endif

static void press(int fd, int type, int code, int value)
{
    struct hk_input_event e;
    memset(&e, 0, sizeof(e));
    e.type = (unsigned short)type; e.code = (unsigned short)code; e.value = value;
    assert(write(fd, &e, sizeof(e)) == (ssize_t)sizeof(e));
}

static void keys(void)
{
    hk_watch w;
    int p[2], code;
    assert(hk_class(37) == HK_HOME && hk_class(82) == HK_KNOB && hk_class(59) == HK_WHEEL);
    assert(hk_class(50) == HK_NAV && hk_class(0) == HK_NONE);
    assert(hk_log_line("[keys] SIRI button down") == HK_WHEEL);
    assert(hk_log_line("[keys] SIRI button up") == HK_NONE);
    assert(hk_log_line("[keys] unmapped key code 37 (press)") == HK_HOME);
    assert(hk_log_line("[keys] key 50 -> SHOW CARPLAY") == HK_NAV);
    assert(hk_log_line("[keys] key 50 swallowed (keymap none)") == HK_WHEEL);
    assert(hk_log_line("[keys] GRAB released (idle)") == HK_NONE);
    assert(hk_log_line("[audio] key 37") == HK_NONE);

    memset(&w, 0, sizeof(w));
    w.logfd = -1;
    assert(!pipe(p) && !fcntl(p[0], F_SETFL, O_NONBLOCK));
    w.fd[0] = p[0]; w.nfd = 1;
    assert(hk_poll(&w, &code) == HK_NONE && code == -1);
    press(p[1], 1, 37, 0); press(p[1], 1, 82, 2);            /* release, repeat */
    assert(hk_poll(&w, &code) == HK_NONE);
    press(p[1], 2, 8, -1);
    assert(hk_poll(&w, &code) == HK_KNOB);
    press(p[1], 1, 82, 1); press(p[1], 1, 37, 1); press(p[1], 1, 59, 1);
    assert(hk_poll(&w, &code) == HK_HOME && code == 37);     /* the strongest wins */
    hk_close(&w);
}

int main(void)
{
    inputs();
    keys();
    puts("inputs and keys ok");
    return 0;
}
