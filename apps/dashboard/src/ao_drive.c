/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ao_drive.c — APPS dashboard entry point.
 *
 * Responsibilities:
 *   - parse options and scan applet manifests
 *   - open the X display, create a panel-sized override-redirect window
 *   - run the event loop: X events, bounded exclusive evdev input, a scripted
 *     scenario driver (offline proof), child-applet reaping, clock tick
 *   - launch applets and take control back when they exit
 *   - present only damaged rectangles (see ad_gfx.c)
 *
 * The installed wrapper enables a bounded cooperative input loan and yields
 * CarPlay through the existing source API. Scenario/debug use stays offline.
 */
#include "ad.h"
#include "odh_exclusive_input.h"
#include "odh_route.h"
#include "odh_input_lease.h"
#include "ad_scene.h"
#include "odh_push.h"
#include "odh_grab_watch.h"
#include "odh_popup.h"
#include "odh_hardkeys.h"

#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>

#include <dirent.h>
#include <sys/stat.h>
#include <sys/file.h>

/* ================================================================== context */

typedef struct {
    ADGfx   g;
    ADOpts  o;
    ADUi    ui;
    ADApplet ap[AD_MAX_APPLETS];
    int     napplets;
    int     cols;

    ADState state;
    pid_t   child;
    char    child_id[AD_APPLET_ID_MAX];
    int     pending_home;
    int     child_manages_input;
    int     touch_only;

    int     knob_fd;
    int     key_fd;
    odh_push push;               /* a push counts when it comes up, a long push at once */
    excl_t input;
    odh_watch watch;             /* lets the grab go if this process cannot */
    int yielded;                 /* a factory pop-up is over us: it has the console */
    long long next_popup_ms;
    odh_tap tap;                 /* a tap is short and stays put */
    arcade_route route;

    int     seq;
    long long start_ms;
    long long last_clock_check_ms;
    int     need_render;
    int     exit_code;
    int     presses;

    int     press_index;
    int     press_was_selected;

    /* GPU scene (NULL = the X11 renderer) */
    ADScene *scene;
    long long next_frame_ms;     /* -1 = idle */
    int     launch_pending;      /* launch animation running */
    hk_watch hk;                 /* frontend run.log: buttons the factory got */
    int     nav_code;            /* forwarded factory button awaiting release */
    long long nav_deadline;
    char    post_route[24];      /* route= applet: ask ao-launchd after exit */
    char    shot_pending[1024];

    /* scenario */
    struct { char op[24]; long ms; char arg[512]; } sc[256];
    int     sc_n;
    int     sc_i;
    long long sc_due_ms;
    int     sc_active;

    int     shot_done;
} ADCtx;

static volatile sig_atomic_t g_stop = 0;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

static const char *state_name(ADState s)
{
    switch (s) {
    case AD_ST_APPLET:    return "APPLET";
    case AD_ST_EXIT:      return "EXIT";
    default:              return "DASHBOARD";
    }
}

static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("[ad] ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
    va_end(ap);
}

/* ============================================================ PPM capture */

static unsigned mask_shift(unsigned long m, int *bits)
{
    unsigned s = 0;
    int n = 0;
    if (!m) { *bits = 0; return 0; }
    while (!(m & 1UL)) { m >>= 1; s++; }
    while (m & 1UL) { m >>= 1; n++; }
    *bits = n;
    return s;
}

static int write_ppm_from_drawable(Display *dpy, Drawable d, int x, int y,
                                   int w, int h, const char *path)
{
    XImage *img;
    unsigned rs, gs, bs;
    int rb, gb, bb;
    FILE *f;
    int i, j;

    img = XGetImage(dpy, d, x, y, (unsigned)w, (unsigned)h, AllPlanes, ZPixmap);
    if (!img) {
        fprintf(stderr, "[ad] XGetImage failed for %s\n", path);
        return -1;
    }
    rs = mask_shift(img->red_mask, &rb);
    gs = mask_shift(img->green_mask, &gb);
    bs = mask_shift(img->blue_mask, &bb);

    f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "[ad] cannot write %s: %s\n", path, strerror(errno));
        XDestroyImage(img);
        return -1;
    }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (j = 0; j < h; j++) {
        for (i = 0; i < w; i++) {
            unsigned long p = XGetPixel(img, i, j);
            unsigned char px[3];
            unsigned rv = (unsigned)((p & img->red_mask) >> rs);
            unsigned gv = (unsigned)((p & img->green_mask) >> gs);
            unsigned bv = (unsigned)((p & img->blue_mask) >> bs);
            px[0] = rb >= 8 ? (unsigned char)(rv >> (rb - 8))
                            : (unsigned char)(rb ? (rv * 255) / ((1u << rb) - 1) : 0);
            px[1] = gb >= 8 ? (unsigned char)(gv >> (gb - 8))
                            : (unsigned char)(gb ? (gv * 255) / ((1u << gb) - 1) : 0);
            px[2] = bb >= 8 ? (unsigned char)(bv >> (bb - 8))
                            : (unsigned char)(bb ? (bv * 255) / ((1u << bb) - 1) : 0);
            fwrite(px, 1, 3, f);
        }
    }
    fclose(f);
    XDestroyImage(img);
    return 0;
}

/* ============================================================ UI / rendering */

static int layout(ADCtx *c, ADRect *t);
static int nav_key_exit(ADCtx *c, int code, const char *src);

static void mark_selection_damage(ADCtx *c, int old_sel, int new_sel)
{
    ADRect tiles[AD_MAX_APPLETS];
    int n = layout(c, tiles);
    if (old_sel >= 0 && old_sel < n) ad_dirty_mark(&c->g, tiles[old_sel]);
    if (new_sel >= 0 && new_sel < n) ad_dirty_mark(&c->g, tiles[new_sel]);
    ad_dirty_mark(&c->g, ad_ui_footer_rect());
}

static ADRect banner_rect(void)
{
    return ad_ui_banner_rect();
}

static void set_banner(ADCtx *c, const char *msg, int ms)
{
    snprintf(c->ui.banner, sizeof(c->ui.banner), "%s", msg);
    c->ui.banner_until_ms = ad_now_ms() + ms;
    ad_dirty_mark(&c->g, banner_rect());
    c->need_render = 1;
}

static void render(ADCtx *c)
{
    if (c->scene) {
        int wait;
        long long now = ad_now_ms();
        if (c->shot_pending[0]) {
            ad_scene_shot(c->scene, c->shot_pending);
            logf_("shot: %s (%dx%d, GPU frame)", c->shot_pending, c->g.panel_w, c->g.panel_h);
            c->shot_pending[0] = '\0';
        }
        wait = ad_scene_frame(c->scene, &c->ui, c->ap, c->napplets, now);
        c->next_frame_ms = wait < 0 ? -1 : now + wait;
        c->need_render = 0;
        return;
    }
    ad_ui_render(&c->g, c->ap, c->napplets, &c->ui, state_name(c->state),
                 (int)c->g.presents);
    c->need_render = 0;
}

static void present(ADCtx *c)
{
    if (!c->scene) ad_gfx_present(&c->g);
}

static int layout(ADCtx *c, ADRect *t)
{
    if (c->scene) return ad_scene_layout(c->napplets, t, &c->cols);
    return ad_ui_layout(c->napplets, t, &c->cols);
}

