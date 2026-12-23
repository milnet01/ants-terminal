#pragma once

#include <QByteArray>
#include <QObject>
#include <QSocketNotifier>
#include <sys/types.h>

#include <atomic>

class Pty : public QObject {
    Q_OBJECT

public:
    // Cap on the EAGAIN write queue. Public so VtStream caps what queues
    // behind a stalled paste at the same size (ANTS-5415).
    static constexpr qsizetype MAX_PENDING_WRITE_BYTES = 4 * 1024 * 1024;
    // ANTS-7328 — the most one read wake drains, plus the read that crosses
    // it, before it returns to the event loop, so a keystroke queued behind
    // a flood is written promptly. The read notifier is level-triggered, so
    // the rest is read next wake. Public for its test.
    static constexpr int kReadBudgetBytes = 64 * 1024;

    explicit Pty(QObject *parent = nullptr);
    ~Pty() override;

    // ANTS-8037 — the tab's id for its shell's OSC 133 markers, exported as
    // ANTS_OSC133_TAB. Set before start(); empty sets nothing.
    void setOsc133TabId(const QByteArray &id) { m_osc133TabId = id; }
    bool start(const QString &shell = QString(), const QString &workDir = QString(),
               int rows = 24, int cols = 80);
    // The shell start() runs for `shell`: it, else $SHELL, else the passwd
    // entry, else /bin/bash.
    static QString resolveShell(const QString &shell);
    // ANTS-4456 — read on the GUI thread (TerminalWidget::ptyChildPid),
    // written on this object's own worker thread. See the member.
    pid_t childPid() const { return m_childPid.load(std::memory_order_relaxed); }
    // Toggle the read notifier without tearing it down. Used by VtStream
    // for back-pressure: when the parse-batch queue is full, reads pause
    // so the kernel buffer applies natural flow control to the child
    // process; when the GUI drains a batch, reads re-enable.
    void setReadEnabled(bool enabled);

    // ANTS-5135 — does the pty's foreground process group show that a
    // foreground program has just EXITED? `fg` is tcgetpgrp()'s answer,
    // `shellPgid` the forkpty child's pgid (that child calls setsid(), so its
    // pgid is its pid), and `lastSeen` the previous sample, updated in place.
    //
    // True only on the TRANSITION back to the shell: something else held the
    // foreground and now the shell does. Steady state is false either way, so
    // an idle shell does not reset on every read, and a program still running
    // does not reset mid-output. The first sample can never fire it, because
    // `lastSeen` starts -1 — otherwise a terminal opening with the shell
    // already idle would reset on its very first read.
    //
    // Static and free of member state so the state machine is testable
    // without a pty: tests/features/pty_foreground_attr_reset/spec.md.
    static bool foregroundReturnedToShell(pid_t fg, pid_t shellPgid,
                                          pid_t &lastSeen);

    // ANTS-4272 — true only when tcgetattr(fd) succeeds and the PTY is not
    // at a password prompt: ECHO clear with ICANON set. A shell at its prompt
    // clears both, so ECHO alone does not mark a password. On Linux a pty
    // master reports the slave's termios.
    static bool keysShareable(int masterFd);
    // ANTS-4272 — where onReadReady stores keysShareable() on every read.
    // Owned by VtStream; read on the GUI thread.
    void setKeysShareableSink(std::atomic<bool> *sink) { m_keysShareableSink = sink; }

