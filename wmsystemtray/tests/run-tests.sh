#!/bin/bash
# Functional tests for wmsystemtray, run against a private X server (Xvfb)
# and a private D-Bus session bus, so nothing touches your desktop.
#
#   tests/run-tests.sh [path/to/wmsystemtray]
#
# Needs: Xvfb, dbus-daemon, gdbus, python3 with dbus-python and PyGObject
# (GTK 3 and AyatanaAppIndicator3 typelibs for the XEmbed/AppIndicator
# tests). Set WMST_DISPLAY to use another display number (default :91).
# Exit status is the number of failed checks.

set -u
here=$(cd "$(dirname "$0")" && pwd)
bin=$(readlink -f "${1:-$here/../wmsystemtray}")
dnum=${WMST_DISPLAY:-:91}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/wmst-test.XXXXXX")
pass=0; fail=0
pids=()

say()  { printf '%s\n' "$*"; }
ok()   { pass=$((pass+1)); say "PASS: $*"; }
bad()  { fail=$((fail+1)); say "FAIL: $*"; }
check(){ local what=$1; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }
xt()   { python3 "$here/xtool.py" "$@"; }

# wait_for SECONDS COMMAND...: poll until COMMAND succeeds.
wait_for(){
    local t=$1; shift
    local end=$((SECONDS + t))
    while ! "$@" 2>/dev/null; do
        [ $SECONDS -ge $end ] && return 1
        sleep 0.1
    done
}
in_log(){ grep -q -- "$2" "$tmp/$1.log"; }
not_in_log(){ ! in_log "$@"; }
count_in_log(){ grep -c -- "$2" "$tmp/$1.log"; }

# start NAME COMMAND...: run a client with stdin on a FIFO (closing the FIFO
# makes the client exit) and stdout+stderr in $tmp/NAME.log.
declare -A fifo_fd client_pid
# Run a command without our copies of the other clients' FIFO write ends.
# Otherwise every later client inherits them, and closing ours no longer
# gives the earlier client end-of-file.
without_fifos(){
    local fd
    for fd in "${fifo_fd[@]}"; do exec {fd}>&-; done
    exec "$@"
}
start(){
    local name=$1; shift
    mkfifo "$tmp/$name.in"
    without_fifos "$@" < "$tmp/$name.in" > "$tmp/$name.log" 2>&1 &
    client_pid[$name]=$!
    exec {fd}> "$tmp/$name.in"
    fifo_fd[$name]=$fd
    wait_for 10 in_log "$name" READY || say "  ($name did not start, see $tmp/$name.log)"
}
send(){ echo "$2" >&"${fifo_fd[$1]}"; }
stop(){
    local name=$1
    [ -n "${fifo_fd[$name]:-}" ] || return 0
    exec {fifo_fd[$name]}>&-
    wait "${client_pid[$name]}" 2>/dev/null
    unset "fifo_fd[$name]"
    rm -f "$tmp/$name.in"
}

trayn=0
start_tray(){
    trayn=$((trayn + 1))
    trayname=tray$trayn         # each tray run gets its own log
    without_fifos "$bin" "$@" > "$tmp/$trayname.log" 2>&1 &
    tray=$!
    wait_for 10 tray_ready
}
tray_ready(){ [ "$(xt owner _NET_SYSTEM_TRAY_S0)" != 0 ]; }
stop_tray(){
    kill -TERM "$tray" 2>/dev/null
    local end=$((SECONDS + 5))
    while kill -0 "$tray" 2>/dev/null && [ $SECONDS -lt $end ]; do sleep 0.1; done
    if kill -0 "$tray" 2>/dev/null; then kill -KILL "$tray"; return 1; fi
    wait "$tray"
}

dock(){ xt find wmsystemtray0 | head -1; }
# Mapped icon windows inside the dock window, "id mapped x y w h" lines.
icons(){ xt children "$(dock)" | awk '$2 == 1'; }
n_icons(){ icons | wc -l; }
has_icons(){ [ "$(n_icons)" -eq "$1" ]; }
watcher_items(){
    gdbus call --session -d org.kde.StatusNotifierWatcher -o /StatusNotifierWatcher \
        -m org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems 2>/dev/null
}
name_owned(){ gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus \
        -m org.freedesktop.DBus.NameHasOwner "$1" 2>/dev/null | grep -q true; }