/* Plain HTTP/1.0 GET to the loopback launcher; logs the reply's first line. */
static int launcher_get(int port, const char *path)
{
    struct sockaddr_in sa;
    char req[160], buf[512];
    int fd, n, total = 0;
    struct timeval tv = { 3, 0 };
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        logf_("launcher %s: connect failed: %s", path, strerror(errno));
        close(fd); return -1;
    }
    n = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n", path);
    if (write(fd, req, (size_t)n) != n) { close(fd); return -1; }
    while (total < (int)sizeof buf - 1 && (n = (int)read(fd, buf + total, sizeof buf - 1 - total)) > 0)
        total += n;
    buf[total > 0 ? total : 0] = '\0';
    close(fd);
    {
        char *body = strstr(buf, "\r\n\r\n");
        char *eol = strchr(buf, '\r');
        if (eol) *eol = '\0';
        logf_("launcher %s -> %s %s", path, buf, body ? body + 4 : "");
    }
    return strstr(buf, " 200") ? 0 : -1;
}

/* ================================================================== actions */

/* The frontend log to watch: AO_HK_RUNLOG (offline tests), the real one in a
 * factory session, none otherwise. */
static const char *hk_runlog(const ADOpts *o)
{
    const char *p = getenv("AO_HK_RUNLOG");
    if (p && *p) return p;
    return o->factory_session ? NULL : "";
}

static void do_exit(ADCtx *c, int code, const char *why)
{
    logf_("exit: %s (code %d)", why, code);
    c->exit_code = code;
    c->state = AD_ST_EXIT;
}

static int input_arm(ADCtx *c)
{
    c->push.down = 0;
    c->yielded = 0;
    c->knob_fd = ad_knob_open(c->o.micom_dev);
    c->key_fd = ad_knob_open(c->o.key_dev);
    if (!c->o.xtest_forward) return 0;
    if (c->knob_fd < 0 || c->key_fd < 0 ||
        (!c->input.forward_ok && excl_verify(&c->input, c->g.dpy, 8)) ||
        excl_arm(&c->input, c->knob_fd, c->key_fd, 900, 0)) {
        logf_("exclusive input unavailable; leaving devices with factory");
        if (errno == EBUSY) {
            ad_knob_close(c->knob_fd); ad_knob_close(c->key_fd);
            c->knob_fd = c->key_fd = -1; c->touch_only = 1;
            logf_("touchscreen-only fallback; factory retains console");
            return 0;
        }
        return -1;
    }
    {
        int fds[2];
        fds[0] = c->knob_fd; fds[1] = c->key_fd;
        /* A grab nothing can let go of if we hang is not worth having. */
        if (odh_watch_start(&c->watch, fds, 2)) {
            logf_("no grab watchdog: touchscreen only, factory keeps the console");
            excl_release(&c->input, "no watchdog");
            ad_knob_close(c->knob_fd); ad_knob_close(c->key_fd);
            c->knob_fd = c->key_fd = -1; c->touch_only = 1;
        }
    }
    return 0;
}

static void input_close(ADCtx *c)
{
    odh_watch_stop(&c->watch);
    excl_release(&c->input, "dashboard handoff");
    ad_knob_close(c->knob_fd); ad_knob_close(c->key_fd);
    c->knob_fd = c->key_fd = -1;
}

static int unmap_dashboard(void *ctx)
{
    ADCtx *c = ctx;
    XUnmapWindow(c->g.dpy, c->g.win);
    XSync(c->g.dpy, False);
    return 0;
}

static void launch_selected(ADCtx *c)
{
    ADApplet *a;
    int e = 0;
    pid_t pid;

    if (c->napplets <= 0) return;
    a = &c->ap[c->ui.selected];
    if (a->route[0]) {
        logf_("launch %s: launcher route /launch/%s after the dashboard exits", a->id, a->route);
        snprintf(c->post_route, sizeof c->post_route, "%s", a->route);
        ad_state_write(&c->o, "exited", NULL, 0, c->ui.selected, c->napplets,
                       ++c->seq, a->id);
        do_exit(c, 0, "route applet");
        return;
    }
    if (c->touch_only && !a->manages_input && !a->touch_ok) {
        set_banner(c, "This applet requires console controls", 2600); return;
    }

    if (!a->installed) {
        char msg[160];
        snprintf(msg, sizeof(msg), "%s is NOT INSTALLED (%s)", a->id,
                 a->exec[0] ? a->exec : "no exec=");
        logf_("launch refused: %s", msg);
        set_banner(c, msg, 2600);
        return;
    }

    /* Drop the dashboard's grabs and descriptors BEFORE the child can open them.
     * Reopening on return also discards queued input from the entire game. */
    input_close(c);
    unmap_dashboard(c);
    c->child_manages_input = a->manages_input;
    if (c->o.factory_session && c->child_manages_input) ai_release();
    ar_poll(&c->route);
    {
        char baseline[32];
        snprintf(baseline, sizeof baseline, "%d", c->route.baseline);
        setenv("AO_AUDIO_BASELINE", baseline, 1);
    }
    pid = ad_applet_spawn(a, &c->o, &e);
    if (pid < 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "launch FAILED: %s (%s)", a->id, strerror(e));
        logf_("%s", msg);
        set_banner(c, msg, 2600);
        if (c->o.factory_session && c->child_manages_input &&
            (ai_take() || (ar_frontend_present() && ai_wait_ack(1200)))) {
            do_exit(c, 4, "input loan recovery failed"); return;
        }
        c->child_manages_input = 0;
        XMapRaised(c->g.dpy, c->g.win);
        ad_dirty_all(&c->g);
        if (c->scene) { ad_scene_intro(c->scene, ad_now_ms()); c->need_render = 1; }
        if (input_arm(c)) do_exit(c, 4, "input reacquire failed");
        return;
    }

    c->child = pid;
    snprintf(c->child_id, sizeof(c->child_id), "%s", a->id);
    c->state = AD_ST_APPLET;
    c->pending_home = 0;

    logf_("launch %s: pid=%d exec=%s args=[%s]", a->id, (int)pid, a->exec, a->args);
    logf_("launch env: AO_DRIVE=1 AO_APPLET_ID=%s AO_APPLET_DIR(exec dir) "
          "AO_DASHBOARD_PID=%d AO_PANEL=%dx%d AO_ROOT=%dx%d",
          a->id, (int)getpid(), c->o.panel_w, c->o.panel_h,
          c->o.root_w, c->o.root_h);
    if (a->env[0]) logf_("launch env(manifest): %s", a->env);

    /* hand the panel over: unmap before exec so the applet owns the screen */
    XUnmapWindow(c->g.dpy, c->g.win);
    XSync(c->g.dpy, False);
    ad_state_write(&c->o, "applet", a, pid, c->ui.selected, c->napplets,
                   ++c->seq, a->id);
}

/* The refusals launch_selected() would make, checked before the launch
 * animation so a refused tap never plays it.  Sets the banner. */
static int launch_allowed(ADCtx *c)
{
    const ADApplet *a;
    if (c->napplets <= 0) return 0;
    a = &c->ap[c->ui.selected];
    if (a->route[0]) return 1;
    if (c->touch_only && !a->manages_input && !a->touch_ok) {
        char msg[160];
        snprintf(msg, sizeof msg, "%s needs the console knob", a->name);
        set_banner(c, msg, 2600); return 0;
    }
    if (!a->installed) {
        char msg[160];
        snprintf(msg, sizeof msg, "%s is not installed", a->name);
        logf_("launch refused: %s (%s)", a->id, a->exec[0] ? a->exec : "no exec=");
        set_banner(c, msg, 2600); return 0;
    }
    return 1;
}

static void begin_launch(ADCtx *c)
{
    if (!c->scene) { launch_selected(c); return; }
    if (!launch_allowed(c)) return;
    ad_scene_launch(c->scene, c->ui.selected, ad_now_ms());
    c->launch_pending = 1;
    c->need_render = 1;
    logf_("launch animation: %s", c->ap[c->ui.selected].id);
}

