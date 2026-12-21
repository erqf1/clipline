#!/bin/bash
# Aufnahme mit dem neuesten ffmpeg (Arch Linux, ffmpeg 9): echter Clip unter X11 (Xvfb) mit Systemton über PipeWire.
# Genau hier scheiterte Clipline bis 1.10.1: ffmpeg 9 lehnt -thread_queue_size vor Eingängen ab, jede Aufnahme mit
# Ton brach sofort ab. Dazu der Fall "künftiges ffmpeg lehnt weitere Optionen ab" (tools/selftest.sh).
# Aufruf: arch-record.sh <clipline-programm> <arbeitsordner>
set -u
if [ -z "${CLIPLINE_INNER:-}" ]; then
    export CLIPLINE_INNER=1
    exec dbus-run-session -- bash "$0" "$@"
fi
BIN="$(realpath "$1")"
OUT="$2"
DIR="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$OUT"
export XDG_RUNTIME_DIR="$OUT/xdg"
mkdir -p -m 700 "$XDG_RUNTIME_DIR"
echo "ffmpeg: $(ffmpeg -hide_banner -version | head -1)"
pipewire > "$OUT/pipewire.log" 2>&1 &
sleep 1
wireplumber > "$OUT/wireplumber.log" 2>&1 &
pipewire-pulse > "$OUT/pipewire-pulse.log" 2>&1 &
sleep 3
# Ohne Soundkarte: eine Null-Senke als Standardausgabe, ihr Monitor ist der "Systemton"
pactl load-module module-null-sink sink_name=clipline_test > /dev/null
for _ in $(seq 1 20); do  # WirePlumber braucht etwas, bis es eine Standardausgabe annimmt
    pactl set-default-sink clipline_test 2> /dev/null && pactl info | grep -q "Default Sink: clipline_test" && break
    sleep 0.5
done
pactl info | grep -E "Server Name|Default Sink" || echo "WARN no PulseAudio server - checking without sound"
# Wie auf einem echten PC läuft Ton (Stille) durch die Senke, sonst liefert ihr Monitor nur stoßweise Daten
paplay --raw --rate=48000 --channels=2 --format=s16le /dev/zero > /dev/null 2>&1 &
sleep 1
bash "$DIR/../../tools/selftest.sh" "$BIN"
rc=$?
# Zum Vergleich ohne Tonserver (nur Bild) - zeigt, ob eine niedrige Bildrate am Ton liegt
echo "== without sound server (for comparison)"
XDG_RUNTIME_DIR="$OUT/none" bash "$DIR/../../tools/selftest.sh" "$BIN" | grep -E "aktuell|Encoder|record:" || true
[ $rc -ne 0 ] && tail -n 20 "$OUT/pipewire-pulse.log"
exit $rc
