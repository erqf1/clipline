#!/bin/bash
# Schwacher PC (integrierte Grafik, langsamer Prozessor) unter X11 nachgestellt: Clipline läuft auf EINEM Kern
# (taskset) mit gedrosselter Rechenzeit (cpulimit), ohne Grafikkarten-Encoder, bei unruhigem Bild (noise.py).
#  1. Normal (1080p, 60 fps): Clipline muss den PC als schwach erkennen, Sparsam empfehlen und melden, wenn die
#     Aufnahme nicht hinterherkommt - nie still ruckelnde Clips.
#  2. Sparsam: Clipline muss einen brauchbaren Clip liefern (Videostream, Länge, flüssig genug).
# Aufruf: weak.sh <clipline-programm> <arbeitsordner> [cpu-prozent]
set -u
BIN="$(realpath "$1")"
OUT="$2"
LIMIT="${3:-50}"
DIR="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$OUT/clips" "$OUT/home"
export HOME="$OUT/home" XDG_RUNTIME_DIR="$OUT/xdg" XDG_SESSION_TYPE=x11 DISPLAY=:97
mkdir -p -m 700 "$XDG_RUNTIME_DIR"
LOG="$HOME/.local/share/WSoftware/Clipline/clipline.log"
CONF="$HOME/.config/WSoftware/Clipline.conf"
FAILS=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; FAILS=$((FAILS + 1)); }

Xvfb :97 -screen 0 1920x1080x24 > "$OUT/xvfb.log" 2>&1 &
XVFB=$!
sleep 2
# Qt ohne Fenster, aber mit einem 1920x1080-Bildschirm wie das Xvfb
printf '{"screens": [{"name": "DP-1", "x": 0, "y": 0, "width": 1920, "height": 1080, "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1}]}\n' > "$OUT/screens.json"
export QT_QPA_PLATFORM="offscreen:configfile=$OUT/screens.json"
# Das "Spiel" läuft auf einem anderen Kern, nur Clipline (mit ffmpeg) ist gedrosselt
taskset -c 1 python3 "$DIR/noise.py" 900 > "$OUT/noise.log" 2>&1 &
NOISE=$!
trap 'kill $NOISE $XVFB 2>/dev/null; pkill -f -- "$BIN --background" 2>/dev/null' EXIT

config() {  # <performance> <height> <fps>
    mkdir -p "$(dirname "$CONF")"
    cat > "$CONF" <<EOF
[General]
firstRunDone=true
language=en
clipsDir=$OUT/clips
clipSeconds=10
height=$2
fps=$3
quality=1
systemAudio=false
autostart=false
sound=false
hotkey=Ctrl+Alt+S
muteHotkey=
performance=$1
encoderMode=cpu
EOF
}
start() {  # <name> <prozent>: Clipline wie auf einem schwachen PC, ein Kern, davon nur <prozent> %
    taskset -c 0 cpulimit -q -m -f -l "$2" -- dbus-run-session -- "$BIN" --background > "$OUT/stdout-$1.txt" 2>&1 &
    CL=$!
}
stop() { pkill -f -- "$BIN --background"; kill "$CL" 2>/dev/null; wait "$CL" 2>/dev/null; sleep 1; }

SLOW=$((LIMIT / 4))
echo "== 1: normal (1080p, 60 fps) on one throttled core ($SLOW %)"
config normal 0 60
start normal "$SLOW"
# Empfehlung nach ~20 s; "kommt nicht hinterher": nach zwei langsamen Messungen erst selbst auf ultrafast, reicht
# das nicht, eine Meldung. Bis zu 3 Minuten warten.
for _ in $(seq 1 90); do
    grep -q "pc: weak" "$LOG" 2>/dev/null && grep -q "notice: .*can't keep up" "$LOG" && break
    sleep 2
done
stop
cp "$LOG" "$OUT/normal.log"
grep -E "encoders:|record: [0-9.]+ fps|can't keep up|ultrafast|pc: weak|notice:" "$OUT/normal.log" | head -20 | sed 's/^/     /'
if grep -q "pc: weak .*economy recommended" "$OUT/normal.log" && grep -q "notice: .*Economy is recommended" "$OUT/normal.log"; then
    pass "weak PC detected, Economy recommended to the user"
else
    fail "weak PC not detected / Economy not recommended"
