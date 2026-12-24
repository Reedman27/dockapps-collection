/* wmsystemtray - StatusNotifierItem host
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

/* This file is the second "tray type" next to fdtray.c. It
 *  - connects to the session bus with libdbus and plugs that connection into
 *    wmsystemtray's select() loop (prepare_wait/after_wait below),
 *  - keeps the list of StatusNotifierItems, reads their properties with
 *    asynchronous org.freedesktop.DBus.Properties.GetAll calls and shows each
 *    item as a small X window that the generic code in wmsystemtray.c lays
 *    out exactly like an XEmbed icon,
 *  - turns mouse clicks into Activate / SecondaryActivate / ContextMenu calls
 *    or a DBusMenu popup (snimenu.c).
 * The watcher service lives in sniwatcher.c, icon drawing in sniicon.c.
 *
 * Everything runs in the one main thread. libdbus never calls us from
 * another thread: callbacks run from dbus_connection_dispatch(), which we
 * call from after_wait().
 */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sni.h"

DBusConnection *sni_bus = NULL;

static int my_id;
static struct sni_item *items = NULL;
static char host_name[64];
static Bool bus_lost = False;

static void item_free(struct sni_item *it);
static void item_fetch_props(struct sni_item *it);

/* ------------------------------------------------------------------------
 * Main loop glue
 *
 * libdbus does not run its own loop. It tells us which file descriptors it
 * wants watched ("watches") and which timers it needs ("timeouts", used for
 * method call timeouts), and we report back when they fire.
 */

struct sni_watch {
    DBusWatch *w;
    struct sni_watch *next;
};
struct sni_timeout {
    DBusTimeout *t;
    long long deadline;     /* CLOCK_MONOTONIC milliseconds */
    struct sni_timeout *next;
};
static struct sni_watch *watches = NULL;
static struct sni_timeout *timeouts = NULL;

