/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/* A worker thread that cannot start must leave nothing open. Built once per module with
 * -DFAIL_AUDIO, -DFAIL_TOUCH, -DFAIL_KEYS or -DFAIL_ROUTE. */
#define pthread_create fail_worker
#if defined(FAIL_AUDIO)
#include "audio.c"
#elif defined(FAIL_TOUCH)
#define ioctl fake_ioctl
#include "touch.c"
#undef ioctl
#elif defined(FAIL_KEYS)
#include "keys.c"
#else
#define fork fake_fork
#define execlp fake_execlp
#include "audio_route.c"
#undef fork
#undef execlp
#endif
#undef pthread_create
#include <assert.h>
#include <stdarg.h>
int fail_worker(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *u)
{ (void)t; (void)a; (void)fn; (void)u; return EAGAIN; }

#if defined(FAIL_AUDIO)
static int closed;
int snd_pcm_open(snd_pcm_t **p, const char *n, snd_pcm_stream_t s, int m)
{ (void)n; (void)s; (void)m; *p = (snd_pcm_t *)1; return 0; }
int snd_pcm_set_params(snd_pcm_t *p, snd_pcm_format_t f, snd_pcm_access_t a, unsigned c, unsigned r, int s, unsigned l)
{ (void)p; (void)f; (void)a; (void)c; (void)r; (void)s; (void)l; return 0; }
int snd_pcm_close(snd_pcm_t *p) { assert(p == (snd_pcm_t *)1); ++closed; return 0; }
int main(void)
{
    assert(audio_start("fake", 48000, 2) == -1);
    assert(!audio_active() && !g_rb_ready && !g_running && closed == 1);
#elif defined(FAIL_TOUCH)
int fake_ioctl(int fd, unsigned long req, ...)
{
    va_list a; struct input_absinfo *info; (void)fd; (void)req;
    va_start(a, req); info = va_arg(a, struct input_absinfo *); va_end(a);
    memset(info, 0, sizeof(*info)); info->maximum = 100; return 0;
}
int main(void)
{
    assert(touch_start("/dev/null", 1280, 720, 0, 0, 1280, 720, NULL, NULL) == -1);
    assert(!touch_active() && !g_running && !g_thread_started);
#elif defined(FAIL_KEYS)
int cpc_session_send_command(cpc_session *s, uint32_t c) { (void)s; (void)c; return 0; }
void audio_set_gain(float g) { (void)g; }
int main(void)
{
    keys_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.hardkey_dev = cfg.dial_dev = "/dev/null";
    assert(keys_start(&cfg) == -1);
    assert(g_hk_fd == -1 && g_dial_fd == -1 && !g_running);
#else
extern pid_t fork(void);
static int fail_fork = 1;
pid_t fake_fork(void) { return fail_fork ? -1 : fork(); }
int fake_execlp(const char *f, const char *a, ...) { (void)f; (void)a; return -1; }
int main(void)
{
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent-test", 1);
    assert(audio_route_init() == -1);
    assert(g_mon_pid == -1 && !g_mon_stdout && !g_running);
    fail_fork = 0;
    assert(audio_route_init() == -1);
    assert(g_mon_pid == -1 && !g_mon_stdout && !g_running && !g_mon_started);
#endif
    puts("PASS worker start failure cleaned up");
    return 0;
}