fi
# Kommt die Aufnahme nicht hinterher, muss es eine Meldung geben (statt still ruckelnder Clips). Erst geht x264 selbst
# auf ultrafast; ist es danach immer noch zu langsam, muss der Nutzer es erfahren.
if grep -q "TOO SLOW" "$OUT/normal.log"; then
    grep -q "switching x264 to ultrafast" "$OUT/normal.log" && pass "too slow: x264 switched to ultrafast by itself" ||
        fail "too slow, but x264 did not switch to ultrafast"
    if awk '/switching x264 to ultrafast/ {s = 1} s && /TOO SLOW/ {f = 1} END {exit !f}' "$OUT/normal.log"; then
        grep -q "notice: .*can't keep up.*Switch to Economy" "$OUT/normal.log" && pass "still too slow: clear message to the user" ||
            fail "still too slow, but no message"
    else
        echo "INFO ultrafast was enough here"
    fi
else
    echo "INFO normal recording kept up on this runner"
fi

echo "== 2: Economy on the same throttled core"
rm -f "$OUT"/clips/*.mp4
: > "$LOG"
config eco 0 60
start eco "$LIMIT"
sleep 30
(cd / && "$BIN" --save)
clip=""
for _ in $(seq 1 60); do clip="$(ls -t "$OUT"/clips/*.mp4 2>/dev/null | head -1)"; [ -n "$clip" ] && break; sleep 0.5; done
sleep 2
stop
cp "$LOG" "$OUT/eco.log"
grep -E "record: start|record: [0-9.]+ fps|can't keep up|save:" "$OUT/eco.log" | head -12 | sed 's/^/     /'
if [ -z "$clip" ]; then
    fail "economy: no clip saved"
else
    info="$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=codec_type,width,height,nb_read_frames:format=duration -of default=nw=1 "$clip")"
    echo "$info" | sed 's/^/     /'
    dur="$(echo "$info" | sed -n 's/^duration=//p' | cut -d. -f1)"
    frames="$(echo "$info" | sed -n 's/^nb_read_frames=//p')"
    height="$(echo "$info" | sed -n 's/^height=//p')"
    echo "$info" | grep -q "codec_type=video" && pass "economy: clip has a video stream" || fail "economy: no video stream"
    [ "${dur:-0}" -ge 8 ] && pass "economy: clip is ${dur} s long" || fail "economy: clip too short (${dur:-0} s)"
    [ "${height:-0}" -le 720 ] && pass "economy: ${height}p (at most 720p)" || fail "economy: ${height}p instead of at most 720p"
    fps=$(( ${frames:-0} / (${dur:-0} > 0 ? ${dur:-1} : 1) ))
    [ "$fps" -ge 20 ] && pass "economy: smooth enough (${fps} of 30 fps)" || fail "economy: choppy (${fps} of 30 fps)"
    ffmpeg -v error -i "$clip" -f null - > "$OUT/decode.txt" 2>&1 && [ ! -s "$OUT/decode.txt" ] && pass "economy: clip decodes without errors" ||
        { fail "economy: decode errors"; head -5 "$OUT/decode.txt"; }
fi
grep -q "ultrafast" "$OUT/eco.log" && pass "economy uses x264 ultrafast" || fail "economy does not use ultrafast"

# 3. Meldung sicher auslösen: Aufnahme meldet nur 40 % der Bildrate (CLIPLINE_TESTSLOW). Erst selbst ultrafast,
#    dann eine klare Meldung mit dem Vorschlag Sparsam; in Sparsam der Hinweis auf kleinere Auflösung/Bildrate.
for perf in normal eco; do
    echo "== 3: recording reports too few frames ($perf)"
    : > "$LOG"
    config "$perf" 720 30
    CLIPLINE_TESTSLOW=1 start "slow-$perf" 400
    for _ in $(seq 1 45); do grep -q "notice: .*\(can't keep up\|only reaches\)" "$LOG" 2>/dev/null && break; sleep 2; done
    stop
    cp "$LOG" "$OUT/slow-$perf.log"
    grep -E "TOO SLOW|ultrafast|can't keep up|notice:" "$OUT/slow-$perf.log" | head -6 | sed 's/^/     /'
    if [ "$perf" = normal ]; then
        grep -q "switching x264 to ultrafast" "$OUT/slow-$perf.log" && pass "slow ($perf): x264 switched to ultrafast first" ||
            fail "slow ($perf): no switch to ultrafast"
        grep -q "notice: .*can't keep up.*Switch to Economy" "$OUT/slow-$perf.log" && pass "slow ($perf): message suggests Economy" ||
            fail "slow ($perf): no message"
    else
        grep -q "notice: .*only reaches .*lower resolution or frame rate" "$OUT/slow-$perf.log" && pass "slow ($perf): message suggests lower resolution/frame rate" ||
            fail "slow ($perf): no message"
    fi
done

echo "RESULT: $FAILS failed"
exit $FAILS