    // ANTS-5075 — true when no bytes wait in the EAGAIN queue. A paste is fed
    // one slice at a time, each only once this is true (VtStream::feedPaste).
    bool writeQueueEmpty() const { return m_pendingWrite.isEmpty(); }

public slots:
    // `write` and `resize` are slots so they can be invoked cross-thread
    // via QMetaObject::invokeMethod with Qt::QueuedConnection (for writes)
    // or Qt::BlockingQueuedConnection (for resize, which must synchronise
    // with the next paint on the GUI side).
    void write(const QByteArray &data);
    // ANTS-7203 — xpixel/ypixel: the text area in device pixels.
    void resize(int rows, int cols, int xpixel, int ypixel);

signals:
    void dataReceived(const QByteArray &data);
    void finished(int exitCode);
    // Emitted whenever bytes handed to write() can never reach the PTY: the
    // pending-write queue is full (> MAX_PENDING_WRITE_BYTES), an EAGAIN
    // remainder is over that cap, or a write or drain fails fatally (a dead
    // master). Callers can use this to alert the user (ANTS-1349, ANTS-4456).
    void writeLost(qint64 byteCount);
    // ANTS-5075 — the EAGAIN queue has just been written out in full.
    void writeDrained();
    // ANTS-5135 — a foreground program has just exited (see
    // foregroundReturnedToShell). Emitted before the dataReceived of the same
    // wake; VtStream answers with an SGR reset (ANTS-6658).
    void foregroundProgramExited();

private slots:
    void onReadReady();
    void onWriteReady();
    // ANTS-8070 — the shell has exited. A program it left in the background
    // can hold the terminal open, and then the read EOF never comes.
    void onShellExited();

private:
    // ANTS-6658 — the EOF reap. A child not yet reapable is polled again
    // every kEofReapRetryMs, up to kEofReapRetries times, then finished(-1).
    void reapAndFinish(int retriesLeft);
    // Parent side of start(): the master goes non-blocking, then the
    // read and write notifiers. False (and the child is hung up) on failure.
    bool watchMaster();
    // Finishes once the shell's last output has been read: nothing is waiting,
    // or kShellTailBytes came after the exit, more than the kernel can have
    // held, so what follows is another program's.
    void finishAfterTail();
    static constexpr qint64 kShellTailBytes = 1024 * 1024;
    static constexpr int kEofReapRetries = 50;
    static constexpr int kEofReapRetryMs = 10;  // 50 × 10 ms = 500 ms at most

    // The write loop shared by write() and onWriteReady(): writes until all
    // `len` bytes are out or a write fails with anything but EINTR, and
    // returns the count written. On an early stop errno says why; a write
    // that makes no progress reports EIO.
    qsizetype writeSome(const char *buf, qsizetype len);

    int m_masterFd = -1;
    // ANTS-4456 — atomic because two threads use it: reapAndFinish, on the
    // parse worker, sets it to -1 once the child is reaped, while GUI-side
    // readers open /proc/<pid>. A read that misses the clear consults a PID
    // the kernel may already have recycled. Relaxed
    // ordering is enough — the value stands alone and guards no other
    // state. Contract: tests/features/pty_childpid_atomic/spec.md.
    std::atomic<pid_t> m_childPid{-1};
    // ANTS-5135 — previous tcgetpgrp() sample. -1 until the first read, and
    // reset to -1 whenever the syscall cannot answer, which costs at most one
    // missed transition and can never invent one.
    pid_t m_lastForegroundPgid = -1;
    std::atomic<bool> *m_keysShareableSink = nullptr;
    QByteArray m_osc133TabId;
    QSocketNotifier *m_readNotifier = nullptr;
    // ANTS-5026 — set when onReadReady handles EOF. No read, reap or
    // re-enable happens after it.
    bool m_readEof = false;
    QSocketNotifier *m_writeNotifier = nullptr;
    // A pidfd on the shell, readable once it has exited. -1 where the kernel
    // has none (before Linux 5.3); the read EOF alone ends the tab there.
    int m_shellExitFd = -1;
    QSocketNotifier *m_shellExitNotifier = nullptr;
    // Bytes read since the shell exited; -1 while it runs.
    qint64 m_bytesAfterExit = -1;
    // Bytes accepted by ::write() but not yet flushed to the kernel's
    // PTY buffer (master side returned EAGAIN). Drained by onWriteReady
    // when the kernel signals writability. See
    // tests/features/pty_write_eagain_queue/spec.md.
    QByteArray m_pendingWrite;
};
