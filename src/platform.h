#pragma once
#include <QList>
#include <QObject>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QKeyCombination>
#include <memory>

// ---------------------------------------------------------------- Bildschirme
struct Monitor {
    QString id;          // stabile Kennung (Gerätename)
    QString name;        // Anzeige
    QRect rect;          // physische Pixel im virtuellen Desktop
    bool primary = false;
    double refresh = 60;
    int ddaIndex = -1;   // Windows: Index für ddagrab (Desktop Duplication), -1 = gdigrab
    int avIndex = -1;    // macOS: avfoundation-Geräteindex
};
QList<Monitor> listMonitors();
Monitor findMonitor(const QString& id);  // leer/unbekannt = Hauptbildschirm

// ---------------------------------------------------------------- Ton
QStringList listMicrophones();   // ffmpeg-Gerätenamen
bool systemAudioSupported();

struct MicTuning {
    int gateDb = -45;        // Rauschsperre: leiser als das wird stummgeschaltet; <= -80 = aus
    int micVolume = 100;     // Prozent (0..200)
    int systemVolume = 100;  // Prozent (0..200)
    bool denoise = true;     // RNNoise: Tastatur-/Mausklicks und Hintergrundrauschen entfernen
    bool muted = false;      // Mikrofon stumm (Hotkey)
};

// ---------------------------------------------------------------- System
bool setAutostart(bool on);
QString ffmpegPath();
// Seit wann hat niemand Maus oder Tastatur benutzt? (für automatische Updates; -1 = unbekannt)
int userIdleSeconds();
void revealInFolder(const QString& path);
void playSaveSound();   // Clip ist gespeichert
void playErrorSound();  // Speichern ist gescheitert (Hinweise sieht man im Vollbild-Spiel oft nicht)
// Linux: Hinweis über den Benachrichtigungsdienst des Desktops (auch ohne Tray, z. B. Hyprland); false = nicht möglich
bool desktopNotify(const QString& title, const QString& text, int ms, bool warning);
// Mikrofon-Test: einige Sekunden aufnehmen (mit derselben Filterkette wie im Clip) und als WAV speichern
bool recordMicTest(const QString& mic, double seconds, const MicTuning& tuning, const QString& wavOut, QString* error);
void playWavFile(const QString& path);
// Linux: App-ID für Desktop-Datei, Wayland und Portale (Portale verlangen eine ID mit Punkt)
inline constexpr const char* kLinuxAppId = "win.mert.Clipline";

// ---------------------------------------------------------------- Protokoll
// Kurzes Protokoll (Aufnahme-Neustarts, Tasten, Fehler) zum Nachsehen, wenn etwas nicht klappt.
// Liegt im App-Datenordner (Linux: ~/.local/share/WSoftware/Clipline/clipline.log), wird bei 512 KB rotiert.
void appLog(const QString& line);
QString appLogPath();

// ---------------------------------------------------------------- Globaler Hotkey
// Eine Taste löst auch aus, wenn dabei zusätzlich Strg/Alt/Shift gedrückt ist (F9 geht auch mit Shift+F9),
// außer diese Kombination gehört zu einer anderen Clipline-Taste. Die Liste setzt der Controller vor dem Eintragen.
void setReservedHotkeys(const QStringList& exact);
QList<Qt::KeyboardModifiers> tolerantModifiers(const QKeyCombination& kc);
// Darf diese Taste allein (ohne Strg/Alt/Shift) eine Clip-Taste sein? Enter, Buchstaben usw. nicht - die
// könnte man sonst nirgends mehr tippen
bool keyAllowedAlone(int key, bool keypad);

class GlobalHotkey : public QObject {
    Q_OBJECT
public:
    explicit GlobalHotkey(QObject* parent = nullptr);
    ~GlobalHotkey() override;
    bool set(const QString& sequence);  // false = belegt oder nicht unterstützt
    void clear();
    static bool supported();
    void setDescription(const QString& text) { description_ = text; }  // Wayland-Portal zeigt das beim Einrichten

signals:
    void activated();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    QString description_;
};

// ---------------------------------------------------------------- Ton-Mischer (nur Windows: WASAPI)
// Systemton (Loopback) und Mikrofon werden hier gemischt und als EIN Datenstrom (f32le, 48 kHz, Stereo)
// über eine Named Pipe an ffmpeg gegeben. Jede weitere Echtzeit-Tonquelle, die ffmpeg selbst einliest,
// bremst die Bildschirmaufnahme stark aus (bis auf ~1 Bild pro Sekunde).


class SystemAudioPipe {
public:
    SystemAudioPipe();
    ~SystemAudioPipe();
    // false = weder Systemton noch Mikrofon verfügbar
    bool prepare(bool systemSound, const QString& mic, const MicTuning& tuning);
    void setTuning(const MicTuning& tuning);  // wirkt sofort, ohne die Aufnahme neu zu starten
    QString pipePath() const;
    static QString ffmpegFormat() { return "f32le"; }
    static int rate() { return 48000; }
    static int channels() { return 2; }
    // Nullpunkt der Ton-Zeitachse = jetzt. Kommt ffmpeg erst später dazu (langsamer PC), beginnt der Ton mit Stille bis
    // dahin - so weiß die Aufnahme genau, zu welchem Zeitpunkt jedes Sample gehört. Rückgabe: Systemzeit in Sekunden.
    double start();
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

// Live-Pegel eines Mikrofons (für die Empfindlichkeits-Einstellung)
class MicLevelMeter {
public:
    MicLevelMeter();
    ~MicLevelMeter();
    bool start(const QString& mic);  // false = nicht unterstützt / Gerät fehlt
    void setDenoise(bool on);        // Pegel nach der Klick-/Rauschunterdrückung anzeigen
    void stop();
    float levelDb() const;           // -90 .. 0

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
bool micMeterSupported();
// Entwickler-Test: rohe Stereo-float-Datei (48 kHz) durch die Mikrofon-Kette schicken
bool processMicFile(const QString& inRaw, const QString& outRaw, const MicTuning& tuning);
