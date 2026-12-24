/* wmsystemtray - DBusMenu popup menus for StatusNotifierItems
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

/* Most SNI programs do not draw their own context menu. They export it over
 * D-Bus with the com.canonical.dbusmenu interface (the "Menu" property of the
 * item) and expect the tray to show it. This file does the basic part of
 * that:
 *   - AboutToShow(0) + GetLayout(0, -1, []) when the menu is opened,
 *   - draw it: labels, separators, disabled items, check and radio marks,
 *     submenus (opened on hover),
 *   - Event(id, "clicked", 0, time) when an entry is chosen.
 * Icons in menus, shortcuts and live updates of an open menu are left out.
 *
 * Only one menu can be open at a time; all state lives in the static
 * "menu" struct below.
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>

#include "sni.h"

#define MAX_LEVELS   8      /* nested submenus we are willing to show */
#define MAX_DEPTH    16     /* nesting we are willing to parse */
#define MAX_CHILDREN 256    /* entries per menu we are willing to parse */
#define MAX_WIDTH    400
#define PAD          6
#define MARK_W       16     /* space for check/radio marks */
#define ARROW_W      12     /* space for the submenu arrow */
#define SEP_H        6

struct mnode {
    dbus_int32_t id;
    char *label;            /* mnemonic underscores removed */
    Bool enabled, visible, separator, submenu;
    int toggle;             /* 0 none, 1 checkmark, 2 radio */
    Bool toggled;
    struct mnode **children;
    int nchildren;
};

struct mlevel {
    Window w;
    XftDraw *draw;
    struct mnode *node;     /* the entry whose children this window shows */
    int x, y, width, height;
    int hl;                 /* highlighted child index, -1 for none */
};

static struct {
    struct sni_item *item;  /* whose menu is open/loading, NULL if none */
    char *service, *path;
    DBusPendingCall *call;
    int x, y;
    struct mnode *root;
    struct mlevel levels[MAX_LEVELS];
    int nlevels;
    Bool grabbed;
    XftFont *font;
    XftColor text, disabled, hltext;
    unsigned long bg, hlbg, light, dark;
} menu;

/* ------------------------------------------------------------------------
 * The menu tree
 */

static void node_free(struct mnode *n){
    if(!n) return;
    for(int i = 0; i < n->nchildren; i++) node_free(n->children[i]);
    free(n->children);
    free(n->label);
    free(n);
}

/* "_Open" -> "Open", "Save __as" -> "Save _as" */
static char *strip_mnemonic(const char *s){
    char *out = malloc(strlen(s) + 1), *d = out;
    if(!out) return NULL;
    for(; *s; s++){
        if(*s == '_'){
            if(s[1] == '_') *d++ = *++s;
            continue;
        }
        *d++ = *s;
    }
    *d = '\0';
    return out;
}

/* Parse one (ia{sv}av) layout node. */
static struct mnode *parse_node(DBusMessageIter *st, int depth){
    DBusMessageIter props, entry, var, kids, kidvar;
    struct mnode *n;

    if(depth > MAX_DEPTH || dbus_message_iter_get_arg_type(st) != DBUS_TYPE_STRUCT) return NULL;
    if(!(n = calloc(1, sizeof(*n)))) return NULL;
    n->enabled = n->visible = True;

    DBusMessageIter f;
    dbus_message_iter_recurse(st, &f);
    if(dbus_message_iter_get_arg_type(&f) != DBUS_TYPE_INT32){ free(n); return NULL; }
    dbus_message_iter_get_basic(&f, &n->id);
    dbus_message_iter_next(&f);

