#include "claudetranscripttracker.h"
#include "claudebgtasks.h"
#include "claudetasklist.h"
#include "claudetranscriptwatch.h"

#include <QDateTime>
#include <QFileInfo>
#include <QCoreApplication>
#include <QPointer>
#include <QSet>
#include <QThread>

#include <algorithm>
#include <memory>

namespace {

// ANTS-7961 — paths whose cold walk is running on a worker. GUI thread only.
QSet<QString> &primesInFlight() {
    static QSet<QString> inFlight;
    return inFlight;
}

// Workers still walking. Waited for at quit, so none outlives the function
// statics its fold uses. GUI thread only.
QList<QPointer<QThread>> &coldWalkers() {
    static QList<QPointer<QThread>> walkers;
    return walkers;
}

void waitForColdWalkersAtQuit() {
    static bool hooked = false;
    if (hooked || !QCoreApplication::instance()) return;
    hooked = true;
    QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, [] {
        for (const QPointer<QThread> &t : std::as_const(coldWalkers()))
            if (t) t->wait();
        coldWalkers().clear();
    });
}

// One cold walk, folded into both kinds at once (ANTS-7317).
struct ColdWalk {
    ClaudeTranscript::Cursor cursor;
    ClaudeBgTaskAccum bg;
    ClaudeTaskAccum tasks;
};

ColdWalk walkCold(const QString &path) {
    ColdWalk w;
    ClaudeTranscript::walkFrom(path, w.cursor,
        [&w](const QJsonObject &ev, qint64 evMs) {
            ClaudeBgTaskTracker::foldEvent(w.bg, ev);
            ClaudeTaskListTracker::foldEvent(w.tasks, ev, evMs);
        });
    return w;
}

// Give the walk to each of `path`'s states still waiting for one.
void install(const QString &path, ColdWalk &&w) {
    const auto bg = ClaudeTranscript::walkCache<ClaudeBgTaskAccum>().acquire(path);
    const auto tasks = ClaudeTranscript::walkCache<ClaudeTaskAccum>().acquire(path);
    if (!bg->cursor.primed) {
        bg->cursor = w.cursor;
        bg->acc = std::move(w.bg);
    }
    if (!tasks->cursor.primed) {
        tasks->cursor = w.cursor;
        tasks->acc = std::move(w.tasks);
    }
}

}  // namespace

ClaudeTranscriptTracker::ClaudeTranscriptTracker(QObject *parent) : QObject(parent) {
    m_rescanDebounce.setSingleShot(true);
    m_rescanDebounce.setInterval(kRescanDebounceMs);
    connect(&m_rescanDebounce, &QTimer::timeout, this, &ClaudeTranscriptTracker::rescan);
    // ANTS-1285 — one shared watch per transcript; filter on our own path.
    connect(&ClaudeTranscriptWatch::instance(), &ClaudeTranscriptWatch::changed,
            this, [this](const QString &path) {
                // ANTS-7926 — never restart a running debounce, so a steady
                // stream still rescans once per interval.
                if (path == m_transcriptPath && !m_rescanDebounce.isActive())
                    m_rescanDebounce.start();
            });
    connect(&ClaudeTranscriptWatch::instance(), &ClaudeTranscriptWatch::coldWalkLanded,
            this, [this](const QString &path) {
                if (path == m_transcriptPath) rescan();
            });
}

ClaudeTranscriptTracker::~ClaudeTranscriptTracker() {
    if (auto *watch = ClaudeTranscriptWatch::existing())
        watch->release(m_transcriptPath);
}

void ClaudeTranscriptTracker::setTranscriptPath(const QString &path) {
    if (path == m_transcriptPath) return;
    ClaudeTranscriptWatch::instance().release(m_transcriptPath);
    m_transcriptPath = path;
    // A re-bind always reparses: after a tab-switch round trip the file's
    // mtime and size may not have ticked, and poll() would skip the rescan.
    m_lastRescanMtimeMs   = 0;
    m_lastRescanSizeBytes = 0;
    rebindWalkState();
    ClaudeTranscriptWatch::instance().acquire(m_transcriptPath);
    m_rescanDebounce.stop();  // ANTS-5050 — this rescan supersedes a pending one
    rescan();
}

