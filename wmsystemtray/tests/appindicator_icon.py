#!/usr/bin/python3
"""A real-world AppIndicator (libayatana-appindicator, GTK 3) with a GTK
menu exported through libdbusmenu. This is what many Linux tray programs
are built on. Prints "MENU <label>" when a menu entry is activated.
Exits on stdin EOF; "attention" on stdin sets the NeedsAttention status."""
import sys

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("AyatanaAppIndicator3", "0.1")
from gi.repository import AyatanaAppIndicator3 as AI, GLib, Gtk  # noqa: E402

ind = AI.Indicator.new("wmsystemtray-test", sys.argv[1] if len(sys.argv) > 1 else "dialog-information",
                       AI.IndicatorCategory.APPLICATION_STATUS)
ind.set_status(AI.IndicatorStatus.ACTIVE)
menu = Gtk.Menu()
for label in ("First entry", "Second entry"):
    mi = Gtk.MenuItem(label=label)
    mi.connect("activate", lambda w, l=label: print("MENU", l, flush=True))
    menu.append(mi)
menu.show_all()
ind.set_menu(menu)


def on_stdin(*a):
    line = sys.stdin.readline()
    if not line:
        Gtk.main_quit()
        return False
    if line.strip() == "attention":
        ind.set_status(AI.IndicatorStatus.ATTENTION)
        print("OK attention", flush=True)
    return True


GLib.io_add_watch(sys.stdin, GLib.IO_IN | GLib.IO_HUP, on_stdin)
print("READY", flush=True)
Gtk.main()
