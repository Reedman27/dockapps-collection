/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * wmbat - Window Maker dockapp: battery monitor
 *
 * A 64x64 dock tile in the same LCD style as wmvol and wmmedia: three black
 * bevelled boxes, shaped so Window Maker's own tile texture frames them.
 *
 *   +------+ +--------+     battery icon + charge arrow, status text
 *   +------+ +--------+
 *   +------------------+
 *   |      87%         |     the percentage, in the level colour
 *   | ########----     |     ten-segment bar
 *   | AC          2 BAT|     mains online?, battery count (only if > 1)
 *   +------------------+
 *
 * Colour by level:   40-100 %  teal    19 % and below  red
 *                    20-39 %   amber   no / unreadable battery: "--" in amber
 *
 * The data comes straight from the kernel: one directory per power supply
 * under /sys/class/power_supply.  Plain C99: the only dependencies are libX11
 * and libXext, everything else is libc and POSIX.  There are no threads, no
 * subprocesses and no allocations while running; the program sleeps in poll()
 * between reads.
 *
 * Window Maker plumbing (withdrawn state, icon window, XShape cut-out, 3x5
 * pixel font, LCD look) follows wmvol and wmmedia, GPL-2.0, see LICENSE.
 */
#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/extensions/shape.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define VERSION "1.1.0"
#define TILE 64
#define POWER_SUPPLY_DIR "/sys/class/power_supply"
#define MAX_BAT 16              /* more than any real machine; beyond it we show "no data" */
#define MAX_VALUE 1000000000000LL   /* larger numbers are garbage, and would overflow the sums */

/* ------------------------------------------------------------------ */
/* config                                                              */
/* ------------------------------------------------------------------ */
static struct {
    const char *display;
    const char *dir;        /* power-supply directory (the default is the real one) */
    int windowed;
    int interval;           /* seconds between reads */
    const char *dump;       /* debug: write PPM screenshot and exit */
} cfg = { NULL, POWER_SUPPLY_DIR, 0, 5, NULL };

static volatile sig_atomic_t quit_flag;
static void on_sig(int s) { (void)s; quit_flag = 1; }

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* battery model (plain C so it can be unit tested)                    */
/* ------------------------------------------------------------------ */
typedef enum { CS_UNKNOWN, CS_CHARGING, CS_DISCHARGING, CS_FULL, CS_NOTCHARGING } ChargeState;
typedef enum { AV_OK, AV_NONE, AV_NODATA } Avail;

/* what one battery directory tells us; -1 means "not there or not valid" */
typedef struct {
    long long energy_now, energy_full;      /* uWh */
    long long charge_now, charge_full;      /* uAh */
    int capacity;                           /* percent, as reported by the kernel */
    ChargeState state;
} Battery;

typedef struct {
    Avail avail;
    int pct;                /* 0..100, only meaningful when avail == AV_OK */
    ChargeState state;
    int nbat;               /* batteries that went into pct */
    int ac;                 /* some mains / USB supply is online */
} Reading;

static int reading_eq(const Reading *a, const Reading *b)
{
    return a->avail == b->avail && a->pct == b->pct && a->state == b->state &&
           a->nbat == b->nbat && a->ac == b->ac;
}

/* The one place that decides the colour.  Boundaries: 40 teal, 39 amber,
 * 20 amber, 19 red.  The percentage is already rounded and clamped, so the
 * number on the tile and the colour can never disagree. */
typedef enum { LV_TEAL, LV_AMBER, LV_RED } Level;

static Level level_for(int pct)
{
    if (pct >= 40) return LV_TEAL;
    if (pct >= 20) return LV_AMBER;
    return LV_RED;
}

/* Reads a small sysfs file into buf, trailing blanks and newlines removed.
 * Returns the length, or -1 if the file cannot be read (missing, no permission,
 * battery vanished mid-read, ...). */
static int read_file(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t got = read(fd, buf, n - 1);
    close(fd);
    if (got < 0) return -1;
    while (got > 0 && (buf[got - 1] == '\n' || buf[got - 1] == '\r' || buf[got - 1] == ' ')) got--;
    buf[got] = 0;
    return (int)got;
}

