#include "vtstream.h"
#include "ptyhandler.h"

#include <QTimer>

#include <algorithm>

VtStream::VtStream(QObject *parent)
    : QObject(parent) {
    // One-time metatype registration for queued cross-thread signal args.
    // Safe to call repeatedly; Qt guards internally.
    qRegisterMetaType<VtBatchPtr>("VtBatchPtr");
}

VtStream::~VtStream() {
    // m_pty is parented to this; Qt's parent/child tree destroys it.
    // m_parser is a unique_ptr. Both destructors run on whichever thread
    // executes ~VtStream — which is the worker thread if the containing
    // QThread emitted finished() and we were deleteLater'd. This matches
    // the existing Pty dtor's SIGHUP/SIGTERM/SIGKILL ladder, which blocks
    // for up to about 1.5 s. That wait is safe only here, on the worker:
    // the GUI thread must never run ~Pty (see ptyhandler.cpp ~Pty), and the
    // Pty's QSocketNotifier must be torn down on the thread that made it.
}

bool VtStream::start(const QString &shell, const QString &workDir, int rows, int cols) {
    // Constructed here (on worker) so the QSocketNotifier Pty creates
    // lives on the thread that will service the event loop. Creating it
    // on another thread triggers a Qt warning on first activation.
    m_pty = new Pty(this);
    m_pty->setKeysShareableSink(&m_keysShareable);
    m_pty->setOsc133TabId(m_osc133TabId);
    m_parser = std::make_unique<VtParser>(
        [this](VtAction &&a) { onParsedAction(std::move(a)); });
    connect(m_pty, &Pty::dataReceived, this, &VtStream::onPtyData);
    connect(m_pty, &Pty::finished, this, &VtStream::onPtyFinished);
    // Same thread as dataReceived, so this runs before the wake's data.
    connect(m_pty, &Pty::foregroundProgramExited, this,
            &VtStream::onForegroundProgramExited);
    // ANTS-2119 — surface PTY write-loss so it is not silent. Two causes emit
    // it: the queue passing Pty::MAX_PENDING_WRITE_BYTES, and a fatal write
    // or drain error on a dead master. Rare either way, hence a log warning
    // rather than a UI banner.
    connect(m_pty, &Pty::writeLost, this, [this](qint64 bytes) {
        qWarning("VtStream: PTY dropped %lld byte(s): write queue full, "
                 "or the PTY master is dead",
                 static_cast<long long>(bytes));
        // ANTS-5075 — the rest of a paste cannot arrive whole now; drop it
        // rather than hold it.
        m_pasteBacklog.clear();
        m_pasteOffset = 0;
        m_pasteHeadEnd = 0;
    });
    connect(m_pty, &Pty::writeDrained, this, &VtStream::feedPaste);

    m_wallClock.start();

    return m_pty->start(shell, workDir, rows, cols);
}

void VtStream::onParsedAction(VtAction &&a) {
    // ANTS-5075 — the selection-clear hint comes from parsed actions, so a
    // clear split across two reads still counts: ED 2, ED 3, or form feed.
    // `CSI ? J` (DECSED) counts too (ANTS-5784): the grid has no protected
    // cells, so TerminalGrid::handleCsi erases on it exactly as on ED.
    if ((a.type == VtAction::CsiDispatch && a.finalChar == 'J' &&
         (a.intermediate.empty() || a.intermediate == "?") &&
         a.params.size() == 1 &&
         (a.params[0] == 2 || a.params[0] == 3)) ||
        (a.type == VtAction::Execute && a.controlChar == '\x0C')) {
        m_pendingClearSelection = true;
    }
    // ANTS-1061 — decode an inline image here, off the GUI thread. It reads
    // the payload before the action moves into the batch (ANTS-7327).
    auto image = m_predecoder.onAction(a);
    // A coalesced Print run stays one action: the builder keeps it as an
    // offset into the batch's raw bytes (VtBatchBuilder).
    m_pending.add(std::move(a));
    if (image)
        m_pendingImages.emplace_back(m_pending.actionCount() - 1, std::move(image));
}

pid_t VtStream::childPid() const {
    return m_pty ? m_pty->childPid() : -1;
}

void VtStream::write(const QByteArray &data) {
    if (!m_pty) return;
    if (m_pasteOffset < m_pasteBacklog.size()) {  // a paste is still being fed
        queueBehindPaste(data);
        return;
    }
    m_pty->write(data);
}

void VtStream::writePaste(const QByteArray &data) {
    if (!m_pty || data.isEmpty()) return;
    if (m_pasteOffset < m_pasteBacklog.size()) {
        queueBehindPaste(data);
    } else {
        m_pasteBacklog.append(data);  // the paste itself is never capped
        m_pasteHeadEnd = m_pasteBacklog.size();
    }
    feedPaste();
}

// ANTS-5415 — what queues behind the paste being fed is capped as Pty caps
// its write queue, so a stalled paste cannot grow memory without limit.
void VtStream::queueBehindPaste(const QByteArray &data) {
    const qsizetype queued =
        m_pasteBacklog.size() - std::max(m_pasteHeadEnd, m_pasteOffset);
    if (queued + data.size() > Pty::MAX_PENDING_WRITE_BYTES) {
        qWarning("VtStream: dropped %lld byte(s) queued behind a stalled paste",
                 static_cast<long long>(data.size()));
        return;
    }
    m_pasteBacklog.append(data);
}