# Click the centre of icon window number N (1-based, in dock order).
click_icon(){
    local id; id=$(icons | sed -n "${1}p" | cut -d' ' -f1)
    read -r x y w h < <(xt abspos "$id")
    xt click $((x + w/2)) $((y + h/2)) "$2"
}
menu_geom(){ xt popups | head -1; }
# Click entry N (0-based, separators counted as SEP_H=6 px) of the open menu
# whose entries are all the same height, given the number of entries and
# separators in it.
click_menu_entry(){
    local idx=$1 entries=$2 seps=$3 sep_before=$4
    read -r id mx my mw mh < <(menu_geom)
    local h=$(( (mh - 2 - 6*seps) / entries ))
    xt click $((mx + 20)) $((my + 1 + sep_before*6 + idx*h + h/2)) 1
}

cleanup(){
    for n in "${!fifo_fd[@]}"; do stop "$n"; done
    [ -n "${tray:-}" ] && kill "$tray" 2>/dev/null
    [ -n "${dbus_pid:-}" ] && kill "$dbus_pid" 2>/dev/null
    [ -n "${xvfb:-}" ] && kill "$xvfb" 2>/dev/null
    wait 2>/dev/null
    if [ "$fail" -eq 0 ] && [ -z "${KEEP:-}" ]; then rm -rf "$tmp"; else say "logs kept in $tmp"; fi
}
trap cleanup EXIT

# --- private X server and session bus ------------------------------------
Xvfb "$dnum" -screen 0 1024x768x24 -nolisten tcp > "$tmp/xvfb.log" 2>&1 &
xvfb=$!
export DISPLAY=$dnum
wait_for 10 xt owner PRIMARY > /dev/null || { say "Xvfb did not start"; exit 1; }
start_dbus(){
    eval "$(without_fifos dbus-daemon --session --fork --print-address=1 --print-pid=1 | \
            { read -r a; read -r p; echo "export DBUS_SESSION_BUS_ADDRESS='$a'; dbus_pid=$p"; })"
}
start_dbus
export -f watcher_items name_owned xt
export here
unset XDG_CONFIG_HOME
export NO_AT_BRIDGE=1           # keep GTK from looking for an accessibility bus
say "testing $bin on $DISPLAY, logs in $tmp"

# --- 1. legacy XEmbed tray ------------------------------------------------
start_tray --non-wmaker -v -v
check "tray owns _NET_SYSTEM_TRAY_S0" tray_ready
# The XEmbed client gets no session bus: it does not need one, and later
# we kill the tray's bus, which must not take this client down with it.
start xembed env DBUS_SESSION_BUS_ADDRESS="unix:path=$tmp/no-bus" python3 "$here/xembed_icon.py"
check "XEmbed icon is embedded (GTK says so)" wait_for 10 in_log xembed "EMBEDDED yes"
check "XEmbed icon window is mapped inside the dock window" wait_for 5 has_icons 1
read -r _ _ x y w h < <(icons | head -1)
check "XEmbed icon is at the first slot, 24x24" [ "$x $y $w $h" = "8 4 24 24" ]

# --- 2. SNI registration styles ------------------------------------------
check "tray owns org.kde.StatusNotifierWatcher" name_owned org.kde.StatusNotifierWatcher
start one python3 "$here/sni_item.py" --id one --menu --color ff0000
check "SNI item (bus name registration) is shown" wait_for 5 has_icons 2
check "watcher lists the item by name" bash -c "watcher_items | grep -q 'StatusNotifierItem-.*/StatusNotifierItem'"
start two python3 "$here/sni_item.py" --id two --register-path --color 00ff00
check "SNI item (object path registration, AppIndicator style) is shown" wait_for 5 has_icons 3
check "watcher lists the path item as :unique/path" bash -c "watcher_items | grep -q ':1\\.[0-9]*/org/test/NotificationItem/two'"
check "three icons in three different slots" [ "$(icons | awk '{print $3","$4}' | sort -u | wc -l)" -eq 3 ]