/* a non-negative decimal number and nothing else; -1 if it is anything but */
static long long parse_number(const char *s)
{
    if (!*s) return -1;
    long long v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s - '0');
        if (v > MAX_VALUE) return -1;
    }
    return v;
}

static long long read_number(const char *dir, const char *name)
{
    char path[512], buf[64];
    if (snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path) return -1;
    if (read_file(path, buf, sizeof buf) <= 0) return -1;
    return parse_number(buf);
}

static ChargeState parse_state(const char *s)
{
    if (!strcasecmp(s, "Charging")) return CS_CHARGING;
    if (!strcasecmp(s, "Discharging")) return CS_DISCHARGING;
    if (!strcasecmp(s, "Full")) return CS_FULL;
    if (!strcasecmp(s, "Not charging")) return CS_NOTCHARGING;
    return CS_UNKNOWN;
}

/* Reads one battery directory.  Returns 1 if there is at least one usable
 * measurement in it, else 0. */
static int read_battery(const char *dir, Battery *b)
{
    char path[512], buf[64];
    b->energy_now = read_number(dir, "energy_now");
    b->energy_full = read_number(dir, "energy_full");
    b->charge_now = read_number(dir, "charge_now");
    b->charge_full = read_number(dir, "charge_full");
    long long cap = read_number(dir, "capacity");
    b->capacity = cap >= 0 && cap <= 100 ? (int)cap : -1;
    b->state = CS_UNKNOWN;
    if (snprintf(path, sizeof path, "%s/status", dir) < (int)sizeof path && read_file(path, buf, sizeof buf) > 0)
        b->state = parse_state(buf);
    int have_e = b->energy_now >= 0 && b->energy_full > 0;
    int have_c = b->charge_now >= 0 && b->charge_full > 0;
    return have_e || have_c || b->capacity >= 0;
}

/* Turns n readable batteries (n >= 1) into one percentage and one state.
 *
 *  1. every battery has energy_now/energy_full:  sum(now) / sum(full)
 *  2. else every battery has charge_now/charge_full:  the same with charge
 *  3. else every battery has capacity:  plain average (ignores pack sizes)
 *  4. else: no data
 * Energy and charge are never mixed, and a battery that claims more than its
 * full capacity is clamped to full so it cannot hide a low second battery. */
static void combine(const Battery *b, int n, Reading *r)
{
    int use_e = 1, use_c = 1, use_cap = 1;
    for (int i = 0; i < n; i++) {
        if (!(b[i].energy_now >= 0 && b[i].energy_full > 0)) use_e = 0;
        if (!(b[i].charge_now >= 0 && b[i].charge_full > 0)) use_c = 0;
        if (b[i].capacity < 0) use_cap = 0;
    }

    long long now = 0, full = 0;
    int pct = -1;
    if (use_e || use_c) {
        for (int i = 0; i < n; i++) {
            long long a = use_e ? b[i].energy_now : b[i].charge_now;
            long long f = use_e ? b[i].energy_full : b[i].charge_full;
            now += a > f ? f : a;
            full += f;
        }
        pct = (int)((100 * now + full / 2) / full);     /* rounded to nearest */
    } else if (use_cap) {
        int sum = 0;
        for (int i = 0; i < n; i++) sum += b[i].capacity;
        pct = (sum + n / 2) / n;
    }

    if (pct < 0) { r->avail = AV_NODATA; return; }
    r->avail = AV_OK;
    r->pct = pct > 100 ? 100 : pct;
    r->nbat = n;

    int charging = 0, discharging = 0, full_n = 0, notchg = 0;
    for (int i = 0; i < n; i++) {
        switch (b[i].state) {
        case CS_CHARGING: charging++; break;
        case CS_DISCHARGING: discharging++; break;
        case CS_FULL: full_n++; break;
        case CS_NOTCHARGING: notchg++; break;
        default: break;
        }
    }
    r->state = charging ? CS_CHARGING : discharging ? CS_DISCHARGING : full_n == n ? CS_FULL
             : notchg ? CS_NOTCHARGING : CS_UNKNOWN;
}

