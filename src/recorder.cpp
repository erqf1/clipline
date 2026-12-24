#include "recorder.h"

#include <QDateTime>
#include <algorithm>
#include <cmath>
#include <vector>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <mutex>
#include "i18n.h"
#if defined(Q_OS_LINUX)
#include <QStandardPaths>
#include <unistd.h>
#include "wayland_capture.h"
#endif

static constexpr int kTsPacket = 188;
static constexpr qint64 kStallMs = 6000;        // so lange ohne neues Bild = Aufnahme hängt
static constexpr double kMinPsnr = 28;          // so ähnlich muss das Bild von der Grafikkarte dem normalen sein (dB)
static constexpr qint64 kFirstFrameMs = 12000;  // Anlauf (Encoder, erstes Bild) darf länger dauern

// TS-Paket, mit dem ein neues PES-Paket beginnt: Stream-ID (0xE0..0xEF Video, 0xC0..0xDF Ton) und PTS
// (90 kHz, -1 = keiner); 0 = kein PES-Anfang
static int pesStart(const uchar* p, qint64* pts) {
    *pts = -1;
    if (p[0] != 0x47 || !(p[1] & 0x40)) return 0;  // Sync-Byte, payload_unit_start_indicator
    const int afc = (p[3] >> 4) & 3;
    if (!(afc & 1)) return 0;  // keine Nutzdaten
    const int off = afc & 2 ? 5 + p[4] : 4;
    if (off + 4 > kTsPacket || p[off] != 0 || p[off + 1] != 0 || p[off + 2] != 1) return 0;
    const int sid = p[off + 3];
    if (off + 14 <= kTsPacket && (p[off + 6] & 0xC0) == 0x80 && (p[off + 7] & 0x80)) {
        const uchar* q = p + off + 9;
        *pts = (qint64(q[0] >> 1 & 7) << 30) | (qint64(q[1]) << 22) | (qint64(q[2] >> 1) << 15) | (qint64(q[3]) << 7) | (q[4] >> 1);
    }
    return sid;
}

// Beginnt mit diesem PES-Anfang ein Keyframe? Entweder hat ffmpeg es markiert (random_access_indicator), oder das erste
// Bildstück ist ein IDR (NAL-Typ 5) - AMF markiert seine Keyframes nicht immer.
static bool keyStart(const uchar* p) {
    const int afc = (p[3] >> 4) & 3;
    if ((afc & 2) && p[4] > 0 && (p[5] & 0x40)) return true;
    int i = (afc & 2) ? 5 + p[4] : 4;
    if (i + 9 > kTsPacket) return false;
    i += 9 + p[i + 8];  // PES-Kopf
    for (; i + 3 < kTsPacket; ++i) {
        if (p[i] || p[i + 1] || p[i + 2] != 1) continue;
        const int nal = p[i + 3] & 31;
        if (nal == 5) return true;
        if (nal == 1) return false;
        i += 3;
    }
    return false;
}

// Abstand zweier 33-Bit-PTS in Sekunden (über den Überlauf nach 26,5 h hinweg)
constexpr qint64 kPtsWrap = qint64(1) << 33;
static double ptsGap(qint64 a, qint64 b) {
    qint64 d = (a - b) % kPtsWrap;
    if (d < 0) d += kPtsWrap;
    if (d >= kPtsWrap / 2) d -= kPtsWrap;
    return d / 90000.0;
}

// "-thread_queue_size <n>" vor einem Eingang. Ab ffmpeg 9 gibt es die Option nur noch für Ausgaben, vor einem
// Eingang bricht ffmpeg sofort ab (exit 234, "cannot be applied to input url"). Einmal pro ffmpeg-Datei prüfen und
// die Option dann weglassen. (Aus dem Fork Linclip von DerGamer1313)
static QStringList inputQueue(int packets) {
    static std::mutex m;  // die PC-Prüfung fragt im Hintergrund schon einmal nach
    std::lock_guard<std::mutex> lock(m);
    static QString checkedFor;
    static bool supported = true;
    const QString ff = ffmpegPath();
    if (checkedFor != ff) {
        QProcess p;
        p.start(ff, {"-hide_banner", "-v", "error", "-thread_queue_size", "8", "-f", "lavfi", "-i",
                     "color=c=black:s=16x16:r=1:d=1", "-f", "null", "-"});
        supported = !(p.waitForFinished(10000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() != 0);
        checkedFor = ff;
        if (!supported) appLog("record: this ffmpeg has no input option -thread_queue_size (ffmpeg 9 or newer)");
    }
    if (!supported) return {};
    return {"-thread_queue_size", QString::number(packets)};
}

// Optionen, ohne die die Aufnahme noch funktioniert (Puffer, Feintuning, Mauszeiger, Uhr). Lehnt ein künftiges
// ffmpeg eine davon ab ("Unrecognized option", "cannot be applied to ...", ungültiger Wert), lässt Clipline sie weg,
// statt gar nicht aufzunehmen. Alle nehmen genau einen Wert. Unverzichtbares (Format, Größe, Zeitversatz,
// Keyframes, SPS/PPS) steht bewusst nicht auf der Liste. (Aus dem Fork Linclip von DerGamer1313)
static const QStringList kOptionalOptions = {
    "thread_queue_size", "wallclock", "use_wallclock_as_timestamps", "draw_mouse", "capture_cursor", "muxdelay",
    "max_muxing_queue_size", "probesize", "tune", "preset", "rc", "maxrate", "bufsize", "realtime", "usage", "quality",
    "scenario", "rate_control", "bf"};
static QSet<QString> droppedOptions;  // in dieser Sitzung abgelehnt (nach einem ffmpeg-Update neu gelernt)
static std::mutex droppedMutex;       // die PC-Prüfung lernt evtl. im Hintergrund mit

// Ton-Filter, ohne die es auch geht (Ton-Sync, Rauschunterdrückung, Sperre). Lautstärke und Mischen sind Pflicht.
static const QStringList kOptionalFilters = {"aresample", "afftdn", "agate"};
static QSet<QString> droppedFilterOptions;  // "aresample:min_hard_comp"
static QSet<QString> missingFilters;        // "afftdn"

// "name=a=1:b=2" ohne abgelehnte Optionen; leer, wenn ffmpeg den Filter nicht hat
static QString optionalFilter(const QString& spec) {
    std::lock_guard<std::mutex> lock(droppedMutex);
    const QString name = spec.section('=', 0, 0);
    if (missingFilters.contains(name)) return {};
    if (!spec.contains('=')) return spec;
    QStringList kept;
    for (const QString& kv : spec.section('=', 1).split(':'))
        if (!droppedFilterOptions.contains(name + ":" + kv.section('=', 0, 0))) kept << kv;
    return kept.isEmpty() ? name : name + "=" + kept.join(':');
}

static bool learnRejected(const QString& err);

static QStringList withoutDropped(const QStringList& args) {
    std::lock_guard<std::mutex> lock(droppedMutex);
    if (droppedOptions.isEmpty()) return args;
    QStringList out;
    for (int i = 0; i < args.size(); ++i) {
        if (args[i].startsWith('-') && droppedOptions.contains(args[i].mid(1).section(':', 0, 0)) && i + 1 < args.size()) {
            ++i;  // Option samt Wert überspringen
            continue;
        }
        out << args[i];
    }
    return out;
}

// ffmpeg ist sofort mit einer abgelehnten Option/einem abgelehnten Filter ausgestiegen: merken und ohne sie neu
// starten. true = es gibt etwas wegzulassen. (Aus dem Fork Linclip von DerGamer1313)
bool Recorder::adaptToFfmpeg(const QString& err) { return learnRejected(err); }
QStringList withoutRejected(const QStringList& args) { return withoutDropped(args); }

static bool learnRejected(const QString& err) {
    std::lock_guard<std::mutex> lock(droppedMutex);
    static const QRegularExpression optRe(
        R"(Option (\S+) \([^)]*\) cannot be applied|Unrecognized option '-?([^']+)'|Error setting option (\S+) to value|Failed to set value '[^']*' for option '([^']+)')");
    const auto m = optRe.match(err);
    if (m.hasMatch()) {
        QString opt;
        for (int g = 1; g <= 4 && opt.isEmpty(); ++g) opt = m.captured(g);
        opt = opt.section(':', 0, 0);  // "preset:v" -> "preset"
        if (kOptionalOptions.contains(opt) && !droppedOptions.contains(opt)) {
            droppedOptions.insert(opt);
            appLog(QString("record: this ffmpeg rejects -%1, recording without it").arg(opt));
            return true;
        }
        return false;
    }
    // Filter-Option abgelehnt: nur diese Option weglassen; beim zweiten Mal (oder unbekanntem Filter) den ganzen Filter
    static const QRegularExpression fOptRe(R"(Error applying option '([^']+)' to filter '([^']+)')");
    static const QRegularExpression fMissRe(R"(No such filter: '([^']+)')");
    if (const auto f = fOptRe.match(err); f.hasMatch() && kOptionalFilters.contains(f.captured(2))) {
        const QString key = f.captured(2) + ":" + f.captured(1);
        if (!droppedFilterOptions.contains(key)) {
            droppedFilterOptions.insert(key);
            appLog(QString("record: this ffmpeg rejects %1 option %2, recording without it").arg(f.captured(2), f.captured(1)));
            return true;
        }
        if (!missingFilters.contains(f.captured(2))) {
            missingFilters.insert(f.captured(2));
            appLog(QString("record: this ffmpeg rejects filter %1, recording without it").arg(f.captured(2)));
            return true;
        }
        return false;
    }
    if (const auto f = fMissRe.match(err); f.hasMatch() && kOptionalFilters.contains(f.captured(1)) &&
                                           !missingFilters.contains(f.captured(1))) {
        missingFilters.insert(f.captured(1));
        appLog(QString("record: this ffmpeg rejects filter %1 (not available), recording without it").arg(f.captured(1)));
        return true;
    }
    return false;
}

Recorder::Recorder(QObject* parent) : QObject(parent) {
    clock_.start();
    wallSkew_ = QDateTime::currentMSecsSinceEpoch() - clock_.elapsed();
    retry_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, &Recorder::launch);
    connect(&watchdog_, &QTimer::timeout, this, &Recorder::checkStall);
    watchdog_.start(1000);
}