/* Manager can change the registry while the dashboard is hidden. */
static void load_applets(ADCtx *c)
{
    int i;
    c->napplets = 0;
    /* ---- applets ---- */
    if (ad_applets_scan(c->o.applet_dir, c->ap, AD_MAX_APPLETS, &c->napplets) != 0)
        logf_("warning: no applet directory %s", c->o.applet_dir);
    {
        /* optional=1 manifests stay hidden until their exec is installed */
        int k = 0;
        for (i = 0; i < c->napplets; i++) {
            if (c->ap[i].optional && !c->ap[i].installed) {
                logf_("  hidden (optional, not installed): %s", c->ap[i].id);
                continue;
            }
            if (k != i) c->ap[k] = c->ap[i];
            k++;
        }
        c->napplets = k;
    }
    logf_("applets: %d manifest(s) in %s", c->napplets, c->o.applet_dir);
    for (i = 0; i < c->napplets; i++)
        logf_("  [%d] %-10s %-24s installed=%d exec=%s", i, c->ap[i].id,
              c->ap[i].name, c->ap[i].installed, c->ap[i].exec);
    c->ui.selected = 0;
    for (i = 0; i < c->napplets; i++)
        if (!strcmp(c->ap[i].id, c->child_id)) c->ui.selected = i;
    if (c->scene) ad_scene_bind(c->scene, c->ap, c->napplets);
}

static void resume_after_applet(ADCtx *c, int status)
{
    int rc = 0, sig = 0;

    if (WIFEXITED(status)) rc = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) sig = WTERMSIG(status);
    logf_("applet %s exited: rc=%d%s%s", c->child_id, rc,
          sig ? " signal=" : "", sig ? strsignal(sig) : "");

    c->child = 0;

    if (c->pending_home || rc == 20) {
        logf_("pending HOME -> exiting to the factory UI instead of resuming");
        do_exit(c, 0, "HOME during applet");
        return;
    }

    c->state = AD_ST_DASHBOARD;
    if (c->o.factory_session && c->child_manages_input) {
        if (ai_take() || (ar_frontend_present() && ai_wait_ack(1200))) {
            do_exit(c, 4, "input loan return failed"); return;
        }
        c->start_ms = ad_now_ms();
    }
    c->child_manages_input = 0;
    c->push.down = 0;
    load_applets(c);
    if (input_arm(c)) { do_exit(c, 4, "input reacquire failed"); return; }
    /* presses made inside the applet were the applet's: start from the log's end */
    hk_close(&c->hk);
    hk_open(&c->hk, 0, hk_runlog(&c->o), NULL);
    c->nav_code = -1;
    XMapRaised(c->g.dpy, c->g.win);
    XSync(c->g.dpy, False);

    /* the window's contents were discarded while unmapped -> FULL repaint */
    ad_dirty_all(&c->g);
    if (c->scene) ad_scene_intro(c->scene, ad_now_ms());
    c->need_render = 1;
    {
        char msg[160];
        if (rc || sig)
            snprintf(msg, sizeof msg, "%s stopped. Try again or return to the factory.", c->child_id);
        else
            snprintf(msg, sizeof(msg), "%s returned - dashboard resumed", c->child_id);
        set_banner(c, msg, 2600);
    }
    ad_state_write(&c->o, "dashboard", NULL, 0, c->ui.selected, c->napplets,
                   ++c->seq, c->napplets ? c->ap[c->ui.selected].id : "");
}

/*
 * The single action handler.  EV_KEY/EV_REL from the live evdev nodes, the X11
 * debug keys and the scenario file all funnel through here.
 */
static void dispatch(ADCtx *c, ADAction a, int steps, const char *src)
{
    if (a == AD_ACT_NONE || a == AD_ACT_OTHER) return;

    if (c->state == AD_ST_APPLET) {
        if (a == AD_ACT_HOME) {
            c->pending_home = 1;
            logf_("input(%s): HOME during applet -> latched, dashboard will exit "
                  "to the factory when the applet returns", src);
        } else {
            logf_("input(%s): %s ignored - applet owns the panel", src, ad_action_name(a));
        }
        return;
    }
    if (c->state != AD_ST_DASHBOARD) return;
    if (c->launch_pending && a != AD_ACT_HOME) return;

    if (a == AD_ACT_HOME) {
        if (excl_active(&c->input)) excl_home_deliver(&c->input, AD_KEY_HOME);
        ad_state_write(&c->o, "exited", NULL, 0, c->ui.selected, c->napplets,
                       ++c->seq, c->napplets ? c->ap[c->ui.selected].id : "");
        do_exit(c, 0, "HOME (37)");
        return;
    }
    if (a == AD_ACT_LONG_PUSH) {
        c->ui.help = !c->ui.help;
        logf_("input(%s): long-push(69) -> details overlay %s", src,
              c->ui.help ? "OPEN" : "CLOSED");
        ad_dirty_all(&c->g);
        c->need_render = 1;
        return;
    }
    if (a == AD_ACT_PUSH) {
        if (c->ui.help) {
            c->ui.help = 0;
            logf_("input(%s): push(82) -> close details overlay", src);
            ad_dirty_all(&c->g);
            c->need_render = 1;
            return;
        }
        logf_("input(%s): push(82) -> launch selected tile", src);
        begin_launch(c);
        return;
    }

    if (c->napplets <= 0) return;
    {
        int old = c->ui.selected;
        int n = c->napplets;
        int sel = old;
        ADRect t[AD_MAX_APPLETS];
        layout(c, t);
        if (strcmp(src, "touch")) {
            if (!c->ui.focus_visible) c->need_render = 1;
            c->ui.focus_visible = 1;
        }
        switch (a) {
        case AD_ACT_ROTATE:
            if (steps == 0) return;
            sel = old + steps;
            while (sel < 0) sel += n;
            while (sel >= n) sel -= n;
            break;
        case AD_ACT_UP:    sel = old - c->cols; break;
        case AD_ACT_DOWN:  sel = old + c->cols; break;
        case AD_ACT_LEFT:  sel = old - 1; break;
        case AD_ACT_RIGHT: sel = old + 1; break;
        default: return;
        }
        if (sel < 0 || sel >= n) {
            logf_("input(%s): %s -> no tile that way", src, ad_action_name(a));
            return;
        }
        if (sel != old) {
            c->ui.selected = sel;
            mark_selection_damage(c, old, sel);
            c->need_render = 1;
            logf_("input(%s): %s -> selected %d/%d (%s)", src, ad_action_name(a),
                  sel + 1, n, c->ap[sel].id);
            ad_state_write(&c->o, "dashboard", NULL, 0, sel, n, ++c->seq, c->ap[sel].id);
        }
    }
}

/* ============================================================ input pumping */

