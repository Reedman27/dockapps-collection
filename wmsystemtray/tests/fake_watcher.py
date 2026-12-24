#!/usr/bin/python3
"""A minimal StatusNotifierWatcher owned by somebody else (as a desktop
environment would provide). Used to check that wmsystemtray then acts only
as a host. Prints "HOST <name>" when a host registers and "ITEM <id>" when
an item does. Exits on stdin EOF."""
import sys

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib

W = "org.kde.StatusNotifierWatcher"


class Watcher(dbus.service.Object):
    def __init__(self, bus):
        super().__init__(bus, "/StatusNotifierWatcher")
        self.items = []

    @dbus.service.method(W, in_signature="s", sender_keyword="sender")
    def RegisterStatusNotifierItem(self, service, sender=None):
        ident = sender + service if service.startswith("/") else service + "/StatusNotifierItem"
        self.items.append(ident)
        print("ITEM", ident, flush=True)
        self.StatusNotifierItemRegistered(ident)

    @dbus.service.method(W, in_signature="s")
    def RegisterStatusNotifierHost(self, service):
        print("HOST", service, flush=True)

    @dbus.service.signal(W, signature="s")
    def StatusNotifierItemRegistered(self, ident):
        pass

    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
    def Get(self, iface, name):
        return {"RegisteredStatusNotifierItems": dbus.Array(self.items, signature="s"),
                "IsStatusNotifierHostRegistered": True, "ProtocolVersion": 0}[name]


DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
name = dbus.service.BusName(W, bus)
watcher = Watcher(bus)
loop = GLib.MainLoop()
GLib.io_add_watch(sys.stdin, GLib.IO_IN | GLib.IO_HUP, lambda *a: loop.quit() if not sys.stdin.readline() else True)
print("READY", flush=True)
loop.run()
