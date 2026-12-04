#!/bin/sh
# Integration test: runs the real wmbat binary against fake /sys/class/power_supply
# trees inside Xvfb. Checks the rendered colours at every threshold boundary,
# the "no data" states, live updates, quiet error handling, clean shutdown,
# file descriptors and CPU use. Needs: xvfb-run, python3, ImageMagick (import/convert).
# These are SIMULATED batteries: they prove the logic and the rendering, not that
# a particular laptop's kernel driver behaves.
set -u
cd "$(dirname "$0")/.."
if [ -z "${WMBAT_TEST_INNER:-}" ]; then
    WMBAT_TEST_INNER=1 exec xvfb-run -a -s "-screen 0 1280x800x24" sh "$0"
fi
T=$(mktemp -d); trap 'kill $PID 2>/dev/null; rm -rf "$T"' EXIT
PID=
fails=0
ok()   { echo "ok   $1"; }
bad()  { echo "FAIL $1"; fails=$((fails+1)); }

# mkbat DIR NAME CAPACITY STATUS
mkbat() { mkdir -p "$1/$2"; echo Battery > "$1/$2/type"; echo "$3" > "$1/$2/capacity"; echo "$4" > "$1/$2/status"; }

# colours present in the number row of a dump: prints e.g. "20b2aa"
# (rows 24-38 of the big box hold only the digits and the % sign)
colours() { python3 -I - "$1" <<'EOF'
import sys
d = open(sys.argv[1], 'rb').read()
# parse a binary PPM (P6), skipping comment lines such as ImageMagick's
toks, pos = [], 0
while len(toks) < 4:
    while d[pos:pos+1].isspace(): pos += 1
    if d[pos:pos+1] == b'#':
        pos = d.index(b'\n', pos)
        continue
    end = pos
    while not d[end:end+1].isspace(): end += 1
    toks.append(d[pos:end]); pos = end
pix = d[pos+1:]
assert toks[0] == b'P6' and toks[1] == b'64' and toks[2] == b'64', toks
seen = set()
for y in range(24, 39):
    for x in range(5, 59):
        o = (y * 64 + x) * 3
        c = pix[o:o+3].hex()
        if c != '000000':
            seen.add(c)
print(' '.join(sorted(seen)))
EOF
}

TEAL=20b2aa; AMBER=ffb52e; RED=ff4a3a

# --- every boundary, through the real binary and the real renderer ---
for row in "100 $TEAL teal" "40 $TEAL teal" "39 $AMBER amber" "20 $AMBER amber" "19 $RED red" "0 $RED red"; do
    set -- $row
    rm -rf "$T/ps"; mkbat "$T/ps" BAT0 "$1" Discharging
    ./wmbat -w -p "$T/ps" -D "$T/d" 2>"$T/err" || bad "$1%: wmbat exited with an error"
    got=$(colours "$T/d-tile.ppm")
    [ "$got" = "$2" ] && ok "$1% renders $3 ($2)" || bad "$1% expected only $2, got '$got'"
    [ -s "$T/err" ] && { bad "$1% wrote to stderr: $(cat "$T/err")"; }
done

# --- no data and no battery: amber dashes, never a number in a level colour ---
rm -rf "$T/ps"; mkdir -p "$T/ps"
./wmbat -w -p "$T/ps" -D "$T/d" 2>"$T/err"
got=$(colours "$T/d-tile.ppm")
[ "$got" = "$AMBER" ] && ok "no battery: amber dashes" || bad "no battery: got '$got'"
grep -q "no battery found" "$T/err" && ok "no battery: one explanatory line on stderr" || bad "no battery: stderr was '$(cat "$T/err")'"

rm -rf "$T/ps"; mkbat "$T/ps" BAT0 "garbage" Discharging
./wmbat -w -p "$T/ps" -D "$T/d" 2>"$T/err"
got=$(colours "$T/d-tile.ppm")
[ "$got" = "$AMBER" ] && ok "invalid reading: amber dashes" || bad "invalid reading: got '$got'"
grep -q "unreadable" "$T/err" && ok "invalid reading: one explanatory line on stderr" || bad "invalid reading: stderr was '$(cat "$T/err")'"

./wmbat -w -p "$T/does-not-exist" -D "$T/d" 2>/dev/null
got=$(colours "$T/d-tile.ppm")
[ "$got" = "$AMBER" ] && ok "missing directory: amber dashes" || bad "missing directory: got '$got'"

