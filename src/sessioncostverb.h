#pragma once

// session_cost (ANTS-5698) — the seam below the handler: a session's context
// rent, read from its transcript. Contract: tests/features/session_cost/spec.md.
// Its own translation unit so a test links it without RemoteControl
// (docs/standards/mcp-tools.md § Tests). The clock is a parameter so a test
// can pin it.

#include <QFileInfo>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

namespace SessionCost {

inline constexpr int kDefaultTop = 8;
inline constexpr int kMaxTop = 50;
// A transcript written within this window counts as an active session.
inline constexpr qint64 kActiveWindowMs = 10LL * 60 * 1000;

// The harness's folder name for a cwd: every character outside ASCII
// letters and digits becomes '-'.
QString folderNameFor(const QString &cwd);

// The transcript folder for `cwd`, else for its nearest ancestor that has one,
// trying `projectsDirs` in order at each level; empty when none has one.
// session_cost and run_trace both resolve through it (ANTS-6271).
QString folderFor(const QStringList &projectsDirs, const QString &cwd);

// True when `id` has the shape of a session or helper-agent id.
bool isSessionId(const QString &id);

// ANTS-6189 — helper agents' transcripts under `folder`, matching `glob`:
// <session>/subagents/agent-<id>.jsonl.
QFileInfoList agentTranscripts(const QString &folder, const QString &glob);

// The transcript file for session id `id` in `folder`: a helper agent's
// (`agent-...`) is the first one found under a session's subagents folder,
// empty when none exists; any other id is `folder/<id>.jsonl`, whether or
// not the file exists. session_cost and run_trace both resolve through it (ANTS-7435).
QString transcriptPathFor(const QString &folder, const QString &id);

// ANTS-4937 — the tool-use ids in helper agent `agent`'s transcript
// ("agent-<id>" or the bare id), for the project at `cwd`. Empty with *refusal
// set when `cwd` is empty, or `agent` is no id or has no transcript.
QSet<QString> agentToolUses(const QStringList &projectsDirs, const QString &cwd,
                            const QString &agent, QJsonObject *refusal);

// The most recently written of `files`, and how many of the others were written
// within kActiveWindowMs of `nowMs`. `path` is empty when `files` is.
struct Newest {
    QString path;
    int othersActive = 0;
};
Newest newestOf(QFileInfoList files, qint64 nowMs);
// newestOf() over the main sessions of `folder` (no helper agents).
Newest newestSession(const QString &folder, qint64 nowMs);

// ANTS-6272 — which transcript lines carry a message's usage, for
// session_cost and run_trace alike. The harness writes one assistant line per
// content block, each with the whole message's usage, so a message counts
// once by its id; a line with no id or no usage carries none. A helper agent's
// line copied into a main transcript (isSidechain) is not the session's,
// unless `sidechainIsOwn`: the transcript is the agent's own (ANTS-6189).
enum class UsageLine { None, Duplicate, Counted };
UsageLine messageUsage(const QJsonObject &entry, bool sidechainIsOwn,
                       QSet<QString> &seen, QJsonObject *usage);
// True for a helper agent's own transcript, <session>/subagents/agent-*.jsonl.
bool isAgentTranscript(const QString &transcriptPath);

// Where the harness keeps transcripts: $CLAUDE_CONFIG_DIR/projects when that
// is set, then ~/.claude/projects. Read by the handlers, not by run(), so a
// test passes its own list.
QStringList projectsDirs();

// ANTS-6826 — the model price file, share/ants-terminal/model-prices.json.
// `error` is empty when it loaded; it names the file when it did not.
struct Prices {
    QString path;
    QString read;            // the date the prices were read from the pricing page
    QJsonObject models;      // model id -> prices, USD per million tokens
    QJsonObject geo;         // inference_geo -> multiplier
    QString error;
};
Prices loadPrices(const QString &path);
// The installed price file: beside the binary's share/ directory, then
// /usr/local/share and /usr/share. Read by the handler, not by run(), so a
// test passes its own; the handler loads it on every call (hot reload).
QString pricesFile();

// INV-17, INV-18 — one request's cost in USD, from its `usage` object. A
// request with no tokens costs nothing whatever its model (the harness writes
// `<synthetic>` lines so). Otherwise a request the price file cannot price adds
// its label to `unpriced` and returns 0.
double requestCost(const QJsonObject &us, const QString &model, const Prices &prices,
                   QSet<QString> *unpriced);

// The whole report for one transcript (INV-1 to INV-3, INV-10 to INV-15),
// with its estimated cost at `prices` (INV-17, INV-18). `top` caps each list.
QJsonObject analyse(const QString &transcriptPath, int top, const Prices &prices = {});

// Resolves the transcript from cwd and args (INV-4, INV-5), then analyse();
// `include_agents` adds the helper agents (INV-16, INV-19) and
// `include_descendants` those the asked-for one started (INV-20).
// `projectsDirs` are tried in order; `nowMs` dates "active".
QJsonObject run(const QStringList &projectsDirs, const QString &cwd,
                const QJsonObject &args, qint64 nowMs, const Prices &prices = {});

}  // namespace SessionCost
