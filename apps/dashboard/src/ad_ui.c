/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
/*
 * ad_ui.c — the APPS dashboard surface.
 *
 * Grid of applet tiles, one clearly-marked selected tile, a footer that always
 * says how to drive it, a details overlay on long-push, and a transient status
 * banner.  Everything is drawn with the primitives from ad_gfx.c; the caller
 * owns dirty-rect accounting so a knob detent repaints only the two tiles that
 * changed plus the footer.
 */
#include "ad.h"

#define FAM_BRAND "NewHDB"
#define FAM_HEAD  "HDB"
#define FAM_BODY  "Droid Sans"

enum { ICON_GAME = 0, ICON_GAUGE, ICON_CHEVRON, ICON_GRID, ICON_PLAY };

static int icon_kind(const char *s)
{
    if (!s) return ICON_GRID;
    if (!strcasecmp(s, "game")) return ICON_GAME;
    if (!strcasecmp(s, "gauge") || !strcasecmp(s, "diag")) return ICON_GAUGE;
    if (!strcasecmp(s, "chevron")) return ICON_CHEVRON;
    if (!strcasecmp(s, "play")) return ICON_PLAY;
    return ICON_GRID;
}

/* ------------------------------------------------------------------- layout */

ADRect ad_ui_clock_rect(void)
{
    ADRect r = { AD_W - 274, 14, 230, 68 };
    return r;
}

ADRect ad_ui_footer_rect(void)
{
    ADRect r = { 0, AD_H - AD_FOOT_H, AD_W, AD_FOOT_H };
    return r;
}

/* Damage rect for the toast.  It is deliberately FULL WIDTH and derived from
 * the same constants draw_banner() uses: an earlier revision damaged a rect
 * that did not contain the banner's top, so the text was drawn into the back
 * buffer but never presented (caught by 04d_not_installed_refused.png). */
ADRect ad_ui_banner_rect(void)
{
    ADRect r = { 0, AD_H - AD_FOOT_H + 4, AD_W, AD_FOOT_H - 4 };
    return r;
}

int ad_ui_layout(int n, ADRect *tiles, int *cols_out)
{
    int cols, rows, i;
    int gx = AD_MARGIN, gy = AD_GRID_TOP;
    int gw = AD_W - 2 * AD_MARGIN;
    int gh = AD_GRID_BOT - AD_GRID_TOP;
    int cw, ch;

    if (n <= 1)      { cols = 1; }
    else if (n <= 4) { cols = 2; }
    else             { cols = 3; }
    rows = (n + cols - 1) / cols;
    if (rows < 1) rows = 1;
    cw = (gw - (cols - 1) * AD_GRID_GAP) / cols;
    ch = (gh - (rows - 1) * AD_GRID_GAP) / rows;

    for (i = 0; i < n; i++) {
        int c = i % cols, r = i / cols;
        tiles[i].x = gx + c * (cw + AD_GRID_GAP);
        tiles[i].y = gy + r * (ch + AD_GRID_GAP);
        tiles[i].w = cw;
        tiles[i].h = ch;
    }
    if (cols_out) *cols_out = cols;
    return n;
}

/* -------------------------------------------------------------------- icons */

static void xfill(ADGfx *g, int x, int y, int w, int h, int px)
{
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XFillRectangle(g->dpy, g->back, g->gc, x, y, (unsigned)w, (unsigned)h);
}

static void xarc(ADGfx *g, int x, int y, int w, int h, int a0, int a1, int px, int width)
{
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XSetLineAttributes(g->dpy, g->gc, (unsigned)width, LineSolid, CapRound, JoinMiter);
    XDrawArc(g->dpy, g->back, g->gc, x, y, (unsigned)w, (unsigned)h, a0 * 64, a1 * 64);
    XSetLineAttributes(g->dpy, g->gc, 1, LineSolid, CapButt, JoinMiter);
}

static void xline(ADGfx *g, int x0, int y0, int x1, int y1, int px, int width)
{
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XSetLineAttributes(g->dpy, g->gc, (unsigned)width, LineSolid, CapRound, JoinMiter);
    XDrawLine(g->dpy, g->back, g->gc, x0, y0, x1, y1);
    XSetLineAttributes(g->dpy, g->gc, 1, LineSolid, CapButt, JoinMiter);
}

