/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * APPS - the app dashboard for the Genesis Premium head unit.
 *
 * A real i686 X11 program: Xlib, Xft and libc, all already on the factory image. Nothing to
 * install beyond the one binary and its applet manifests.
 */
#ifndef AO_DRIVE_AD_H
#define AO_DRIVE_AD_H

#define _GNU_SOURCE

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xft/Xft.h>
#include <X11/keysym.h>

#include <linux/input.h>

#include <sys/time.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ============================================================ panel geometry
 * MEASURED: the factory X root is 1280x1440 while the visible
 * front panel is the TOP 1280x720 (the factory parks its own CarPlay window at
 * 1280x720+0+0).  Everything is laid out in panel coordinates; the window is
 * created at +0+0 with the panel size.  --panel WxH overrides / is clamped to
 * the root, exactly like the game applet's --panel.
 */
#define AD_W 1280
#define AD_H 720

#define AD_TITLE_H      96
#define AD_MARGIN       44
#define AD_FOOT_H       68
#define AD_GRID_TOP     (AD_TITLE_H + 16)
#define AD_GRID_BOT     (AD_H - AD_FOOT_H - 8)
#define AD_GRID_GAP     22
#define AD_RADIUS       20

/* ================================================================= palette
 * OpenDH (branding/README.md): charcoal/graphite base, amber primary, blue
 * secondary.  Used by the Xlib fallback renderer; the GPU scene (ad_scene.c)
 * uses the same tokens.
 */
#ifndef AD_RGB_T                  /* also declared by opendh_kit/hu/odh_gl.h */
#define AD_RGB_T
typedef struct { unsigned char r, g, b; } ADRGB;
#endif

#define ADRGB_(r, g, b) ((ADRGB){(r), (g), (b)})

#define AD_CLR_BG         ADRGB_(0x0B, 0x0F, 0x14)
#define AD_CLR_BG_HI      ADRGB_(0x14, 0x1A, 0x22)
#define AD_CLR_CARD       ADRGB_(0x1F, 0x26, 0x2F)
#define AD_CLR_CARD_HI    ADRGB_(0x28, 0x31, 0x3C)
#define AD_CLR_CARD_LO    ADRGB_(0x15, 0x1A, 0x21)
#define AD_CLR_BORDER     ADRGB_(0x33, 0x3D, 0x49)
#define AD_CLR_ACCENT     ADRGB_(0xEB, 0x82, 0x03)
#define AD_CLR_ACCENT_HI  ADRGB_(0xFD, 0xA8, 0x1C)
#define AD_CLR_ACCENT_DIM ADRGB_(0x7A, 0x46, 0x0A)
#define AD_CLR_AMBER      ADRGB_(0x33, 0xA4, 0xF6)
#define AD_CLR_TEXT       ADRGB_(0xF2, 0xF4, 0xF6)
#define AD_CLR_TEXT_DIM   ADRGB_(0x9A, 0xA4, 0xAF)
#define AD_CLR_TEXT_FAINT ADRGB_(0x63, 0x6D, 0x78)
#define AD_CLR_TILE_ACC   ADRGB_(0x24, 0x2C, 0x36)

enum { AD_PX_BG = 0, AD_PX_BG_HI, AD_PX_CARD, AD_PX_CARD_HI, AD_PX_CARD_LO,
       AD_PX_BORDER, AD_PX_ACCENT, AD_PX_ACCENT_HI, AD_PX_ACCENT_DIM,
       AD_PX_AMBER, AD_PX_TEXT, AD_PX_TEXT_DIM, AD_PX_TEXT_FAINT,
       AD_PX_TILE_ACC, AD_PX_COUNT };

typedef struct { int x, y, w, h; } ADRect;

