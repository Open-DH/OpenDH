/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: Apache-2.0 OR MIT */
/*
 * exclusive_input.c - bounded console takeover with four proven release paths.
 * See exclusive_input.h. No X server, kernel device or root is needed for
 * excl_selftest().
 */
#define _GNU_SOURCE

#include "odh_exclusive_input.h"

#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/time.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/syscall.h>
#include <unistd.h>

/* ------------------------------------------------------------ real backend */

static long real_now_ms(void *ctx)
{
    struct timespec ts;
    (void)ctx;
    if (syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &ts) != 0) return 0;
    /* Wrap-safe comparisons below also work on the HU's 32-bit long. */
    return (long)((unsigned long)ts.tv_sec * 1000UL + ts.tv_nsec / 1000000UL);
}

static int real_grab(int fd, int on, void *ctx)
{
    int v = on ? 1 : 0;
    (void)ctx;
    if (fd < 0) return -1;
    return ioctl(fd, EVIOCGRAB, v);
}

static int real_inject(void *ctx, int raw_code, int value)
{
    xf_t *xf = (xf_t *)ctx;
    return xf_forward_key(xf, raw_code, value) >= 0 ? 0 : -1;
}

static void real_sync(void *ctx)
{
    xf_t *xf = (xf_t *)ctx;
    if (xf->dpy) XSync(xf->dpy, False);
}

/* --------------------------------------------------------------- lifecycle */

void excl_init(excl_t *e, FILE *log)
{
    memset(e, 0, sizeof *e);
    e->dial_fd = e->key_fd = -1;
    e->grab_ioctl = real_grab;
    e->inject_key = real_inject;
    e->inject_ctx = &e->xf;
    e->sync = real_sync;
    e->sync_ctx = &e->xf;
    e->now_ms = real_now_ms;
    e->log = log ? log : stdout;
}

int excl_verify(excl_t *e, Display *dpy, int key_offset)
{
    /* Every raw code this unit is known to emit on the hard-key node (measured:
     * 37 HOME, 82 push, 69 long push, 72/80/75/77 nudges; plus the six hard
     * keys captured on the unit: 59/62/63/64/65/76). If any of them
     * cannot be injected, the factory would silently lose it while we hold the
     * grab, so verification fails and nothing is grabbed. */
    static const int micom_codes[] = { 37, 59, 62, 63, 64, 65,
                                       69, 72, 75, 76, 77, 80, 82 };
    int rc = xf_init(&e->xf, dpy, key_offset, micom_codes,
                     (int)(sizeof micom_codes / sizeof micom_codes[0]));
    e->forward_ok = (rc == 0);
    fprintf(e->log, "[hu] exclusive input: XTEST forward path %s\n",
            e->forward_ok ? "VERIFIED (grab allowed)"
                          : "NOT VERIFIED (grab refused; factory keeps the console)");
    return rc;
}

int excl_arm(excl_t *e, int dial_fd, int key_fd, long secs, int allow_unbounded)
{
    if (!e->forward_ok) {
        fprintf(e->log, "[hu] exclusive input: refusing to grab - XTEST forward "
                        "path was not verified\n");
        return -1;
    }
    if (e->active) {
        fprintf(e->log, "[hu] exclusive input: already armed\n");
        return -1;
    }
    if (secs <= 0 && !allow_unbounded) {
        fprintf(e->log, "[hu] exclusive input: refusing an UNBOUNDED grab "
                        "(DHAVN_MOSTManager cannot see the node while we hold it); "
                        "pass --grab-secs N or --grab-allow-unbounded\n");
        return -2;
    }

    e->dial_fd = dial_fd;
    e->key_fd = key_fd;
    /* The hard-key node first: it is the one a factory daemon also reads. */
    if (key_fd >= 0) {
        if (e->grab_ioctl(key_fd, 1, e->grab_ctx) != 0) {
            fprintf(e->log, "[hu] exclusive input: EVIOCGRAB keydev failed (%s)\n",
                    errno ? strerror(errno) : "backend refused");
            goto fail;
        }
        e->key_grabbed = 1;
    }
    if (dial_fd >= 0) {
        if (e->grab_ioctl(dial_fd, 1, e->grab_ctx) != 0) {
            fprintf(e->log, "[hu] exclusive input: EVIOCGRAB dial failed (%s)\n",
                    errno ? strerror(errno) : "backend refused");
            goto fail;
        }
        e->dial_grabbed = 1;
    }
    e->active = 1;
    e->arm_count++;
    e->deadline_ms = (secs > 0) ? (long)((unsigned long)e->now_ms(e->now_ctx) +
                                      (unsigned long)secs * 1000UL) : 0;
    fprintf(e->log, "[hu] exclusive input: armed keydev=%s dial=%s %s\n",
            (key_fd >= 0) ? "grabbed" : "n/a",
            (dial_fd >= 0) ? "grabbed" : "n/a",
            (secs > 0) ? "(bounded)" : "(UNBOUNDED, explicit override)");
    return 0;

fail:
    if (e->dial_grabbed) { e->grab_ioctl(e->dial_fd, 0, e->grab_ctx); e->dial_grabbed = 0; }
    if (e->key_grabbed)  { e->grab_ioctl(e->key_fd, 0, e->grab_ctx);  e->key_grabbed = 0; }
    e->active = 0;
    fprintf(e->log, "[hu] exclusive input: grab FAILED -> rolled back, no takeover "
                    "(factory keeps the console)\n");
    return -3;
}

