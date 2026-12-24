#include "shrink.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMimeData>
#include <QPointer>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <algorithm>
#include "clipjob.h"
#include "i18n.h"
#include "platform.h"
#include "recproc.h"

Shrinker::Plan Shrinker::plan(double secs, int w, int h, double fps, bool sound, qint64 bytes) {
    Plan p;
    if (secs <= 0 || w <= 0 || h <= 0) return p;
    const double total = double(bytes) * 8 * 0.96 / secs;  // 4 % für die MP4-Hülle und Schwankungen
    p.audio = !sound ? 0 : total > 1.5e6 ? 128000 : total > 500e3 ? 96000 : 64000;
    p.video = qint64(std::min(total - double(p.audio), 20e6));
    if (p.video < 100000) return p;  // darunter ist auf 240p nichts mehr zu erkennen
    p.possible = true;
    // Lieber weniger Pixel als Klötzchen: die größte Stufe mit genug Bits pro Pixel. 60 fps nur, wenn 720p das hergibt.
    constexpr double kBits = 0.05;
    const double ratio = double(w) / h;
    p.fps = int(std::min(fps, 60.0) + 0.5);
    if (p.fps > 30 && double(p.video) < kBits * 720 * 720 * ratio * p.fps) p.fps = 30;
    p.height = std::min(h, 240);
    for (int c : {1440, 1080, 900, 720, 540, 480, 360, 240})
        if (c <= h && double(p.video) >= kBits * c * c * ratio * p.fps) {
            p.height = c;
            break;
        }
    return p;
}

QString Shrinker::shrinkFile(const QString& path, int megabytes, const std::function<bool(int)>& progress, QString* error) {
    const qint64 limit = qint64(megabytes) * 1000 * 1000;
    if (QFileInfo(path).size() <= limit) return path;  // passt schon
    QString info;
    runQuietly({"-hide_banner", "-i", path}, {}, 30000, nullptr, &info);  // ohne Ausgabe: ffmpeg nennt nur die Daten
    const auto d = QRegularExpression(R"(Duration:\s*(\d+):(\d+):(\d+(?:\.\d+)?))").match(info);
    const auto v = QRegularExpression(R"(Video:.*?\b(\d{2,5})x(\d{2,5})\b)").match(info);
    const auto r = QRegularExpression(R"(([\d.]+) fps)").match(info);
    const double secs = d.captured(1).toInt() * 3600 + d.captured(2).toInt() * 60 + d.captured(3).toDouble();
    Plan p = plan(secs, v.captured(1).toInt(), v.captured(2).toInt(), r.hasMatch() ? r.captured(1).toDouble() : 30, info.contains("Audio:"), limit);
    if (secs <= 0 || !v.hasMatch()) {
        *error = L("Shrinking the clip failed.");
        return {};
    }
    if (!p.possible) {
        *error = L("The clip is too long for %1 MB.").arg(megabytes);
        return {};
    }
    QTemporaryDir dir;
    const QString tmp = dir.filePath("small.mp4"), log = dir.filePath("pass");
    const QString threads = QString::number(std::max(1, QThread::idealThreadCount() / 2));
    for (int attempt = 0; attempt < 3; ++attempt) {
        const QStringList common = {"-hide_banner", "-loglevel", "error", "-nostats", "-progress", "pipe:1", "-y", "-i", path, "-map", "0:v:0",
                                    "-vf", QString("fps=%1,scale=-2:%2:flags=bicubic,format=yuv420p").arg(p.fps).arg(p.height),
                                    "-c:v", "libx264", "-preset", "fast", "-threads", threads, "-b:v", QString::number(p.video),
                                    "-passlogfile", log};
        // Zwei Durchgänge: nur so landet x264 zuverlässig knapp unter der Grenze
        for (int pass = 1; pass <= 2; ++pass) {
            QStringList a = common + QStringList{"-pass", QString::number(pass)};
            if (pass == 1) a << "-an" << "-f" << "null" << "-";
            else {
                a << "-maxrate" << QString::number(p.video * 2) << "-bufsize" << QString::number(p.video * 4);
                if (p.audio) a << "-map" << "0:a:0?" << "-c:a" << "aac" << "-b:a" << QString::number(p.audio);
                a << "-movflags" << "+faststart" << tmp;
            }
            QByteArray line;
            const auto tick = [&](const QByteArray& out) {
                static const QRegularExpression re(R"(out_time_us=(\d+))");
                double at = 0;
                for (auto it = re.globalMatch(QString::fromLatin1(out)); it.hasNext();) at = it.next().captured(1).toDouble() / 1e6;
                const double part = std::clamp(at / secs, 0.0, 1.0);
                return progress(int((pass == 1 ? 0 : 40) + part * (pass == 1 ? 40 : 60)));
            };
            QString err;
            if (!runQuietly(a, {}, std::max(600, int(secs) * 20) * 1000, nullptr, &err, tick)) {
                if (progress(-1)) {  // nicht abgebrochen, sondern gescheitert
                    appLog("shrink: failed: " + err.right(300).simplified());
                    *error = L("Shrinking the clip failed.");
                }
                return {};
            }
        }
        const qint64 size = QFileInfo(tmp).size();
        appLog(QString("shrink: %1 s to %2p @ %3 fps, %4 kbit/s -> %5 MB (limit %6)").arg(secs, 0, 'f', 1).arg(p.height).arg(p.fps)
                   .arg(p.video / 1000).arg(double(size) / 1e6, 0, 'f', 2).arg(megabytes));
        if (size <= limit) break;
        p.video = qint64(double(p.video) * limit / double(size) * 0.97);
        if (attempt == 2) {
            *error = L("Shrinking the clip failed.");
            return {};
        }
    }
    const QFileInfo fi(path);
    const QString base = fi.completeBaseName() + QString(" (%1 MB").arg(megabytes);
    QString out = fi.dir().filePath(base + ").mp4");
    for (int n = 2; QFileInfo::exists(out); ++n) out = fi.dir().filePath(QString("%1, %2).mp4").arg(base).arg(n));
    if (!QFile::rename(tmp, out)) {  // anderes Laufwerk: Qt kopiert dann selbst
        *error = L("Shrinking the clip failed.");
        return {};
    }
    return out;
}

void Shrinker::start(const QString& path, int megabytes) {
    if (busy_) return;
    busy_ = true;
    percent_ = 0;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    emit progress(0);
    QPointer<Shrinker> self(this);
    runWorker([self, path, megabytes, cancel = cancel_] {
        int last = 0;
        QString error;
        const QString out = shrinkFile(path, megabytes, [&](int p) {
            if (p > last) {
                last = p;
                QMetaObject::invokeMethod(qApp, [self, p] {
                    if (!self) return;
                    self->percent_ = p;
                    emit self->progress(p);
                }, Qt::QueuedConnection);
            }
            return !*cancel;
        }, &error);
        QMetaObject::invokeMethod(qApp, [self, out, error] {
            if (!self) return;
            self->busy_ = false;
            if (!out.isEmpty()) copyFileToClipboard(out);
            emit self->done(out, error);
        }, Qt::QueuedConnection);
    });
}

void copyFileToClipboard(const QString& path) {
    auto* m = new QMimeData;
    const QUrl url = QUrl::fromLocalFile(path);
    m->setUrls({url});
#ifdef Q_OS_LINUX
    m->setData("x-special/gnome-copied-files", "copy\n" + url.toEncoded());  // Dateimanager von GNOME
#endif
    QGuiApplication::clipboard()->setMimeData(m);
}