    // Properties. Anything missing keeps the default the interface defines.
    if(dbus_message_iter_get_arg_type(&f) == DBUS_TYPE_ARRAY){
        dbus_message_iter_recurse(&f, &props);
        for(; dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&props)){
            const char *key, *s;
            dbus_bool_t b;
            dbus_int32_t i;
            dbus_message_iter_recurse(&props, &entry);
            if(dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) continue;
            dbus_message_iter_get_basic(&entry, &key);
            dbus_message_iter_next(&entry);
            if(dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) continue;
            dbus_message_iter_recurse(&entry, &var);
            int t = dbus_message_iter_get_arg_type(&var);
            if(t == DBUS_TYPE_STRING){
                dbus_message_iter_get_basic(&var, &s);
                if(!strcmp(key, "label")){ free(n->label); n->label = strip_mnemonic(s); }
                else if(!strcmp(key, "type")) n->separator = !strcmp(s, "separator");
                else if(!strcmp(key, "toggle-type")) n->toggle = !strcmp(s, "checkmark") ? 1 : !strcmp(s, "radio") ? 2 : 0;
                else if(!strcmp(key, "children-display")) n->submenu = !strcmp(s, "submenu");
            } else if(t == DBUS_TYPE_BOOLEAN){
                dbus_message_iter_get_basic(&var, &b);
                if(!strcmp(key, "enabled")) n->enabled = b;
                else if(!strcmp(key, "visible")) n->visible = b;
            } else if(t == DBUS_TYPE_INT32 && !strcmp(key, "toggle-state")){
                dbus_message_iter_get_basic(&var, &i);
                n->toggled = (i == 1);
            }
        }
        dbus_message_iter_next(&f);
    }

    // Children: an array of variants, each holding another (ia{sv}av).
    if(dbus_message_iter_get_arg_type(&f) == DBUS_TYPE_ARRAY){
        dbus_message_iter_recurse(&f, &kids);
        for(; dbus_message_iter_get_arg_type(&kids) == DBUS_TYPE_VARIANT; dbus_message_iter_next(&kids)){
            if(n->nchildren >= MAX_CHILDREN) break;
            dbus_message_iter_recurse(&kids, &kidvar);
            struct mnode *c = parse_node(&kidvar, depth + 1);
            if(!c) continue;
            struct mnode **nc = realloc(n->children, (n->nchildren + 1) * sizeof(*nc));
            if(!nc){ node_free(c); break; }
            n->children = nc;
            n->children[n->nchildren++] = c;
        }
    }
    // Some exporters forget children-display; children make it a submenu.
    if(n->nchildren) n->submenu = True;
    if(!n->label) n->label = strdup("");
    return n;
}

/* ------------------------------------------------------------------------
 * Drawing
 */

static int item_height(const struct mnode *n){
    if(n->separator) return SEP_H;
    return menu.font->ascent + menu.font->descent + 4;
}

static int text_width(const char *s){
    XGlyphInfo gi;
    XftTextExtentsUtf8(display, menu.font, (const FcChar8 *)s, strlen(s), &gi);
    return gi.xOff;
}

static unsigned long alloc_pixel(const char *name, unsigned long fallback){
    XColor c;
    Colormap cm = DefaultColormap(display, screen);
    if(XParseColor(display, cm, name, &c) && XAllocColor(display, cm, &c)) return c.pixel;
    return fallback;
}

static void draw_level(struct mlevel *l){
    GC gc = DefaultGC(display, screen);
    int y = 1;
    XSetForeground(display, gc, menu.bg);
    XFillRectangle(display, l->w, gc, 0, 0, l->width, l->height);

    for(int i = 0; i < l->node->nchildren; i++){
        struct mnode *n = l->node->children[i];
        if(!n->visible) continue;
        int h = item_height(n);
        if(n->separator){
            XSetForeground(display, gc, menu.dark);
            XDrawLine(display, l->w, gc, 2, y + h/2 - 1, l->width - 3, y + h/2 - 1);
            XSetForeground(display, gc, menu.light);
            XDrawLine(display, l->w, gc, 2, y + h/2, l->width - 3, y + h/2);
            y += h;
            continue;
        }
        Bool hl = (i == l->hl && n->enabled);
        if(hl){
            XSetForeground(display, gc, menu.hlbg);
            XFillRectangle(display, l->w, gc, 1, y, l->width - 2, h);
        }
        XftColor *col = !n->enabled ? &menu.disabled : hl ? &menu.hltext : &menu.text;
        int mid = y + h / 2;
        if(n->toggle && n->toggled){
            XSetForeground(display, gc, col->pixel);
            if(n->toggle == 2){
                XFillArc(display, l->w, gc, PAD, mid - 3, 7, 7, 0, 360 * 64);
            } else {
                XPoint p[3] = { { PAD, mid }, { PAD + 3, mid + 3 }, { PAD + 9, mid - 4 } };
                XSetLineAttributes(display, gc, 2, LineSolid, CapButt, JoinMiter);
                XDrawLines(display, l->w, gc, p, 3, CoordModeOrigin);
                XSetLineAttributes(display, gc, 0, LineSolid, CapButt, JoinMiter);
            }
        }
        XftDrawStringUtf8(l->draw, col, menu.font, PAD + MARK_W, y + 2 + menu.font->ascent,
                          (const FcChar8 *)n->label, strlen(n->label));
        if(n->submenu){
            XPoint p[3] = { { l->width - PAD - 5, mid - 4 }, { l->width - PAD, mid }, { l->width - PAD - 5, mid + 4 } };
            XSetForeground(display, gc, col->pixel);
            XFillPolygon(display, l->w, gc, p, 3, Convex, CoordModeOrigin);
        }
        y += h;
    }
    // A raised bevel, as Window Maker draws its own menus.
    XSetForeground(display, gc, menu.light);
    XDrawLine(display, l->w, gc, 0, 0, l->width - 1, 0);
    XDrawLine(display, l->w, gc, 0, 0, 0, l->height - 1);
    XSetForeground(display, gc, menu.dark);
    XDrawLine(display, l->w, gc, 0, l->height - 1, l->width - 1, l->height - 1);
    XDrawLine(display, l->w, gc, l->width - 1, 0, l->width - 1, l->height - 1);
}