Recorder::~Recorder() { stop(); }

// ---------------------------------------------------------------- Encoder und Leistung des PCs
// Hardware-Encoder in der Reihenfolge, in der sie probiert werden. Windows: Media Foundation (h264_mf mit
// hw_encoding) läuft über den Grafiktreiber und klappt meist auch auf älteren Intel-/AMD-Chips, auf denen Quick Sync
// (h264_qsv) oder AMF nicht öffnen. Linux: VA-API für Intel/AMD.
static QStringList hardwareCandidates() {
#if defined(Q_OS_WIN)
    return {"h264_nvenc", "h264_amf", "h264_qsv", "h264_mf"};
#elif defined(Q_OS_MAC)
    return {"h264_videotoolbox"};
#else
    return {"h264_nvenc", "h264_vaapi"};
#endif
}

// Linux: erstes Render-Gerät (/dev/dri/renderD128 …), CLIPLINE_VAAPI_DEVICE überschreibt
static QString vaapiDevice() {
    const QString env = qEnvironmentVariable("CLIPLINE_VAAPI_DEVICE");
    if (!env.isEmpty()) return env;
    const QStringList nodes = QDir("/dev/dri").entryList({"renderD*"}, QDir::System, QDir::Name);
    return nodes.isEmpty() ? QString() : "/dev/dri/" + nodes.first();
}

QStringList Recorder::hwDeviceArgs(const QString& enc) {
    if (enc == "h264_vaapi" && !vaapiDevice().isEmpty()) return {"-vaapi_device", vaapiDevice()};
    return {};
}

QString Recorder::pixelFilter(const QString& enc) {
    if (enc == "libx264") return "format=yuv420p";
    if (enc == "h264_vaapi") return "format=nv12,hwupload";
    return "format=nv12";
}

QString Recorder::encoderName(const QString& enc) {
    if (enc == "h264_nvenc") return "NVIDIA NVENC";
    if (enc == "h264_amf") return "AMD AMF";
    if (enc == "h264_qsv") return "Intel Quick Sync";
    if (enc == "h264_mf") return "Media Foundation";
    if (enc == "h264_vaapi") return "VA-API";
    if (enc == "h264_videotoolbox") return "VideoToolbox";
    return "x264";
}

// Ein Encoder zählt erst, wenn er wirklich kodiert: 1 s 720p30 mit genau den Optionen der Aufnahme. Nur "gibt es"
// reicht nicht - auf vielen PCs mit integrierter Grafik ist h264_qsv/h264_amf eingebaut, öffnet aber nicht.
// ffmpeg kurz ausführen; lehnt es eine verzichtbare Option ab, ohne sie wiederholen (wie bei der Aufnahme)
static bool runShort(const QString& ff, const QStringList& args, int ms, bool* finished, QString* err) {
    for (int attempt = 0; attempt < 6; ++attempt) {
        QProcess p;
        p.start(ff, withoutDropped(args));
        *finished = p.waitForFinished(ms);
        if (!*finished) {
            p.kill();
            p.waitForFinished(1000);
        }
        *err = QString::fromUtf8(p.readAllStandardError());
        if (*finished && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0) return true;
        if (!*finished || !learnRejected(*err)) return false;
    }
    return false;
}

static bool probeEncoder(const QString& ff, const QString& enc, QString* why) {
    QStringList args = {"-hide_banner", "-v", "error"};
    args << Recorder::hwDeviceArgs(enc) << "-f" << "lavfi" << "-i" << "testsrc2=s=1280x720:r=30:d=1" << "-vf"
         << Recorder::pixelFilter(enc) << Recorder::encoderArgs(enc, 4000000, true) << "-g" << "30" << "-f" << "null" << "-";
    bool finished = false;
    QString err;
    const bool ok = runShort(ff, args, 20000, &finished, &err);
    if (!ok && why) {
        // Die eigentliche Ursache steht vor den Folgefehlern ("Nothing was written", "Conversion failed")
        QStringList lines;
        for (const QString& l : err.split('\n', Qt::SkipEmptyParts))
            if (!l.contains("Nothing was written") && !l.contains("Conversion failed") && !l.contains("Error while filtering"))
                lines << l.trimmed();
        *why = !finished ? QString("no answer in 20 s") : lines.isEmpty() ? QString("failed") : lines.mid(0, 2).join(" / ");
    }
    return ok;
}

#if defined(Q_OS_WIN)
// Wie viel kann auf der Grafikkarte bleiben? 2 = Bild geht direkt in den Encoder, 1 = Skalieren und Umwandeln dort,
// 0 = nichts. Es zählt nur, was auch das richtige Bild liefert: Das Ergebnis wird mit dem Weg über den Prozessor
// verglichen (PSNR) - manche Treiber melden Erfolg und liefern grüne oder falschfarbige Bilder.
static int probeGpuPath(const QString& ff, const QString& enc, QString* why) {
    const QString src = "testsrc2=s=1280x720:r=30:d=1,gblur=sigma=3,format=bgra";
    QTemporaryDir dir;
    const QString file = dir.filePath("probe.ts");
    for (int mode = enc == "libx264" || enc == "h264_qsv" ? 1 : 2; mode >= 1; --mode) {
        QStringList a = {"-hide_banner", "-v", "error", "-y", "-init_hw_device", "d3d11va=gpu", "-filter_hw_device", "gpu", "-f", "lavfi",
                         "-i", src, "-vf",
                         QString("hwupload,scale_d3d11=width=960:height=540:format=nv12") + (mode == 1 ? ",hwdownload,format=nv12" : "")};
        a << Recorder::encoderArgs(enc, 8000000, true) << "-g" << "30" << "-f" << "mpegts" << file;
        bool finished = false;
        QString err;
        if (!runShort(ff, a, 20000, &finished, &err)) {
            *why = finished ? err.section('\n', 0, 0).trimmed() : "no answer in 20 s";
            continue;
        }
        QProcess p;
        p.start(ff, {"-hide_banner", "-i", file, "-f", "lavfi", "-i", src + ",scale=960:540:flags=bilinear", "-lavfi",
                     "[0:v]format=yuv420p,setpts=N/30/TB[a];[1:v]format=yuv420p,setpts=N/30/TB[b];[a][b]psnr", "-f", "null", "-"});
        p.waitForFinished(20000);
        const auto m = QRegularExpression(R"(PSNR y:([\d.]+|inf) u:([\d.]+|inf) v:([\d.]+|inf))").match(QString::fromUtf8(p.readAllStandardError()));
        const auto db = [&m](int i) { return m.captured(i) == "inf" ? 99.0 : m.captured(i).toDouble(); };
        const double worst = m.hasMatch() ? std::min({db(1), db(2), db(3)}) : 0;
        if (worst >= kMinPsnr) {
            why->clear();
            return mode;
        }
        *why = QString("mode %1 gives a wrong picture, %2 dB").arg(mode).arg(worst, 0, 'f', 1);
    }
    return 0;
}
#endif

