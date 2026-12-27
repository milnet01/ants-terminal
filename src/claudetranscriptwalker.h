// Walks a Claude Code transcript event by event, skipping what does not belong
// to the session itself.

#pragma once

#include <algorithm>

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <atomic>
#include <iterator>
#include <memory>
#include <utility>

// ANTS-1261 — shared Claude Code transcript walker.
//
// `ClaudeTaskListTracker` (TodoWrite / TaskCreate plans) and
// `ClaudeBgTaskTracker` (run_in_background launches), through
// `parseIncremental` / `walkFrom`, parse *different* event payloads, but
// both walked the JSONL transcript with byte-identical scaffolding — the 16 MiB tail cap, the
// blank-line / non-object skip, and the isSidechain / isCompactSummary
// gating — and that shared prologue had begun to drift between the two
// copies. This factors the walk + gating into one place; each tracker
// plugs in its own per-event handler.
//
// Pure (Qt6::Core only) so the two tracker consumers and their feature
// tests share one implementation, mirroring claudecontent.h (ANTS-2002).
namespace ClaudeTranscript {

// The cold walk reads at most this tail of a transcript (INV-5).
inline constexpr qint64 kMaxWalkBytes = 16LL * 1024 * 1024;

// ANTS-7317 — cold walks run in this process, so a test can show that trackers
// sharing a transcript read it once.
inline std::atomic<int> coldWalks{0};

// ANTS-1341 — parse an ISO-8601-with-ms timestamp string into epoch ms.
// Returns 0 on empty / unparseable input — fail-soft so a missing or
// malformed timestamp never drops user-visible work from the abandonment
// filter.
inline qint64 parseIsoMs(const QString &ts) {
    if (ts.isEmpty()) return 0;
    const QDateTime dt = QDateTime::fromString(ts, Qt::ISODateWithMs);
    return dt.isValid() ? dt.toMSecsSinceEpoch() : 0;
}

// ANTS-5050 — a resumable position in one transcript.
//
// `offset` is the byte position up to which COMPLETE lines have been
// consumed; `latestEventMs` is the clock `walk` would have returned for
// everything consumed so far; `primed` distinguishes "nothing read yet" from
// "read, and legitimately at offset 0" (an empty file).
//
// Held by the trackers across rescans alongside their accumulated parse
// state. The two must be reset together — a cursor without its accumulator
// resumes into a half-built list.
struct Cursor {
    qint64 offset = 0;
    qint64 latestEventMs = 0;
    bool   primed = false;
};

// ANTS-5050 INV-4 — may `cur` be resumed against the file at `path`?
//
// False on an unprimed cursor, on a file shorter than the offset (truncated,
// or replaced by something smaller), and when the byte before the offset is
// not a newline (rewritten in place rather than appended to). A false answer
// obliges the caller to clear its accumulator before walking, because the
// walk will then start from the beginning.
//
// This is the staleness test ANTS-1500's `since_cursor` uses for the
// scrollback ring, applied to a file offset: when the cursor cannot be
// trusted, fall back to the full read rather than guessing. That is what
// keeps truncation, replacement and rotation a single branch.
inline bool canResume(const QString &path, const Cursor &cur) {
    if (!cur.primed || cur.offset <= 0) return false;
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) return false;
    if (file.size() < cur.offset) return false;
    if (!file.seek(cur.offset - 1)) return false;
    char prev = 0;
    return file.read(&prev, 1) == 1 && prev == '\n';
}

// The caller's half of canResume: when `cur` cannot resume against `path`,
// clear it and the accumulator built from it, together.
template <typename Accum>
void resetIfStale(const QString &path, Cursor &cur, Accum &acc) {
    if (canResume(path, cur)) return;
    cur = {};
    acc = {};
}