/* Index of the visible child at window coordinate y, or -1. */
static int child_at(struct mlevel *l, int y){
    int top = 1;
    for(int i = 0; i < l->node->nchildren; i++){
        struct mnode *n = l->node->children[i];
        if(!n->visible) continue;
        int h = item_height(n);
        if(y >= top && y < top + h) return n->separator ? -1 : i;
        top += h;
    }
    return -1;
}

static int child_top(struct mlevel *l, int idx){
    int top = 1;
    for(int i = 0; i < idx; i++)
        if(l->node->children[i]->visible) top += item_height(l->node->children[i]);
    return top;
}

/* ------------------------------------------------------------------------
 * Opening and closing levels
 */

static void close_levels_from(int first){
    while(menu.nlevels > first){
        struct mlevel *l = &menu.levels[--menu.nlevels];
        XftDrawDestroy(l->draw);
        XDestroyWindow(display, l->w);
    }
}

static void send_about_to_show(dbus_int32_t id){
    DBusMessage *m = dbus_message_new_method_call(menu.service, menu.path, DBUSMENU_IFACE, "AboutToShow");
    if(!m) return;
    dbus_message_append_args(m, DBUS_TYPE_INT32, &id, DBUS_TYPE_INVALID);
    dbus_message_set_no_reply(m, TRUE);
    dbus_connection_send(sni_bus, m, NULL);
    dbus_message_unref(m);
}

/* Show node's children in a new window at (x, y) root coordinates; for a
 * submenu, alt_x is where it goes if there is no room on the right. */
static Bool open_level(struct mnode *node, int x, int y, int alt_x){
    int w = 0, h = 2;
    if(menu.nlevels >= MAX_LEVELS) return False;
    for(int i = 0; i < node->nchildren; i++){
        struct mnode *n = node->children[i];
        if(!n->visible) continue;
        h += item_height(n);
        if(!n->separator){
            int tw = text_width(n->label);
            if(tw > w) w = tw;
        }
    }
    if(h <= 2) return False;
    w += 2 * PAD + MARK_W + ARROW_W;
    if(w > MAX_WIDTH) w = MAX_WIDTH;

    int sw = DisplayWidth(display, screen), sh = DisplayHeight(display, screen);
    if(x + w > sw) x = (alt_x >= 0) ? alt_x - w : sw - w;
    if(x < 0) x = 0;
    if(y + h > sh) y = sh - h;
    if(y < 0) y = 0;

    XSetWindowAttributes a;
    a.override_redirect = True;
    a.save_under = True;
    a.background_pixel = menu.bg;
    a.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | KeyPressMask;
    struct mlevel *l = &menu.levels[menu.nlevels];
    l->w = XCreateWindow(display, root, x, y, w, h, 0, CopyFromParent, InputOutput, CopyFromParent,
                         CWOverrideRedirect | CWSaveUnder | CWBackPixel | CWEventMask, &a);
    l->draw = XftDrawCreate(display, l->w, DefaultVisual(display, screen), DefaultColormap(display, screen));
    if(!l->draw){
        XDestroyWindow(display, l->w);
        return False;
    }
    l->node = node;
    l->x = x; l->y = y; l->width = w; l->height = h;
    l->hl = -1;
    menu.nlevels++;
    XMapRaised(display, l->w);
    return True;
}

static void free_resources(void){
    if(menu.font){
        Visual *v = DefaultVisual(display, screen);
        Colormap cm = DefaultColormap(display, screen);
        XftColorFree(display, v, cm, &menu.text);
        XftColorFree(display, v, cm, &menu.disabled);
        XftColorFree(display, v, cm, &menu.hltext);
        XftFontClose(display, menu.font);
        menu.font = NULL;
    }
}

