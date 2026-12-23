#pragma once

// VtStream — worker-thread wrapper around Pty + VtParser. Phase 1 of the
// 0.7.0 read/parse/render thread decoupling (ROADMAP ⚡).
//
// Ownership / threading model
// ---------------------------
// - The TerminalWidget creates a QThread, constructs a VtStream without a
//   parent, moves it to that thread, and keeps a pointer for queued-slot
//   invocations.
// - VtStream owns the Pty and the VtParser. Both live on the worker thread;
//   the PTY read loop (QSocketNotifier) services the forkpty master FD
//   there, never touching the GUI thread.
// - Parsed VtActions accumulate inside a VtBatch and are shipped to the
//   GUI thread via the `batchReady` signal over a Qt::QueuedConnection.
//   The GUI thread applies the batch to TerminalGrid and repaints.
// - Back-pressure: at most kMaxInFlight batches may be awaiting GUI
//   acknowledgement at once. Exceed that and the worker disables the
//   PTY read notifier until the GUI calls `drainAck()` on an applied
//   batch, which re-enables reads.
//
// Contract
// --------
// - Action-stream identity: for any byte sequence fed through the worker,
//   the sequence of VtActions delivered to `batchReady.actions` — in order,
//   concatenated across batches, with each coalesced print run expanded to
//   one Print per byte — is identical to what VtParser emits when driven
//   single-threaded, expanded the same way. Applying the batches to a
//   TerminalGrid leaves it in the same state as the direct parse. The
//   `threaded_parse_equivalence` feature test pins both.
// - Write ordering: every call to `write()` (user keystrokes, grid
//   response callback like DA1/CPR) serializes onto the worker's event
//   queue and writes to the PTY master in arrival order. Cross-thread
//   writes from GUI → worker preserve FIFO order via Qt's queued-connection
//   semantics. Exception: bytes written while a paste is still being fed
//   wait behind it, and are dropped with it if the PTY's write queue
//   overflows (ANTS-5075).
// - Resize atomicity: `resize()` is invoked with Qt::BlockingQueuedConnection
//   so the PTY's winsize is updated before `resizeEvent` returns on the
//   GUI side. The next paint always sees consistent geometry.

#include "vtparser.h"
#include "inlineimagedecode.h"  // ANTS-1061

#include <QObject>
#include <QByteArray>
#include <QString>
#include <QElapsedTimer>
#include <QMetaType>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include <sys/types.h>

class Pty;

// One quantum of parse output shipped from worker → GUI. Carries both
// the structured action stream and the raw bytes (session logging and
// asciicast recording stay on GUI so file ordering remains trivially
// linear; the worker just hands over the bytes it already read). One
// exception: the SGR reset fed when a foreground program exits (ANTS-5135)
// is in the raw bytes too, at the point the parser saw it, so a replayed
// recording clears the attributes the screen cleared (ANTS-6658).
//
// The batch is built on the worker thread and shipped to the GUI thread
// via a `std::shared_ptr<const VtBatch>` (`VtBatchPtr`) over a queued
// connection. The shared_ptr makes the cross-thread hop zero-copy: Qt
// copies the smart-pointer (an atomic refcount bump) instead of the
// underlying vector + QByteArray — those stay put on the heap. A plain
// `const VtBatch &` would be deep-copied, because a queued connection
// owns the arguments it dispatches.
struct VtBatch {
    std::vector<VtAction> actions;
    QByteArray rawBytes;
    // Set when the parser saw a full-screen clear (ED 2 / ED 3 or form feed)
    // in this batch's input. GUI uses this to clear the selection. Taken
    // from parsed actions, so a sequence split across reads counts
    // (ANTS-5075).
    bool clearSelectionHint = false;
    // Milliseconds elapsed since the worker started — sampled at flush
    // time. GUI uses this as the event timestamp for asciicast recording
    // (more accurate than sampling on GUI where paint latency skews it).
    qint64 wallClockMs = 0;
    // ANTS-1061 — inline images the worker decoded, keyed by their action's
    // index in `actions`, ascending. The GUI hands each to processAction so
    // the image is not decoded on the GUI thread.
    std::vector<std::pair<std::size_t, std::shared_ptr<const PredecodedImage>>> images;
    // A Print action in `actions` may carry a coalesced run of printable
    // text (`printRun` + `printRunLen`, see VtAction). Its `printRun` points into
    // `rawBytes`, which therefore must not be modified once the batch is
    // built. VtBatchBuilder::takeInto sets the pointers after `rawBytes` has
    // been moved into its final heap batch, and the batch then travels by
    // `VtBatchPtr` (refcount only), so the pointers hold for its lifetime.
    // `rawBytes` is implicitly shared, so a copy of the batch also keeps
    // the buffer alive.
};
using VtBatchPtr = std::shared_ptr<const VtBatch>;
Q_DECLARE_METATYPE(VtBatchPtr)

