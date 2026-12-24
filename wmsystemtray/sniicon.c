/* wmsystemtray - StatusNotifierItem icons
 * Copyright © 2026  Reedman27
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/* An SNI item describes its icon either by name (looked up in an icon theme,
 * like a .desktop file's Icon=) or as raw ARGB pixels (IconPixmap). This file
 * turns either into an XRender picture of iconsize x iconsize pixels:
 *
 *   name   -> icon theme lookup -> file -> RLoadImage()  \
 *                                                          > RImage -> scale -> ARGB picture
 *   pixels -> RCreateImage()                             /
 *
 * Images are loaded and scaled with libwraster, Window Maker's own image
 * library, so whatever formats Window Maker can show (PNG, XPM, and on most
 * distributions SVG through ImageMagick) work here too. Drawing uses the
 * XRender extension's "Over" operator so antialiased edges blend with the
 * dock tile behind the icon, the same way XEmbed icons look.
 *
 * The theme lookup follows the freedesktop.org Icon Theme Specification in
 * a reduced form: index.theme Directories/Inherits and the size-distance
 * rule, but no scaled (HiDPI) directories and no cache files.
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <wraster.h>

#include "sni.h"

struct theme_dir {
    char *name;                 /* e.g. "24x24/apps" */
    int size, minsize, maxsize, threshold;
    enum { DIR_FIXED, DIR_SCALABLE, DIR_THRESHOLD } type;
};

struct theme {
    char *name;
    struct theme_dir *dirs;
    int ndirs;
};

static RContext *rctx = NULL;
static XRenderPictFormat *argb_format = NULL;
static GC argb_gc = None;       /* GC for depth-32 pixmaps */
static GC draw_gc = None;       /* fgcolor, for placeholders */

static char **bases = NULL;     /* icon base directories, NULL-terminated */
static struct theme *themes = NULL;
static int nthemes = 0;

static const char *exts[] = { ".png", ".svg", ".xpm" };

/* ------------------------------------------------------------------------
 * Icon theme lookup
 */

static void add_base(int *n, const char *dir, const char *suffix){
    char buf[4096];
    char **nb;
    if(!dir || !*dir) return;
    snprintf(buf, sizeof(buf), "%s%s", dir, suffix);
    if(access(buf, R_OK|X_OK)) return;
    nb = realloc(bases, (*n + 2) * sizeof(*bases));
    if(!nb) return;
    bases = nb;
    if((bases[*n] = strdup(buf))) (*n)++;
    bases[*n] = NULL;
}

/* $HOME/.icons, $XDG_DATA_HOME/icons, $XDG_DATA_DIRS/icons, /usr/share/pixmaps */
static void find_bases(void){
    int n = 0;
    const char *home = getenv("HOME");
    const char *dh = getenv("XDG_DATA_HOME");
    const char *dd = getenv("XDG_DATA_DIRS");
    char buf[4096];

    bases = calloc(1, sizeof(*bases));
    if(!bases) return;
    if(home) add_base(&n, home, "/.icons");
    if(dh && *dh) add_base(&n, dh, "/icons");
    else if(home){
        snprintf(buf, sizeof(buf), "%s/.local/share", home);
        add_base(&n, buf, "/icons");
    }
    if(!dd || !*dd) dd = "/usr/local/share:/usr/share";
    while(*dd){
        size_t len = strcspn(dd, ":");
        if(len && len < sizeof(buf)){
            memcpy(buf, dd, len);
            buf[len] = '\0';
            add_base(&n, buf, "/icons");
        }
        dd += len;
        if(*dd == ':') dd++;
    }
    add_base(&n, "/usr/share/pixmaps", "");
}