void sni_menu_close(void){
    if(menu.call){
        dbus_pending_call_cancel(menu.call);
        dbus_pending_call_unref(menu.call);
        menu.call = NULL;
    }
    close_levels_from(0);
    if(menu.grabbed){
        XUngrabPointer(display, CurrentTime);
        XUngrabKeyboard(display, CurrentTime);
        menu.grabbed = False;
    }
    node_free(menu.root);
    menu.root = NULL;
    free(menu.service); free(menu.path);
    menu.service = menu.path = NULL;
    menu.item = NULL;
    free_resources();
}

void sni_menu_item_gone(struct sni_item *item){
    if(menu.item == item) sni_menu_close();
}

static Bool load_resources(void){
    Visual *v = DefaultVisual(display, screen);
    Colormap cm = DefaultColormap(display, screen);
    // Colours of Window Maker's default theme; the dockapp does not try to
    // read the user's theme.
    menu.font = XftFontOpenName(display, screen, "sans-serif:pixelsize=12");
    if(!menu.font) return False;
    if(!XftColorAllocName(display, v, cm, "black", &menu.text) ||
       !XftColorAllocName(display, v, cm, "gray40", &menu.disabled) ||
       !XftColorAllocName(display, v, cm, "black", &menu.hltext)){
        XftFontClose(display, menu.font);
        menu.font = NULL;
        return False;
    }
    menu.bg = alloc_pixel("#aeaaae", WhitePixel(display, screen));
    menu.hlbg = alloc_pixel("white", WhitePixel(display, screen));
    menu.light = alloc_pixel("#e6e6e6", WhitePixel(display, screen));
    menu.dark = alloc_pixel("#555555", BlackPixel(display, screen));
    return True;
}

static void layout_reply(DBusPendingCall *pc, void *data){
    (void)data;
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    DBusMessageIter iter;
    dbus_pending_call_unref(menu.call);
    menu.call = NULL;
    if(!reply) return;

    if(dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
       dbus_message_iter_init(reply, &iter) &&
       dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_UINT32 &&
       dbus_message_iter_next(&iter))
        menu.root = parse_node(&iter, 0);
    else
        warn(DEBUG_WARN, "sni: cannot read the menu of %s: %s", menu.service,
             dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR ? dbus_message_get_error_name(reply) : "bad reply");
    dbus_message_unref(reply);

    if(!menu.root || !load_resources() || !open_level(menu.root, menu.x, menu.y, -1)){
        sni_menu_close();
        return;
    }
    // Grab the pointer and keyboard so a click anywhere else closes the
    // menu. owner_events=True: events over our own windows go to them.
    if(XGrabPointer(display, menu.levels[0].w, True,
                    ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                    GrabModeAsync, GrabModeAsync, None, None, CurrentTime) == GrabSuccess){
        menu.grabbed = True;
        XGrabKeyboard(display, menu.levels[0].w, True, GrabModeAsync, GrabModeAsync, CurrentTime);
    } else {
        warn(DEBUG_WARN, "sni: cannot grab the pointer, closing the menu");
        sni_menu_close();
    }
}

void sni_menu_open(struct sni_item *item, int x, int y, Time t){
    (void)t;
    sni_menu_close();
    if(!sni_bus || !item->menu_path) return;
    // Talk to the unique name when we know it: it cannot be taken over by
    // another program in the meantime.
    menu.service = strdup(item->owner ? item->owner : item->service);
    menu.path = strdup(item->menu_path);
    if(!menu.service || !menu.path){
        sni_menu_close();
        return;
    }
    menu.item = item;
    menu.x = x;
    menu.y = y;

    send_about_to_show(0);
    DBusMessage *m = dbus_message_new_method_call(menu.service, menu.path, DBUSMENU_IFACE, "GetLayout");
    if(!m){ sni_menu_close(); return; }
    dbus_int32_t parent = 0, depth = -1;
    DBusMessageIter it, arr;
    dbus_message_append_args(m, DBUS_TYPE_INT32, &parent, DBUS_TYPE_INT32, &depth, DBUS_TYPE_INVALID);
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);   /* all properties */
    dbus_message_iter_close_container(&it, &arr);
    menu.call = sni_call(m, layout_reply, NULL);
    if(!menu.call) sni_menu_close();
}

/* ------------------------------------------------------------------------
 * Interaction
 */

