#pragma once
#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QStringList>
#include <atomic>
#include <functional>
#include <memory>

class QProcess;
class RecWorker;
class QThread;

// Vorrang von ffmpeg gegenüber Spielen und anderen Programmen
enum class ProcPriority {
    Normal,
    Recording,  // Aufnahme über die Grafikkarte: braucht kaum Rechenzeit, die aber pünktlich
    Background  // Clip umrechnen/prüfen: nur, was das Spiel übrig lässt
};
void applyPriority(QProcess& p, ProcPriority prio);  // vor start()
void boostStarted(const QProcess& p);                // nach start(): Windows 11 darf ffmpeg nicht drosseln (Effizienzmodus)

// Lässt etwas in einem eigenen Thread laufen; beim Beenden wartet waitForWorkers() darauf
void runWorker(std::function<void()> fn);
bool waitForWorkers(int ms);  // false = nach ms läuft noch etwas

// Aufnahme-Prozess in einem eigenen Thread. Vorher las das Fenster-Programm die Daten selbst: War es beschäftigt
// (Galerie, Einstellungen, Clip schreiben), lief die Leitung voll, ffmpeg blieb stehen und die Aufnahme ruckelte.
class RecProcess : public QObject {
    Q_OBJECT
public:
    struct Job {
        QString program;
        QStringList args;
        ProcPriority priority = ProcPriority::Normal;
        QString feeder;  // Linux/Wayland: GStreamer, dessen Ausgabe an ffmpeg geht
        QStringList feederArgs;
        int feederFd = -1;  // PipeWire-Verbindung, wird nach dem Start geschlossen
    };
    RecProcess(const Job& job, const QElapsedTimer& clock, QObject* parent);
    ~RecProcess() override;
    bool running() const { return *alive_; }

signals:
    void output(const QByteArray& data, qint64 ms);  // ms = Ankunft auf der übergebenen Uhr
    void errorText(const QByteArray& text);
    void finished(int code);

private:
    std::shared_ptr<std::atomic<bool>> alive_;
    QThread* thread_;
    RecWorker* worker_;
};