/* Walks the power-supply directory and fills *r.
 *
 *  - only entries whose "type" is Battery count; the name is never assumed
 *  - scope "Device" (a wireless mouse, a phone) is not the machine's battery
 *  - present = 0 (empty bay) is skipped
 *  - any battery we cannot read makes the whole reading "no data": a total
 *    computed from the others would be wrong, and a wrong number is worse than
 *    none
 *  - Mains and USB supplies only feed the "AC" flag */
static void scan(const char *root, Reading *r)
{
    Battery bats[MAX_BAT];
    int nb = 0, bad = 0;
    memset(r, 0, sizeof *r);

    DIR *d = opendir(root);
    if (!d) {
        r->avail = (errno == ENOENT || errno == ENOTDIR) ? AV_NONE : AV_NODATA;
        return;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        char dir[512], path[600], buf[64];
        if (e->d_name[0] == '.') continue;
        if (snprintf(dir, sizeof dir, "%s/%s", root, e->d_name) >= (int)sizeof dir) continue;
        snprintf(path, sizeof path, "%s/type", dir);
        if (read_file(path, buf, sizeof buf) <= 0) { bad++; continue; }

        int is_battery = !strcasecmp(buf, "Battery");
        int is_supply = !strcasecmp(buf, "Mains") || !strncasecmp(buf, "USB", 3);
        if (!is_battery && !is_supply) continue;

        snprintf(path, sizeof path, "%s/scope", dir);
        if (read_file(path, buf, sizeof buf) > 0 && !strcasecmp(buf, "Device")) continue;

        if (is_supply) {
            if (read_number(dir, "online") == 1) r->ac = 1;
            continue;
        }
        if (read_number(dir, "present") == 0) continue;
        if (nb >= MAX_BAT || !read_battery(dir, &bats[nb])) { bad++; continue; }
        nb++;
    }
    closedir(d);

    if (bad) r->avail = AV_NODATA;
    else if (nb == 0) r->avail = AV_NONE;
    else {
        int ac = r->ac;
        combine(bats, nb, r);
        r->ac = ac;
    }
}

/* ------------------------------------------------------------------ */
/* 3x5 pixel font                                                       */
/* ------------------------------------------------------------------ */
#define G(a, b, c, d, e) ((a << 12) | (b << 9) | (c << 6) | (d << 3) | e)
static int glyph(char c)
{
    switch (c) {
    case '0': return G(7,5,5,5,7); case '1': return G(2,6,2,2,7);
    case '2': return G(7,1,7,4,7); case '3': return G(7,1,7,1,7);
    case '4': return G(5,5,7,1,1); case '5': return G(7,4,7,1,7);
    case '6': return G(7,4,7,5,7); case '7': return G(7,1,2,2,2);
    case '8': return G(7,5,7,5,7); case '9': return G(7,5,7,1,7);
    case 'A': return G(2,5,7,5,5); case 'B': return G(6,5,6,5,6);
    case 'C': return G(3,4,4,4,3); case 'D': return G(6,5,5,5,6);
    case 'E': return G(7,4,6,4,7); case 'F': return G(7,4,6,4,4);
    case 'G': return G(3,4,5,5,3); case 'H': return G(5,5,7,5,5);
    case 'I': return G(7,2,2,2,7); case 'J': return G(1,1,1,5,2);
    case 'K': return G(5,5,6,5,5); case 'L': return G(4,4,4,4,7);
    case 'M': return G(5,7,7,5,5); case 'N': return G(7,5,5,5,5);
    case 'O': return G(2,5,5,5,2); case 'P': return G(6,5,6,4,4);
    case 'Q': return G(2,5,5,7,3); case 'R': return G(6,5,6,5,5);
    case 'S': return G(3,4,2,1,6); case 'T': return G(7,2,2,2,2);
    case 'U': return G(5,5,5,5,7); case 'V': return G(5,5,5,5,2);
    case 'W': return G(5,5,7,7,5); case 'X': return G(5,5,2,5,5);
    case 'Y': return G(5,5,2,2,2); case 'Z': return G(7,1,2,4,7);
    case '%': return G(5,1,2,4,5); case '-': return G(0,0,7,0,0);
    case '.': return G(0,0,0,0,2); case '/': return G(1,1,2,4,4);
    case ':': return G(0,2,0,2,0); case '?': return G(7,1,2,0,2);
    case '+': return G(0,2,7,2,0); case '!': return G(2,2,2,0,2);
    default: return 0;
    }
}

