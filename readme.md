# dockapps-collection

> **If you are reading this on Forgejo, you cannot commit or do anything here, as these repositories are mirrors. Go to [https://github.com/Reedman27/dockapps-collection](https://github.com/Reedman27/dockapps-collection) instead.**

[![License: GPL v2](https://img.shields.io/badge/license-GPLv2-blue.svg)](LICENSE)
![Language: C](https://img.shields.io/badge/language-C%20%2F%20Xlib-555555)
![Window Maker](https://img.shields.io/badge/for-Window%20Maker-6E4A7E)

**dockapps-collection is a set of small, themeable dockapps for
[Window Maker](https://www.windowmaker.org/).** They're written in plain C with
Xlib: no toolkit, no background daemon. Drop them in your dock and they just sit
there looking retro and doing their job.

| | |
|---|---|
| **Use it** | [Build and install](#build-and-install), then [add it to the dock](#add-it-to-the-window-maker-dock) |
| **Install it** | Gentoo ebuilds in [reedman-overlay](https://github.com/Reedman27/reedman-overlay) · see [Gentoo](#gentoo) |
| **The apps** | [wmvol](wmvol/README.md) · [wmmedia](wmmedia/README.md) · [wmbat](wmbat/README.md) · [wmsystemtray](wmsystemtray/README.md) |

<table>
<tr>
<td align="center"><a href="wmvol/README.md"><img src="wmvol/docs/tile-8x.png" alt="wmvol tile: 35 % output volume, mic at 35" width="192"></a></td>
<td align="center"><a href="wmmedia/README.md"><img src="wmmedia/docs/tile-8x.png" alt="wmmedia tile: playing, 1:24, track and artist ticker, transport keys" width="192"></a></td>
<td align="center"><a href="wmbat/README.md"><img src="wmbat/docs/tile-8x.png" alt="wmbat tile: 55 %, charging, on AC" width="192"></a></td>
</tr>
<tr>
<td align="center"><b>wmvol</b> 1.0.1<br><sub>PipeWire volume and device mixer</sub></td>
<td align="center"><b>wmmedia</b> 2.1.0<br><sub>media player controls</sub></td>
<td align="center"><b>wmbat</b> 1.1.0<br><sub>battery level</sub></td>
</tr>
</table>

<sub>Pixel-exact tiles at 8×. All three use the same 64×64 LCD-style tile and one palette (teal `#20b2aa`, amber `#ffb52e`, red `#ff4a3a`). The window is shaped, so your dock texture shows through around the panels.</sub>

The collection also includes **wmsystemtray**, a fork of Brad Jorsch's system tray dockapp with StatusNotifierItem support added. It keeps upstream's look and licence (GPL-2.0-or-later); see [its README](wmsystemtray/README.md).

---

## The apps

| App | What it does | Needs at runtime | Platform |
|---|---|---|---|
| [**wmvol**](wmvol/README.md) | Output and input volume, mute, default-device selection, popup mixer | PipeWire, WirePlumber (`wpctl`) | Linux |
| [**wmmedia**](wmmedia/README.md) | Previous, play/pause, next, track info, time, seeking, volume | `playerctl` (MPRIS) or `mpc` (MPD) | POSIX; tested on Linux |
| [**wmbat**](wmbat/README.md) | Battery percentage, charging state, colour by level | the kernel's `/sys/class/power_supply` (no extra programs) | Linux |
| [**wmsystemtray**](wmsystemtray/README.md) | System tray: XEmbed icons and StatusNotifierItem (D-Bus) icons with their menus | a session D-Bus for SNI icons | X11; tested under Xvfb only |

### wmvol

<img src="wmvol/docs/screenshot.png" alt="wmvol docked in Window Maker with the popup mixer open" width="520">

Scroll for volume, middle-click to mute, right-click to cycle output devices, Ctrl + right-click for the popup mixer (output and input sliders, device picker, a shortcut to your full mixer).

### wmmedia

<img src="wmmedia/docs/states.png" alt="wmmedia states: playing, paused, stopped, no player" width="320">

Click the keys for previous, play/pause and next, click or drag the bar to seek, scroll for volume, middle-click to stop. It works with Spotify, mpv, VLC and browsers through `playerctl`, or with MPD through `mpc`. Teal while playing, an amber bar when paused, amber `NO PLR` when no player is running.

### wmbat

<img src="wmbat/docs/states.png" alt="wmbat states: full, charging, discharging, low, critical, two batteries, no battery, no data" width="560">

Purely informational, no mouse controls. Teal at 40-100 %, amber at 20-39 %, red at 0-19 %; an amber `--` means there is no battery or it cannot be read. It needs only libX11 and libXext, and it's been tested on real laptop hardware in every state: full, charging, discharging, low and critical (see [its README](wmbat/README.md#testing)).

## Build and install

Each app builds on its own. Install its dependencies first (the per-app README has the package names for each distro), then (wmsystemtray uses autotools instead: `./bootstrap && ./configure && make`, see its README):

```sh
git clone https://github.com/Reedman27/dockapps-collection.git
cd dockapps-collection/wmvol      # or wmmedia, wmbat
make
./wmvol -w                        # -w opens a normal preview window instead of docking
sudo make install                 # installs to /usr/local; supports PREFIX and DESTDIR
```

Use `doas` instead of `sudo` if that's what you have.

## Gentoo

The ebuilds are in a separate overlay, [reedman-overlay](https://github.com/Reedman27/reedman-overlay). It has pinned snapshot ebuilds (keyworded `~amd64`) and live `-9999` ebuilds that build from the latest commit of this repository.

```sh
sudo emerge --ask --noreplace app-eselect/eselect-repository dev-vcs/git
sudo eselect repository add reedman git https://github.com/Reedman27/reedman-overlay.git
sudo emaint sync -r reedman

echo "x11-plugins/wmvol ~amd64"   | sudo tee -a /etc/portage/package.accept_keywords/dockapps
echo "x11-plugins/wmmedia ~amd64" | sudo tee -a /etc/portage/package.accept_keywords/dockapps
sudo emerge --ask x11-plugins/wmvol x11-plugins/wmmedia
```

Want the live versions instead? Use `**` in place of `~amd64` in the keyword lines.

For MPD support in wmmedia: `echo "x11-plugins/wmmedia mpd" | sudo tee -a /etc/portage/package.use/dockapps`

wmbat isn't in the overlay yet; build it with `make` (see [Build and install](#build-and-install)).

Live versions only, to pick up new commits: `sudo emaint sync -r reedman && sudo emerge --ask @live-rebuild`

## Add it to the Window Maker dock

1. Start the app without `-w`.
2. Hold your Window Maker modifier (Alt by default) and drag the tile into the dock.
3. Open the tile's menu and enable **Start when Window Maker is started**.

Or add the command to `~/GNUstep/Library/WindowMaker/autostart` instead. Use one method per app, because enabling both starts it twice.

## Tests

```sh
cd wmvol && make test && make asan
cd ../wmmedia && make test && make asan
cd ../wmbat && make test && make asan
cd ../wmsystemtray && tests/run-tests.sh   # after building it
```

The suites include unit tests and Xvfb-based integration tests, and the dependencies differ per app (see each README). Passing them doesn't guarantee that every audio setup, player, theme, display layout or OS works.

## Layout

```
dockapps-collection/
├── readme.md
├── LICENSE
├── wmvol/        README, Makefile, wmvol.c, man page, docs/, tests/
├── wmmedia/      README, Makefile, wmmedia.c, man page, docs/, tests/, objc/ (original Objective-C version)
├── wmbat/        README, Makefile, wmbat.c, man page, docs/, tests/
└── wmsystemtray/ README, autotools build, C sources, man page, tests/ (fork of Brad Jorsch's wmsystemtray)
```

Each app is self-contained, so you can copy, build and package it separately.

---

## Development & AI Assistance

dockapps-collection was developed with substantial assistance from Anthropic's Claude AI
models, Claude Opus (including Opus 5.6) and Claude Sonnet 5.5. All the apps were written by Claude
from human requirements and feedback, including the C source, tests, docs and man pages, except
wmsystemtray, whose original code is Brad Jorsch's; Claude wrote its fork changes. They have automated
tests and some real-world testing, but no complete independent human code
review. Each app's README lists what has and hasn't been tested.

These models assisted with software architecture, implementation, debugging,
code reviews, testing, documentation, and ongoing development.

The project is maintained by Reedman27, who directs development, makes project
decisions, reviews changes, and tests the results.

AI-assisted development is an important part of the project's workflow, with
changes subject to testing and review.

*dockapps-collection is an independent project. It is not affiliated with, sponsored by,
or endorsed by Anthropic.*

---

## Contributing

Bug reports, compatibility reports, reviews and pull requests are welcome.
Please include:

- Distro and version, and your Window Maker version
- The app and its version
- Versions of the runtime pieces involved (`wpctl`, PipeWire, WirePlumber,
  `playerctl`, or MPD and `mpc`)
- Steps to reproduce and any terminal output

Reports from real desktops, other themes, multi-monitor setups and non-Linux
systems are especially useful. Packages for other distros (XBPS, AUR, Nix,
Debian, RPM) are welcome too.

## Bugs and support

- **Found a bug or have an idea?** [Open an issue](https://github.com/Reedman27/dockapps-collection/issues).
- dockapps-collection is a personal project maintained in spare time. Help is best-effort
  and there's no support SLA.

## Project status

The apps are actively maintained. Each one has unit and Xvfb integration
tests, but passing them doesn't guarantee that every audio setup, player, theme,
display layout or OS works. All three have been tested on real hardware by the
maintainer.

## License and credits

dockapps-collection is released under the [GNU General Public License,
version 2](LICENSE) (GPL-2.0-only). © 2026 Reedman27. You're free to use, change
and share it, but anything you distribute that's built from this code has to
stay open source under the same license. Each app also carries its own license
file so it can be distributed alone.

wmsystemtray is the exception: it is GPL-2.0-or-later, as upstream is
([wmsystemtray/COPYING](wmsystemtray/COPYING)), © 2009-2010 Brad Jorsch, fork
changes © 2026 Reedman27.
