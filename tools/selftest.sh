#!/bin/bash
# Clipline-Selbsttest nach System-Updates (ffmpeg, Qt, GStreamer, Grafiktreiber). Läuft unsichtbar (Xvfb) mit einem
# Wegwerf-HOME: deine Einstellungen und dein Clip-Ordner bleiben unberührt.
# Übernommen aus dem Fork Linclip von DerGamer1313 (Apache-2.0), angepasst an Clipline.
#
#   tools/selftest.sh [clipline-programm]     (Standard: build/clipline; KEEP=1 behält Logs und Clips)
#
# Fall 1: Aufnahme + Clip mit dem installierten ffmpeg (Bild, Ton, Länge, Bildrate).
# Fall 2: simuliertes künftiges ffmpeg, das weitere Optionen und einen Ton-Filter ablehnt: Clipline muss sich
#         selbst anpassen und trotzdem einen vollständigen Clip mit Ton speichern.
# Rückgabe: Anzahl der Fehlschläge (0 = alles gut).
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
BIN="$(realpath "${1:-$HERE/../build/clipline}")"
REAL_FFMPEG="$(command -v ffmpeg)"
for t in Xvfb ffprobe "$REAL_FFMPEG"; do
    command -v "$t" >/dev/null || { echo "FEHLT: $t"; exit 99; }
done
[ -x "$BIN" ] || { echo "FEHLT: $BIN (erst bauen: cmake --build build)"; exit 99; }

WORK="$(mktemp -d -t clipline-selftest.XXXXXX)"
DISP=""
for n in $(seq 90 120); do [ -e "/tmp/.X11-unix/X$n" ] || [ -e "/tmp/.X$n-lock" ] || { DISP=":$n"; break; }; done
[ -n "$DISP" ] || { echo "Kein freier X-Bildschirm"; exit 99; }
Xvfb "$DISP" -screen 0 1280x720x24 >"$WORK/xvfb.log" 2>&1 &
XVFB=$!
trap 'kill $XVFB 2>/dev/null; [ -n "${KEEP:-}" ] && echo "Arbeitsordner: $WORK" || rm -rf "$WORK"' EXIT
sleep 2

# Ton nur prüfen, wenn ein PulseAudio/PipeWire-Server da ist
WANT_AUDIO=0
command -v pactl >/dev/null && pactl info >/dev/null 2>&1 && WANT_AUDIO=1

# Simuliertes künftiges ffmpeg: lehnt -thread_queue_size vor Eingängen (wie ffmpeg 9), -draw_mouse, -tune, -wallclock
# und die aresample-Option min_hard_comp ab
mkdir -p "$WORK/future"
cat >"$WORK/future/ffmpeg" <<EOF
#!/bin/bash
for a in "\$@"; do
    case "\$a" in
        -thread_queue_size) echo "Option thread_queue_size (set the maximum number of queued packets from the demuxer) cannot be applied to input url x -- you are trying to apply an input option to an output file or vice versa. Move this option before the file it belongs to." >&2; exit 234 ;;
        -draw_mouse) echo "Unrecognized option 'draw_mouse'." >&2; echo "Error splitting the argument list: Option not found" >&2; exit 8 ;;
        -tune) echo "Unrecognized option 'tune'." >&2; exit 8 ;;
        -wallclock) echo "Option wallclock (set clock) cannot be applied to input url x -- you are trying to apply an input option to an output file or vice versa." >&2; exit 234 ;;
        *min_hard_comp*) echo "Error applying option 'min_hard_comp' to filter 'aresample': Option not found" >&2; exit 234 ;;
    esac
done
exec "$REAL_FFMPEG" "\$@"
EOF
chmod +x "$WORK/future/ffmpeg"

FAILS=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; FAILS=$((FAILS + 1)); }

run_case() {  # <name> <PATH-Zusatz oder leer> <muss-sich-anpassen 0/1>
    local name="$1" extra="$2" adapt="$3" dir="$WORK/$1"
    mkdir -p "$dir/home" "$dir/out"
    (
        export HOME="$dir/home" XDG_SESSION_TYPE=x11 DISPLAY="$DISP" QT_QPA_PLATFORM=offscreen
        export USER="clipline-selftest-$name" CLIPLINE_TESTRES=720
        unset WAYLAND_DISPLAY
        [ -n "$extra" ] && export PATH="$extra:$PATH"
        timeout 90 "$BIN" --selftest "$dir/out" 15 >"$dir/stdout.txt" 2>&1
    )
    local clip log
    clip="$(ls -t "$dir"/out/clips/*.mp4 2>/dev/null | head -1)"
    log="$dir/home/.local/share/WSoftware/Clipline/clipline.log"
    if [ -z "$clip" ]; then
        fail "$name: kein Clip gespeichert"
        tail -n 5 "$log" 2>/dev/null | sed 's/^/     /'
        return
    fi
    local len fps audio video
    video="$(ffprobe -v error -select_streams v:0 -show_entries stream=codec_type -of csv=p=0 "$clip")"
    [ "$video" = video ] && pass "$name: Videostream vorhanden" || fail "$name: kein Videostream"
    len="$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$clip" | cut -d. -f1)"
    fps="$(ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames,duration -of csv=p=0 "$clip" |
        awk -F, '$2 > 0 { printf "%d", $2 / $1 }')"
    audio="$(ffprobe -v error -select_streams a -show_entries stream=codec_name -of csv=p=0 "$clip")"
    [ "${len:-0}" -ge 8 ] && pass "$name: Clip ${len} s" || fail "$name: Clip zu kurz (${len:-0} s)"
    [ "${fps:-0}" -ge 20 ] && pass "$name: ${fps} fps" || fail "$name: ruckelt (${fps:-0} fps)"
    if [ "$WANT_AUDIO" = 1 ]; then
        [ -n "$audio" ] && pass "$name: mit Ton ($audio)" || fail "$name: kein Ton im Clip"
    fi
    if [ "$adapt" = 1 ]; then
        local n
        n="$(grep -c "this ffmpeg rejects" "$log" 2>/dev/null)"
        [ "${n:-0}" -ge 4 ] && pass "$name: hat sich an ffmpeg angepasst ($n Anpassungen)" ||
            fail "$name: keine Anpassung im Log"
    fi
    echo "     Encoder: $(grep -m1 '^encoder:' "$dir/out/selftest.txt" | cut -d' ' -f2), ffmpeg: $("$REAL_FFMPEG" -version | head -1 | cut -d' ' -f3)"
    grep -E "record: (start|[0-9.]+ fps)|rejects|no input option|without sound|save: clip button" "$log" 2>/dev/null | tail -n 5 | cut -c25- | sed 's/^/     /'
    # Bild und Ton im Clip: Startzeiten (gleich = synchron)
    echo "     streams: $(ffprobe -v error -show_entries stream=codec_type,start_time -of csv=p=0 "$clip" | tr '\n' ' ')"
    return 0
}

run_case aktuell "" 0
run_case zukunft "$WORK/future" 1

[ $FAILS -eq 0 ] && echo "Clipline: alles in Ordnung." || echo "Clipline: $FAILS Prüfung(en) fehlgeschlagen."
exit $FAILS
