#!/usr/bin/env python3
# Unruhiges Bild auf dem X-Bildschirm (Xvfb), schwer zu kodieren wie ein Spiel: zufällige Blöcke, die sich
# ständig ändern. Für den Test "schwacher PC". Aufruf: noise.py [sekunden]  (DISPLAY muss gesetzt sein)
import os
import random
import sys
import time

from Xlib import X, display

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 600
d = display.Display()
screen = d.screen()
root = screen.root
w, h = screen.width_in_pixels, screen.height_in_pixels
gc = root.create_gc()
tw, th = 320, 180  # Kachel mit Rauschen, wird an zufällige Stellen kopiert
end = time.time() + secs
while time.time() < end:
    tile = os.urandom(tw * th * 4)
    for _ in range(24):
        x = random.randrange(0, max(1, w - tw))
        y = random.randrange(0, max(1, h - th))
        root.put_image(gc, x, y, tw, th, X.ZPixmap, 24, 0, tile)
    d.flush()
    time.sleep(0.03)
