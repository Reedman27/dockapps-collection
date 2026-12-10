# wmbat

A battery monitor dockapp for [Window Maker](https://www.windowmaker.org/), in the same LCD style as [wmvol](../wmvol/README.md) and [wmmedia](../wmmedia/README.md). Plain C99, libX11 and libXext only, no daemon, no subprocesses.

<p align="center"><img src="docs/states.png" alt="wmbat in all its states" width="560"></p>

> [!IMPORTANT]
> **AI-written software.** wmbat was written by Claude (Anthropic) from human requirements and feedback, like the rest of this collection. It has automated tests with simulated batteries, was run in a real Window Maker, and has been tested by the maintainer on real laptop hardware in all its states (see [Testing](#testing)). It has had no independent human code review.

## What it shows

| Battery | Colour | Meaning |
|---|---|---|
| 40-100 % | teal | normal |
| 20-39 % | amber | low |
| 0-19 % | red | critical |

The boundaries are exact: 100 and 40 are teal, 39 and 20 are amber, 19 and 0 are red. All three are wmvol's colours (teal `#20b2aa`, amber `#ffb52e`, red `#ff4a3a`), so the three dockapps look alike in the dock.

The tile has three LCD boxes:

- **Left box:** a battery icon filled in proportion to the charge, and a mark for what it is doing: ↑ charging, ↓ discharging, `=` full or not charging, `?` unknown.
- **Right box:** the state in words: `CHARGE`, `DISCHG`, `FULL`, `NOT CHG`, `UNKNOWN`, or `NO BAT` / `NO DATA` (see below).
- **Big box:** the percentage, a ten-segment bar, and a small line: `AC` if a mains or USB supply is online (otherwise `BATT`), and `2 BAT` etc. when there is more than one battery.

When there is **no battery** (a desktop, a VM) or the data **cannot be read or is inconsistent**, the number is replaced by an amber `--`. This is the same convention wmvol (`NO PW`) and wmmedia use for "unavailable". wmbat does not guess.

There is no mouse interaction. The tile is purely informational.

## Build and install

Needs a C compiler, `make`, and the X11 and Xext development headers.

| Distro | Packages |
|---|---|
| Debian / Ubuntu | `build-essential libx11-dev libxext-dev` |
| Fedora | `gcc make libX11-devel libXext-devel` |
| Void | `base-devel libX11-devel libXext-devel` |
| Arch | `base-devel libx11 libxext` |
| Gentoo | `x11-libs/libX11 x11-libs/libXext` (no ebuild exists for wmbat yet) |

The Debian/Ubuntu and Fedora names have been used to build it; the others follow each distro's usual naming and have not been tried.

```sh
cd dockapps-collection/wmbat
make
./wmbat -w            # preview in a normal window
sudo make install     # /usr/local; supports PREFIX and DESTDIR
```

Use `doas` instead of `sudo` if that is what you have. `make uninstall` removes it again.

## Use

Run `wmbat` without `-w` under Window Maker, then Alt-drag its icon into the dock, then open the tile's menu and enable *Start when Window Maker is started*. Don't also start it from `autostart`, or it runs twice.

| Option | Meaning |
|---|---|
| `-display DPY` | X display |
| `-w` | normal window instead of docking |
| `-i SECONDS` | seconds between reads, 1-300 (default 5) |
| `-p DIR` | power-supply directory (default `/sys/class/power_supply`); for tests |
| `-D PREFIX` | debug: write `PREFIX-tile.ppm` after the first read and exit |
| `-h`, `-v` | help, version |

There is no configuration file. The colours are fixed because they carry the meaning; unlike wmmedia, wmbat does not take its colours from the Window Maker theme.

## How it works

```mermaid
flowchart LR
    S["/sys/class/power_supply/*"] -->|every 5 s, plain read()| SC["scan()"]
    SC --> B["read_battery() per battery"]
    B --> C["combine(): one percentage + one state"]
    C --> R{"changed since last read?"}
    R -- yes --> T["tile_render() into a pixmap"]
    T --> X["XCopyArea to the icon window"]
    R -- no --> W["sleep in poll() on the X connection"]
    X --> W
    W -->|timeout or X event| SC
```

**Finding batteries.** wmbat reads every entry of the power-supply directory on each read and keeps those whose `type` file says `Battery`. It never assumes `BAT0`: machines have `BAT1`, `CMB0`, two batteries, or a battery plus a wireless mouse. Entries with `scope` = `Device` are peripherals and are skipped, and `present` = `0` (an empty bay) is skipped. Rescanning is cheap (a few tiny files) and means hot-plugged batteries just appear.

**Percentage.** For one battery it is `energy_now / energy_full`, or the same with `charge_*`, or the kernel's own `capacity`, whichever exists first. For several batteries it is `sum(now) / sum(full)`, so a small battery at 90 % and a big one at 10 % give the right overall figure. Energy and charge are never mixed. Only if the batteries do not all offer comparable numbers does it fall back to the average of their `capacity` values, which **ignores battery size**; this is the main limitation. The result is rounded to the nearest integer and clamped to 0-100, and the colour is chosen from that same integer, so number and colour can never disagree.

**If anything is wrong, show nothing.** If a battery can't be read (permissions, garbage, vanished mid-read), the whole reading becomes `NO DATA`. A total computed from the remaining batteries would be wrong, and a wrong number is worse than none.

**State.** Across batteries: any `Charging` → charging; else any `Discharging` → discharging; else all `Full` → full; else any `Not charging` → not charging; else unknown.

**Resource use.** No threads, no child processes, no heap allocation while running. Between reads the process sleeps in `poll()` on the X connection with a timeout equal to the time left, so it uses no CPU, and window exposure is handled instantly. The tile is only redrawn when the reading changed. Errors go to the tile; stderr gets one line when the situation *changes*, never one per read. Why not inotify? sysfs does not signal value changes. Why 5 s? Battery levels move slowly, and 5 s keeps plugging in or out responsive; `-i` changes it.

**Window Maker.** The same dockapp protocol as wmvol and wmmedia: a 64x64 main window in withdrawn state with a 64x64 icon window, `WM_CLASS` `wmbat`/`WMBat`, and an XShape mask cutting the tile down to the three LCD boxes so your dock texture frames them. `-w` skips the withdrawn state.

**Source layout** (one file, like the other dockapps): `wmbat.c` holds the battery model (`scan`, `combine`, `level_for`), the 3x5 pixel font, tile drawing and the Window Maker/Xlib plumbing, in that order. The logic is deliberately plain C that does not touch X, so `tests/parse_test.c` can `#include` the file and test it directly. [docs/WALKTHROUGH.md](docs/WALKTHROUGH.md) reads the source in the order it runs and explains the C along the way.

## Testing

```sh
make test     # unit tests + Xvfb integration test (needs xvfb-run, python3, ImageMagick)
make asan     # the same under AddressSanitizer and UBSan
```

What the tests cover, and what they are:

- **Unit tests** (`tests/parse_test.c`): the colour thresholds for every value 0-100, number and state parsing, multi-battery maths, and scans of fake `power_supply` trees: differently named batteries, two batteries, peripherals, empty bays, no battery, invalid and unreadable data, and random-content fuzzing.
- **Integration test** (`tests/run.sh`): renders the real binary at 100, 40, 39, 20, 19 and 0 % and checks the pixel colours, the no-data states, command-line errors, then runs a live process and checks updates, battery removal and return, stderr quietness, descriptor count, idle CPU and clean shutdown.
- Also done by hand: docking next to wmvol and wmmedia in a real Window Maker 0.96.0 under Xvfb, valgrind (no leaks, no open descriptors at exit), and permission-denied reads as an unprivileged user.
- **Real hardware, all states (2026-12):** the maintainer has tested wmbat on real laptop hardware: full, charging, discharging, and the amber and red levels.
- **Real hardware, first check (2026-12-04):** a Lenovo IdeaPad Slim 3 15AMN8 on Fedora 45 (GCC 16.2.1). Its real `/sys/class/power_supply` has `BAT0` (Li-poly), a `Mains` adapter and a `USB` (UCSI USB-C) supply. With the battery full and the adapter plugged in, `wmbat -w -D PREFIX` showed 100 %, `FULL`, `=`, `AC`, all in the normal-level colour (blue in that version, 1.0.0; teal since 1.1.0), with nothing on stderr: the battery was found by `type`, the USB-C entry was not counted as a battery, and the AC flag was set.

**The batteries in the automated tests are simulated**: fake directory trees that follow the kernel's documented file layout. They prove the logic and the rendering. On their own they don't prove that every laptop's driver reports what the tree assumes. When the tests were written, the only real `/sys/class/power_supply` available was an empty one (a battery-less container); the maintainer has since tested wmbat on real laptop hardware. Please report anything odd on real hardware, ideally with the output of `grep -r . /sys/class/power_supply/BAT*/` (any battery name).

## Known limitations

- Other laptops' drivers may report battery data differently from the ones tested; please report anything odd.
- With batteries that don't all report energy or charge, the percentage is a plain average that ignores their sizes.
- If one of several batteries is unreadable, no total is shown.
- Plug/unplug changes appear within one read interval (5 s by default), not instantly. A netlink uevent listener could fix that.
- Time remaining and wattage are not shown; they are noisy and easy to get wrong.
- Peripheral batteries (`scope` = `Device`) are deliberately ignored.
- A supply whose `type` file cannot be read makes the tile show `NO DATA`, because wmbat cannot tell whether it was a battery.
- Linux only (sysfs). The timer uses `CLOCK_MONOTONIC`, which does not count suspended time; after resume the next read comes within one interval.

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| `NO BAT` | No `type` = `Battery` entry. Check `ls /sys/class/power_supply` and `cat /sys/class/power_supply/*/type`. Desktops and most VMs have none. |
| `NO DATA` | A battery is there but unreadable or inconsistent. Run `wmbat -w` from a terminal: the message names the directory. Check `grep -r . /sys/class/power_supply/BAT*/`. |
| Percentage differs from another tool | Rounding, or `energy_full` vs design capacity: wmbat uses the current full capacity. |
| Wrong with two batteries | See the limitations above; report the `grep` output. |
| `Window Maker not detected` | Started outside Window Maker. Use `-w` to preview. |
| Build fails with `X11/Xlib.h` | Install the X11/Xext development packages. |

## Possible future work

Not implemented, so not promised: a netlink uevent listener for instant plug events; a low-battery command hook; time remaining; weighting the `capacity` fallback.

## Licence

GNU GPL version 2 (GPL-2.0-only), see [LICENSE](LICENSE). The Window Maker plumbing and the visual design follow wmvol and wmmedia.