/* the three status marks beside the battery icon, same 3x5 grid as the font */
#define GL_UP    G(2,7,2,2,2)       /* charging */
#define GL_DOWN  G(2,2,2,7,2)       /* discharging */
#define GL_EQUAL G(0,7,0,7,0)       /* full / not charging */

static int text_w(const char *t, int s) { int n = (int)strlen(t); return n ? n * 4 * s - s : 0; }

/* ------------------------------------------------------------------ */
/* tile                                                                 */
/*                                                                      */
/* The three LCD boxes are wmvol's, to the pixel.  Everything outside   */
/* them is shaped away, so Window Maker's own dock-tile texture frames  */
/* the display and follows whatever theme is active.                    */
/* ------------------------------------------------------------------ */
enum { C_TILE, C_DK, C_LT, C_LCD, C_TEAL, C_TDIM, C_AMBER, C_ADIM, C_RED, C_RDIM, C_N };
static const unsigned tile_rgb[C_N] = {
    0xa6a6b6 /* only visible with -w / -D */, 0x202020, 0x606060, 0x000000,
    0x20b2aa, 0x105955,         /* wmvol's teal digits and its dim shade, (c >> 1) & 0x7f7f7f */
    0xffb52e, 0x5a3f0f,         /* amber, wmvol's */
    0xff4a3a, 0x7f251d };       /* red, wmvol's, and its dim shade */
static const int boxes[3][4] = { { 4, 4, 22, 13 }, { 28, 4, 32, 13 }, { 4, 20, 56, 40 } };

static int level_bright(Level l) { return l == LV_TEAL ? C_TEAL : l == LV_AMBER ? C_AMBER : C_RED; }
static int level_dim(Level l) { return l == LV_TEAL ? C_TDIM : l == LV_AMBER ? C_ADIM : C_RDIM; }

typedef struct {
    Display *dpy; Colormap cmap; GC gc; Pixmap pm;
    unsigned long col[C_N];
} Tile;

static Tile *tile_new(Display *d, Window root, int depth, Colormap cm)
{
    Tile *t = calloc(1, sizeof *t);
    if (!t) { fputs("wmbat: out of memory\n", stderr); exit(1); }
    t->dpy = d; t->cmap = cm;
    t->pm = XCreatePixmap(d, root, TILE, TILE, (unsigned)depth);
    t->gc = XCreateGC(d, t->pm, 0, NULL);
    XSetGraphicsExposures(d, t->gc, False);
    for (int i = 0; i < C_N; i++) {
        XColor c;
        c.red = (unsigned short)(((tile_rgb[i] >> 16) & 255) * 257);
        c.green = (unsigned short)(((tile_rgb[i] >> 8) & 255) * 257);
        c.blue = (unsigned short)((tile_rgb[i] & 255) * 257);
        c.flags = DoRed | DoGreen | DoBlue;
        XAllocColor(d, cm, &c);
        t->col[i] = c.pixel;
    }
    return t;
}

static void tile_destroy(Tile *t)
{
    if (!t) return;
    XFreeColors(t->dpy, t->cmap, t->col, C_N, 0);
    XFreePixmap(t->dpy, t->pm);
    XFreeGC(t->dpy, t->gc);
    free(t);
}

static void tile_fill(Tile *t, int x, int y, int w, int h, int c)
{
    if (w <= 0 || h <= 0) return;
    XSetForeground(t->dpy, t->gc, t->col[c]);
    XFillRectangle(t->dpy, t->pm, t->gc, x, y, (unsigned)w, (unsigned)h);
}

