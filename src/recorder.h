#pragma once
#include <QElapsedTimer>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <deque>
#include <functional>
#include <memory>
#include "config.h"
#include "clipjob.h"
#include "platform.h"
#include "recproc.h"

class WaylandCapture;

// Nimmt dauerhaft per ffmpeg auf und hält die letzten Sekunden als MPEG-TS im Arbeitsspeicher.
// Beim Speichern wird der Pufferausschnitt ohne Neukodierung in eine MP4 umgepackt.
// Zeit: Bild und Ton tragen Zeitstempel EINER Uhr (Sekunden seit clockBase_). Der Nullpunkt bleibt über Neustarts der
// Aufnahme gleich, deshalb passt auch ein Puffer aus mehreren Aufnahme-Abschnitten zusammen.
class Recorder : public QObject {
    Q_OBJECT
public:
    explicit Recorder(QObject* parent = nullptr);
    ~Recorder() override;

    void setConfig(const Config& c);  // Aufnahme-Einstellungen (Config::recordingConfig); startet bei Änderungen neu
    void setMicMuted(bool muted);
    bool micMuted() const { return micMuted_; }
    void start();
    void stop();
    bool wanted() const { return wanted_; }
    bool running() const { return proc_ && proc_->running() && gotData_; }
    double bufferedSeconds() const;
    qint64 bufferedBytes() const { return total_ - (chunks_.empty() ? total_ : chunks_.front().off); }
    QString encoder() const { return encoder_; }
    int stallRestarts() const { return stallRestarts_; }
    double avGap() const;  // Versatz Bild/Ton im Puffer in Sekunden (positiv = Bild voraus), 0 = unbekannt
    // Letzte b.seconds speichern; hat der Knopf weniger Auflösung/Bildrate/Qualität als die Aufnahme, wird umgerechnet
    void saveClip(const ClipButton& b);

    // Was dieser PC kann: Hardware-Encoder, die einen echten Probe-Encode bestanden haben (in der Reihenfolge, in der
    // sie probiert werden), und wie viele 1080p-Bilder pro Sekunde der Prozessor mit x264 schafft. Wird pro ffmpeg
    // zwischengespeichert; der erste Aufruf dauert ein paar Sekunden.
    struct PcCheck {
        QStringList hardware;  // z. B. {"h264_qsv", "h264_mf"}
        double cpuFps = 0;     // x264 "superfast", 1920x1080
        QMap<QString, int> gpu;  // Windows: wie viel je Encoder auf der Grafikkarte bleiben kann (siehe gpuMode_)
        int threads = 0;       // logische Prozessorkerne
    };
    static PcCheck pcCheck(bool forceRecheck = false);
    static bool pcCheckCached();  // pcCheck() käme sofort zurück
    // Reicht der Prozessor für diese Aufnahme, falls keine Grafikkarte kodiert? (Grundlage für "Sparsam empfohlen")
    static bool weakFor(const PcCheck& pc, const Config& rec, QSize native);
    // Encoder in der Reihenfolge, in der sie probiert werden; der letzte ist immer libx264
    static QStringList encoderChain(const QString& mode, bool forceRecheck = false);
    static QString detectEncoder(bool forceRecheck = false) { return encoderChain("auto", forceRecheck).value(0); }
    static QString encoderName(const QString& enc);  // für Anzeige und Protokoll
    // Encoder-Optionen für eine Bitrate (live = Aufnahme mit geringer Verzögerung, sonst Umrechnen eines Clips;
    // fast = libx264 "ultrafast" für schwache Prozessoren)
    static QStringList encoderArgs(const QString& enc, qint64 bitrate, bool live, bool fast = false);
    static QStringList hwDeviceArgs(const QString& enc);  // globale Optionen vor den Eingängen (VA-API-Gerät)
    static QString pixelFilter(const QString& enc);       // Pixelformat (+ Hochladen) am Ende der Videofilter
    double measuredFps() const { return measuredFps_; }   // zuletzt gemessene Bildrate, 0 = noch keine
    bool tooSlow() const { return slowWindows_ > 0; }     // kommt gerade nicht hinterher
    int targetFps() const { return cfg_.fps; }

signals:
    void stateChanged();
    // ok = Datei liegt im Clip-Ordner; error ist dann leer (vollständig) oder sagt, was dem Clip fehlt
    void clipSaved(const QString& path, bool ok, const QString& error);
    void warning(const QString& text);
    void waylandTokenChanged(const QString& token);  // Linux/Wayland: gemerkte Bildschirmfreigabe

private:
    struct Segment {      // Abschnitt aus einem ffmpeg-Lauf
        qint64 off;       // erstes Byte
        QString format;   // gleiches Format = Abschnitte lassen sich ohne Umrechnen verbinden
        QByteArray psi;   // PAT + PMT dieses Laufs (stehen vor jedem Ausschnitt, der daraus beginnt)
    };
    struct Key {          // Keyframe: nur hier kann ein Clip anfangen
        qint64 off, pts;
    };
    struct Chunk {
        qint64 t;    // Ankunftszeit in ms
        qint64 off;  // Byte-Position im Stream
        QByteArray data;
    };
    QStringList buildArgs(bool withAudio);
    void launch();
    void onOutput(const QByteArray& data, qint64 now);
    void onFinished(int code);
    void scanVideo(const QByteArray& data, qint64 now);
    void checkStall();
    void dropBuffer();
    void trimBuffer(qint64 now);
    void relaunch();  // neue Einstellungen übernehmen, der Puffer bleibt
    void doSave(const ClipButton& button, qint64 pressPts);
    QString streamFormat() const;
    qint64 ptsNow() const;  // Jetzt auf der Zeitachse der Aufnahme (90 kHz, 33 Bit)
    bool captureChanged(const Config& a, const Config& b) const;
    bool fallBack(const QString& err);
    bool adaptToFfmpeg(const QString& err);  // neues ffmpeg lehnt eine Option/einen Filter ab -> ohne weiter
    bool checkFrameRate(qint64 now);  // true = hat die Aufnahme neu gestartet  // echte Bildrate messen, ins Protokoll, bei viel zu wenig einmal warnen  // Aufnahme startet nicht: einfachere Aufnahmeart / Software-Encoder probieren
    MicTuning tuning() const;
    bool startWayland();  // false = Portal-Dialog läuft noch / nicht möglich
    void applyTuning();