static void xpoly(ADGfx *g, XPoint *p, int n, int px)
{
    XSetForeground(g->dpy, g->gc, g->px[px]);
    XFillPolygon(g->dpy, g->back, g->gc, p, n, Convex, CoordModeOrigin);
}

static void draw_icon(ADGfx *g, int kind, int cx, int cy, int size, int px)
{
    int h = size / 2;
    int q = size / 4;
    switch (kind) {
    case ICON_GAME: {   /* disc with a mouth wedge, plus an eye */
        XSetForeground(g->dpy, g->gc, g->px[px]);
        XFillArc(g->dpy, g->back, g->gc, cx - h, cy - h,
                 (unsigned)size, (unsigned)size, 40 * 64, 280 * 64);
        /* the wedge: a triangle from the centre, in the background colour */
        {
            XPoint w[3] = { {cx, cy},
                            {cx + h + 2, cy - h / 2 - 2},
                            {cx + h + 2, cy + h / 2 + 2} };
            XSetForeground(g->dpy, g->gc, g->px[AD_PX_BG]);
            XFillPolygon(g->dpy, g->back, g->gc, w, 3, Convex, CoordModeOrigin);
        }
        xfill(g, cx - h / 3, cy - h + h / 4, size / 8 + 2, size / 8 + 2, AD_PX_BG);
        break;
    }
    case ICON_GAUGE: {
        int R = h - 2;
        xarc(g, cx - R, cy - R + 4, R * 2, R * 2, 180, 180, px, 6);
        xline(g, cx, cy + 4, cx + R / 2, cy + 4 - R / 2, px, 6);
        xfill(g, cx - 5, cy - 1, 10, 10, px);
        break;
    }
    case ICON_CHEVRON: {
        xline(g, cx - q, cy - h, cx + q, cy, px, size / 3);
        xline(g, cx + q, cy, cx - q, cy + h, px, size / 3);
        break;
    }
    case ICON_PLAY: {
        XPoint t[3] = { {cx - h / 2, cy - h}, {cx - h / 2, cy + h}, {cx + h, cy} };
        xpoly(g, t, 3, px);
        break;
    }
    case ICON_GRID:
    default: {
        int s = (size - 8) / 2;
        xfill(g, cx - h, cy - h, s, s, px);
        xfill(g, cx - h + s + 8, cy - h, s, s, px);
        xfill(g, cx - h, cy - h + s + 8, s, s, px);
        xfill(g, cx - h + s + 8, cy - h + s + 8, s, s, px);
        break;
    }
    }
}

/* -------------------------------------------------------------------- text */

static void text(ADGfx *g, int x, int y, const char *s, const char *fam,
                 int size, int bold, ADRGB c, int anchor)
{
    ad_text(g, x, y, s, fam, size, bold, c, anchor);
}

/* right-aligned status pill: x is the tile's RIGHT edge, so the pill can never
 * overflow the tile (the first proof run showed clipped "PUSH TO LAU"). */
static void pill_right(ADGfx *g, int right_x, int y, const char *label,
                       int px_bg, ADRGB fg)
{
    int w = ad_text_w(g, label, FAM_HEAD, 15, 1) + 26;
    int x = right_x - w - 16;
    ADRect r = { x, y, w, 28 };
    ad_rrect_fill(g, r, 14, px_bg);
    text(g, x + w / 2, y + 20, label, FAM_HEAD, 15, 1, fg, AD_ANCHOR_C);
}

/* left-aligned text truncated with an ellipsis so a long exec/args line can
 * never run off the panel (the details overlay shows the raw contract). */
static void text_fit(ADGfx *g, int x, int y, const char *s, const char *fam,
                     int size, int bold, ADRGB c, int maxw)
{
    char buf[512];
    size_t n;
    snprintf(buf, sizeof(buf), "%s", s);
    if (ad_text_w(g, buf, fam, size, bold) <= maxw) {
        text(g, x, y, buf, fam, size, bold, c, AD_ANCHOR_L);
        return;
    }
    n = strlen(buf);
    while (n > 4) {
        buf[n - 1] = '\0';
        if (ad_text_w(g, buf, fam, size, bold) +
            ad_text_w(g, "...", fam, size, bold) <= maxw) break;
        n--;
    }
    strncat(buf, "...", sizeof(buf) - strlen(buf) - 1);
    text(g, x, y, buf, fam, size, bold, c, AD_ANCHOR_L);
}

