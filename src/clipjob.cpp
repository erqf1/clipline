#include "clipjob.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <algorithm>
#include <vector>
#include "config.h"
#include "i18n.h"
#include "platform.h"
#include "recproc.h"

bool runQuietly(const QStringList& args, const QList<QByteArray>& feed, int timeoutMs, QByteArray* out, QString* err,
                const std::function<bool(const QByteArray&)>& progress, bool background) {
    QProcess p;
    if (background) applyPriority(p, ProcPriority::Background);
    p.start(ffmpegPath(), withoutRejected(args));
    if (!p.waitForStarted(20000)) {
        if (err) *err = p.errorString();
        return false;
    }
    QElapsedTimer t;
    t.start();
    bool stopped = false;
    auto pump = [&] {
        const QByteArray o = p.readAllStandardOutput();
        if (progress && !o.isEmpty() && !progress(o)) stopped = true;
        if (out) *out += o;
        if (err) *err = (*err + QString::fromUtf8(p.readAllStandardError())).right(8000);
    };
    // Stück für Stück nachlegen: Qt soll nicht den ganzen Clip ein zweites Mal im Speicher halten
    for (const QByteArray& part : feed) {
        for (qsizetype i = 0; i < part.size() && p.state() == QProcess::Running && !stopped; i += 1 << 20) {
            p.write(part.constData() + i, std::min<qsizetype>(1 << 20, part.size() - i));
            while (p.bytesToWrite() > (1 << 20) && p.state() == QProcess::Running && t.elapsed() < timeoutMs && !stopped) {
                p.waitForBytesWritten(200);
                pump();
            }
        }
        if (t.elapsed() >= timeoutMs) break;
    }
    if (!feed.isEmpty())
        while (p.bytesToWrite() > 0 && p.state() == QProcess::Running && t.elapsed() < timeoutMs) p.waitForBytesWritten(200);
    p.closeWriteChannel();
    while (p.state() != QProcess::NotRunning && t.elapsed() < timeoutMs && !stopped) {
        p.waitForFinished(100);
        pump();
    }
    const bool finished = p.state() == QProcess::NotRunning;
    if (!finished) {
        p.kill();
        p.waitForFinished(2000);
    }
    pump();
    if (err) *err = err->trimmed();
    return finished && !stopped && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

// Was einem gespeicherten Clip fehlt, leer = vollständig. framecrc listet jedes Videopaket mit Zeitstempel:
// "#tb 0: 1/15360", dann "0, dts, pts, duration, size, hash".
static QString clipProblem(bool ok, const QByteArray& crc, const QString& info, int secs, bool wantAudio) {
    double tb = 0;
    std::vector<qint64> pts;
    qint64 lastDur = 0;
    for (const QByteArray& line : crc.split('\n')) {
        if (line.startsWith("#tb 0:")) {
            const QList<QByteArray> f = line.mid(6).trimmed().split('/');
            if (f.size() == 2 && f[1].toLongLong() > 0) tb = f[0].toDouble() / f[1].toDouble();
        } else if (!line.startsWith('#')) {
            const QList<QByteArray> f = line.split(',');
            if (f.size() >= 4) {
                pts.push_back(f[2].trimmed().toLongLong());
                lastDur = f[3].trimmed().toLongLong();
            }
        }
    }
    if (!ok || pts.empty() || tb <= 0) return L("The clip has no picture.");
    // Zeit mit Bild: Abstände bis 0,5 s zählen, größere Lücken (eingefrorenes/fehlendes Bild) nicht
    std::sort(pts.begin(), pts.end());
    double covered = lastDur * tb;
    for (size_t i = 1; i < pts.size(); ++i) covered += std::min(0.5, (pts[i] - pts[i - 1]) * tb);
    QStringList problems;
    if (covered < secs - 1.5)
        problems << L("Only %1 of %2 were recorded.").arg(fmtDuration(std::max(0, int(covered))), fmtDuration(secs));
    if (wantAudio && !info.contains("Audio:")) problems << L("The clip has no sound.");
    return problems.join(' ');
}

ClipJob::Result ClipJob::run() const {
    // Lange Clips auf langsamen PCs dürfen dauern (vorher war immer nach 3 Minuten Schluss)
    const int timeout = std::max(180, secs * 8) * 1000;
    // Erst fertig umbenennen: Die Galerie (und Cloud-Ordner) sollen keine halben Dateien sehen
    const QString part = out + ".part";
    const QStringList in = {"-f", "mpegts", "-probesize", "32M", "-i", "pipe:0"};
    const QStringList audio = joined ? QStringList{"-af", "aresample=async=1:min_hard_comp=0.01", "-c:a", "aac", "-b:a", "160k"} : QStringList{"-c:a", "copy"};
    const QStringList end = {"-avoid_negative_ts", "make_zero", "-movflags", "+faststart", "-f", "mp4", part};
    auto good = [&part] { return QFileInfo(part).size() > 1024; };
    QString err;
    bool ok = false;
    if (!video.isEmpty()) {
        QStringList a = QStringList{"-hide_banner", "-loglevel", "error", "-y"} + before + in + QStringList{"-map", "0:v:0", "-map", "0:a?"};
        if (skip > 0.02) a << "-ss" << QString::number(skip, 'f', 3);
        ok = runQuietly(a + video + audio + end, data, timeout, nullptr, &err) && good();
        if (!ok) appLog("save: converting failed, keeping the recorded quality: " + err.right(200).simplified());
    }
    // Umpacken kostet kaum Rechenzeit: normaler Vorrang, sonst dauert es auf einem ausgelasteten PC ewig
    // Nur umpacken - auch dann, wenn das Umrechnen schiefging (z. B. Encoder belegt): lieber in Aufnahmequalität
    // speichern als gar nicht
    if (!ok && canCopy) {
        QFile::remove(part);
        ok = runQuietly(QStringList{"-hide_banner", "-loglevel", "error", "-y"} + in +
                            QStringList{"-map", "0:v:0", "-map", "0:a?", "-c:v", "copy"} + audio + end,
                        data, timeout, nullptr, &err, {}, joined) && good();
    }
    if (!ok) {
        QFile::remove(part);  // keine leere/kaputte Datei im Clip-Ordner liegen lassen
        return {false, err.isEmpty() ? L("Could not save the clip.") : err};
    }
    // Gespeicherten Clip nachprüfen: Bild über die ganze Länge, keine Lücken, Ton falls eingestellt
    QByteArray crc;
    QString info;
    const bool readable = runQuietly({"-hide_banner", "-nostats", "-i", part, "-map", "0:v:0", "-c", "copy", "-f", "framecrc", "-"}, {},
                                     timeout, &crc, &info, {}, false);
    if (!QFile::rename(part, out)) {
        QFile::remove(part);
        return {false, L("Could not save the clip.")};
    }
    return {true, clipProblem(readable, crc, info, secs, wantAudio)};
}
