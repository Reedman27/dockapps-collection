# dockapps-collection

Small, themeable dockapps for [Window Maker](https://www.windowmaker.org/), written in plain C with Xlib. No toolkit, no background daemon.

| | |
|---|---|
| <img src="wmvol/docs/screenshot.png" alt="wmvol" width="200"> | <img src="wmmedia/docs/screenshot.png" alt="wmmedia" width="200"> | <img src="wmbat/docs/tile-8x.png" alt="wmbat" width="200"> |
|---|---|---|
| **wmvol**: PipeWire volume and device mixer | **wmmedia**: media player controls | **wmbat**: battery level |

All three use the same 64×64 LCD-style tile. The window is shaped, so your dock texture shows through around the panels.

> [!IMPORTANT]
> **AI-written software.** All the apps were written by Claude (Anthropic) from human requirements and feedback, including the C source, tests, docs and man pages. They have automated tests and some real-world testing, but no complete independent human code review. Each app's README lists what has and hasn't been tested. Reviews and bug reports are welcome.

## The apps

| App | What it does | Needs at runtime | Platform |
|---|---|---|---|
| [**wmvol**](wmvol/README.md) | Output and input volume, mute, default-device selection, popup mixer | PipeWire, WirePlumber (`wpctl`) | Linux |
| [**wmmedia**](wmmedia/README.md) | Previous, play/pause, next, track info, time, seeking, volume | `playerctl` (MPRIS) or `mpc` (MPD) | POSIX; tested on Linux |
| [**wmbat**](wmbat/README.md) | Battery percentage, charging state, colour by level | the kernel's `/sys/class/power_supply` (no extra programs) | Linux |

**wmvol controls:** scroll for volume, middle-click to mute, right-click to cycle output devices, Ctrl + right-click for the full mixer.

**wmmedia controls:** click the keys for previous, play/pause and next, click or drag the bar to seek, scroll for volume, middle-click to stop. It works with Spotify, mpv, VLC and browsers through `playerctl`, or with MPD through `mpc`.

**wmbat:** purely informational, no mouse controls. Teal at 40-100 %, amber at 20-39 %, red at 0-19 %; an amber `--` means there is no battery or it cannot be read. It needs only libX11 and libXext, and it has been tested with simulated batteries only, not real laptop hardware (see its README).

## Build and install

Each app builds on its own. Install its dependencies first (the per-app README has the package names for each distro), then:

```sh
git clone https://github.com/Reedman27/dockapps-collection.git
cd dockapps-collection/wmvol      # or wmmedia, wmbat
make
./wmvol -w                        # -w opens a normal preview window instead of docking
sudo make install                 # installs to /usr/local; supports PREFIX and DESTDIR
```

Use `doas` instead of `sudo` if that's what you have.

## Gentoo

The ebuilds are in a separate overlay, [reedman-overlay](https://serverhat.tail973a97.ts.net:8443/Reedman27/reedman-overlay). They are live (`-9999`) ebuilds that build from this repository.

```sh
sudo emerge --ask --noreplace app-eselect/eselect-repository dev-vcs/git
sudo eselect repository add reedman git https://serverhat.tail973a97.ts.net:8443/Reedman27/reedman-overlay.git
sudo emaint sync -r reedman

echo "x11-plugins/wmvol **"   | sudo tee -a /etc/portage/package.accept_keywords/dockapps
echo "x11-plugins/wmmedia **" | sudo tee -a /etc/portage/package.accept_keywords/dockapps
sudo emerge --ask x11-plugins/wmvol x11-plugins/wmmedia
```

For MPD support in wmmedia: `echo "x11-plugins/wmmedia mpd" | sudo tee -a /etc/portage/package.use/dockapps`

To pick up new commits: `sudo emaint sync -r reedman && sudo emerge --ask @live-rebuild`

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
```

The suites include unit tests and Xvfb-based integration tests, and the dependencies differ per app (see each README). Passing them doesn't guarantee that every audio setup, player, theme, display layout or OS works.

## Layout

```
dockapps-collection/
├── readme.md
├── LICENSE
├── wmvol/        README, Makefile, wmvol.c, man page, docs/, tests/
├── wmmedia/      README, Makefile, wmmedia.c, man page, docs/, tests/, objc/ (original Objective-C version)
└── wmbat/        README, Makefile, wmbat.c, man page, docs/, tests/
```

Each app is self-contained, so you can copy, build and package it separately.

## Reporting issues

Bug reports, compatibility reports, reviews and pull requests are welcome. Please include:

- Distro and version, and your Window Maker version
- The app and its version
- Versions of the runtime pieces involved (`wpctl`, PipeWire, WirePlumber, `playerctl`, or MPD and `mpc`)
- Steps to reproduce and any terminal output

Reports from real desktops, other themes, multi-monitor setups and non-Linux systems are especially useful. Packages for other distros (XBPS, AUR, Nix, Debian, RPM) are welcome too.

## License

MIT. Each app also carries its own license file so it can be distributed alone.