// Collects one batch's parsed actions and raw bytes on the worker thread.
//
// VtParser reports a run of printable text as one Print action whose
// `printRun` points into the buffer handed to feed(), which is gone once
// onPtyData returns. Copying a run out character by character (one
// ~160-byte VtAction each) undid the parser's coalescing, so the
// builder keeps the run as an offset into the raw bytes it already holds
// and resolves it to a pointer only in takeInto, once those bytes sit in
// the batch that ships. A run whose bytes are not inside the current feed
// buffer falls back to one Print action per character.
//
// Use: beginFeed(data) before VtParser::feed(data.constData(), ...), add()
// from the parser callback, endFeed() after it, takeInto() to fill a batch.
class VtBatchBuilder {
public:
    // Appends `data` to the raw bytes and records it as the buffer the
    // parser is about to be fed. `data` must stay alive and unchanged
    // until that feed() returns.
    void beginFeed(const QByteArray &data) {
        m_feedOffset = m_raw.size();
        m_raw.append(data);
        m_feedBase = data.constData();
        m_feedLen = data.size();
    }

    // Call once feed() has returned: the buffer may be freed after it.
    void endFeed() {
        m_feedBase = nullptr;
        m_feedLen = 0;
    }

    // Queues one parsed action, moving its params and payload in.
    void add(const VtAction &a) { add(VtAction(a)); }
    void add(VtAction &&a) {
        // ANTS-7327 — a batch starts at the size the last one reached rather
        // than growing from empty; reserved here, not in takeInto, so an
        // idle stream holds no spare capacity.
        if (m_actions.capacity() == 0 && m_lastBatchSize > 0)
            m_actions.reserve(m_lastBatchSize);
        if (a.type == VtAction::Print && a.printRun != nullptr) {
            // Compared as integers: the run may lie outside the feed buffer.
            const auto run0 = reinterpret_cast<std::uintptr_t>(a.printRun);
            const auto base = reinterpret_cast<std::uintptr_t>(m_feedBase);
            if (m_feedBase != nullptr && a.printRunLen > 0 && run0 >= base &&
                run0 - base + static_cast<std::uintptr_t>(a.printRunLen) <=
                    static_cast<std::uintptr_t>(m_feedLen)) {
                const auto at = static_cast<qsizetype>(run0 - base);
                VtAction run;
                run.type = VtAction::Print;
                run.printRunLen = a.printRunLen;  // printRun set in takeInto
                m_runs.emplace_back(m_actions.size(), m_feedOffset + at);
                m_actions.push_back(std::move(run));
                return;
            }
            forEachPrintCodepoint(a, [this](uint32_t cp) {  // not in the feed buffer
                VtAction b;
                b.type = VtAction::Print;
                b.codepoint = cp;
                m_actions.push_back(std::move(b));
            });
            return;
        }
        m_actions.push_back(std::move(a));
    }

    std::size_t actionCount() const { return m_actions.size(); }
    qsizetype rawSize() const { return m_raw.size(); }
    bool empty() const { return m_actions.empty() && m_raw.isEmpty(); }