static void activate(struct mnode *n, Time t){
    DBusMessage *m = dbus_message_new_method_call(menu.service, menu.path, DBUSMENU_IFACE, "Event");
    if(m){
        const char *ev = "clicked";
        dbus_int32_t id = n->id, zero = 0;
        dbus_uint32_t ts = (dbus_uint32_t)t;
        DBusMessageIter it, var;
        dbus_message_iter_init_append(m, &it);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &id);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &ev);
        dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "i", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &zero);
        dbus_message_iter_close_container(&it, &var);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &ts);
        dbus_message_set_no_reply(m, TRUE);
        dbus_connection_send(sni_bus, m, NULL);
        dbus_message_unref(m);
    }
    sni_menu_close();
}

/* Highlight entry idx of level li; open its submenu if it has one. */
static void set_highlight(int li, int idx){
    struct mlevel *l = &menu.levels[li];
    if(l->hl == idx && menu.nlevels > li + 1) return;
    if(l->hl != idx){
        l->hl = idx;
        draw_level(l);
    }
    close_levels_from(li + 1);
    if(idx < 0) return;
    struct mnode *n = l->node->children[idx];
    if(n->submenu && n->enabled){
        send_about_to_show(n->id);
        open_level(n, l->x + l->width - 2, l->y + child_top(l, idx) - 1, l->x + 2);
    }
}

static int level_at(int rx, int ry){
    for(int i = menu.nlevels - 1; i >= 0; i--){
        struct mlevel *l = &menu.levels[i];
        if(rx >= l->x && rx < l->x + l->width && ry >= l->y && ry < l->y + l->height) return i;
    }
    return -1;
}

static void move_highlight(int li, int dir){
    struct mlevel *l = &menu.levels[li];
    int n = l->node->nchildren, i = l->hl;
    for(int tries = 0; tries < n; tries++){
        i = (i < 0) ? (dir > 0 ? 0 : n - 1) : (i + dir + n) % n;
        struct mnode *c = l->node->children[i];
        if(c->visible && !c->separator && c->enabled){
            l->hl = i;
            close_levels_from(li + 1);
            draw_level(l);
            return;
        }
    }
}

Bool sni_menu_handle_event(XEvent *ev){
    if(!menu.nlevels) return False;
    int li = -1;
    for(int i = 0; i < menu.nlevels; i++)
        if(menu.levels[i].w == ev->xany.window) li = i;
    if(li < 0) return False;

    switch(ev->type){
      case Expose:
        if(ev->xexpose.count == 0) draw_level(&menu.levels[li]);
        break;

      case MotionNotify: {
        int at = level_at(ev->xmotion.x_root, ev->xmotion.y_root);
        if(at >= 0){
            struct mlevel *l = &menu.levels[at];
            set_highlight(at, child_at(l, ev->xmotion.y_root - l->y));
        }
        break;
      }

      case ButtonPress:
        // A press outside every menu window closes the menu.
        if(level_at(ev->xbutton.x_root, ev->xbutton.y_root) < 0) sni_menu_close();
        break;

      case ButtonRelease: {
        int at = level_at(ev->xbutton.x_root, ev->xbutton.y_root);
        if(at < 0) break;
        struct mlevel *l = &menu.levels[at];
        int idx = child_at(l, ev->xbutton.y_root - l->y);
        if(idx < 0) break;
        struct mnode *n = l->node->children[idx];
        if(n->enabled && !n->submenu) activate(n, ev->xbutton.time);
        break;
      }

      case KeyPress: {
        KeySym k = XLookupKeysym(&ev->xkey, 0);
        int cur = menu.nlevels - 1;
        // The deepest level with a highlight is the one being navigated.
        if(cur > 0 && menu.levels[cur].hl < 0 && k != XK_Right && k != XK_Down && k != XK_Up) cur--;
        struct mlevel *l = &menu.levels[cur];
        if(k == XK_Escape) sni_menu_close();
        else if(k == XK_Down) move_highlight(cur, 1);
        else if(k == XK_Up) move_highlight(cur, -1);
        else if(k == XK_Left && cur > 0){
            close_levels_from(cur);
        } else if((k == XK_Right || k == XK_Return || k == XK_KP_Enter) && l->hl >= 0){
            struct mnode *n = l->node->children[l->hl];
            if(n->submenu){
                set_highlight(cur, l->hl);
                if(menu.nlevels > cur + 1) move_highlight(cur + 1, 1);
            } else if(k != XK_Right && n->enabled){
                activate(n, ev->xkey.time);
            }
        }
        break;
      }
    }
    return True;
}