bool ClaudeTranscriptTracker::primeColdWalk(const QString &path) {
    const auto bg = ClaudeTranscript::walkCache<ClaudeBgTaskAccum>().acquire(path);
    if (!bg) return true;
    const auto tasks = ClaudeTranscript::walkCache<ClaudeTaskAccum>().acquire(path);
    if (bg->cursor.primed && tasks->cursor.primed) return true;
    if (primesInFlight().contains(path)) return false;
    const qint64 walkBytes = std::min(QFileInfo(path).size(), ClaudeTranscript::kMaxWalkBytes);
    if (walkBytes <= kInlinePrimeBytes) {
        install(path, walkCold(path));
        return true;
    }
    // ANTS-7961 — a 16 MiB walk held the GUI thread for 1.35 s. The worker
    // folds into its own copies; only the GUI thread touches the cache.
    primesInFlight().insert(path);
    auto result = std::make_shared<ColdWalk>();
    QThread *worker = QThread::create([path, result] { *result = walkCold(path); });
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    QObject::connect(worker, &QThread::finished, &ClaudeTranscriptWatch::instance(),
        [path, result] {
            primesInFlight().remove(path);
            coldWalkers().removeIf([](const QPointer<QThread> &t) { return !t || t->isFinished(); });
            // A walk that could not read the file primed nothing; announcing
            // it would only start the next walk at once.
            if (!result->cursor.primed) return;
            install(path, std::move(*result));
            emit ClaudeTranscriptWatch::instance().coldWalkLanded(path);
        }, Qt::QueuedConnection);
    worker->start();
    if (!worker->isRunning() && !worker->isFinished()) {   // no thread to be had
        primesInFlight().remove(path);
        delete worker;
        install(path, walkCold(path));
        return true;
    }
    waitForColdWalkersAtQuit();
    coldWalkers().append(worker);
    return false;
}

void ClaudeTranscriptTracker::rescan() {
    // ANTS-1458 phase 2 — sample the change signal BEFORE the read, not
    // after. The read goes to the file's current EOF; if Claude appends
    // during it (a TaskCreate burst writes every ~100 ms), a signal sampled
    // afterwards would match the new bytes the read missed, and poll() would
    // strand them until an unrelated write. A pre-read sample leaves any
    // such append strictly newer, so the next poll() re-parses.
    qint64 mtimeMs = 0, sizeBytes = 0;
    bool haveSignal = false;
    if (!m_transcriptPath.isEmpty()) {
        const QFileInfo fi(m_transcriptPath);
        if (fi.exists()) {
            mtimeMs   = fi.lastModified().toMSecsSinceEpoch();
            sizeBytes = fi.size();
            haveSignal = true;
        }
    }

    const bool changed = refold();

    // The watcher drops the path on an atomic rewrite; re-add it if it
    // disappeared between rescans.
    ClaudeTranscriptWatch::instance().ensure(m_transcriptPath);

    if (changed) emit tasksChanged();

    if (haveSignal) {
        m_lastRescanMtimeMs   = mtimeMs;
        m_lastRescanSizeBytes = sizeBytes;
    }
}

void ClaudeTranscriptTracker::poll() {
    if (m_transcriptPath.isEmpty()) return;
    const QFileInfo fi(m_transcriptPath);
    if (!fi.exists()) return;
    // ANTS-2002 — the watch may have been lost (file absent at bind time,
    // atomic rename on save, inotify exhaustion). Re-add it and reparse.
    if (ClaudeTranscriptWatch::instance().ensure(m_transcriptPath)) {
        rescan();
        return;
    }
    // ANTS-1458 phase 2 — re-parse when EITHER signal moved. mtime alone
    // misses a same-millisecond append; size catches it. otherSourcesMoved()
    // has a side effect (the bg tracker folds helper events into the
    // accumulator it shares) and runs only when mtime and size are unchanged;
    // keep it last in the condition.
    const qint64 mtimeMs   = fi.lastModified().toMSecsSinceEpoch();
    const qint64 sizeBytes = fi.size();
    if (mtimeMs == m_lastRescanMtimeMs && sizeBytes == m_lastRescanSizeBytes
        && !otherSourcesMoved())
        return;
    rescan();
}