    // Moves the pending actions and bytes into `b` and points each run at
    // `b.rawBytes`. Call it on the batch that will ship (the heap object
    // behind the VtBatchPtr), not on a temporary that is copied later.
    void takeInto(VtBatch &b) {
        m_lastBatchSize = m_actions.size();
        b.actions = std::move(m_actions);
        b.rawBytes = std::move(m_raw);
        const char *base = b.rawBytes.constData();
        for (const auto &[index, offset] : m_runs)
            b.actions[index].printRun = base + offset;
        m_actions.clear();  // moved-from containers: make them empty
        m_raw.clear();
        m_runs.clear();
        m_feedBase = nullptr;
        m_feedLen = 0;
        m_feedOffset = 0;
    }

private:
    std::vector<VtAction> m_actions;
    QByteArray m_raw;
    // (index in m_actions, offset in m_raw) of each coalesced run.
    std::vector<std::pair<std::size_t, qsizetype>> m_runs;
    std::size_t m_lastBatchSize = 0;   // actions in the last batch taken
    const char *m_feedBase = nullptr;  // the buffer being fed, or null
    qsizetype m_feedLen = 0;
    qsizetype m_feedOffset = 0;        // where that buffer starts in m_raw
};

class VtStream : public QObject {
    Q_OBJECT

public:
    explicit VtStream(QObject *parent = nullptr);
    ~VtStream() override;

    // Access to the owned Pty is intentionally not exposed. GUI code must
    // go through invokeMethod → write/resize slots so the FD is only
    // touched on the worker thread.

    // Thread-safe child-PID accessor. The PID is written by `forkpty()`
    // inside `start()` — which GUI invokes via Qt::BlockingQueuedConnection —
    // and cleared to -1 on the worker when the child is reaped at EOF
    // (ANTS-5075). The member is atomic (ptyhandler.h, ANTS-4456), so GUI
    // reads need no mutex. Returns -1 if start() has not completed or the
    // shell has been reaped.
    pid_t childPid() const;

    // ANTS-4272 — false while the PTY is at a password prompt, or before the
    // first read. Pty stores it on the worker on every read; GUI reads it.
    bool keysShareable() const { return m_keysShareable.load(std::memory_order_relaxed); }

    // ANTS-8037 — call before start(), which hands it to the Pty.
    void setOsc133TabId(const QByteArray &id) { m_osc133TabId = id; }

