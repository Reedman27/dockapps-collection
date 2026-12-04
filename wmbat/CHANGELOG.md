# Changelog

## 1.1.0

- The normal level (40-100 %) is drawn in wmvol's teal (`#20b2aa`, dim `#105955`) instead of blue (`#3c9cff`), so
  wmvol, wmmedia and wmbat share one palette. Amber and red were already wmvol's. Thresholds and behaviour are
  unchanged.

## 1.0.0

First release.

- Battery percentage on the 64x64 LCD tile, blue 40-100 %, amber 20-39 %, red 0-19 %.
- Detects batteries by `type` in `/sys/class/power_supply` (no hard-coded `BAT0`); ignores peripheral (`scope` = `Device`) and absent batteries.
- Several batteries are combined by energy, then charge, then the average of `capacity`.
- Charging, discharging, full, not charging and unknown are shown with an arrow and a word.
- "No battery" and "no data" states; never shows a number it could not read.
- Reads every 5 s (`-i`), sleeps in `poll()` in between, redraws only on change.
- Unit tests (fake sysfs trees, boundaries, fuzzing) and an Xvfb integration test.