static long long now_ms(void){
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static dbus_bool_t add_watch(DBusWatch *w, void *data){
    (void)data;
    struct sni_watch *s = malloc(sizeof(*s));
    if(!s) return FALSE;
    s->w = w;
    s->next = watches;
    watches = s;
    return TRUE;
}

static void remove_watch(DBusWatch *w, void *data){
    (void)data;
    for(struct sni_watch **p = &watches; *p; p = &(*p)->next){
        if((*p)->w == w){
            struct sni_watch *s = *p;
            *p = s->next;
            free(s);
            return;
        }
    }
}

static void toggle_watch(DBusWatch *w, void *data){
    // Nothing to do: we read dbus_watch_get_enabled() before every select().
    (void)w; (void)data;
}

static dbus_bool_t add_timeout(DBusTimeout *t, void *data){
    (void)data;
    struct sni_timeout *s = malloc(sizeof(*s));
    if(!s) return FALSE;
    s->t = t;
    s->deadline = now_ms() + dbus_timeout_get_interval(t);
    s->next = timeouts;
    timeouts = s;
    return TRUE;
}

static void remove_timeout(DBusTimeout *t, void *data){
    (void)data;
    for(struct sni_timeout **p = &timeouts; *p; p = &(*p)->next){
        if((*p)->t == t){
            struct sni_timeout *s = *p;
            *p = s->next;
            free(s);
            return;
        }
    }
}

static void toggle_timeout(DBusTimeout *t, void *data){
    (void)data;
    for(struct sni_timeout *s = timeouts; s; s = s->next){
        if(s->t == t) s->deadline = now_ms() + dbus_timeout_get_interval(t);
    }
}

static void prepare_wait(fd_set *rfds, fd_set *wfds, int *maxfd, int *timeout_ms){
    if(!sni_bus) return;

    for(struct sni_watch *s = watches; s; s = s->next){
        if(!dbus_watch_get_enabled(s->w)) continue;
        int fd = dbus_watch_get_unix_fd(s->w);
        if(fd < 0) continue;
        unsigned int flags = dbus_watch_get_flags(s->w);
        if(flags & DBUS_WATCH_READABLE) FD_SET(fd, rfds);
        if(flags & DBUS_WATCH_WRITABLE) FD_SET(fd, wfds);
        if(fd > *maxfd) *maxfd = fd;
    }

    long long now = now_ms();
    for(struct sni_timeout *s = timeouts; s; s = s->next){
        if(!dbus_timeout_get_enabled(s->t)) continue;
        long long left = s->deadline - now;
        if(left < 0) left = 0;
        if(*timeout_ms < 0 || left < *timeout_ms) *timeout_ms = (int)left;
    }

    // Messages may already be sitting in libdbus's queue (read while we
    // waited for some other reply). Don't sleep on them.
    if(dbus_connection_get_dispatch_status(sni_bus) == DBUS_DISPATCH_DATA_REMAINS)
        *timeout_ms = 0;
}

static void bus_teardown(void);

static void after_wait(fd_set *rfds, fd_set *wfds){
    if(!sni_bus) return;

    // dbus_watch_handle() may add or remove watches, so after handling one
    // we start the scan again. We clear the bits we used so every watch is
    // handled at most once per call.
restart_watches:
    for(struct sni_watch *s = watches; s; s = s->next){
        if(!dbus_watch_get_enabled(s->w)) continue;
        int fd = dbus_watch_get_unix_fd(s->w);
        if(fd < 0) continue;
        unsigned int want = dbus_watch_get_flags(s->w), got = 0;
        if((want & DBUS_WATCH_READABLE) && FD_ISSET(fd, rfds)){
            got |= DBUS_WATCH_READABLE;
            FD_CLR(fd, rfds);
        }
        if((want & DBUS_WATCH_WRITABLE) && FD_ISSET(fd, wfds)){
            got |= DBUS_WATCH_WRITABLE;
            FD_CLR(fd, wfds);
        }
        if(got){
            dbus_watch_handle(s->w, got);
            goto restart_watches;
        }
    }

    // Same idea for timeouts. The deadline is moved forward before calling
    // the handler, so a timeout cannot fire twice in one pass.
    long long now = now_ms();
restart_timeouts:
    for(struct sni_timeout *s = timeouts; s; s = s->next){
        if(!dbus_timeout_get_enabled(s->t) || s->deadline > now) continue;
        s->deadline = now + dbus_timeout_get_interval(s->t);
        dbus_timeout_handle(s->t);
        goto restart_timeouts;
    }

    while(sni_bus && !bus_lost &&
          dbus_connection_dispatch(sni_bus) == DBUS_DISPATCH_DATA_REMAINS);

    if(bus_lost) bus_teardown();
}

/* ------------------------------------------------------------------------
 * Small D-Bus helpers
 */

DBusPendingCall *sni_call(DBusMessage *msg, DBusPendingCallNotifyFunction reply_cb, void *data){
    DBusPendingCall *pc = NULL;
    if(!msg) return NULL;
    if(!sni_bus || !dbus_connection_send_with_reply(sni_bus, msg, &pc, SNI_CALL_TIMEOUT) || !pc){
        dbus_message_unref(msg);
        return NULL;
    }
    dbus_message_unref(msg);
    // Single-threaded: the reply cannot have been processed yet, because
    // only dbus_connection_dispatch() completes pending calls.
    if(reply_cb && !dbus_pending_call_set_notify(pc, reply_cb, data, NULL)){
        dbus_pending_call_cancel(pc);
        dbus_pending_call_unref(pc);
        return NULL;
    }
    return pc;
}

/* Fire-and-forget method call (we don't want the reply). */
static void call_noreply(struct sni_item *it, const char *method, int x, int y){
    DBusMessage *msg = dbus_message_new_method_call(it->service, it->path, SNI_ITEM_IFACE, method);
    if(!msg) return;
    dbus_int32_t dx = x, dy = y;
    dbus_message_append_args(msg, DBUS_TYPE_INT32, &dx, DBUS_TYPE_INT32, &dy, DBUS_TYPE_INVALID);
    dbus_message_set_no_reply(msg, TRUE);
    dbus_connection_send(sni_bus, msg, NULL);
    dbus_message_unref(msg);
}

static void cancel_call(DBusPendingCall **pc){
    if(*pc){
        dbus_pending_call_cancel(*pc);
        dbus_pending_call_unref(*pc);
        *pc = NULL;
    }
}

/* ------------------------------------------------------------------------
 * Items
 */

static struct sni_item *item_find_window(Window w){
    if(w == None) return NULL;
    for(struct sni_item *it = items; it; it = it->next)
        if(it->win == w) return it;
    return NULL;
}

/* Find the item a signal came from. Signals carry the sender's unique name;
 * an item is known by its unique owner once its properties were read, or by
 * its service name if it registered with a unique name. */
static struct sni_item *item_find_sender(const char *sender, const char *path){
    if(!sender || !path) return NULL;
    for(struct sni_item *it = items; it; it = it->next){
        if(strcmp(it->path, path)) continue;
        if((it->owner && !strcmp(it->owner, sender)) || !strcmp(it->service, sender))
            return it;
    }
    return NULL;
}

/* Split a registration string into a bus name and an object path.
 *   "/org/ayatana/NotificationItem/foo"  -> sender, that path (libappindicator)
 *   ":1.42" or "org.kde.StatusNotifierItem-12-1" -> that name, /StatusNotifierItem
 *   ":1.42/org/foo"                     -> ":1.42", "/org/foo" (watcher list form)
 * Returns False if the result is not a valid bus name and object path; on
 * success *service and *path are malloc()ed and owned by the caller. */
Bool sni_split_service(const char *str, const char *sender, char **service, char **path){
    const char *slash;
    *service = *path = NULL;
    if(!str || !*str) return False;
    if(str[0] == '/'){
        if(!sender) return False;
        *service = strdup(sender);
        *path = strdup(str);
    } else if((slash = strchr(str, '/'))){
        *service = strndup(str, slash - str);
        *path = strdup(slash);
    } else {
        *service = strdup(str);
        *path = strdup(SNI_ITEM_PATH);
    }
    if(!*service || !*path ||
       !dbus_validate_bus_name(*service, NULL) || !dbus_validate_path(*path, NULL)){
        free(*service); free(*path);
        *service = *path = NULL;
        return False;
    }
    return True;
}

void sni_host_add_item(const char *str, const char *sender){
    char *service, *path;
    if(!sni_bus) return;
    if(!sni_split_service(str, sender, &service, &path)){
        warn(DEBUG_WARN, "sni: ignoring invalid item registration '%s'", str ? str : "");
        return;
    }
    for(struct sni_item *it = items; it; it = it->next){
        if(!strcmp(it->path, path) &&
           (!strcmp(it->service, service) || (it->owner && !strcmp(it->owner, service)))){
            warn(DEBUG_DEBUG, "sni: item %s%s is already known", service, path);
            free(service); free(path);
            return;
        }
    }

    struct sni_item *it = calloc(1, sizeof(*it));
    if(!it){
        warn(DEBUG_ERROR, "Memory allocation failed");
        free(service); free(path);
        return;
    }
    warn(DEBUG_INFO, "sni: new item %s%s", service, path);
    it->service = service;
    it->path = path;
    if(service[0] == ':') it->owner = strdup(service);
    it->win = None;
    it->next = items;
    items = it;
    item_fetch_props(it);
}

/* A bus name went away: drop every item that lived there. */
void sni_host_remove_service(const char *name){
    struct sni_item *it = items, *next;
    for(; it; it = next){
        next = it->next;
        if(!strcmp(it->service, name) || (it->owner && !strcmp(it->owner, name))){
            warn(DEBUG_INFO, "sni: item %s%s left the bus", it->service, it->path);
            item_free(it);
        }
    }
}

/* Remove the item named by a watcher's StatusNotifierItemUnregistered. */
static void host_remove_item(const char *str){
    char *service, *path;
    if(!sni_split_service(str, NULL, &service, &path)) return;
    for(struct sni_item *it = items, *next; it; it = next){
        next = it->next;
        if(!strcmp(it->path, path) &&
           (!strcmp(it->service, service) || (it->owner && !strcmp(it->owner, service))))
            item_free(it);
    }
    free(service); free(path);
}

static void item_free(struct sni_item *it){
    for(struct sni_item **p = &items; *p; p = &(*p)->next){
        if(*p == it){
            *p = it->next;
            break;
        }
    }
    sni_menu_item_gone(it);
    cancel_call(&it->props_call);
    cancel_call(&it->action_call);
    // icon_remove() calls our remove_icon callback, which clears it->icon.
    if(it->icon) icon_remove(it->win);
    if(it->icon_pict) XRenderFreePicture(display, it->icon_pict);
    if(it->win_pict) XRenderFreePicture(display, it->win_pict);
    if(it->win != None) XDestroyWindow(display, it->win);
    free(it->service); free(it->path); free(it->owner);
    free(it->id); free(it->status);
    free(it->icon_name); free(it->attention_icon_name);
    free(it->icon_theme_path); free(it->menu_path);
    sni_pixmap_clear(&it->icon_pixmap);
    sni_pixmap_clear(&it->attention_pixmap);
    free(it);
}

/* Create the item's window (first time) and show its current state. */
static void item_update_display(struct sni_item *it){
    if(it->win == None){
        XSetWindowAttributes a;
        // ParentRelative: the dock tile shows through, exactly as with
        // XEmbed icons. The window is created on the root window but never
        // mapped there: update() in wmsystemtray.c reparents it into a dock
        // window before mapping it. override_redirect keeps the window
        // manager away from it in the meantime.
        a.background_pixmap = ParentRelative;
        a.override_redirect = True;
        a.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask;
        it->win = XCreateWindow(display, root, 0, 0, iconsize, iconsize, 0,
                                CopyFromParent, InputOutput, CopyFromParent,
                                CWBackPixmap | CWOverrideRedirect | CWEventMask, &a);
        XRenderPictFormat *fmt = XRenderFindVisualFormat(display, DefaultVisual(display, screen));
        it->win_pict = fmt ? XRenderCreatePicture(display, it->win, fmt, 0, NULL) : None;
    }

    sni_icon_render(it);

    if(!it->icon){
        it->icon = icon_add(my_id, it->win, it);
        if(!it->icon) return;
    }
    // "Passive" items are idle; the spec expects hosts to hide them. This is
    // the same switch XEmbed icons use through _XEMBED_INFO.
    icon_set_mapping(it->icon, !(it->status && !strcmp(it->status, "Passive")));
    XClearArea(display, it->win, 0, 0, 0, 0, True);
}

/* --- Reading properties --- */

static char *variant_string(DBusMessageIter *var){
    int t = dbus_message_iter_get_arg_type(var);
    if(t != DBUS_TYPE_STRING && t != DBUS_TYPE_OBJECT_PATH) return NULL;
    const char *s = NULL;
    dbus_message_iter_get_basic(var, &s);
    return (s && *s) ? strdup(s) : NULL;
}

/* Parse an a(iiay) IconPixmap and keep the single image that suits our icon
 * size best: the smallest one at least iconsize big, else the biggest. */
static void variant_pixmap(DBusMessageIter *var, struct sni_pixmap *out){
    DBusMessageIter arr, st;
    const unsigned char *best = NULL;
    int bw = 0, bh = 0;

    sni_pixmap_clear(out);
    if(dbus_message_iter_get_arg_type(var) != DBUS_TYPE_ARRAY ||
       dbus_message_iter_get_element_type(var) != DBUS_TYPE_STRUCT) return;
    dbus_message_iter_recurse(var, &arr);
    for(; dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT; dbus_message_iter_next(&arr)){
        dbus_int32_t w, h;
        DBusMessageIter bytes;
        const unsigned char *data;
        int n;
        dbus_message_iter_recurse(&arr, &st);
        if(dbus_message_iter_get_arg_type(&st) != DBUS_TYPE_INT32) continue;
        dbus_message_iter_get_basic(&st, &w);
        dbus_message_iter_next(&st);
        if(dbus_message_iter_get_arg_type(&st) != DBUS_TYPE_INT32) continue;
        dbus_message_iter_get_basic(&st, &h);
        dbus_message_iter_next(&st);
        if(dbus_message_iter_get_arg_type(&st) != DBUS_TYPE_ARRAY ||
           dbus_message_iter_get_element_type(&st) != DBUS_TYPE_BYTE) continue;
        // Bound the size before multiplying so w*h*4 cannot overflow, and
        // insist the data is exactly that long: this comes from another
        // process and must not be trusted.
        if(w <= 0 || h <= 0 || w > 1024 || h > 1024) continue;
        dbus_message_iter_recurse(&st, &bytes);
        dbus_message_iter_get_fixed_array(&bytes, &data, &n);
        if(n != w * h * 4) continue;

        Bool better;
        if(!best) better = True;
        else if(bw >= iconsize && bh >= iconsize) better = (w >= iconsize && h >= iconsize && w * h < bw * bh);
        else better = (w * h > bw * bh);
        if(better){ best = data; bw = w; bh = h; }
    }
    if(!best) return;
    out->argb = malloc((size_t)bw * bh * 4);
    if(!out->argb) return;
    memcpy(out->argb, best, (size_t)bw * bh * 4);
    out->width = bw;
    out->height = bh;
}

static void parse_props(struct sni_item *it, DBusMessage *reply){
    DBusMessageIter iter, arr, entry, var;

    if(!dbus_message_iter_init(reply, &iter) ||
       dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) return;

    free(it->id); free(it->status); free(it->icon_name);
    free(it->attention_icon_name); free(it->icon_theme_path); free(it->menu_path);
    it->id = it->status = it->icon_name = it->attention_icon_name = NULL;
    it->icon_theme_path = it->menu_path = NULL;
    it->item_is_menu = False;
    sni_pixmap_clear(&it->icon_pixmap);
    sni_pixmap_clear(&it->attention_pixmap);

    dbus_message_iter_recurse(&iter, &arr);
    for(; dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY; dbus_message_iter_next(&arr)){
        const char *key;
        dbus_message_iter_recurse(&arr, &entry);
        if(dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) continue;
        dbus_message_iter_get_basic(&entry, &key);
        dbus_message_iter_next(&entry);
        if(dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) continue;
        dbus_message_iter_recurse(&entry, &var);

        if(!strcmp(key, "Id")) it->id = variant_string(&var);
        else if(!strcmp(key, "Status")) it->status = variant_string(&var);
        else if(!strcmp(key, "IconName")) it->icon_name = variant_string(&var);
        else if(!strcmp(key, "AttentionIconName")) it->attention_icon_name = variant_string(&var);
        else if(!strcmp(key, "IconThemePath")) it->icon_theme_path = variant_string(&var);
        else if(!strcmp(key, "Menu")) it->menu_path = variant_string(&var);
        else if(!strcmp(key, "IconPixmap")) variant_pixmap(&var, &it->icon_pixmap);
        else if(!strcmp(key, "AttentionIconPixmap")) variant_pixmap(&var, &it->attention_pixmap);
        else if(!strcmp(key, "ItemIsMenu") && dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_BOOLEAN){
            dbus_bool_t b;
            dbus_message_iter_get_basic(&var, &b);
            it->item_is_menu = b ? True : False;
        }
    }
    // "/" or "/NO_DBUSMENU" (Qt's placeholder) mean "no menu".
    if(it->menu_path && (!strcmp(it->menu_path, "/") || !strcmp(it->menu_path, "/NO_DBUSMENU"))){
        free(it->menu_path);
        it->menu_path = NULL;
    }
}

static void props_reply(DBusPendingCall *pc, void *data){
    struct sni_item *it = data;
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    // We are the only holder of the pending call; release it now.
    dbus_pending_call_unref(it->props_call);
    it->props_call = NULL;
    if(!reply) return;

    if(dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR){
        warn(DEBUG_WARN, "sni: cannot read properties of %s%s: %s", it->service, it->path,
             dbus_message_get_error_name(reply));
        dbus_message_unref(reply);
        // An item we never managed to read is useless; one we already show
        // keeps its last known state (the app may just be busy).
        if(!it->icon) item_free(it);
        return;
    }

    const char *sender = dbus_message_get_sender(reply);
    if(sender && (!it->owner || strcmp(it->owner, sender))){
        free(it->owner);
        it->owner = strdup(sender);
    }
    parse_props(it, reply);
    dbus_message_unref(reply);
    warn(DEBUG_DEBUG, "sni: item %s status=%s icon=%s pixmap=%dx%d menu=%s",
         it->id ? it->id : "?", it->status ? it->status : "?",
         it->icon_name ? it->icon_name : "-", it->icon_pixmap.width, it->icon_pixmap.height,
         it->menu_path ? it->menu_path : "-");
    item_update_display(it);

    if(it->props_dirty){
        it->props_dirty = False;
        item_fetch_props(it);
    }
}

/* (Re)read all item properties. Apps often send several New* signals in a
 * row; while one GetAll is running we only note that another is needed. */
static void item_fetch_props(struct sni_item *it){
    if(it->props_call){
        it->props_dirty = True;
        return;
    }
    DBusMessage *msg = dbus_message_new_method_call(it->service, it->path,
                                                    DBUS_INTERFACE_PROPERTIES, "GetAll");
    if(!msg) return;
    const char *iface = SNI_ITEM_IFACE;
    dbus_message_append_args(msg, DBUS_TYPE_STRING, &iface, DBUS_TYPE_INVALID);
    it->props_call = sni_call(msg, props_reply, it);
}

/* --- Clicks --- */

static void activate_reply(DBusPendingCall *pc, void *data){
    struct sni_item *it = data;
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(it->action_call);
    it->action_call = NULL;
    if(!reply) return;
    // Many libappindicator programs have no Activate method and expect the
    // menu on a left click instead; fall back to that like other hosts do.
    // Only when the program answered: after a timeout or a vanished program
    // a menu (with a pointer grab) popping up seconds later would surprise.
    const char *ename = dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR ?
                        dbus_message_get_error_name(reply) : NULL;
    if(ename && strcmp(ename, DBUS_ERROR_NO_REPLY) && strcmp(ename, DBUS_ERROR_TIMEOUT) &&
       strcmp(ename, DBUS_ERROR_SERVICE_UNKNOWN) && strcmp(ename, DBUS_ERROR_NAME_HAS_NO_OWNER) &&
       strcmp(ename, DBUS_ERROR_DISCONNECTED)){
        warn(DEBUG_INFO, "sni: Activate failed (%s), showing the menu instead", ename);
        if(it->menu_path) sni_menu_open(it, it->click_x, it->click_y, CurrentTime);
        else call_noreply(it, "ContextMenu", it->click_x, it->click_y);
    }
    dbus_message_unref(reply);
}

static void item_click(struct sni_item *it, XButtonEvent *b){
    it->click_x = b->x_root;
    it->click_y = b->y_root;
    it->click_time = b->time;

    switch(b->button){
      case 1:
        if(it->item_is_menu){
            if(it->menu_path) sni_menu_open(it, b->x_root, b->y_root, b->time);
            else call_noreply(it, "ContextMenu", b->x_root, b->y_root);
        } else {
            DBusMessage *msg = dbus_message_new_method_call(it->service, it->path, SNI_ITEM_IFACE, "Activate");
            if(!msg) break;
            dbus_int32_t x = b->x_root, y = b->y_root;
            dbus_message_append_args(msg, DBUS_TYPE_INT32, &x, DBUS_TYPE_INT32, &y, DBUS_TYPE_INVALID);
            cancel_call(&it->action_call);
            it->action_call = sni_call(msg, activate_reply, it);
        }
        break;
      case 2:
        call_noreply(it, "SecondaryActivate", b->x_root, b->y_root);
        break;
      case 3:
        if(it->menu_path) sni_menu_open(it, b->x_root, b->y_root, b->time);
        else call_noreply(it, "ContextMenu", b->x_root, b->y_root);
        break;
    }
}

/* ------------------------------------------------------------------------
 * Messages from the bus
 */

static DBusHandlerResult filter(DBusConnection *c, DBusMessage *msg, void *data){
    (void)c; (void)data;
    int type = dbus_message_get_type(msg);

    if(dbus_message_is_signal(msg, DBUS_INTERFACE_LOCAL, "Disconnected")){
        warn(DEBUG_ERROR, "sni: lost the session bus, StatusNotifierItem icons are gone");
        bus_lost = True;
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if(dbus_message_is_signal(msg, DBUS_INTERFACE_DBUS, "NameOwnerChanged")){
        const char *name, *old_owner, *new_owner;
        if(!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &old_owner,
                                  DBUS_TYPE_STRING, &new_owner, DBUS_TYPE_INVALID))
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        if(!*new_owner){
            sni_host_remove_service(name);
            sni_watcher_name_lost(name);
        }
        if(!strcmp(name, SNI_WATCHER_NAME) && !sni_watcher_is_ours()){
            if(!*new_owner){
                // The other watcher left: take over, and apps re-register.
                sni_watcher_start();
            } else {
                // A new external watcher: introduce ourselves as a host.
                DBusMessage *m = dbus_message_new_method_call(SNI_WATCHER_NAME, SNI_WATCHER_PATH,
                                                              SNI_WATCHER_IFACE, "RegisterStatusNotifierHost");
                const char *h = host_name;
                if(m){
                    dbus_message_append_args(m, DBUS_TYPE_STRING, &h, DBUS_TYPE_INVALID);
                    dbus_message_set_no_reply(m, TRUE);
                    dbus_connection_send(sni_bus, m, NULL);
                    dbus_message_unref(m);
                }
            }
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if(type == DBUS_MESSAGE_TYPE_METHOD_CALL && dbus_message_has_path(msg, SNI_WATCHER_PATH))
        return sni_watcher_filter(msg);

    // Signals from an external watcher. Our own watcher calls
    // sni_host_add_item() directly, so ignore our own signals here.
    if(type == DBUS_MESSAGE_TYPE_SIGNAL && dbus_message_has_interface(msg, SNI_WATCHER_IFACE) &&
       !sni_watcher_is_ours()){
        const char *s;
        if(dbus_message_has_member(msg, "StatusNotifierItemRegistered") &&
           dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &s, DBUS_TYPE_INVALID))
            sni_host_add_item(s, NULL);
        else if(dbus_message_has_member(msg, "StatusNotifierItemUnregistered") &&
                dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &s, DBUS_TYPE_INVALID))
            host_remove_item(s);
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    // NewIcon, NewStatus, NewTitle, NewAttentionIcon, NewIconThemePath, ...:
    // whatever changed, read the properties again.
    if(type == DBUS_MESSAGE_TYPE_SIGNAL && dbus_message_has_interface(msg, SNI_ITEM_IFACE)){
        struct sni_item *it = item_find_sender(dbus_message_get_sender(msg), dbus_message_get_path(msg));
        if(it){
            warn(DEBUG_DEBUG, "sni: %s from %s", dbus_message_get_member(msg), it->service);
            item_fetch_props(it);
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static void registered_items_reply(DBusPendingCall *pc, void *data){
    (void)data;
    DBusMessage *reply = dbus_pending_call_steal_reply(pc);
    dbus_pending_call_unref(pc);
    if(!reply) return;
    DBusMessageIter iter, var, arr;
    if(dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
       dbus_message_iter_init(reply, &iter) &&
       dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_VARIANT){
        dbus_message_iter_recurse(&iter, &var);
        if(dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_ARRAY &&
           dbus_message_iter_get_element_type(&var) == DBUS_TYPE_STRING){
            dbus_message_iter_recurse(&var, &arr);
            for(; dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING; dbus_message_iter_next(&arr)){
                const char *s;
                dbus_message_iter_get_basic(&arr, &s);
                sni_host_add_item(s, NULL);
            }
        }
    }
    dbus_message_unref(reply);
}

/* Somebody else is the watcher: register as a host and read its item list. */
static void use_external_watcher(void){
    const char *h = host_name;
    DBusMessage *m = dbus_message_new_method_call(SNI_WATCHER_NAME, SNI_WATCHER_PATH,
                                                  SNI_WATCHER_IFACE, "RegisterStatusNotifierHost");
    if(m){
        dbus_message_append_args(m, DBUS_TYPE_STRING, &h, DBUS_TYPE_INVALID);
        dbus_message_set_no_reply(m, TRUE);
        dbus_connection_send(sni_bus, m, NULL);
        dbus_message_unref(m);
    }

    m = dbus_message_new_method_call(SNI_WATCHER_NAME, SNI_WATCHER_PATH, DBUS_INTERFACE_PROPERTIES, "Get");
    if(m){
        const char *iface = SNI_WATCHER_IFACE, *prop = "RegisteredStatusNotifierItems";
        dbus_message_append_args(m, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID);
        // The pending call is released by registered_items_reply().
        sni_call(m, registered_items_reply, NULL);
    }
}

/* ------------------------------------------------------------------------
 * The trayfuncs interface
 */

static void event(XEvent *ev){
    if(!sni_bus) return;
    if(sni_menu_handle_event(ev)) return;

    struct sni_item *it = item_find_window(ev->xany.window);
    if(!it) return;
    switch(ev->type){
      case Expose:
        if(ev->xexpose.count == 0) sni_icon_draw(it);
        break;
      case ButtonRelease:
        // Act on release, and only if the pointer is still over the icon.
        if(ev->xbutton.x >= 0 && ev->xbutton.y >= 0 &&
           ev->xbutton.x < iconsize && ev->xbutton.y < iconsize)
            item_click(it, &ev->xbutton);
        break;
    }
}

static void iremove(struct trayicon *icon){
    struct sni_item *it = icon->data;
    // Called by icon_remove(). The item itself stays ours (see sni.h).
    it->icon = NULL;
    XUnmapWindow(display, it->win);
}

static void closing(void){
    sni_menu_close();
    // Stop being the watcher, so programs fall back to XEmbed (or another
    // host) instead of talking to a tray that is going away.
    sni_watcher_stop();
    if(sni_bus) dbus_bus_release_name(sni_bus, host_name, NULL);
}

static void free_all_items(void){
    while(items) item_free(items);
}

static void deinit(void){
    free_all_items();
    sni_icon_deinit();
    if(sni_bus){
        dbus_connection_flush(sni_bus);
        dbus_connection_close(sni_bus);
        dbus_connection_unref(sni_bus);
        sni_bus = NULL;
    }
}

/* The bus died under us: forget everything D-Bus related, keep running as
 * an XEmbed tray. */
static void bus_teardown(void){
    sni_menu_close();
    free_all_items();
    sni_watcher_name_lost(NULL);
    dbus_connection_close(sni_bus);
    dbus_connection_unref(sni_bus);
    sni_bus = NULL;
    bus_lost = False;
    need_update = True;
}

static struct trayfuncs funcs = {
    .handle_event = event,
    .remove_icon = iremove,
    .closing = closing,
    .deinit = deinit,
    .prepare_wait = prepare_wait,
    .after_wait = after_wait,
};

struct trayfuncs *sni_init(int id, const char *icon_theme){
    DBusError err;

    my_id = id;
    dbus_error_init(&err);
    // A private connection is ours alone, so we may close it at exit.
    sni_bus = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if(!sni_bus){
        warn(DEBUG_WARN, "sni: cannot connect to the session bus: %s", err.message);
        dbus_error_free(&err);
        return NULL;
    }
    // The default would exit() the whole tray if the bus goes away.
    dbus_connection_set_exit_on_disconnect(sni_bus, FALSE);

    if(!sni_icon_init(icon_theme)){
        deinit();
        return NULL;
    }

    if(!dbus_connection_set_watch_functions(sni_bus, add_watch, remove_watch, toggle_watch, NULL, NULL) ||
       !dbus_connection_set_timeout_functions(sni_bus, add_timeout, remove_timeout, toggle_timeout, NULL, NULL) ||
       !dbus_connection_add_filter(sni_bus, filter, NULL, NULL)){
        warn(DEBUG_ERROR, "sni: out of memory setting up D-Bus");
        deinit();
        return NULL;
    }

    // Passing a NULL error makes these asynchronous (no round trip).
    dbus_bus_add_match(sni_bus, "type='signal',sender='" DBUS_SERVICE_DBUS "',interface='"
                       DBUS_INTERFACE_DBUS "',member='NameOwnerChanged'", NULL);
    dbus_bus_add_match(sni_bus, "type='signal',interface='" SNI_ITEM_IFACE "'", NULL);
    dbus_bus_add_match(sni_bus, "type='signal',interface='" SNI_WATCHER_IFACE "'", NULL);

    // The host name only has to exist; its presence on the bus is the point.
    snprintf(host_name, sizeof(host_name), SNI_HOST_PREFIX "%ld", (long)getpid());
    if(dbus_bus_request_name(sni_bus, host_name, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err) !=
       DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER){
        warn(DEBUG_WARN, "sni: cannot own %s: %s", host_name, dbus_error_is_set(&err) ? err.message : "already taken");
        dbus_error_free(&err);
        deinit();
        return NULL;
    }

    if(sni_watcher_start()){
        warn(DEBUG_INFO, "sni: acting as the StatusNotifierWatcher");
    } else {
        warn(DEBUG_INFO, "sni: another StatusNotifierWatcher is running, registering as a host");
        use_external_watcher();
    }
    return &funcs;
}