// Wie viele 1080p-Bilder pro Sekunde schafft der Prozessor mit x264 ("superfast", wie bei der Aufnahme)?
static double cpuBenchmark(const QString& ff) {
    QStringList args = {"-hide_banner", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=1920x1080:r=60:d=2", "-vf", "format=yuv420p"};
    args << Recorder::encoderArgs("libx264", 10000000, true) << "-f" << "null" << "-";
    bool finished = false;
    QString err;
    runShort(ff, {"-hide_banner", "-v", "error", "-f", "lavfi", "-i", "color=s=64x64:d=0.1", "-f", "null", "-"}, 15000, &finished, &err);
    QElapsedTimer t;  // ffmpeg ist jetzt im Dateicache, gemessen wird nur das Kodieren
    t.start();
    if (!runShort(ff, args, 60000, &finished, &err)) return finished ? 0 : 120.0 / 60.0;  // > 1 min für 2 s Video
    return 120.0 / std::max(0.05, t.elapsed() / 1000.0);
}

bool Recorder::pcCheckCached() {
    QSettings s("WSoftware", "Clipline");
    const QString ff = ffmpegPath();
    const QString key = QString("v3|%1|%2|%3").arg(ff).arg(QFileInfo(ff).lastModified().toSecsSinceEpoch()).arg(QThread::idealThreadCount());
    return s.value("pc/key").toString() == key;
}

Recorder::PcCheck Recorder::pcCheck(bool forceRecheck) {
    static std::mutex m;  // Einstellungsfenster und Aufnahme können gleichzeitig fragen
    std::lock_guard<std::mutex> lock(m);
    QSettings s("WSoftware", "Clipline");
    const QString ff = ffmpegPath();
    PcCheck pc;
    pc.threads = QThread::idealThreadCount();
    // Neu prüfen, wenn sich ffmpeg ändert (Update) - "v3": seit 1.12 mit Grafikkarten-Skalierung
    const QString key = QString("v3|%1|%2|%3").arg(ff).arg(QFileInfo(ff).lastModified().toSecsSinceEpoch()).arg(pc.threads);
    if (!forceRecheck && s.value("pc/key").toString() == key) {
        pc.hardware = s.value("pc/hardware").toStringList();
        pc.cpuFps = s.value("pc/cpuFps").toDouble();
        const QVariantMap g = s.value("pc/gpu").toMap();
        for (auto it = g.begin(); it != g.end(); ++it) pc.gpu[it.key()] = it.value().toInt();
        return pc;
    }
    // Was ffmpeg überhaupt eingebaut hat (spart bei fehlenden Encodern die Probe)
    QString built;
    {
        QProcess p;
        p.start(ff, {"-hide_banner", "-encoders"});
        if (p.waitForFinished(15000)) built = QString::fromUtf8(p.readAllStandardOutput());
    }
    QStringList log;
    for (const QString& enc : hardwareCandidates()) {
        if (!built.isEmpty() && !built.contains(QRegularExpression("\\s" + enc + "\\s"))) {
            log << enc + " not in ffmpeg";
            continue;
        }
        if (enc == "h264_vaapi" && vaapiDevice().isEmpty()) {
            log << enc + " no /dev/dri/renderD*";
            continue;
        }
        QString why;
        if (probeEncoder(ff, enc, &why)) {
            pc.hardware << enc;
            log << enc + " ok";
        } else {
            log << QString("%1 failed (%2)").arg(enc, why.left(160));
        }
    }
#if defined(Q_OS_WIN)
    if (built.isEmpty() || built.contains("h264")) {
        for (const QString& enc : pc.hardware + QStringList{"libx264"}) {
            QString why;
            pc.gpu[enc] = probeGpuPath(ff, enc, &why);
            log << QString("%1 graphics card path %2%3").arg(enc).arg(pc.gpu[enc]).arg(why.isEmpty() ? QString() : " (" + why.left(120) + ")");
            if (pc.gpu[enc] == 0) break;  // Skalieren auf der Grafikkarte geht hier nicht, dann auch bei keinem anderen
        }
    }
#endif
    pc.cpuFps = cpuBenchmark(ff);
    appLog(QString("encoders: %1; processor: %2 threads, x264 about %3 fps at 1080p")
               .arg(log.join(", ")).arg(pc.threads).arg(pc.cpuFps, 0, 'f', 0));
    s.setValue("pc/hardware", pc.hardware);
    s.setValue("pc/cpuFps", pc.cpuFps);
    QVariantMap g;
    for (auto it = pc.gpu.begin(); it != pc.gpu.end(); ++it) g[it.key()] = it.value();
    s.setValue("pc/gpu", g);
    s.setValue("pc/key", key);
    return pc;
}

// Schwach heißt: Keine Grafikkarte kodiert, und der Prozessor schafft die Aufnahme nicht mit genug Reserve (Aufnahme,
// Skalieren und Spiel laufen ja auch noch). Zwei Kerne oder weniger zählen immer als schwach.
bool Recorder::weakFor(const PcCheck& pc, const Config& rec, QSize native) {
    if (!pc.hardware.isEmpty() && rec.encoderMode != "cpu") return false;
    if (pc.threads > 0 && pc.threads <= 2) return true;
    const QSize out = captureSize(rec, native);
    const double need = double(out.width()) * out.height() * rec.fps;  // Pixel pro Sekunde
    const double have = 1920.0 * 1080.0 * pc.cpuFps;
    return pc.cpuFps > 0 && have < 1.6 * need;
}

QStringList Recorder::encoderChain(const QString& mode, bool forceRecheck) {
    const PcCheck pc = pcCheck(forceRecheck);  // auch bei "Prozessor": die Messung entscheidet über "Sparsam empfohlen"
    if (mode == "cpu") return {"libx264"};
    return pc.hardware + QStringList{"libx264"};
}

bool Recorder::captureChanged(const Config& a, const Config& b) const {
    return a.monitor != b.monitor || a.height != b.height || a.fps != b.fps || a.quality != b.quality ||
           a.systemAudio != b.systemAudio || a.mic != b.mic || a.performance != b.performance ||
           a.encoderMode != b.encoderMode;
}

MicTuning Recorder::tuning() const {
    MicTuning t;
    t.gateDb = cfg_.micGate;
    t.micVolume = cfg_.micVolume;
    t.systemVolume = cfg_.systemVolume;
    t.denoise = cfg_.micDenoise;
    t.muted = micMuted_;
    return t;
}

// Lautstärken, Sperre, Unterdrückung, Stumm: unter Windows live im Ton-Mischer (keine Lücke im Puffer),
// sonst stecken sie in den ffmpeg-Filtern -> Aufnahme neu starten
void Recorder::applyTuning() {
#if defined(Q_OS_WIN)
    if (sysAudio_) sysAudio_->setTuning(tuning());
#else
    relaunch();
#endif
}

void Recorder::setConfig(const Config& c) {
    const bool restart = captureChanged(cfg_, c) && wanted_;
    const Config old = cfg_;
    cfg_ = c;
    if (old.encoderMode != c.encoderMode) encoder_.clear();  // Encoder neu wählen
    if (restart) {
        warnedSlow_ = false;  // neue Einstellungen: neu messen, neu melden
        slowWindows_ = 0;
        measuredFps_ = 0;
        audioOk_ = true;
        noFrameStarts_ = 0;
        // Anderer Bildschirm oder andere Tonquellen: alter Puffer passt nicht dazu. Sonst (Auflösung, Bildrate,
        // Qualität, Leistung) lassen sich die letzten Sekunden weiter speichern.
        if (old.monitor != c.monitor || old.systemAudio != c.systemAudio || old.mic != c.mic) dropBuffer();
        relaunch();
    } else if (old.micGate != c.micGate || old.micVolume != c.micVolume || old.systemVolume != c.systemVolume ||
               old.micDenoise != c.micDenoise) {
        applyTuning();
    }
}

void Recorder::setMicMuted(bool muted) {
    if (micMuted_ == muted) return;
    micMuted_ = muted;
    applyTuning();
}

void Recorder::start() {
    wanted_ = true;
    fails_ = 0;
    if (preparing_) return;
    if (!encoder_.isEmpty()) return launch();
    // Encoder-Probe und Prozessor-Messung dauern beim ersten Mal (und nach einem ffmpeg-Update) einige Sekunden, auf
    // langsamen PCs über eine Minute - im Hintergrund, damit Clipline sofort bedienbar ist
    preparing_ = true;
    emit stateChanged();
    QPointer<Recorder> self(this);
    runWorker([self] {
        inputQueue(1);
        const PcCheck pc = pcCheck();
        QMetaObject::invokeMethod(qApp, [self, pc] {
            if (!self) return;
            self->preparing_ = false;
            self->chain_ = (self->cfg_.encoderMode == "cpu" ? QStringList() : pc.hardware) + QStringList{"libx264"};
            self->encoder_ = self->chain_.first();
            self->gpuMode_ = pc.gpu.value(self->encoder_, 0);
            if (self->cfg_.encoderMode == "gpu" && self->encoder_ == "libx264")
                emit self->warning(L("No graphics card encoder works on this PC. Recording uses the processor."));
            if (self->wanted_) self->launch();
        }, Qt::QueuedConnection);
    });
}

void Recorder::relaunch() {
    if (!wanted_) return;
    retry_.stop();
    start();
}

void Recorder::dropBuffer() {
    chunks_.clear();
    segs_.clear();
    keys_.clear();
    clockBase_ = 0;
}

// Alles verwerfen, was älter ist als Cliplänge + Reserve
void Recorder::trimBuffer(qint64 now) {
    const qint64 keepFrom = now - qint64(cfg_.clipSeconds + 6) * 1000;
    while (chunks_.size() > 1 && chunks_[1].t < keepFrom) chunks_.pop_front();
    if (chunks_.empty()) return;
    const qint64 first = chunks_.front().off;
    while (!keys_.empty() && keys_.front().off < first) keys_.pop_front();
    while (segs_.size() > 1 && segs_[1].off <= first) segs_.pop_front();
}

qint64 Recorder::ptsNow() const {
    const double s = QDateTime::currentMSecsSinceEpoch() / 1000.0 - clockBase_;
    return qint64(s * 90000.0) % kPtsWrap;
}

// Was in einer MP4 ohne Umrechnen zusammenpasst: gleicher Encoder, gleiche Größe, gleiche Einstellungen
QString Recorder::streamFormat() const {
    const QSize s = captureSize(cfg_, native_);
    return QString("%1|%2x%3|%4|%5|%6").arg(encoder_).arg(s.width()).arg(s.height()).arg(cfg_.fps).arg(cfg_.quality)
        .arg(cfg_.economy() || x264Fast_);
}

// Linux/Wayland: erst die Bildschirmfreigabe übers Portal (beim ersten Mal mit Dialog), dann GStreamer.
// false = noch nicht so weit (Dialog offen) oder nicht möglich - launch() kommt danach von selbst wieder.
bool Recorder::startWayland() {
#if defined(Q_OS_LINUX)
    if (!WaylandCapture::gstreamerAvailable()) {
        emit warning(L("Recording under Wayland needs GStreamer with the PipeWire plugin. Install it, e.g. "
                       "\"sudo pacman -S gst-plugin-pipewire gst-plugins-base\" or \"sudo apt install "
                       "gstreamer1.0-pipewire gstreamer1.0-tools\", then restart Clipline."));
        return false;
    }
    if (!wayland_) {
        wayland_ = new WaylandCapture(this);
        connect(wayland_, &WaylandCapture::done, this, [this](bool ok, const QString& err) {
            if (!ok) {
                emit warning(L("Clipline can't record the screen:") + " " + err);
                retry_.start(10 * 60 * 1000);  // nicht ständig nachfragen
                return;
            }
            if (wayland_->restoreToken() != cfg_.waylandToken) {
                cfg_.waylandToken = wayland_->restoreToken();
                emit waylandTokenChanged(cfg_.waylandToken);
            }
            fails_ = 0;
            launch();
        });
    }
    if (wayland_->isOpen()) return true;
    if (!wayland_->busy()) wayland_->open(cfg_.waylandToken);
    return false;
#else
    return true;
#endif
}

void Recorder::stop() {
    wanted_ = false;
    retry_.stop();
    delete proc_;  // beendet ffmpeg im Hintergrund
    proc_ = nullptr;
    if (sysAudio_) sysAudio_->stop();
    sysAudio_.reset();
    dropBuffer();
    gotData_ = false;
    emit stateChanged();
}

double Recorder::bufferedSeconds() const {
    if (chunks_.empty()) return 0;
    return std::min<double>(cfg_.clipSeconds, (clock_.elapsed() - chunks_.front().t) / 1000.0);
}

QStringList Recorder::encoderArgs(const QString& enc, qint64 br, bool live, bool fast) {
    const QString b = QString::number(br), maxr = QString::number(br * 3 / 2), buf = QString::number(br * 2);
    if (enc == "h264_nvenc")
        return live ? QStringList{"-c:v", enc, "-preset", "p4", "-tune", "ll", "-rc", "vbr", "-b:v", b, "-maxrate", maxr, "-bufsize", buf}
                    : QStringList{"-c:v", enc, "-preset", "p5", "-rc", "vbr", "-b:v", b, "-maxrate", maxr, "-bufsize", buf};
    if (enc == "h264_amf")
        // "transcoding": nur so hält AMF das Keyframe-Intervall ein (lowlatency setzt nur einen einzigen IDR).
        // "balanced" statt "speed": deutlich weniger Blockbildung, für den Hardware-Encoder kaum Mehrlast
        return {"-c:v", enc, "-usage", "transcoding", "-quality", "balanced", "-rc", "vbr_peak", "-b:v", b,
                "-maxrate", maxr, "-bufsize", buf};
    if (enc == "h264_qsv") return {"-c:v", enc, "-preset", live ? "faster" : "medium", "-b:v", b, "-maxrate", maxr, "-bufsize", buf};
    // Media Foundation: nur der Hardware-Encoder des Grafiktreibers (sonst nimmt Windows evtl. seinen Software-Encoder)
    if (enc == "h264_mf") return {"-c:v", enc, "-hw_encoding", "1", "-b:v", b, "-maxrate", maxr};
    // VA-API (Intel/AMD unter Linux): ohne B-Frames, damit die Aufnahme ohne Verzögerung im Puffer landet
    if (enc == "h264_vaapi")
        return live ? QStringList{"-c:v", enc, "-bf", "0", "-b:v", b, "-maxrate", maxr, "-bufsize", buf}
                    : QStringList{"-c:v", enc, "-b:v", b, "-maxrate", maxr, "-bufsize", buf};
    if (enc == "h264_videotoolbox")
        return live ? QStringList{"-c:v", enc, "-realtime", "1", "-b:v", b, "-maxrate", maxr, "-bufsize", buf}
                    : QStringList{"-c:v", enc, "-b:v", b, "-maxrate", maxr, "-bufsize", buf};
    // Software: "ultrafast" braucht etwa halb so viel Rechenzeit wie "superfast" (Sparsam / Prozessor kommt nicht mit)
    return live ? QStringList{"-c:v", "libx264", "-preset", fast ? "ultrafast" : "superfast", "-tune", "zerolatency", "-b:v", b, "-maxrate", maxr, "-bufsize", buf}
                : QStringList{"-c:v", "libx264", "-preset", "veryfast", "-b:v", b, "-maxrate", maxr, "-bufsize", buf};
}

QStringList Recorder::buildArgs(bool withAudio) {
    const Monitor mon = findMonitor(cfg_.monitor);
    QSize native = mon.rect.isEmpty() ? QSize(1920, 1080) : mon.rect.size();
    QSize out = captureSize(cfg_, native);
    bool inputScaled = false;  // Wayland: GStreamer liefert schon die Zielgröße
    bool onGpu = false;        // Windows: Filter und evtl. Encoder arbeiten auf der Grafikkarte
    const QString fps = QString::number(cfg_.fps);
    // stdin bleibt offen, damit "q" ffmpeg sauber beendet
    QStringList a = {"-hide_banner", "-loglevel", "error"};
    a << hwDeviceArgs(encoder_);  // VA-API: Gerät vor allen Eingängen
    QString vpre;            // Filter vor der Skalierung
    int audioInputs = 0;
    int micInput = -1;  // Eingang mit dem Mikrofon, falls ffmpeg es selbst einliest (macOS/Linux)
    bool audioInVideoInput = false;
    QString audioSync;  // Linux: Filter vor jeder Tonquelle, der den Ton an der gemeinsamen Uhr hält
    // Bild und Ton auf EINER Uhr: Alle Eingänge bekommen Zeitstempel "Sekunden seit clockBase_". Ohne das setzt ffmpeg
    // jeden Eingang einzeln auf 0 - der Ton wird aber erst geöffnet, wenn das Bild schon läuft, und saß dann um genau
    // diese Zeit daneben (je langsamer der PC, desto mehr).
    const double launchSecs = QDateTime::currentMSecsSinceEpoch() / 1000.0 - clockBase_;
    const QString clock = QString::number(clockBase_, 'f', 3);
    // ffmpeg 7+ (Scheduler) hält einen Eingang an, dessen Strom mehr als 0,1 s vor dem langsamsten liegt, und puffert
    // ab ffmpeg 9 nur noch 2 Pakete je Eingang. Der Ton kommt immer etwas später an als das Bild - ffmpeg bremste das
    // Bild dann auf ~25 statt 60 fps. Deshalb tragen die Ton-Eingänge Zeitstempel, die um kAudioLead vorgezogen sind;
    // nach dem Kodieren schiebt der Bitstream-Filter setts sie wieder zurück (der läuft erst nach dem Scheduler).
    constexpr double kAudioLead = 0.3;
    bool audioLead = false;
#if !defined(Q_OS_MAC)
    a << "-copyts";
#endif

#if defined(Q_OS_WIN)
    // Selbsttest: Bild nach N Sekunden enden lassen, der Ton läuft weiter (wie ddagrab nach "Access lost")
    if (const int stall = qEnvironmentVariableIntValue("CLIPLINE_TESTSTALL"); stall > 0 && stallRestarts_ == 0)
        a << "-t" << QString::number(stall);
    if (mon.ddaIndex >= 0 && !forceGdi_) {
        // ddagrab zählt seine Zeit ab dem ersten Bild: einmal an der Systemuhr festmachen, danach zählt seine eigene
        QString grab = QString("ddagrab=output_idx=%1:framerate=%2:draw_mouse=1").arg(mon.ddaIndex).arg(fps);
        if (ddaClock_)
            grab += QString(",setpts='st(0,if(eq(N,0),RTCTIME-%1-PTS*TB*1e6,ld(0)))*0+PTS+ld(0)/1e6/TB'").arg(qint64(clockBase_ * 1e6));
        else a << "-itsoffset" << QString::number(launchSecs, 'f', 3);  // Notlösung: Startzeit nur ungefähr
        a << "-f" << "lavfi" << "-i" << grab;
        if (gpuMode_ >= 1) {
            // Verkleinern und Umwandeln erledigt die Grafikkarte. Vorher ging jedes Bild in voller Größe durch den
            // Prozessor (1080p60: 500 MB/s) - jetzt nur das fertige kleine, bei gpuMode_ 2 gar keins mehr
            vpre = QString("scale_d3d11=width=%1:height=%2:format=nv12").arg(out.width()).arg(out.height());
            if (gpuMode_ == 1) vpre += ",hwdownload,format=nv12";
            inputScaled = onGpu = true;
        } else {
            vpre = "hwdownload,format=bgra,";
        }
    } else {
        a << "-f" << "gdigrab" << "-itsoffset" << "-" + clock << "-framerate" << fps << "-draw_mouse" << "1" << "-offset_x"
          << QString::number(mon.rect.x()) << "-offset_y" << QString::number(mon.rect.y()) << "-video_size"
          << QString("%1x%2").arg(mon.rect.width()).arg(mon.rect.height()) << "-i" << "desktop";
    }
    // Systemton + Mikrofon mischt Clipline selbst: ffmpeg bekommt nur EINE Tonquelle. Zwei getrennte
    // Echtzeit-Quellen (Loopback + DirectShow-Mikrofon) bremsten die Bildschirmaufnahme auf ~1 fps.
    if (withAudio && (cfg_.systemAudio || !cfg_.mic.isEmpty())) {
        sysAudio_ = std::make_unique<SystemAudioPipe>();
        if (sysAudio_->prepare(cfg_.systemAudio, cfg_.mic, tuning())) {
            // Der Ton beginnt genau jetzt, auch wenn ffmpeg ihn erst später öffnet (bis dahin Stille)
            const double t0 = sysAudio_->start() - clockBase_ + kAudioLead;
            audioLead = true;
            a << inputQueue(1024) << "-itsoffset" << QString::number(t0, 'f', 3) << "-f" << SystemAudioPipe::ffmpegFormat() << "-ar"
              << QString::number(SystemAudioPipe::rate()) << "-ac" << QString::number(SystemAudioPipe::channels()) << "-i"
              << sysAudio_->pipePath();
            ++audioInputs;
        } else {
            sysAudio_.reset();
        }
    }
#elif defined(Q_OS_MAC)
    int micIdx = -1;
    if (withAudio && !cfg_.mic.isEmpty()) micIdx = listMicrophones().indexOf(cfg_.mic);
    a << "-f" << "avfoundation" << "-capture_cursor" << "1" << "-framerate" << fps << "-pixel_format" << "nv12"
      << "-i" << QString("%1:%2").arg(std::max(0, mon.avIndex)).arg(micIdx >= 0 ? QString::number(micIdx) : "none");
    if (micIdx >= 0) {
        audioInVideoInput = true;
        micInput = 0;
    }
#else
    // Alle Linux-Quellen liefern Zeitstempel der Systemuhr (x11grab, PulseAudio, die Wayland-Bilder per use_wallclock)
    const QString aclock = QString::number(clockBase_ - kAudioLead, 'f', 3);
    if (wayland_ && wayland_->isOpen()) {
        // Wayland: Rohbilder (NV12, schon in Zielgröße) kommen von GStreamer über stdin
        if (!wayland_->size().isEmpty()) native = wayland_->size();
        out = captureSize(cfg_, native);
        waylandOut_ = out;
        inputScaled = true;
        // Bilder kommen unregelmäßig (nur bei Änderungen, dazu Wiederholungen): feste Bildrate nach der Wanduhr
        vpre = QString("fps=%1,").arg(fps);
        a << inputQueue(16) << "-f" << "rawvideo" << "-pix_fmt" << "nv12" << "-video_size"
          << QString("%1x%2").arg(out.width()).arg(out.height()) << "-framerate" << fps
          << "-use_wallclock_as_timestamps" << "1" << "-itsoffset" << "-" + clock << "-i" << "pipe:0";
    } else {
        const QString display = qEnvironmentVariable("DISPLAY", ":0");
        a << "-f" << "x11grab" << "-framerate" << fps << "-draw_mouse" << "1" << "-video_size"
          << QString("%1x%2").arg(mon.rect.width()).arg(mon.rect.height()) << "-itsoffset" << "-" + clock << "-i"
          << QString("%1+%2,%3").arg(display).arg(mon.rect.x()).arg(mon.rect.y());
    }
    // PulseAudio/PipeWire: Zeitstempel = Systemuhr minus Verzögerung des Tons
    if (withAudio && cfg_.systemAudio) {
        a << inputQueue(1024) << "-f" << "pulse" << "-wallclock" << "1" << "-itsoffset" << "-" + aclock
          << "-i" << "@DEFAULT_MONITOR@";
        ++audioInputs;
        audioLead = true;
    }
    if (withAudio && !cfg_.mic.isEmpty()) {
        a << inputQueue(1024) << "-f" << "pulse" << "-wallclock" << "1" << "-itsoffset" << "-" + aclock
          << "-i" << cfg_.mic;
        micInput = ++audioInputs;
        audioLead = true;
    }
    // Ton lückenlos an seinen Zeitstempeln halten: Aussetzer (Ton-Server übergelaufen, Standby) mit Stille füllen,
    // Überlappungen kürzen - sonst verschiebt sich der Ton gegen das Bild. Beide Tonquellen beginnen beim selben
    // Nullpunkt, damit amix sie richtig übereinanderlegt. Ab 30 ms Abweichung sofort, darunter unhörbar nachziehen (höchstens
    // 0,5 % schneller/langsamer): Der erste Zeitstempel nach dem Öffnen ist oft ungenau, vorher blieb der Ton dann für die
    // ganze Aufnahme bis zu 100 ms daneben.
    audioSync = optionalFilter(QString("aresample=async=240:min_comp=0.005:min_hard_comp=0.03:first_pts=%1").arg(qint64(launchSecs * 48000)));
    if (!audioSync.isEmpty()) audioSync += ",";
#endif

    // Video: skalieren + Pixelformat für den Encoder
    QString vf = vpre;
    if (out != native && !inputScaled) vf += QString("scale=%1:%2:flags=%3,").arg(out.width()).arg(out.height())
                                                 .arg(cfg_.economy() ? "fast_bilinear" : "bicubic");
    if (!onGpu) vf += pixelFilter(encoder_);
    QStringList fc = {QString("[0:v]%1[v]").arg(vf)};
    // macOS/Linux: Mikrofon (Rauschunterdrückung, Sperre, Lautstärke, stumm) und Systemton-Lautstärke als
    // ffmpeg-Filter. Unter Windows erledigt das alles der eigene Ton-Mischer (sysAudio_), dort nichts doppelt.
    QStringList micF;
    if (cfg_.micDenoise) micF << optionalFilter("afftdn=nf=-25:tn=1");
    if (cfg_.micGate > -80)
        micF << optionalFilter(QString("agate=threshold=%1:ratio=20:attack=5:release=120:range=0.001")
                                   .arg(std::pow(10.0, cfg_.micGate / 20.0), 0, 'f', 6));
    micF.removeAll(QString());
    micF << QString("volume=%1").arg(micMuted_ ? 0.0 : cfg_.micVolume / 100.0, 0, 'f', 2);
    const QString sysF = QString("volume=%1").arg(cfg_.systemVolume / 100.0, 0, 'f', 2);
    auto src = [&](int input) {
        if (sysAudio_) return QString("%1:a").arg(input);  // Windows: genau eine Tonquelle, direkt zuordnen
        fc << QString("[%1:a]%2%3[s%1]").arg(input).arg(audioSync, input == micInput ? micF.join(',') : sysF);
        return QString("[s%1]").arg(input);
    };
    QString amap;
    if (audioInVideoInput) {
        amap = src(0);
    } else if (audioInputs == 1) {
        amap = src(1);
    } else if (audioInputs == 2) {
        const QString x = src(1), y = src(2);
        fc << QString("%1%2amix=inputs=2:duration=longest:normalize=0[a]").arg(x, y);
        amap = "[a]";
    }
    a << "-filter_complex" << fc.join(";") << "-map" << "[v]";
    if (!amap.isEmpty()) a << "-map" << amap;

    native_ = native;
    a << encoderArgs(encoder_, qint64(videoBitrate(cfg_, native)), true, cfg_.economy() || x264Fast_);
    const QString gop = fps;  // ein Keyframe pro Sekunde -> Clips starten genau
    // Keyframe jede Sekunde und SPS/PPS vor jedem Paket -> jeder Ausschnitt aus dem Puffer ist abspielbar.
    // Nicht nur "freq=keyframe": AMF markiert die erzwungenen Keyframes nicht immer als solche, dann fehlten
    // SPS/PPS im Puffer, sobald der Anfang der Aufnahme herausgefallen ist ("non-existing PPS", leerer Clip).
    // Kostet nur ein paar KB pro Sekunde.
    a << "-g" << gop << "-force_key_frames" << "expr:isnan(prev_forced_t)+gte(t,prev_forced_t+1)" << "-flags" << "+global_header" << "-bsf:v"
      << "dump_extra=freq=all";
    if (!amap.isEmpty()) a << "-c:a" << "aac" << "-b:a" << "160k" << "-ar" << "48000" << "-ac" << "2";
    if (!amap.isEmpty() && audioLead) a << "-bsf:a" << QString("setts=ts=TS-%1/TB").arg(kAudioLead);
#if defined(Q_OS_MAC)
    a << "-output_ts_offset" << QString::number(launchSecs, 'f', 3);  // Bild und Ton kommen dort aus einer Quelle
#else
    Q_UNUSED(launchSecs);
#endif
    // Ein Ton-Paket je Eintrag: der Clip kann dadurch auf 20 ms genau mit dem Bild anfangen
    a << "-f" << "mpegts" << "-muxdelay" << "0" << "-pes_payload_size" << "0" << "pipe:1";
    return a;
}

void Recorder::launch() {
    if (!wanted_) return;
#if defined(Q_OS_LINUX)
    if (WaylandCapture::isWaylandSession() && !startWayland()) return;
#endif
    delete proc_;  // beendet das alte ffmpeg im Hintergrund
    proc_ = nullptr;
    if (sysAudio_) sysAudio_->stop();
    sysAudio_.reset();
    gotData_ = false;
    errTail_.clear();
    tsCarry_.clear();
    // Der Puffer bleibt: Auch direkt nach einem Neustart lassen sich die Sekunden davor noch speichern
    trimBuffer(clock_.elapsed());
    if (chunks_.empty()) dropBuffer();
    if (clockBase_ == 0) wallSkew_ = QDateTime::currentMSecsSinceEpoch() - clock_.elapsed();
    if (clockBase_ == 0) clockBase_ = QDateTime::currentMSecsSinceEpoch() / 1000.0 - 2.0;
    if (const qint64 cut = total_ % kTsPacket; cut && !chunks_.empty()) {  // angefangenes Paket des alten Laufs
        chunks_.back().data.chop(std::min<qint64>(cut, chunks_.back().data.size()));
        total_ = chunks_.back().off + chunks_.back().data.size();
        if (total_ % kTsPacket) dropBuffer();
    }
    if (chunks_.empty()) total_ = 0;
    launchedAt_ = clock_.elapsed();
    lastVideo_ = -1;
    videoPts_ = audioPts_ = -1;
    gapSecs_ = 0;

    const bool withAudio = audioOk_ && (cfg_.systemAudio || !cfg_.mic.isEmpty());
    const QStringList args = withoutDropped(buildArgs(withAudio));
    if (chunks_.empty()) segs_.clear();
    while (!segs_.empty() && segs_.back().off >= total_) segs_.pop_back();  // Lauf ohne Daten
    segs_.push_back({total_, streamFormat(), QByteArray()});
    RecProcess::Job job;
    job.program = ffmpegPath();
    job.args = args;
    // Mit Grafikkarten-Encoder braucht ffmpeg kaum Rechenzeit, die aber pünktlich - sonst fehlen Bilder, sobald ein Spiel
    // alle Kerne auslastet. x264 rechnet viel und soll dem Spiel nichts wegnehmen.
    job.priority = encoder_ == "libx264" ? ProcPriority::Normal : ProcPriority::Recording;
    bool wayland = false;
#if defined(Q_OS_LINUX)
    if (wayland_ && wayland_->isOpen()) {
        // Jeder GStreamer-Start bekommt eine eigene PipeWire-Verbindung (die alte gehörte dem beendeten Prozess)
        job.feederFd = wayland_->openRemote();
        if (job.feederFd < 0) {
            wayland_->close();  // neue Freigabe-Sitzung holen (mit gemerkter Wahl ohne Dialog)
            retry_.start(std::min(15000, 1000 * ++fails_));
            return;
        }
        job.feeder = QStandardPaths::findExecutable("gst-launch-1.0");
        job.feederArgs = wayland_->gstArgs(job.feederFd, waylandOut_, cfg_.fps);
        wayland = true;
    }
#endif
    runTime_.start();
    proc_ = new RecProcess(job, clock_, this);
    connect(proc_, &RecProcess::output, this, &Recorder::onOutput);
    connect(proc_, &RecProcess::errorText, this, [this](const QByteArray& t) {
        errTail_ += t;
        if (errTail_.size() > 4000) errTail_ = errTail_.right(4000);
    });
    connect(proc_, &RecProcess::finished, this, &Recorder::onFinished);
    appLog(QString("record: start %1, %2x%3 -> %4x%5 @ %6 fps, %7%8%9").arg(wayland ? "Wayland" : "screen")
               .arg(native_.width()).arg(native_.height()).arg(captureSize(cfg_, native_).width())
               .arg(captureSize(cfg_, native_).height()).arg(cfg_.fps)
               .arg(encoder_ == "libx264" && (cfg_.economy() || x264Fast_) ? "libx264 ultrafast" : encoder_,
                    gpuMode_ == 2 ? " (all on the graphics card)" : gpuMode_ == 1 ? " (scaled on the graphics card)" : "",
                    withAudio ? ", with sound" : ""));
    emit stateChanged();
}

void Recorder::onOutput(const QByteArray& data, qint64 now) {
    if (data.isEmpty()) return;
    if (!gotData_) {
        gotData_ = true;
        fails_ = 0;
        emit stateChanged();
    }
    scanVideo(data, now);
    if (chunks_.empty() || now - chunks_.back().t > 250 || chunks_.back().data.size() > (4 << 20)) {
        // Beim Anhängen reserviert Qt bis zum Doppelten: fertige Stücke auf ihre echte Größe bringen
        if (!chunks_.empty()) chunks_.back().data.squeeze();
        chunks_.push_back({now, total_, data});
    } else {
        chunks_.back().data.append(data);
    }
    total_ += data.size();
    trimBuffer(now);
}

// Merkt sich, wann zuletzt ein Videobild im Strom war. Die TS-Pakete liegen ab Stream-Beginn auf 188er-Grenzen;
// ein über zwei Lesevorgänge verteiltes Paket wird in tsCarry_ zusammengesetzt.
void Recorder::scanVideo(const QByteArray& data, qint64 now) {
    const auto* p = reinterpret_cast<const uchar*>(data.constData());
    const qint64 n = data.size();
    qint64 i = 0;
    const qint64 carried = tsCarry_.size();
    if (!tsCarry_.isEmpty()) {
        i = std::min<qint64>(kTsPacket - tsCarry_.size(), n);
        tsCarry_.append(data.constData(), i);
        if (tsCarry_.size() < kTsPacket) return;
        notePes(reinterpret_cast<const uchar*>(tsCarry_.constData()), total_ - carried, now);
        tsCarry_.clear();
    }
    for (; i + kTsPacket <= n; i += kTsPacket) notePes(p + i, total_ + i, now);
    if (i < n) tsCarry_.append(data.constData() + i, n - i);
}

void Recorder::notePes(const uchar* packet, qint64 off, qint64 now) {
    qint64 pts = -1;
    const int pid = (packet[1] & 0x1f) << 8 | packet[2];
    if ((pid == 0 || pid == 0x1000) && packet[0] == 0x47 && !segs_.empty() && segs_.back().psi.size() < 2 * kTsPacket) {
        // PAT und PMT (je ein Paket, bei ffmpeg immer PID 0 und 0x1000): ohne sie ist ein Ausschnitt nicht lesbar
        QByteArray& psi = segs_.back().psi;
        if (psi.size() == (pid == 0 ? 0 : kTsPacket)) psi.append(reinterpret_cast<const char*>(packet), kTsPacket);
        return;
    }
    const int sid = pesStart(packet, &pts);
    if ((sid & 0xF0) == 0xE0) {
        lastVideo_ = now;
        ++fpsFrames_;  // ein PES-Paket = ein Bild
        if (pts >= 0) videoPts_ = pts;
        if (pts >= 0 && keyStart(packet)) keys_.push_back({off, pts});
    } else if (sid >= 0xC0 && sid <= 0xDF && pts >= 0) {
        audioPts_ = pts;
    }
}

// Zeitversatz zwischen Bild und Ton im Puffer (Sekunden, positiv = Bild voraus); 0 = unbekannt / kein Ton
double Recorder::avGap() const { return videoPts_ >= 0 && audioPts_ >= 0 ? ptsGap(videoPts_, audioPts_) : 0.0; }

// ffmpeg läuft, liefert aber keine Bilder mehr: Unter Windows baut ddagrab die Desktop Duplication nicht neu auf,
// wenn Windows den Zugriff entzieht (Vollbild-/Auflösungswechsel im Spiel, UAC, Sperrbildschirm). Dann endet nur
// der Bildstrom, der Ton läuft weiter und jeder Clip scheitert. Neu starten holt das Bild zurück.
void Recorder::checkStall() {
    // Standby oder Uhr verstellt: Die Systemuhr springt gegenüber der durchlaufenden Uhr. Bild und Ton tragen
    // Zeitstempel der Systemuhr und fangen sich danach unterschiedlich schnell - lieber neu starten.
    const qint64 skew = QDateTime::currentMSecsSinceEpoch() - clock_.elapsed();
#if defined(Q_OS_WIN)
    // Hier läuft der Ton auf der durchlaufenden Uhr: auch kleine Abweichungen seit dem Start zählen
    const bool jumped = std::abs(skew - wallSkew_) > 150;
#else
    const bool jumped = std::abs(skew - wallSkew_) > 1000;
    if (!jumped) wallSkew_ = skew;
#endif
    if (jumped) {
        appLog(QString("record: system clock jumped by %1 s (standby?)").arg((skew - wallSkew_) / 1000.0, 0, 'f', 1));
        wallSkew_ = skew;
    }
    if (jumped) dropBuffer();  // die alten Zeitstempel passen nicht mehr dazu
    if (!wanted_ || !proc_ || !proc_->running()) return;
    const qint64 now = clock_.elapsed();
    if (jumped) {
        launch();
        return;
    }
    // Bild oder Ton bleibt im Puffer zurück (ffmpeg kommt mit einem von beiden nicht nach). Hält das ein paar Sekunden an,
    // neu starten (höchstens alle 2 Minuten).
    const double gap = avGap();
    gapSecs_ = std::abs(gap) > 3.0 ? gapSecs_ + 1 : 0;
    if (gapSecs_ >= 5 && (lastGapRestart_ < 0 || now - lastGapRestart_ > 120000)) {
        lastGapRestart_ = now;
        appLog(QString("record: picture and sound %1 s apart, restarting").arg(gap, 0, 'f', 1));
        launch();
        return;
    }
    if (checkFrameRate(now)) return;  // hat die Aufnahme gerade selbst neu gestartet
    const bool hadVideo = lastVideo_ >= launchedAt_;
    if (hadVideo) noFrameStarts_ = 0;
    if (now - (hadVideo ? lastVideo_ : launchedAt_) < (hadVideo ? kStallMs : kFirstFrameMs)) return;
    ++stallRestarts_;
    appLog(QString("record: no picture for %1 s, restarting").arg((now - (hadVideo ? lastVideo_ : launchedAt_)) / 1000));
    // ffmpeg läuft, aber es kam nach zwei Starts noch nie ein Bild
    if (!hadVideo && ++noFrameStarts_ >= 2) {
#if !defined(Q_OS_WIN)
        // Linux/macOS: Liefert die Tonquelle nichts (z. B. PipeWire ohne aktive Ausgabe), wartet ffmpeg auf den Ton
        // und schreibt auch kein Bild. Dann ohne Ton weiter, bevor an der Bildaufnahme gedreht wird. (Unter Windows
        // liefert der eigene Ton-Mischer bei fehlenden Geräten Stille.)
        if (audioOk_ && (cfg_.systemAudio || !cfg_.mic.isEmpty())) {
            audioOk_ = false;
            noFrameStarts_ = 0;
            appLog("record: no picture while the sound source delivers nothing, recording without sound");
            emit warning(L("The audio device could not be opened. Recording continues without sound."));
        } else
#endif
        if (fallBack(QString::fromUtf8(errTail_))) noFrameStarts_ = 0;
    }
    launch();
}

// Wie viele Bilder kommen wirklich an? Alle 10 s messen (die ersten 5 s nach dem Start zählen nicht: Anlauf).
// Ins Protokoll jede Minute, deutlich zu wenig (unter 40 %) zweimal hintereinander: einmal Hinweis an den Nutzer -
// sonst merkt man erst am fertigen Clip, dass er ruckelt.
bool Recorder::checkFrameRate(qint64 now) {
    if (fpsSince_ < 0 || fpsSince_ < launchedAt_ + 5000) {
        if (now >= launchedAt_ + 5000) {
            fpsSince_ = now;
            fpsFrames_ = 0;
        }
        return false;
    }
    if (now - fpsSince_ < 10000) return false;
    double fps = fpsFrames_ * 1000.0 / double(now - fpsSince_);
    // Test: Aufnahme kommt nicht hinterher (prüft Meldung und Anzeige ohne wirklich langsamen Rechner)
    if (qEnvironmentVariableIsSet("CLIPLINE_TESTSLOW")) fps = std::min(fps, cfg_.fps * 0.4);
    fpsSince_ = now;
    fpsFrames_ = 0;
    measuredFps_ = fps;
    // Unter 75 % der eingestellten Rate: Die Aufnahme kommt nicht hinterher (Clips ruckeln sichtbar)
    const bool slow = fps < 0.75 * cfg_.fps;
    slowWindows_ = slow ? slowWindows_ + 1 : 0;
    if (lastFpsLog_ < 0 || now - lastFpsLog_ >= 60000 || slowWindows_ == 1) {
        lastFpsLog_ = now;
        appLog(QString("record: %1 fps (set: %2, %3%4)%5").arg(fps, 0, 'f', 1).arg(cfg_.fps).arg(encoder_)
                   .arg(encoder_ == "libx264" ? (cfg_.economy() || x264Fast_ ? " ultrafast" : " superfast") : "")
                   .arg(slow ? ", TOO SLOW" : ""));
    }
    if (slowWindows_ < 2) return false;
    // Software-Encoder zu langsam: erst selbst auf die schnellste Stufe gehen
    if (encoder_ == "libx264" && !cfg_.economy() && !x264Fast_) {
        x264Fast_ = true;
        slowWindows_ = 0;
        appLog("record: processor can't keep up, switching x264 to ultrafast");
        launch();
        return true;
    }
    if (!warnedSlow_) {
        warnedSlow_ = true;
        appLog(QString("record: can't keep up (%1 of %2 fps, %3, %4)").arg(fps, 0, 'f', 1).arg(cfg_.fps).arg(encoder_)
                   .arg(cfg_.economy() ? "economy" : "normal"));
        emit warning(cfg_.economy()
                         ? L("Recording only reaches %1 fps instead of %2. Choose a lower resolution or frame rate under Settings, Clip keys.")
                               .arg(int(std::lround(fps))).arg(cfg_.fps)
                         : L("Clipline can't keep up: recording only reaches %1 of %2 fps. Switch to Economy under Settings, Clip keys.")
                               .arg(int(std::lround(fps))).arg(cfg_.fps));
    }
    return false;
}

void Recorder::onFinished(int code) {
    if (!proc_) return;
    const bool quick = runTime_.elapsed() < 5000;
    const QString err = QString::fromUtf8(errTail_).trimmed();
    appLog(QString("record: ffmpeg ended after %1 s (exit %2)%3").arg(runTime_.elapsed() / 1000)
               .arg(code).arg(err.isEmpty() ? QString() : ": " + err.right(300).simplified()));
    const bool hadData = gotData_;
    proc_->deleteLater();
    proc_ = nullptr;
    if (sysAudio_) sysAudio_->stop();
    sysAudio_.reset();
    gotData_ = false;
    emit stateChanged();
    if (!wanted_) return;
    // Neues ffmpeg lehnt eine Option oder einen Filter ab: sofort ohne sie neu starten (zählt nicht als Fehlschlag,
    // sonst würde unten fälschlich der Ton abgeschaltet oder auf den Software-Encoder gewechselt)
    if (quick && adaptToFfmpeg(err)) {
        fails_ = 0;
        retry_.start(200);
        return;
    }
    fails_ = quick ? fails_ + 1 : 1;
    // Die Abkürzung über die Grafikkarte klappt mit diesem Bildschirm nicht (z. B. Laptop mit zwei Grafikkarten): eine
    // Stufe zurück, der Encoder selbst ist damit noch nicht schuld
    if (quick && !hadData && gpuMode_ > 0 && !forceGdi_) {
        --gpuMode_;
        fails_ = 0;
        appLog(QString("record: recording entirely on the graphics card does not work here, trying mode %1").arg(gpuMode_));
        retry_.start(200);
        return;
    }
#if defined(Q_OS_LINUX)
    // Freigabe widerrufen / PipeWire-Strom weg: beim nächsten Versuch eine neue Sitzung holen
    if (quick && fails_ >= 2 && wayland_) wayland_->close();
#endif
    // Häufigste Ursache für sofortiges Scheitern: Audiogerät. Dann ohne Ton weiter.
    // Windows: Den Ton liefert Clipline selbst über die Pipe (fehlende Geräte werden zu Stille). Scheitert ffmpeg dort
    // sofort, liegt es fast immer am Bild (z. B. Sperrbildschirm/UAC) - dann den Ton nicht dauerhaft abschalten.
#if defined(Q_OS_WIN)
    const bool audioFault = err.contains("clipline_audio");
#else
    const bool audioFault = !err.contains(QRegularExpression("Error while opening encoder|nvenc|vaapi|videotoolbox|hwupload|"
                                                             "Device creation failed|hardware device|libva|x11grab|xcb",
                                                             QRegularExpression::CaseInsensitiveOption));
#endif
    if (quick && fails_ >= 2 && audioFault && audioOk_ && (cfg_.systemAudio || !cfg_.mic.isEmpty())) {
        audioOk_ = false;
        fails_ = 0;
        emit warning(L("The audio device could not be opened. Recording continues without sound."));
    } else if (quick && fails_ >= 2 && fallBack(err)) {
        fails_ = 0;
    } else if (fails_ == 4) {
        emit warning(L("Recording failed to start:") + "\n" + err.right(400));
    }
    retry_.start(std::min(15000, 500 * fails_ * fails_));
}

// Die Aufnahme kommt nicht in Gang (ffmpeg endet sofort oder liefert kein Bild). Häufig unter Windows auf Laptops mit
// zwei Grafikkarten: Die Desktop Duplication (ddagrab) gehört der anderen Karte und schlägt fehl - dann über GDI
// aufnehmen. Oder der Hardware-Encoder besteht den kurzen Test, scheitert aber bei der echten Aufnahme - dann
// libx264. Gilt bis zum Beenden von Clipline. true = es gibt noch etwas zu probieren.
bool Recorder::fallBack(const QString& err) {
    const bool encoderFault =
        encoder_ != "libx264" &&
        err.contains(QRegularExpression("nvenc|amf|qsv|mfx|vpl|videotoolbox|vaapi|libva|hwupload|MFT|h264_mf|encoder|"
                                        "OpenEncodeSession|Device creation failed",
                                        QRegularExpression::CaseInsensitiveOption));
    auto useGdi = [&] {
#if defined(Q_OS_WIN)
        if (forceGdi_ || findMonitor(cfg_.monitor).ddaIndex < 0) return false;
        if (ddaClock_) {  // erst ohne den Zeitstempel-Filter: GDI ist viel langsamer
            ddaClock_ = false;
            appLog("record: desktop duplication failed, trying it without the clock filter");
            return true;
        }
        forceGdi_ = true;
        appLog("record: desktop duplication (ddagrab) does not work here, recording with GDI instead");
        return true;
#else
        return false;
#endif
    };
    // Nächster Encoder der Kette (die nächste Grafikkarten-Variante, zuletzt der Prozessor)
    auto useSoftware = [&] {
        if (encoder_ == "libx264") return false;
        chain_.removeAll(encoder_);
        const QString next = chain_.value(0, "libx264");
        appLog(QString("record: encoder %1 does not work here, using %2 instead").arg(encoder_, next));
        encoder_ = next;
        gpuMode_ = 0;
        return true;
    };
    return encoderFault ? useSoftware() || useGdi() : useGdi() || useSoftware();
}

void Recorder::saveClip(const ClipButton& wanted) {
    const ClipButton button = cfg_.effective(wanted);  // Sparsam: nie mehr als aufgenommen wird
    if (chunks_.empty() || keys_.empty()) {
        emit clipSaved(QString(), false, L("Nothing recorded yet."));
        return;
    }
    // Encoder und Ton brauchen einen Moment: warten, bis der Augenblick des Tastendrucks im Puffer angekommen ist
    // (höchstens 1,5 s) - vorher fehlte das Letzte, und der Ton war kürzer als das Bild
    const qint64 press = ptsNow();
    auto* wait = new QTimer(this);
    const qint64 since = clock_.elapsed();
    const double base = clockBase_;
    connect(wait, &QTimer::timeout, this, [this, wait, button, press, since, base] {
        const bool there = videoPts_ >= 0 && ptsGap(videoPts_, press) >= 0 && (audioPts_ < 0 || ptsGap(audioPts_, press) >= -0.03);
        const bool live = proc_ && proc_->running();
        if (live && !there && clock_.elapsed() - since < 1500) return;
        wait->stop();
        wait->deleteLater();
        if (base != clockBase_) emit clipSaved(QString(), false, L("Nothing recorded yet."));
        else doSave(button, press);
    });
    wait->start(20);
}

void Recorder::doSave(const ClipButton& button, qint64 press) {
    if (chunks_.empty() || keys_.empty()) {
        emit clipSaved(QString(), false, L("Nothing recorded yet."));
        return;
    }
    // Nie mehr als aufgenommen wird (die Aufnahme hält die Länge des längsten Knopfs)
    const int secs = std::clamp(button.seconds, 1, cfg_.clipSeconds);
    // Los geht es beim letzten Keyframe vor dem gewünschten Anfang: der Clip ist nie zu kurz, höchstens 1 s länger
    size_t k = 0;
    while (k + 1 < keys_.size() && ptsGap(press, keys_[k + 1].pts) >= secs) ++k;
    const Key key = keys_[k];

    ClipJob job;
    job.secs = secs;
    job.wantAudio = (cfg_.systemAudio && systemAudioSupported()) || !cfg_.mic.isEmpty();
    // Aus welchen Aufnahme-Abschnitten kommt der Clip, und passen sie ohne Umrechnen zusammen?
    size_t s = 0;
    while (s + 1 < segs_.size() && segs_[s + 1].off <= key.off) ++s;
    const QByteArray psi = segs_[s].psi;
    for (size_t i = s + 1; i < segs_.size(); ++i) {
        if (segs_[i].off >= total_) break;
        job.joined = true;
        if (segs_[i].format != segs_[s].format) job.canCopy = false;
    }

    // Daten ab dem Keyframe. Ton, der davor anfängt, fällt weg: Beginnen die Spuren verschieden, gleichen Player das zwar
    // aus, Schnittprogramme und manche Handys aber nicht - dort war der Ton dann bis zu 1 s versetzt.
    const qint64 end = total_ / kTsPacket * kTsPacket;
    QByteArray head;
    size_t c = 0;
    while (c + 1 < chunks_.size() && chunks_[c + 1].off <= key.off) ++c;
    qint64 pos = key.off;  // bis hierhin gelesen (immer auf einer Paketgrenze)
    QByteArray kept = psi;
    bool audioStarted = false;
    int audioPid = -1;
    for (; c < chunks_.size() && !audioStarted && ptsGap(press, key.pts) >= 0; ++c) {
        head += chunks_[c].data.mid(std::max<qint64>(0, pos + head.size() - chunks_[c].off));
        qsizetype i = 0;
        for (; i + kTsPacket <= head.size(); i += kTsPacket) {
            const auto* p = reinterpret_cast<const uchar*>(head.constData()) + i;
            const int pid = (p[1] & 0x1f) << 8 | p[2];
            qint64 pts = -1;
            const int sid = pesStart(p, &pts);
            if (sid >= 0xC0 && sid <= 0xDF) {
                audioPid = pid;
                if (pts >= 0 && ptsGap(pts, key.pts) >= -0.001) audioStarted = true;
            }
            if (audioStarted) break;
            if (pid != audioPid && !(sid == 0 && pid == 0x101 && audioPid < 0)) kept.append(head.constData() + i, kTsPacket);
        }
        pos += i;
        head.remove(0, i);
        // Kein Ton in den ersten Sekunden: alles behalten wie es ist
        if (pos - key.off > qint64(8) << 20) break;
    }
    job.data << kept;
    // Rest unverändert übernehmen (die Stücke werden nicht kopiert, Qt teilt sie sich)
    for (const Chunk& ch : chunks_) {
        const qint64 a = std::max(pos, ch.off), b = std::min(end, ch.off + qint64(ch.data.size()));
        if (b <= a) continue;
        job.data << (a == ch.off && b == ch.off + ch.data.size() ? ch.data : ch.data.mid(a - ch.off, b - a));
    }

    QDir().mkpath(cfg_.clipsDir);
    const QString base = "Clip " + QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss");
    QString out = QDir(cfg_.clipsDir).filePath(base + ".mp4");
    for (int n = 2; QFileInfo::exists(out) || saving_.contains(out); ++n)
        out = QDir(cfg_.clipsDir).filePath(QString("%1 (%2).mp4").arg(base).arg(n));
    job.out = out;

    // Weniger Auflösung, Bildrate oder Qualität als die Aufnahme: neu kodieren, sonst nur umpacken. Auch nötig, wenn die
    // Aufnahme mittendrin auf andere Einstellungen gewechselt hat.
    const Config target = cfg_.withButton(button);
    const QSize outSize = captureSize(target, native_);
    if (!job.canCopy || outSize != captureSize(cfg_, native_) || button.fps < cfg_.fps || button.quality < cfg_.quality) {
        const int fps = std::min(button.fps, cfg_.fps);
        job.skip = std::max(0.0, ptsGap(press, key.pts) - secs);
        job.before = hwDeviceArgs(encoder_);
        job.video = QStringList{"-vf", QString("scale=%1:%2:flags=bicubic,fps=%3,%4").arg(outSize.width()).arg(outSize.height())
                                           .arg(fps).arg(pixelFilter(encoder_))} +
                    encoderArgs(encoder_, qint64(videoBitrate(target, native_)), false, cfg_.economy() || x264Fast_) +
                    QStringList{"-g", QString::number(fps)};
    }
    saving_.insert(out);
    QPointer<Recorder> self(this);
    runWorker([self, job] {
        const ClipJob::Result r = job.run();
        QMetaObject::invokeMethod(qApp, [self, job, r] {
            if (!self) return;
            self->saving_.remove(job.out);
            emit self->clipSaved(r.ok ? job.out : QString(), r.ok, r.note);
        }, Qt::QueuedConnection);
    });
}