int excl_release(excl_t *e, const char *why)
{
    if (!e->active) return 0;
    xf_release_all(&e->xf);                 /* never leave a forwarded key stuck */
    if (e->dial_grabbed && e->dial_fd >= 0)
        e->grab_ioctl(e->dial_fd, 0, e->grab_ctx);
    if (e->key_grabbed && e->key_fd >= 0)
        e->grab_ioctl(e->key_fd, 0, e->grab_ctx);
    e->dial_grabbed = e->key_grabbed = 0;
    e->active = 0;
    e->deadline_ms = 0;
    e->release_count++;
    snprintf(e->last_release, sizeof e->last_release, "%s", why ? why : "?");
    fprintf(e->log, "[hu] exclusive input: released (%s) [releases=%ld]\n",
            e->last_release, e->release_count);
    return 1;
}

int excl_tick(excl_t *e)
{
    if (!e->active || e->deadline_ms == 0) return 0;
    if ((long)((unsigned long)e->now_ms(e->now_ctx) -
               (unsigned long)e->deadline_ms) < 0) return 0;
    excl_release(e, "grab-secs timeout");
    return 1;
}

int excl_home_deliver(excl_t *e, int home_code)
{
    int r1, r2, un = 0;
    if (!e->active) return 0;
    if (e->unmap_window) un = e->unmap_window(e->unmap_ctx);
    excl_release(e, "HOME");
    if (e->sync) e->sync(e->sync_ctx);
    r1 = e->inject_key ? e->inject_key(e->inject_ctx, home_code, 1) : -1;
    if (e->sync) e->sync(e->sync_ctx);
    r2 = e->inject_key ? e->inject_key(e->inject_ctx, home_code, 0) : -1;
    if (e->sync) e->sync(e->sync_ctx);
    fprintf(e->log, "[hu] exclusive input: HOME handed back via XTEST after unmap "
                    "(unmap_rc=%d down_rc=%d up_rc=%d)\n", un, r1, r2);
    return (r1 == 0 && r2 == 0) ? 0 : -1;
}

int excl_active(const excl_t *e) { return e->active; }

void excl_print_report(const excl_t *e, FILE *f)
{
    fprintf(f, "[hu] exclusive input: armed=%ld releases=%ld last_release=%s "
               "forward_ok=%d\n",
            e->arm_count, e->release_count,
            e->last_release[0] ? e->last_release : "(none)", e->forward_ok);
}

void excl_close(excl_t *e)
{
    excl_release(e, "close");
    xf_close(&e->xf);
}

/* --------------------------------------------------------------- selftest */

typedef struct {
    int  grabs[16];
    int  ngrabs;
    int  injects[32];
    int  ninj;
    long t;
    int  unmapped;
    int  unmap_calls;
    int  fail_fd;          /* grab this fd with on=1 -> fail */
} mock_t;

static int mock_grab(int fd, int on, void *ctx)
{
    mock_t *m = (mock_t *)ctx;
    if (on && fd == m->fail_fd) return -1;
    if (m->ngrabs < 16) m->grabs[m->ngrabs++] = on ? fd : -fd;
    return 0;
}

static int mock_inject(void *ctx, int raw_code, int value)
{
    mock_t *m = (mock_t *)ctx;
    if (m->ninj < 30) {
        m->injects[m->ninj++] = raw_code;
        m->injects[m->ninj++] = value;
    }
    return 0;
}

static void mock_sync(void *ctx) { (void)ctx; }

static int mock_unmap(void *ctx)
{
    mock_t *m = (mock_t *)ctx;
    m->unmapped = 1;
    m->unmap_calls++;
    return 0;
}

static long mock_now(void *ctx) { return ((mock_t *)ctx)->t; }

static int mock_count(const mock_t *m, int v)
{
    int i, c = 0;
    for (i = 0; i < m->ngrabs; i++)
        if (m->grabs[i] == v) c++;
    return c;
}