static void pump_knob(ADCtx *c)
{
    struct input_event evs[32];
    int fds[2];
    int k;

    fds[0] = c->key_fd;
    fds[1] = c->knob_fd;

    for (k = 0; k < 2; k++) {
        int fd = fds[k];
        if (fd < 0) continue;
        for (;;) {
            ssize_t n = read(fd, evs, sizeof(evs));
            size_t cnt, i;
            if (n <= 0) break;
            cnt = (size_t)n / sizeof(evs[0]);
            for (i = 0; i < cnt; i++) {
                int steps = 0;
                ADAction a;
                if (evs[i].type != EV_REL && evs[i].type != EV_KEY) continue;
                if (evs[i].type == EV_KEY && excl_active(&c->input)) {
                    int code = evs[i].code;
                    int ours = code == AD_KEY_PUSH || code == AD_KEY_LONG_PUSH ||
                        code == AD_KEY_NUDGE_UP || code == AD_KEY_NUDGE_DOWN ||
                        code == AD_KEY_NUDGE_LEFT || code == AD_KEY_NUDGE_RIGHT;
                    if (code != AD_KEY_HOME && !ours) {
                        if (xf_forward_key(&c->input.xf, code, evs[i].value) < 0) {
                            do_exit(c, 4, "factory key forwarding failed"); return;
                        }
                        /* A factory screen button: the factory acts on it under our
                         * window, so leave once its release is forwarded too. */
                        if (evs[i].value == 1 && hk_class(code) == HK_NAV && c->nav_code < 0) {
                            c->nav_code = code;
                            c->nav_deadline = ad_now_ms() + 1500;
                            logf_("input(evdev): factory button %d forwarded -> leaving", code);
                        } else if (evs[i].value == 0 && code == c->nav_code) {
                            do_exit(c, 0, "factory button");
                            return;
                        }
                        continue;
                    }
                }
                /* --rotate-only: act only on rotation and HOME; everything else
                 * is read (so nothing extra is lost) but deliberately ignored */
                if (c->o.rotate_only && evs[i].type == EV_KEY &&
                    evs[i].code != AD_KEY_HOME)
                    continue;
                if (evs[i].type == EV_KEY &&
                    (evs[i].code == AD_KEY_PUSH || evs[i].code == AD_KEY_LONG_PUSH)) {
                    if (!odh_push_key(&c->push, evs[i].code, evs[i].value,
                                      evs[i].time.tv_sec + evs[i].time.tv_usec / 1e6)) continue;
                    evs[i].value = 1;
                }
                a = ad_knob_decode(evs[i].type, evs[i].code, evs[i].value, &steps);
                if (a == AD_ACT_OTHER) {
                    if (evs[i].value == 1)
                        logf_("input(evdev): key=%d not ours -> factory", evs[i].code);
                    if (evs[i].type == EV_KEY && evs[i].value == 1 &&
                        nav_key_exit(c, evs[i].code, "evdev")) return;
                    continue;
                }
                dispatch(c, a, steps, "evdev");
                if (c->state != AD_ST_DASHBOARD) return;
            }
        }
    }
}

/* A factory screen button read without a grab: the factory already has it and
 * acts under our window, so leave. 1 when the dashboard is exiting. */
static int nav_key_exit(ADCtx *c, int code, const char *src)
{
    if (hk_class(code) != HK_NAV) return 0;
    logf_("input(%s): factory button %d -> leaving", src, code);
    do_exit(c, 0, "factory button");
    return 1;
}

static int tile_at(ADCtx *c, int x, int y)
{
    ADRect t[AD_MAX_APPLETS];
    int n = layout(c, t);
    int i;
    for (i = 0; i < n; i++)
        if (x >= t[i].x && x < t[i].x + t[i].w &&
            y >= t[i].y && y < t[i].y + t[i].h)
            return i;
    return -1;
}

static void pump_x(ADCtx *c)
{
    Display *dpy = c->g.dpy;
    while (XPending(dpy) > 0) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        switch (ev.type) {
        case VisibilityNotify:
            if (c->state == AD_ST_DASHBOARD && ev.xvisibility.state == VisibilityFullyObscured)
                do_exit(c, 0, "factory window covered dashboard");
            break;
        case Expose:
            ad_dirty_all(&c->g);
            c->need_render = 1;
            break;
        case KeyPress: {
            if (excl_active(&c->input)) break;
            KeySym ks = XLookupKeysym(&ev.xkey, 0);
            switch (ks) {
            case XK_Up:    dispatch(c, AD_ACT_UP, 0, "X11"); break;
            case XK_Down:  dispatch(c, AD_ACT_DOWN, 0, "X11"); break;
            case XK_Left:  dispatch(c, AD_ACT_LEFT, 0, "X11"); break;
            case XK_Right: dispatch(c, AD_ACT_RIGHT, 0, "X11"); break;
            case XK_Return: case XK_space:
                dispatch(c, AD_ACT_PUSH, 0, "X11"); break;
            case XK_l: dispatch(c, AD_ACT_LONG_PUSH, 0, "X11"); break;
            case XK_Home: dispatch(c, AD_ACT_HOME, 0, "X11"); break;
            case XK_Escape: case XK_q:
                do_exit(c, 0, "X11 quit"); break;
            default: break;
            }
            break;
        }
        case ButtonPress:
            odh_tap_event(&c->tap, 1, 1, ev.xbutton.time, ev.xbutton.x, ev.xbutton.y);
            if (c->scene) {
                int i;
                if (c->state != AD_ST_DASHBOARD || c->launch_pending) break;
                if (c->ui.help) { c->press_index = -2; break; }
                i = tile_at(c, ev.xbutton.x, ev.xbutton.y);
                c->press_index = i;
                if (i >= 0) {
                    ad_scene_press(c->scene, i, 1);
                    if (i != c->ui.selected) {
                        c->ui.selected = i;
                        logf_("input(touch): selected %d/%d (%s)", i + 1, c->napplets, c->ap[i].id);
                    }
                    c->ui.focus_visible = 0;
                    c->need_render = 1;
                }
                break;
            }
            {
            int i = tile_at(c, ev.xbutton.x, ev.xbutton.y);
            c->press_index = i;
            c->press_was_selected = (i >= 0 && i == c->ui.selected);
            if (i >= 0 && i != c->ui.selected) {
                int old = c->ui.selected;
                c->ui.selected = i;
                mark_selection_damage(c, old, i);
                c->need_render = 1;
                logf_("input(touch): selected %d/%d (%s)", i + 1, c->napplets, c->ap[i].id);
            }
            break;
        }
        case ButtonRelease:
            /* A held or dragged finger opens nothing. */
            if (!odh_tap_event(&c->tap, 0, 1, ev.xbutton.time, ev.xbutton.x, ev.xbutton.y))
                c->press_index = -1;
            if (c->scene) {
                int i = tile_at(c, ev.xbutton.x, ev.xbutton.y);
                ad_scene_press(c->scene, -1, 0);
                c->need_render = 1;
                if (c->press_index == -2 && c->ui.help) {
                    c->ui.help = 0;
                    logf_("input(touch): close details");
                } else if (i >= 0 && i == c->press_index) {
                    dispatch(c, AD_ACT_PUSH, 0, "touch");
                }
                c->press_index = -1;
                break;
            }
            {
            int i = tile_at(c, ev.xbutton.x, ev.xbutton.y);
            if (i >= 0 && i == c->press_index && c->press_was_selected)
                dispatch(c, AD_ACT_PUSH, 0, "touch");
            c->press_index = -1;
            break;
        }
        case ClientMessage:
            break;
        default:
            break;
        }
    }
}

/* ============================================================ scenario driver */

static int scenario_push(ADCtx *c, const char *line)
{
    char op[24];
    long ms = 0;
    char arg[512];
    int n;
    arg[0] = '\0';
    n = sscanf(line, "%23s %ld %511[^\n]", op, &ms, arg);
    if (n < 1) return 0;
    if (strcmp(op, "wait") == 0) {
        if (n < 2) return -1;
        snprintf(c->sc[c->sc_n].op, sizeof(c->sc[c->sc_n].op), "wait");
        c->sc[c->sc_n].ms = ms;
        c->sc[c->sc_n].arg[0] = '\0';
        c->sc_n++;
        return 0;
    }
    /* non-wait ops use the second token as their argument, not a ms value */
    {
        char a2[512];
        a2[0] = '\0';
        n = sscanf(line, "%23s %511[^\n]", op, a2);
        snprintf(c->sc[c->sc_n].op, sizeof(c->sc[c->sc_n].op), "%s", op);
        snprintf(c->sc[c->sc_n].arg, sizeof(c->sc[c->sc_n].arg), "%s", a2);
        c->sc[c->sc_n].ms = 0;
        c->sc_n++;
    }
    return 0;
}

