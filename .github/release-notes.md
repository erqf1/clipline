**Clippen unter Linux geht wieder, und Clipline läuft jetzt auch auf schwachen PCs.**

- **Linux mit ffmpeg 9** (z. B. Arch, Fedora): Die Aufnahme brach sofort ab, Clips fehlten oder hatten keinen Ton. Repariert. Lehnt ein neueres ffmpeg eine Einstellung ab, nimmt Clipline ohne sie weiter auf.
- **Linux mit Ton:** Mit ffmpeg 7 und neuer kamen mit Systemton nur etwa 25 statt 60 Bilder pro Sekunde in den Clip. Behoben. Liefert die Tonquelle gar nichts, nimmt Clipline ohne Ton weiter auf, statt endlos neu zu starten.
- **KDE Plasma (Wayland):** F9 lässt sich wieder als Clip-Taste setzen, auch nach einem Tastenwechsel.
- **75, 90 und 100 fps** und die echte Rate des Bildschirms sind wählbar.
- **Grafikkarte wird vorher getestet:** Clipline nimmt nur einen Encoder, der eine kurze Probe wirklich schafft. Neu: Media Foundation (Windows, auch ältere Intel- und AMD-Grafik) und VA-API (Linux, Intel/AMD). Klappt keiner, nimmt der Prozessor auf.
- **Neue Leistungsstufe „Sparsam“** für schwache PCs und Laptops mit integrierter Grafik: höchstens 720p mit 30 fps und wenig Bitrate. Clipline schlägt sie vor, wenn der PC zu langsam ist. Dazu wählbar: Encoder Automatisch, Grafikkarte oder Prozessor (Einstellungen, Clip-Tasten).
- **Kommt die Aufnahme nicht hinterher, sagt Clipline das jetzt** (Meldung und Anzeige in der Clip-Liste), statt still ruckelnde Clips zu speichern.

Linux-Fixes aus dem Fork Linclip von DerGamer1313, danke.

Alles Neue: https://mert.win/clip/changelog.html