# --- command line ---
./wmbat -v | grep -q '^wmbat [0-9]' && ok "-v prints the version" || bad "-v"
./wmbat -h >/dev/null && ok "-h exits 0" || bad "-h exit status"
./wmbat -x >/dev/null 2>&1 && bad "unknown option accepted" || ok "unknown option is an error"
./wmbat -i 0 -D "$T/d" 2>/dev/null && bad "-i 0 accepted" || ok "-i 0 rejected"
./wmbat -i 301 -D "$T/d" 2>/dev/null && bad "-i 301 accepted" || ok "-i 301 rejected"
./wmbat -i abc -D "$T/d" 2>/dev/null && bad "-i abc accepted" || ok "-i abc rejected"
./wmbat -i >/dev/null 2>&1 && bad "-i without value accepted" || ok "-i without value rejected"
./wmbat -display :99999 2>/dev/null && bad "bad display accepted" || ok "unopenable display is an error"

# --- a live process ---
rm -rf "$T/ps"; mkbat "$T/ps" BAT0 55 Discharging
./wmbat -w -i 1 -p "$T/ps" 2>"$T/live.err" & PID=$!
sleep 1.5
kill -0 $PID 2>/dev/null && ok "live: still running" || bad "live: died at start"

shot() { import -window root -crop 64x64+0+0 +repage -depth 8 ppm:- 2>/dev/null > "$T/shot.ppm"; }
# a screenshot is a plain P6 file too: same analysis
shot; got=$(colours "$T/shot.ppm")
[ "$got" = "$TEAL" ] && ok "live: window shows teal at 55%" || bad "live: 55% got '$got'"

xwininfo -name wmbat 2>/dev/null | grep -q 'Width: 64' && xwininfo -name wmbat | grep -q 'Height: 64' \
    && ok "live: window is 64x64" || bad "live: window size"
xprop -name wmbat WM_CLASS 2>/dev/null | grep -q '"wmbat", "WMBat"' && ok "live: WM_CLASS wmbat/WMBat" || bad "live: WM_CLASS"

FD0=$(ls /proc/$PID/fd | wc -l)

echo 35 > "$T/ps/BAT0/capacity"; sleep 2.2; shot; got=$(colours "$T/shot.ppm")
[ "$got" = "$AMBER" ] && ok "live: update to 35% turns amber" || bad "live: 35% got '$got'"
echo 15 > "$T/ps/BAT0/capacity"; sleep 2.2; shot; got=$(colours "$T/shot.ppm")
[ "$got" = "$RED" ] && ok "live: update to 15% turns red" || bad "live: 15% got '$got'"
echo 100 > "$T/ps/BAT0/capacity"; echo Full > "$T/ps/BAT0/status"; sleep 2.2; shot; got=$(colours "$T/shot.ppm")
[ "$got" = "$TEAL" ] && ok "live: update to 100% turns teal" || bad "live: 100% got '$got'"

# the battery disappears and comes back
rm -rf "$T/ps/BAT0"; sleep 2.2; shot; got=$(colours "$T/shot.ppm")
[ "$got" = "$AMBER" ] && ok "live: battery removed -> amber dashes, still running" || bad "live: removal got '$got'"
kill -0 $PID 2>/dev/null || bad "live: died when the battery vanished"
rm -rf "$T/ps"
sleep 2.2; kill -0 $PID 2>/dev/null && ok "live: survives the whole directory vanishing" || bad "live: died when directory vanished"
mkbat "$T/ps" BAT9 80 Charging; sleep 2.2; shot; got=$(colours "$T/shot.ppm")
[ "$got" = "$TEAL" ] && ok "live: battery returns (named BAT9) -> teal again" || bad "live: return got '$got'"

# availability changed twice (OK -> none, none -> OK); the directory vanishing is still "none"
n=$(wc -l < "$T/live.err")
[ "$n" -eq 2 ] && ok "live: stderr has exactly 2 lines for 2 changes (nothing per read)" || bad "live: stderr has $n lines: $(cat "$T/live.err")"

# many reads, no descriptor growth
sleep 4
FD1=$(ls /proc/$PID/fd | wc -l)
[ "$FD0" -eq "$FD1" ] && ok "live: open descriptors unchanged after many reads ($FD0)" || bad "live: descriptors $FD0 -> $FD1"

# CPU while idle, 1 s interval (the worst case; the default is 5 s)
t0=$(awk '{print $14+$15}' /proc/$PID/stat); sleep 10; t1=$(awk '{print $14+$15}' /proc/$PID/stat)
d=$((t1-t0)); echo "info live: $d clock ticks of CPU in 10 s at -i 1 (100 ticks = 1 s)"
[ "$d" -le 5 ] && ok "live: idle CPU under 0.5 % at a 1 s interval" || bad "live: CPU $d ticks in 10 s"

kill -TERM $PID; i=0
while kill -0 $PID 2>/dev/null && [ $i -lt 20 ]; do sleep 0.1; i=$((i+1)); done
kill -0 $PID 2>/dev/null && bad "live: did not stop on SIGTERM" || ok "live: SIGTERM stops it"
wait $PID; rc=$?
[ "$rc" -eq 0 ] && ok "live: exit status 0 after SIGTERM" || bad "live: exit status $rc"
PID=

echo "summary: $fails failed"
[ "$fails" -eq 0 ]
