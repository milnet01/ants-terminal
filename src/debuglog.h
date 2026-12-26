// The debug log: which categories are on, and writing their lines to a file.

#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <atomic>
#include <mutex>
#include <utility>

// DebugLog — centralized debug logging for Ants Terminal.
//
// Enabled via env var `ANTS_DEBUG=<categories>` at launch, or
// toggled at runtime via Tools → Debug menu. Writes timestamped
// lines to `~/.local/share/ants-terminal/debug.log` (plus stderr
// when the env var was set — keeps `2>` redirection useful).
//
// Categories are an enum bitmask; multiple can be active at once.
// Log sites use the ANTS_LOG(category, format, ...) macro so the
// hot path is a single bit-test when the category is disabled.
class DebugLog {
public:
    // A new category also needs a row in kCategoryTable (debuglog.cpp);
    // without one it is missing from the menu and logs as "?".
    enum Category : quint32 {
        None       = 0,
        Paint      = 1u << 0,  // QPaintEvent / UpdateRequest / LayoutRequest
        Events     = 1u << 1,  // focus / key / mouse / resize / general QEvent
        Input      = 1u << 2,  // keystrokes + mouse events routed to terminal
        Pty        = 1u << 3,  // PTY reads/writes/resize
        Vt         = 1u << 4,  // VT parser actions + grid mutations
        Render     = 1u << 5,  // paintEvent latency + glyph cache stats
        Plugins    = 1u << 6,  // Lua plugin events + calls
        Network    = 1u << 7,  // AI endpoint requests, SSH, git subprocess
        Config     = 1u << 8,  // config load/save/change
        Audit      = 1u << 9,  // audit-dialog tool invocations + findings
        Claude     = 1u << 10, // Claude Code integration (hooks, detection, transcript)
        Signals    = 1u << 11, // Qt signal-slot firings of tracked signals
        Shell      = 1u << 12, // OSC 133 / shell integration / HMAC verification
        Session    = 1u << 13, // session persistence save/restore
        Perf       = 1u << 14, // event-loop stalls, slow handlers, budget overruns
        Scrollback = 1u << 15, // ANTS-1118 — scrollback pin / m_scrollOffset / overwrite-during-stream traces
        AutoSwitch = 1u << 16, // ANTS-1976 — auto-model switcher per-tick gate evaluation + switch decision
        All        = 0xFFFFFFFFu,
    };

    // Parse a comma-separated list of category names (case-insensitive)
    // into a bitmask. Recognised tokens are the lowercased enum names,
    // "all" (every category) and "none" or "off" (no category); unknown
    // tokens are ignored. Parsing stops at the first "all", "none" or
    // "off", so "paint,off" gives 0 and "paint,all" gives All. A whole
    // spec that is a number is the legacy form: 1 is paint, 2 or more is
    // paint and events, anything lower is none.
    static quint32 parseCategories(const QString &spec);

    // Active categories. Modified at runtime via the menu.
    static quint32 active();
    static void setActive(quint32 mask);
    static bool enabled(Category c) { return (active() & c) != 0; }

    // Log file path, created when a category is first switched on. Fixed
    // location: ~/.local/share/ants-terminal/debug.log.
    static QString logFilePath();

    // Delete debug.log and debug.log.1; debug.log is recreated at once if a
    // category is still on, including after a failed rotation turned file
    // logging off. Safe to call at any time.
    static void clear();

    // Write one line. Prefer ANTS_LOG, which skips building the message when
    // the category is off; a direct call is safe, as write() drops a category
    // that is off. ANTS_LOG_ALWAYS passes None, which that check never drops.
    static void write(Category c, const QString &message);

    // Available category names (for the menu builder).
    static QStringList categoryNames();
    static Category categoryFor(const QString &name);
    static const char *nameFor(Category c);