    Config cfg_;
    QString encoder_;
    QStringList chain_;        // Encoder, die noch probiert werden können (encoder_ zuerst)
    bool x264Fast_ = false;    // libx264 kam nicht hinterher: "ultrafast" bis zum Beenden
    double measuredFps_ = 0;
    RecProcess* proc_ = nullptr;
    WaylandCapture* wayland_ = nullptr;
    QSize waylandOut_;                 // Bildgröße, die GStreamer liefert
    QSize native_ = QSize(1920, 1080); // Bildschirmgröße der laufenden Aufnahme
    std::unique_ptr<SystemAudioPipe> sysAudio_;
    std::deque<Chunk> chunks_;
    std::deque<Segment> segs_;
    std::deque<Key> keys_;
    double clockBase_ = 0;   // Systemzeit des Zeit-Nullpunkts in Sekunden, 0 = noch keiner
    QSet<QString> saving_;   // Clips, die gerade geschrieben werden
    int gpuMode_ = 0;       // Windows: 2 = Bild bleibt auf der Grafikkarte, 1 = nur Verkleinern dort, 0 = alles im Prozessor
    bool preparing_ = false; // PC-Prüfung läuft im Hintergrund, danach geht es los
    qint64 total_ = 0;
    QElapsedTimer clock_, runTime_;
    QTimer retry_, watchdog_;
    bool wanted_ = false, audioOk_ = true, gotData_ = false, micMuted_ = false;
    int fails_ = 0, stallRestarts_ = 0;
    int noFrameStarts_ = 0;   // Starts hintereinander, die nie ein Bild geliefert haben
    // Echte Bildrate im Puffer: Bilder seit fpsSince_ (clock_-Zeit), wie oft hintereinander zu niedrig, schon gewarnt
    int fpsFrames_ = 0, slowWindows_ = 0;
    qint64 fpsSince_ = -1, lastFpsLog_ = -1;
    bool warnedSlow_ = false;
    bool ddaClock_ = true;    // Windows: Bild von ddagrab an der Systemuhr festmachen
    bool forceGdi_ = false;   // Windows: Desktop Duplication geht hier nicht (z. B. Laptop mit zwei Grafikkarten)
    QByteArray errTail_;
    // Wächter: ffmpeg kann weiterlaufen, obwohl keine Bilder mehr kommen (nur noch Ton im Puffer)
    qint64 launchedAt_ = 0, lastVideo_ = -1;   // clock_-Zeit des Starts / des letzten Videobilds
    QByteArray tsCarry_;                      // angefangenes TS-Paket aus dem letzten Lesevorgang
    // Wächter Bild/Ton: letzte PTS (90 kHz) im Strom, Sekunden mit großem Versatz, letzter Neustart deswegen
    qint64 videoPts_ = -1, audioPts_ = -1, lastGapRestart_ = -1;
    int gapSecs_ = 0;
    qint64 wallSkew_ = 0;  // Systemuhr minus clock_ (springt bei Standby)
    void notePes(const uchar* packet, qint64 off, qint64 now);
};