# --- 3. Status changes and icon updates ----------------------------------
send two "status Passive"
check "Passive item is hidden" wait_for 5 has_icons 2
send two "status Active"
check "Active item is shown again" wait_for 5 has_icons 3
before=$(count_in_log two "CALL GetAll")
send two "color 0000ff"
check "NewIcon makes the tray re-read the properties" wait_for 5 test "$(count_in_log two 'CALL GetAll')" -gt "$before"
send two "status NeedsAttention"
sleep 0.5
check "NeedsAttention item stays visible" has_icons 3
send two "status Active"

# --- 4. Clicks -----------------------------------------------------------
click_icon 2 1      # icon 2 = item "one" (icons are laid out in arrival order)
check "left click sends Activate with screen coordinates" wait_for 5 grep -qE 'CALL Activate [0-9]+ [0-9]+' "$tmp/one.log"
click_icon 2 2
check "middle click sends SecondaryActivate" wait_for 5 in_log one "CALL SecondaryActivate"
click_icon 3 3      # item "two" has no menu
check "right click without a menu sends ContextMenu" wait_for 5 in_log two "CALL ContextMenu"

# --- 5. DBusMenu ---------------------------------------------------------
click_icon 2 3
check "right click with a menu asks for the layout" wait_for 5 in_log one "CALL GetLayout 0 -1"
check "AboutToShow(0) was sent" in_log one "CALL AboutToShow 0"
check "a menu window opens" wait_for 5 test -n "$(menu_geom)"
check "the menu grabs the pointer" [ "$(xt grabbed)" = 1 ]
# Visible entries: Open window, ---, Disabled, Check me, Submenu, Quit
click_menu_entry 1 5 1 1          # "Disabled entry"
sleep 0.5
check "clicking a disabled entry sends nothing" not_in_log one "EVENT 3"
click_menu_entry 0 5 1 0          # "Open window"
check "clicking an entry sends Event(id, clicked)" wait_for 5 in_log one "EVENT 1 clicked"
check "the menu closes after a click" wait_for 5 test -z "$(menu_geom)"
check "the pointer grab is released" [ "$(xt grabbed)" = 0 ]
# Submenu: hover "Submenu" (entry 3 after one separator) and click "Inner entry".
click_icon 2 3
wait_for 5 test -n "$(menu_geom)"
read -r _ mx my mw mh < <(menu_geom)
h=$(( (mh - 2 - 6) / 5 ))
xt move $((mx + 20)) $((my + 1 + 6 + 3*h + h/2))
check "hovering a submenu entry opens the submenu" wait_for 5 test "$(xt popups | wc -l)" -eq 2
check "AboutToShow is sent for the submenu" wait_for 5 in_log one "CALL AboutToShow 5"
read -r _ sx sy sw sh < <(xt popups | sort -k2 -n | tail -1)
xt click $((sx + 20)) $((sy + sh/2)) 1
check "an entry in a submenu can be activated" wait_for 5 in_log one "EVENT 6 clicked"
click_icon 2 3
wait_for 5 test -n "$(menu_geom)"
xt key Escape
check "Escape closes the menu" wait_for 5 test -z "$(menu_geom)"
click_icon 2 3
wait_for 5 test -n "$(menu_geom)"
xt click 1000 700 1
check "a click outside closes the menu" wait_for 5 test -z "$(menu_geom)"

# --- 6. Program exit and restart -----------------------------------------
stop two
check "item disappears when its program exits" wait_for 5 has_icons 2
check "watcher forgets the item" bash -c "! watcher_items | grep -q NotificationItem/two"
start two python3 "$here/sni_item.py" --id two --register-path --color 00ff00
check "item comes back when its program restarts" wait_for 5 has_icons 3
stop two