void VtStream::feedPaste() {
    while (m_pty && m_pasteOffset < m_pasteBacklog.size() && m_pty->writeQueueEmpty()) {
        const qsizetype slice =
            std::min(kPasteSliceBytes, m_pasteBacklog.size() - m_pasteOffset);
        m_pty->write(m_pasteBacklog.mid(m_pasteOffset, slice));
        m_pasteOffset += slice;
    }
    if (m_pasteOffset >= m_pasteBacklog.size()) {  // fed in full, or dropped
        m_pasteBacklog.clear();
        m_pasteOffset = 0;
        m_pasteHeadEnd = 0;
    }
}

void VtStream::resize(int rows, int cols, int xpixel, int ypixel) {
    if (m_pty) m_pty->resize(rows, cols, xpixel, ypixel);
}

void VtStream::drainAck() {
    if (m_inFlightBatches > 0) {
        --m_inFlightBatches;
    }
    // If reads were paused by back-pressure, flush anything still buffered
    // and re-enable the notifier.
    if (m_readPaused && m_inFlightBatches < kMaxInFlight) {
        m_readPaused = false;
        if (m_pty) m_pty->setReadEnabled(true);
        // Drain any bytes that arrived while paused: onPtyData runs again
        // when the notifier wakes, so no explicit poll needed here. But
        // if m_pending already held bytes we hadn't emitted, flush now.
        if (hasPending()) {
            flushBatch();
        }
    }
}

void VtStream::onPtyData(const QByteArray &data) {
    // Feed the parser. Its action-callback appends to m_pending (set up in
    // start()). This runs synchronously on the worker; no cross-thread hop.
    m_sgrResetPending = feedRead(*m_parser, m_pending, data, m_sgrResetPending);

    // Fast path: if we're over either threshold, flush immediately so
    // the GUI sees output with sub-frame latency on heavy streams.
    if (static_cast<int>(m_pending.actionCount()) >= kFlushActions ||
        m_pending.rawSize() >= kFlushBytes) {
        flushBatch();
    } else {
        // Otherwise coalesce — next event-loop turn fires a single flush
        // for multiple small reads (typical of a shell prompt echoing
        // keystrokes). sub-ms on an idle worker; naturally deferred under
        // heavy load, which is the batching we want.
        scheduleFlush();
    }
}

bool VtStream::feedRead(VtParser &parser, VtBatchBuilder &pending,
                        const QByteArray &data, bool owed) {
    const auto feed = [&](const QByteArray &bytes) {   // kept alive by the caller
        pending.beginFeed(bytes);
        parser.feed(bytes.constData(), static_cast<int>(bytes.size()));
        pending.endFeed();
    };
    // While a reset is owed, the read goes in a byte at a time, so the reset
    // lands the moment the half-read sequence ends: ahead of the prompt that
    // usually follows it in the same read, not after it.
    qsizetype from = 0;
    while (owed) {
        if (feedSgrResetIfAtGround(parser, pending)) {
            owed = false;
            break;
        }
        if (from >= data.size()) break;
        const QByteArray one = data.mid(from, 1);
        feed(one);
        ++from;
    }
    if (from == 0) {
        feed(data);
    } else if (from < data.size()) {
        const QByteArray rest = data.mid(from);
        feed(rest);
    }
    return owed;
}

bool VtStream::feedSgrResetIfAtGround(VtParser &parser, VtBatchBuilder &pending) {
    if (!parser.atGround()) return false;
    static const QByteArray kReset = QByteArrayLiteral("\033[0m");
    pending.beginFeed(kReset);
    parser.feed(kReset.constData(), static_cast<int>(kReset.size()));
    pending.endFeed();
    return true;
}

void VtStream::onForegroundProgramExited() {
    if (!m_parser) return;
    m_sgrResetPending = !feedSgrResetIfAtGround(*m_parser, m_pending);
    if (!m_sgrResetPending) scheduleFlush();
}

void VtStream::scheduleFlush() {
    if (m_flushScheduled) return;
    m_flushScheduled = true;
    QTimer::singleShot(0, this, &VtStream::onFlushTimer);
}

void VtStream::onFlushTimer() {
    m_flushScheduled = false;
    if (hasPending()) {
        flushBatch();
    }
}

void VtStream::flushBatch() {
    // Back-pressure: if GUI hasn't caught up, pause reads and hold the
    // buffered input. Next drainAck() will trigger another flush attempt.
    if (m_inFlightBatches >= kMaxInFlight) {
        if (!m_readPaused && m_pty) {
            m_readPaused = true;
            m_pty->setReadEnabled(false);
        }
        return;
    }

    VtBatchPtr b = takeBatch();
    ++m_inFlightBatches;
    // Implicit shared_ptr<VtBatch> → shared_ptr<const VtBatch> on the
    // signal carrier. Qt copies the smart-pointer across the queued
    // connection, not the underlying VtBatch — so `actions` and
    // `rawBytes` are NOT deep-copied on the worker→GUI hop.
    emit batchReady(b);
}

VtBatchPtr VtStream::takeBatch() {
    auto b = std::make_shared<VtBatch>();
    // On the heap batch that ships, so the run pointers into rawBytes
    // stay valid across the queued hop (VtBatch).
    m_pending.takeInto(*b);
    b->clearSelectionHint = m_pendingClearSelection;
    b->wallClockMs = m_wallClock.elapsed();
    b->images = std::move(m_pendingImages);

    m_pendingImages.clear();  // ensure moved-from vector is empty
    m_pendingClearSelection = false;
    return b;
}

void VtStream::onPtyFinished(int exitCode) {
    // Flush anything still buffered so the shell's final output reaches
    // the GUI before the finished signal.
    if (hasPending()) {
        // Force a flush even if over the back-pressure cap — the PTY is
        // done, there's no more input coming.
        VtBatchPtr b = takeBatch();
        emit batchReady(b);
    }
    emit finished(exitCode);
}
