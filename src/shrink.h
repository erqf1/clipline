#pragma once
#include <QObject>
#include <QString>
#include <atomic>
#include <functional>
#include <memory>

// Clip auf eine Zielgröße verkleinern (Discord: 10 MB ohne Nitro) und in die Zwischenablage legen. Läuft im Hintergrund
// mit niedrigem Vorrang; Auflösung und Bildrate richten sich danach, was in die Größe passt.
class Shrinker : public QObject {
    Q_OBJECT
public:
    explicit Shrinker(QObject* parent = nullptr) : QObject(parent) {}
    ~Shrinker() override { cancel(); }
    bool busy() const { return busy_; }
    int percent() const { return percent_; }
    void start(const QString& path, int megabytes);
    void cancel() { if (cancel_) *cancel_ = true; }

    struct Plan {
        int height = 0, fps = 0;
        qint64 video = 0, audio = 0;  // bit/s
        bool possible = false;
    };
    // Was passt bei dieser Länge in die Größe? (eigene Funktion, damit sie sich testen lässt)
    static Plan plan(double secs, int width, int height, double fps, bool sound, qint64 bytes);
    static QString shrinkFile(const QString& path, int megabytes, const std::function<bool(int)>& progress, QString* error);

signals:
    void progress(int percent);
    void done(const QString& path, const QString& error);  // path leer = gescheitert oder abgebrochen (error leer)

private:
    std::shared_ptr<std::atomic<bool>> cancel_;
    bool busy_ = false;
    int percent_ = 0;
};
void copyFileToClipboard(const QString& path);  // zum Einfügen in Discord, Explorer, …