static void tile_glyph(Tile *t, int x, int y, int s, int g, int c)
{
    for (int r = 0; r < 5; r++)
        for (int k = 0; k < 3; k++)
            if ((g >> ((4 - r) * 3 + (2 - k))) & 1) tile_fill(t, x + k * s, y + r * s, s, s, c);
}

static void tile_text(Tile *t, int x, int y, int s, const char *str, int c)
{
    for (; *str; str++, x += 4 * s) tile_glyph(t, x, y, s, glyph(*str), c);
}

/* wmvol's lcd_box: light edge, dark bevel, black glass */
static void tile_lcd_box(Tile *t, const int *b)
{
    tile_fill(t, b[0], b[1], b[2], b[3], C_LT);
    tile_fill(t, b[0], b[1], b[2] - 1, b[3] - 1, C_DK);
    tile_fill(t, b[0] + 1, b[1] + 1, b[2] - 2, b[3] - 2, C_LCD);
}

/* 11x7 outline with a terminal nub; the inside is nine pixels wide */
static void tile_battery(Tile *t, int x, int y, int fill_px, int outline, int fill)
{
    tile_fill(t, x, y, 11, 1, outline);
    tile_fill(t, x, y + 6, 11, 1, outline);
    tile_fill(t, x, y + 1, 1, 5, outline);
    tile_fill(t, x + 10, y + 1, 1, 5, outline);
    tile_fill(t, x + 11, y + 2, 1, 3, outline);
    tile_fill(t, x + 1, y + 1, fill_px, 5, fill);
}

static const char *state_label(const Reading *r)
{
    if (r->avail == AV_NONE) return "NO BAT";
    if (r->avail == AV_NODATA) return "NO DATA";
    switch (r->state) {
    case CS_CHARGING: return "CHARGE";
    case CS_DISCHARGING: return "DISCHG";
    case CS_FULL: return "FULL";
    case CS_NOTCHARGING: return "NOT CHG";
    default: return "UNKNOWN";
    }
}

static void tile_render(Tile *t, const Reading *r)
{
    int ok = r->avail == AV_OK;
    Level lv = ok ? level_for(r->pct) : LV_AMBER;
    int bright = ok ? level_bright(lv) : C_AMBER;
    int dim = ok ? level_dim(lv) : C_ADIM;

    tile_fill(t, 0, 0, TILE, TILE, C_TILE);
    for (int i = 0; i < 3; i++) tile_lcd_box(t, boxes[i]);

    /* box 1: battery, filled in proportion, and what it is doing */
    tile_battery(t, 6, 7, ok ? (r->pct * 9 + 50) / 100 : 0, bright, bright);
    if (!ok) {
        if (r->avail == AV_NODATA) tile_glyph(t, 20, 8, 1, glyph('?'), C_AMBER);
    } else {
        int g = r->state == CS_CHARGING ? GL_UP : r->state == CS_DISCHARGING ? GL_DOWN
              : r->state == CS_UNKNOWN ? glyph('?') : GL_EQUAL;
        tile_glyph(t, 20, 8, 1, g, bright);
    }

    /* box 2: status text */
    const char *label = state_label(r);
    tile_text(t, 28 + (32 - text_w(label, 1)) / 2, 8, 1, label, bright);

    /* box 3: big number, bar, small line */
    char num[8];
    if (ok) snprintf(num, sizeof num, "%d", r->pct); else snprintf(num, sizeof num, "--");
    int n = (int)strlen(num);
    int dw = n * 12 - 3, total = dw + (ok ? 6 : 0);
    int x0 = 4 + (56 - total) / 2;
    tile_text(t, x0, 24, 3, num, bright);
    if (ok) tile_glyph(t, x0 + dw + 3, 34, 1, glyph('%'), bright);

    int fillpx = ok ? (r->pct * 49 + 50) / 100 : 0;
    for (int i = 0; i < 10; i++) {
        int x = 7 + 5 * i, lw = fillpx - 5 * i;
        tile_fill(t, x, 43, 4, 6, dim);
        if (lw > 4) lw = 4;
        if (lw > 0) tile_fill(t, x, 43, lw, 6, bright);
    }

    if (r->avail != AV_NODATA) {
        if (ok) tile_text(t, 8, 52, 1, r->ac ? "AC" : "BATT", dim);
        else if (r->ac) tile_text(t, 8, 52, 1, "AC", C_ADIM);
        if (ok && r->nbat > 1) {
            char cnt[16];
            snprintf(cnt, sizeof cnt, "%d BAT", r->nbat);
            tile_text(t, 57 - text_w(cnt, 1), 52, 1, cnt, dim);
        }
    }
}

