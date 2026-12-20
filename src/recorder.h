#pragma once
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QTemporaryFile>
#include <QTimer>
#include <deque>
#include <functional>
#include <memory>
#include "config.h"
#include "platform.h"

class WaylandCapture;

// Nimmt dauerhaft per ffmpeg auf und hält die letzten Sekunden als MPEG-TS im Arbeitsspeicher.
// Beim Speichern wird der Pufferausschnitt ohne Neukodierung in eine MP4 umgepackt.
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
    bool running() const { return proc_ && proc_->state() == QProcess::Running && gotData_; }
    double bufferedSeconds() const;
    qint64 bufferedBytes() const { return total_ - (chunks_.empty() ? total_ : chunks_.front().off); }
    QString encoder() const { return encoder_; }
    int stallRestarts() const { return stallRestarts_; }
    double avGap() const;  // Versatz Bild/Ton im Puffer in Sekunden (positiv = Bild voraus), 0 = unbekannt
    // Letzte b.seconds speichern; hat der Knopf weniger Auflösung/Bildrate/Qualität als die Aufnahme, wird umgerechnet
    void saveClip(const ClipButton& b);

    static QString detectEncoder(bool forceRecheck = false);
    // Encoder-Optionen für eine Bitrate (live = Aufnahme mit geringer Verzögerung, sonst Umrechnen eines Clips)
    static QStringList encoderArgs(const QString& enc, qint64 bitrate, bool live);

signals:
    void stateChanged();
    // ok = Datei liegt im Clip-Ordner; error ist dann leer (vollständig) oder sagt, was dem Clip fehlt
    void clipSaved(const QString& path, bool ok, const QString& error);
    void warning(const QString& text);
    void waylandTokenChanged(const QString& token);  // Linux/Wayland: gemerkte Bildschirmfreigabe

private:
    struct Chunk {
        qint64 t;    // Ankunftszeit in ms
        qint64 off;  // Byte-Position im Stream
        QByteArray data;
    };
    QStringList buildArgs(bool withAudio);
    void launch();
    void onOutput();
    void onFinished();
    void scanVideo(const QByteArray& data, qint64 now);
    void checkStall();
    void runFfmpeg(const QStringList& args, std::function<void(bool ok, const QByteArray& out, const QString& err)> done);
    void verifyClip(const QString& out, int secs, bool wantAudio);
    void copyClip(QTemporaryFile* tmp, const QString& out, int secs, bool wantAudio);
    bool captureChanged(const Config& a, const Config& b) const;
    bool fallBack(const QString& err);
    bool adaptToFfmpeg(const QString& err);  // neues ffmpeg lehnt eine Option/einen Filter ab -> ohne weiter
    void checkFrameRate(qint64 now);  // echte Bildrate messen, ins Protokoll, bei viel zu wenig einmal warnen  // Aufnahme startet nicht: einfachere Aufnahmeart / Software-Encoder probieren
    MicTuning tuning() const;
    bool startWayland();  // false = Portal-Dialog läuft noch / nicht möglich
    void applyTuning();

    Config cfg_;
    QString encoder_;
    QProcess* proc_ = nullptr;
    QProcess* gst_ = nullptr;          // Linux/Wayland: GStreamer liefert die Bilder an ffmpeg
    WaylandCapture* wayland_ = nullptr;
    QSize waylandOut_;                 // Bildgröße, die GStreamer liefert
    QSize native_ = QSize(1920, 1080); // Bildschirmgröße der laufenden Aufnahme
    void stopGst();
    std::unique_ptr<SystemAudioPipe> sysAudio_;
    std::deque<Chunk> chunks_;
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
    bool forceGdi_ = false;   // Windows: Desktop Duplication geht hier nicht (z. B. Laptop mit zwei Grafikkarten)
    QByteArray errTail_;
    // Wächter: ffmpeg kann weiterlaufen, obwohl keine Bilder mehr kommen (nur noch Ton im Puffer)
    qint64 launchedAt_ = 0, lastVideo_ = -1;  // clock_-Zeit des Starts / des letzten Videobilds
    QByteArray tsCarry_;                      // angefangenes TS-Paket aus dem letzten Lesevorgang
    // Wächter Bild/Ton: letzte PTS (90 kHz) im Strom, Sekunden mit großem Versatz, letzter Neustart deswegen
    qint64 videoPts_ = -1, audioPts_ = -1, lastGapRestart_ = -1;
    int gapSecs_ = 0;
    qint64 wallSkew_ = 0;  // Systemuhr minus clock_ (springt bei Standby)
    void notePes(const uchar* packet, qint64 now);
};
