#pragma once
#include <QList>
#include <QSize>
#include <QString>

// Ein Clip-Knopf: eigene Taste, Länge, Bildschirm und Grafik. Knopf 1 sind die Hauptfelder in Config (hotkey,
// clipSeconds, monitor, height, fps, quality), weitere stehen in Config::extraButtons.
struct ClipButton {
    QString hotkey;
    int seconds = 30;
    int height = 0;   // 0 = native Auflösung
    int fps = 60;
    int quality = 1;  // 0 = klein, 1 = ausgewogen, 2 = hoch
    QString monitor;  // Bildschirm-ID, leer = Hauptbildschirm
};

// Alle Einstellungen von Clipline, gespeichert per QSettings("WSoftware", "Clipline").
struct Config {
    QString clipsDir;
    int clipSeconds = 60;
    QString monitor;          // Monitor-ID, leer = Hauptbildschirm
    int height = 1080;        // Aufnahmehöhe, 0 = native Auflösung
    int fps = 60;
    int quality = 1;          // 0 = klein, 1 = ausgewogen, 2 = hoch
    bool systemAudio = true;
    QString mic;              // Gerätename, leer = kein Mikrofon
    int micGate = -45;        // Rauschsperre in dB: leiser wird stummgeschaltet, <= -80 = aus
    int micVolume = 100;      // Prozent (0..200)
    int systemVolume = 100;   // Prozent (0..200)
    bool micDenoise = true;   // Tastatur-/Mausklicks und Rauschen aus dem Mikrofon entfernen
    QString hotkey = "F9";
    QString muteHotkey = "Ctrl+Alt+M";  // Mikrofon stumm/an, leer = keiner
    QString accent = "#ff4d6d";
    QString look = "auto";    // Stil: auto (passend zum System), fluent (Windows 11), adwaita (GNOME), classic (bisheriges Aussehen)
    bool minimal = false;     // Stil Minimal statt Standard
    bool acryl = false;       // Stil Acryl (hat Vorrang vor Minimal)
    bool dark = true;
    bool autostart = true;
    bool updateNotify = true; // Benachrichtigung, wenn ein Update bereitsteht
    bool sound = true;
    QString language;         // "", "en", "de"
    QString waylandToken;     // Linux/Wayland: gemerkte Bildschirmfreigabe (kein Portal-Dialog bei jedem Start)
    bool systemKey = false;   // Linux/Wayland: Taste liegt als Befehl "clipline --save" in den Systemeinstellungen
    bool firstRunDone = false;
    // Leistung: "normal" oder "eco" (Sparsam: höchstens 720p mit 30 fps, wenig Bitrate, schnellster Software-Encoder).
    // Für schwache PCs und Laptops mit integrierter Grafik; wird dort vorgeschlagen.
    QString performance = "normal";
    QString encoderMode = "auto";    // "auto" (Grafikkarte, sonst Prozessor), "gpu" (nur Grafikkarte), "cpu" (Prozessor)
    QList<ClipButton> extraButtons;  // Clip-Knopf 2, 3, …

    bool economy() const { return performance == "eco"; }
    ClipButton effective(const ClipButton& b) const;  // was dieser Knopf wirklich bekommt (Sparsam begrenzt)

    static Config load();
    void save() const;
    ClipButton mainButton() const;
    QList<ClipButton> allButtons() const;  // Knopf 1 zuerst
    // Was wirklich aufgenommen wird - pro Bildschirm eine Aufnahme: Auflösung, Bildrate, Qualität und Länge des
    // anspruchsvollsten Knopfs auf diesem Bildschirm. Knöpfe mit weniger werden beim Speichern kleiner gerechnet.
    QStringList recordingMonitors() const;            // Bildschirme, die ein Knopf braucht (Knopf 1 zuerst)
    Config recordingConfig(const QString& monitor) const;
    Config recordingConfig() const { return recordingConfig(recordingMonitors().value(0)); }
    QString buttonMonitor(int i) const;               // aufgelöste Bildschirm-ID von Knopf i (0 = Knopf 1)
    Config withButton(const ClipButton& b) const;  // Länge/Grafik dieses Knopfs (für Schätzungen)
};

QString defaultClipsDir();
QSize captureSize(const Config& c, QSize native);
double videoBitrate(const Config& c, QSize native);      // bit/s
double estimateBufferMB(const Config& c, QSize native);  // Ringpuffer im RAM
double estimateTotalMB(const Config& c, QSize native);   // Puffer + Programm + Encoder
double estimateClipMB(const Config& c, QSize native);  // Dateigröße eines gespeicherten Clips
QString fmtDuration(int seconds);
QString fmtMB(double mb);
