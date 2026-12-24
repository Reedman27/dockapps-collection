#!/usr/bin/python3
"""A scripted StatusNotifierItem with a DBusMenu, for testing wmsystemtray.

It behaves like a real program: it waits for org.kde.StatusNotifierWatcher,
registers (again whenever the watcher comes back), exports the item
properties and a small menu, and prints one line to stdout for every call
it receives, e.g.  "CALL Activate 20 30"  or  "EVENT 1 clicked".

Commands are read from stdin, one per line:
  status Passive|Active|NeedsAttention
  color RRGGBB          change IconPixmap (emits NewIcon)
  name ICON-NAME        set IconName (emits NewIcon), "-" clears it
  quit
"""
import argparse
import os
import sys

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib

ITEM = "org.kde.StatusNotifierItem"
WATCHER = "org.kde.StatusNotifierWatcher"
MENU = "com.canonical.dbusmenu"
PROPS = "org.freedesktop.DBus.Properties"


def log(*a):
    print(*a, flush=True)


def pixmap(rgb, size=22):
    """One square ARGB32 image, network byte order, with a transparent
    one-pixel border so alpha handling is exercised."""
    r, g, b = int(rgb[0:2], 16), int(rgb[2:4], 16), int(rgb[4:6], 16)
    data = bytearray()
    for y in range(size):
        for x in range(size):
            edge = x in (0, size - 1) or y in (0, size - 1)
            data += bytes((0 if edge else 255, r, g, b))
    return dbus.Array([dbus.Struct((dbus.Int32(size), dbus.Int32(size), dbus.ByteArray(bytes(data))))],
                      signature="(iiay)")


class Item(dbus.service.Object):
    def __init__(self, bus, path, args):
        super().__init__(bus, path)
        self.args = args
        self.status = args.status
        self.color = args.color
        self.icon_name = args.icon_name or ""

    def props(self):
        return {
            "Category": dbus.String("ApplicationStatus"),
            "Id": dbus.String(self.args.id),
            "Title": dbus.String("Test item " + self.args.id),
            "Status": dbus.String(self.status),
            "WindowId": dbus.UInt32(0),
            "IconName": dbus.String(self.icon_name),
            "IconPixmap": self.icon_pixmap(),
            "AttentionIconName": dbus.String(""),
            "AttentionIconPixmap": dbus.Array([], signature="(iiay)"),
            "ItemIsMenu": dbus.Boolean(self.args.item_is_menu),
            "Menu": dbus.ObjectPath("/MenuBar" if self.args.menu else "/NO_DBUSMENU"),
        }

    def icon_pixmap(self):
        if self.args.bad_pixmap:
            # Claims to be huge but carries 16 bytes; then a zero-sized one.
            return dbus.Array([dbus.Struct((dbus.Int32(100000), dbus.Int32(100000), dbus.ByteArray(bytes(16)))),
                               dbus.Struct((dbus.Int32(0), dbus.Int32(-5), dbus.ByteArray(b"")))],
                              signature="(iiay)")
        if self.color:
            return pixmap(self.color)
        return dbus.Array([], signature="(iiay)")

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
    def Get(self, iface, name):
        return self.props()[name]

    @dbus.service.method(PROPS, in_signature="s", out_signature="a{sv}")
    def GetAll(self, iface):
        log("CALL GetAll")
        return self.props()

    @dbus.service.method(ITEM, in_signature="ii")
    def Activate(self, x, y):
        if self.args.no_activate:
            log("CALL Activate-refused", x, y)
            raise dbus.exceptions.DBusException("no Activate", name="org.freedesktop.DBus.Error.UnknownMethod")
        log("CALL Activate", x, y)

    @dbus.service.method(ITEM, in_signature="ii")
    def SecondaryActivate(self, x, y):
        log("CALL SecondaryActivate", x, y)

    @dbus.service.method(ITEM, in_signature="ii")
    def ContextMenu(self, x, y):
        log("CALL ContextMenu", x, y)

    @dbus.service.method(ITEM, in_signature="is")
    def Scroll(self, delta, orientation):
        log("CALL Scroll", delta, orientation)

    @dbus.service.signal(ITEM, signature="")
    def NewIcon(self):
        pass

    @dbus.service.signal(ITEM, signature="s")
    def NewStatus(self, status):
        pass