# --- 7. Fallbacks and bad input ------------------------------------------
start noact python3 "$here/sni_item.py" --id noact --menu --no-activate
wait_for 5 has_icons 3
click_icon 3 1
check "Activate error falls back to the menu" wait_for 5 in_log noact "CALL GetLayout"
xt key Escape
wait_for 5 test -z "$(menu_geom)"
stop noact
start bad python3 "$here/sni_item.py" --id bad --bad-pixmap --color ''
check "item with a malformed IconPixmap is shown (placeholder)" wait_for 5 has_icons 3
stop bad
wait_for 5 has_icons 2
for arg in "" "not a bus name!" "/" "foo/bar baz" ":1.999/ok/path"; do
    gdbus call --session -d org.kde.StatusNotifierWatcher -o /StatusNotifierWatcher \
        -m org.kde.StatusNotifierWatcher.RegisterStatusNotifierItem "$arg" > /dev/null 2>&1
done
gdbus call --session -d org.kde.StatusNotifierWatcher -o /StatusNotifierWatcher \
    -m org.kde.StatusNotifierWatcher.NoSuchMethod > /dev/null 2>&1
sleep 1
check "tray survives invalid registrations" kill -0 "$tray"
check "invalid registrations add no icons" has_icons 2
start appind python3 "$here/appindicator_icon.py" dialog-information
check "libayatana-appindicator icon is shown" wait_for 10 has_icons 3
check "its themed icon name was found" wait_for 5 grep -q "icon 'dialog-information' ->" "$tmp/$trayname.log"
click_icon 3 3
check "its libdbusmenu menu opens" wait_for 5 test -n "$(menu_geom)"
read -r _ mx my mw mh < <(menu_geom)
xt click $((mx + 20)) $((my + 1 + (mh - 2) / 4)) 1
check "choosing an entry reaches the GTK program" wait_for 5 in_log appind "MENU First entry"
stop appind
wait_for 5 has_icons 2

# --- 8. Paging -----------------------------------------------------------
for i in 3 4 5 6; do start "p$i" python3 "$here/sni_item.py" --id "p$i"; done
check "a full page shows 4 icons" wait_for 5 has_icons 4
kill -USR2 "$tray"
check "SIGUSR2 turns to page 2 (2 icons)" wait_for 5 has_icons 2
kill -USR1 "$tray"
check "SIGUSR1 turns back to page 1" wait_for 5 has_icons 4
for i in 3 4 5 6; do stop "p$i"; done
wait_for 5 has_icons 2

# --- 9. Tray restart: programs come back -----------------------------------
check "tray exits promptly on SIGTERM" stop_tray
check "tray released _NET_SYSTEM_TRAY_S0" [ "$(xt owner _NET_SYSTEM_TRAY_S0)" = 0 ]
check "tray released the watcher name" wait_for 5 bash -c "! name_owned org.kde.StatusNotifierWatcher"
check "XEmbed program survived the tray exit" kill -0 "${client_pid[xembed]}"
start_tray --non-wmaker -v -v
check "XEmbed icon re-docks into the new tray" wait_for 10 grep -q "Dock request" "$tmp/$trayname.log"
check "SNI item re-registers with the new watcher" wait_for 10 has_icons 2

# --- 10. Losing the session bus ------------------------------------------
kill "$dbus_pid"
check "tray survives losing the session bus" bash -c "sleep 1; kill -0 $tray"
check "SNI icons go away, the XEmbed icon stays" wait_for 5 has_icons 1
check "the loss is logged" in_log "$trayname" "lost the session bus"
stop one
stop_tray
start_dbus

# --- 11. Another watcher already running ---------------------------------
start fake python3 "$here/fake_watcher.py"
start_tray --non-wmaker -v -v
check "with a foreign watcher the tray registers as a host" wait_for 5 grep -q "HOST org.kde.StatusNotifierHost-" "$tmp/fake.log"
start ext python3 "$here/sni_item.py" --id ext
check "items announced by the foreign watcher are shown" wait_for 5 has_icons 2
stop ext
check "the item goes when its program exits" wait_for 5 has_icons 1
stop_tray
stop fake

# --- 12. --no-sni ----------------------------------------------------------
start_tray --non-wmaker --no-sni
check "--no-sni does not claim the watcher name" bash -c "sleep 1; ! name_owned org.kde.StatusNotifierWatcher"
check "--no-sni still docks XEmbed icons" wait_for 10 has_icons 1
stop_tray
stop xembed

say "passed: $pass, failed: $fail"
exit "$fail"
