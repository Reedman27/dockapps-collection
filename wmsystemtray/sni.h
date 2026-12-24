/* wmsystemtray - StatusNotifierItem support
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

/* Internal interface shared by sni.c (D-Bus host and items), sniwatcher.c
 * (the StatusNotifierWatcher service), sniicon.c (icon loading and drawing)
 * and snimenu.c (DBusMenu popup menus).
 *
 * Ownership rules, in one place:
 *  - sni.c owns every struct sni_item. An item is created when a service
 *    registers and freed only by sni_item_free() (owner left the bus, the
 *    item became invalid, or shutdown).
 *  - An item's X window is created by sni.c and handed to the generic tray
 *    code with icon_add(). The generic code never frees our data; it only
 *    calls our remove_icon callback, which clears item->icon.
 *  - Strings returned by these functions are malloc()ed and belong to the
 *    caller unless the comment says otherwise.
 */

#ifndef WMSYSTEMTRAY_SNI_H
#define WMSYSTEMTRAY_SNI_H

#include <dbus/dbus.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xrender.h>

#include "wmsystemtray.h"

/* The names every real implementation uses (libappindicator, Qt, KDE,
 * Chromium). The freedesktop.org draft spells them org.freedesktop.*, but
 * nothing ships that, so we speak org.kde.* like everybody else. */
#define SNI_WATCHER_NAME  "org.kde.StatusNotifierWatcher"
#define SNI_WATCHER_PATH  "/StatusNotifierWatcher"
#define SNI_WATCHER_IFACE "org.kde.StatusNotifierWatcher"
#define SNI_ITEM_IFACE    "org.kde.StatusNotifierItem"
#define SNI_ITEM_PATH     "/StatusNotifierItem"
#define SNI_HOST_PREFIX   "org.kde.StatusNotifierHost-"
#define DBUSMENU_IFACE    "com.canonical.dbusmenu"

/* Timeout for every D-Bus method call we make, in milliseconds. */
#define SNI_CALL_TIMEOUT 5000

/* An IconPixmap entry, converted to host byte order. */
struct sni_pixmap {
    int width, height;
    unsigned char *argb;    /* width*height*4 bytes: A,R,G,B per pixel */
};

struct sni_item {
    char *service;          /* bus name the item registered with */
    char *path;             /* object path of the item */
    char *owner;            /* unique bus name (":1.42") once known, or NULL */

    /* Properties we use (all may be NULL / empty). */
    char *id;
    char *status;           /* "Passive", "Active", "NeedsAttention" */
    char *icon_name;
    char *attention_icon_name;
    char *icon_theme_path;  /* KDE/Ayatana extension */
    char *menu_path;        /* com.canonical.dbusmenu object, or NULL */
    Bool item_is_menu;
    struct sni_pixmap icon_pixmap;
    struct sni_pixmap attention_pixmap;

    /* Display state. */
    Window win;             /* our icon window, None until first shown */
    Picture win_pict;       /* XRender picture for win */
    Picture icon_pict;      /* rendered icon at iconsize, or None */
    struct trayicon *icon;  /* generic tray entry, NULL if not added */

    /* Asynchronous calls in flight; cancelled when the item is freed so
     * their callbacks never see a freed item. */
    DBusPendingCall *props_call;
    Bool props_dirty;       /* properties changed while props_call ran */
    DBusPendingCall *action_call;
    int click_x, click_y;   /* root coordinates of the last click */
    Time click_time;

    struct sni_item *next;
};

/* sni.c */
struct trayfuncs *sni_init(int id, const char *icon_theme);
extern DBusConnection *sni_bus;
void sni_host_add_item(const char *service_and_path, const char *sender);
void sni_host_remove_service(const char *name);
/* Split an item registration string into bus name and object path; see
 * sni.c. On success both are malloc()ed and owned by the caller. */
Bool sni_split_service(const char *str, const char *sender, char **service, char **path);
/* Send a method call asynchronously; reply_cb may be NULL (reply ignored).
 * Takes ownership of msg. Returns the pending call (owned by the caller,
 * release with dbus_pending_call_unref) or NULL. */
DBusPendingCall *sni_call(DBusMessage *msg, DBusPendingCallNotifyFunction reply_cb, void *data);

/* sniwatcher.c */
Bool sni_watcher_start(void);           /* try to own the watcher name */
Bool sni_watcher_is_ours(void);
DBusHandlerResult sni_watcher_filter(DBusMessage *msg);
void sni_watcher_name_lost(const char *name);
void sni_watcher_stop(void);

/* sniicon.c */
Bool sni_icon_init(const char *icon_theme);
void sni_icon_deinit(void);
/* Render the item's current icon (attention icon if it needs attention)
 * into item->icon_pict. */
void sni_icon_render(struct sni_item *item);
void sni_icon_draw(struct sni_item *item);
void sni_pixmap_clear(struct sni_pixmap *p);

/* snimenu.c */
void sni_menu_open(struct sni_item *item, int x, int y, Time t);
Bool sni_menu_handle_event(XEvent *ev);
void sni_menu_item_gone(struct sni_item *item);
void sni_menu_close(void);

#endif