/* ------------------------------------------------------------------ */
/* app                                                                  */
/* ------------------------------------------------------------------ */
typedef struct {
    Display *dpy; int scr; Window root, win, iconwin, tilewin;
    int depth; Visual *vis; Colormap cmap; GC gc;
    Atom wm_delete;
    Tile *tile;
    Reading cur;
    int have_cur;           /* cur holds a real reading */
    int reported;           /* last availability we told stderr about, +1; 0 = nothing yet */
} App;

static void app_present(App *a)
{
    XCopyArea(a->dpy, a->tile->pm, a->tilewin, a->gc, 0, 0, TILE, TILE, 0, 0);
    if (!cfg.windowed) XCopyArea(a->dpy, a->tile->pm, a->win, a->gc, 0, 0, TILE, TILE, 0, 0);
}

/* One line on stderr when the situation changes, never one per read. A normal
 * start with a working battery says nothing. */
static void app_report(App *a, const Reading *r)
{
    int was = a->reported;
    a->reported = (int)r->avail + 1;
    if (was == a->reported) return;
    if (r->avail == AV_NONE)
        fprintf(stderr, "wmbat: no battery found in %s\n", cfg.dir);
    else if (r->avail == AV_NODATA)
        fprintf(stderr, "wmbat: battery information in %s is unreadable or inconsistent\n", cfg.dir);
    else if (was)
        fputs("wmbat: battery information available again\n", stderr);
}

static void app_refresh(App *a)
{
    Reading r;
    scan(cfg.dir, &r);
    app_report(a, &r);
    if (a->have_cur && reading_eq(&r, &a->cur)) return;
    a->cur = r;
    a->have_cur = 1;
    tile_render(a->tile, &a->cur);
    app_present(a);
}

static void app_handle_event(App *a)
{
    XEvent ev;
    XNextEvent(a->dpy, &ev);
    if (ev.type == Expose && ev.xexpose.count == 0) app_present(a);
    else if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == a->wm_delete) quit_flag = 1;
}

static void app_dump(App *a)
{
    char path[512];
    snprintf(path, sizeof path, "%s-tile.ppm", cfg.dump);
    XImage *im = XGetImage(a->dpy, a->tile->pm, 0, 0, TILE, TILE, AllPlanes, ZPixmap);
    FILE *f = fopen(path, "wb");
    if (!im || !f) {
        fprintf(stderr, "wmbat: cannot write %s\n", path);
        if (im) XDestroyImage(im);
        if (f) fclose(f);
        return;
    }
    unsigned long rm = a->vis->red_mask, gm = a->vis->green_mask, bm = a->vis->blue_mask;
    int rs = 0, gs = 0, bs = 0;
    while (rm && !((rm >> rs) & 1)) rs++;
    while (gm && !((gm >> gs) & 1)) gs++;
    while (bm && !((bm >> bs) & 1)) bs++;
    fprintf(f, "P6\n%d %d\n255\n", TILE, TILE);
    for (int y = 0; y < TILE; y++)
        for (int x = 0; x < TILE; x++) {
            unsigned long px = XGetPixel(im, x, y);
            fputc((int)((px & rm) >> rs), f); fputc((int)((px & gm) >> gs), f); fputc((int)((px & bm) >> bs), f);
        }
    fclose(f);
    XDestroyImage(im);
}