// Walk the transcript from `cur`, invoking `handler(ev, evMs)` per surviving
// event and advancing `cur` over what it consumed. Both trackers call this;
// `walk` below is called only by a test.
//
// Gating applied before the handler fires, in this exact order (the order
// is load-bearing — see ANTS-2115 below):
//   • 16 MiB tail cap. On an over-cap file the head is dropped and the
//     first (likely-truncated) line discarded; only old already-finished
//     entries are lost, which is acceptable for both trackers.
//   • blank lines and non-object JSON lines skipped.
//   • isSidechain events skipped entirely — a subagent's inline turns
//     never count toward the parent session, and (ANTS-2115) they do NOT
//     advance the returned latest-event clock: a long-running subagent
//     must not look like parent wall-clock progress.
//   • the latest-event clock then advances over the event — INCLUDING an
//     isCompactSummary event. A `/compact` pause is a genuine wall-clock
//     gap in the parent's own stream, so a task stranded just before a
//     compact must stay eligible for the abandonment threshold
//     (ANTS-2115 / ANTS-1327).
//   • isCompactSummary events are then skipped (they carry a synthetic
//     conversation summary with no tool_use payload) — so the handler
//     never sees them, but their timestamp has already been counted.
//
// Two rules apply to the cursor (ANTS-5050):
//
//   • INV-1 — only COMPLETE lines are consumed. Claude appends to the
//     transcript continuously, so a read can land mid-line; the cursor stops
//     at that line's first byte and the line is parsed once it is complete.
//     Advancing past it would drop it permanently.
//   • INV-5 — the 16 MiB tail cap is a COLD-walk rule. A resumed walk starts
//     at the cursor and reads to EOF, so an append is never skipped for
//     sitting below the cap.
//
// A caller resuming MUST first call `resetIfStale` (or check `canResume` and,
// on false, clear both the cursor and its own accumulator): this function walks from the beginning
// whenever the cursor is not primed, and a stale offset it was handed anyway
// would resume into the wrong file.
//
// ANTS-6321 — every line of a helper agent's own transcript carries
// isSidechain, so a caller walking one of those files passes Keep.
enum class Sidechains { Skip, Keep };

// ANTS-5416 — read past the rest of the current line in bounded chunks.
// True once its newline is consumed; false at end of file, where the line is
// still being written.
inline bool skipRestOfLine(QFile &file) {
    constexpr qint64 kChunk = 1024 * 1024;
    while (!file.atEnd()) {
        const QByteArray chunk = file.readLine(kChunk);
        if (chunk.endsWith('\n')) return true;
        if (chunk.isEmpty()) return false;
    }
    return false;
}

// Whether a `user` record is a message to Claude rather than a tool's result.
inline bool isPrompt(const QJsonObject &record) {
    if (record.value(QStringLiteral("isMeta")).toBool()) return false;
    const QJsonValue content =
        record.value(QStringLiteral("message")).toObject().value(QStringLiteral("content"));
    if (content.isString()) return true;
    const QJsonArray blocks = content.toArray();
    return std::any_of(blocks.cbegin(), blocks.cend(), [](const QJsonValue &b) {
        return b.toObject().value(QStringLiteral("type")).toString() == QLatin1String("text");
    }) && std::none_of(blocks.cbegin(), blocks.cend(), [](const QJsonValue &b) {
        return b.toObject().value(QStringLiteral("type")).toString() == QLatin1String("tool_result");
    });
}

// A cursor at the first whole line of the file's last `bytes`, for a caller that
// needs only the newest events. Unprimed, so a walk from it reads all it may,
// when the file is no longer than that.
inline Cursor cursorNearEnd(const QString &path, qint64 bytes) {
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly) || file.size() <= bytes
        || !file.seek(file.size() - bytes) || !skipRestOfLine(file))
        return {};
    Cursor cur;
    cur.offset = file.pos();
    cur.primed = true;
    return cur;
}

template <typename Handler>
void walkFrom(const QString &path, Cursor &cur, Handler &&handler,
              Sidechains sidechains = Sidechains::Skip) {
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) return;

    const bool resuming = cur.primed && cur.offset > 0;
    if (resuming) {
        if (!file.seek(cur.offset)) return;
    } else {
        const qint64 size = file.size();
        if (size > kMaxWalkBytes) {
            if (!file.seek(size - kMaxWalkBytes)) return;
            file.readLine();  // discard the (likely-truncated) first line
        }
        cur.latestEventMs = 0;
        cur.offset = file.pos();
        ++coldWalks;
    }

    while (!file.atEnd()) {
        const qint64 lineStart = file.pos();
        // ANTS-5416 — no line is read past the cold walk's window. A longer
        // one could never be parsed cold either, so it is skipped whole.
        const QByteArray rawLine = file.readLine(kMaxWalkBytes);
        if (!rawLine.endsWith('\n') && !file.atEnd()) {  // hit the cap
            if (!skipRestOfLine(file)) {  // INV-1: still being written
                cur.offset = lineStart;
                break;
            }
            cur.offset = file.pos();
            continue;
        }
        // INV-1 — a line with no terminator is still being written. Leave the
        // cursor before it and stop; the next walk sees it whole.
        if (!rawLine.endsWith('\n')) {
            cur.offset = lineStart;
            break;
        }
        cur.offset = file.pos();

        const QByteArray trimmed = rawLine.trimmed();
        if (trimmed.isEmpty()) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed);
        if (!doc.isObject()) continue;
        const QJsonObject ev = doc.object();

        if (sidechains == Sidechains::Skip
            && ev.value(QStringLiteral("isSidechain")).toBool()) continue;

        const qint64 evMs =
            parseIsoMs(ev.value(QStringLiteral("timestamp")).toString());
        if (evMs > cur.latestEventMs) cur.latestEventMs = evMs;

        if (ev.value(QStringLiteral("isCompactSummary")).toBool()) continue;

        handler(ev, evMs);
    }
    cur.primed = true;
}