static int scenario_load(ADCtx *c, const char *path)
{
    FILE *f = fopen(path, "r");
    char line[1024];
    if (!f) {
        fprintf(stderr, "[ad] scenario %s: %s\n", path, strerror(errno));
        return -1;
    }
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        size_t len;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || !*p) continue;
        len = strlen(p);
        while (len && (p[len - 1] == '\n' || p[len - 1] == '\r')) p[--len] = '\0';
        if (c->sc_n >= (int)(sizeof(c->sc) / sizeof(c->sc[0]))) break;
        scenario_push(c, p);
    }
    fclose(f);
    c->sc_active = c->sc_n > 0;
    c->sc_due_ms = ad_now_ms();
    logf_("scenario: %s (%d steps)", path, c->sc_n);
    return 0;
}

static void scenario_key(ADCtx *c, int code)
{
    int steps = 0;
    ADAction a = ad_knob_decode(EV_KEY, code, 1, &steps);
    char src[40];
    snprintf(src, sizeof(src), "scenario key=%d", code);
    if (a == AD_ACT_OTHER && c->state == AD_ST_DASHBOARD && nav_key_exit(c, code, src)) return;
    dispatch(c, a, steps, src);
}

static void scenario_step(ADCtx *c, const char *op, const char *arg, long ms)
{
    if (!strcmp(op, "wait")) {
        c->sc_due_ms = ad_now_ms() + ms;
        return;
    }
    if (!strcmp(op, "shot") || !strcmp(op, "shot_root")) {
        char path[1024];
        if (arg[0] == '/') snprintf(path, sizeof(path), "%s", arg);
        else snprintf(path, sizeof(path), "%s/%s", c->o.shot_dir ? c->o.shot_dir : ".", arg);
        if (!strcmp(op, "shot")) {
            if (c->state == AD_ST_APPLET) {
                logf_("shot: skipped (dashboard unmapped while applet runs): %s", path);
            } else if (c->scene) {
                snprintf(c->shot_pending, sizeof c->shot_pending, "%s", path);
                render(c);
            } else {
                if (write_ppm_from_drawable(c->g.dpy, c->g.win, 0, 0,
                                            c->g.panel_w, c->g.panel_h, path) == 0)
                    logf_("shot: %s (%dx%d, dashboard window)", path,
                          c->g.panel_w, c->g.panel_h);
            }
        } else {
            if (write_ppm_from_drawable(c->g.dpy, RootWindow(c->g.dpy, c->g.screen),
                                        0, 0, c->g.root_w, c->g.root_h, path) == 0)
                logf_("shot: %s (%dx%d, X root)", path, c->g.root_w, c->g.root_h);
        }
        return;
    }
    if (!strcmp(op, "rot")) {
        dispatch(c, AD_ACT_ROTATE, atoi(arg), "scenario rotate");
        return;
    }
    if (!strcmp(op, "key")) {
        scenario_key(c, atoi(arg));
        return;
    }
    if (!strcmp(op, "push"))     { scenario_key(c, AD_KEY_PUSH); return; }
    if (!strcmp(op, "longpush")) { scenario_key(c, AD_KEY_LONG_PUSH); return; }
    if (!strcmp(op, "home"))     { scenario_key(c, AD_KEY_HOME); return; }
    if (!strcmp(op, "nudge")) {
        const char *p = arg;
        while (*p) {
            char *end;
            long v = strtol(p, &end, 10);
            if (end == p) break;
            scenario_key(c, (int)v);
            p = end;
            while (*p == ' ' || *p == ',') p++;
        }
        return;
    }
    if (!strcmp(op, "log")) {
        logf_("scenario: %s", arg);
        return;
    }
    if (!strcmp(op, "expect")) {
        char what[32], want[128];
        want[0] = '\0';
        if (sscanf(arg, "%31s %127[^\n]", what, want) != 2) return;
        if (!strcmp(what, "selected")) {
            int w = atoi(want);
            if (c->ui.selected != w) {
                logf_("EXPECT FAIL: selected=%d want=%d", c->ui.selected, w);
                c->exit_code = 1;
            } else {
                logf_("EXPECT ok: selected=%d", w);
            }
        } else if (!strcmp(what, "state")) {
            if (strcasecmp(state_name(c->state), want) != 0) {
                logf_("EXPECT FAIL: state=%s want=%s", state_name(c->state), want);
                c->exit_code = 1;
            } else {
                logf_("EXPECT ok: state=%s", want);
            }
        }
        return;
    }
    if (!strcmp(op, "tap")) {
        /* tap X Y: a synthetic touch press+release (offline proof only) */
        XEvent ev;
        int x = 0, y = 0;
        if (sscanf(arg, "%d %d", &x, &y) != 2) return;
        memset(&ev, 0, sizeof ev);
        ev.type = ButtonPress; ev.xbutton.x = x; ev.xbutton.y = y;
        XPutBackEvent(c->g.dpy, &ev);
        pump_x(c);
        ev.type = ButtonRelease;
        XPutBackEvent(c->g.dpy, &ev);
        pump_x(c);
        logf_("scenario: tap %d %d", x, y);
        return;
    }
    if (!strcmp(op, "touchdown")) {
        XEvent ev;
        int x = 0, y = 0;
        if (sscanf(arg, "%d %d", &x, &y) != 2) return;
        memset(&ev, 0, sizeof ev);
        ev.type = ButtonPress; ev.xbutton.x = x; ev.xbutton.y = y;
        XPutBackEvent(c->g.dpy, &ev);
        pump_x(c);
        return;
    }
    if (!strcmp(op, "touchup")) {
        XEvent ev;
        int x = 0, y = 0;
        if (sscanf(arg, "%d %d", &x, &y) != 2) return;
        memset(&ev, 0, sizeof ev);
        ev.type = ButtonRelease; ev.xbutton.x = x; ev.xbutton.y = y;
        XPutBackEvent(c->g.dpy, &ev);
        pump_x(c);
        return;
    }
    if (!strcmp(op, "banner")) { set_banner(c, arg, 4000); return; }
    if (!strcmp(op, "quit")) {
        do_exit(c, c->exit_code, "scenario quit");
        return;
    }
    logf_("scenario: unknown op '%s'", op);
}

static void scenario_run_due(ADCtx *c)
{
    long long now = ad_now_ms();
    while (c->sc_active && c->sc_i < c->sc_n && now >= c->sc_due_ms) {
        const char *op = c->sc[c->sc_i].op;
        const char *arg = c->sc[c->sc_i].arg;
        long ms = c->sc[c->sc_i].ms;
        c->sc_i++;

        scenario_step(c, op, arg, ms);

        if (c->state == AD_ST_EXIT) return;
        if (!strcmp(op, "wait")) {
            now = ad_now_ms();
        } else {
            /* make sure the frame this step changed is actually presented
             * before the next step (and before any shot) */
            if (c->need_render) {
                render(c);
                present(c);
            }
            now = ad_now_ms();
        }
    }
}

/* ================================================================ selftest */