static int app_under_window_maker(App *a)
{
    Atom prop = XInternAtom(a->dpy, "_WINDOWMAKER_WM_PROTOCOLS", True), type;
    int fmt;
    unsigned long n, after;
    unsigned char *data = NULL;
    if (prop == None) return 0;
    if (XGetWindowProperty(a->dpy, a->root, prop, 0, 1, False, AnyPropertyType, &type, &fmt, &n, &after, &data) != Success)
        return 0;
    if (data) XFree(data);
    return type != None;
}

static void app_setup_window(App *a, int argc, char **argv)
{
    XSizeHints sh;
    XClassHint ch = { (char *)"wmbat", (char *)"WMBat" };
    XWMHints wm;
    char *name = (char *)"wmbat";
    XTextProperty wname;

    memset(&sh, 0, sizeof sh);
    sh.flags = USSize | USPosition | PMinSize | PMaxSize;
    sh.width = sh.min_width = sh.max_width = TILE;
    sh.height = sh.min_height = sh.max_height = TILE;

    unsigned long bg = BlackPixel(a->dpy, a->scr);
    a->win = XCreateSimpleWindow(a->dpy, a->root, 0, 0, TILE, TILE, 0, bg, bg);
    XSetWMNormalHints(a->dpy, a->win, &sh);
    XSetClassHint(a->dpy, a->win, &ch);
    XStringListToTextProperty(&name, 1, &wname);
    XSetWMName(a->dpy, a->win, &wname);
    XFree(wname.value);

    long mask = ExposureMask | StructureNotifyMask;
    XSelectInput(a->dpy, a->win, mask);
    a->gc = XCreateGC(a->dpy, a->win, 0, NULL);
    XSetGraphicsExposures(a->dpy, a->gc, False);

    if (cfg.windowed) {
        a->iconwin = 0; a->tilewin = a->win;
        a->wm_delete = XInternAtom(a->dpy, "WM_DELETE_WINDOW", False);
        XSetWMProtocols(a->dpy, a->win, &a->wm_delete, 1);
    } else {
        a->iconwin = XCreateSimpleWindow(a->dpy, a->win, 0, 0, TILE, TILE, 0, bg, bg);
        XSelectInput(a->dpy, a->iconwin, mask);
        a->tilewin = a->iconwin;
        memset(&wm, 0, sizeof wm);
        wm.initial_state = WithdrawnState;
        wm.icon_window = a->iconwin;
        wm.window_group = a->win;
        wm.flags = StateHint | IconWindowHint | WindowGroupHint;
        XSetWMHints(a->dpy, a->win, &wm);
    }
    XSetCommand(a->dpy, a->win, argv, argc);

    /* cut the tile down to the LCD boxes so the WM theme shows around them */
    int ev, er;
    if (!cfg.windowed && XShapeQueryExtension(a->dpy, &ev, &er)) {
        Pixmap shape = XCreatePixmap(a->dpy, a->root, TILE, TILE, 1);
        GC mg = XCreateGC(a->dpy, shape, 0, NULL);
        XSetForeground(a->dpy, mg, 0);
        XFillRectangle(a->dpy, shape, mg, 0, 0, TILE, TILE);
        XSetForeground(a->dpy, mg, 1);
        for (int i = 0; i < 3; i++)
            XFillRectangle(a->dpy, shape, mg, boxes[i][0], boxes[i][1], (unsigned)boxes[i][2], (unsigned)boxes[i][3]);
        XShapeCombineMask(a->dpy, a->win, ShapeBounding, 0, 0, shape, ShapeSet);
        XShapeCombineMask(a->dpy, a->iconwin, ShapeBounding, 0, 0, shape, ShapeSet);
        XFreeGC(a->dpy, mg);
        XFreePixmap(a->dpy, shape);
    }
    XMapWindow(a->dpy, a->win);
}