    // ANTS-5093 — make a peer-supplied string safe inside one log line
    // (CWE-117). A control character (C0, DEL, C1) becomes \xHH and a Unicode
    // line or paragraph separator becomes \uHHHH, so none can start a forged
    // line or drive a terminal that later shows the log. A backslash is
    // doubled so escaped and literal text stay distinguishable. write()
    // applies it to every message, so a call site must not escape again.
    static QString escapeForLog(const QString &s);

private:
    // Open the log file. Caller must hold s_mutex. Idempotent — does
    // nothing if `s_active == 0`, `s_file.isOpen()`, or a rotation failed
    // (file logging is then off until clear()). Called by setActive
    // (first activation), clear (after deleting the file) and write (after
    // another instance moved the file, and to rotate past kMaxLogBytes).
    static void openLogFileLocked();

    static std::mutex s_mutex;
    static QFile s_file;
    // RC-45 (audit 2026-09-26) — atomic: every ANTS_LOG call site reads it
    // unlocked, while setActive() writes it under s_mutex.
    static std::atomic<quint32> s_active;
    static bool s_alsoStderr;
};

// StallGuard — RAII wall-clock guard for UI-thread handlers (ANTS-3461).
//
// When DebugLog::Perf is active, measures the enclosing scope and logs a
// "STALL" line (at Perf level) if it runs at least thresholdMs. Zero-cost
// when Perf is off: the QElapsedTimer is never started, so construction is
// a single bit-test and destruction an isValid() check — no clock read, no
// formatting. Exists to catch the multi-second paintEvent / onVtBatch
// freezes that could not be reproduced interactively, and to confirm which
// fix removed them.
//
//   StallGuard g("paintEvent");
//   if (g.armed()) g.setContext(QByteArray::asprintf(" grid=%dx%d", r, c));
//
class StallGuard {
public:
    explicit StallGuard(const char *label, int thresholdMs = 50)
        : m_label(label), m_thresholdMs(thresholdMs) {
        if (DebugLog::enabled(DebugLog::Perf)) m_timer.start();
    }
    ~StallGuard() {
        if (!m_timer.isValid()) return;  // Perf off — nothing was measured
        const qint64 ms = m_timer.elapsed();
        if (ms >= m_thresholdMs) {
            DebugLog::write(DebugLog::Perf,
                QString::asprintf("STALL %s took %lld ms%s", m_label,
                    static_cast<long long>(ms),
                    m_context.isEmpty() ? "" : m_context.constData()));
        }
    }

    // True only while Perf logging is armed. Guard context building with it
    // so the QByteArray::asprintf never runs when Perf is off.
    bool armed() const { return m_timer.isValid(); }

    // Attach caller context appended verbatim to the STALL line (include a
    // leading space, e.g. " actions=42 grid=40x160").
    void setContext(QByteArray ctx) { m_context = std::move(ctx); }

    StallGuard(const StallGuard &) = delete;
    StallGuard &operator=(const StallGuard &) = delete;

private:
    const char *m_label;
    int m_thresholdMs;
    QElapsedTimer m_timer;  // invalid until start(); isValid() == armed
    QByteArray m_context;
};

// Single-point macro so sites are zero-cost when the category is off.
// Usage: ANTS_LOG(DebugLog::Paint, "widget=%s rect=%dx%d", cls, w, h);
// ANTS-1367: __VA_OPT__ is the C++20 conforming way to swallow the
// trailing comma when __VA_ARGS__ is empty; the older GNU `, ##__VA_ARGS__`
// triggers -Wgnu-zero-variadic-macro-arguments.
#define ANTS_LOG(cat, fmt, ...) \
    do { \
        if (DebugLog::enabled(cat)) { \
            DebugLog::write(cat, QString::asprintf(fmt __VA_OPT__(,) __VA_ARGS__)); \
        } \
    } while (0)

// Convenience: log a message always (ignores category filter).
#define ANTS_LOG_ALWAYS(fmt, ...) \
    DebugLog::write(DebugLog::None, QString::asprintf(fmt __VA_OPT__(,) __VA_ARGS__))