    // ANTS-6658 — feeds the SGR reset (ESC[0m) to `parser`, recording it in
    // `pending` as fed bytes, only when the parser is at ground: the exited
    // program's last bytes may still be arriving, and a reset fed into the
    // middle of one of its sequences would break it. Returns whether it fed.
    static bool feedSgrResetIfAtGround(VtParser &parser, VtBatchBuilder &pending);
    // ANTS-7256 — feed one read into the parser; a reset owed from a
    // foreground program's exit (`owed`) is fed once the parser is at
    // ground. Returns whether it is still owed.
    static bool feedRead(VtParser &parser, VtBatchBuilder &pending,
                         const QByteArray &data, bool owed);

signals:
    // Emitted from the worker thread whenever a parse batch is ready.
    // Connect with Qt::QueuedConnection to marshal onto GUI. The
    // shared_ptr-wrapped payload makes the queued-connection hop
    // zero-copy — the underlying `actions` vector + `rawBytes`
    // QByteArray live on the heap and are not duplicated when Qt
    // dispatches the slot.
    void batchReady(VtBatchPtr batch);
    // Mirror of Pty::finished, forwarded so TerminalWidget can keep its
    // existing onPtyFinished slot. Queued to GUI.
    void finished(int exitCode);

public slots:
    // Spawn the shell. Runs on the worker thread — invoke via
    // Qt::BlockingQueuedConnection from GUI so startup is deterministic.
    bool start(const QString &shell, const QString &workDir, int rows, int cols);
    // Write bytes to the PTY master. Thread-safe entry point for GUI:
    // invoke via Qt::QueuedConnection. Ordering preserved by Qt's per-
    // receiver FIFO event queue. While a paste is still being fed, the bytes
    // wait behind it (ANTS-5075).
    void write(const QByteArray &data);
    // ANTS-5075 — write a whole paste. Pty::write drops a write that would
    // overflow its queue, so the paste is fed in slices as the queue drains.
    // A paste that starts the backlog is never capped; one sent while another
    // is still being fed waits behind it under queueBehindPaste's cap, and
    // past that cap it is dropped with a warning (ANTS-5415, ANTS-7256).
    // Invoke via Qt::QueuedConnection.
    void writePaste(const QByteArray &data);
    // Resize the PTY winsize. Invoke via Qt::BlockingQueuedConnection
    // from GUI so the next paint reflects new geometry.
    void resize(int rows, int cols, int xpixel, int ypixel);
    // GUI acknowledges it has processed one batch. Decrements in-flight
    // counter and re-enables the read notifier if it was paused.
    void drainAck();

private slots:
    void onPtyData(const QByteArray &data);
    void onPtyFinished(int exitCode);
    // ANTS-5135 — Pty::foregroundProgramExited: feed the SGR reset now, or
    // once the parser next returns to ground (ANTS-6658).
    void onForegroundProgramExited();
    void onFlushTimer();
    // ANTS-5075 — hand Pty the next paste slices while its write queue is empty.
    void feedPaste();

private:
    // ANTS-5415 — append a write behind the paste being fed, or drop it past
    // the cap.
    void queueBehindPaste(const QByteArray &data);
    void scheduleFlush();
    void flushBatch();
    // The parser's action callback: queues each action for the next batch.
    void onParsedAction(VtAction &&a);
    bool hasPending() const { return !m_pending.empty(); }
    // Moves everything pending into a new batch and resets the pending state.
    VtBatchPtr takeBatch();

    Pty *m_pty = nullptr;                    // heap-allocated, owned, worker-thread
    std::atomic<bool> m_keysShareable{false};
    QByteArray m_osc133TabId;
    std::unique_ptr<VtParser> m_parser;

    // Actions and raw bytes for the next batch; print runs stay coalesced.
    VtBatchBuilder m_pending;
    bool m_pendingClearSelection = false;
    // ANTS-6658 — an SGR reset is owed but the parser was mid-sequence.
    bool m_sgrResetPending = false;
    // ANTS-1061 — decodes inline images as they are parsed; the results ride
    // in VtBatch::images.
    inlineimage::Predecoder m_predecoder;
    std::vector<std::pair<std::size_t, std::shared_ptr<const PredecodedImage>>> m_pendingImages;

    QElapsedTimer m_wallClock;               // started in start()
    bool m_flushScheduled = false;
    int m_inFlightBatches = 0;
    bool m_readPaused = false;               // true if we turned off QSocketNotifier

    // ANTS-5075 — the part of a paste Pty has not been handed yet, and how far
    // into m_pasteBacklog the feed has reached. Bytes written during a paste
    // are appended here so they land after it. m_pasteHeadEnd is where the
    // paste that started the backlog ends; what follows it is capped
    // (ANTS-5415).
    QByteArray m_pasteBacklog;
    qsizetype m_pasteOffset = 0;
    qsizetype m_pasteHeadEnd = 0;
    static constexpr qsizetype kPasteSliceBytes = qsizetype(64) * 1024;

    // Back-pressure cap. A batch flushes once it reaches kFlushActions or
    // kFlushBytes, but onPtyData appends a whole Pty read before checking,
    // so one batch can hold kFlushBytes − 1 plus one read (Pty reads up to
    // one read buffer, sized in ptyhandler.cpp). In-flight raw input is
    // therefore about kMaxInFlight × (kFlushBytes + one read), and onPtyFinished may send one batch past
    // the cap. Any cap is correct: the tests lock correctness, not the
    // value, so raise it if profiling shows reads paused too often.
    static constexpr int kMaxInFlight = 8;
    static constexpr int kFlushActions = 4096;
    static constexpr int kFlushBytes = 16 * 1024;
};
