#!/usr/bin/python3
"""A legacy XEmbed tray icon (GTK 3 Gtk.StatusIcon), the kind of client
upstream wmsystemtray was written for. Prints "EMBEDDED yes/no" whenever
GTK reports a change, and "CLICK" on activation. Exits on stdin EOF."""
import sys
import warnings

import gi
gi.require_version("Gtk", "3.0")
from gi.repository import GLib, Gtk  # noqa: E402

warnings.simplefilter("ignore", DeprecationWarning)   # StatusIcon is deprecated

icon = Gtk.StatusIcon.new_from_icon_name(sys.argv[1] if len(sys.argv) > 1 else "dialog-information")
icon.set_tooltip_text("XEmbed test icon")
icon.connect("notify::embedded", lambda i, p: print("EMBEDDED", "yes" if i.get_property("embedded") else "no", flush=True))
icon.connect("activate", lambda i: print("CLICK", flush=True))
GLib.io_add_watch(sys.stdin, GLib.IO_IN | GLib.IO_HUP, lambda *a: Gtk.main_quit() if not sys.stdin.readline() else True)
print("READY", flush=True)
Gtk.main()