static int selftest(const ADOpts *o)
{
    int fails = 0, checks = 0, steps = 0;
    ADAction a;

#define CHECK(cond, label) do {                                             \
        checks++;                                                           \
        if (!(cond)) { fails++; printf("[selftest] FAIL %s\n", label); }     \
        else          printf("[selftest] ok   %s\n", label);                \
    } while (0)

    a = ad_knob_decode(EV_REL, REL_Y, 1, &steps);
    CHECK(a == AD_ACT_ROTATE && steps == 1, "EV_REL REL_Y +1 -> rotate +1 (measured)");
    a = ad_knob_decode(EV_REL, REL_Y, -2, &steps);
    CHECK(a == AD_ACT_ROTATE && steps == -2, "EV_REL REL_Y -2 -> rotate -2 (measured fast spin)");
    a = ad_knob_decode(EV_KEY, AD_KEY_NUDGE_UP, 1, &steps);
    CHECK(a == AD_ACT_UP, "EV_KEY 72 -> nudge up (measured)");
    a = ad_knob_decode(EV_KEY, AD_KEY_NUDGE_DOWN, 1, &steps);
    CHECK(a == AD_ACT_DOWN, "EV_KEY 80 -> nudge down (measured)");
    a = ad_knob_decode(EV_KEY, AD_KEY_NUDGE_LEFT, 1, &steps);
    CHECK(a == AD_ACT_LEFT, "EV_KEY 75 -> nudge left (measured)");
    a = ad_knob_decode(EV_KEY, AD_KEY_NUDGE_RIGHT, 1, &steps);
    CHECK(a == AD_ACT_RIGHT, "EV_KEY 77 -> nudge right (measured)");
    a = ad_knob_decode(EV_KEY, AD_KEY_PUSH, 1, &steps);
    CHECK(a == AD_ACT_PUSH, "EV_KEY 82 -> push (measured)");
    a = ad_knob_decode(EV_KEY, AD_KEY_LONG_PUSH, 1, &steps);
    CHECK(a == AD_ACT_LONG_PUSH, "EV_KEY 69 -> long push (measured)");
    a = ad_knob_decode(EV_KEY, AD_KEY_HOME, 1, &steps);
    CHECK(a == AD_ACT_HOME, "EV_KEY 37 -> HOME (measured)");
    a = ad_knob_decode(EV_KEY, AD_KEY_PUSH, 0, &steps);
    CHECK(a == AD_ACT_NONE, "EV_KEY 82 release -> no action");
    {   /* the order the car sends for a hold: 82, then 69 about 1 s later, then the releases */
        odh_push p = { 0, 0 };
        CHECK(!odh_push_key(&p, 82, 1, 1.0) && odh_push_key(&p, 82, 0, 1.2), "push counts when it comes up");
        CHECK(!odh_push_key(&p, 82, 1, 2.0) && odh_push_key(&p, 69, 1, 3.0) &&
              !odh_push_key(&p, 69, 0, 3.1) && !odh_push_key(&p, 82, 0, 3.1), "a hold is a long push only");
    }
    a = ad_knob_decode(EV_KEY, 1234, 1, &steps);
    CHECK(a == AD_ACT_OTHER, "unknown key -> not consumed");
    a = ad_knob_decode(EV_REL, REL_X, 5, &steps);
    CHECK(a == AD_ACT_OTHER, "EV_REL REL_X -> not the dial");

    if (o->applet_dir) {
        ADApplet ap[AD_MAX_APPLETS];
        int n = 0, i;
        if (ad_applets_scan(o->applet_dir, ap, AD_MAX_APPLETS, &n) == 0) {
            printf("[selftest] applet dir %s -> %d manifest(s)\n", o->applet_dir, n);
            for (i = 0; i < n; i++)
                printf("[selftest]   %-10s order=%-4d installed=%d exec=%s\n",
                       ap[i].id, ap[i].order, ap[i].installed, ap[i].exec);
            CHECK(n >= 0, "applet manifest scan");
        } else {
            CHECK(0, "applet manifest scan");
        }
    }

    printf("[selftest] %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
#undef CHECK
}

/* ===================================================================== main */

static void usage(const char *argv0)
{
    printf(
"APPS - owner applet dashboard for the Genesis Premium head unit\n"
"\n"
"usage: %s [options]\n"
"\n"
"  --applet-dir DIR   directory of *.applet manifests (default ./applets)\n"
"  --state-file P     dashboard state file (default /tmp/ao_drive_state)\n"
"  --dev PATH         dial evdev node (default /dev/input/event2; 'none')\n"
"  --keydev PATH      hard-key evdev node (default /dev/input/event1; 'none')\n"
"  --rotate-only      act on rotation + HOME only (ignore 72/80/75/77/82/69)\n"
"  --panel WxH        visible panel inside the X root (default 1280x720)\n"
"  --clock HH:MM      freeze the clock (deterministic screenshots)\n"
"  --scenario FILE    run a scripted input/capture sequence then exit\n"
"  --shot FILE        dump one PPM of the panel after --shot-at ms\n"
"  --shot-at MS       when to take --shot (default 800)\n"
"  --shot-root FILE   dump one PPM of the whole X root after --shot-at ms\n"
"  --shot-dir DIR     directory for scenario 'shot' names\n"
"  --seconds S        auto-exit after S seconds\n"
"  --selftest         run the knob-decoder/manifest checks and exit\n"
"  --renderer gl|x11  GPU scene (default) or the static Xlib renderer\n"
"  --calm             no ambient motion (frames only on interaction)\n"
"  --launch-port N    ao-launchd port for route= applets (default 8899)\n"
"  --verbose          print the applet scan and environment contract\n"
"  --help             this text\n"
"\n"
"Key codes are the MEASURED car codes: rotation EV_REL REL_Y on event2;\n"
"72/80/75/77 nudge, 82 push, 69 long push, 37 HOME on event1.  The dashboard\n"
"reads both nodes O_RDONLY|O_NONBLOCK and NEVER grabs them.\n",
        argv0);
}

