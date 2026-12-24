# wmsystemtray

A system tray dockapp for [Window Maker](https://www.windowmaker.org/). This is a
maintained fork of Brad Jorsch's
[wmsystemtray](https://sourceforge.net/projects/wmsystemtray/) 1.4. It keeps the
original XEmbed tray and adds **StatusNotifierItem** (SNI) icons, the D-Bus tray
protocol that most current programs use (Qt and KDE apps, Electron apps such as
Discord, and libappindicator/Ayatana programs such as nm-applet with
`--indicator`).

> [!IMPORTANT]
> **Partly AI-written software.** The original XEmbed tray is Brad Jorsch's work.
> The SNI support, tests and the other fork changes were written by Claude
> (Anthropic) from human requirements. They pass automated tests under Xvfb but
> **have not yet been tested in a real Window Maker dock or with real tray
> programs**, and have had no independent human code review. See
> [Testing](#testing).

wmsystemtray keeps upstream's licence, **GPL-2.0-or-later** (see
[COPYING](COPYING)); the rest of the collection is GPL-2.0-only. It is built
with autotools, like upstream.

## What it does

- **XEmbed tray** (unchanged from upstream): owns `_NET_SYSTEM_TRAY_S0` and docks
  the icons of older programs, with several dock tiles (`-w`), paging arrows and
  SIGUSR1/SIGUSR2 paging.
- **StatusNotifierItem icons** in the same tiles:
  - If no desktop environment provides a StatusNotifierWatcher, wmsystemtray
    runs one itself. Otherwise it registers with the existing one as a host.
  - It shows the icon name (looked up in your icon theme) or the pixel data the
    program sends. Passive items are hidden; NeedsAttention shows the attention
    icon, or a frame when there is none.
  - **Left click** calls Activate, or shows the menu for programs that have no
    Activate or are menu-only. **Middle click** calls SecondaryActivate.
    **Right click** opens the program's menu (DBusMenu), or calls ContextMenu
    when there is no menu.
  - Menus support labels, separators, disabled entries, check and radio marks,
    submenus and the keyboard (arrows, Return, Escape). Icons and shortcuts in
    menus are not shown.
  - When a program exits, its icon goes. Without a session bus, or when the bus
    goes away, wmsystemtray carries on as an XEmbed-only tray.

There is no Wayland support, no configuration GUI, no notification centre and no
separate daemon.

## Build and install

Dependencies:

| | Fedora | Debian/Ubuntu | Gentoo |
|---|---|---|---|
| build tools | `autoconf automake pkgconf-pkg-config gcc make` | `autoconf automake pkg-config gcc make` | `autoconf automake` |
| X11 | `libX11-devel libXext-devel libXfixes-devel libXmu-devel libXpm-devel` | `libx11-dev libxext-dev libxfixes-dev libxmu-dev libxpm-dev` | `x11-libs/libX11 libXext libXfixes libXmu libXpm` |
| SNI | `dbus-devel libXrender-devel libXft-devel WindowMaker-devel` | `libdbus-1-dev libxrender-dev libxft-dev libwraster-dev` | `sys-apps/dbus x11-libs/libXrender x11-libs/libXft x11-wm/windowmaker` |

libwraster is Window Maker's own image library, so a Window Maker system has it
already. Package names were not checked on every distro; corrections welcome.

```sh
cd dockapps-collection/wmsystemtray
./bootstrap                 # generates ./configure
./configure                 # --disable-sni builds the XEmbed-only version
make
sudo make install           # installs to /usr/local
```

Run `wmsystemtray` and drag the tile into the dock, as with the other apps in
the collection. See `man wmsystemtray` for all options. The new ones are:

- `--no-sni`: don't show SNI icons and don't touch the session bus.
- `--icon-theme <name>`: icon theme for SNI icon names. By default it uses the
  theme in `~/.config/gtk-3.0/settings.ini` (or gtk-4.0), else Adwaita, with
  hicolor as the fallback.

## Testing

```sh
tests/run-tests.sh
```

This runs 58 checks against a private Xvfb display and a private D-Bus session
bus. It never starts a window manager. It needs Xvfb, dbus-daemon, gdbus,
python3 with dbus-python and PyGObject, and GTK 3 and Ayatana AppIndicator
typelibs for two of the test clients.

**Tested:**

- **Test suite:** 58/58, stable over repeated runs.
- **Memory checks:** AddressSanitizer/UBSan and valgrind runs were clean (no
  errors, no leaks), and GCC `-fanalyzer` reported nothing.
- **Areas covered:** XEmbed docking, SNI registration by bus name and by object
  path, icon names and pixmaps, status changes, all three clicks, DBusMenu menus,
  owner disappearance, invalid registrations, losing the bus, a foreign watcher,
  and `--no-sni`.

**Not tested yet:**

- In a real Window Maker dock.
- With real tray programs (nm-applet, Qt apps, Electron apps).
- On other distributions and in multi-monitor setups.

## Acknowledgements and Upstream Heritage

wmsystemtray was created by **Brad Jorsch** (<anomie@users.sourceforge.net>),
who wrote and maintained it from 2009 to 2015. Every commit in the upstream
repository, `https://git.code.sf.net/p/wmsystemtray/git` (15 commits, versions
1.0 to 1.4), is his. The XEmbed tray, the dock layout, paging and the whole
program structure this fork builds on are his work, and his copyright notices
are kept unchanged in the source files, the man page and the ChangeLog.

Upstream is released under the GNU General Public License, version 2 or (at
your option) any later version. This fork keeps that licence; the new files
carry the same notice.

The fork also builds on:

- **Window Maker** and **libwraster** (the Window Maker developers), used for
  image loading and scaling.
- **The freedesktop.org specifications:** the System Tray, XEmbed and Icon Theme
  specifications, and the StatusNotifierItem specification that grew out of
  KDE's work.
- **The DBusMenu protocol** (`com.canonical.dbusmenu`) from Canonical's
  libdbusmenu.

None of these projects or people are affiliated with, or endorse, this fork.

## Development & AI Assistance

The fork changes were developed with substantial assistance from Anthropic's
Claude AI models, Claude Opus. Claude wrote the SNI code, the tests and the
documentation changes from human requirements and feedback. The project is
maintained by Reedman27, who directs development, makes project decisions,
reviews changes and tests the results.

*This fork is an independent project. It is not affiliated with, sponsored by,
or endorsed by Anthropic or by the original author.*

## License and credits

GPL-2.0-or-later, see [COPYING](COPYING).

- © 2009-2010 Brad Jorsch: the original wmsystemtray.
- © 2026 Reedman27: the fork changes.