/* ==================================================================== gfx */
typedef struct {
    Display *dpy;
    int      screen;
    int      depth;
    Visual  *vis;
    Colormap cmap;
    Window   win;
    Pixmap   back;              /* double buffer: draw here, then blit */
    Pixmap   bg;                /* pre-rendered gradient, blitted as base */
    GC       gc;
    XftDraw *xft;
    unsigned long px[AD_PX_COUNT];
    struct { XftFont *f; const char *fam; int size; int bold; } fcache[8];

    int root_w, root_h;         /* full X root canvas */
    int panel_w, panel_h;       /* visible front panel == window size */
    int win_x, win_y;           /* window origin (0,0 today) */

    /* PRESENTATION POLICY (the measured ~12 ms/present lesson): damage is
     * coalesced into ONE bounding rect and pushed with ONE XCopyArea, so a
     * knob detent costs one present instead of a full-screen blit.  A full
     * redraw happens only after an applet exits / on first map. */
    int    full_redraw;
    int    has_dirty;
    ADRect dirty;
    ADRect last_present;        /* for the log: what the last present covered */

    /* performance accounting (the target panel costs a FIXED ~12 ms per
     * present almost regardless of size, so we count present operations and
     * the pixels actually pushed) */
    long long presents;
    long long pixels_presented;
    long long full_presents;
} ADGfx;

int  ad_gfx_init(ADGfx *g, int panel_w, int panel_h);
void ad_gfx_free(ADGfx *g);
void ad_gfx_bg_blit(ADGfx *g);                          /* gradient -> back */
unsigned long ad_px(ADGfx *g, int idx);
unsigned long ad_rgb_pixel(ADGfx *g, ADRGB c);

/* dirty-rect accounting + presentation */
void ad_dirty_mark(ADGfx *g, ADRect r);
void ad_dirty_all(ADGfx *g);
void ad_gfx_present(ADGfx *g);                          /* blit dirty rects */
void ad_gfx_present_full(ADGfx *g);

void ad_fill(ADGfx *g, ADRect r, int px);
void ad_rect(ADGfx *g, ADRect r, int px, int width);
void ad_rrect_fill(ADGfx *g, ADRect r, int radius, int px);
void ad_rrect_outline(ADGfx *g, ADRect r, int radius, int px, int width);
void ad_hline(ADGfx *g, int x0, int x1, int y, int px, int w);
void ad_vline(ADGfx *g, int x, int y0, int y1, int px, int w);

#define AD_ANCHOR_L 0
#define AD_ANCHOR_C 1
#define AD_ANCHOR_R 2

void ad_text(ADGfx *g, int x, int y, const char *s, const char *family,
             int size, int bold, ADRGB c, int anchor);
int  ad_text_w(ADGfx *g, const char *s, const char *family, int size, int bold);

/* =================================================================== applet
 * The launch contract is DATA, not code: one *.applet manifest per applet,
 * scanned from --applet-dir.  See README.md for the exact key list and the
 * environment contract handed to the child.
 */
#define AD_MAX_APPLETS 12
#define AD_APPLET_ID_MAX   32
#define AD_APPLET_NAME_MAX 72
#define AD_APPLET_PATH_MAX 300
#define AD_APPLET_ARGS_MAX 640

typedef struct {
    char id[AD_APPLET_ID_MAX];
    char name[AD_APPLET_NAME_MAX];
    char sub[AD_APPLET_NAME_MAX];
    char icon[24];
    char note[96];
    char exec[AD_APPLET_PATH_MAX];   /* resolved absolute path */
    char args[AD_APPLET_ARGS_MAX];
    char env[256];                   /* extra KEY=VALUE;KEY=VALUE */
    int  order;
    int  installed;                  /* exec exists and is executable */
    int  manages_input;              /* app owns a leased input handoff */
    int  touch_ok;                   /* input=touch: needs only the touchscreen */
    int  optional;                   /* optional=1: hidden when not installed */
    char route[24];                  /* route=NAME: ask ao-launchd /launch/NAME, then exit */
} ADApplet;

int ad_applets_scan(const char *dir, ADApplet *out, int max, int *count);
const char *ad_applet_basename_id(const char *filename);

/*
 * MEASURED on a car:
 *   rotate CW/CCW   EV_REL REL_Y  +1/-1   on /dev/input/event2 ("Dial Encoders")
 *   nudge up/down/left/right  EV_KEY 72/80/75/77 on /dev/input/event1
 *   short push      EV_KEY 82
 *   long push (~1s) EV_KEY 69 (emitted by the hardware while 82 is held)
 *   physical HOME   EV_KEY 37
 */
