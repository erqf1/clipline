#!/bin/bash
# Linux/X11: Clip-Taste per xdotool - normal, während ein anderes Programm die Tastatur festhält
# (wie ein Vollbild-Spiel) und mehrmals hintereinander. Aufruf: x11.sh <clipline-programm> <arbeitsordner>
set -u
BIN="$(realpath "$1")"
OUT="$2"
DIR="$(cd "$(dirname "$0")" && pwd)"
source "$DIR/common.sh"

Xvfb :99 -screen 0 1280x720x24 > "$OUT/xvfb.log" 2>&1 &
export DISPLAY=:99
sleep 2
# Bewegung auf dem Bildschirm, damit die Aufnahme laufend neue Bilder hat
(while true; do xsetroot -solid "#$(printf '%06x' $((RANDOM * 500)))"; sleep 0.25; done) &

QT_QPA_PLATFORM=offscreen dbus-run-session -- "$BIN" --background > "$OUT/stdout.txt" 2>&1 &
sleep 15

press() { xdotool keydown ctrl alt s; sleep 0.15; xdotool keyup s alt ctrl; }

press
check "hotkey" 1 5
check_fps "smooth clip (30 fps set)" 24
check_playable "clip is playable (ffprobe)"

python3 "$DIR/grab.py" 14 &
GRAB=$!
sleep 2
press
check "hotkey while another program holds the keyboard" 2
wait $GRAB

for n in 3 4 5 6 7; do
    sleep 4
    press
    check "clip $n in a row" "$n" 5
done

# Clip-Taste ändern (Strg+Alt+S -> Strg+Alt+D) und Clipline neu starten: die neue Taste geht, die alte nicht mehr
pkill -f -- "$BIN --background"
sleep 1
sed -i 's/^hotkey=.*/hotkey=Ctrl+Alt+D/' "$HOME/.config/WSoftware/Clipline.conf"
QT_QPA_PLATFORM=offscreen dbus-run-session -- "$BIN" --background >> "$OUT/stdout.txt" 2>&1 &
sleep 15
xdotool keydown ctrl alt d; sleep 0.15; xdotool keyup d alt ctrl
check "changed hotkey (Ctrl+Alt+D)" 8 5
before=$(count)
press
sleep 6
if [ "$(count)" -gt "$before" ]; then echo "FAIL old hotkey still saves a clip"; FAILS=$((FAILS + 1)); else echo "PASS old hotkey does nothing any more"; fi

if [ "${CL_BUILD:-current}" = current ]; then
    # F9 auch mit gehaltenem Shift/Strg, Shift+F10 und Strg+Feststelltaste als eigene Clip-Knöpfe
    pkill -f -- "$BIN --background"
    sleep 1
    new_keys_config
    QT_QPA_PLATFORM=offscreen dbus-run-session -- "$BIN" --background >> "$OUT/stdout.txt" 2>&1 &
    sleep 15
    xdotool key F9
    check "F9" 9 5
    sleep 3
    xdotool keydown shift; sleep 0.1; xdotool key F9; sleep 0.1; xdotool keyup shift
    check "F9 while Shift is held" 10 5
    sleep 3
    xdotool keydown ctrl; sleep 0.1; xdotool key F9; sleep 0.1; xdotool keyup ctrl
    check "F9 while Ctrl is held" 11 5
    sleep 3
    xdotool keydown shift; sleep 0.1; xdotool key F10; sleep 0.1; xdotool keyup shift
    check "Shift+F10 (clip button 2)" 12 4
    sleep 3
    xdotool keydown ctrl; sleep 0.1; xdotool key Caps_Lock; sleep 0.1; xdotool keyup ctrl
    check "Ctrl+CapsLock (clip button 3)" 13 4
    # Feststelltaste ist jetzt an - F9 muss trotzdem gehen
    sleep 3
    xdotool key F9
    check "F9 with Caps Lock on" 14 5
    xdotool key Caps_Lock
    before=$(count)
    xdotool key F10
    sleep 6
    if [ "$(count)" -gt "$before" ]; then echo "FAIL F10 alone saves a clip"; FAILS=$((FAILS + 1)); else echo "PASS F10 alone does nothing"; fi
    # Wie die .tar-Version ohne install.sh: Clipline legt seine Desktop-Datei selbst an (sonst kennt das Portal die
    # App nicht), mit der Aktion "Clip speichern" für die Kurzbefehle des Systems
    DESK="$HOME/.local/share/applications/win.mert.Clipline.desktop"
    if grep -qxF "Exec=$BIN" "$DESK" 2>/dev/null && grep -qxF "Exec=$BIN --save" "$DESK"; then echo "PASS desktop file with save action created"
    else echo "FAIL desktop file missing or wrong"; cat "$DESK" 2>/dev/null; FAILS=$((FAILS + 1)); fi
fi

finish
exit $FAILS
