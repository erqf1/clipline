#include "recproc.h"

#include <QCoreApplication>
#include <QMutex>
#include <QProcess>
#include <QSet>
#include <QThread>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#include <cerrno>
#endif

void applyPriority(QProcess& p, ProcPriority prio) {
    if (prio == ProcPriority::Normal) return;
#if defined(Q_OS_WIN)
    p.setCreateProcessArgumentsModifier([prio](QProcess::CreateProcessArguments* a) {
        a->flags |= prio == ProcPriority::Recording ? ABOVE_NORMAL_PRIORITY_CLASS : BELOW_NORMAL_PRIORITY_CLASS;
    });
#else
    if (prio == ProcPriority::Background) p.setChildProcessModifier([] { (void)!::nice(10); });
#endif
}

void boostStarted(const QProcess& p) {
#if defined(Q_OS_WIN) && defined(PROCESS_POWER_THROTTLING_CURRENT_VERSION)
    // Programme ohne sichtbares Fenster bekommen unter Windows 11 sonst langsame Kerne und grobe Zeitgeber
    if (HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, DWORD(p.processId()))) {
        PROCESS_POWER_THROTTLING_STATE s = {};
        s.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        s.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
#ifdef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
        s.ControlMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
#endif
        s.StateMask = 0;
        SetProcessInformation(h, ProcessPowerThrottling, &s, sizeof(s));
        CloseHandle(h);
    }
#else
    Q_UNUSED(p);
#endif
}

static QMutex g_mutex;
static QSet<QThread*> g_threads;

static void track(QThread* t) {
    {
        QMutexLocker l(&g_mutex);
        g_threads.insert(t);
    }
    // direkt im endenden Thread: waitForWorkers() blockiert beim Beenden den Haupt-Thread
    QObject::connect(t, &QThread::finished, t, [t] {
        QMutexLocker l(&g_mutex);
        g_threads.remove(t);
    }, Qt::DirectConnection);
    QObject::connect(t, &QThread::finished, t, &QObject::deleteLater);
}

void runWorker(std::function<void()> fn) {
    QThread* t = QThread::create(std::move(fn));
    track(t);
    t->start();
}

bool waitForWorkers(int ms) {
    QElapsedTimer e;
    e.start();
    while (e.elapsed() < ms) {
        {
            QMutexLocker l(&g_mutex);
            if (g_threads.isEmpty()) return true;
        }
        QThread::msleep(5);
    }
    return false;
}

// Lebt im Aufnahme-Thread und besitzt die Prozesse. Sendet selbst: Qt trennt die Verbindung zu RecProcess sicher, auch
// wenn RecProcess im Haupt-Thread gerade gelöscht wird
class RecWorker : public QObject {
    Q_OBJECT
public:
    RecWorker(const RecProcess::Job& job, const QElapsedTimer& clock, std::shared_ptr<std::atomic<bool>> alive)
        : job_(job), clock_(clock), alive_(std::move(alive)) {}

    void run() {
        proc_ = new QProcess(this);
        applyPriority(*proc_, job_.priority);
        connect(proc_, &QProcess::readyReadStandardOutput, this, [this] { emit output(proc_->readAllStandardOutput(), clock_.elapsed()); });
        connect(proc_, &QProcess::readyReadStandardError, this, [this] { emit errorText(proc_->readAllStandardError()); });
        connect(proc_, &QProcess::finished, this, [this](int code) { done(code); });
        connect(proc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) done(-1); });
        if (!job_.feeder.isEmpty()) {
            feeder_ = new QProcess(this);
            feeder_->setStandardOutputProcess(proc_);  // GStreamer-stdout -> ffmpeg-stdin
            connect(feeder_, &QProcess::readyReadStandardError, this, [this] { emit errorText(feeder_->readAllStandardError()); });
        }
        proc_->start(job_.program, job_.args);
        if (proc_->waitForStarted(5000)) boostStarted(*proc_);
        if (feeder_) {
            feeder_->start(job_.feeder, job_.feederArgs);
#ifndef Q_OS_WIN
            // GStreamer hat die Verbindung geerbt; endet es, schließt sie sich mit
            if (job_.feederFd >= 0) {
                feeder_->waitForStarted(3000);
                ::close(job_.feederFd);
            }
#endif
        }
    }

    void shutdown() {
        for (QProcess* p : {feeder_, proc_}) {
            if (!p) continue;
            p->disconnect(this);
            if (p->state() == QProcess::NotRunning) continue;
            if (p == proc_) p->write("q");
            else p->terminate();
            if (!p->waitForFinished(1500)) {
                p->kill();
                p->waitForFinished(1000);
            }
        }
    }

signals:
    void output(const QByteArray& data, qint64 ms);
    void errorText(const QByteArray& text);
    void finished(int code);

private:
    void done(int code) {
        if (!alive_->exchange(false)) return;
        const QByteArray rest = proc_->readAllStandardOutput(), err = proc_->readAllStandardError();
        if (!rest.isEmpty()) emit output(rest, clock_.elapsed());
        if (!err.isEmpty()) emit errorText(err);
        if (feeder_) feeder_->terminate();
        emit finished(code);
    }

    RecProcess::Job job_;
    QElapsedTimer clock_;
    std::shared_ptr<std::atomic<bool>> alive_;
    QProcess* proc_ = nullptr;
    QProcess* feeder_ = nullptr;
};

RecProcess::RecProcess(const Job& job, const QElapsedTimer& clock, QObject* parent)
    : QObject(parent), alive_(std::make_shared<std::atomic<bool>>(true)), thread_(new QThread),
      worker_(new RecWorker(job, clock, alive_)) {
    track(thread_);
    worker_->moveToThread(thread_);
    connect(worker_, &RecWorker::output, this, &RecProcess::output);
    connect(worker_, &RecWorker::errorText, this, &RecProcess::errorText);
    connect(worker_, &RecWorker::finished, this, &RecProcess::finished);
    connect(thread_, &QThread::started, worker_, &RecWorker::run);
    connect(thread_, &QThread::finished, worker_, &QObject::deleteLater);
    thread_->start(QThread::HighPriority);
}

// Beendet ffmpeg im Hintergrund - das Fenster wartet nicht darauf
RecProcess::~RecProcess() {
    worker_->disconnect(this);
    RecWorker* w = worker_;
    QThread* t = thread_;
    QMetaObject::invokeMethod(w, [w, t] {
        w->shutdown();
        t->quit();
    }, Qt::QueuedConnection);
}

#include "recproc.moc"
