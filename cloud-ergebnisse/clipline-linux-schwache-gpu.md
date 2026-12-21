```
ERGEBNIS CLOUD-SESSION clipline-linux-schwache-gpu

1. AUFGABE UND STATUS
Clipline unter Linux wieder zuverlässig clippen lassen (Linux-Fixes aus dem Fork Linclip übernehmen und eigene Ursachen
beheben) und auf schwachen PCs mit integrierter Grafik nutzbar machen, als Version 1.11.0.
Status: fertig bis auf das Release. Code, Tests und Doku liegen auf dem Branch, PR nach main ist offen. Das Tag v1.11.0
habe ich NICHT gesetzt (Begründung unter 6).

2. BRANCH, COMMITS, PR, RELEASE, CI
- Branch: claude/blissful-fermat-z1a8vx (Basis main 669ea79 = v1.10.1)
- Commits:
  1c8f8ed Linux-Fixes aus dem Fork Linclip übernehmen (Co-authored-by DerGamer1313)
  3b27b32 Encoder-Kette mit Probe-Encode, Leistungsstufe Sparsam, Meldung bei zu langsamer Aufnahme, Tests
  80fd487 Version 1.11.0, Release-Notizen, Website-Changelog, README, NOTICE
  06f3fde Test schwacher PC: Drossel per nice + Last statt cpulimit
  262528b Linux: Bild nicht mehr vom Ton ausgebremst (ffmpeg 7+), ohne Ton weiter, wenn die Tonquelle nichts liefert
  17f444c Test schwacher PC: XDG-Ordner, Release-Notizen
  + ein Commit mit dieser Datei
- PR: https://github.com/erqf1/clipline/pull/3 (nach main)
- Release: noch keins. Tag v1.11.0 nicht gesetzt. release.yml ohne Version (nur bauen und testen) auf 17f444c lief grün
  (Windows-Build + Selbsttest mit echter Aufnahme + Installer-Test, Linux deb/tar, Arch, macOS Intel/ARM).
- CI "Linux test" auf 17f444c: alle 8 Jobs grün: x11 (current), x11 (v1.7.0), wayland, kde (Arch), settings (ASan),
  siteshots, weak (neu, schwacher PC), arch-ffmpeg (neu, ffmpeg 9.1 mit Ton).

3. WAS GEÄNDERT WURDE
Aus Linclip übernommen (Herkunft in Commit, Code-Kommentaren, NOTICE, README, Release-Notizen und Website-Changelog:
"Linux-Fixes aus dem Fork Linclip von DerGamer1313, danke"):
- ffmpeg 9: -thread_queue_size gibt es nur noch für Ausgaben; vor Eingängen (PulseAudio, Wayland-Rohbilder,
  Windows-Ton-Pipe) brach ffmpeg sofort ab. Wird einmal pro ffmpeg geprüft und dann weggelassen.
- Lehnt ein neueres ffmpeg eine verzichtbare Option oder einen Ton-Filter ab, lernt Clipline das und nimmt ohne sie auf
  (statt Ton abzuschalten oder aufzugeben).
- KDE/Wayland: Tasten bei offenen Einstellungen freigeben, alte eigene Einträge vor dem Binden entfernen (F9 ließ sich
  nach einem Tastenwechsel nicht setzen).
- 75/90/100 fps und die echte Rate des Bildschirms wählbar.
- tools/selftest.sh (unsichtbarer Selbsttest mit simuliertem künftigem ffmpeg).
Nicht übernommen: Umbenennung/Logo, Entfernen des Updaters, Fork-Texte, geänderter Release-Workflow.

Eigene Fixes Linux:
- Zweite Ursache gefunden: ffmpeg 7+ (Scheduler) hält einen Eingang an, der >0,1 s vor dem langsamsten Strom liegt,
  ffmpeg 9 puffert nur 2 Pakete. Der Ton (50-ms-Stücke) kommt immer etwas später an, das Bild wurde auf ~25 statt 60 fps
  gebremst. Fix: Ton-Zeitstempel am Eingang um 0,3 s vorziehen, nach dem Kodieren per Bitstream-Filter setts zurück
  (läuft hinter dem Scheduler). Gemessen in CI mit ffmpeg 9.1: vorher 26 fps, jetzt 60 fps, A/V-Versatz 0,01 s.
- Liefert die Tonquelle gar nichts, schrieb ffmpeg auch kein Bild und Clipline startete endlos neu (auch in 1.10.1).
  Jetzt nach zwei Starts ohne Bild: ohne Ton weiter, mit Hinweis.
- Probe-Encoder-Fehler nicht mehr als Tonfehler werten (Ton wurde fälschlich abgeschaltet).
- VA-API (h264_vaapi) für Intel/AMD unter Linux.

Eigene Änderungen schwache PCs (alle Plattformen):
- Encoder-Kette mit echtem Probe-Encode (1 s 720p30 mit genau den Aufnahme-Optionen), Ergebnis + Grund je Encoder im
  Protokoll. Windows: nvenc, amf, qsv, NEU h264_mf (Media Foundation, hw_encoding=1), dann libx264. Linux: nvenc, NEU
  h264_vaapi, dann libx264. Scheitert ein Encoder später in der echten Aufnahme, geht es zum nächsten der Kette (vorher
  direkt zu libx264). Cache wird mit 1.11 neu aufgebaut (alter Cache hätte libx264 für immer festgehalten).
- Prozessor-Messung (x264, 1080p) beim ersten Start; "schwach" = kein Grafik-Encoder und Prozessor < 1,6x Bedarf,
  oder höchstens 2 Kerne.
- Leistungsstufe "Sparsam": höchstens 720p, 30 fps, Qualität klein (3 statt ~19 Mbit/s, Puffer für 60 s ~27 statt
  ~160 MB), x264 ultrafast.
  Ersteinrichtung wählt sie bei schwachem PC vor; bestehende Nutzer bekommen einmal eine Meldung, in den Einstellungen
  steht der Hinweis mit Knopf "Sparsam verwenden".
- Einstellungen > Clip-Tasten: neue Karte "Leistung" (Normal/Sparsam) und "Encoder" (Automatisch/Grafikkarte/Prozessor),
  darunter "Verwendet: ...". Gleiche Bausteine wie der Rest (card, seg, QComboBox), daher in allen Stilen
  (Automatisch, Windows 11, GNOME, Klassisch, Minimal, Acryl). Texte in allen 12 Sprachen.
- Klare Meldung, wenn die Aufnahme nicht hinterherkommt (< 75 % der Bildrate): erst stellt Clipline x264 selbst auf
  ultrafast, reicht das nicht, kommt eine Meldung mit "Sparsam" als Vorschlag, und die Clip-Liste zeigt
  "Zu langsam: x von y fps" statt "Nimmt auf". Alles im Protokoll.
- Updater unverändert (still, /VERYSILENT). Version 1.11.0. NOTICE neu (auch in Windows-ZIP, tar.gz, Arch-Paket).

4. TESTS
Alle unsichtbar (QT_QPA_PLATFORM=offscreen, Xvfb, CI):
- Neu x11.sh: echter Clip unter X11, ffprobe prüft Videostream, Dauer > 0, fehlerfrei dekodierbar. Lokal 19/19, CI grün.
- Neu arch-ffmpeg (Arch, ffmpeg n9.1, PipeWire-Null-Senke): echter Clip mit Ton, 60 fps, Videostream, Ton (aac),
  A/V-Versatz 0,01 s; dazu simuliertes künftiges ffmpeg (lehnt -thread_queue_size, -draw_mouse, -tune, -wallclock und
  eine aresample-Option ab): Clipline passt sich an, Clip vollständig mit Ton.
- Neu weak.sh (schwacher PC): Clipline auf einem Kern, niedrige Priorität, zwei Last-Prozesse daneben, kein
  Grafik-Encoder, unruhiges Bild. Normal 1080p60: 0,3-1 fps -> PC als schwach erkannt, Sparsam empfohlen, x264 auf
  ultrafast, klare Meldung. Sparsam: 720p-Clip, 9,6 s, 22 fps, dekodiert fehlerfrei. Meldungstexte (Normal/Sparsam)
  zusätzlich mit CLIPLINE_TESTSLOW geprüft.
- tools/selftest.sh im x11-Job, Looktest, Siteshots, Settings-Stresstest mit ASan, KDE, Wayland, alter Build v1.7.0:
  alle grün.
- Windows-Runner (release.yml ohne Version): Build, Selbsttest mit echter Aufnahme, Settings-Stresstest, Installer-Test
  grün. Probe dort: nvenc/amf/qsv/mf scheitern mangels GPU mit klarer Ursache im Protokoll, Aufnahme über GDI + x264.
NICHT getestet:
- Echte Grafik-Encoder: h264_mf und h264_qsv/amf auf echter Intel-/AMD-Grafik, h264_vaapi auf echter Linux-Grafik
  (Runner haben keine GPU). Die Probe verhindert, dass ein nicht funktionierender Encoder genommen wird, aber ob z. B.
  h264_mf auf einer bestimmten iGPU die erzwungenen Keyframes sauber setzt, ist ungeprüft.
- Wayland-Aufnahme selbst (Sway ohne Grafik kann nicht aufnehmen, geprüft wird nur der Tastenweg, wie bisher).
- Ein lokaler Build mit ffmpeg 9 war hier gesperrt; ffmpeg 9.1 lief nur in CI (Arch-Container).

5. SCHWACHER PC: URSACHEN UND WAS DER FREUND TUN SOLL
Ursachen (Code-Analyse + Messungen in CI):
- Hardware-Encoder: Auf älteren Intel-iGPUs öffnet h264_qsv oft nicht (oneVPL), AMF fehlt bei manchen APU-Treibern.
  Dann fiel 1.10.1 sofort auf libx264 "superfast" bei 1080p60 zurück. Media Foundation, das über den Grafiktreiber
  meist trotzdem geht, wurde nie probiert.
- libx264 bei 1080p60 ist für schwache Prozessoren zu viel (gemessen: auf einem belasteten Kern 0,3-1 fps).
- Bildschirmaufnahme: Geht die Desktop Duplication nicht, nimmt Clipline per GDI auf; GDI schafft selbst auf dem
  4-Kern-Runner bei 1024x768 nur ~40 von 60 fps.
- RAM ist eher nicht das Problem (1080p60 ausgewogen, 60 s: Puffer ~160 MB, gesamt ~320 MB; Sparsam: Puffer ~27 MB,
  gesamt ~160 MB). Daher kein Puffer auf der Platte gebaut.
- 1.10.1 hat das still geschluckt: ruckelige oder fehlende Clips, Warnung erst unter 40 % der Bildrate.
Was der Freund tun soll:
1. Clipline 1.11.0 installieren (kommt still per Update, sobald released).
2. Einstellungen > Clip-Tasten > Leistung: "Sparsam" (wird bei schwachem PC schon vorgeschlagen).
3. Encoder: erst "Automatisch", dann "Grafikkarte", dann "Prozessor" ausprobieren; die Zeile "Verwendet: ..." zeigt,
   was läuft. Clip speichern und ansehen.
4. Reicht es nicht: Cliplänge kürzer oder Auflösung 480p.
Wenn es dann noch nicht geht, schicken:
- Protokoll: Windows %LOCALAPPDATA%\WSoftware\Clipline\clipline.log (Linux ~/.local/share/WSoftware/Clipline/clipline.log)
  - wichtig sind die Zeilen "encoders:" (welcher Encoder warum scheiterte, Prozessor-Messung) und "record:" (fps).
- CPU- und Grafikmodell (Windows: Task-Manager > Leistung), Windows-Version, Bildschirmauflösung und Hz.
- Was genau passiert (gar kein Clip, ruckelt, Meldung "kommt nicht hinterher" mit welchen Zahlen).

6. NÄCHSTE SCHRITTE FÜR DIE HAUPT-SESSION
1. PR https://github.com/erqf1/clipline/pull/3 prüfen und nach main mergen.
2. Release wie bisher vom main-Commit: git tag v1.11.0 <merge-commit> && git push origin v1.11.0 (oder release.yml von
   Hand mit Version 1.11.0 auf main starten). Ich habe das bewusst nicht gemacht: Das Update geht still an alle Nutzer,
   die bisherigen Releases kamen von main, und ich darf nur auf meinen Branch pushen.
3. Nach dem Release: website-updates/changelog-1.11.0.html in mert.win/clip/changelog.html übernehmen (oben über 1.10.1).
4. Freund 1.11.0 testen lassen (Punkt 5); sein Protokoll zeigt, ob h264_mf/qsv/amf auf seiner Grafik laufen. Ein
   Feedback auf echter Intel-/AMD-Grafik zu h264_mf (Keyframes, Clip-Anfang) wäre wichtig.
5. Optional: tests/settings.sh setzt nur HOME, auf GitHub-Runnern liest Clipline wegen XDG_CONFIG_HOME dort nicht die
   Test-Einstellungen (Test läuft trotzdem grün, nur mit Standardwerten). Wie in weak.sh XDG_* mitsetzen.
6. Optional: Der Fork weist darauf hin, dass die Pakete den RNNoise-Lizenztext (BSD-3) nicht mitliefern. NOTICE nennt
   RNNoise jetzt, der volle Lizenztext gehört noch in die Pakete.
```