/* ------------------------------------------------------------------- tiles */

static void draw_corner_brackets(ADGfx *g, ADRect r, int px)
{
    int L = 26, t = 3, in = 14;
    xfill(g, r.x + in, r.y + in, L, t, px);
    xfill(g, r.x + in, r.y + in, t, L, px);
    xfill(g, r.x + r.w - in - L, r.y + in, L, t, px);
    xfill(g, r.x + r.w - in - t, r.y + in, t, L, px);
    xfill(g, r.x + in, r.y + r.h - in - t, L, t, px);
    xfill(g, r.x + in, r.y + r.h - in - t, t, L, px);
    xfill(g, r.x + r.w - in - L, r.y + r.h - in - t, L, t, px);
    xfill(g, r.x + r.w - in - t, r.y + r.h - in - t, t, L, px);
}

/* Centred label kept inside maxw: smaller down to min_size, then "...". */
static void text_center_fit(ADGfx *g, int cx, int y, const char *s, const char *fam,
                            int size, int min_size, int bold, ADRGB c, int maxw)
{
    while (size > min_size && ad_text_w(g, s, fam, size, bold) > maxw) size -= 2;
    if (ad_text_w(g, s, fam, size, bold) <= maxw)
        text(g, cx, y, s, fam, size, bold, c, AD_ANCHOR_C);
    else
        text_fit(g, cx - maxw / 2, y, s, fam, size, bold, c, maxw);
}

static void draw_tile(ADGfx *g, ADRect r, const ADApplet *a, int selected)
{
    int fill = AD_PX_CARD;
    int icon_px = AD_PX_ACCENT;
    ADRGB name_c = AD_CLR_TEXT, sub_c = AD_CLR_TEXT_DIM;
    int border_px = AD_PX_BORDER;
    int iw = (r.w < r.h ? r.w : r.h) / 4;
    int icx = r.x + r.w / 2;
    int icy;

    if (!a->installed) {
        fill = AD_PX_CARD_LO;
        icon_px = AD_PX_TEXT_FAINT;
        name_c = AD_CLR_TEXT_DIM;
        sub_c = AD_CLR_TEXT_FAINT;
    }
    if (selected) fill = a->installed ? AD_PX_CARD_HI : AD_PX_CARD;

    /* shadow-ish base then card */
    ad_rrect_fill(g, r, AD_RADIUS, AD_PX_CARD_LO);
    {
        ADRect in = { r.x + 3, r.y + 3, r.w - 6, r.h - 6 };
        ad_rrect_fill(g, in, AD_RADIUS - 3, fill);
    }

    if (selected) {
        ad_rrect_outline(g, r, AD_RADIUS, AD_PX_ACCENT, 4);
        /* left accent bar + corner brackets make selection unmistakable from
         * across the car - colour alone is not enough on a dim panel */
        ad_rrect_fill(g, (ADRect){ r.x + 3, r.y + 22, 8, r.h - 44 }, 4, AD_PX_ACCENT);
        draw_corner_brackets(g, r, AD_PX_ACCENT_HI);
    } else {
        ad_rrect_outline(g, r, AD_RADIUS, border_px, 1);
        xfill(g, r.x + AD_RADIUS, r.y + 2, r.w - 2 * AD_RADIUS, 2, AD_PX_BORDER);
    }

    if (iw < 42) iw = 42;
    if (iw > 96) iw = 96;
    iw *= 2;
    {                                   /* keep the icon above the name */
        int room = r.h - 96 - 40 - 12;
        if (room < 28) room = 28;
        if (iw > room) iw = room;
        icy = r.y + 12 + room / 2;
    }
    draw_icon(g, icon_kind(a->icon), icx, icy, iw, icon_px);

    text_center_fit(g, icx, r.y + r.h - 96, a->name, FAM_BRAND, 36, 22,
                    1, name_c, r.w - 36);
    if (a->sub[0])
        text_center_fit(g, icx, r.y + r.h - 62, a->sub, FAM_BODY, 20, 16, 0, sub_c, r.w - 36);

    if (!a->installed)
        pill_right(g, r.x + r.w, r.y + 16, "NOT INSTALLED", AD_PX_CARD_LO, AD_CLR_TEXT_DIM);
    else if (selected)
        pill_right(g, r.x + r.w, r.y + 16, "PUSH TO LAUNCH", AD_PX_ACCENT, AD_CLR_BG);
    else
        pill_right(g, r.x + r.w, r.y + 16, "READY", AD_PX_TILE_ACC, AD_CLR_TEXT_DIM);

    if (selected)
        text(g, icx, r.y + r.h - 30, a->id, FAM_BODY, 16, 0,
             AD_CLR_ACCENT_HI, AD_ANCHOR_C);
}