// ANTS-5050 INV-9, ANTS-7317 — one transcript's walk state: the cursor and the
// accumulator built from it, reset together and only together.
template <typename Accum>
struct WalkState {
    Cursor cursor;
    Accum  acc;
};

// The walk state of each transcript, by path, for one kind of accumulator.
//
// acquire() hands every caller the SAME state for a path, so trackers bound to
// one transcript — a second pane, a tab switch back, or the tab tracker beside
// the status bar's tracker — walk and fold each append once, and none copies
// the accumulator. Keyed by path, so no path resumes against another file's
// offset, and `canResume` still decides whether a state's cursor holds.
//
// A state lives while a tracker holds it. Besides those, the kMaxPaths most
// recently acquired are kept for a later re-bind. GUI-thread only, like the
// trackers that hold one.
template <typename Accum>
class WalkCache {
public:
    using State = WalkState<Accum>;
    static constexpr int kMaxPaths = 8;

    // The state for `path`; null for an empty path.
    std::shared_ptr<State> acquire(const QString &path) {
        if (path.isEmpty()) return {};
        std::shared_ptr<State> state = m_held.value(path).lock();
        if (!state) {
            state = std::make_shared<State>();
            m_held.insert(path, state);
        }
        for (int i = 0; i < m_recent.size(); ++i) {
            if (m_recent.at(i).first == path) {
                m_recent.removeAt(i);
                break;
            }
        }
        m_recent.prepend({path, state});
        while (m_recent.size() > kMaxPaths) m_recent.removeLast();
        for (auto it = m_held.begin(); it != m_held.end();)
            it = it->expired() ? m_held.erase(it) : std::next(it);
        return state;
    }

private:
    QHash<QString, std::weak_ptr<State>> m_held;                  // every live state
    QList<std::pair<QString, std::shared_ptr<State>>> m_recent;  // most recent first
};

// The one cache for each kind of accumulator.
template <typename Accum>
WalkCache<Accum> &walkCache() {
    static WalkCache<Accum> cache;
    return cache;
}

// Walk the Claude Code JSONL transcript at `path`, invoking
// `handler(ev, evMs)` once per surviving event in document order. `ev` is
// the parsed event object; `evMs` is that event's own timestamp (epoch
// ms, 0 if absent). Returns the latest timestamp seen across all
// non-sidechain events (0 if none parseable) — the task-list tracker uses
// it as the deterministic reference time for its abandonment threshold;
// the bg-task tracker ignores it.
//
// The gating applied before the handler fires is documented at walkFrom.
//
// `evMs` is parsed for every surviving event even when the handler does
// not consult it (the bg tracker). The parse is a cheap fail-soft
// QDateTime::fromString and the trackers run on debounced file changes,
// so owning the clock here — rather than duplicating the timestamp logic
// in each handler — keeps the ANTS-2115 ordering in one tested place.
//
// It is expressed over `walkFrom` with a fresh cursor so the gating and
// the tail cap have exactly one implementation — ANTS-1261 exists
// because two copies of this prologue drifted, and adding an incremental
// variant beside it would have recreated that.
template <typename Handler>
qint64 walk(const QString &path, Handler &&handler) {
    Cursor cur;
    walkFrom(path, cur, std::forward<Handler>(handler));
    return cur.latestEventMs;
}

}  // namespace ClaudeTranscript