static App *app_new(int argc, char **argv)
{
    App *a = calloc(1, sizeof *a);
    if (!a) { fputs("wmbat: out of memory\n", stderr); exit(1); }
    a->dpy = XOpenDisplay(cfg.display);
    if (!a->dpy) { fputs("wmbat: cannot open display\n", stderr); exit(1); }
    a->scr = DefaultScreen(a->dpy);
    a->root = RootWindow(a->dpy, a->scr);
    a->depth = DefaultDepth(a->dpy, a->scr);
    a->vis = DefaultVisual(a->dpy, a->scr);
    a->cmap = DefaultColormap(a->dpy, a->scr);
    app_setup_window(a, argc, argv);
    if (!cfg.windowed && !app_under_window_maker(a))
        fputs("wmbat: Window Maker not detected, so this tile will not dock (use -w for a plain window)\n", stderr);
    a->tile = tile_new(a->dpy, a->root, a->depth, a->cmap);
    return a;
}

static void app_run(App *a)
{
    int xfd = ConnectionNumber(a->dpy);
    long long next = 0;                     /* read at once, then every cfg.interval seconds */
    while (!quit_flag) {
        while (XPending(a->dpy)) app_handle_event(a);
        if (quit_flag) break;
        long long now = now_ms();
        if (now >= next) {
            app_refresh(a);
            next = now + cfg.interval * 1000LL;
        }
        XFlush(a->dpy);
        long long to = next - now_ms();
        if (to < 0) to = 0;
        struct pollfd pf = { xfd, POLLIN, 0 };
        poll(&pf, 1, (int)to);
    }
}

static void app_destroy(App *a)
{
    tile_destroy(a->tile);
    if (a->gc) XFreeGC(a->dpy, a->gc);
    if (a->dpy) XCloseDisplay(a->dpy);
    free(a);
}

/* ------------------------------------------------------------------ */
/* main                                                                 */
/* ------------------------------------------------------------------ */
static void usage(const char *p)
{
    printf("wmbat %s - Window Maker battery monitor dockapp\n\n"
           "usage: %s [options]\n"
           "  -display DPY   X display\n"
           "  -w             run in a normal window instead of docking\n"
           "  -i SECONDS     seconds between reads, 1-300 (default 5)\n"
           "  -p DIR         power-supply directory (default " POWER_SUPPLY_DIR ")\n"
           "  -D PREFIX      debug: write PREFIX-tile.ppm after the first read and exit\n"
           "  -h, -v         help / version\n\n"
           "tile:  40-100 %%  teal     20-39 %%  amber     0-19 %%  red\n"
           "       \"--\" in amber: no battery, or its data cannot be read\n", VERSION, p);
}

static const char *opt_arg(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        fprintf(stderr, "wmbat: option %s needs an argument\n", argv[*i]);
        usage(argv[0]);
        exit(1);
    }
    return argv[++*i];
}

static long opt_num(const char *opt, const char *v, int base, long lo, long hi)
{
    char *end;
    errno = 0;
    long n = strtol(v, &end, base);
    if (errno || end == v || *end || n < lo || n > hi) {
        fprintf(stderr, "wmbat: bad value '%s' for %s\n", v, opt);
        exit(1);
    }
    return n;
}

static int on_x_io_error(Display *d) { (void)d; _exit(1); }

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-display") || !strcmp(a, "-d")) cfg.display = opt_arg(argc, argv, &i);
        else if (!strcmp(a, "-w")) cfg.windowed = 1;
        else if (!strcmp(a, "-i")) cfg.interval = (int)opt_num(a, opt_arg(argc, argv, &i), 10, 1, 300);
        else if (!strcmp(a, "-p")) cfg.dir = opt_arg(argc, argv, &i);
        else if (!strcmp(a, "-D")) cfg.dump = opt_arg(argc, argv, &i);
        else if (!strcmp(a, "-v")) { printf("wmbat %s\n", VERSION); return 0; }
        else { usage(argv[0]); return !strcmp(a, "-h") ? 0 : 1; }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_sig;             /* no SA_RESTART: let poll() wake up */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    XSetIOErrorHandler(on_x_io_error);

    App *app = app_new(argc, argv);
    if (cfg.dump) {
        app_refresh(app);
        app_dump(app);
    } else {
        app_run(app);
    }
    app_destroy(app);
    return 0;
}