/* ------------------------------------------------------------------ panels */

static void draw_header(ADGfx *g, ADUi *ui, const char *state_label, int presents)
{
    char buf[64];
    ADRect clk = ad_ui_clock_rect();

    /* accent flag line across the very top */
    xfill(g, 0, 0, AD_W, 5, AD_PX_ACCENT);
    xfill(g, 0, 5, AD_W / 3, 2, AD_PX_AMBER);
    xfill(g, AD_W / 3, 5, AD_W / 3, 2, AD_PX_TEXT);
    xfill(g, 2 * AD_W / 3, 5, AD_W - 2 * AD_W / 3, 2, AD_PX_ACCENT_DIM);

    text(g, AD_MARGIN, 64, "APPS", FAM_BRAND, 52, 1, AD_CLR_TEXT, AD_ANCHOR_L);
    text(g, AD_MARGIN + ad_text_w(g, "APPS", FAM_BRAND, 52, 1) + 18, 64,
         "|  OWNER APPLET SHELL", FAM_BODY, 20, 0, AD_CLR_TEXT_DIM, AD_ANCHOR_L);

    snprintf(buf, sizeof(buf), "%02d:%02d", ui->clock_hh, ui->clock_mm);
    text(g, clk.x + clk.w, 66, buf, FAM_HEAD, 46, 1, AD_CLR_TEXT, AD_ANCHOR_R);

    /* state chip under the clock */
    snprintf(buf, sizeof(buf), "%s | presents %d", state_label, presents);
    text(g, clk.x + clk.w, 86, buf, FAM_BODY, 16, 0,
         strcmp(state_label, "DASHBOARD") ? AD_CLR_ACCENT_HI : AD_CLR_TEXT_FAINT,
         AD_ANCHOR_R);

    ad_hline(g, 0, AD_W, AD_TITLE_H, AD_PX_BORDER, 1);
}

static void draw_footer(ADGfx *g, const ADApplet *ap, int selected, int n)
{
    ADRect f = ad_ui_footer_rect();
    xfill(g, f.x, f.y, f.w, f.h, AD_PX_CARD_LO);
    ad_hline(g, 0, AD_W, f.y, AD_PX_BORDER, 1);

    text(g, AD_MARGIN, f.y + 30,
         "ROTATE / NUDGE = MOVE      PUSH = LAUNCH      HOLD = INFO      HOME = EXIT",
         FAM_HEAD, 18, 0, AD_CLR_TEXT_DIM, AD_ANCHOR_L);
    text(g, AD_MARGIN, f.y + 54,
         "codes: rotate REL_Y on event2; 72/80/75/77 nudge, 82 push, 69 hold, 37 home on event1",
         FAM_BODY, 14, 0, AD_CLR_TEXT_FAINT, AD_ANCHOR_L);

    if (n > 0 && selected >= 0 && selected < n) {
        char buf[128];
        snprintf(buf, sizeof(buf), "%d/%d  %s", selected + 1, n, ap[selected].id);
        text(g, AD_W - AD_MARGIN, f.y + 34, buf, FAM_HEAD, 20, 1,
             AD_CLR_ACCENT_HI, AD_ANCHOR_R);
    }
}