static void mock_attach(excl_t *e, mock_t *m, FILE *f)
{
    memset(m, 0, sizeof *m);
    m->t = 1000;
    m->fail_fd = -1;
    excl_init(e, f);
    e->grab_ioctl = mock_grab;
    e->grab_ctx = m;
    e->inject_key = mock_inject;
    e->inject_ctx = m;
    e->sync = mock_sync;
    e->sync_ctx = m;
    e->unmap_window = mock_unmap;
    e->unmap_ctx = m;
    e->now_ms = mock_now;
    e->now_ctx = m;
    e->forward_ok = 1;     /* the XTEST gate is exercised by --xtest-selftest */
}

static int g_st_fails;
static void st(const char *what, int cond, FILE *f)
{
    fprintf(f, "  %-56s %s\n", what, cond ? "PASS" : "FAIL");
    if (!cond) g_st_fails++;
}

int excl_selftest(FILE *f)
{
    excl_t e;
    mock_t m;
    int rc;

    g_st_fails = 0;
    fprintf(f, "[hu] grab-selftest: four release paths + the arm refusals "
               "(recording backend, no X/no device)\n");

    /* 1. normal exit (the cleanup path the main loop runs after break) */
    mock_attach(&e, &m, f);
    rc = excl_arm(&e, 4, 3, 900, 0);
    st("normal exit: arm succeeded", rc == 0 && excl_active(&e), f);
    st("normal exit: keydev grabbed", mock_count(&m, 3) == 1, f);
    st("normal exit: dial grabbed", mock_count(&m, 4) == 1, f);
    excl_release(&e, "process exit");
    st("normal exit: released exactly once", e.release_count == 1 && !excl_active(&e), f);
    st("normal exit: both grabs dropped",
       mock_count(&m, -3) == 1 && mock_count(&m, -4) == 1, f);
    excl_release(&e, "process exit again");
    st("normal exit: repeated release is a no-op", e.release_count == 1, f);

    /* 2. HOME: unmap first, release, then one complete stroke */
    mock_attach(&e, &m, f);
    rc = excl_arm(&e, 4, 3, 900, 0);
    rc = excl_home_deliver(&e, 37);
    st("HOME: stroke delivered and release succeeded", rc == 0, f);
    st("HOME: our window was unmapped before injection", m.unmapped == 1, f);
    st("HOME: released once", e.release_count == 1 && !excl_active(&e), f);
    st("HOME: injected one down+up stroke of code 37",
       m.ninj == 4 && m.injects[0] == 37 && m.injects[1] == 1 &&
       m.injects[2] == 37 && m.injects[3] == 0, f);
    st("HOME: grabs dropped before the stroke",
       mock_count(&m, -3) == 1 && mock_count(&m, -4) == 1, f);

    /* 3. signal: g_quit makes the loop exit, cleanup releases */
    mock_attach(&e, &m, f);
    rc = excl_arm(&e, 4, 3, 900, 0);
    excl_release(&e, "signal");
    st("signal: released exactly once", e.release_count == 1 && !excl_active(&e), f);
    st("signal: reason recorded", strcmp(e.last_release, "signal") == 0, f);

    /* 4. --grab-secs timeout */
    mock_attach(&e, &m, f);
    rc = excl_arm(&e, 4, 3, 1, 0);
    st("timeout: arm bounded", rc == 0 && e.deadline_ms == 2000, f);
    m.t = 1900;
    st("timeout: not released early", excl_tick(&e) == 0 && excl_active(&e), f);
    m.t = 2100;
    st("timeout: released at the deadline", excl_tick(&e) == 1 && !excl_active(&e), f);
    st("timeout: released exactly once with the timeout reason",
       e.release_count == 1 && strcmp(e.last_release, "grab-secs timeout") == 0, f);
    m.t = 3000;
    st("timeout: later ticks do not release again",
       excl_tick(&e) == 0 && e.release_count == 1, f);

    /* 5. design bound: unbounded grab refused unless explicitly overridden */
    mock_attach(&e, &m, f);
    rc = excl_arm(&e, 4, 3, 0, 0);
    st("unbounded grab refused by default", rc != 0 && !excl_active(&e), f);
    st("unbounded refusal issued no grab", m.ngrabs == 0, f);
    rc = excl_arm(&e, 4, 3, 0, 1);
    st("unbounded grab allowed with the explicit override",
       rc == 0 && excl_active(&e) && e.deadline_ms == 0, f);
    excl_release(&e, "test end");

    /* 6. partial grab failure rolls the other grab back */
    mock_attach(&e, &m, f);
    m.fail_fd = 4;
    rc = excl_arm(&e, 4, 3, 900, 0);
    st("partial failure: arm fails", rc != 0 && !excl_active(&e), f);
    st("partial failure: the successful keydev grab was dropped",
       mock_count(&m, 3) == 1 && mock_count(&m, -3) == 1, f);
    st("partial failure: no release counted (nothing was left held)",
       e.release_count == 0, f);

    fprintf(f, "[hu] grab-selftest: %s (%d failure(s))\n",
            g_st_fails ? "FAIL" : "PASS", g_st_fails);
    return g_st_fails ? 1 : 0;
}
