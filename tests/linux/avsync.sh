#!/bin/bash
# Sind Bild und Ton im gespeicherten Clip synchron? Der Bildschirm blitzt, im selben Moment piept es (avsync.py), dann
# wird der Clip nachgemessen - in Ruhe, unter starker Last (überlasteter PC) und als langer Clip.
# Aufruf: avsync.sh <clipline-programm> <arbeitsordner>
set -u
if [ -z "${CLIPLINE_INNER:-}" ]; then
    export CLIPLINE_INNER=1
    exec dbus-run-session -- bash "$0" "$@"
fi
BIN="$(realpath "$1")"
OUT="$2"
DIR="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$OUT/home/.config/WSoftware"
export HOME="$OUT/home" XDG_RUNTIME_DIR="$OUT/xdg" XDG_SESSION_TYPE=x11 DISPLAY=:96
export XDG_CONFIG_HOME="$HOME/.config" XDG_DATA_HOME="$HOME/.local/share" XDG_CACHE_HOME="$HOME/.cache"
mkdir -p -m 700 "$XDG_RUNTIME_DIR"
LOG="$XDG_DATA_HOME/WSoftware/Clipline/clipline.log"
FAILS=0
echo "ffmpeg: $(ffmpeg -hide_banner -version | head -1 | cut -d' ' -f1-3)"

# Tonserver mit Null-Senke: PulseAudio, sonst PipeWire
if command -v pulseaudio > /dev/null; then
    pulseaudio -n --daemonize=no --exit-idle-time=-1 -L "module-native-protocol-unix auth-anonymous=1" \
        -L "module-null-sink sink_name=t rate=48000" > "$OUT/pulse.log" 2>&1 &
    sleep 2
else
    pipewire > "$OUT/pipewire.log" 2>&1 & sleep 1
    wireplumber > "$OUT/wireplumber.log" 2>&1 &
    pipewire-pulse > "$OUT/pulse.log" 2>&1 & sleep 3
    pactl load-module module-null-sink sink_name=t > /dev/null
    for _ in $(seq 1 20); do pactl set-default-sink t 2> /dev/null && pactl info | grep -q "Default Sink: t" && break; sleep 0.5; done
fi
pactl info | grep -E "Server Name|Default Sink"
Xvfb :96 -screen 0 1920x1080x24 > "$OUT/xvfb.log" 2>&1 &
sleep 2
printf '{"screens": [{"name": "DP-1", "x": 0, "y": 0, "width": 1920, "height": 1080, "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1}]}\n' > "$OUT/screens.json"
export QT_QPA_PLATFORM="offscreen:configfile=$OUT/screens.json"

run() {  # <name> <cliplänge> <höhe> <fps> <last-prozesse> <leistung>
    local name="$1" secs="$2" hogs="" clips="$OUT/$1" play cl
    mkdir -p "$clips"
    : > "$OUT/log" ; rm -f "$LOG"
    cat > "$XDG_CONFIG_HOME/WSoftware/Clipline.conf" <<CONF
[General]
firstRunDone=true
language=en
clipsDir=$clips
clipSeconds=$secs
height=$3
fps=$4
quality=0
systemAudio=true
autostart=false
sound=false
performance=$6
CONF
    python3 "$DIR/avsync.py" play $((secs + 90)) & play=$!
    # Die Last ist schon beim Start da: ein langsamer Start darf keinen festen Versatz hinterlassen
    for _ in $(seq 1 "$5"); do sh -c 'while :; do :; done' & hogs="$hogs $!"; done
    "$BIN" --background > "$OUT/stdout-$name.txt" 2>&1 & cl=$!
    for _ in $(seq 1 60); do grep -q "record: start" "$LOG" 2> /dev/null && break; sleep 1; done
    sleep $((secs + 8))
    "$BIN" --save
    for _ in $(seq 1 60); do grep -q "save: ok" "$LOG" && break; sleep 0.5; done
    [ -n "$hogs" ] && kill $hogs
    kill "$cl" "$play" 2> /dev/null; wait "$cl" "$play" 2> /dev/null
    echo "== $name (clip ${secs} s, $5 busy processes, $6)"
    grep -E "record: [0-9.]+ fps|save:|ended|restart|switching" "$LOG" | cut -c25- | tail -n 6 | sed 's/^/     /'
    local clip; clip="$(ls -t "$clips"/*.mp4 2> /dev/null | head -1)"
    if [ -z "$clip" ]; then echo "FAIL $name: no clip"; FAILS=$((FAILS + 1)); return; fi
    python3 "$DIR/avsync.py" check "$clip" "${7:-80}" || FAILS=$((FAILS + 1))
    # So sehen es Programme, die Startzeiten der Spuren nicht beachten (Schnittprogramme, manche Handys)
    python3 "$DIR/avsync.py" check --raw "$clip" "${7:-80}" || FAILS=$((FAILS + 1))
}

CORES=$(nproc)
run calm 15 720 60 0 normal
run overloaded 15 1080 60 $((CORES * 4)) normal 120
run long 180 720 30 $((CORES * 2)) eco 120
echo "RESULT: $FAILS failed"
kill $(jobs -p) 2> /dev/null
exit $FAILS
