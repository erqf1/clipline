#!/usr/bin/env python3
"""Bild/Ton-Versatz messen: Der X-Bildschirm blitzt weiß und im selben Moment piept es (PulseAudio). Im Clip wird
nachgesehen, wie weit Blitz und Piep auseinanderliegen.
  avsync.py play <sekunden>                      blitzen und piepen (DISPLAY und Pulse-Server müssen da sein)
  avsync.py check <clip> [max-versatz-ms]        messen; Rückgabe 1, wenn der Versatz zu groß ist
  avsync.py check --raw <clip>                   wie ein Programm, das die Startzeiten der Spuren ignoriert (Editoren)
"""
import json, os, random, re, subprocess, sys, tempfile, threading, time
import numpy as np

RATE = 48000
LAGFILE = os.path.join(os.environ.get("XDG_RUNTIME_DIR", tempfile.gettempdir()), "avsync-lag")


def play(secs):
    from Xlib import X, display
    d = display.Display()
    s = d.screen()
    win = s.root.create_window(0, 0, s.width_in_pixels, s.height_in_pixels, 0, s.root_depth, X.InputOutput, X.CopyFromParent,
                               background_pixel=s.black_pixel, override_redirect=True)
    win.map()
    white = win.create_gc(foreground=s.white_pixel)
    black = win.create_gc(foreground=s.black_pixel)
    gray = win.create_gc(foreground=0x202020)
    d.sync()
    p = subprocess.Popen(["pacat", "--raw", "--rate=48000", "--channels=2", "--format=s16le", "--latency-msec=20", "--process-time-msec=5"], stdin=subprocess.PIPE)
    n = RATE // 100  # 10-ms-Stücke
    tone = (np.sin(np.arange(n * 20) * 2 * np.pi * 1000 / RATE) * 20000).astype(np.int16)
    tone = np.repeat(tone[:, None], 2, axis=1)
    quiet = np.zeros((n, 2), np.int16).tobytes()
    # pacat braucht zum Verbinden etwas; liefe die Zeit schon, schöbe es diesen Rückstand dauerhaft vor sich her
    for _ in range(3):
        p.stdin.write(quiet)
    p.stdin.flush()
    time.sleep(1.5)
    # Eichung: selbst mithören, wann ein Piep wirklich aus der Tonausgabe kommt (Eigenverzögerung des Prüfstands)
    heard = []
    rec = subprocess.Popen(["parec", "-d", "@DEFAULT_MONITOR@", "--raw", "--rate=48000", "--channels=2", "--format=s16le", "--latency-msec=5"],
                           stdout=subprocess.PIPE)

    def listen():
        last = 0
        while True:
            b = rec.stdout.read1(65536)
            if not b:
                return
            now = time.time()
            x = np.abs(np.frombuffer(b[:len(b) // 4 * 4], np.int16).astype(int))[::2]
            loud = np.flatnonzero(x > 2000)
            if len(loud) and now - last > 0.3:
                heard.append(now - (len(x) - loud[0]) / RATE)
            if len(loud):
                last = now
    threading.Thread(target=listen, daemon=True).start()
    shown, own_ms = [], [0]

    def own_latency():
        info = subprocess.run(["pactl", "list", "source-outputs"], capture_output=True, text=True, env={**os.environ, "LC_ALL": "C"}).stdout
        for b in info.split("Source Output #"):
            if "parec" in b:
                own_ms[0] = sum(int(x) for x in re.findall(r"(?:Buffer|Source) Latency: (\d+) usec", b)) / 1e3
    t0 = time.time()
    # Unregelmäßige Abstände, damit jeder Blitz eindeutig zu einem Piep gehört
    rng = random.Random(1)
    at, events = 100, []
    while at < secs * 100:
        events.append(at)
        at += rng.randint(90, 170)
    events, lit = set(events), -1
    for i in range(int(secs * 100)):
        if i in events:
            lit = i
            win.fill_rectangle(white, 0, 0, s.width_in_pixels, s.height_in_pixels)
            d.sync()
            shown.append(time.time())
        elif lit >= 0 and i == lit + 20:
            lit = -1
            win.fill_rectangle(black, 0, 0, s.width_in_pixels, s.height_in_pixels)
            d.flush()
        elif lit < 0:  # etwas Bewegung, sonst hat der Encoder nichts zu tun
            win.fill_rectangle(gray, (i * 13) % s.width_in_pixels, 100, 40, 40)
            win.fill_rectangle(black, (i * 13 - 60) % s.width_in_pixels, 100, 40, 40)
            d.flush()
        p.stdin.write(tone[(i - lit) * n:(i - lit + 1) * n].tobytes() if lit >= 0 else quiet)
        p.stdin.flush()
        if i % 100 == 99:
            # Das Mithören hat selbst eine Latenz, die der Tonserver kennt (eigener Thread: darf das Blitzen nicht aufhalten)
            if i % 300 == 99:
                threading.Thread(target=own_latency, daemon=True).start()
            table = [(f, min((h - f for h in list(heard) if h >= f - 0.05), default=None)) for f in shown]
            with open(LAGFILE + ".tmp", "w") as f:
                json.dump([(t, l * 1000 - own_ms[0]) for t, l in table if l is not None and l < 0.9], f)
            os.replace(LAGFILE + ".tmp", LAGFILE)
        left = t0 + (i + 1) / 100 - time.time()
        if left > 0:
            time.sleep(left)


def rises(t, on):
    return [t[i] for i in range(1, len(t)) if on[i] and not on[i - 1]]


def check(clip, limit, raw):
    probe = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "stream=codec_type,start_time,duration", "-of", "csv=p=0", clip],
                           capture_output=True, text=True).stdout
    starts = {l.split(",")[0]: float(l.split(",")[1]) for l in probe.split() if "N/A" not in l.split(",")[1]}
    v = subprocess.run(["ffmpeg", "-v", "info", "-copyts", "-i", clip, "-map", "0:v:0", "-vf", "scale=16:16,format=gray,showinfo",
                        "-fps_mode", "passthrough", "-f", "rawvideo", "-"], capture_output=True)
    pts = np.array([float(x) for x in re.findall(rb"pts_time:\s*([-\d.]+)", v.stderr)])
    luma = np.frombuffer(v.stdout, np.uint8).reshape(-1, 256).mean(axis=1)
    k = min(len(pts), len(luma))
    flashes = rises(pts[:k], luma[:k] > 128)
    a = subprocess.run(["ffmpeg", "-v", "error", "-i", clip, "-map", "0:a:0", "-ac", "1", "-ar", str(RATE), "-f", "s16le", "-"],
                       capture_output=True).stdout
    s = np.abs(np.frombuffer(a, np.int16).astype(float))
    b = RATE // 500  # 2-ms-Stücke
    env = s[:len(s) // b * b].reshape(-1, b).max(axis=1)
    at = np.arange(len(env)) * b / RATE + starts.get("audio", 0)
    beeps, prev = [], -9
    for x in rises(at, env > 2000):
        if x - prev > 0.3:
            beeps.append(x)
        prev = x
    shift = starts.get("video", 0) - starts.get("audio", 0) if raw else 0
    diffs, used = [], []
    for f in flashes:
        near = min(beeps, key=lambda x: abs(x - f), default=None)
        if near is not None and abs(near - f) < 0.45 + abs(shift):
            diffs.append((near - f + shift) * 1000)
            used.append(f)
    if len(diffs) < 3:
        print(f"FAIL avsync: only {len(diffs)} pairs ({len(flashes)} flashes, {len(beeps)} beeps)")
        return 1
    # So spät kommt jeder Piep schon aus dem Prüfstand (unter Last ändert sich das laufend). Welcher Blitz im Clip welcher
    # im Protokoll ist, verraten die unregelmäßigen Abstände.
    own = np.zeros(len(diffs))
    if os.path.exists(LAGFILE):
        log = np.array(json.load(open(LAGFILE)))
        best = None
        for s in range(len(log)):
            at = np.array(used) - used[0] + log[s, 0]
            i = np.abs(log[:, 0][None, :] - at[:, None]).argmin(axis=1)
            gap = np.abs(log[i, 0] - at)
            hit = gap < 0.15
            if best is None or hit.sum() > best[0]:
                best = (hit.sum(), np.where(hit, log[i, 1], np.nan))
        if best is None or best[0] < max(3, len(used) * 0.6):
            print(f"FAIL avsync: own delay of the test rig unknown ({0 if best is None else best[0]} of {len(used)} flashes matched)")
            return 1
        own = np.where(np.isnan(best[1]), np.nanmedian(best[1]), best[1])  # die letzten Blitze stehen evtl. noch nicht drin
    diffs = np.array(diffs) - own
    own = float(np.median(own))
    if os.environ.get("AVSYNC_DEBUG"):
        print("     pairs (ms):", " ".join(f"{d:+.0f}" for d in diffs))
    worst, med = float(np.abs(diffs).max()), float(np.median(diffs))
    ok = worst <= limit
    fps = k / (pts[k - 1] - pts[0]) if k > 1 else 0
    print(f"{'PASS' if ok else 'FAIL'} avsync{' (start times ignored)' if raw else ''}: sound {med:+.0f} ms after picture (median), worst {worst:.0f} ms, "
          f"spread {np.ptp(diffs):.0f} ms, {len(diffs)} pairs, {fps:.0f} fps, test rig {own:.0f} ms, start video {starts.get('video', 0):.3f} audio {starts.get('audio', 0):.3f}")
    return 0 if ok else 1


if sys.argv[1] == "play":
    play(float(sys.argv[2]))
else:
    args = [x for x in sys.argv[2:] if x != "--raw"]
    sys.exit(check(args[0], float(args[1]) if len(args) > 1 else 80, "--raw" in sys.argv))