static char *trim(char *s){
    while(*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while(e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';
    return s;
}

static Bool have_theme(const char *name){
    for(int i = 0; i < nthemes; i++)
        if(!strcmp(themes[i].name, name)) return True;
    return False;
}

/* Read <base>/<name>/index.theme and add the theme, then the themes it
 * inherits from. depth stops inheritance loops in broken themes. */
static void load_theme(const char *name, int depth){
    char path[4096], line[4096], *inherits = NULL, *dirlist = NULL;
    FILE *f = NULL;
    struct theme *nt, *t;

    if(depth > 10 || !name || !*name || have_theme(name) || strchr(name, '/')) return;
    for(int i = 0; bases && bases[i] && !f; i++){
        snprintf(path, sizeof(path), "%s/%s/index.theme", bases[i], name);
        f = fopen(path, "r");
    }
    if(!f) return;

    nt = realloc(themes, (nthemes + 1) * sizeof(*themes));
    if(!nt){ fclose(f); return; }
    themes = nt;
    t = &themes[nthemes];
    t->name = strdup(name);
    t->dirs = NULL;
    t->ndirs = 0;
    if(!t->name){ fclose(f); return; }
    nthemes++;

    // Two kinds of sections matter: [Icon Theme] (Directories=, Inherits=)
    // and one [<dir>] section per directory with its sizes.
    struct theme_dir *cur = NULL;
    Bool in_main = False;
    while(fgets(line, sizeof(line), f)){
        char *l = trim(line), *eq;
        if(*l == '[' ){
            char *end = strchr(l, ']');
            cur = NULL;
            in_main = False;
            if(!end) continue;
            *end = '\0';
            l++;
            if(!strcmp(l, "Icon Theme")){ in_main = True; continue; }
            for(int i = 0; i < t->ndirs; i++)
                if(!strcmp(t->dirs[i].name, l)) cur = &t->dirs[i];
            continue;
        }
        if(!(eq = strchr(l, '='))) continue;
        *eq = '\0';
        char *key = trim(l), *val = trim(eq + 1);
        if(in_main){
            if(!strcmp(key, "Directories") && !dirlist){
                dirlist = strdup(val);
                // Create the directory entries now, so their sections
                // (which follow) can find them.
                for(char *s = dirlist; s && *s; ){
                    size_t len = strcspn(s, ",");
                    struct theme_dir *nd = realloc(t->dirs, (t->ndirs + 1) * sizeof(*t->dirs));
                    if(!nd) break;
                    t->dirs = nd;
                    nd = &t->dirs[t->ndirs];
                    if(!(nd->name = strndup(s, len))) break;
                    nd->size = nd->minsize = nd->maxsize = 0;
                    nd->threshold = 2;
                    nd->type = DIR_THRESHOLD;
                    if(*nd->name) t->ndirs++;
                    else free(nd->name);
                    s += len;
                    if(*s == ',') s++;
                }
            } else if(!strcmp(key, "Inherits") && !inherits){
                inherits = strdup(val);
            }
        } else if(cur){
            if(!strcmp(key, "Size")) cur->size = atoi(val);
            else if(!strcmp(key, "MinSize")) cur->minsize = atoi(val);
            else if(!strcmp(key, "MaxSize")) cur->maxsize = atoi(val);
            else if(!strcmp(key, "Threshold")) cur->threshold = atoi(val);
            else if(!strcmp(key, "Scale") && atoi(val) > 1) cur->size = -1; /* HiDPI: skip */
            else if(!strcmp(key, "Type")){
                if(!strcmp(val, "Fixed")) cur->type = DIR_FIXED;
                else if(!strcmp(val, "Scalable")) cur->type = DIR_SCALABLE;
                else cur->type = DIR_THRESHOLD;
            }
        }
    }
    fclose(f);
    free(dirlist);

    // Fill in defaults the spec gives for missing keys.
    for(int i = 0; i < t->ndirs; i++){
        struct theme_dir *d = &t->dirs[i];
        if(!d->minsize) d->minsize = d->size;
        if(!d->maxsize) d->maxsize = d->size;
    }

    if(inherits){
        for(char *s = inherits; *s; ){
            size_t len = strcspn(s, ",");
            char *n = strndup(s, len);
            if(n){ load_theme(trim(n), depth + 1); free(n); }
            s += len;
            if(*s == ',') s++;
        }
        free(inherits);
    }
}

/* The "DirectorySizeDistance" function of the Icon Theme Specification. */
static int size_distance(const struct theme_dir *d, int size){
    switch(d->type){
      case DIR_FIXED:
        return abs(d->size - size);
      case DIR_SCALABLE:
        if(size < d->minsize) return d->minsize - size;
        if(size > d->maxsize) return size - d->maxsize;
        return 0;
      default:
        if(size < d->size - d->threshold) return d->size - d->threshold - size;
        if(size > d->size + d->threshold) return size - d->size - d->threshold;
        return 0;
    }
}

/* True for a readable regular file. Icon paths can come from other
 * programs (IconName, IconThemePath); a FIFO or device there would make the
 * image loader block or read forever. */
static Bool readable_file(const char *path){
    struct stat st;
    return !access(path, R_OK) && !stat(path, &st) && S_ISREG(st.st_mode);
}

/* Look for name.{png,svg,xpm} in base/theme/dir; return a malloc()ed path. */
static char *try_file(const char *base, const char *theme, const char *dir, const char *name){
    char path[4096];
    for(size_t e = 0; e < sizeof(exts)/sizeof(*exts); e++){
        if(theme) snprintf(path, sizeof(path), "%s/%s/%s/%s%s", base, theme, dir, name, exts[e]);
        else snprintf(path, sizeof(path), "%s/%s%s", base, name, exts[e]);
        if(readable_file(path)) return strdup(path);
    }
    return NULL;
}

/* Find the best file for an icon name in one theme, searching the extra
 * base (the item's IconThemePath) first. */
static char *lookup_in_theme(const struct theme *t, const char *name, const char *extra){
    char *best = NULL;
    int best_dist = -1;
    for(int i = 0; i < t->ndirs; i++){
        const struct theme_dir *d = &t->dirs[i];
        if(d->size < 0) continue;
        int dist = size_distance(d, iconsize);
        if(best && dist >= best_dist) continue;
        char *p = NULL;
        if(extra) p = try_file(extra, t->name, d->name, name);
        for(int b = 0; !p && bases && bases[b]; b++)
            p = try_file(bases[b], t->name, d->name, name);
        if(p){
            free(best);
            best = p;
            best_dist = dist;
            if(dist == 0) break;
        }
    }
    return best;
}

static char *lookup_icon(const char *name, const char *extra){
    char *p;
    if(!name || !*name) return NULL;
    // Some programs give a full path instead of a name.
    if(name[0] == '/') return readable_file(name) ? strdup(name) : NULL;
    if(strchr(name, '/')) return NULL;

    // libappindicator programs often put their icons straight into the
    // IconThemePath directory.
    if(extra && extra[0] == '/' && (p = try_file(extra, NULL, NULL, name))) return p;
    for(int i = 0; i < nthemes; i++)
        if((p = lookup_in_theme(&themes[i], name, (extra && extra[0] == '/') ? extra : NULL))) return p;
    // Last resort: unthemed icons directly in a base dir (/usr/share/pixmaps).
    for(int b = 0; bases && bases[b]; b++)
        if((p = try_file(bases[b], NULL, NULL, name))) return p;
    return NULL;
}

/* The theme GTK programs in this session use, if configured. */
static char *gtk_theme_name(void){
    const char *ch = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    static const char *files[] = { "gtk-3.0/settings.ini", "gtk-4.0/settings.ini" };
    char path[4096], line[1024];
    for(size_t i = 0; i < sizeof(files)/sizeof(*files); i++){
        if(ch && *ch) snprintf(path, sizeof(path), "%s/%s", ch, files[i]);
        else if(home) snprintf(path, sizeof(path), "%s/.config/%s", home, files[i]);
        else return NULL;
        FILE *f = fopen(path, "r");
        if(!f) continue;
        while(fgets(line, sizeof(line), f)){
            char *l = trim(line), *eq = strchr(l, '=');
            if(!eq) continue;
            *eq = '\0';
            if(!strcmp(trim(l), "gtk-icon-theme-name")){
                char *v = strdup(trim(eq + 1));
                fclose(f);
                return v;
            }
        }
        fclose(f);
    }
    return NULL;
}

/* ------------------------------------------------------------------------
 * Images
 */

static RImage *image_from_pixmap(const struct sni_pixmap *p){
    if(!p->argb) return NULL;
    RImage *img = RCreateImage(p->width, p->height, True);
    if(!img) return NULL;
    const unsigned char *s = p->argb;
    unsigned char *d = img->data;
    // IconPixmap is ARGB32 in network (big-endian) byte order, so the bytes
    // of each pixel are A, R, G, B. RImage wants R, G, B, A.
    for(int i = 0; i < p->width * p->height; i++, s += 4, d += 4){
        d[0] = s[1]; d[1] = s[2]; d[2] = s[3]; d[3] = s[0];
    }
    return img;
}

static RImage *image_from_name(const char *name, const char *extra){
    if(!name || !*name) return NULL;
    char *file = lookup_icon(name, extra);
    if(!file){
        warn(DEBUG_INFO, "sni: icon '%s' not found in the icon theme", name);
        return NULL;
    }
    RImage *img = RLoadImage(rctx, file, 0);
    if(!img) warn(DEBUG_INFO, "sni: cannot load %s (wraster error %d)", file, RErrorCode);
    else warn(DEBUG_DEBUG, "sni: icon '%s' -> %s", name, file);
    free(file);
    return img;
}

/* Turn an RImage into a premultiplied ARGB picture of iconsize x iconsize,
 * the image scaled to fit and centred. Returns None on failure. */
static Picture make_picture(RImage *img){
    int w = img->width, h = img->height;
    if(w <= 0 || h <= 0) return None;

    // Keep the aspect ratio.
    int nw = iconsize, nh = iconsize;
    if(w > h) nh = (h * iconsize + w / 2) / w;
    else if(h > w) nw = (w * iconsize + h / 2) / h;
    if(nw < 1) nw = 1;
    if(nh < 1) nh = 1;

    RImage *scaled = img;
    if(nw != w || nh != h){
        scaled = RSmoothScaleImage(img, nw, nh);
        if(!scaled) return None;
    }

    Pixmap pix = XCreatePixmap(display, root, iconsize, iconsize, 32);
    if(argb_gc == None) argb_gc = XCreateGC(display, pix, 0, NULL);
    Picture pict = XRenderCreatePicture(display, pix, argb_format, 0, NULL);
    XRenderColor clear = { 0, 0, 0, 0 };
    XRenderFillRectangle(display, PictOpSrc, pict, &clear, 0, 0, iconsize, iconsize);

    // XCreateImage only describes the memory layout; for a depth-32 ZPixmap
    // XPutPixel stores the 32-bit value as-is, so the visual is irrelevant.
    XImage *xi = XCreateImage(display, DefaultVisual(display, screen), 32, ZPixmap, 0, NULL, nw, nh, 32, 0);
    if(xi && (xi->data = malloc((size_t)xi->bytes_per_line * nh))){
        int bpp = scaled->format == RRGBAFormat ? 4 : 3;
        const unsigned char *s = scaled->data;
        for(int y = 0; y < nh; y++){
            for(int x = 0; x < nw; x++, s += bpp){
                unsigned long a = bpp == 4 ? s[3] : 255;
                // XRender expects premultiplied alpha: colour * alpha.
                unsigned long r = s[0] * a / 255, g = s[1] * a / 255, b = s[2] * a / 255;
                XPutPixel(xi, x, y, a << 24 | r << 16 | g << 8 | b);
            }
        }
        XPutImage(display, pix, argb_gc, xi, 0, 0, (iconsize - nw) / 2, (iconsize - nh) / 2, nw, nh);
    }
    if(xi) XDestroyImage(xi);   /* also frees xi->data */
    // The picture keeps the pixmap's contents alive; we need no handle to it.
    XFreePixmap(display, pix);
    if(scaled != img) RReleaseImage(scaled);
    return pict;
}

void sni_pixmap_clear(struct sni_pixmap *p){
    free(p->argb);
    p->argb = NULL;
    p->width = p->height = 0;
}

void sni_icon_render(struct sni_item *it){
    RImage *img = NULL;

    if(it->icon_pict){
        XRenderFreePicture(display, it->icon_pict);
        it->icon_pict = None;
    }
    // The spec asks hosts to prefer names over pixmaps when both exist.
    if(it->status && !strcmp(it->status, "NeedsAttention")){
        img = image_from_name(it->attention_icon_name, it->icon_theme_path);
        if(!img) img = image_from_pixmap(&it->attention_pixmap);
    }
    if(!img) img = image_from_name(it->icon_name, it->icon_theme_path);
    if(!img) img = image_from_pixmap(&it->icon_pixmap);
    if(!img){
        warn(DEBUG_WARN, "sni: item %s has no usable icon", it->id ? it->id : it->service);
        return;
    }
    it->icon_pict = make_picture(img);
    RReleaseImage(img);
}

void sni_icon_draw(struct sni_item *it){
    if(!it->win_pict) return;
    if(it->icon_pict){
        XRenderComposite(display, PictOpOver, it->icon_pict, None, it->win_pict,
                         0, 0, 0, 0, 0, 0, iconsize, iconsize);
    } else {
        // No icon at all: a small frame, so the item can still be clicked.
        XDrawRectangle(display, it->win, draw_gc, 3, 3, iconsize - 7, iconsize - 7);
    }
    // NeedsAttention without a separate attention icon: mark it with a
    // frame in the text colour. Static, no blinking.
    if(it->status && !strcmp(it->status, "NeedsAttention") &&
       !it->attention_icon_name && !it->attention_pixmap.argb)
        XDrawRectangle(display, it->win, draw_gc, 0, 0, iconsize - 1, iconsize - 1);
}

/* ------------------------------------------------------------------------
 * Setup
 */

Bool sni_icon_init(const char *icon_theme){
    int ev, err;
    if(!XRenderQueryExtension(display, &ev, &err)){
        warn(DEBUG_WARN, "sni: the X server has no RENDER extension");
        return False;
    }
    argb_format = XRenderFindStandardFormat(display, PictStandardARGB32);
    if(!argb_format){
        warn(DEBUG_WARN, "sni: the X server has no 32-bit ARGB picture format");
        return False;
    }
    rctx = RCreateContext(display, screen, NULL);
    if(!rctx){
        warn(DEBUG_WARN, "sni: cannot create a wraster context (error %d)", RErrorCode);
        return False;
    }
    draw_gc = XCreateGC(display, root, 0, NULL);
    XSetForeground(display, draw_gc, fgpixel);

    find_bases();
    char *gtk = icon_theme ? NULL : gtk_theme_name();
    // The configured theme first; without one, GTK's built-in default
    // (Adwaita). hicolor is the fallback every theme must end in.
    load_theme(icon_theme ? icon_theme : gtk ? gtk : "Adwaita", 0);
    if(icon_theme && !nthemes) warn(DEBUG_WARN, "sni: icon theme '%s' not found", icon_theme);
    free(gtk);
    load_theme("hicolor", 0);
    for(int i = 0; i < nthemes; i++)
        warn(DEBUG_DEBUG, "sni: icon theme %d: %s (%d directories)", i, themes[i].name, themes[i].ndirs);
    return True;
}

void sni_icon_deinit(void){
    for(int i = 0; i < nthemes; i++){
        for(int j = 0; j < themes[i].ndirs; j++) free(themes[i].dirs[j].name);
        free(themes[i].dirs);
        free(themes[i].name);
    }
    free(themes);
    themes = NULL;
    nthemes = 0;
    for(int i = 0; bases && bases[i]; i++) free(bases[i]);
    free(bases);
    bases = NULL;
    if(argb_gc != None) XFreeGC(display, argb_gc);
    if(draw_gc != None) XFreeGC(display, draw_gc);
    argb_gc = draw_gc = None;
    if(rctx) RDestroyContext(rctx);
    rctx = NULL;
}