static void draw_help(ADGfx *g, const ADApplet *a)
{
    ADRect p = { 170, 130, AD_W - 340, 420 };
    int y;
    char line[512];

    /* opaque backdrop over the grid only; the header and footer stay put */
    xfill(g, 0, AD_TITLE_H, AD_W, AD_H - AD_TITLE_H - AD_FOOT_H, AD_PX_BG);
    ad_rrect_fill(g, p, AD_RADIUS, AD_PX_CARD);
    ad_rrect_outline(g, p, AD_RADIUS, AD_PX_ACCENT, 3);

    y = p.y + 62;
    text(g, p.x + 36, y, a->name, FAM_BRAND, 34, 1, AD_CLR_TEXT, AD_ANCHOR_L);
    text(g, p.x + p.w - 36, y, "APPLET DETAILS", FAM_HEAD, 18, 0,
         AD_CLR_ACCENT_HI, AD_ANCHOR_R);

    y += 50;
    ad_hline(g, p.x + 36, p.x + p.w - 36, y, AD_PX_BORDER, 1);
    y += 44;

    snprintf(line, sizeof(line), "id        %s", a->id);
    text(g, p.x + 36, y, line, FAM_BODY, 20, 0, AD_CLR_TEXT, AD_ANCHOR_L); y += 36;
    snprintf(line, sizeof(line), "state     %s", a->installed ? "installed / ready" : "NOT INSTALLED");
    text(g, p.x + 36, y, line, FAM_BODY, 20, 0,
         a->installed ? AD_CLR_TEXT : AD_CLR_AMBER, AD_ANCHOR_L); y += 36;
    snprintf(line, sizeof(line), "exec      %s", a->exec[0] ? a->exec : "(none)");
    text_fit(g, p.x + 36, y, line, FAM_BODY, 18, 0, AD_CLR_TEXT_DIM, p.w - 72); y += 30;
    snprintf(line, sizeof(line), "args      %s", a->args[0] ? a->args : "(none)");
    text_fit(g, p.x + 36, y, line, FAM_BODY, 18, 0, AD_CLR_TEXT_DIM, p.w - 72); y += 40;
    if (a->note[0]) {
        snprintf(line, sizeof(line), "note      %s", a->note);
        text_fit(g, p.x + 36, y, line, FAM_BODY, 18, 0, AD_CLR_TEXT_DIM, p.w - 72);
        y += 40;
    }
    text(g, p.x + p.w / 2, p.y + p.h - 34,
         "push or long-push to close", FAM_HEAD, 17, 0, AD_CLR_TEXT_FAINT,
         AD_ANCHOR_C);
}

static void draw_banner(ADGfx *g, ADUi *ui, long long now)
{
    ADRect r;
    int w;
    if (!ui->banner[0] || now > ui->banner_until_ms) return;
    w = ad_text_w(g, ui->banner, FAM_HEAD, 20, 1) + 56;
    r.x = (AD_W - w) / 2;
    /* the toast lives over the footer bar, so it never covers an applet tile */
    r.y = AD_H - AD_FOOT_H + 8;
    r.w = w;
    r.h = 46;
    ad_rrect_fill(g, r, 23, AD_PX_ACCENT_DIM);
    ad_rrect_outline(g, r, 23, AD_PX_ACCENT, 2);
    text(g, r.x + r.w / 2, r.y + 30, ui->banner, FAM_HEAD, 20, 1,
         AD_CLR_TEXT, AD_ANCHOR_C);
}

/* ------------------------------------------------------------------ render */

void ad_ui_render(ADGfx *g, const ADApplet *ap, int n, ADUi *ui,
                  const char *state_label, int present_count)
{
    ADRect tiles[AD_MAX_APPLETS];
    int cols = 1, i;

    ad_gfx_bg_blit(g);

    draw_header(g, ui, state_label, present_count);

    if (n <= 0) {
        text(g, AD_W / 2, AD_H / 2 - 20, "NO APPLETS FOUND", FAM_BRAND, 40, 1,
             AD_CLR_AMBER, AD_ANCHOR_C);
        text(g, AD_W / 2, AD_H / 2 + 30,
             "add *.applet manifests to --applet-dir", FAM_BODY, 22, 0,
             AD_CLR_TEXT_DIM, AD_ANCHOR_C);
    } else {
        ad_ui_layout(n, tiles, &cols);
        (void)cols;
        for (i = 0; i < n; i++)
            draw_tile(g, tiles[i], &ap[i], i == ui->selected);
    }

    draw_footer(g, ap, ui->selected, n);
    draw_banner(g, ui, ad_now_ms());
    if (ui->help && n > 0 && ui->selected < n)
        draw_help(g, &ap[ui->selected]);
}