def node(id_, props, children=()):
    return dbus.Struct((dbus.Int32(id_), dbus.Dictionary(props, signature="sv"),
                        dbus.Array(list(children), signature="v")), signature="ia{sv}av")


class Menu(dbus.service.Object):
    LAYOUT = None

    @staticmethod
    def layout():
        return node(0, {"children-display": "submenu"}, [
            node(1, {"label": "_Open window"}),
            node(2, {"type": "separator"}),
            node(3, {"label": "Disabled entry", "enabled": False}),
            node(4, {"label": "Check me", "toggle-type": "checkmark", "toggle-state": dbus.Int32(1)}),
            node(5, {"label": "Sub_menu", "children-display": "submenu"}, [
                node(6, {"label": "Inner entry"}),
            ]),
            node(7, {"label": "Invisible", "visible": False}),
            node(8, {"label": "Quit"}),
        ])

    @dbus.service.method(MENU, in_signature="iias", out_signature="u(ia{sv}av)")
    def GetLayout(self, parent, depth, names):
        log("CALL GetLayout", parent, depth)
        return dbus.UInt32(1), self.layout()

    @dbus.service.method(MENU, in_signature="i", out_signature="b")
    def AboutToShow(self, id_):
        log("CALL AboutToShow", id_)
        return False

    @dbus.service.method(MENU, in_signature="isvu")
    def Event(self, id_, event_id, data, timestamp):
        log("EVENT", id_, event_id)

    @dbus.service.method(PROPS, in_signature="ss", out_signature="v")
    def Get(self, iface, name):
        return {"Version": dbus.UInt32(3), "Status": "normal"}.get(name, "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--id", default="test")
    ap.add_argument("--status", default="Active")
    ap.add_argument("--color", default="ff0000", help="IconPixmap colour, '' for none")
    ap.add_argument("--icon-name", default="")
    ap.add_argument("--menu", action="store_true")
    ap.add_argument("--item-is-menu", action="store_true")
    ap.add_argument("--bad-pixmap", action="store_true", help="send a malformed IconPixmap")
    ap.add_argument("--no-activate", action="store_true", help="answer Activate with an error")
    ap.add_argument("--register-path", action="store_true",
                    help="register with an object path (libappindicator style)")
    args = ap.parse_args()

    DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    if args.register_path:
        path = "/org/test/NotificationItem/" + args.id
        name = None
    else:
        path = "/StatusNotifierItem"
        name = dbus.service.BusName("org.kde.StatusNotifierItem-%d-1" % os.getpid(), bus)
    item = Item(bus, path, args)
    Menu(bus, "/MenuBar")
    loop = GLib.MainLoop()

    def register(owner):
        if not owner:
            return
        what = path if args.register_path else name.get_name()
        bus.call_async(WATCHER, "/StatusNotifierWatcher", WATCHER, "RegisterStatusNotifierItem",
                       "s", (what,), lambda *r: log("REGISTERED", what),
                       lambda e: log("REGISTER-ERROR", e))

    bus.watch_name_owner(WATCHER, register)

    def on_stdin(src, cond):
        line = sys.stdin.readline()
        if not line or line.strip() == "quit":
            loop.quit()
            return False
        cmd, _, arg = line.strip().partition(" ")
        if cmd == "status":
            item.status = arg
            item.NewStatus(arg)
        elif cmd == "color":
            item.color = arg
            item.NewIcon()
        elif cmd == "name":
            item.icon_name = "" if arg == "-" else arg
            item.NewIcon()
        log("OK", cmd, arg)
        return True

    GLib.io_add_watch(sys.stdin, GLib.IO_IN | GLib.IO_HUP, on_stdin)
    log("READY", path)
    loop.run()


if __name__ == "__main__":
    main()