int main(int argc, char **argv)
{
    ADCtx c;
    int i, rc = 0;

    if (argc == 2 && !strcmp(argv[1], "--capabilities")) {
        puts("AO_DRIVE_CAPABILITIES managed-input-v1"); return 0;
    }

    memset(&c, 0, sizeof(c));
    c.knob_fd = c.key_fd = -1;
    excl_init(&c.input, stdout);
    ar_init(&c.route);
    c.o.applet_dir = "applets";
    /* Default state file: mirrors the frontend's /tmp/genesis_carplay_state
     * convention and is what a guard/launcher would watch. */
    c.o.state_file = "/tmp/ao_drive_state";
    c.o.micom_dev = "/dev/input/event2";
    c.o.key_dev = "/dev/input/event1";
    c.o.panel_w = AD_W;
    c.o.panel_h = AD_H;
    c.o.clock_hh = -1;
    c.o.clock_mm = -1;
    c.o.shot_at_ms = 800;
    c.o.shot_dir = ".";
    c.o.seconds = 0;
    c.o.launch_port = 8899;
    c.next_frame_ms = -1;
    c.press_index = -1;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--applet-dir") && i + 1 < argc) c.o.applet_dir = argv[++i];
        else if (!strcmp(a, "--state-file") && i + 1 < argc) c.o.state_file = argv[++i];
        else if (!strcmp(a, "--dev") && i + 1 < argc) c.o.micom_dev = argv[++i];
        else if (!strcmp(a, "--keydev") && i + 1 < argc) c.o.key_dev = argv[++i];
        else if (!strcmp(a, "--panel") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &c.o.panel_w, &c.o.panel_h) != 2) {
                fprintf(stderr, "%s: bad --panel (want WxH)\n", argv[0]);
                return 2;
            }
        }
        else if (!strcmp(a, "--clock") && i + 1 < argc) {
            if (sscanf(argv[++i], "%d:%d", &c.o.clock_hh, &c.o.clock_mm) != 2) {
                fprintf(stderr, "%s: bad --clock (want HH:MM)\n", argv[0]);
                return 2;
            }
        }
        else if (!strcmp(a, "--scenario") && i + 1 < argc) c.o.scenario = argv[++i];
        else if (!strcmp(a, "--shot") && i + 1 < argc) c.o.shot = argv[++i];
        else if (!strcmp(a, "--shot-at") && i + 1 < argc) c.o.shot_at_ms = atof(argv[++i]);
        else if (!strcmp(a, "--shot-root") && i + 1 < argc) c.o.shot_root = argv[++i];
        else if (!strcmp(a, "--shot-dir") && i + 1 < argc) c.o.shot_dir = argv[++i];
        else if (!strcmp(a, "--seconds") && i + 1 < argc) c.o.seconds = atoi(argv[++i]);
        else if (!strcmp(a, "--rotate-only")) c.o.rotate_only = 1;
        else if (!strcmp(a, "--renderer") && i + 1 < argc) {
            const char *r = argv[++i];
            if (!strcmp(r, "x11")) c.o.renderer_x11 = 1;
            else if (strcmp(r, "gl")) { fprintf(stderr, "%s: --renderer gl|x11\n", argv[0]); return 2; }
        }
        else if (!strcmp(a, "--calm")) c.o.calm = 1;
        else if (!strcmp(a, "--launch-port") && i + 1 < argc) c.o.launch_port = atoi(argv[++i]);
        else if (!strcmp(a, "--xtest-forward")) c.o.xtest_forward = 1;
        else if (!strcmp(a, "--factory-session")) c.o.factory_session = 1;
        else if (!strcmp(a, "--verbose")) c.o.verbose = 1;
        else if (!strcmp(a, "--selftest")) c.o.selftest = 1;
        else if (!strcmp(a, "--help") || !strcmp(a, "-h")) { usage(argv[0]); return 0; }
        else { fprintf(stderr, "%s: unknown option %s\n", argv[0], a); usage(argv[0]); return 2; }
    }

    if (c.o.selftest) return selftest(&c.o);
    {
        int lock = open("/tmp/ao_drive.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
            logf_("another dashboard instance is running"); return 7;
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);
    XInitThreads();
    if (c.o.factory_session) {
        if (ai_take() || (ar_frontend_present() && ai_wait_ack(1200))) {
            logf_("CarPlay input loan unavailable; dashboard not shown");
            ai_release(); return 4;
        }
        if (ar_start(&c.route) || ar_yield_carplay(&c.route)) {
            logf_("factory source handoff failed; dashboard not shown");
            ar_close(&c.route); ai_release(); return 5;
        }
    }

    load_applets(&c);
    c.cols = 1;

    /* ---- X ---- */
    if (ad_gfx_init(&c.g, c.o.panel_w, c.o.panel_h) != 0) { ar_close(&c.route); ai_release(); return 3; }
    c.input.unmap_window = unmap_dashboard;
    c.input.unmap_ctx = &c;
    c.o.panel_w = c.g.panel_w;
    c.o.panel_h = c.g.panel_h;
    c.o.root_w = c.g.root_w;
    c.o.root_h = c.g.root_h;
    logf_("display: root %dx%d, panel %dx%d at +%d+%d, depth %d",
          c.o.root_w, c.o.root_h, c.o.panel_w, c.o.panel_h,
          c.g.win_x, c.g.win_y, c.g.depth);
    if (!c.o.renderer_x11) {
        c.scene = ad_scene_new(&c.g, c.o.calm);
        if (c.scene) {
            ad_scene_bind(c.scene, c.ap, c.napplets);
            logf_("renderer: GPU scene%s", c.o.calm ? " (calm)" : "");
        } else {
            logf_("renderer: GPU unavailable -> Xlib fallback");
        }
    } else {
        logf_("renderer: Xlib (requested)");
    }
    {
        /* EGL may hold its own descriptors: applets must not inherit them */
        DIR *d = opendir("/proc/self/fd");
        struct dirent *de;
        while (d && (de = readdir(d)) != NULL) {
            int fd = atoi(de->d_name);
            if (fd > 2 && fd != dirfd(d)) fcntl(fd, F_SETFD, FD_CLOEXEC);
        }
        if (d) closedir(d);
    }

    {
        int hh, mm;
        if (c.o.clock_hh >= 0) { hh = c.o.clock_hh; mm = c.o.clock_mm; }
        else { time_t t = time(NULL); struct tm *tm = localtime(&t); hh = tm->tm_hour; mm = tm->tm_min; }
        c.ui.clock_hh = hh; c.ui.clock_mm = mm;
    }

    /* Read-only descriptors, exclusive only with verified forwarding. */
    if (input_arm(&c)) {
        input_close(&c); excl_close(&c.input);
        ar_close(&c.route); ad_gfx_free(&c.g); ai_release(); return 4;
    }
    c.nav_code = -1;
    hk_open(&c.hk, 0, hk_runlog(&c.o), NULL);
    logf_("hardkeys: frontend run.log %s", c.hk.logfd >= 0 ? "tailing" : "not available");
    c.ui.touch_only = c.touch_only || (c.knob_fd < 0 && c.key_fd < 0);
    c.ui.focus_visible = !c.ui.touch_only;
    if (c.knob_fd < 0) logf_("dial node unavailable (normal off the unit)");
    if (c.key_fd < 0) logf_("key node unavailable (normal off the unit)");
    if (c.o.rotate_only) logf_("rotate-only mode: nudges/push are read but ignored");

    /* ---- scenario ---- */
    if (c.o.scenario) {
        if (scenario_load(&c, c.o.scenario) != 0) {
            ad_gfx_free(&c.g);
            input_close(&c); excl_close(&c.input); ar_close(&c.route); ai_release();
            return 2;
        }
    }

    if (c.o.verbose) {
        logf_("env contract: AO_DRIVE=1 AO_APPLET_ID AO_APPLET_NAME AO_APPLET_DIR "
              "AO_APPLET_PID AO_DASHBOARD_PID AO_PANEL=%dx%d AO_ROOT=%dx%d AO_STATE_FILE=%s",
              c.o.panel_w, c.o.panel_h, c.o.root_w, c.o.root_h,
              c.o.state_file ? c.o.state_file : "(unset)");
    }

    /* ---- first frame ---- */
    c.state = AD_ST_DASHBOARD;
    ad_dirty_all(&c.g);
    if (c.scene) ad_scene_intro(c.scene, ad_now_ms());
    render(&c);
    present(&c);
    logf_("first frame presented (full panel)");
    ad_state_write(&c.o, "dashboard", NULL, 0, c.ui.selected, c.napplets,
                   ++c.seq, c.napplets ? c.ap[0].id : "");
    c.start_ms = ad_now_ms();
    c.last_clock_check_ms = c.start_ms;

    /* ---- event loop ---- */
    while (c.state != AD_ST_EXIT && !g_stop) {
        long long now = ad_now_ms();
        ar_poll(&c.route);
        if (c.o.factory_session && ar_factory_preempted()) {
            do_exit(&c, 0, "factory/camera/CarPlay takeover"); break;
        }
        if (excl_tick(&c.input)) { do_exit(&c, 0, "input timeout"); break; }
        if (odh_watch_beat(&c.watch)) {
            /* We stalled and the watcher let go: what we have queued, the factory had too. */
            logf_("input: grab lost after a stall -> starting over");
            input_close(&c);
            if (input_arm(&c)) { do_exit(&c, 4, "input reacquire failed"); break; }
        }
        /* A pop-up smaller than a takeover still wants the console. */
        if (c.o.xtest_forward && c.state == AD_ST_DASHBOARD && now >= c.next_popup_ms) {
            int up = odh_popup_above(c.g.dpy, c.g.win);
            c.next_popup_ms = now + 200;
            if (up && !c.yielded) {
                logf_("input: factory pop-up over the dashboard -> console given back");
                input_close(&c);
                c.knob_fd = c.key_fd = -1;
                c.yielded = 1;
                c.push.down = 0;
            } else if (!up && c.yielded && input_arm(&c)) {
                do_exit(&c, 4, "input reacquire failed"); break;
            }
        }
        /* A managed applet owns its own input lease while this dashboard is
         * unmapped. Its movie must not inherit the dashboard's 15-minute cap.
         * Default applets (including a game) retain the original policy. */
        if (c.o.factory_session && !(c.state == AD_ST_APPLET && c.child_manages_input) &&
            (now - c.start_ms >= 900000 || !ai_valid())) {
            do_exit(&c, 0, "input loan ended"); break;
        }

        pump_x(&c);

        /* Physical buttons the factory received while the dashboard is up: with
         * the CarPlay frontend holding the console grab, its run.log is the only
         * place they show. HOME or a factory button leaves; knob/wheel stay. */
        if (c.state == AD_ST_DASHBOARD) {
            if (c.nav_code >= 0 && now >= c.nav_deadline) {
                do_exit(&c, 0, "factory button (release not seen)"); break;
            }
            if (!excl_active(&c.input)) {
                int code = -1, cls = hk_poll(&c.hk, &code);
                if (cls == HK_HOME || cls == HK_NAV) {
                    logf_("input(run.log): %s (code %d) went to the factory -> leaving",
                          hk_name(cls), code);
                    do_exit(&c, 0, cls == HK_HOME ? "HOME (frontend)" : "factory button (frontend)");
                    break;
                }
            }
        }

        /* While an applet runs the dashboard does NOT read the knob: the applet
         * owns input.  HOME is latched by the scenario path (and by the applet
         * itself on the car); the dashboard only reaps the child here. */
        if (c.state == AD_ST_DASHBOARD)
            pump_knob(&c);

        if (c.state == AD_ST_APPLET && c.child > 0) {
            int status = 0;
            if (ad_applet_poll(c.child, &status))
                resume_after_applet(&c, status);
        }

        if (c.sc_active) {
            scenario_run_due(&c);
            /* a scenario that runs out without an explicit quit/home must not
             * hang the proof: leave with whatever exit code the expects set */
            if (c.state == AD_ST_DASHBOARD && c.sc_i >= c.sc_n &&
                ad_now_ms() >= c.sc_due_ms)
                do_exit(&c, c.exit_code, "scenario complete");
        }

        /* one-shot capture */
        if (!c.shot_done && c.state == AD_ST_DASHBOARD &&
            (now - c.start_ms) >= (long long)c.o.shot_at_ms) {
            if (c.o.shot && c.scene) {
                snprintf(c.shot_pending, sizeof c.shot_pending, "%s", c.o.shot);
                render(&c);
            } else if (c.o.shot && write_ppm_from_drawable(c.g.dpy, c.g.win, 0, 0,
                    c.g.panel_w, c.g.panel_h, c.o.shot) == 0)
                logf_("shot: %s (%dx%d)", c.o.shot, c.g.panel_w, c.g.panel_h);
            if (c.o.shot_root && write_ppm_from_drawable(c.g.dpy,
                    RootWindow(c.g.dpy, c.g.screen), 0, 0,
                    c.g.root_w, c.g.root_h, c.o.shot_root) == 0)
                logf_("shot: %s (%dx%d, X root)", c.o.shot_root, c.g.root_w, c.g.root_h);
            c.shot_done = 1;
            if (c.o.shot || c.o.shot_root) {
                if (!c.o.scenario) { c.state = AD_ST_EXIT; }
            }
        }

        /* clock (minute resolution) */
        if (c.o.clock_hh < 0 && now - c.last_clock_check_ms >= 1000) {
            time_t t = time(NULL);
            struct tm *tm = localtime(&t);
            c.last_clock_check_ms = now;
            if (tm->tm_min != c.ui.clock_mm || tm->tm_hour != c.ui.clock_hh) {
                c.ui.clock_hh = tm->tm_hour;
                c.ui.clock_mm = tm->tm_min;
                ad_dirty_mark(&c.g, ad_ui_clock_rect());
                c.need_render = 1;
            }
        }

        /* banner expiry: erase it once */
        if (c.ui.banner[0] && now > c.ui.banner_until_ms) {
            c.ui.banner[0] = '\0';
            ad_dirty_mark(&c.g, banner_rect());
            c.need_render = 1;
        }

        if (c.launch_pending && c.state == AD_ST_DASHBOARD && c.scene &&
            ad_scene_launch_done(c.scene, ad_now_ms())) {
            c.launch_pending = 0;
            launch_selected(&c);
            if (c.state == AD_ST_DASHBOARD) {
                /* refused or failed: bring the cards back */
                ad_scene_cancel_launch(c.scene);
                ad_scene_intro(c.scene, ad_now_ms());
                c.need_render = 1;
            }
        }

        {
            int rendered = 0;
            if (c.state == AD_ST_DASHBOARD &&
                (c.need_render || (c.scene && c.next_frame_ms >= 0 && ad_now_ms() >= c.next_frame_ms))) {
                render(&c);
                present(&c);
                rendered = 1;
            }
            if (c.o.seconds > 0 && (now - c.start_ms) >= (long long)c.o.seconds * 1000) {
                do_exit(&c, c.exit_code, "seconds elapsed");
                break;
            }
            /* a GPU frame already waited for vsync; otherwise 5 ms is enough
             * for knob latency and costs ~0 CPU */
            if (!rendered || c.next_frame_ms < 0 || c.next_frame_ms > ad_now_ms())
                ad_sleep_ms(5);
        }
    }

    if (g_stop) logf_("signal received -> shutting down");

    /* never leave an applet we started running against a dead dashboard */
    if (c.child > 0) {
        logf_("terminating applet %s (pid %d) on dashboard exit", c.child_id, (int)c.child);
        kill(c.child, SIGTERM);
        {
            int st = 0, tries = 0;
            while (tries++ < 200 && !ad_applet_poll(c.child, &st)) ad_sleep_ms(5);
            if (tries >= 200) {
                kill(c.child, SIGKILL);
                while (waitpid(c.child, &st, 0) < 0 && errno == EINTR) {}
            }
        }
        c.child = 0;
    }

    if (c.scene)
        logf_("performance: GPU frames=%lld", ad_scene_frames(c.scene));
    else
        logf_("performance: presents=%lld (full=%lld) pixels=%lld",
              c.g.presents, c.g.full_presents, c.g.pixels_presented);

    ad_state_write(&c.o, "exited", NULL, 0, c.ui.selected, c.napplets,
                   ++c.seq, c.napplets ? c.ap[c.ui.selected].id : "");

    input_close(&c);
    excl_close(&c.input);
    ar_close(&c.route);
    if (c.scene) { ad_scene_free(c.scene); c.scene = NULL; }
    ad_gfx_free(&c.g);
    ai_release();

    if (c.post_route[0]) {
        /* After the input loan and source are handed back: the launcher now
         * brings the target (CarPlay) forward exactly like its Home tile did. */
        char path[64];
        snprintf(path, sizeof path, "/launch/%s", c.post_route);
        launcher_get(c.o.launch_port, path);
    }

    rc = c.exit_code;
    logf_("exit code %d", rc);
    return rc;
}