enum {
    AD_KEY_NUDGE_UP    = 72,
    AD_KEY_NUDGE_DOWN  = 80,
    AD_KEY_NUDGE_LEFT  = 75,
    AD_KEY_NUDGE_RIGHT = 77,
    AD_KEY_PUSH        = 82,
    AD_KEY_LONG_PUSH   = 69,
    AD_KEY_HOME        = 37
};

typedef enum {
    AD_ACT_NONE = 0,
    AD_ACT_ROTATE,       /* *steps* carries the detent count, signed */
    AD_ACT_UP,
    AD_ACT_DOWN,
    AD_ACT_LEFT,
    AD_ACT_RIGHT,
    AD_ACT_PUSH,
    AD_ACT_LONG_PUSH,
    AD_ACT_HOME,
    AD_ACT_OTHER         /* a key we do not consume */
} ADAction;

ADAction ad_knob_decode(int type, int code, int value, int *steps);
const char *ad_action_name(ADAction a);
int  ad_knob_open(const char *path);   /* O_RDONLY|O_NONBLOCK, no grab */
void ad_knob_close(int fd);

/* ================================================================== options */
typedef struct {
    const char *applet_dir;
    const char *state_file;
    const char *micom_dev;      /* dial,  default /dev/input/event2 */
    const char *key_dev;        /* keys,  default /dev/input/event1; "none" */
    const char *scenario;       /* scenario file path or NULL */
    const char *shot;           /* one-shot PPM path or NULL */
    const char *shot_root;      /* one-shot full-root PPM path or NULL */
    const char *shot_dir;       /* directory for scenario 'shot' commands */
    double      shot_at_ms;     /* one-shot capture time */
    int         panel_w, panel_h;
    int         root_w, root_h;   /* filled in after the X connection opens */
    int         rotate_only;    /* ignore nudge/push (read event1 for HOME only) */
    int         xtest_forward;
    int         factory_session;
    int         clock_hh, clock_mm;  /* -1 = real time */
    int         seconds;        /* auto-exit, 0 = never */
    int         verbose;
    int         selftest;       /* decode/manifest checks, no X needed */
    int         renderer_x11;   /* --renderer x11: the static Xlib renderer */
    int         calm;           /* --calm: no ambient motion */
    int         launch_port;    /* ao-launchd port for route= applets */
} ADOpts;

/* ====================================================== applet launch state */
typedef enum {
    AD_ST_DASHBOARD = 0,
    AD_ST_APPLET,
    AD_ST_EXIT
} ADState;

pid_t ad_applet_spawn(const ADApplet *a, const ADOpts *o, int *exec_errno);
/* Wait without blocking.  Returns 1 and stores the raw status if the child
 * has exited, 0 if it is still running. */
int   ad_applet_poll(pid_t pid, int *status);
void  ad_state_write(const ADOpts *o, const char *state, const ADApplet *a,
                     pid_t pid, int selected, int applet_count,
                     int seq, const char *selected_id);

/* ====================================================================== UI */
typedef struct {
    int  selected;
    int  help;                  /* long-push overlay */
    int  clock_hh, clock_mm;
    int  clock_frac;            /* 0..59, only used with a frozen clock */
    char banner[160];
    long long banner_until_ms;
    char failed[80];            /* applet that failed to start */
    int  touch_only;            /* console knob unavailable: touch hints */
    int  focus_visible;         /* show the focus ring (knob in use) */
} ADUi;

void ad_ui_render(ADGfx *g, const ADApplet *ap, int n, ADUi *ui,
                  const char *state_label, int present_count);
/* Fills tiles[] with the grid rectangles; returns the tile count and stores the
 * column count.  The caller uses these rects for dirty-rect accounting. */
int  ad_ui_layout(int n, ADRect *tiles, int *cols);
ADRect ad_ui_clock_rect(void);
ADRect ad_ui_footer_rect(void);
ADRect ad_ui_banner_rect(void);

/* ================================================================== timing */
long long ad_now_ms(void);
void ad_sleep_ms(int ms);

#endif /* AO_DRIVE_AD_H */
