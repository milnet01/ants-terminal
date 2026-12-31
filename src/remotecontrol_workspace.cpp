// ANTS-3833 TU 8/31 — Workspace and code index verbs.
#include "remotecontrol.h"
#include "mcprefusal.h"
#include "mutationprobe.h"   // ANTS-4398
#include "mutationjournal.h" // ANTS-5096
#include "processdrain.h"   // ANTS-6497
#include "processgroup.h"   // ANTS-5038
#include "findsources.h"
#include "remotecontrol_internal.h"
#include "rgdiagnosis.h"   // ANTS-4650 — why rg did not start
#include "wrapmatch.h"   // ANTS-4547 — the wrapped-quotation matching rule
#include "searchprefilter.h"   // ANTS-6245 — the timeout fallback's skip list
#include "gitwrap.h"
#include "buildtargets.h"        // ANTS-3745 — build_target_for engine
#include "fileoutline.h"
#include "readlog.h"
#include "sessionload.h"
#include "readregion.h"
#include "mcpspill.h"        // ANTS-2094 — read_spill
#include "applyedits.h"
#include "codebaseindex.h"
#include "cochangefamily.h"   // ANTS-3368 — co_change_family pure seam
#include "config.h"
#include "pathvalidation.h"
#include "projectsettings.h"   // ANTS-3716 — cited_by's default scope
#include "resolvedroot.h"
#include "debuglog.h"
#include "secureio.h"
#include "hostexec.h"   // ANTS-5527 — tools run on the host inside a Flatpak
#include <QDir>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QSaveFile>
#include <QStringDecoder>
#include <QCryptographicHash>
#include <QMap>
#include <QProcessEnvironment>
#include <QSet>
#include <algorithm>
#include <functional>
#include <limits>
#include <optional>

using namespace rcdetail;  // ANTS-3833

// ANTS-1248: workspace_search — structured ripgrep wrapper for MCP +
// IPC. Replaces `Bash grep -rn 'pattern' src/` with a server-clamped
// {matches[], truncated} envelope. ~6-15 K tokens saved
// per typical "investigate a bug" session.
//
// Process model (cmdWorkspaceSearch, below; this block holds its constants
// and pattern helpers):
// HostExec::start("rg", argv) — argv-only, no shell interpolation (INV-3).
// ProcessDrain::run reads stdout under the wall budget and ends an overrun
// with SIGTERM, then SIGKILL after kWorkspaceSearchKillGraceMs (INV-5).
// Stderr capped at 4 KiB and surfaced only in the ok:false branch
// to avoid path enumeration on the ok:true path (INV-8).
namespace rcdetail {
// ANTS-1565: default budget raised from 2 s (ANTS-1248) to 5 s — the
// pre-rg setup (gitignore parse, glob expansion, ANTS-1501 dedup
// grouping) is a fixed-cost floor that left the original 2 s ceiling
// tight on > 2 k-file projects. Callers can override via the new
// `timeout_sec` arg (INV-2), clamped to [kWorkspaceSearchMinBudgetMs,
// kWorkspaceSearchMaxBudgetMs].
constexpr int kWorkspaceSearchHardKillMs   = 5000;  // ANTS-1248/1565-INV-1
constexpr int kWorkspaceSearchMinBudgetMs  = 1000;  // ANTS-1565-INV-2 floor
constexpr int kWorkspaceSearchMaxBudgetMs  = 30000; // ANTS-1565-INV-2/5 cap
constexpr int kWorkspaceSearchKillGraceMs  =  200;  // ANTS-1248-INV-5
constexpr int kWorkspaceSearchMaxResultsCap = 500;  // ANTS-1248-INV-4
// ANTS-3732 — rg worker threads. Was 1 from ANTS-1248, filed there under
// "DoS mitigation"; measurement says that was the wrong lever. `--threads 1`
// caps no per-line work and costs the SAME total CPU
// (0.84 cpu-s at 1 thread vs 0.82 at 12, measured) — what it actually removes
// is rg's parallel directory walker, so every file open is serialised. On this
// project's spinning disk (/mnt/Games, ROTA=1) seek latency then dominates:
// a cold-cache scan of 31.5k files took 24.6 s single-threaded vs 0.09 s
// multi-threaded, and even the ordinary 1.6k-file scan overran the 5 s budget
// whenever a concurrent build had churned the page cache. The wall budget
// (kWorkspaceSearchHardKillMs) is the real resource cap; threads are not.
// 4 recovers ~94% of the speedup and matches the project-wide parallelism
// cap used for ctest (see CLAUDE.md) so a heavy desktop session can't thrash.
constexpr int kWorkspaceSearchThreads       =   4;  // ANTS-3732
constexpr int kWorkspaceSearchStderrCapBytes = 4096; // ANTS-1248-INV-8
constexpr int kWorkspaceSearchGlobBytesCap   =  256; // ANTS-1248-INV-9
// ANTS-3548 — default-ON per-match line-length clip. An absent
// `max_match_bytes` clips to this many UTF-8 bytes/line (token-saver
// default-ON per the "savers default ON, keep an off switch" rule); an
// explicit `<= 0` opts out. Within the [50, 10000] effective clip range.
constexpr int kDefaultMaxMatchBytes         =  512;  // ANTS-3548

QJsonObject wsErr(const char *code, const QString &message) {
    return mcp::refusal(QString::fromLatin1(code), message);
}

// The bad_path refusal for an empty resolveRootOrGlobal.
static QJsonDocument noFocusedProject(const char *verb) {
    return rlErr(QStringLiteral("bad_path"),
        QString::fromLatin1(verb) + QStringLiteral(": no focused project"));
}

// ANTS-7355 — claude.mcp_redact_secrets, parsed from config.json only when
// the file's size or modification time changes, so a change still applies to
// the next call without each read paying for a whole config parse.
bool rcRedactSecrets() {
    static QMutex mu;
    static qint64 seenSize = -2, seenMtime = -2;
    static bool value = true;
    const QFileInfo fi(Config::configPath());
    const qint64 size  = fi.exists() ? fi.size() : -1;
    const qint64 mtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1;
    QMutexLocker lock(&mu);
    if (size != seenSize || mtime != seenMtime) {
        value = Config().claudeMcpRedactSecrets();
        seenSize  = size;
        seenMtime = mtime;
    }
    return value;
}

}  // namespace rcdetail

// ANTS-2181 — a regex:true alternation that contains very short (<=3 char)
// bare (un-anchored, plain-word) terms substring-matches inside longer words
// (e.g. "tan" inside "constant"), flooding the result set. Collect those
// terms so cmdWorkspaceSearch can advise anchoring them with \b. Heuristic
// and non-load-bearing: a false positive is just an ignorable nudge, a false
// negative simply omits it. Only top-level `|`-split pieces stripped of
// wrapping group syntax that are purely [A-Za-z]{1,3} qualify — any piece
// carrying an anchor (\b, ^, $) or other metacharacter is exempt (that's the
// user already being specific). Caps at 5 distinct terms.
QStringList rcdetail::rcShortBareAltTerms(const QString &pattern) {
    if (!pattern.contains(QChar('|'))) return {};
    // ANTS-5139 — a group bounded by \b on both sides anchors every
    // alternative inside it, so `\b(TODO|FIXME|TBD|XXX)\b` needs no advice.
    // The split below saw `TBD` as a bare piece and told the caller to
    // rewrite a correct pattern. Only the whole-pattern form is recognised:
    // the group opened right after the leading \b must close at the `)` just
    // before the trailing \b, so `(tan)|\b(TBD)\b` is still judged per piece.
    {
        const QString t = pattern.trimmed();
        if (t.startsWith(QLatin1String("\\b(")) && t.endsWith(QLatin1String(")\\b"))) {
            int depth = 0;
            qsizetype closeAt = -1;
            for (qsizetype i = 2; i < t.size(); ++i) {
                const QChar ch = t.at(i);
                if (ch == QLatin1Char('\\')) { ++i; continue; }
                if (ch == QLatin1Char('(')) ++depth;
                else if (ch == QLatin1Char(')') && --depth == 0) { closeAt = i; break; }
            }
            if (closeAt == t.size() - 3) return {};
        }
    }
    static const QRegularExpression bareShort(
        QStringLiteral("^[A-Za-z]{1,3}$"));
    QStringList terms;
    const QStringList pieces = pattern.split(QChar('|'));
    for (QString p : pieces) {
        while (p.startsWith(QStringLiteral("(?:"))) p.remove(0, 3);
        while (p.startsWith(QChar('('))) p.remove(0, 1);
        while (p.endsWith(QChar(')'))) p.chop(1);
        p = p.trimmed();
        if (bareShort.match(p).hasMatch() && !terms.contains(p)) {
            terms.append(p);
            if (terms.size() >= 5) break;
        }
    }
    return terms;
}

// ANTS-3466 — high-precision "you probably meant regex:true" detector for a
// regex:false pattern that returned zero matches. Deliberately narrow: only
// the metacharacters that signal a deliberately-constructed regex and are
// rare/meaningless as a literal search — alternation `|`, wildcard `.*`/`.+`,
// a `[...]` character class, and `\d \w \s \b` escape-classes. A lone `.`,
// `(`, `+` or `?` is EXCLUDED (ubiquitous in literal code searches like
// `cfg.get(` — flagging them would cry wolf and dilute the hint).
bool rcdetail::rcLooksLikeRegexButLiteral(const QString &pattern) {
    if (pattern.contains(QChar('|'))) return true;              // alternation
    if (pattern.contains(QStringLiteral(".*")) ||
        pattern.contains(QStringLiteral(".+"))) return true;    // wildcard
    if (pattern.contains(QChar('[')) && pattern.contains(QChar(']')))
        return true;                                            // char class
    // \d \w \s \b …, and (ANTS-6346) escaped punctuation such as `vault\.py`.
    static const QRegularExpression escClass(
        QStringLiteral("\\\\[dwsbDWSB.()+?*^$|{}\\[\\]]"));
    return escClass.match(pattern).hasMatch();
}

// ANTS-4419's sibling, ANTS-4420 — a pattern carrying HTML entities where the
// caller meant the literal characters. Searching an HTML file for heading tags
// as `&lt;h[123][^&gt;]*&gt;` returns a clean zero-match reply and reads as a
// confident "this file has no headings"; the literal `<h[123][ >]` found 11 in
// the same file. The slip is easiest to make precisely when searching HTML/XML,
// because the surrounding conversation is full of escaped markup.
//
// Narrow on purpose: a NAMED or numeric entity, i.e. `&` + name + `;`. A bare
// `&` is ubiquitous in real code (`a && b`, `&ref`) and carries no `;`
// terminator, so it cannot reach this. Fires only on an already-empty result,
// so a legitimate search for the literal text `&amp;` that genuinely finds
// nothing gets an advisory phrased as a question rather than an assertion.
bool rcdetail::rcContainsHtmlEntity(const QString &pattern) {
    static const QRegularExpression ent(
        QStringLiteral("&(lt|gt|amp|quot|apos|nbsp|#[0-9]+|#x[0-9A-Fa-f]+);"));
    return ent.match(pattern).hasMatch();
}

namespace {

// ANTS-4855 — for an unknown lane: the directories in the deepest folder of its
// path that exists, as root-relative paths, longest shared name start first.
// The reported slip was a plural; a typo early in a name ranks by name order.
QJsonArray nearbyDirectories(const QString &root, const QString &lane) {
    constexpr int kMaxCandidates = 10;
    const QString wanted = QDir::cleanPath(QDir(root).absoluteFilePath(lane));
    QString parent = QFileInfo(wanted).path();
    while (parent.startsWith(root + QLatin1Char('/')) && !QDir(parent).exists())
        parent = QFileInfo(parent).path();
    if (!parent.startsWith(root)) return {};
    const QString name = wanted.mid(parent.size() + 1).section(QLatin1Char('/'), 0, 0);

    const auto sharedStart = [&name](const QString &dir) {
        int n = 0;
        while (n < dir.size() && n < name.size()
               && dir.at(n).toLower() == name.at(n).toLower())
            ++n;
        return n;
    };
    QStringList dirs = QDir(parent).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    std::stable_sort(dirs.begin(), dirs.end(), [&](const QString &a, const QString &b) {
        return sharedStart(a) > sharedStart(b);
    });
    QJsonArray out;
    for (const QString &dir : dirs.mid(0, kMaxCandidates))
        out.append(QDir(root).relativeFilePath(parent + QLatin1Char('/') + dir));
    return out;
}

// ANTS-3716 § 2.4 — the ONE rg call site in this TU (INV-9). Runs a ripgrep
// invocation to completion — start, wall budget, terminate/kill grace, stderr
// cap — and returns the raw result. ANTS-5127 — stdout is not part of that
// result: each complete line goes to `onLine` while rg runs, so the stream is
// never held whole (§ 4).
//
// It classifies NOTHING, and that is not style. `workspace_search`'s
// classification reads its PARSED matches, which only exist after the caller
// has parsed the stdout returned here, so it cannot move into a process runner
// even in principle. And its three callers classify differently on purpose:
// `workspace_search` treats three of its four failure branches as failures only
// when nothing was found, while `cited_by` refuses on any failed run, because a
// partial cell set is indistinguishable from a complete one, and
// `co_change_family` refuses a scanner that did not run but reports a hard kill
// or output cap as `truncated`.
struct RgRun {
    QByteArray stderrTail;        // capped at kWorkspaceSearchStderrCapBytes
    int  exitCode    = 0;
    bool startFailed = false;
    QString startDiagnosis;       // ANTS-4650 — non-empty only when startFailed
    bool crashed     = false;     // abnormal exit that was not our own kill
    bool hardKilled  = false;
    // ANTS-5052 — stopped because stdout passed the byte ceiling; the caller
    // reports its result as it reports a run cut short.
    bool outputCapped = false;
    // ANTS-7318 — stopped because the caller set its stop flag: it has every
    // line its reply needs, so this is neither a failure nor a cut-short run.
    bool stoppedEarly = false;
};

// How long to wait for the fork+exec to report started. Deliberately unchanged
// by ANTS-4650: whether it is too short on a loaded host is a real question,
// and the diagnosis now says so in the reply rather than guessing here.
constexpr int kRgStartWaitMs = 500;

// ANTS-5052 — the most rg stdout one call holds. The modes that scan past
// max_results would otherwise hold all of it, in the process that hosts
// every terminal tab.
constexpr qint64 kRgStdoutCapBytes = qint64(64) * 1024 * 1024;

// ANTS-7468 — the output ceiling for one rg run: the test seam's override
// (RemoteControl::setRgStdoutCapOverride) when set, else kRgStdoutCapBytes.
qint64 rcRgStdoutCap(qint64 overrideBytes) {
    return overrideBytes > 0 ? overrideBytes : kRgStdoutCapBytes;
}

// ANTS-7468 — the head of every rg argv: JSON events with line numbers, at
// workspace_search's thread cap. co_change_family has never passed
// --no-heading (rg ignores it under --json), so it asks to omit it and its
// argv stays as it was.
enum class RgNoHeading { Pass, Omit };
QStringList rcRgJsonArgv(RgNoHeading noHeading) {
    // ANTS-1248-INV-3: shell-less argv. Every flag is a separate QString in
    // the argv list; rcRunRg() starts rg with the two-argument start()
    // overload and no shell.
    // ANTS-8092 — --no-config: a user's ripgreprc would change what is found.
    QStringList argv{QStringLiteral("--no-config"), QStringLiteral("--json")};
    if (noHeading == RgNoHeading::Pass) argv << QStringLiteral("--no-heading");
    // ANTS-5530 — no --max-columns: rg ignores it under --json. A row is
    // bounded by its caller's own clip, and the scan by kRgStdoutCapBytes.
    argv << QStringLiteral("--line-number")
         << QStringLiteral("--threads") << QString::number(kWorkspaceSearchThreads);
    return argv;
}

// ANTS-7468 — the project root workspace_search and cited_by search, or the
// bad_path refusal naming `verb` and the root that did not resolve. In order:
// the ~global / ~claude-config sentinel (ANTS-1390), so the global config
// tree under ~/.claude is searchable without a project root; caller_cwd as
// given (ANTS-1391); the host's fallback (ANTS-4932 — the provider marshals
// its own reads). Only a null provider falls back to the process cwd; a
// provider's empty answer refuses bad_path (ANTS-5098, ANTS-2132 § 2.5).
// Unlike resolveRootOrGlobal it canonicalises caller_cwd itself and names
// the raw root in its refusal.
std::optional<QJsonDocument> rcSearchRoot(const ants::RootProvider *roots,
                                          const QJsonObject &req, const char *verb,
                                          QString &rootCanonical) {
    const QString callerRaw = req.value(QStringLiteral("caller_cwd")).toString();
    QString rootCwd;
    const QString sentinelRoot = ants::expandGlobalConfigSentinel(callerRaw);
    if (!sentinelRoot.isEmpty())   rootCwd = sentinelRoot;
    else if (!callerRaw.isEmpty()) rootCwd = callerRaw;
    else if (roots)                rootCwd = roots->fallbackRoot();
    else                           rootCwd = QDir::currentPath();
    rootCanonical = QFileInfo(rootCwd).canonicalFilePath();
    if (!rootCanonical.isEmpty()) return std::nullopt;
    // ANTS-1295: bad_path, as the rest of the anchor-failure envelope.
    return QJsonDocument(wsErr("bad_path",
        QStringLiteral("%1: project root \"%2\" does not exist")
            .arg(QString::fromLatin1(verb), rootCwd)));
}

// ANTS-5110 — opening a FIFO or a device blocks the single MCP worker until a
// writer appears, so a path that is not a regular file is never opened.
// `missing` keeps each caller's answer for a path that does not exist:
// read_log and build_target_for let it through to their own reply for it;
// the rest count it as not a regular file.
enum class RcMissingPath { CountsAsNotAFile, PassesThrough };
bool rcNotRegularFile(const QString &path, RcMissingPath missing) {
    if (missing == RcMissingPath::PassesThrough && !QFileInfo::exists(path))
        return false;
    return !QFileInfo(path).isFile();
}

// The bad_path refusal for such a path: `<verb>: "<path>" is not a regular
// file`. build_target_for has always named its path without the quotes.
QJsonObject rcNotRegularFileRefusal(const char *verb, const QString &path,
                                    bool quotePath = true) {
    const QString shown = quotePath ? QStringLiteral("\"%1\"").arg(path) : path;
    return mcp::refusal(QStringLiteral("bad_path"),
        QStringLiteral("%1: %2 is not a regular file")
            .arg(QString::fromLatin1(verb), shown));
}

// How long one wait for rg output lasts before the caps are checked again.
constexpr int kRgReadSliceMs = 50;

// ANTS-7318 — `stopRequested`, when given, is read after each line;
// once `onLine` has set it, the rest is dropped and rg is stopped as at the
// budget.
RgRun rcRunRg(const QStringList &argv, const QString &workingDir, int budgetMs,
              qint64 stdoutCapBytes,
              const std::function<void(const QByteArray &line)> &onLine,
              const bool *stopRequested = nullptr) {
    RgRun out;
    QProcess rg;
    rg.setWorkingDirectory(workingDir);
    rg.setProcessChannelMode(QProcess::SeparateChannels);
    // ANTS-1248-INV-3: QProcess::start(QString, QStringList) — argv
    // form. No shell, no single-string overload.
    HostExec::start(rg, QStringLiteral("rg"), argv);
    if (!rg.waitForStarted(kRgStartWaitMs)) {
        // ANTS-4650 — gather the evidence HERE, where it still exists. The
        // caller only sees a bool, and a bool cannot tell a missing package
        // from a busy host.
        out.startFailed = true;
        RgDiagnosis::StartFailure f;
        f.exePath          = QStandardPaths::findExecutable(QStringLiteral("rg"));
        f.workingDir       = workingDir;
        f.workingDirExists = QDir(workingDir).exists();
        f.stillStarting    = (rg.state() == QProcess::Starting);
        f.errorString      = rg.errorString();
        f.pathEnv          = qEnvironmentVariable("PATH");
        f.startTimeoutMs   = kRgStartWaitMs;
        out.startDiagnosis = RgDiagnosis::explain(f);
        return out;
    }

    // ANTS-1248-INV-5: hard kill via budgetMs — on timeout we terminate(),
    // then grant 200 ms grace, then kill(). ANTS-5052 — stdout is drained as
    // rg writes it, and rg is stopped the same way once it has written more
    // than stdoutCapBytes. ANTS-5127 — each complete line goes to onLine as it
    // arrives; only the unfinished line is held. ProcessDrain::run owns the
    // read-and-stop loop (ANTS-7996).
    QByteArray pending;
    qint64 written = 0;
    // Takes one read of stdout. Returns true once the ceiling is passed, or
    // the caller has asked to stop; the bytes past it are dropped, as
    // truncating a whole buffer dropped them.
    const auto take = [&](const QByteArray &chunk) {
        qsizetype usable = chunk.size();
        const bool capped =
            stdoutCapBytes > 0 && written + usable > stdoutCapBytes;
        if (capped) usable = static_cast<qsizetype>(stdoutCapBytes - written);
        written += usable;
        pending.append(chunk.constData(), usable);
        qsizetype start = 0;
        for (qsizetype nl = pending.indexOf('\n'); nl >= 0;
             nl = pending.indexOf('\n', start)) {
            onLine(pending.mid(start, nl - start));
            start = nl + 1;
            // ANTS-7318 — the caller has its answer: the rest is not read,
            // so a ceiling passed later in this chunk was never reached.
            if (stopRequested && *stopRequested) {
                pending.clear();
                out.stoppedEarly = true;
                return true;
            }
        }
        pending.remove(0, start);
        if (capped) out.outputCapped = true;
        return capped;
    };
    // ANTS-6499 — stderr fills QProcess's buffer while rg runs too, so it is
    // read on every pass. ANTS-1248-INV-8: only the first
    // kWorkspaceSearchStderrCapBytes stay, and the CALLER decides whether to
    // emit them — emitting on success leaks path enumeration.
    const ProcessDrain::Result drained = ProcessDrain::run(
        rg, budgetMs, take,
        {.termGraceMs = kWorkspaceSearchKillGraceMs,
         .stderrCap = kWorkspaceSearchStderrCapBytes,
         .postKillWaitMs = kWorkspaceSearchKillGraceMs,
         .readSliceMs = kRgReadSliceMs});
    out.hardKilled = drained.timedOut;
    // A stop asked for in the read after a budget kill: the kill came first.
    if (out.hardKilled) out.stoppedEarly = false;
    out.stderrTail = drained.stderrBytes;
    // rg --json ends every line, so a remainder is a line cut at the ceiling.
    // It is handed on as the truncated buffer's last line was; the parse drops
    // it if it is not a whole event.
    if (!pending.isEmpty()) onLine(pending);

    out.exitCode    = rg.exitCode();
    out.crashed     = (rg.exitStatus() != QProcess::NormalExit)
                      && !out.hardKilled && !out.outputCapped && !out.stoppedEarly;
    // Inside a Flatpak a host with no rg exits 1, rg's own "no match".
    if (HostExec::hostStartFailed(HostExec::inFlatpak(), out.exitCode,
                                  out.stderrTail)) {
        out.startFailed = true;
        out.startDiagnosis = QStringLiteral("rg did not start on the host: %1")
            .arg(QString::fromUtf8(out.stderrTail).trimmed());
    }
    return out;
}

// ANTS-4753 — does `glob` name a path with a hidden segment? Measured on
// ripgrep 15.2.0: a hidden DIRECTORY is pruned during the walk, so
// `--glob '.github/workflows/*.yml'` matches nothing unless --hidden is
// passed. Two neighbouring cases measured the same day do NOT qualify, and
// firing on either would be a false alarm: a `lane` naming that directory is
// descended because it was given explicitly, and a hidden FILE named by a glob
// is whitelisted through the filter.
//
// Segment-anchored on purpose. `*.cpp` names no hidden path; `..` is refused
// upstream. A dot segment inside a brace group ("{.github,docs}/**") is not
// detected — that miss leaves today's behaviour, where a false positive would
// teach callers to ignore the advisory.
bool rcGlobNamesHiddenPath(const QString &glob) {
    const QStringList segments =
        glob.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &seg : segments) {
        if (!seg.startsWith(QLatin1Char('.'))) continue;
        if (seg == QLatin1String(".") || seg == QLatin1String("..")) continue;
        return true;
    }
    return false;
}

// The one advisory. cmdWorkspaceSearch's echoEffectiveArgs stamps it on every
// mode's reply, judged by one zero: no match event at all (`hiddenGlobZero`).
void rcStampHiddenGlobSkipped(QJsonObject &out) {
    out["hidden_paths_skipped"] = true;
    out["hint"] = QStringLiteral(
        "\"glob\" names a hidden path (a segment starting with \".\") and "
        "include_hidden is false, so ripgrep pruned it during the walk — this "
        "zero says nothing about whether the pattern is present. Re-run with "
        "include_hidden:true.");
}

// ANTS-3405 — the rg --json line handlers' parse budget. The clock is read on
// every 2048th event only, so the check costs next to nothing; true once
// `clock` has run past `budgetMs`.
constexpr int kParseBudgetCheckMask = 0x7FF;
bool rcParseBudgetSpent(int &eventCount, const QElapsedTimer &clock,
                        qint64 budgetMs) {
    return (++eventCount & kParseBudgetCheckMask) == 0 && clock.hasExpired(budgetMs);
}

// ANTS-6255 — the one reader of rg --json output, shared by workspace_search,
// cited_by and co_change_family. It returns rcRunRg's `onLine`: an empty line
// is skipped; once the parse budget is spent, `budgetSpent` is set and the
// rest of the stream is ignored; a line that is not a JSON object is dropped;
// every other line goes to `onEvent`. The callers differ only in what they
// pass: co_change_family times its budget on a clock started at its scan, the
// other two on the verb's own clock; workspace_search moves `budgetMs` for its
// fallback scan, so it is read at every check. `clock`, `budgetMs`,
// `eventCount` and `budgetSpent` must outlive the reader.
// A temporary budget would dangle once the reader outlives the call.
std::function<void(const QByteArray &line)> rcRgEventReader(
    const QElapsedTimer &, qint64 &&, int &, bool &,
    std::function<void(const QJsonObject &ev)>) = delete;
std::function<void(const QByteArray &line)> rcRgEventReader(
    const QElapsedTimer &clock, const qint64 &budgetMs, int &eventCount,
    bool &budgetSpent, std::function<void(const QJsonObject &ev)> onEvent) {
    return [&clock, &budgetMs, &eventCount, &budgetSpent,
            onEvent = std::move(onEvent)](const QByteArray &line) {
        if (budgetSpent || line.isEmpty()) return;
        if (rcParseBudgetSpent(eventCount, clock, budgetMs)) {
            budgetSpent = true;
            return;
        }
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(line, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) return;
        onEvent(doc.object());
    };
}

// The text an rg --json field holds: `text`, or `bytes` in base64 where it is
// not UTF-8, whose bad bytes read as U+FFFD (ANTS-8092).
QString rcRgText(const QJsonValue &field) {
    const QJsonObject o = field.toObject();
    const QJsonValue text = o.value(QStringLiteral("text"));
    if (text.isString()) return text.toString();
    return QString::fromUtf8(QByteArray::fromBase64(
        o.value(QStringLiteral("bytes")).toString().toLatin1()));
}

// The path an rg --json event's `data` names, made relative to `root` when it
// lies under it: callers want stable, short paths.
QString rcRgEventPath(const QJsonObject &data, const QString &root) {
    QString path = rcRgText(data.value(QStringLiteral("path")));
    if (path.startsWith(root + QLatin1Char('/'))) path = path.mid(root.size() + 1);
    return path;
}

// ANTS-5323 — say WHY a reply is partial. `truncated` alone left a scan cut
// off by the wall budget indistinguishable from a row cap, so callers read
// 6 of 14 rows as the whole answer. Reasons: timeout, output_cap,
// max_results, bytes. A scan cutoff also gets a hint unless one is set.
void rcStampTruncatedReason(QJsonObject &out, const QString &reason,
                            int budgetSec) {
    out["truncated_reason"] = reason;
    if (out.contains("hint")) return;
    if (reason == QLatin1String("timeout")) {
        out["hint"] = QStringLiteral(
            "the scan stopped at the %1 s wall budget, so the results are "
            "partial and may miss whole folders. Repeat the search, since the "
            "first pass warms the disk cache (ANTS-6270: 10 s, then 30 ms); or "
            "raise timeout_sec (max %2), or narrow with lane= / glob=")
                .arg(budgetSec).arg(kWorkspaceSearchMaxBudgetMs / 1000);
    } else if (reason == QLatin1String("output_cap")) {
        out["hint"] = QStringLiteral(
            "the match stream passed the output ceiling, so the results are "
            "partial; narrow with lane= / glob= or a more specific pattern");
    } else if (reason == QLatin1String("max_results")) {   // ANTS-7355
        out["hint"] = QStringLiteral(
            "more matches than max_results: raise it (up to %1) for more in one "
            "call; each offset page runs the whole scan again")
                .arg(kWorkspaceSearchMaxResultsCap);
    }
}

// ─── ANTS-7432 — cmdWorkspaceSearch's phases ────────────────────────────────
// The verb reads as its phases: parse the request into a WsSearch, build the rg
// argv, scan into a fresh ScanState, scan once more on a timeout (the git
// fallback), classify the run, then build the reply for the mode. Each WsSearch
// field keeps the name it had as one of the verb's locals.

struct ScanState;
struct WsScanRun;
struct WsRescan;

struct WsSearch {
    QElapsedTimer wall;
    // The request, in the order the parse steps check it.
    QString pattern;
    QString rootCanonical;
    QString laneAbs;
    QStringList globs;
    QStringList excludeGlobs;
    QStringList presetGlobs;
    int maxResults = 50;
    int context = 0;
    int ctxBefore = 0;
    int ctxAfter = 0;
    bool isRegex = false;
    QString caseMode;
    bool matchWrapped = false;
    bool multiline = false;
    QString rgPattern;
    int maxMatchBytes = kDefaultMaxMatchBytes;
    bool headlineOnly = false;
    bool countOnly = false;
    bool filesOnly = false;
    bool matchesOnly = false;
    int offset = 0;
    int lastPerFile = 0;
    int budgetMs = kWorkspaceSearchHardKillMs;
    int budgetSec = 0;
    bool respect_gitignore = true;
    bool include_hidden = false;
    bool verbose = false;   // ANTS-7907
    bool hiddenGlobSkipped = false;
    // Settled by buildRgArgv.
    QString laneRel;
    QStringList generatedSkipped;
    // Settled after the scan: the fallback's by the verb, the rest by
    // classifyRun and settleTruncation.
    QString fallbackSkipped;
    bool fallbackUsed = false;
    bool scanCutShort = false;
    QString scanCutReason;
    bool nothingFound = false;
    int  scanErrors = 0;    // ANTS-8092 — files or folders rg could not search
    bool hiddenGlobZero = false;
    int pageMatchCount = 0;

    std::optional<QJsonDocument> parsePattern(const QJsonObject &req);
    std::optional<QJsonDocument> parseScope(const QJsonObject &req);
    std::optional<QJsonDocument> parseMatching(const QJsonObject &req);
    std::optional<QJsonDocument> parseRowShape(const QJsonObject &req);
    void parseBudgetAndFilters(const QJsonObject &req);
    QStringList buildRgArgv(const QJsonObject &req);
    WsScanRun scanOnce(const QStringList &argv, int rgBudgetMs,
                       qint64 totalBudgetMs, qint64 stdoutCap) const;
    WsRescan timeoutFallback(const QStringList &argv, qint64 stdoutCap) const;
    std::optional<QJsonDocument> classifyRun(const RgRun &run, const ScanState &scan);
    void settleTruncation(ScanState &scan);
    void echoEffectiveArgs(QJsonObject &out, bool truncated) const;
    QJsonDocument matchesOnlyReply(const ScanState &scan, int maxBytes) const;
    QJsonDocument countOnlyReply(const ScanState &scan) const;
    QJsonDocument filesOnlyReply(const ScanState &scan) const;
    QJsonObject rowsEnvelope(const QJsonObject &req, ScanState &scan) const;
    void stampHints(QJsonObject &out, const QJsonArray &matches) const;
    bool literalPipeZero() const;
    void finishRowsReply(QJsonObject &out, const QJsonObject &req,
                         const QJsonArray &matches) const;
};

// The pattern, first: a request without one refuses before anything else.
std::optional<QJsonDocument> WsSearch::parsePattern(const QJsonObject &req) {
    // ANTS-1248-INV-1: empty/missing pattern → bad_pattern, no fork.
    // ANTS-2041 — accept `query` as an alias for `pattern` (the natural
    // synonym a caller reaches for beside the sibling read verbs
    // roadmap_query / spec_query). `pattern` stays the source of truth;
    // `query` only fills in when `pattern` is absent/empty. Both together
    // refuse (ANTS-6365).
    const QJsonObject clash =
        aliasClash(req, "workspace_search", {"pattern", "query"});
    if (!clash.isEmpty()) return QJsonDocument(clash);
    pattern = req.value("pattern").toString();
    if (pattern.isEmpty()) {
        pattern = req.value(QStringLiteral("query")).toString();
    }
    if (pattern.isEmpty()) {
        QJsonObject e = wsErr("bad_pattern",
            QStringLiteral("workspace-search: missing or empty \"pattern\""));
        e["hint"] = QStringLiteral(
            "pass the search string as `pattern` (alias: `query`).");
        return QJsonDocument(e);
    }
    return std::nullopt;
}

// Reads `key`, one glob or an array of them (ANTS-6698), into `out`.
// ANTS-1248-INV-9: each is NFC-normalised, within the byte cap and free of
// "..". `negated` completes the refusal for a leading "!".
std::optional<QJsonDocument> parseGlobs(const QJsonObject &req, const char *key,
                                        const QString &negated, QStringList &out) {
    const QJsonValue v = req.value(QLatin1String(key));
    const QJsonArray sent = v.isArray() ? v.toArray() : QJsonArray{v};
    for (const QJsonValue &entry : sent) {
        if (entry.isUndefined() || entry.isNull()) continue;
        const QString g = entry.toString().normalized(QString::NormalizationForm_C);
        QString wrong;
        if (!entry.isString())
            wrong = QStringLiteral("must be a string or an array of strings");
        else if (g.toUtf8().size() > kWorkspaceSearchGlobBytesCap)
            wrong = QStringLiteral("exceeds %1 bytes").arg(kWorkspaceSearchGlobBytesCap);
        else if (g.contains(QStringLiteral("..")))
            wrong = QStringLiteral("contains \"..\" segments");
        else if (g.startsWith(QLatin1Char('!')))
            wrong = negated;
        if (!wrong.isEmpty())
            return QJsonDocument(wsErr("bad_glob",
                QStringLiteral("workspace-search: \"%1\" %2").arg(QLatin1String(key), wrong)));
        if (!g.isEmpty()) out << g;
    }
    return std::nullopt;
}

// Where to search: the lane, the positive globs and the exclusions.
std::optional<QJsonDocument> WsSearch::parseScope(const QJsonObject &req) {
    // ANTS-1248-INV-2 / ANTS-1295: lane validation through the central
    // PathValidation chokepoint. The historical contract requires the
    // lane to exist on disk (ripgrep's cwd), so reject when
    // check.resolved is empty even though validatePath would otherwise
    // accept via the lexical-fallback branch.
    const QString laneRaw = req.value("lane").toString();
    laneAbs = rootCanonical;
    if (!laneRaw.isEmpty()) {
        const auto check = PathValidation::validatePath(
            laneRaw, rootCanonical,
            QStringLiteral("workspace-search"),
            QStringLiteral("lane"));
        if (check.bad) {
            QJsonObject refusal = check.err;
            // ANTS-4581 — the shared feedback files sit beside the project,
            // and two verbs read them by absolute path.
            const QString asked = laneRaw + QLatin1Char(' ')
                + QString::fromUtf8(QJsonDocument(QJsonArray{req.value("glob")}).toJson());
            if (asked.contains(QLatin1String("_Ants_MCP_Feedback")))
                refusal[QStringLiteral("hint")] = QStringLiteral(
                    "a *_Ants_MCP_Feedback.md file sits outside the project. Pass its "
                    "absolute path to feedback_query (what is not yet triaged) or to "
                    "read_region (any part of it).");
            return QJsonDocument(refusal);
        }
        if (check.resolved.isEmpty()) {
            QJsonObject refusal = wsErr("bad_path",
                QStringLiteral("workspace-search: \"lane\" does not exist"));
            const QJsonArray nearby = nearbyDirectories(rootCanonical, laneRaw);
            if (!nearby.isEmpty()) refusal[QStringLiteral("candidates")] = nearby;
            return QJsonDocument(refusal);
        }
        laneAbs = check.resolved;
    }

    // ANTS-1274: a leading '!' in `glob` is refused. ripgrep reads it as a
    // negation, and this argument only ever includes.
    if (auto refusal = parseGlobs(req, "glob",
                                  QStringLiteral("must not start with \"!\" (negation) — "
                                                 "use \"exclude_glob\" instead"),
                                  globs))
        return refusal;
    // ANTS-3704 — "everywhere EXCEPT here", which `glob` cannot express. A
    // leading '!' here would double-negate into an INCLUSION, so it is refused
    // rather than stripped: silently rewriting a caller's pattern into its
    // opposite is the worse failure.
    if (auto refusal = parseGlobs(req, "exclude_glob",
                                  QStringLiteral("is already a negation — drop the "
                                                 "leading \"!\""),
                                  excludeGlobs))
        return refusal;
    // ANTS-5524 — a named set of exclusions. "history" is the folders that
    // record old names on purpose, which a rename sweep must not report.
    // Echoed in the reply, so the caller sees what was left out.
    if (const QJsonValue preset = req.value("exclude_preset"); !preset.isUndefined()) {
        if (preset.toString() != QLatin1String("history"))
            return QJsonDocument(wsErr("bad_args",
                QStringLiteral("workspace-search: \"exclude_preset\" must be \"history\"")));
        presetGlobs = {QStringLiteral("**/history/**"), QStringLiteral("**/journal/**"),
                       QStringLiteral("**/reviews/**")};
        excludeGlobs << presetGlobs;
    }
    return std::nullopt;
}

// How to match: the row cap, context, regex and case, and the wrapped and
// multiline forms with the pattern rg is given.
std::optional<QJsonDocument> WsSearch::parseMatching(const QJsonObject &req) {
    // ANTS-1248-INV-4: server-side max_results clamp at 500.
    const QJsonValue maxVal = req.value("max_results");
    if (maxVal.isDouble()) {
        const int requested = maxVal.toInt();
        if (requested > 0) {
            maxResults = std::min(requested, kWorkspaceSearchMaxResultsCap);
        }
    }

    const QJsonValue ctxVal = req.value("context");
    if (ctxVal.isDouble()) {
        const int requested = ctxVal.toInt();
        if (requested > 0) context = std::min(requested, 10);
    }
    // ANTS-5279 — each side may be set on its own, overriding `context` for
    // that side: a signature match wants the lines after it, not before.
    // `context` then means the wider side, so a zero still means none.
    const auto ctxSide = [&](const char *key) {
        const QJsonValue v = req.value(QLatin1String(key));
        return v.isDouble() ? std::clamp(v.toInt(), 0, 10) : context;
    };
    ctxBefore = ctxSide("context_before");
    ctxAfter  = ctxSide("context_after");
    context = std::max(ctxBefore, ctxAfter);

    isRegex = req.value("regex").toBool(false);
    caseMode = req.value("case").toString(QStringLiteral("smart"));

    // ANTS-4547 — wrapped-quotation matching. Prose here is hard-wrapped at
    // ~70 columns, so a quotation of ordinary sentence length spans a break
    // and a line-oriented search misses text that is present and exact. For a
    // review gate that DISMISSES a finding whose quote cannot be located, that
    // miss is indistinguishable from a defect and the real defect ships —
    // measured by the reporter at 18% of quotations. The rule itself lives in
    // WrapMatch so this verb and roadmap_log op:"amend_body" cannot answer one
    // quotation differently.
    //
    // Off by default, and LITERAL only: re-flowing a caller's regex would
    // change what their own pattern means, so that combination refuses rather
    // than surprising them.
    matchWrapped =
        req.value(QStringLiteral("match_wrapped")).toBool(false);
    if (matchWrapped && isRegex) {
        QJsonObject e = wsErr("bad_args",
            QStringLiteral("workspace-search: \"match_wrapped\" applies to a "
                           "literal pattern — it re-flows whitespace, which "
                           "would change what a regex means"));
        e["hint"] = QStringLiteral(
            "drop `regex:true`, or write the wrap into the pattern yourself "
            "(`\\s+` between words) and pass `multiline:true`.");
        return QJsonDocument(e);
    }
    // ANTS-4851 — the code-shaped twin of match_wrapped: the caller writes the
    // line break into their own regex, so nothing is re-flowed. Regex only,
    // since a literal has no way to name the break.
    multiline = req.value(QStringLiteral("multiline")).toBool(false);
    if (multiline && !isRegex) {
        QJsonObject e = wsErr("bad_args",
            QStringLiteral("workspace-search: \"multiline\" applies to a regex"));
        e["hint"] = QStringLiteral(
            "pass `regex:true`, or `match_wrapped:true` for literal text that "
            "wraps across lines.");
        return QJsonDocument(e);
    }
    // The pattern handed to rg: the literal itself, or — under
    // match_wrapped — the same literal with every whitespace run widened to
    // "whitespace, plus any markdown blockquote markers that follow it".
    rgPattern = pattern;
    if (matchWrapped) {
        rgPattern = WrapMatch::toRegex(pattern);
        if (rgPattern.isEmpty()) {
            return QJsonDocument(wsErr("bad_pattern",
                QStringLiteral("workspace-search: \"pattern\" holds no text "
                               "to match once its whitespace and blockquote "
                               "markers are folded")));
        }
    }
    return std::nullopt;
}

// What each row and the reply carry: the clip, headline_only, the three
// row-eliminating modes, the offset cursor and last_per_file.
std::optional<QJsonDocument> WsSearch::parseRowShape(const QJsonObject &req) {
    // ANTS-1876 / ANTS-3548 — per-match text clip (INV-1). The clip is
    // now default-ON (token-saver default per the project's "savers
    // default ON, keep an off switch" rule): an absent arg → the
    // kDefaultMaxMatchBytes (512) clip. An explicit value in [50, 10000]
    // overrides; an explicit `<= 0` opts OUT (0 = no clip, the off
    // switch); an out-of-range *positive* value clamps into [50, 10000]
    // so a mistyped small/large value still clips predictably rather
    // than silently disabling the saver. A non-numeric value leaves the
    // 512 default (so the only opt-out is a numeric `<= 0`).
    const QJsonValue mmbVal = req.value(QStringLiteral("max_match_bytes"));
    if (mmbVal.isDouble()) {
        const int requested = mmbVal.toInt();
        if (requested <= 0) {
            maxMatchBytes = 0;          // ANTS-3548 explicit opt-out
        } else if (requested < 50) {
            maxMatchBytes = 50;         // clamp low
        } else if (requested > 10000) {
            maxMatchBytes = 10000;      // clamp high
        } else {
            maxMatchBytes = requested;
        }
    }
    // ANTS-1876 — headline_only projection. Default false; activates
    // the per-match {file, line, headline} shape.
    headlineOnly =
        req.value(QStringLiteral("headline_only")).toBool(false);
    // ANTS-3537 — count_only: rows-ELIMINATED existence/frequency mode.
    // When true, the rg scan still runs (we must count), but matches[] is
    // omitted entirely and the envelope carries only {count, files_count,
    // truncated}. Complements headline_only (row-shape trim) and
    // max_match_bytes (row-length trim). Default false → byte-identical to
    // the pre-3537 envelope.
    countOnly =
        req.value(QStringLiteral("count_only")).toBool(false);
    // ANTS-3549 — files_only: rows-ELIMINATED "which files matched" mode.
    // Returns the distinct matched-file set (with per-file hit counts) and
    // drops the match rows entirely — the answer to "where is X referenced?"
    // when the caller will open the files next. Much smaller than
    // headline_only when a symbol recurs many times in one file. Default
    // false.
    //
    // The three row-eliminating modes are settled here, once, so the scan
    // and the reply each test one flag: count_only wins, then files_only,
    // then matches_only (ANTS-6252). At most one of the three is true.
    filesOnly = !countOnly &&
        req.value(QStringLiteral("files_only")).toBool(false);
    // ANTS-4388 — matches_only: the distinct MATCHED SUBSTRINGS, not rows.
    // Every other trim here is row-shaped — count_only drops rows, files_only
    // gives one row per file, headline_only thins rows, max_match_bytes
    // shortens rows — so "what is the SET of X in this tree" had no answer.
    // `dedup` looks like it and is not: its key is the whitespace-normalised
    // LINE, so two lines carrying the same token stay two rows and one line
    // carrying two different tokens stays one.
    //
    // Not a duplicate of count_only either, which counts occurrences of ONE
    // pattern; this asks which distinct strings that pattern matched.
    matchesOnly = !countOnly && !filesOnly &&
        req.value(QStringLiteral("matches_only")).toBool(false);
    // ANTS-3547 — offset cursor: skip the first `offset` matches so a
    // truncated search can be CONTINUED (page N+1) instead of re-run wider
    // from scratch. Default 0 (byte-identical to the pre-3547 envelope);
    // negative values clamp to 0. Mirrors roadmap_query's offset/next_offset
    // contract. Ignored by count_only / files_only (they emit no rows).
    offset =
        qMax(0, req.value(QStringLiteral("offset")).toInt(0));
    // ANTS-5348 — each file's LAST N matches: the newest rows of an
    // append-only log, without reading every older row first. Rows only;
    // the modes that emit no rows ignore it, as they ignore `offset`.
    if (const QJsonValue lv = req.value(QStringLiteral("last_per_file"));
        lv.isDouble()) {
        lastPerFile = lv.toInt();
        if (lastPerFile < 1)
            return QJsonDocument(wsErr("bad_args",
                QStringLiteral("workspace-search: \"last_per_file\" must be 1 or more")));
        if (offset > 0)
            return QJsonDocument(wsErr("bad_args",
                QStringLiteral("workspace-search: \"last_per_file\" reads from each "
                               "file's end and \"offset\" pages from the front; "
                               "pass one")));
        lastPerFile = std::min(lastPerFile, kWorkspaceSearchMaxResultsCap);
    }
    return std::nullopt;
}

// The wall budget and the ignore filters. Nothing here refuses.
void WsSearch::parseBudgetAndFilters(const QJsonObject &req) {
    // ANTS-1565-INV-1/2: per-call wall-clock budget. Default 5 s
    // (kWorkspaceSearchHardKillMs); accept `timeout_sec` integer in
    // [1, 30]; out-of-range / non-numeric falls back to default. The
    // hard-kill path echoes the effective value; a success echoes it only
    // where echoEffectiveArgs says (INV-4, as ANTS-7907 amends it).
    const QJsonValue tsVal = req.value(QStringLiteral("timeout_sec"));
    if (tsVal.isDouble()) {
        const int requestedSec = tsVal.toInt();
        const int requestedMs  = requestedSec * 1000;
        if (requestedMs >= kWorkspaceSearchMinBudgetMs &&
            requestedMs <= kWorkspaceSearchMaxBudgetMs) {
            budgetMs = requestedMs;
        }
    }
    if (RemoteControl::s_searchBudgetMsForTest > 0)
        budgetMs = RemoteControl::s_searchBudgetMsForTest;
    budgetSec = budgetMs / 1000;

    // ANTS-1452: gitignore-bypass + hidden-file opt-ins. Both default to
    // pre-1452 behaviour (`respect_gitignore=true`, `include_hidden=false`).
    // Default-preserving toBool overload — non-bool JSON values fall back
    // to the default rather than coercing to false (matches the existing
    // `regex` parse idiom). A value the caller changed is echoed on the
    // ok:true envelope so a caller hitting 0 matches can diagnose
    // filter-induced silence vs. genuine miss.
    respect_gitignore =
        req.value(QStringLiteral("respect_gitignore")).toBool(true);
    include_hidden =
        req.value(QStringLiteral("include_hidden")).toBool(false);
    verbose = req.value(QStringLiteral("verbose")).toBool(false);
    // ANTS-4753 — an explicitly scoped `glob` that names a hidden path is an
    // unambiguous statement of intent, and the default filter silently defeats
    // it. Recorded here, spent by `hiddenGlobZero` below.
    hiddenGlobSkipped =
        !include_hidden && std::any_of(globs.cbegin(), globs.cend(), rcGlobNamesHiddenPath);
}

// The rg command line. Settles laneRel and generatedSkipped on the way,
// which the fallback and the reply read.
QStringList WsSearch::buildRgArgv(const QJsonObject &req) {
    // ANTS-5117 — rg runs from the project root with the lane as its path
    // argument, and a glob holding `/` anchors at rg's working directory. So
    // under lane "tests/features", `{a,b}/*.cpp` and an exclude of `c/**`
    // matched nothing and a zero read as "no such code". A slash-bearing glob
    // is resolved against the lane instead, unless it already names the lane
    // or floats (`**/`). A glob with no slash matches at any depth either way.
    laneRel = QDir(rootCanonical).relativeFilePath(laneAbs);
    // ANTS-8092 — the lane is a folder's name, so its glob characters are escaped.
    const QString laneEsc = SearchPrefilter::globEscape(laneRel);
    const auto laneGlob = [this, laneEsc](const QString &g) {
        if (laneRel.isEmpty() || laneRel == QLatin1String(".")
            || !g.contains(QLatin1Char('/'))
            || g.startsWith(QLatin1String("**/"))
            || g.startsWith(laneEsc + QLatin1Char('/')))
            return g;
        if (g.startsWith(laneRel + QLatin1Char('/'))) return laneEsc + g.mid(laneRel.size());
        return g.startsWith(QLatin1Char('/')) ? laneEsc + g
                                              : laneEsc + QLatin1Char('/') + g;
    };

    // A row is bounded by max_match_bytes (ANTS-5530).
    QStringList argv = rcRgJsonArgv(RgNoHeading::Pass);
    if (caseMode == QLatin1String("smart"))           argv << QStringLiteral("--smart-case");
    else if (caseMode == QLatin1String("insensitive")) argv << QStringLiteral("--ignore-case");
    else if (caseMode == QLatin1String("sensitive"))   argv << QStringLiteral("--case-sensitive");
    // ANTS-4547 — the wrapped form IS a regex (WrapMatch::toRegex), and it
    // must be allowed to cross a line boundary, which is rg's --multiline.
    if (matchWrapped || multiline) argv << QStringLiteral("--multiline");
    else if (!isRegex) argv << QStringLiteral("--fixed-strings");
    // ANTS-6207 — look-around and backreferences need rg's PCRE2 engine.
    static const QRegularExpression needsPcre2(QStringLiteral(R"(\(\?<?[=!]|\\[1-9])"));
    if (isRegex && !matchWrapped && needsPcre2.match(pattern).hasMatch())
        argv << QStringLiteral("--pcre2");
    // Rows are paged by `offset`, so each call must list them in one order.
    // Several rg threads report files as they finish.
    if (!countOnly && !filesOnly && !matchesOnly && lastPerFile == 0)
        argv << QStringLiteral("--sort") << QStringLiteral("path");
    if (context > 0) {
        if (ctxBefore == ctxAfter)
            argv << QStringLiteral("--context") << QString::number(context);
        else
            argv << QStringLiteral("--before-context") << QString::number(ctxBefore)
                 << QStringLiteral("--after-context") << QString::number(ctxAfter);
    }
    // rg searches a file any one of these matches (ANTS-6698).
    QStringList included = globs;
    for (const QString &g : std::as_const(globs)) {
        argv << QStringLiteral("--glob") << laneGlob(g);
        included << laneGlob(g);
    }
    // ANTS-3704 — rendered AFTER the positive globs: rg resolves competing globs
    // by last-one-wins, so an exclusion must follow the inclusion it narrows.
    for (const QString &ex : std::as_const(excludeGlobs))
        argv << QStringLiteral("--glob") << (QLatin1Char('!') + laneGlob(ex));
    // ANTS-5705 — files the project marks as generated are left out, unless
    // the caller asks for them or a glob names one. The marked globs are
    // root-relative and rg runs from the root, so they take no laneGlob.
    if (!req.value(QStringLiteral("include_generated")).toBool(false)) {
        const QStringList marked = ProjectSettings::generatedGlobs(rootCanonical);
        for (const QString &g : marked)
            if (!included.contains(g)) generatedSkipped << g;
    }
    for (const QString &g : std::as_const(generatedSkipped))
        argv << QStringLiteral("--glob") << (QLatin1Char('!') + g);
    // ANTS-1452-INV-1: when respect_gitignore is false, disable both the
    // VCS-specific ignore source (.gitignore, .git/info/exclude) and the
    // umbrella ignore that covers .ignore + per-user global. Belt-and-
    // braces — rg accepts both flags without conflict.
    if (!respect_gitignore) {
        argv << QStringLiteral("--no-ignore-vcs")
             << QStringLiteral("--no-ignore");
    }
    // ANTS-1452-INV-2: opt into dotfile paths. ANTS-6900 — --hidden also
    // walks .git/, whose logs carry author names and emails, so it is
    // excluded here, after every caller glob: rg's last matching glob wins.
    if (include_hidden) {
        argv << QStringLiteral("--hidden")
             << QStringLiteral("--glob") << QStringLiteral("!.git");
    }
    argv << QStringLiteral("--") << rgPattern << laneAbs;
    return argv;
}

// rg --json emits one event per line. We want type=="match" events.
// Each match event has data.path.text, data.line_number, and
// data.lines.text. ANTS-5127 — rcRunRg hands each line to onLine below
// while rg runs, one QJsonDocument per line, so the stream is never held
// whole (ANTS-3716 § 4).
//
// ANTS-1304: when context > 0, rg also emits type=="context" events
// around each match. Attribute them to the surrounding match by
// line distance — pending-before buffer for events that precede
// their owning match, direct-append for events that trail one.
//
//
// ANTS-6245 — everything onLine writes sits in one struct, and
// WsSearch::scanOnce returns a fresh one per scan, so the fallback's second
// scan cannot disturb the first one's results.
struct PendingCtx { int line = 0; QString text; };
// ANTS-7318 — a row before it is built: last_per_file holds the current
// file's newest ones and builds them at the file's end.
struct RowDraft { int line = 0; int endLine = 0; QString text; QJsonArray before, after; };

QJsonObject wsRow(const QString &file, const RowDraft &d, bool withContext) {
    QJsonObject m;
    m["file"] = file;
    m["line"] = d.line;
    m["text"] = d.text;
    if (withContext) {
        m["context_before"] = d.before;
        m["context_after"]  = d.after;
    }
    return m;
}
struct ScanState {
    QJsonArray matches;
    // Each deduped row's index in the page before the dedup; empty without one.
    QList<int> firstRows;
    int seenMatchEvents = 0;
    // ANTS-3537 — distinct files that contained a match. rg --json emits
    // exactly one `begin` event per matched file, so counting begins
    // gives the true file count without a per-path set (and independent
    // of the matches[] max_results cap, which count_only bypasses).
    int filesWithMatches = 0;
    // ANTS-3549 — files_only capture: matched files in rg output order
    // plus a parallel per-file match count. rg groups a file's events
    // between its begin/end, so the path is taken from the begin event
    // and each match is attributed to the file whose begin we last saw
    // (filesOnlyCurIdx).
    QStringList filesOnlyOrder;
    QList<int>  filesOnlyHits;
    int         filesOnlyCurIdx = -1;
    // ANTS-4388 — matches_only capture. First-appearance order, so the
    // reply is deterministic and reads like the scan.
    QStringList        distinctOrder;
    QHash<QString,int> distinctIndex;
    QList<int>         distinctHits;
    QList<QSet<QString>> distinctFiles;
    bool truncated = false;
    int lastMatchIdx = -1;  // ANTS-1304: index into matches[] for the
                            // most recent match in the current file
                            // (reset on each begin / end event).
    int lastMatchEnd = 0;   // the line that match ends on
    QList<PendingCtx> pendingBefore;
    // ANTS-5348 — last_per_file state. rg emits a file's events between
    // its begin and end, so the current file's rows are
    // matches[rowsStart..].
    int        rowsStart = 0;        // first row of the last file given rows
    int        fileTotal = 0;        // every match in the current file
    QString    filePath;
    bool       fileSkipped = false;  // the row cap was full when it began
    bool       lastCapCut  = false;
    QJsonArray fileTotals;
    QList<RowDraft> fileRows;        // the current file's newest rows
    bool parseBudgetExceeded = false;
    int  scanCounter = 0;
    // ANTS-7318 — the rows page is full and the file holding the first
    // match it refused has ended, so no later event can change the reply:
    // rg is stopped.
    bool pageFull = false;

    void count(const QString &evType);
    void captureFiles(const QString &rootCanonical, const QString &evType,
                      const QJsonObject &data);
    void captureDistinct(const QString &rootCanonical, const QString &evType,
                         const QJsonObject &data);
    void captureRows(const WsSearch &q, const QString &evType,
                     const QJsonObject &data);
    void flushFileRows(bool withContext);
};

// One scan: how rg ended, and what its events built.
struct WsScanRun {
    RgRun run;
    ScanState scan;
};

// The timeout fallback's answer. `skipped` says why it did not complete (a
// value from the spec's § 4.1), or is empty when `second` holds a complete
// second scan.
struct WsRescan {
    QString skipped;
    WsScanRun second;
};

// ANTS-6254 — what every mode counts, before the event reaches the mode's
// capture.
void ScanState::count(const QString &evType) {
    if (evType == QLatin1String("begin"))
        ++filesWithMatches;   // ANTS-3537: one begin per matched file
    else if (evType == QLatin1String("match"))
        ++seenMatchEvents;
}

// ANTS-3549 — files_only: the path comes from the begin event (rg emits
// exactly one per matched file), which opens a fresh per-file count slot
// for the matches that follow. No row is built and nothing here is
// capped, so a file's count reflects ALL its matches, not just the first N.
void ScanState::captureFiles(const QString &rootCanonical, const QString &evType,
                             const QJsonObject &data) {
    if (evType == QLatin1String("begin")) {
        filesOnlyCurIdx = filesOnlyOrder.size();
        filesOnlyOrder.append(rcRgEventPath(data, rootCanonical));
        filesOnlyHits.append(0);
    } else if (evType == QLatin1String("match") && filesOnlyCurIdx >= 0) {
        ++filesOnlyHits[filesOnlyCurIdx];
    }
}

// ANTS-4388 — matches_only: harvest the distinct matched substrings. rg
// --json already carries each match's own text in data.submatches[].match,
// so no second scan and no `-o` invocation. The max_results ROW cap is
// never reached on purpose: the whole defect was that a 3-string answer
// was truncated at 15 rows with no way to tell whether a fourth existed
// past the cut. `count` and `files_count` therefore come from the full
// uncapped scan, as count_only's `count` already does.
void ScanState::captureDistinct(const QString &rootCanonical, const QString &evType,
                                const QJsonObject &data) {
    if (evType != QLatin1String("match")) return;
    const QString mpath = rcRgEventPath(data, rootCanonical);
    const QJsonArray subs = data.value("submatches").toArray();
    for (const auto &sv : subs) {
        const QString mtext = rcRgText(sv.toObject().value("match"));
        if (mtext.isEmpty()) continue;
        int idx = distinctIndex.value(mtext, -1);
        if (idx < 0) {
            idx = distinctOrder.size();
            distinctIndex.insert(mtext, idx);
            distinctOrder.append(mtext);
            distinctHits.append(0);
            distinctFiles.append(QSet<QString>());
        }
        ++distinctHits[idx];
        distinctFiles[idx].insert(mpath);
    }
}

// The rows: every mode not captured above or by scanOnce's captureCount.
void ScanState::captureRows(const WsSearch &q, const QString &evType,
                            const QJsonObject &data) {
    // The request values a row capture reads, under the verb's names.
    const int maxResults = q.maxResults, offset = q.offset, lastPerFile = q.lastPerFile;
    const int context = q.context, ctxBefore = q.ctxBefore, ctxAfter = q.ctxAfter;
    const QString &rootCanonical = q.rootCanonical;
    const bool matchWrapped = q.matchWrapped, multiline = q.multiline;

    // ANTS-1304: file boundaries reset context tracking — a context
    // event in file B never belongs to a match in file A.
    if (evType == QLatin1String("begin") ||
        evType == QLatin1String("end")) {
        if (lastPerFile > 0) {
            if (evType == QLatin1String("begin")) {
                filePath = rcRgEventPath(data, rootCanonical);
                fileTotal   = 0;
                // Spelled so the scrape tests' anchor on the row cap
                // below stays that line's alone.
                fileSkipped = maxResults <= matches.size();
                if (fileSkipped) lastCapCut = true;
                else rowsStart = matches.size();
            } else {
                flushFileRows(context > 0);
                if (fileTotal > 0)
                    fileTotals.append(QJsonObject{{"file", filePath},
                                                  {"count", fileTotal}});
            }
        }
        lastMatchIdx = -1;
        pendingBefore.clear();
        // ANTS-7318 — a match refused at the cap may still be followed by
        // context for the last row, so the stop waits for its file's end.
        // next_offset needs only that one refused match.
        if (evType == QLatin1String("end") && lastPerFile == 0 && truncated)
            pageFull = true;
        return;
    }

    // ANTS-1304: type=="context" — buffer if no prior match in this
    // file or out-of-window; append to lastMatch.context_after if
    // within +N of its line.
    if (evType == QLatin1String("context") && context > 0) {
        const int ctxLine = data.value("line_number").toInt();
        QString ctxText = rcRgText(data.value("lines"));
        if (ctxText.endsWith(QLatin1Char('\n'))) ctxText.chop(1);
        if (lastPerFile > 0 && !fileRows.isEmpty()) {
            RowDraft &last = fileRows.last();
            if (ctxLine > last.endLine && ctxLine - last.endLine <= ctxAfter) {
                last.after.append(QJsonObject{{"line", ctxLine}, {"text", ctxText}});
                return;
            }
        }
        if (lastMatchIdx >= 0) {
            if (ctxLine > lastMatchEnd && ctxLine - lastMatchEnd <= ctxAfter) {
                QJsonObject prim = matches.at(lastMatchIdx).toObject();
                QJsonArray after = prim.value("context_after").toArray();
                QJsonObject c;
                c["line"] = ctxLine;
                c["text"] = ctxText;
                after.append(c);
                prim["context_after"] = after;
                matches.replace(lastMatchIdx, prim);
                return;
            }
        }
        pendingBefore.append({ctxLine, ctxText});
        return;
    }

    if (evType != QLatin1String("match")) return;
    // ANTS-3547 — offset cursor: skip the first `offset` matches. Placed
    // after onEvent's ++seenMatchEvents (the total count stays uncapped and
    // offset-independent) and before the max_results cap (offset pages
    // within the same cap). Context lines buffered for a skipped match are
    // bounded out by the per-match line-distance filter when the first
    // kept match drains pendingBefore.
    if (lastPerFile > 0) {
        ++fileTotal;
        if (fileSkipped) return;
    } else {
        if (seenMatchEvents <= offset) return;
        if (matches.size() >= maxResults) { truncated = true; return; }
    }

    const int lineNo = data.value("line_number").toInt();
    QString text = rcRgText(data.value("lines"));
    // Strip a single trailing newline that rg includes in `lines.text`.
    if (text.endsWith(QLatin1Char('\n'))) text.chop(1);
    // ANTS-4547 — a --multiline hit's `text` is the WHOLE matched span,
    // line breaks and continuation indent included. A row is one line by
    // contract (every consumer, dedup and the clip included, assumes it),
    // so fold it the same way the match itself was folded. `line` still
    // reports where the span STARTS, which is the question the caller
    // asked.
    // ANTS-8092 — context after the match counts from the line it ends on.
    const int endLine = lineNo + static_cast<int>(text.count(QLatin1Char('\n')));
    if (matchWrapped || multiline) text = text.simplified();

    RowDraft row{lineNo, endLine, std::move(text), {}, {}};
    // ANTS-1304: drain pending-before context — keep entries in
    // [lineNo-N, lineNo-1]; drop older ones (they belonged to
    // nothing reachable in this file).
    if (context > 0) {
        for (const auto &p : pendingBefore) {
            if (p.line >= lineNo - ctxBefore && p.line < lineNo) {
                QJsonObject c;
                c["line"] = p.line;
                c["text"] = p.text;
                row.before.append(c);
            }
        }
        pendingBefore.clear();
    }
    // ANTS-5348 — over N rows in this file: drop its oldest. ANTS-7318 — the
    // drafts become rows at the file's end, so a dropped one is never built.
    if (lastPerFile > 0) {
        fileRows.append(std::move(row));
        if (fileRows.size() > lastPerFile) fileRows.removeFirst();
        return;
    }
    matches.append(wsRow(rcRgEventPath(data, rootCanonical), row, context > 0));
    lastMatchIdx = matches.size() - 1;
    lastMatchEnd = row.endLine;
}

// ANTS-7318 — the current file's drafts, built into matches[]: at the file's
// end, and after a scan cut short inside a file.
void ScanState::flushFileRows(bool withContext) {
    for (const RowDraft &d : std::as_const(fileRows))
        matches.append(wsRow(filePath, d, withContext));
    fileRows.clear();
}

// One rg scan into a fresh ScanState. The timeout fallback's second scan calls
// this again, so the first scan's results are never wiped or put back.
//
// ANTS-3405 — bound the parse loop by the wall budget too, not just the
// rg process. rg --json over a repo with large data blobs (a ~1.2 MB
// YAML, per-locale files, *.mo binaries) can emit an enormous match
// stream; this loop iterates EVERY line
// regardless of max_results (to count seenMatchEvents), so a huge
// stream blew the client's ~60 s transport timer with a raw -32000 and
// no envelope (RetroDB feedback). Cap the total at rg-budget + an equal
// parse budget and return the same soft rg_failed envelope instead.
// Checked every 2048 events so the timer cost is negligible.
// ANTS-6245 — the fallback's scan is given its own deadline.
WsScanRun WsSearch::scanOnce(const QStringList &argv, int rgBudgetMs,
                             qint64 totalBudgetMs, qint64 stdoutCap) const {
    WsScanRun out;
    ScanState &scan = out.scan;
    // ANTS-6254 — every event goes through onEvent, which counts what every
    // mode counts and hands the event's type and `data` to this call's
    // capture. Each mode has its own capture, chosen once before the scan.
    // The three row-eliminating flags are exclusive (ANTS-6252), so the choice
    // has no order.
    std::function<void(const QString &evType, const QJsonObject &data)> capture;
    const auto onEvent = [&](const QJsonObject &ev) {
        const QString evType = ev.value("type").toString();
        scan.count(evType);
        capture(evType, ev.value("data").toObject());
    };

    // ANTS-7169 — count_only's reply reads only what onEvent counts.
    const auto captureCount = [](const QString &, const QJsonObject &) {};
    if (countOnly) capture = captureCount;
    else if (filesOnly) capture = [&](const QString &evType, const QJsonObject &data) {
        scan.captureFiles(rootCanonical, evType, data);
    };
    else if (matchesOnly) capture = [&](const QString &evType, const QJsonObject &data) {
        scan.captureDistinct(rootCanonical, evType, data);
    };
    else capture = [&](const QString &evType, const QJsonObject &data) {
        scan.captureRows(*this, evType, data);
    };

    // Once the parse budget is blown the rest of the stream is ignored; rg
    // itself stays bounded by its own wall budget.
    const auto onLine = rcRgEventReader(wall, totalBudgetMs, scan.scanCounter,
                                        scan.parseBudgetExceeded, onEvent);
    out.run = rcRunRg(argv, rootCanonical, rgBudgetMs, stdoutCap, onLine,
                      &scan.pageFull);
    if (lastPerFile > 0) scan.flushFileRows(context > 0);
    return out;
}

// ANTS-6245 — a literal scan the wall budget stopped is run again without
// the files git has proved cannot hold the text. See WsRescan for the answer.
WsRescan WsSearch::timeoutFallback(const QStringList &argv, qint64 stdoutCap) const {
    if (isRegex || matchWrapped) return {QStringLiteral("regex"), {}};
    const QByteArray patternBytes = pattern.toUtf8();
    // ANTS-6245 — any byte below 0x20 skips the rescan whole, although
    // needle() would cut around it.
    if (std::any_of(patternBytes.cbegin(), patternBytes.cend(),
                    [](char c) { return c >= 0 && c < 0x20; }))
        return {QStringLiteral("control_char"), {}};
    const int fallbackMs = SearchPrefilter::fallbackBudgetMs(budgetMs);
    if (fallbackMs < kWorkspaceSearchMinBudgetMs)
        return {QStringLiteral("budget"), {}};
    const QByteArray needle = SearchPrefilter::needle(patternBytes);
    if (needle.size() < SearchPrefilter::kMinNeedleBytes)
        return {QStringLiteral("short_needle"), {}};

    QElapsedTimer spent;
    spent.start();
    // The pattern reaches git as file content only, never as an argument.
    // ANTS-8092 — in a Flatpak git runs on the host, which cannot see this
    // app's /tmp but sees its cache folder at the same path.
    const QString needleDir = HostExec::inFlatpak()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
        : QDir::tempPath();
    QTemporaryFile needles(needleDir + QStringLiteral("/ants-needle-XXXXXX"));
    if (!needles.open()) return {QStringLiteral("git_failed"), {}};
    needles.write(SearchPrefilter::needleFile(needle));
    needles.close();

    QStringList lanePathspec;
    if (!laneRel.isEmpty() && laneRel != QLatin1String("."))
        lanePathspec << QStringLiteral("--")
                     << (QStringLiteral(":(literal)") + laneRel);
    const QStringList steps[] = {
        QStringList{QStringLiteral("ls-files"), QStringLiteral("-z"),
                    QStringLiteral("-t"), QStringLiteral("-v"),
                    QStringLiteral("-c"), QStringLiteral("-m"),
                    QStringLiteral("-s")} + lanePathspec,
        QStringList{QStringLiteral("grep"), QStringLiteral("--cached"),
                    QStringLiteral("-l"), QStringLiteral("-z"),
                    QStringLiteral("-i"), QStringLiteral("-F"),
                    QStringLiteral("-f"), needles.fileName()} + lanePathspec,
        QStringList{QStringLiteral("ls-files"), QStringLiteral("-z"),
                    QStringLiteral("--"),
                    QStringLiteral(":(exclude,attr:!filter !ident "
                                   "!working-tree-encoding)")},
    };
    QByteArray listed[3];
    for (int i = 0; i < 3; ++i) {
        const qint64 left = fallbackMs - spent.elapsed();
        if (left <= 0) return {QStringLiteral("git_failed"), {}};
        const GitWrap::Result r = GitWrap::runWithin(
            rootCanonical, steps[i], -1, static_cast<int>(left), true);
        // `git grep` exits 1 when no file holds the needle.
        const bool exitOk = r.exitCode == 0 || (i == 1 && r.exitCode == 1);
        if (!r.started || r.timedOut || r.crashed || !exitOk)
            return {QStringLiteral("git_failed"), {}};
        listed[i] = r.stdoutBytes;
    }
    const QStringList skip =
        SearchPrefilter::skipList(listed[0], listed[1], listed[2]);
    if (skip.isEmpty()) return {QStringLiteral("no_gain"), {}};
    const qint64 left = fallbackMs - spent.elapsed();
    if (left <= 0) return {QStringLiteral("git_failed"), {}};

    // The skip globs go last among the globs, before argv's `-- pattern lane`
    // tail, pushed last where argv is built.
    constexpr int kTailArgs = 3;
    const auto tailAt = argv.size() - kTailArgs;
    QStringList argv2 = argv.mid(0, tailAt);
    argv2 << SearchPrefilter::skipArgs(skip) << argv.mid(tailAt);
    WsScanRun rescan = scanOnce(argv2, static_cast<int>(left),
                                wall.elapsed() + left * 2, stdoutCap);
    const RgRun &second = rescan.run;
    if (second.startFailed || second.hardKilled || second.outputCapped
        || second.crashed || rescan.scan.parseBudgetExceeded
        // ANTS-7318 — a stopped rg reports its signal, not rg's exit code.
        || (second.exitCode >= 2 && !second.stoppedEarly))
        return {QStringLiteral("scan_failed"), {}};
    return {QString(), std::move(rescan)};
}

// After the scan: what the run says about it, settled for the replies
// (scanCutShort, scanCutReason, nothingFound, hiddenGlobZero), and the
// refusal for a run that failed.
std::optional<QJsonDocument> WsSearch::classifyRun(const RgRun &run,
                                                  const ScanState &scan) {
    const auto &seenMatchEvents = scan.seenMatchEvents;
    const auto &parseBudgetExceeded = scan.parseBudgetExceeded;
    if (run.startFailed) {
        return QJsonDocument(wsErr("rg_failed",
            QStringLiteral("workspace-search: %1").arg(run.startDiagnosis)));
    }
    // ANTS-5052 — a run stopped at the output ceiling is a partial answer,
    // reported as a hard-killed one is: truncated, in every mode. This covers
    // both; `run.hardKilled` alone is the wall-budget kill.
    scanCutShort = run.hardKilled || run.outputCapped;
    const QByteArray &stderrTail = run.stderrTail;
    // ANTS-5323 — the parse budget is time too, so it reports as timeout.
    scanCutReason =
        (run.hardKilled || parseBudgetExceeded) ? QStringLiteral("timeout")
        : run.outputCapped ? QStringLiteral("output_cap") : QString();

    if (run.crashed) {
        QJsonObject o = wsErr("rg_failed",
            QStringLiteral("workspace-search: rg crashed (exit status not normal)"));
        if (!stderrTail.isEmpty()) o["stderr"] = QString::fromUtf8(stderrTail);
        return QJsonDocument(o);
    }
    // ANTS-5711 — "nothing parsed" is counted on match events, not on
    // matches[]: files_only, matches_only and count_only build no rows, so
    // an empty matches[] dropped the results those modes had already found.
    nothingFound = seenMatchEvents == 0;
    // ANTS-6958 — the hidden-glob advisory's one zero, for every mode. An
    // offset paging past real matches, or a matches_only search whose every
    // hit is empty-width, found something, so it is not this zero.
    hiddenGlobZero = nothingFound && hiddenGlobSkipped;
    // rg exit codes: 0 = matches found, 1 = no matches (still ok),
    // 2 = error. Anything ≥ 2 (or hard-kill) is treated as failure
    // only when no matches were parsed.
    if (run.exitCode >= 2 && nothingFound && !scanCutShort) {
        QJsonObject o = wsErr("rg_failed",
            QStringLiteral("workspace-search: rg returned non-zero exit code %1")
                .arg(run.exitCode));
        if (!stderrTail.isEmpty()) o["stderr"] = QString::fromUtf8(stderrTail);
        if (stderrTail.contains("PCRE2"))
            o["hint"] = QStringLiteral(
                "this pattern needs ripgrep's PCRE2 engine, for look-around or "
                "backreferences; if this ripgrep has none, rewrite the pattern "
                "without them");
        // ANTS-4851 — rg's own remedy names its flag, not this verb's argument.
        else if (stderrTail.contains("--multiline"))
            o["hint"] = QStringLiteral(
                "this regex crosses a line break: pass `multiline:true`, which "
                "is what ripgrep's `--multiline` above means on this verb");
        return QJsonDocument(o);
    }
    // rg found something and also failed somewhere. Only the count is reported:
    // its messages name paths (ANTS-1248-INV-8).
    if (run.exitCode >= 2 && !scanCutShort)
        scanErrors = qMax(1, static_cast<int>(stderrTail.count('\n')));
    // A REAL hard kill only: a run stopped at the output ceiling (ANTS-5052)
    // has output, just not all of it, and falls through to a truncated reply
    // — reporting it as a wall-budget timeout would name the wrong limit.
    if (run.hardKilled && nothingFound) {
        // No partial results — surface the hard kill rather than
        // pretending the search finished cleanly. ANTS-1565-INV-3/4 —
        // include the effective budget and a fallback hint so callers
        // know what to try next without a doc round-trip.
        QJsonObject o = wsErr("rg_failed",
            QStringLiteral("workspace-search: rg exceeded %1 s wall budget, hard-killed")
                .arg(budgetSec));
        o["timeout_sec"] = budgetSec;
        o["hint"] = QStringLiteral(
            "Repeat the search, since the first pass warms the disk cache; or "
            "try a narrower lane= or glob= filter, raise timeout_sec "
            "(max %1), or fall back to `Bash rg` for one-off queries")
                .arg(kWorkspaceSearchMaxBudgetMs / 1000);
        o["timeout_fallback_skipped"] = fallbackSkipped;   // ANTS-6245
        return QJsonDocument(o);
    }
    // ANTS-3405 — parse budget blown with no partial results: return the
    // same soft rg_failed envelope (never a raw transport timeout). With
    // partial results, fall through and flag truncated below.
    if (parseBudgetExceeded && nothingFound) {
        QJsonObject o = wsErr("rg_failed",
            QStringLiteral("workspace-search: match stream too large to parse "
                           "within %1 s wall budget").arg(budgetSec));
        o["timeout_sec"] = budgetSec;
        o["hint"] = QStringLiteral(
            "the query matched too much to parse in time — narrow with a "
            "lane= / glob= filter or a more specific pattern, exclude large "
            "data blobs, raise timeout_sec (max %1), or fall back to `Bash rg`")
                .arg(kWorkspaceSearchMaxBudgetMs / 1000);
        return QJsonDocument(o);
    }
    return std::nullopt;
}

// Whether the reply is partial, and the page size the next_offset cursor reads.
void WsSearch::settleTruncation(ScanState &scan) {
    auto &matches = scan.matches;
    auto &truncated = scan.truncated;
    auto &lastCapCut = scan.lastCapCut;
    const auto &rowsStart = scan.rowsStart;
    const auto &seenMatchEvents = scan.seenMatchEvents;
    const auto &parseBudgetExceeded = scan.parseBudgetExceeded;
    // ANTS-1248-INV-4: post-cap detection — truncated iff we either
    // saw more match events than max_results, or the hard kill / parse
    // budget cut us off mid-stream (ANTS-3405).
    // ANTS-3547 — `offset` shifts the returned window to [offset, offset+N):
    // there is "more" iff the total exceeds what this page covers. Capture the
    // raw (pre-dedup) page size now for the next_offset cursor below — dedup
    // reassigns matches[] to the collapsed array, losing the count.
    // ANTS-5348 — a cap landing inside the last file given rows keeps that
    // file's newest rows. Rows last_per_file dropped are the request, so
    // only the cap counts as truncation.
    if (lastPerFile > 0 && matches.size() > maxResults) {
        const int over = static_cast<int>(matches.size()) - maxResults;
        for (int k = 0; k < over; ++k) matches.removeAt(rowsStart);
        lastCapCut = true;
    }
    pageMatchCount = matches.size();
    // ANTS-7168 — only the rows modes build rows to cut.
    const bool rowsCut = !(countOnly || filesOnly || matchesOnly)
        && (lastPerFile > 0 ? lastCapCut : seenMatchEvents > offset + matches.size());
    if (rowsCut || scanCutShort || parseBudgetExceeded)
        truncated = true;
}

// The echoes every ok:true reply ends with, in every mode, so a field
// added here cannot reach one reply and miss the rest. Since ANTS-7907
// most fire only for a non-default value, a cut-off reply, or verbose.
// `truncated` is the scan's, as settleTruncation left it.
void WsSearch::echoEffectiveArgs(QJsonObject &out, bool truncated) const {
    // ANTS-7907 — an argument left at its default is not echoed: every reply
    // paid for it and the caller knows the defaults. verbose:true echoes all.
    // ANTS-1452-INV-4: a changed filter still echoes, so a zero it caused
    // shows.
    if (verbose) out["pattern"] = pattern;   // the caller sent it
    if (verbose || !respect_gitignore) out["respect_gitignore"] = respect_gitignore;
    if (verbose || include_hidden)     out["include_hidden"]    = include_hidden;
    // ANTS-4547 — activation-gated: a caller reading zero matches needs
    // to know whether the wrapped rule was in force.
    if (matchWrapped) out["match_wrapped"] = true;
    if (scanErrors > 0) {
        out["scan_errors"] = scanErrors;
        if (!out.contains("hint"))
            out["hint"] = QStringLiteral(
                "ripgrep could not search some files or folders (no permission, or "
                "an unreadable file), so matches in them are missing");
    }
    if (!presetGlobs.isEmpty())
        out["exclude_preset_globs"] = QJsonArray::fromStringList(presetGlobs);
    // ANTS-5705 — a reply that left files out says which.
    if (!generatedSkipped.isEmpty())
        out["generated_skipped"] = QJsonArray::fromStringList(generatedSkipped);
    // ANTS-1565-INV-4: echo the effective wall-clock budget where the caller
    // changed it or the reply was cut off, so they see which budget applied.
    if (verbose || truncated || budgetMs != kWorkspaceSearchHardKillMs)
        out["timeout_sec"] = budgetSec;
    if (verbose || truncated) out["elapsed_ms"] = static_cast<int>(wall.elapsed());
    // ANTS-6245 — a timed-out scan says whether the git route finished it.
    if (fallbackUsed) out["timeout_fallback"] = QStringLiteral("git_index");
    else if (!fallbackSkipped.isEmpty())
        out["timeout_fallback_skipped"] = fallbackSkipped;
    // ANTS-4753 — first in the normal path's hint chain, which yields to it.
    if (hiddenGlobZero) rcStampHiddenGlobSkipped(out);
    // ANTS-7870 — `a|b` searched as text is the usual wasted first call, so
    // every mode's zero reply says it.
    if (!hiddenGlobZero && literalPipeZero())
        out["hint"] = QStringLiteral(
            "`|` is matched as a literal character with regex:false; pass "
            "regex:true for alternation.");
    // ANTS-6188 — a zero or a cut-off reply says what the walk left out.
    if (!include_hidden && (nothingFound || truncated)) {
        QJsonArray hiddenDirs;
        const QStringList dirs = QDir(laneAbs).entryList(
            {QStringLiteral(".*")}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
        for (const QString &d : dirs)
            if (d != QLatin1String(".git")) hiddenDirs.append(d);
        if (!hiddenDirs.isEmpty()) {
            out["hidden_dirs_skipped_count"] = int(hiddenDirs.size());  // ANTS-7907
            if (verbose) {
                out["hidden_dirs_skipped"] = hiddenDirs;
                out["hidden_dirs_hint"] = QStringLiteral(
                    "these were not searched; pass include_hidden:true to search them");
            }
        }
    }
    // ANTS-6202 — ripgrep reads `|` in a glob as a literal character.
    if (nothingFound && !globs.filter(QStringLiteral("|")).isEmpty())
        out["glob_hint"] = QStringLiteral(
            "`|` in a glob is a literal character; write alternatives as {a,b}");
}

// ANTS-4388 — matches_only: the DISTINCT matched substrings. Placed
// beside count_only for the same reason (no rows to dedup, clip or cap).
QJsonDocument WsSearch::matchesOnlyReply(const ScanState &scan, int maxBytes) const {
    const auto &distinctOrder = scan.distinctOrder;
    const auto &distinctHits = scan.distinctHits;
    const auto &distinctFiles = scan.distinctFiles;
    const auto &seenMatchEvents = scan.seenMatchEvents;
    const auto &filesWithMatches = scan.filesWithMatches;
    const auto &parseBudgetExceeded = scan.parseBudgetExceeded;
    QJsonArray distinct;
    // The cap applies to DISTINCT VALUES, not occurrences. That is the
    // property the whole mode exists for: a search for `{{[A-Z_]+}}`
    // returned 15 rows and truncated:true where the true answer was three
    // strings, and a caller stopping at the default had no way to know
    // whether a fourth existed past the cut — which is how a placeholder
    // missed at scaffold time ships into a new project's README.
    // `emitCount`, not `emit` — the latter is a Qt keyword.
    const int emitCount =
        qMin(static_cast<int>(distinctOrder.size()), maxResults);
    for (int i = 0; i < emitCount; ++i) {
        QJsonObject m;
        m["text"]        = distinctOrder.at(i);
        m["count"]       = distinctHits.at(i);
        m["files_count"] = static_cast<int>(distinctFiles.at(i).size());
        distinct.append(m);
    }
    rcClipMatchTextFields(distinct, maxMatchBytes);   // ANTS-8092
    QJsonObject out;
    out["ok"]             = true;
    out["matches"]        = distinct;
    out["distinct_count"] = static_cast<int>(distinctOrder.size());
    out["count"]          = seenMatchEvents;
    out["files_count"]    = filesWithMatches;
    out["matches_only"]   = true;
    // Truncated means the ANSWER is partial — the distinct set exceeded
    // max_results, or the scan itself was cut off. Not merely that many
    // occurrences were seen, which is the normal case here.
    out["truncated"] = (distinctOrder.size() > emitCount) ||
                       scanCutShort || parseBudgetExceeded;
    if (!scanCutReason.isEmpty())
        rcStampTruncatedReason(out, scanCutReason, budgetSec);
    else if (distinctOrder.size() > emitCount)
        rcStampTruncatedReason(out, QStringLiteral("max_results"), budgetSec);
    echoEffectiveArgs(out, scan.truncated);
    // ANTS-8092 — the byte cap the rows have. The rows are already lean.
    RemoteControl::downshiftMatches(out, true, out.value("truncated").toBool(), maxBytes,
                                    rcApplyHeadlineOnly);
    if (out.contains("results_dropped") && !out.contains("truncated_reason"))
        rcStampTruncatedReason(out, QStringLiteral("bytes"), budgetSec);
    return QJsonDocument(out);
}

// ANTS-3537 — count_only: return the totals with no row bodies. Placed
// after the genuine-error guards above (rg crash / exit≥2 / hard-kill or
// parse-budget with zero results already returned rg_failed) but before
// the dedup / clip / enclosing_symbol / byte-cap stages, all of which
// operate on matches[] we do not emit. `count` is seenMatchEvents — the
// TRUE total (it is incremented before the max_results cap), so unlike
// the normal envelope a >max_results result is NOT flagged truncated;
// truncated here means the COUNT itself is partial (the scan was
// hard-killed or the parse budget was exceeded mid-stream). The filter
// echoes mirror the ok:true path so a 0-count stays diagnosable.
QJsonDocument WsSearch::countOnlyReply(const ScanState &scan) const {
    const auto &seenMatchEvents = scan.seenMatchEvents;
    const auto &filesWithMatches = scan.filesWithMatches;
    const auto &parseBudgetExceeded = scan.parseBudgetExceeded;
    QJsonObject out;
    out["ok"]          = true;
    out["count"]       = seenMatchEvents;
    out["files_count"] = filesWithMatches;
    out["truncated"]   = (scanCutShort || parseBudgetExceeded);
    out["count_only"]  = true;
    if (!scanCutReason.isEmpty())
        rcStampTruncatedReason(out, scanCutReason, budgetSec);
    echoEffectiveArgs(out, scan.truncated);
    return QJsonDocument(out);
}

// ANTS-3549 — files_only: return the distinct matched-file set (with
// per-file hit counts) and no row bodies. Placed alongside count_only —
// after the genuine-error guards, before the dedup / clip / enclosing /
// byte-cap stages that all operate on matches[] we never emit. The file
// list is NOT capped by max_results (like count_only's count it is
// complete), and the per-file counts are uncapped too. `count` is the
// true total match count across all files; `truncated` means the SCAN was
// cut off (hard-kill / parse budget), never the row cap.
QJsonDocument WsSearch::filesOnlyReply(const ScanState &scan) const {
    const auto &filesOnlyOrder = scan.filesOnlyOrder;
    const auto &filesOnlyHits = scan.filesOnlyHits;
    const auto &seenMatchEvents = scan.seenMatchEvents;
    const auto &filesWithMatches = scan.filesWithMatches;
    const auto &parseBudgetExceeded = scan.parseBudgetExceeded;
    QJsonArray files;
    for (int i = 0; i < filesOnlyOrder.size(); ++i) {
        QJsonObject fe;
        fe["file"]  = filesOnlyOrder.at(i);
        fe["count"] = filesOnlyHits.at(i);
        files.append(fe);
    }
    QJsonObject out;
    out["ok"]          = true;
    out["files"]       = files;
    out["files_count"] = filesWithMatches;
    out["count"]       = seenMatchEvents;
    out["truncated"]   = (scanCutShort || parseBudgetExceeded);
    out["files_only"]  = true;
    if (!scanCutReason.isEmpty())
        rcStampTruncatedReason(out, scanCutReason, budgetSec);
    echoEffectiveArgs(out, scan.truncated);
    return QJsonDocument(out);
}

// ANTS-1501 — near-duplicate excerpt dedup. Broad queries that hit
// a common code shape ("emit signalName", `connect(`, "qDebug() <<")
// repeat the same surrounding text across N files. Group by
// whitespace-normalised excerpt; emit the first verbatim with
// `also_at: [{file, line}, …]` carrying the rest. Default on; pass
// dedup:false to preserve per-match verbatim output.
// Returns how many rows it folded into another row's also_at. `firstRows`
// gets, for each row kept, its index among the rows handed in.
int dedupMatches(QJsonArray &matches, QList<int> &firstRows) {
    int dedupCollapsed = 0;
    QHash<QString, int> firstByKey;  // normalised text → matches index
    QJsonArray collapsed;
    for (qsizetype row = 0; row < matches.size(); ++row) {
        const QJsonObject m = matches.at(row).toObject();
        QString key = m.value("text").toString().simplified();
        const auto it = firstByKey.find(key);
        if (it == firstByKey.end()) {
            firstByKey.insert(key, collapsed.size());
            collapsed.append(m);
            firstRows.append(static_cast<int>(row));
        } else {
            QJsonObject prim = collapsed.at(*it).toObject();
            QJsonArray alsoAt = prim.value("also_at").toArray();
            QJsonObject loc;
            loc["file"] = m.value("file").toString();
            loc["line"] = m.value("line").toInt();
            alsoAt.append(loc);
            prim["also_at"] = alsoAt;
            collapsed.replace(*it, prim);
            ++dedupCollapsed;
        }
    }
    matches = collapsed;
    return dedupCollapsed;
}

// ANTS-2220 — enclosing_symbol: annotate each match with the function /
// method it lives inside, folding the common "which function is this in?"
// follow-up into the search (the way find_definition include_body folded
// in the post-find read). Opt-in (default off): one FileOutline::compute
// per UNIQUE matched file (cached), then each match resolves to the
// nearest-preceding symbol by start line — the same flat outline map
// read_region symbol-mode uses. Heuristic: a match in the gap between two
// top-level symbols attributes to the preceding one (the flat outline
// carries start lines only — precise brace-bounded attribution is out of
// scope). Cost scales with the number of distinct matched files, so it is
// off by default and only paid when asked for.
//
// One outline scan per UNIQUE matched file, cached by relative path. A file
// this verb cannot outline at all is listed in enclosingUnavailable.
struct OutlineCache {
    QString rootCanonical;
    QHash<QString, QJsonArray> outlineCache;
    QStringList enclosingUnavailable;

    const QJsonArray &symbolsFor(const QString &relFile) {
        const auto it = outlineCache.find(relFile);
        if (it != outlineCache.end()) return it.value();
        QJsonArray syms;
        const QString absPath = QDir::isAbsolutePath(relFile)
            ? relFile
            : rootCanonical + QLatin1Char('/') + relFile;
        const QJsonObject outline = FileOutline::compute(
            absPath, FileOutline::Mode::Auto,
            /*includeDocComment=*/false, FileOutline::kMaxSymbolsCap);
        syms = RemoteControl::enclosingSymbols(outline);   // ANTS-7276
        // The language, not the symbol count, decides "unavailable": an
        // outlined file that happens to declare nothing is a different
        // fact from one this verb cannot outline at all.
        if (!outline.value("ok").toBool()
            || outline.value("language").toString()
                   == QLatin1String("unknown")) {
            enclosingUnavailable.append(relFile);
        }
        return *outlineCache.insert(relFile, syms);
    }
};

// Annotates each row, and each place folded into its also_at (ANTS-5310), with
// its enclosing symbol; returns how many ROWS it annotated.
int annotateEnclosing(QJsonArray &matches, OutlineCache &outlines) {
    const auto annotate = [&outlines](QJsonObject &m) {
        const QString enclosing = RemoteControl::enclosingSymbolForLine(
            outlines.symbolsFor(m.value("file").toString()),
            m.value("line").toInt());
        if (!enclosing.isEmpty()) m["enclosing"] = enclosing;
        return !enclosing.isEmpty();
    };
    int enclosingAnnotated = 0;
    for (qsizetype i = 0; i < matches.size(); ++i) {
        QJsonObject row = matches.at(i).toObject();
        if (annotate(row)) ++enclosingAnnotated;
        QJsonArray also = row.value("also_at").toArray();
        for (qsizetype k = 0; k < also.size(); ++k) {
            QJsonObject place = also.at(k).toObject();
            if (annotate(place)) also.replace(k, place);
        }
        if (!also.isEmpty()) row["also_at"] = also;
        matches.replace(i, row);
    }
    return enclosingAnnotated;
}

// ANTS-7870 — nothing found for a literal pattern holding one unescaped `|`.
// `||` is left out: it is code, not an alternation. The entity hint outranks it.
bool WsSearch::literalPipeZero() const {
    static const QRegularExpression pipe(QStringLiteral(R"((?<![\\|])\|(?!\|))"));
    return nothingFound && !isRegex && !rcContainsHtmlEntity(pattern)
        && pipe.match(pattern).hasMatch();
}

// The zero-match hints and the advisories a rows reply carries.
void WsSearch::stampHints(QJsonObject &out, const QJsonArray &matches) const {
    // Zero-match hints. The chain sets `hint` at most once; the first branch
    // that applies wins, in this order:
    //   1. ANTS-4753 hidden glob: the walk never reached the path, so no
    //      diagnosis about the PATTERN can be right.
    //   2. ANTS-4420 HTML entity: the most specific diagnosis; when the
    //      pattern also has whitespace, the entity is the actual defect.
    //   3. ANTS-7870 a `|` searched literally.
    //   4. ANTS-2045 multi-word: a query is matched as ONE pattern, not as
    //      AND-ed terms, so a natural-language phrase finds nothing.
    //   5. ANTS-3466 other regex metacharacters with regex:false.
    // Pure response-shaping; search semantics are unchanged.
    if (hiddenGlobZero) {
        // echoEffectiveArgs stamps it below, as it does on every mode's reply.
    }
    else if (nothingFound && rcContainsHtmlEntity(pattern)) {
        out["hint"] = QStringLiteral(
            "pattern contains HTML entities (e.g. &lt; &gt; &amp;) — did you "
            "mean the literal characters (< > & \") ? Searching HTML/XML "
            "source is where this slip happens, and a zero-match reply is the "
            "one case with no other signal to re-examine the pattern.");
    }
    else if (literalPipeZero()) {
        // echoEffectiveArgs stamps it, as it does the hidden-path hint.
    }
    else if (nothingFound && pattern.trimmed().contains(QChar(' '))) {
        out["hint"] = isRegex
            ? QStringLiteral("query matched as one regex pattern (its spaces "
                "are literal); for a phrase search pass a single token, or "
                "AND terms with .*")
            : QStringLiteral("query matched as one literal phrase, not as "
                "separate words; pass a single token, or set regex:true and "
                "join terms with .* to AND them");
    }
    // ANTS-3466 — companion to ANTS-2045 for the no-whitespace case: a
    // metacharacter-bearing single token (e.g. `A|B|C`) with regex:false is
    // matched literally, finds nothing, and previously returned no hint — an
    // LLM caller misreads that as "symbol absent". Only fires when the phrase
    // hint above did not (no whitespace), so `hint` is never double-set.
    else if (nothingFound && !isRegex
             && rcLooksLikeRegexButLiteral(pattern)) {
        out["hint"] = QStringLiteral(
            "pattern contains regex metacharacters (e.g. |, .*, [ ]) but "
            "regex:false, so it was matched literally and found nothing — "
            "did you mean regex:true?");
    }
    // ANTS-2181 — complementary advisory: a regex alternation carrying very
    // short bare terms substring-matches inside longer words (the "tan in
    // constant" self-inflicted-noise class). Pure response-shaping, distinct
    // key from the zero-match `hint` above; pairs with the leaner_call_hint
    // appended downstream.
    if (isRegex) {
        const QStringList shortTerms = rcShortBareAltTerms(pattern);
        if (!shortTerms.isEmpty()) {
            out["regex_advisory"] = QStringLiteral(
                "alternation contains short bare term(s) [%1] that match "
                "inside longer words (e.g. \"tan\" in \"constant\"); anchor "
                "with \\b (e.g. \\b%2\\b) or raise specificity to cut noise")
                    .arg(shortTerms.join(QStringLiteral(", ")),
                         shortTerms.first());
        }
    }
    // ANTS-5278 — "who calls X" asked as a text search pays for every MENTION
    // of X, prose included. A bare identifier is the shape that question
    // takes; say so only when this call paid for it (context, or a cut-off),
    // and never refuse: "where is X mentioned" is a real question too.
    static const QRegularExpression bareIdent(
        QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    if (!matches.isEmpty() && bareIdent.match(pattern).hasMatch()
        && (context > 0 || out.value("truncated").toBool())) {
        out["call_site_hint"] = QStringLiteral(
            "for who CALLS %1, find_caller or trace returns the call sites "
            "alone; this search returns every mention, prose included.")
                .arg(pattern);
    }
}

// The rows reply, for every mode not answered above: dedup, clip, headline,
// the enclosing symbol, then the envelope with its hints and echoes. The verb
// caps its bytes after.
QJsonObject WsSearch::rowsEnvelope(const QJsonObject &req, ScanState &scan) const {
    auto &matches = scan.matches;
    const auto &truncated = scan.truncated;
    const auto &fileTotals = scan.fileTotals;
    const auto &seenMatchEvents = scan.seenMatchEvents;
    // ANTS-1501 — near-duplicate excerpt dedup (dedupMatches). Default on.
    const bool dedupOn =
        req.value(QStringLiteral("dedup")).toBool(true);
    int dedupCollapsed = 0;
    if (dedupOn && matches.size() > 1) dedupCollapsed = dedupMatches(matches, scan.firstRows);

    // ANTS-1876 — pipeline step 3: max_match_bytes clip (post-dedup
    // so the dedup key sees the unclipped text, INV-4). The clip
    // walks both the primary `text` and every `text` inside the
    // context_before / context_after arrays.
    if (maxMatchBytes > 0) {
        rcClipMatchTextFields(matches, maxMatchBytes);
    }
    // ANTS-1876 — pipeline step 4: headline_only rename + context
    // drop. Per match: text → headline; context_before /
    // context_after removed. also_at is untouched (it carries no
    // text field; INV-5b).
    if (headlineOnly) {
        rcApplyHeadlineOnly(matches);
    }

    // ANTS-2220 — enclosing_symbol (annotateEnclosing). Opt-in, default off.
    const bool enclosingSymbol =
        req.value(QStringLiteral("enclosing_symbol")).toBool(false);
    // ANTS-4901 — what the annotation actually managed, reported on the
    // envelope. A row carries no `enclosing` for two reasons that look
    // identical from outside: it sits above the first symbol (legitimate, the
    // heuristic's documented empty case), or its language has no outline at
    // all, in which case NO row in that file can ever be annotated. The
    // reporter measured the second across a whole tree and had to call
    // file_outline separately to learn which — the round-trip the annotation
    // exists to remove. Same class as spec_lint's sections_checked:false: a
    // caller who cannot tell "checked, nothing there" from "never ran" reads
    // the second as the first.
    int enclosingAnnotated = 0;
    OutlineCache outlines{rootCanonical, {}, {}};
    if (enclosingSymbol && !matches.isEmpty())
        enclosingAnnotated = annotateEnclosing(matches, outlines);
    const QStringList &enclosingUnavailable = outlines.enclosingUnavailable;

    QJsonObject out;
    out["ok"]         = true;
    out["matches"]    = matches;
    out["truncated"]  = truncated;
    // ANTS-4901 — opt-in only, so a search that did not ask for the
    // annotation returns the envelope it always did. The count rides every
    // annotated search (a stated zero is the answer); the file list only when
    // non-empty, capped so a sweep over a large un-outlined tree reports the
    // fact without carrying a thousand paths.
    if (enclosingSymbol) {
        out["enclosing_annotated"] = enclosingAnnotated;
        if (!enclosingUnavailable.isEmpty()) {
            constexpr int kUnavailableCap = 20;
            QJsonArray un;
            for (int i = 0; i < enclosingUnavailable.size()
                            && i < kUnavailableCap; ++i)
                un.append(enclosingUnavailable.at(i));
            out["enclosing_symbol_unavailable"] = un;
            out["enclosing_symbol_unavailable_count"] =
                int(enclosingUnavailable.size());
        }
    }
    // ANTS-3547 — offset cursor echoes. Echo `offset` only when non-default
    // (keeps the common offset=0 envelope byte-identical), and emit
    // `next_offset` — the page-N+1 cursor — when more matches remain beyond
    // this page (mirrors roadmap_query). next_offset is in raw match-event
    // space so it composes with dedup: each page dedups within itself, and the
    // next page resumes at the raw cursor. Not emitted on a hard-kill / parse
    // -budget / byte-cap-only truncation (there is no coherent match cursor).
    if (offset > 0) out["offset"] = offset;
    if (lastPerFile > 0) {
        out["last_per_file"] = lastPerFile;   // ANTS-5348
        out["file_totals"]   = fileTotals;
    } else if (seenMatchEvents > offset + pageMatchCount) {
        out["next_offset"] = offset + pageMatchCount;
    }
    if (dedupOn && (verbose || dedupCollapsed > 0)) {   // ANTS-7907
        out["dedup"]            = true;
        out["dedup_collapsed"]  = dedupCollapsed;
    }
    stampHints(out, matches);
    echoEffectiveArgs(out, truncated);
    // ANTS-1876 INV-6, as ANTS-7907 amends it: the clip echoes when the
    // caller set a value other than the default, or asked for verbose. An
    // opt-out (0) never echoes. Only the ok:true path reaches here; error
    // envelopes return early via wsErr() before this point (INV-6b).
    if (maxMatchBytes > 0 && (verbose || maxMatchBytes != kDefaultMaxMatchBytes)) {
        out["max_match_bytes"] = maxMatchBytes;
    }
    if (headlineOnly) {
        out["headline_only"] = true;
    }
    return out;
}

// After the byte cap: why the reply is partial, and the shaping for a reply
// that will spill.
void WsSearch::finishRowsReply(QJsonObject &out, const QJsonObject &req,
                               const QJsonArray &matches) const {
    // ANTS-5323 — a scan cutoff outranks the caps: it is the one where
    // paging on cannot recover the rest.
    if (out.value("truncated").toBool()) {
        rcStampTruncatedReason(out,
            !scanCutReason.isEmpty() ? scanCutReason
            : out.contains("results_dropped") ? QStringLiteral("bytes")
                                              : QStringLiteral("max_results"),
            budgetSec);
    }
    // ANTS-5588 — context lines go before rows do. When the reply would spill
    // and it fits inline without its context, drop the context and say so.
    // A reply that spills either way keeps it: the spill file holds it all.
    if (!matches.isEmpty() && mcp::offloadRequested(req)) {
        const qint64 threshold =
            mcp::offloadThresholdFor(QStringLiteral("workspace_search"), req);
        const auto bytes = [](const QJsonObject &o) {
            return QJsonDocument(o).toJson(QJsonDocument::Compact).size();
        };
        if (mcp::shouldOffload(bytes(out), threshold)) {
            QJsonArray lean;
            bool hadContext = false;
            const QJsonArray emitted = out.value("matches").toArray();
            for (const auto &v : emitted) {
                QJsonObject m = v.toObject();
                hadContext = hadContext || m.contains("context_before")
                                        || m.contains("context_after");
                m.remove("context_before");
                m.remove("context_after");
                lean.append(m);
            }
            QJsonObject trial = out;
            trial["matches"] = lean;
            trial["context_dropped"] = true;
            if (hadContext && !mcp::shouldOffload(bytes(trial), threshold))
                out = trial;
        }
    }
    // ANTS-4892 — a reply that will spill was too broad, and the next move is
    // to narrow it. The spill's verb-agnostic rows_preview cannot say which
    // files matched, so the verb adds that here, in files_only's shape, and
    // the spill layer carries it as a preserved top-level field. Only when
    // the reply will spill, so an inline reply pays nothing.
    if (!matches.isEmpty() && mcp::offloadRequested(req)) {
        const qint64 bytes = QJsonDocument(out).toJson(QJsonDocument::Compact).size();
        if (mcp::shouldOffload(bytes, mcp::offloadThresholdFor(
                                          QStringLiteral("workspace_search"), req))) {
            QHash<QString, int> perFile;
            for (const auto &v : std::as_const(matches)) {
                const QJsonObject m = v.toObject();
                ++perFile[m.value(QStringLiteral("file")).toString()];
                for (const auto elems = m.value(QStringLiteral("also_at")).toArray();
                     const auto &a : elems)
                    ++perFile[a.toObject().value(QStringLiteral("file")).toString()];
            }
            QList<QPair<QString, int>> rows(perFile.keyValueBegin(), perFile.keyValueEnd());
            std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) {
                return a.second != b.second ? a.second > b.second : a.first < b.first;
            });
            // Most-matched first, as many as fit the spill layer's per-field
            // cap: a larger array would be dropped from the spilled envelope.
            // files_total says how many there were.
            QJsonArray files;
            qint64 used = 16;   // the "files" key and its punctuation
            for (const auto &[file, count] : std::as_const(rows)) {
                const QJsonObject row{{QStringLiteral("file"), file},
                                      {QStringLiteral("count"), count}};
                used += QJsonDocument(row).toJson(QJsonDocument::Compact).size() + 1;
                if (used > mcp::kPreservedFieldMaxBytes) break;
                files.append(row);
            }
            out["files"]       = files;
            out["files_total"] = int(rows.size());
        }
    }
}

}  // namespace

QJsonDocument RemoteControl::cmdWorkspaceSearch(const QJsonObject &req) {
    WsSearch s;
    s.wall.start();

    if (auto refusal = s.parsePattern(req)) return *refusal;

    // The project root (rcSearchRoot: the ~global sentinel, caller_cwd, then
    // the host's fallback). rg's working directory is that root; `lane` is
    // resolved relative to it and must canonicalise back inside (parseScope).
    // ANTS-1295 retired bad_lane: a root that does not resolve is bad_path.
    if (auto refusal = rcSearchRoot(m_roots, req, "workspace-search", s.rootCanonical))
        return *refusal;

    if (auto refusal = s.parseScope(req)) return *refusal;
    if (auto refusal = s.parseMatching(req)) return *refusal;
    if (auto refusal = s.parseRowShape(req)) return *refusal;
    s.parseBudgetAndFilters(req);
    const QStringList argv = s.buildRgArgv(req);

    // ANTS-3716 § 2.4 — the process run (start, budget, hard kill, stderr cap)
    // lives in rcRunRg() so `cited_by` shares one rg call site (INV-9). The
    // classification (classifyRun) is not there: it reads the parsed
    // `matches`, which do not exist until every line has been through onLine.
    const qint64 stdoutCap = rcRgStdoutCap(m_rgStdoutCapOverride);
    // ANTS-6245 — the test seam stands in for a scan the wall budget stopped.
    // Otherwise the parse budget is rg's plus an equal one (ANTS-3405; see
    // scanOnce).
    WsScanRun scanned;
    if (m_searchTimeoutForced) scanned.run.hardKilled = true;
    else scanned = s.scanOnce(argv, s.budgetMs,
                              static_cast<qint64>(s.budgetMs) * 2, stdoutCap);
    // ANTS-6245 — a scan the wall budget stopped gets one more try, through
    // git. When that one does not complete, the first scan's result stands.
    if (scanned.run.hardKilled) {
        WsRescan rescan = s.timeoutFallback(argv, stdoutCap);
        s.fallbackSkipped = rescan.skipped;
        s.fallbackUsed = s.fallbackSkipped.isEmpty();
        if (s.fallbackUsed) scanned = std::move(rescan.second);
    }
    ScanState &scan = scanned.scan;
    if (auto refusal = s.classifyRun(scanned.run, scan)) return *refusal;
    s.settleTruncation(scan);

    if (s.matchesOnly) return s.matchesOnlyReply(scan, req.value("max_bytes").toInt(0));
    if (s.countOnly) return s.countOnlyReply(scan);
    if (s.filesOnly) return s.filesOnlyReply(scan);

    QJsonObject out = s.rowsEnvelope(req, scan);
    // ANTS-1293: byte-cap the response. max_results bounds the count; this
    // bounds total size so wide context windows / long lines can't blow
    // the transport budget. Trims matches[] from the tail and sets
    // truncated=true (the existing flag already means "not everything").
    // ANTS-3543 — auto-downshift: if the cap drops rows and the caller isn't
    // already lean (headline_only), re-project the FULL matches to their lean
    // {file,line,headline} shape and re-cap so a scanning caller keeps every
    // file:line instead of losing the tail. `scanTruncated` snapshots the
    // pre-cap truncated (scan-cutoff meaning) so the helper can recompute an
    // honest truncated. count_only / files_only / matches_only returned earlier
    // — they build no per-hit matches[] rows and never reach here.
    {
        const bool scanTruncated = out.value("truncated").toBool();  // pre-cap
        RemoteControl::downshiftMatches(out, s.headlineOnly, scanTruncated,
                                        req.value("max_bytes").toInt(0),
                                        rcApplyHeadlineOnly);
    }
    // Rows the byte cap dropped are still to come: the cursor goes back to
    // the first of them. With no row kept there is nowhere to page on to.
    if (s.lastPerFile == 0 && out.contains("results_dropped")) {
        const qsizetype kept = out.value("matches").toArray().size();
        if (kept > 0)
            out["next_offset"] = s.offset + (scan.firstRows.isEmpty()
                ? static_cast<int>(kept) : scan.firstRows.at(kept));
        else
            out.remove("next_offset");
    }
    s.finishRowsReply(out, req, scan.matches);
    // ANTS-1248-INV-6: stateless — no cache, no member-state mutation.
    // ANTS-1248-INV-10: reachability gated by the existing UDS +
    // MCP-socket trust model (SO_PEERCRED UID + 0700 + S_ISSOCK).
    // Nothing extra to do here.
    // ANTS-1248-INV-7: tools/list schema declared in claudeintegration.cpp
    // (this body's contract; the schema lives at the wire boundary).
    return QJsonDocument(out);
}

// ───────────────────────────── ANTS-3716 — cited_by ──────────────────────────

namespace {

// § 2.1 — argv and run count both stay bounded by this.
constexpr int kCitedByMaxAnchors      = 64;
// § 2.1 / § 4 (ANTS-5096) — scope bounds the argv of every run and the
// de-overlap's pairwise pass. Wider than anchors: a caller may list files.
constexpr int kCitedByMaxScope        = 256;
constexpr int kCitedByDefaultMaxCells = 500;
constexpr int kCitedByMaxCellsCap     = 5000;
// ANTS-7930 — above workspace_search's 5 s: the first read of a docs tree not
// yet in the disk cache of a spinning disk takes seconds on its own.
constexpr int kCitedByDefaultBudgetMs = 20000;
// § 4 — the pathological-case guard, 100× the default `max_cells`. Past it
// cell COLLECTION stops and every run is still drained to completion: the
// matched-anchor set is 64 booleans and the matching-file set is a path set,
// and both are what INV-2 and INV-8 promise are computed over every run.
constexpr int kCitedByCellCeiling     = 50000;

struct CitedByCell {
    int count     = 0;   // OCCURRENCES (summed submatches), not matching lines
    int firstLine = 0;
};

}  // namespace

// ANTS-3716 — `cited_by`: one call that says which document cites which anchor.
// Spec: docs/specs/ANTS-3716-cited-by-sweep.md
//
// The post-fix sweep a review loop runs by hand: given the anchors a loop
// changed, which documents mention any of them? It is a pure search being
// performed as reasoning, N round-trips wide, four times per loop. Here it is
// one call and one response. The verdicts stay with the caller — this verb
// produces the grid they are recorded against.
QJsonDocument RemoteControl::cmdCitedBy(const QJsonObject &req) {
    QElapsedTimer wall;
    wall.start();

    // workspace_search's root, ANTS-1390's `~global` sentinel included — the
    // documents this verb sweeps routinely live under ~/.claude.
    QString rootCanonical;
    if (auto refusal = rcSearchRoot(m_roots, req, "cited_by", rootCanonical))
        return *refusal;

    // § 2.1 — anchors: 1…64 literal strings, none empty (INV-6, INV-13). The
    // empty-string rejection is not pedantry: measured, `rg -F -e ''` matches
    // at every byte position — 25 submatches from a 24-character file — so one
    // empty anchor saturates the collection ceiling with junk and starves
    // every real anchor of the cap.
    const QJsonValue anchorsVal = req.value(QStringLiteral("anchors"));
    QStringList anchors;
    if (anchorsVal.isArray()) {
        const QJsonArray arr = anchorsVal.toArray();
        anchors.reserve(arr.size());
        for (const auto &v : arr) anchors << v.toString();
    }
    if (!anchorsVal.isArray() || anchors.isEmpty() ||
        anchors.size() > kCitedByMaxAnchors) {
        return QJsonDocument(wsErr("bad_args",
            QStringLiteral("cited_by: \"anchors\" must be an array of 1-%1 "
                           "non-empty strings").arg(kCitedByMaxAnchors)));
    }
    if (anchors.contains(QString())) {
        return QJsonDocument(wsErr("bad_args",
            QStringLiteral("cited_by: \"anchors\" contains an empty string, which "
                           "matches at every byte position and would crowd out "
                           "every real anchor")));
    }

    // § 2.2 — `insensitive` by default and NO `smart` mode. rg resolves
    // --smart-case over the COMBINED pattern set, so one anchor carrying a
    // capital silently flips every other anchor in the request to
    // case-sensitive. A sweep whose results depend on the company an anchor
    // keeps is worse than no sweep, because it looks complete.
    const QString caseMode =
        req.value(QStringLiteral("case")).toString(QStringLiteral("insensitive"));
    if (caseMode != QLatin1String("insensitive") &&
        caseMode != QLatin1String("sensitive")) {
        return QJsonDocument(wsErr("bad_args",
            QStringLiteral("cited_by: \"case\" must be \"insensitive\" (default) or "
                           "\"sensitive\"; \"smart\" is deliberately absent because "
                           "rg resolves it over the whole pattern set")));
    }

    int maxCells = kCitedByDefaultMaxCells;
    const QJsonValue cellsVal = req.value(QStringLiteral("max_cells"));
    if (cellsVal.isDouble()) {
        maxCells = std::clamp(cellsVal.toInt(), 1, kCitedByMaxCellsCap);
    }

    // § 2.3 — the budget is for the WHOLE set of runs, not per run.
    int budgetMs = kCitedByDefaultBudgetMs;
    const QJsonValue tsVal = req.value(QStringLiteral("timeout_sec"));
    if (tsVal.isDouble()) {
        const int requestedMs = tsVal.toInt() * 1000;
        if (requestedMs >= kWorkspaceSearchMinBudgetMs &&
            requestedMs <= kWorkspaceSearchMaxBudgetMs) {
            budgetMs = requestedMs;
        }
    }
    const int budgetSec = budgetMs / 1000;

    // § 2.1 / § 2.5 — scope. Defaults to the three targets the post-fix sweep
    // names; every entry, defaulted or supplied, is validated and then STAT'd,
    // because PathValidation::validatePath does not require existence and rg
    // exits 2 on a path that is not there.
    QStringList scopeRaw;
    const QJsonValue scopeVal = req.value(QStringLiteral("scope"));
    if (scopeVal.isArray()) {
        const QJsonArray scopeArr = scopeVal.toArray();
        if (scopeArr.size() > kCitedByMaxScope) {
            return QJsonDocument(wsErr("bad_args",
                QStringLiteral("cited_by: \"scope\" takes at most %1 entries")
                    .arg(kCitedByMaxScope)));
        }
        for (const auto &v : scopeArr)
            if (v.isString() && !v.toString().isEmpty()) scopeRaw << v.toString();
    } else {
        scopeRaw << ProjectSettings::load(rootCanonical).docsDir
                        .value_or(QStringLiteral("docs"))
                 << QStringLiteral("README.md")
                 << QStringLiteral("CLAUDE.md");
    }

    QStringList scopeRel, scopeArgv, scopeCanon;
    for (const QString &raw : std::as_const(scopeRaw)) {
        const auto check = PathValidation::validatePath(
            raw, rootCanonical, QStringLiteral("cited_by"),
            QStringLiteral("scope"));
        if (check.bad) return QJsonDocument(check.err);
        if (check.resolved.isEmpty()) continue;   // § 2.5 — pruned, not passed to rg
        scopeRel   << raw;
        scopeArgv  << check.argvForm;
        scopeCanon << check.resolved;
    }
    // § 2.5 — de-overlap. rg searches a file once per positional path that
    // reaches it and does not de-duplicate, so scope:["docs","docs/specs"]
    // would DOUBLE that pair's `count` — a wire value the consumer reads as
    // occurrences (INV-12).
    QStringList keptRel, keptArgv;
    for (int i = 0; i < scopeCanon.size(); ++i) {
        bool contained = false;
        for (int j = 0; j < scopeCanon.size() && !contained; ++j) {
            if (i == j) continue;
            const QString &a = scopeCanon.at(i);
            const QString &b = scopeCanon.at(j);
            if (a == b) contained = (j < i);      // exact repeat: keep the first
            else contained = a.startsWith(b + QLatin1Char('/'));
        }
        if (!contained) { keptRel << scopeRel.at(i); keptArgv << scopeArgv.at(i); }
    }

    // § 2.3 — one rg run per anchor, in sorted anchor order, so every match in
    // a run belongs to that anchor and there is no attribution step. Repeats
    // are dropped from the RUN list only: two runs of one anchor would tally
    // into the same (anchor, file) key and double its count, the same defect
    // the scope de-overlap above prevents. The request's own array still backs
    // the matched / unmatched partition, so a caller that sent a repeat sees it
    // in both places it sent it.
    QStringList runAnchors = anchors;
    std::sort(runAnchors.begin(), runAnchors.end());
    runAnchors.removeDuplicates();

    // QMap, not QHash: its key order IS § 2.6's required (anchor, file) sort,
    // which the ETag depends on — rg's own event order is not stable across
    // runs at --threads 4.
    QMap<QString, QMap<QString, CitedByCell>> byAnchor;
    QSet<QString> matchedAnchors, matchingFiles;
    int  collectedCells = 0;
    bool truncated      = false;

    // Same shape as cmdWorkspaceSearch's parse budget (ANTS-3405): rg's budget
    // plus an equal parse budget, checked every 2048 events.
    const qint64 totalBudgetMs = static_cast<qint64>(budgetMs) * 2;
    int scanCounter = 0;

    for (const QString &anchor : std::as_const(runAnchors)) {
        if (keptArgv.isEmpty()) break;   // nothing survived scope pruning

        // INV-3 — literal, and passed UNESCAPED. QRegularExpression::escape
        // backslashes every non-[A-Za-z0-9_] character, non-ASCII included,
        // and rg's regex engine rejects a backslash before a non-ASCII
        // character (exit 2) — so an accented anchor would abort its own run.
        QStringList argv = rcRgJsonArgv(RgNoHeading::Pass);
        argv << QStringLiteral("--fixed-strings")
             << (caseMode == QLatin1String("sensitive")
                     ? QStringLiteral("--case-sensitive")
                     : QStringLiteral("--ignore-case"))
             // `--` first, so an anchor like `--old-flag` is a pattern and not a flag.
             << QStringLiteral("--") << anchor;
        argv += keptArgv;

        const int remainingMs = budgetMs - static_cast<int>(wall.elapsed());
        const qint64 capBytes = rcRgStdoutCap(m_rgStdoutCapOverride);
        // ANTS-5127 — every line is tallied as rg writes it. A run that then
        // fails still refuses below, and INV-10 discards what was tallied.
        bool parseBudgetBlown = false;
        const auto onLine = rcRgEventReader(wall, totalBudgetMs, scanCounter,
                                            parseBudgetBlown,
                                            [&](const QJsonObject &ev) {
            if (ev.value(QStringLiteral("type")).toString() != QLatin1String("match"))
                return;

            const QJsonObject data = ev.value(QStringLiteral("data")).toObject();
            const QString path = rcRgEventPath(data, rootCanonical);
            const int lineNo = data.value(QStringLiteral("line_number")).toInt();
            // § 2.6 — `count` is OCCURRENCES: the summed length of submatches[],
            // so an anchor named twice on one line counts 2. The two readings
            // are one `++` apart and the field name does not disambiguate them.
            const int hits =
                qMax(1, data.value(QStringLiteral("submatches")).toArray().size());

            // Before the ceiling check, on purpose (INV-2 / INV-8): these two
            // are what survive a truncated collection.
            matchedAnchors.insert(anchor);
            matchingFiles.insert(path);

            QMap<QString, CitedByCell> &files = byAnchor[anchor];
            const auto it = files.find(path);
            if (it == files.end()) {
                if (collectedCells >= kCitedByCellCeiling) { truncated = true; return; }
                files.insert(path, CitedByCell{hits, lineNo});
                ++collectedCells;
            } else {
                it->count += hits;
                if (lineNo < it->firstLine) it->firstLine = lineNo;
            }
        });
        const RgRun run = rcRunRg(argv, rootCanonical, qMax(1, remainingMs), capBytes,
                                  onLine);

        // INV-10 — ANY failed run refuses, and cells tallied from earlier
        // anchors are discarded. This drops the `nothingFound` guard
        // cmdWorkspaceSearch applies to three of its four branches: there, a
        // partial result with a swallowed error is a defensible trade; here it
        // is indistinguishable from a complete sweep, and every anchor whose
        // run had not happened yet would be reported uncited.
        if (run.startFailed) {
            return QJsonDocument(wsErr("rg_failed",
                QStringLiteral("cited_by: %1").arg(run.startDiagnosis)));
        }
        if (run.crashed) {
            QJsonObject o = wsErr("rg_failed",
                QStringLiteral("cited_by: rg crashed (exit status not normal) on "
                               "anchor \"%1\"").arg(anchor));
            if (!run.stderrTail.isEmpty()) o["stderr"] = QString::fromUtf8(run.stderrTail);
            return QJsonDocument(o);
        }
        if (run.hardKilled) {
            QJsonObject o = wsErr("rg_failed",
                QStringLiteral("cited_by: exceeded the %1 s wall budget for the whole "
                               "anchor set, hard-killed on anchor \"%2\"")
                    .arg(budgetSec).arg(anchor));
            o["timeout_sec"] = budgetSec;
            o["hint"] = QStringLiteral(
                "narrow `scope`, send fewer anchors, or raise timeout_sec (max %1)")
                    .arg(kWorkspaceSearchMaxBudgetMs / 1000);
            return QJsonDocument(o);
        }
        // ANTS-5052 — a run stopped at the output ceiling is partial, and a
        // partial cell set cannot be told from a complete one (INV-10).
        if (run.outputCapped) {
            QJsonObject o = wsErr("rg_failed",
                QStringLiteral("cited_by: ripgrep output for anchor \"%1\" passed "
                               "the %2-byte ceiling").arg(anchor).arg(capBytes));
            o["hint"] = QStringLiteral(
                "narrow `scope` or send a more specific anchor");
            return QJsonDocument(o);
        }
        // rg exit codes: 0 = matches, 1 = no matches (still fine), >= 2 = error.
        if (run.exitCode >= 2) {
            QJsonObject o = wsErr("rg_failed",
                QStringLiteral("cited_by: rg returned exit code %1 on anchor \"%2\"")
                    .arg(run.exitCode).arg(anchor));
            if (!run.stderrTail.isEmpty()) o["stderr"] = QString::fromUtf8(run.stderrTail);
            return QJsonDocument(o);
        }

        if (parseBudgetBlown) {
            QJsonObject o = wsErr("rg_failed",
                QStringLiteral("cited_by: match stream too large to parse within "
                               "the %1 s wall budget").arg(budgetSec));
            o["timeout_sec"] = budgetSec;
            o["hint"] = QStringLiteral(
                "narrow `scope`, send fewer anchors, or raise timeout_sec (max %1)")
                    .arg(kWorkspaceSearchMaxBudgetMs / 1000);
            return QJsonDocument(o);
        }
    }

    // § 2.6 — the cap is applied AFTER the sort, never during a run: truncating
    // while parsing would retain a run-dependent subset that sorting cannot
    // restore to byte-identity. QMap's iteration order is the sort.
    QJsonArray cells;
    int totalCells = 0;
    for (auto ai = byAnchor.cbegin(); ai != byAnchor.cend(); ++ai) {
        for (auto fi = ai.value().cbegin(); fi != ai.value().cend(); ++fi) {
            ++totalCells;
            if (cells.size() >= maxCells) continue;
            QJsonObject c;
            c["anchor"]     = ai.key();
            c["file"]       = fi.key();
            c["count"]      = fi.value().count;
            c["first_line"] = fi.value().firstLine;
            cells.append(c);
        }
    }
    if (totalCells > cells.size()) truncated = true;

    // INV-2 — the two arrays partition `anchors` exactly, in REQUEST order, and
    // are computed over every run, so they hold when `truncated` is true.
    QJsonArray matchedArr, unmatchedArr;
    for (const QString &a : std::as_const(anchors)) {
        if (matchedAnchors.contains(a)) matchedArr.append(a);
        else                            unmatchedArr.append(a);
    }

    QJsonObject out;
    out["ok"]                = true;
    out["cells"]             = cells;
    out["cells_count"]       = cells.size();          // the CAPPED length
    out["anchors_matched"]   = matchedArr;
    out["anchors_unmatched"] = unmatchedArr;
    out["files_count"]       = matchingFiles.size();  // UNCAPPED (INV-8)
    out["scope_resolved"]    = QJsonArray::fromStringList(keptRel);
    out["truncated"]         = truncated;
    // No `elapsed_ms`, deliberately, where cmdWorkspaceSearch carries one: this
    // verb opts into the CENTRAL ETag, whose hash covers the whole envelope, so
    // one per-run measurement would differ on every call and the 304 could never
    // fire (mcp-tools.md step 7's ANTS-4108 case).
    return QJsonDocument(out);
}

namespace {

// ANTS-2223 — outline ONE already-root-resolved file. The per-file body
// shared by the single-path and multi-path (`paths:[...]`) forms of
// cmdFileOutline (Rule of Three: two call-sites + a clean contract). Returns
// the per-file outline object on success (ok:true + path/symbols/…), or an
// ok:false {code,error} object on a per-file failure (empty/escaping/missing
// path) — so the multi-path loop can record one bad entry without aborting
// the batch.
QJsonObject outlineOneFile(const QString &rawPath,
                           const QString &rootCanonical,
                           FileOutline::Mode mode, bool includeDoc,
                           int maxSymbols, int maxBytes,
                           bool withSizes = false,
                           int maxHeadingLevel = 0,
                           const QString &filter = QString()) {
    if (rawPath.isEmpty()) {
        return mcp::refusal(QStringLiteral("bad_path"),
            QStringLiteral("file_outline: empty path entry"));
    }
    // ANTS-1249-INV-1 / ANTS-1295: anchor through the central
    // PathValidation chokepoint; not_found is distinct from the
    // anchor-fail bad_path envelope.
    const auto check = PathValidation::validatePath(
        rawPath, rootCanonical,
        QStringLiteral("file_outline"), QStringLiteral("path"));
    if (check.bad) return check.err;
    if (check.resolved.isEmpty()) {
        return mcp::refusal(QStringLiteral("not_found"),
            QStringLiteral("file_outline: \"%1\" does not exist")
                .arg(rawPath));
    }
    if (rcNotRegularFile(check.resolved, RcMissingPath::CountsAsNotAFile))
        return rcNotRegularFileRefusal("file_outline", rawPath);
    // ANTS-3839 — when a name filter is in play the engine must see the WHOLE
    // file. `maxSymbols` is enforced during collection, so asking for the
    // caller's budget and filtering afterwards would search only the first
    // 200 symbols and silently report no match for one at line 900 — a
    // confident wrong answer, which is worse than the empty envelope this
    // feature exists to improve on. Ask for the engine's hard cap instead and
    // apply the caller's budget to the FILTERED set below.
    const int computeBudget =
        filter.isEmpty() ? maxSymbols : FileOutline::kMaxSymbolsCap;
    QJsonObject result = FileOutline::compute(check.resolved, mode,
                                              includeDoc, computeBudget,
                                              withSizes, maxHeadingLevel);
    // ANTS-3839 — `filter=<substr>`: keep only symbols whose NAME contains
    // the substring. The `leaner_call_hint` had advertised this argument since
    // ANTS-1720 while the schema exposed no such property, so the nudge was
    // unactionable and — because its gate was `!args.contains("filter")` —
    // fired on every single call, since no caller could ever satisfy it.
    //
    // Applied BEFORE the byte cap below, which is the point: the cap trims
    // from the tail, so filtering afterwards would pay the full payload and
    // then discard it.
    //
    // Case-INSENSITIVE, deliberately. A case-sensitive symbol filter silently
    // returns nothing for `outline` against `FileOutline`, and a silent empty
    // result is the failure mode ANTS-4374 exists to stop.
    if (result.value("ok").toBool() && !filter.isEmpty()) {
        const QJsonArray all = result.value(QStringLiteral("symbols")).toArray();
        QJsonArray kept;
        for (const auto &v : all) {
            if (v.toObject().value(QStringLiteral("name")).toString()
                    .contains(filter, Qt::CaseInsensitive))
                kept.append(v);
        }
        // Now apply the caller's own budget to the filtered set, and say so
        // if it bit — otherwise a capped list reads as the complete set of
        // matches, which is the "cap with no flag" failure. A budget of zero
        // or less means the default, as FileOutline::compute reads it.
        const int budget = maxSymbols > 0 ? maxSymbols : 200;
        const qsizetype matched = kept.size();
        if (kept.size() > budget) {
            // ANTS-4469 — same rule as the engine's own cap: say how many.
            // Here the drop is against the FILTERED set, so it is not the same
            // number as symbols_filtered_out below and both are needed.
            const int dropped = kept.size() - budget;
            while (kept.size() > budget) kept.removeLast();
            result[QStringLiteral("truncated")]       = true;
            result[QStringLiteral("symbols_dropped")] = dropped;
        }
        result[QStringLiteral("symbols")] = kept;
        // ANTS-4374's invariant — a zero has to say what was looked at.
        // Without these three fields "no symbol matches `foo`" and "this file
        // has no symbols" are the same envelope, and a caller reads the second
        // as "nothing here" and stops looking.
        result[QStringLiteral("filter")]               = filter;
        result[QStringLiteral("symbols_considered")]   = all.size();
        result[QStringLiteral("symbols_filtered_out")] = all.size() - matched;
    }

    // Reframe the path back to project-relative so callers get stable
    // paths regardless of where the binary was launched.
    if (result.value("ok").toBool()) {
        const QString abs = result.value("path").toString();
        if (abs.startsWith(rootCanonical + QLatin1Char('/')))
            result["path"] = abs.mid(rootCanonical.size() + 1);
        // ANTS-1293: byte-cap so a file full of long signatures can't blow
        // the transport budget. Trims symbols[] from the tail.
        const auto cap = RemoteControl::capJsonArrayToBytes(
            result, QStringLiteral("symbols"),
            QStringLiteral("symbols_dropped"), maxBytes);
        if (cap.capClamped) result["bytes_cap_clamped"] = true;
    }
    return result;
}

// ANTS-2223 — per-file etag for the multi-path form. Same hex16-of-sha256
// shape as ClaudeIntegration::etagFor so callers see ONE etag format across
// the whole MCP surface (kept in sync deliberately — a 2-line hash, not worth
// a cross-layer dependency from remotecontrol → claudeintegration).
QString outlineFileEtag(const QJsonObject &fileObj) {
    const QByteArray buf =
        QJsonDocument(fileObj).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(QCryptographicHash::hash(
        buf, QCryptographicHash::Sha256).toHex().left(16));
}

}  // namespace

// ANTS-1249: file_outline — structured file outline (header_doc +
// symbols[]). Replaces a full Read of a 5 000-line file with a ~1 K
// token orientation envelope. Path-escape guarded by
// PathValidation::validatePath. The regex-scanner
// work itself lives in fileoutline.cpp — this body validates input,
// resolves the path, and delegates.
QJsonDocument RemoteControl::cmdFileOutline(const QJsonObject &req) {
    // ANTS-6365 — `path` and its alias `file_path` together refuse.
    const QJsonObject clash =
        aliasClash(req, "file_outline", {"path", "file_path"});
    if (!clash.isEmpty()) return QJsonDocument(clash);
    // Resolved once and shared across every path in the multi-path form.
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
    if (rootCanonical.isEmpty()) return noFocusedProject("file_outline");

    // ANTS-1249: mode + flags, parsed once (uniform across a multi-path
    // batch).
    const FileOutline::Mode mode = FileOutline::parseMode(
        req.value("mode").toString());
    const bool includeDoc = req.value("include_doc_comment").toBool(true);
    const int  maxSymbols = req.value("max_symbols").toInt(200);
    const int  maxBytes   = req.value("max_bytes").toInt(0);
    // ANTS-4384 — opt-in per-symbol extents (uniform across a batch).
    const bool withSizes  = req.value(QStringLiteral("sizes")).toBool(false);
    // ANTS-4396 — md heading-depth filter (0 = off). Clamped to the syntax's
    // own range; a value outside it means "no filter" rather than "no
    // headings", since the latter would return an empty outline for a typo.
    int maxHeadingLevel =
        req.value(QStringLiteral("max_heading_level")).toInt(0);
    if (maxHeadingLevel < 0 || maxHeadingLevel > 6) maxHeadingLevel = 0;
    // ANTS-3839 — symbol-name substring filter, uniform across a batch like
    // every other option here. Parsed once so the `paths` form cannot drift
    // from the single-`path` form.
    const QString symbolFilter =
        req.value(QStringLiteral("filter")).toString();

    // ANTS-2223 — multi-path form: outline several related files (a header +
    // its impl + a consumer) in ONE call instead of N. Triggered by a `paths`
    // array (wins over `path` when both are sent). Each entry resolves
    // independently and carries its own per-file `etag`; an optional `etags`
    // map ({relPath: priorEtag}) 304s any unchanged file to a compact
    // {path, unchanged:true, etag} stub, so a re-outline after editing one
    // file in the set re-sends only the changed bodies.
    const QJsonValue pathsVal = req.value(QStringLiteral("paths"));
    if (pathsVal.isArray()) {
        const QJsonArray  paths      = pathsVal.toArray();
        // ANTS-5096 — each entry reads and outlines a whole file on the one
        // MCP worker; the array had no count cap.
        constexpr qsizetype kMaxOutlinePaths = 100;
        if (paths.size() > kMaxOutlinePaths) {
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral(
                    "file_outline: `paths` holds %1 entries; the limit is %2 per call")
                        .arg(paths.size()).arg(kMaxOutlinePaths));
        }
        const QJsonObject priorEtags =
            req.value(QStringLiteral("etags")).toObject();
        QJsonArray files;
        for (const auto &pv : paths) {
            QJsonObject fileObj = outlineOneFile(
                pv.toString(), rootCanonical, mode, includeDoc,
                maxSymbols, maxBytes, withSizes, maxHeadingLevel,
                symbolFilter);
            const QString etag = outlineFileEtag(fileObj);
            const QString rel  = fileObj.value(QStringLiteral("path")).toString();
            const QString prior = priorEtags.value(rel).toString();
            if (fileObj.value("ok").toBool() && !prior.isEmpty() &&
                prior == etag) {
                QJsonObject stub;
                stub["path"]      = rel;
                stub["ok"]        = true;
                stub["unchanged"] = true;
                stub["etag"]      = etag;
                files.append(stub);
            } else {
                // A refusal has nothing to match later.
                if (fileObj.value("ok").toBool()) fileObj["etag"] = etag;
                files.append(fileObj);
            }
        }
        // ANTS-4349 — `ok` in the batch form means "the call was well-formed",
        // and it stays that way: a partial hit IS a success, and a batch verb
        // that refuses on any miss is unusable for the "outline whatever
        // exists" case this form was added for. What was missing is a signal a
        // caller can branch on — with two absent paths the reply was
        // {count:2, ok:true, files:[{ok:false},{ok:false}]}, so a caller
        // reading the documented success flag saw a TOTAL miss as a success and
        // went on to reason about an empty symbol set. The per-file `ok`s
        // carried the truth one level down, where nobody looks.
        int found = 0;
        for (const auto &fv : std::as_const(files))
            if (fv.toObject().value("ok").toBool()) ++found;
        QJsonObject out;
        out["ok"]            = true;
        out["files"]         = files;
        out["count"]         = files.size();
        out["files_found"]   = found;
        out["files_missing"] = files.size() - found;
        return QJsonDocument(out);
    }

    // Single-path form (back-compat, unchanged response shape).
    // ANTS-1249-INV-2: empty path → bad_path.
    // ANTS-2149 — accept `file_path` as an alias for `path` (mirrors the
    // sibling codebase_index verb). `path` stays the source of truth.
    QString rawPath = req.value("path").toString();
    if (rawPath.isEmpty())
        rawPath = req.value(QStringLiteral("file_path")).toString();
    if (rawPath.isEmpty()) {
        return rlErr(QStringLiteral("bad_path"),
            QStringLiteral("file_outline: missing or empty \"path\" (alias: \"file_path\", \"paths\")"));
    }
    // ANTS-1249-INV-10: reachability gate is upstream (UDS SO_PEERCRED).
    return QJsonDocument(outlineOneFile(rawPath, rootCanonical, mode,
                                        includeDoc, maxSymbols, maxBytes,
                                        withSizes, maxHeadingLevel,
                                        symbolFilter));
}

// ─── ANTS-7432 — cmdMutationProbe's phases ──────────────────────────────────
namespace {

// One mutation_probe call: the request, then what the batch has done so far.
// The verb runs the phases in order; each field keeps the name it had as one
// of the verb's locals.
struct MutationBatch {
    // One file the batch mutates (ANTS-4975): its baseline, and whether its
    // restore failed or someone else edited it meanwhile.
    struct Target {
        QString    rawPath, resolved;
        QByteArray baselineBytes;
        QString    baseline;
        bool       restoreFailed  = false;
        bool       concurrentEdit = false;
        std::shared_ptr<QLockFile> claim;   // held until the batch ends
    };
    struct RunOut {
        bool started = false;
        bool timedOut = false;
        bool crashed = false;   // ended by a signal; exitCode is then 128 + it
        int exitCode = 0;
        QString output;
        qint64 ms = 0;
    };

    QString rootCanonical;
    QString rawPath;
    QStringList argv;
    QStringList buildArgv;
    bool allowExitCodeBaseline = false;
    std::optional<QProcessEnvironment> procEnv;
    QJsonArray muts;
    QList<Target> targets;
    QList<int> mutTarget;   // index into targets, per mutation
    QStringList targetPaths;
    QString allPaths;
    int timeoutSec = 0;
    int budgetSec = 0;
    QElapsedTimer batchClock;
    qint64 slowestRunMs = 0;
    qint64 slowestBuildMs = 0;   // of the mutants' builds
    QString journalDir;
    QList<MutationJournal::Recovered> recovered;
    bool concurrentEdit = false;   // any file; stops the whole batch
    QJsonObject out;
    QJsonArray results;
    bool restoredClean = true;
    bool budgetStopped = false;
    int  notRun        = 0;
    bool mutantBuilt   = false;

    std::optional<QJsonDocument> parseCommands(const QJsonObject &req);
    std::optional<QJsonDocument> parseTargets(const QJsonObject &req,
                                              const QString &resolved);
    void startDeadline(const QJsonObject &req);
    std::optional<QJsonDocument> recoverAndReadBaselines();
    RunOut runCommand(const QStringList &command) const;
    static bool buildSucceeded(const RunOut &b);
    bool restoreAndRecordFailure(Target &t, const QByteArray &written);
    std::optional<QJsonDocument> baselineBuildGate();
    std::optional<QJsonDocument> greenBaselineGate();
    QJsonDocument baselineDidNotRun(const RunOut &base) const;
    static QJsonDocument baselineNotGreen(const RunOut &base,
                                          const MutationProbe::Counts &bc);
    static QJsonDocument baselineUnreadableOrEmpty(
        const RunOut &base, const MutationProbe::Counts &bc,
        MutationProbe::BaselineVerdict verdict);
    void probeOne(qsizetype mi);
    void notApplied(QJsonObject r, const QString &outcome,
                    const QString &summary = QString());
    bool refuseOccurrenceMismatch(const QJsonObject &mo,
                                  const MutationProbe::ApplyResult &ap, QJsonObject r);
    bool writeMutant(Target &target, const QByteArray &patched, const QJsonObject &r);
    static void recordRunOutcome(QJsonObject &r, const RunOut &build, const RunOut &run,
                                 bool built, const MutationProbe::ApplyResult &ap);
    void reportBudgetStop();
    void rebuildAfterMutants();
    QJsonObject clearJournalsAndReply();

private:
    bool writeBaselineBack(Target &t, const QByteArray &written);
};

// test_command, build_command, allow_exit_code_baseline and env, refused in
// that order.
std::optional<QJsonDocument> MutationBatch::parseCommands(const QJsonObject &req) {
    for (const auto testCommand = req.value(QStringLiteral("test_command")).toArray();
         const auto &v : testCommand)
        argv.append(v.toString());
    if (argv.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("mutation_probe: `test_command` is required and is "
                           "an ARGV ARRAY, not a shell string — e.g. "
                           "[\"pytest\", \"-k\", \"test_supervisor\"]. A shell "
                           "string is refused on purpose: this verb writes to "
                           "a source file and spawns a process."));

    // ANTS-5512 — a compiled suite tests its last build, so each mutant is
    // built first. A malformed value refuses: reading it as "no build" would
    // test the old binary and report `survived`.
    if (req.contains(QStringLiteral("build_command"))) {
        for (const auto buildCommand = req.value(QStringLiteral("build_command")).toArray();
             const auto &v : buildCommand)
            buildArgv.append(v.toString());
        if (buildArgv.isEmpty())
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("mutation_probe: `build_command` is an ARGV "
                               "ARRAY with at least one element, not a shell "
                               "string — e.g. [\"cmake\", \"--build\", "
                               "\"build\"]."));
    }

    // ANTS-6359 — a suite whose only signal is its exit code. Opt-in only:
    // ANTS-4401 made an unreadable baseline a refusal on purpose. A value
    // that is not a boolean refuses, since reading it as false would refuse
    // the batch for a reason the caller thinks they switched off.
    const QJsonValue exitCodeArg =
        req.value(QStringLiteral("allow_exit_code_baseline"));
    if (!exitCodeArg.isUndefined() && !exitCodeArg.isBool())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("mutation_probe: `allow_exit_code_baseline` must "
                           "be true or false."));
    allowExitCodeBaseline = exitCodeArg.toBool(false);

    // ANTS-4768 — variables the suite needs, such as a machine-local path a
    // test skips without. Merged over the inherited environment for every
    // command this call runs. A malformed map refuses rather than running
    // with part of it.
    if (const QJsonValue envArg = req.value(QStringLiteral("env"));
        !envArg.isUndefined()) {
        const auto badEnv = [] {
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("mutation_probe: `env` is an object of string "
                               "values, e.g. {\"ARCHIVE\": \"/path\"}; a key "
                               "may not be empty or hold '='."));
        };
        if (!envArg.isObject()) return badEnv();
        QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
        const QJsonObject envObj = envArg.toObject();
        for (auto it = envObj.begin(); it != envObj.end(); ++it) {
            if (it.key().isEmpty() || it.key().contains(QLatin1Char('='))
                || !it.value().isString())
                return badEnv();
            e.insert(it.key(), it.value().toString());
        }
        procEnv = e;
    }
    if (allowExitCodeBaseline
        && !req.value(QStringLiteral("require_green_baseline")).toBool(false))
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("mutation_probe: `allow_exit_code_baseline` only "
                           "changes what `require_green_baseline` accepts; "
                           "set that too, or drop both."));
    return std::nullopt;
}

// The mutations, and the file each one names.
std::optional<QJsonDocument> MutationBatch::parseTargets(const QJsonObject &req,
                                                        const QString &resolved) {
    muts = req.value(QStringLiteral("mutations")).toArray();
    if (muts.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("mutation_probe: `mutations` must hold at least "
                           "one {label, old, new}"));
    if (muts.size() > 50)
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("mutation_probe: %1 mutations exceeds the 50 cap — "
                           "each one is a full test run").arg(muts.size()));

    // ANTS-4975 — a mutation may name its own file, so a fix spanning two
    // files is probed in one batch against one baseline run. Each distinct
    // file keeps its own baseline, restore and journal. Every path is
    // validated before anything is written.
    targets = {Target{rawPath, resolved, {}, {}, false, false, {}}};
    for (qsizetype i = 0; i < muts.size(); ++i) {
        const QJsonObject mo = muts.at(i).toObject();
        // Read as empty, either would turn the mutation into a deletion.
        if (!mo.value(QStringLiteral("new")).isString())
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("mutation_probe: `mutations[%1].new` must be text; "
                               "send \"\" to delete `old`").arg(i));
        if (!mo.contains(QStringLiteral("path"))) { mutTarget << 0; continue; }
        const QString field = QStringLiteral("mutations[%1].path").arg(i);
        const QJsonValue pv = mo.value(QStringLiteral("path"));
        if (!pv.isString() || pv.toString().isEmpty())
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("mutation_probe: `%1` must be a non-empty string; "
                               "omit it to use the top-level `path`").arg(field));
        const auto mc = PathValidation::validatePath(
            pv.toString(), rootCanonical, QStringLiteral("mutation_probe"), field);
        if (mc.bad) return QJsonDocument(mc.err);
        if (mc.resolved.isEmpty())
            return rlErr(QStringLiteral("not_found"),
                QStringLiteral("mutation_probe: `%1` \"%2\" does not exist")
                    .arg(field, pv.toString()));
        qsizetype t = 0;
        while (t < targets.size() && targets[t].resolved != mc.resolved) ++t;
        if (t == targets.size()) targets.append(Target{pv.toString(), mc.resolved, {}, {}, false, false, {}});
        mutTarget << int(t);
    }
    for (const Target &t : targets) targetPaths << t.rawPath;
    allPaths = targetPaths.join(QStringLiteral("\", \""));
    return std::nullopt;
}

// The per-run timeout, and the batch deadline, whose clock starts here.
void MutationBatch::startDeadline(const QJsonObject &req) {
    timeoutSec = qBound(5, req.value(QStringLiteral("timeout_sec"))
                               .toInt(300), 1800);

    // ANTS-4736 — the batch deadline.
    //
    // The client stops waiting for a reply after its tool timeout
    // (MutationProbe::kDefaultTransportBudgetSec says which) while this loop
    // keeps running. So a
    // batch that outlives it went on mutating the file BETWEEN the caller's
    // next commands: observed as a suite that failed one test, then passed it
    // alone, then passed twice. That is the leaked-mutant failure this verb
    // exists to prevent, reached by the one route `restored_clean` cannot
    // report — the caller is no longer there to receive it.
    //
    // MEASURED, NOT PREDICTED. Refusing up front on (mutations + 1) *
    // timeout_sec keys on a worst-case CAP that is almost never reached: the
    // default 300 s cap over a 17 s suite refuses a batch that would have
    // finished in a fifth of the budget. So the budget is spent as it is
    // consumed — before each run, stop if the SLOWEST run so far would not fit
    // in what is left. Stopping BEFORE the crossing is what makes the partial
    // reply arrive, so the caller reads the arithmetic off its own run instead
    // of inferring it from a timeout.
    //
    // 0 disables the deadline, for a client whose tool timeout is longer.
    budgetSec =
        qBound(0, req.value(QStringLiteral("transport_budget_sec"))
                      .toInt(MutationProbe::kDefaultTransportBudgetSec),
               1800);
    batchClock.start();
}

std::optional<QJsonDocument> MutationBatch::recoverAndReadBaselines() {
    // ANTS-5096 — put back any mutant a killed probe left on disk, in any
    // file, BEFORE reading any baseline: a leftover mutant here would
    // otherwise become the "original" this run restores to.
    journalDir = MutationJournal::defaultDir();
    recovered =
        MutationJournal::recover(journalDir);

    // One probe per file: a second would read the first's mutant as its
    // baseline. A journal still there after recover() is a probe that takes no
    // lock, or a restore that failed; either way it holds the only original.
    for (Target &t : targets) {
        bool held = false;
        t.claim = MutationJournal::claim(journalDir, t.resolved, &held);
        const bool left = !held && MutationJournal::exists(journalDir, t.resolved);
        if (!held && !left) continue;
        bool unrestored = false;
        for (const MutationJournal::Recovered &x : std::as_const(recovered))
            unrestored = unrestored || (x.path == t.resolved
                                        && x.outcome == QLatin1String("restore_failed"));
        if (unrestored)
            return rlErr(QStringLiteral("write_failed"),
                QStringLiteral("mutation_probe: \"%1\" still holds a mutant an earlier "
                               "probe could not restore. Its original is in the journal "
                               "under \"%2\"; make the file writable and retry.")
                    .arg(t.rawPath, journalDir));
        QJsonObject o = mcp::refusal(QStringLiteral("file_busy"),
            QStringLiteral("mutation_probe: another probe is working on \"%1\"; "
                           "nothing was written. Retry when it has finished.")
                .arg(t.rawPath));
        o[QStringLiteral("retry_after_ms")] = 60000;
        return QJsonDocument(o);
    }

    // Read each baseline ONCE. Every mutation is applied to its file's
    // baseline, never to the previous mutant, so two mutations cannot compound.
    for (Target &t : targets) {
        if (rcNotRegularFile(t.resolved, RcMissingPath::CountsAsNotAFile))
            return QJsonDocument(rcNotRegularFileRefusal("mutation_probe", t.rawPath));
        if (QFileInfo(t.resolved).size() > RemoteControl::kReadToolMaxBytesCeiling)
            return rlErr(QStringLiteral("too_large"),
                         QStringLiteral("mutation_probe: \"%1\" is over the %2 MiB a "
                                        "mutated file may be")
                             .arg(t.rawPath)
                             .arg(RemoteControl::kReadToolMaxBytesCeiling / (1024 * 1024)));
        QFile bf(t.resolved);
        if (!bf.open(QIODevice::ReadOnly))
            return rlErr(QStringLiteral("read_failed"),
                         QStringLiteral("mutation_probe: could not read \"%1\"")
                             .arg(t.rawPath));
        t.baselineBytes = bf.readAll();
        // A lossy decode would rewrite every bad byte in the mutant, so a kill
        // could come from that damage. A leading BOM is kept, as apply_edits does.
        QStringDecoder utf8(QStringDecoder::Utf8,
                            QStringDecoder::Flag::Stateless
                                | QStringDecoder::Flag::ConvertInitialBom);
        t.baseline = utf8(t.baselineBytes);
        if (utf8.hasError())
            return rlErr(QStringLiteral("not_utf8"),
                         QStringLiteral("mutation_probe: \"%1\" is not valid UTF-8, so "
                                        "it was not mutated").arg(t.rawPath));
    }
    return std::nullopt;
}

MutationBatch::RunOut MutationBatch::runCommand(const QStringList &command) const {
    QElapsedTimer runClock;
    runClock.start();
    QProcess p;
    p.setWorkingDirectory(rootCanonical);
    p.setProcessChannelMode(QProcess::MergedChannels);
    if (procEnv) p.setProcessEnvironment(*procEnv);
    ProcessGroup::startsOwnGroup(p);
    HostExec::start(p, command.first(), command.mid(1));
    RunOut o;
    o.started = true;
    o.exitCode = -1;
    if (!p.waitForStarted(5000)) {
        o.started = false;
        o.ms = runClock.elapsed();
        return o;
    }
    const qint64 group = p.processId();
    // ANTS-6497 — read while the child runs, so QProcess never holds
    // more than one read of a long build or test log.
    const ProcessDrain::Result drained = ProcessDrain::run(
        p, timeoutSec * 1000, qsizetype{512} * 1024, ProcessDrain::Keep::Tail);
    // The kill above reaches only the leader; a test runner's or build's own
    // children must be gone before the source is restored.
    if (drained.timedOut) {
        ProcessGroup::signalGroup(group, SIGKILL);
        ProcessGroup::waitGroupGone(group, ProcessDrain::kPostKillWaitMs);
    }
    o.timedOut = drained.timedOut;
    o.crashed = !drained.timedOut && p.exitStatus() == QProcess::CrashExit;
    o.exitCode = o.crashed ? 128 + p.exitCode() : p.exitCode();
    // Inside a Flatpak a program the host lacks is reported by flatpak-spawn.
    if (HostExec::hostStartFailed(HostExec::inFlatpak(), p.exitCode(), drained.bytes))
        o.started = false;
    o.output = QString::fromUtf8(drained.bytes);
    o.ms = runClock.elapsed();
    return o;
}

bool MutationBatch::buildSucceeded(const RunOut &b) {
    return b.started && !b.timedOut && b.exitCode == 0;
}

// The restore's work. Writing the ORIGINAL BYTES (not a
// re-encode of the decoded string) is what makes `restored_clean` a real
// guarantee rather than a hope.
//
// ANTS-5096 — both writes go through QSaveFile. A truncating QFile write
// that failed part-way (a full disk, a crash) left the source file cut
// short, with the only copy of the original in this process's memory.
//
// RC-33 (audit 2026-09-26) — the file is re-read first. Bytes that are
// neither the mutant just written nor the baseline mean someone edited it
// while the tests ran, and writing the baseline would destroy that edit.
// It is left alone, reported, and the batch stops: every later mutant was
// built from the same stale baseline.
//
// A file that is there but cannot be read may hold someone's edit too, so it
// is a failed restore. A deleted file is written again: the mutant or its test
// run may have removed it, and there is nothing in its place to lose.
//
// It records nothing. Callers use restoreAndRecordFailure: a target whose
// restoreFailed is unset has its crash journal cleared at the end.
bool MutationBatch::writeBaselineBack(Target &t, const QByteArray &written) {
    {
        QFile cur(t.resolved);
        if (cur.open(QIODevice::ReadOnly)) {
            const QByteArray now = cur.readAll();
            if (now == t.baselineBytes) return true;
            if (now != written) {
                t.concurrentEdit = concurrentEdit = true;
                return false;
            }
        } else if (QFileInfo::exists(t.resolved)) {
            return false;
        }
    }
    QSaveFile w(t.resolved);
    if (!w.open(QIODevice::WriteOnly)) return false;
    if (w.write(t.baselineBytes) != t.baselineBytes.size() || !w.commit())
        return false;
    QFile v(t.resolved);
    if (!v.open(QIODevice::ReadOnly)) return false;
    return v.readAll() == t.baselineBytes;
}

// The restore, used on every exit path. A failed one sets t.restoreFailed,
// which keeps that file's crash journal for the next probe
// (clearJournalsAndReply).
bool MutationBatch::restoreAndRecordFailure(Target &t, const QByteArray &written) {
    const bool ok = writeBaselineBack(t, written);
    MutationJournal::dropBytecode(t.resolved);
    if (!ok) t.restoreFailed = true;
    return ok;
}

std::optional<QJsonDocument> MutationBatch::baselineBuildGate() {
    // ANTS-5512 — build the unmutated source first. A baseline that does not
    // build would read as every mutant `broken`, and the green-baseline gate
    // below must not judge an old binary. Its time is not a mutant's, so it
    // stays out of the deadline's estimate; the clock still counts it.
    if (!buildArgv.isEmpty()) {
        const RunOut build = runCommand(buildArgv);
        if (!build.started)
            return rlErr(QStringLiteral("command_not_found"),
                QStringLiteral("mutation_probe: could not start \"%1\"")
                    .arg(buildArgv.first()));
        if (!buildSucceeded(build)) {
            QJsonObject o2 = mcp::refusal(QStringLiteral("baseline_build_failed"),
                QStringLiteral(
                    "mutation_probe: build_command failed on the unmutated source, "
                    "so no mutation was applied. Fix the build first."));
            o2[QStringLiteral("baseline_exit_code")] = build.exitCode;
            o2[QStringLiteral("baseline_timed_out")] = build.timedOut;
            o2[QStringLiteral("build_output_tail")]  = build.output.right(2048);
            return QJsonDocument(o2);
        }
    }
    return std::nullopt;
}

// Optional green-baseline gate. A RED baseline makes every result
// meaningless — a mutant "dying" proves nothing when the suite was
// already failing — so a caller can refuse the batch up front.
std::optional<QJsonDocument> MutationBatch::greenBaselineGate() {
    const RunOut base = runCommand(argv);
    slowestRunMs = qMax(slowestRunMs, base.ms);
    if (!base.started)
        return rlErr(QStringLiteral("command_not_found"),
            QStringLiteral("mutation_probe: could not start \"%1\"")
                .arg(argv.first()));
    const auto bc = MutationProbe::parseCounts(base.output);
    const auto verdict =
        MutationProbe::judgeBaseline(base.timedOut, base.exitCode, bc);
    // ANTS-4852 — the command measured nothing (pytest's usage-error and
    // no-tests-collected exits), so the refusal names the call, not the
    // suite.
    if (verdict == MutationProbe::BaselineVerdict::DidNotRun)
        return baselineDidNotRun(base);
    if (verdict == MutationProbe::BaselineVerdict::NotGreen)
        return baselineNotGreen(base, bc);
    // ANTS-4401 — a zero exit code is not evidence of a green baseline,
    // and this gate promised evidence. Two states reach here having failed
    // nothing without having passed anything either:
    //
    //   -1 / -1  the output was unparsable. ANTS-4398 chose -1 over 0
    //            deliberately — "a run whose output could not be read has
    //            NOT said that nothing passed" — and then this guard read
    //            that same value as not-red. So the one flag whose whole
    //            job is to refuse a red suite stood down in precisely the
    //            case where the verb does not know.
    //    0 /  0  parsed, and nothing ran. A gtest binary with a filter
    //            matching no test exits 0; so does an empty suite.
    //
    // Both are the three-silences shape the reporting session named: could
    // not tell, did not fail, reads as a pass. A caller who asked to be
    // gated on green is better served by a refusal naming the reason than
    // by a batch whose premise was never checked — every mutant it then
    // reports `killed` is unfalsifiable.
    //
    // ANTS-6820 — the two refuse under different codes, because their
    // remedies differ: fix the runner's output, or fix the filter.
    //
    // ANTS-6359 — the caller may opt in to exit code 0 as the evidence
    // for an unreadable run only. A run that parsed and executed nothing
    // stays refused: its exit code adds nothing to what it printed.
    const bool exitCodeOnly = allowExitCodeBaseline
        && verdict == MutationProbe::BaselineVerdict::Unreadable;
    if (verdict != MutationProbe::BaselineVerdict::Green && !exitCodeOnly)
        return baselineUnreadableOrEmpty(base, bc, verdict);
    if (exitCodeOnly) {
        out[QStringLiteral("baseline_gate")] = QStringLiteral("exit_code_only");
        out[QStringLiteral("baseline_exit_code")] = base.exitCode;
    }
    out[QStringLiteral("baseline_passed")] = bc.passed;
    out[QStringLiteral("baseline_failed")] = bc.failed;
    return std::nullopt;
}

// ANTS-4852 — the refusal for a baseline that ran no tests at all.
QJsonDocument MutationBatch::baselineDidNotRun(const RunOut &base) const {
    QJsonObject o2 = mcp::refusal(QStringLiteral("baseline_did_not_run"),
        QStringLiteral(
            "mutation_probe: the baseline command ran no tests: it exited %1 "
            "with no pass/fail counts, which pytest uses for a usage error "
            "(4) or when it collected nothing (5). Check the paths and the "
            "filter in test_command; the suite itself was never measured.")
                .arg(base.exitCode));
    o2[QStringLiteral("baseline_command")]   = argv.join(QLatin1Char(' '));
    o2[QStringLiteral("baseline_exit_code")] = base.exitCode;
    o2[QStringLiteral("test_command")] = QJsonArray::fromStringList(argv);
    return QJsonDocument(o2);
}

QJsonDocument MutationBatch::baselineNotGreen(const RunOut &base,
                                              const MutationProbe::Counts &bc) {
    QJsonObject o2 = mcp::refusal(QStringLiteral("baseline_not_green"),
        QStringLiteral(
            "mutation_probe: the baseline run is not green, so every "
            "mutation result would be meaningless — a mutant \"dying\" "
            "proves nothing when the suite was already failing. Fix the "
            "suite first, or drop require_green_baseline to probe anyway."));
    o2[QStringLiteral("baseline_exit_code")] = base.exitCode;
    o2[QStringLiteral("baseline_timed_out")] = base.timedOut;
    o2[QStringLiteral("baseline_passed")]    = bc.passed;
    o2[QStringLiteral("baseline_failed")]    = bc.failed;
    return QJsonDocument(o2);
}

// Every verdict the gate does not handle by name lands here. The text fits
// Unreadable and a run that executed nothing (Empty) only.
QJsonDocument MutationBatch::baselineUnreadableOrEmpty(
    const RunOut &base, const MutationProbe::Counts &bc,
    MutationProbe::BaselineVerdict verdict) {
    const bool unreadable =
        verdict == MutationProbe::BaselineVerdict::Unreadable;
    QJsonObject o2 = mcp::refusal(
        unreadable ? QStringLiteral("baseline_unreadable")
                   : QStringLiteral("baseline_empty"),
        (unreadable
             ? QStringLiteral(
                   "mutation_probe: the baseline exited 0 but its "
                   "output could not be parsed for pass/fail counts, "
                   "so `require_green_baseline` has nothing to check. "
                   "A run that could not be read has not said the "
                   "suite is green. Point `test_command` at a runner "
                   "whose summary this verb recognises (ctest, pytest, "
                   "gtest, Catch2, jest or vitest), pass "
                   "allow_exit_code_baseline:true if exit 0 is all "
                   "this suite reports, or drop "
                   "require_green_baseline to probe "
                   "anyway.")
             : bc.skipped > 0
             ? QStringLiteral(
                   "mutation_probe: the baseline ran no tests — 0 "
                   "passed, 0 failed, %1 skipped, exit 0. A suite "
                   "whose tests all skipped measured nothing. If they "
                   "skip without a variable, pass it in `env`; or "
                   "drop require_green_baseline to probe anyway.")
                   .arg(bc.skipped)
             : QStringLiteral(
                   "mutation_probe: the baseline ran no tests — 0 "
                   "passed, 0 failed, exit 0. Most often the filter "
                   "in `test_command` matched no test, or the build "
                   "produced none. A suite that executes nothing "
                   "cannot be green, and every mutant would then "
                   "report `survived` for the wrong reason. Fix the "
                   "filter or the build, or drop "
                   "require_green_baseline to probe anyway.")));
    o2[QStringLiteral("baseline_exit_code")] = base.exitCode;
    o2[QStringLiteral("baseline_timed_out")] = base.timedOut;
    o2[QStringLiteral("baseline_passed")]    = bc.passed;
    o2[QStringLiteral("baseline_failed")]    = bc.failed;
    if (bc.skipped > 0)
        o2[QStringLiteral("baseline_skipped")] = bc.skipped;
    // ANTS-4997 — the output the parser could not read, bounded, so
    // the caller can see what the runner actually printed.
    o2[QStringLiteral("baseline_output_tail")] = base.output.right(2048);
    return QJsonDocument(o2);
}

// One mutation: apply it to its file's baseline, build and test the mutant,
// restore the file, and record the row.
void MutationBatch::probeOne(qsizetype mi) {
    const QJsonObject mo = muts.at(mi).toObject();
    Target &target = targets[mutTarget.at(mi)];
    MutationProbe::Mutation m;
    m.label   = mo.value(QStringLiteral("label")).toString();
    m.oldText = mo.value(QStringLiteral("old")).toString();
    m.newText = mo.value(QStringLiteral("new")).toString();

    QJsonObject r;
    r[QStringLiteral("label")] = m.label;
    r[QStringLiteral("path")]  = target.rawPath;

    // RC-33 — after a concurrent edit nothing more is written.
    if (concurrentEdit) {
        ++notRun;
        notApplied(r, QStringLiteral("not_run"), QStringLiteral(
            "the file was edited by someone else during an earlier run, so "
            "this mutation was NOT applied and no test was run."));
        return;
    }

    // Writing again would replace the journal of a file that still needs it.
    if (target.restoreFailed) {
        ++notRun;
        notApplied(r, QStringLiteral("not_run"), QStringLiteral(
            "the file could not be restored after an earlier run, so this "
            "mutation was NOT applied and no test was run."));
        return;
    }

    // ANTS-4736 — spend the deadline before applying anything. The gate
    // needs one completed run to estimate from, so the first is always
    // taken; a batch of one therefore behaves exactly as before. The restored
    // source is built once more after the batch, so that build's time is kept.
    if (!budgetStopped &&
        MutationProbe::budgetExhausted(batchClock.elapsed(),
                                       slowestRunMs + slowestBuildMs,
                                       budgetSec,
                                       RemoteControl::s_probeBudgetSecondMsForTest))
        budgetStopped = true;
    if (budgetStopped) {
        ++notRun;
        notApplied(r, QStringLiteral("not_run"), QStringLiteral(
            "the batch would have outlived the transport budget, so this "
            "mutation was NOT applied and no test was run. This says "
            "nothing about the suite — re-send it in a smaller batch."));
        return;
    }

    const auto ap = MutationProbe::applyOne(target.baseline, m);
    if (!ap.ok) {
        // Inert: NO test run at all. Running one would produce a green
        // result against unmutated code, which is the false reading this
        // whole verb exists to prevent — so the run is skipped rather
        // than performed and disclaimed.
        r[QStringLiteral("inert")]   = true;
        r[QStringLiteral("inert_reason")] =
            ap.inert == MutationProbe::Inert::OldTextAbsent
                ? QStringLiteral("old_text_absent")
                : (ap.inert == MutationProbe::Inert::OldTextEmpty
                       ? QStringLiteral("old_text_empty")
                       : QStringLiteral("unchanged"));
        notApplied(r, QStringLiteral("inert"), QStringLiteral(
            "the file was NOT changed, so no test was run — a run here "
            "would pass against unmutated code and read as a weak test. "
            "This is a defect in the mutation, not evidence about the "
            "suite."));
        return;
    }

    if (refuseOccurrenceMismatch(mo, ap, r)) return;

    const QByteArray patched = ap.patched.toUtf8();
    if (!writeMutant(target, patched, r)) return;

    // ANTS-5512 — the deadline's estimate covers the build too.
    RunOut build;
    if (!buildArgv.isEmpty()) {
        mutantBuilt = true;
        build = runCommand(buildArgv);
        slowestBuildMs = qMax(slowestBuildMs, build.ms);
    }
    // No build_command means nothing to build, which is a pass.
    const bool built = buildArgv.isEmpty() || buildSucceeded(build);
    const RunOut run = built ? runCommand(argv) : RunOut{};
    slowestRunMs = qMax(slowestRunMs, build.ms + run.ms);
    // Restore BEFORE interpreting anything, so no early return can leak a
    // mutated file.
    if (!restoreAndRecordFailure(target, patched)) restoredClean = false;

    r[QStringLiteral("applied")]     = true;
    r[QStringLiteral("inert")]       = false;
    r[QStringLiteral("occurrences")] = ap.occurrences;
    recordRunOutcome(r, build, run, built, ap);
    results.append(r);
}

// Every row whose mutant was never run ends here: applied:false, its
// outcome and, where one is given, a summary. An outcome's own extra
// fields are set on `r` before the call.
void MutationBatch::notApplied(QJsonObject r, const QString &outcome,
                               const QString &summary) {
    r[QStringLiteral("applied")] = false;
    r[QStringLiteral("outcome")] = outcome;
    if (!summary.isEmpty()) r[QStringLiteral("summary")] = summary;
    results.append(r);
}

// ANTS-4521 — the caller may state how many sites the mutation meant,
// and a mismatch is refused here: before the write, before the run,
// and therefore before a verdict exists to be misread.
//
// `inert` guards a mutation that changed LESS than the caller believes.
// This is the same defect in the other direction, and the dangerous
// half is subtler than survival: with N sites mutated, the mutant can
// be killed by a test covering a site the caller never meant to touch
// while the site they DID mean to probe stays uncovered. The verdict
// reads `killed`, the label — which is what gets quoted as evidence —
// says what they intended, and the uncovered site is invisible. A
// false GREEN in a verb whose whole purpose is refusing false greens.
//
// ABSENT is not 1. A mutation meant to hit every site is legitimate
// ("the constant 3" usually means all of them), so defaulting would
// break the common case to guard the uncommon one. Per-mutation like
// `inert`, because the mutation list is data and one malformed entry
// must not lose the other results.
//
// True when it refused, with the row recorded.
bool MutationBatch::refuseOccurrenceMismatch(const QJsonObject &mo,
                                             const MutationProbe::ApplyResult &ap,
                                             QJsonObject r) {
    if (mo.contains(QStringLiteral("expect_occurrences"))) {
        const int want = mo.value(QStringLiteral("expect_occurrences")).toInt();
        if (want != ap.occurrences) {
            r[QStringLiteral("occurrences")]          = ap.occurrences;
            r[QStringLiteral("expected_occurrences")] = want;
            notApplied(r, QStringLiteral("occurrence_mismatch"), QStringLiteral(
                "`old` occurs %1 time(s), not the %2 expected — no test was "
                "run and the file was not touched. A mutation that hits "
                "more sites than intended can be killed by a test covering "
                "a site you never meant to probe, while the one you did "
                "stays uncovered: the verdict reads `killed` and the label "
                "describes a narrower mutation than the one that ran. "
                "Narrow `old` until it is unique, or raise "
                "`expect_occurrences` if hitting them all is the intent.")
                    .arg(ap.occurrences).arg(want));
            return true;
        }
    }
    return false;
}

// Writes the mutant, journal first. False when it was not written; the row
// is then recorded as write_failed.
bool MutationBatch::writeMutant(Target &target, const QByteArray &patched,
                                const QJsonObject &r) {
    // The baseline was read before the baseline run and any earlier mutant's;
    // a file changed since is someone's edit and is not written over.
    QFile cur(target.resolved);
    if (!cur.open(QIODevice::ReadOnly)) {
        notApplied(r, QStringLiteral("write_failed"));
        return false;
    }
    if (cur.readAll() != target.baselineBytes) {
        target.concurrentEdit = concurrentEdit = true;
        restoredClean = false;
        ++notRun;
        notApplied(r, QStringLiteral("not_run"), QStringLiteral(
            "the file was edited by someone else after its baseline was read, "
            "so the mutant was not written and no test was run."));
        return false;
    }
    cur.close();
    // ANTS-5096 — no mutant goes on disk without a journal to undo it.
    if (!MutationJournal::write(journalDir, target.resolved, target.baselineBytes,
                                patched)) {
        notApplied(r, QStringLiteral("write_failed"), QStringLiteral(
            "the crash-recovery journal could not be written under \"%1\", "
            "so the mutant was not written either").arg(journalDir));
        return false;
    }
    QSaveFile w(target.resolved);   // ANTS-5096 — see writeBaselineBack()
    if (!w.open(QIODevice::WriteOnly)) {
        notApplied(r, QStringLiteral("write_failed"));
        return false;
    }
    const bool wrote = (w.write(patched) == patched.size()) && w.commit();
    if (!wrote) {
        if (!restoreAndRecordFailure(target, patched)) restoredClean = false;
        notApplied(r, QStringLiteral("write_failed"));
        return false;
    }
    MutationJournal::dropBytecode(target.resolved);
    return true;
}

// The applied row's outcome: a build that did not finish, a run that did not
// start or timed out, or the suite's verdict on the mutant.
void MutationBatch::recordRunOutcome(QJsonObject &r, const RunOut &build,
                                     const RunOut &run, bool built,
                                     const MutationProbe::ApplyResult &ap) {
    if (!built) {
        // No test ran, so none of these is a kill.
        r[QStringLiteral("outcome")] =
            !build.started   ? QStringLiteral("command_not_found")
            : build.timedOut ? QStringLiteral("timed_out")
                             : QStringLiteral("broken");
        r[QStringLiteral("exit_code")] = build.exitCode;
        if (build.crashed) r[QStringLiteral("crashed")] = true;
        r[QStringLiteral("build_output_tail")] = build.output.right(2048);
        r[QStringLiteral("summary")] = QStringLiteral(
            "build_command did not finish cleanly on this mutant, so no "
            "test was run. This is NOT a kill and says nothing about the "
            "suite. Prefer a mutation that leaves the code valid.");
    } else if (!run.started) {
        r[QStringLiteral("outcome")] = QStringLiteral("command_not_found");
    } else if (run.timedOut) {
        // Timed out is NOT "killed" — a mutant that hangs the suite has
        // told you something, but not that the test caught it.
        r[QStringLiteral("outcome")] = QStringLiteral("timed_out");
    } else {
        const auto c = MutationProbe::parseCounts(run.output);
        r[QStringLiteral("passed")]    = c.passed;
        r[QStringLiteral("failed")]    = c.failed;
        r[QStringLiteral("exit_code")] = run.exitCode;
        if (run.crashed) r[QStringLiteral("crashed")] = true;
        // ANTS-5360 — a non-zero exit with no failed test counted measured
        // nothing: a syntax or collection error, a failed compile or a
        // crash. It is `broken`, never `killed` (ANTS-6655).
        const auto v = MutationProbe::judgeMutant(run.exitCode, c);
        using MV = MutationProbe::MutantVerdict;
        r[QStringLiteral("outcome")] =
            v == MV::Survived ? QStringLiteral("survived")
            : v == MV::Broken ? QStringLiteral("broken")
                              : QStringLiteral("killed");
        if (v == MV::Survived) {
            r[QStringLiteral("summary")] = QStringLiteral(
                "the mutation applied (%1 occurrence(s)) and the tests "
                "still passed — the suite does not measure this.")
                    .arg(ap.occurrences);
        } else if (v == MV::Broken && run.exitCode == 0) {
            r[QStringLiteral("summary")] = QStringLiteral(
                "the run exited 0 but no test passed or failed, so nothing "
                "measured the mutant. Check the filter in test_command.");
        } else if (v == MV::Broken) {
            r[QStringLiteral("summary")] = QStringLiteral(
                "the run exited %1 with no failed test counted, so no "
                "test is known to have caught it — usually the mutant broke the "
                "file's syntax, a collection step or the build. This is NOT "
                "a kill and says nothing about the suite. Prefer a mutation "
                "that leaves the code valid.")
                    .arg(run.exitCode);
        } else {
            // ANTS-4974 — say what killed it, and which tests failed.
            const auto k = MutationProbe::readKill(run.output);
            const QString by = MutationProbe::killedBy(k);
            r[QStringLiteral("killed_by")] = by;
            r[QStringLiteral("killed_by_counts")] = QJsonObject{
                {QStringLiteral("assertion"), k.assertion},
                {QStringLiteral("error"), k.error},
                {QStringLiteral("unknown"), k.unknown}};
            r[QStringLiteral("failed_tests")] = QJsonArray::fromStringList(k.failedTests);
            if (k.truncated) r[QStringLiteral("failed_tests_truncated")] = true;
            if (by == QLatin1String("error") || by == QLatin1String("mixed")) {
                r[QStringLiteral("summary")] = QStringLiteral(
                    "%1 of the failing tests crashed or raised (a NameError, an "
                    "uncaught exception, a segfault) rather than failing a "
                    "check. A crash says the mutant was not valid code, not that "
                    "the suite measures it. Prefer a mutation that leaves the "
                    "code valid and changes only what it means.")
                        .arg(k.error);
            }
        }
    }
}

void MutationBatch::reportBudgetStop() {
    // ANTS-4736 — report the arithmetic that stopped the batch, measured. A
    // caller that reads only `results` still sees every skipped mutation as
    // its own `not_run` row, so a skip can never be mistaken for a verdict.
    if (budgetStopped) {
        out[QStringLiteral("budget_exhausted")]     = true;
        out[QStringLiteral("mutations_not_run")]    = notRun;
        out[QStringLiteral("elapsed_ms")]           = batchClock.elapsed();
        out[QStringLiteral("slowest_run_ms")]       = slowestRunMs;
        if (slowestBuildMs > 0)
            out[QStringLiteral("final_build_ms_kept")] = slowestBuildMs;
        out[QStringLiteral("transport_budget_sec")] = budgetSec;
        out[QStringLiteral("budget_hint")] = QStringLiteral(
            "stopped after %1 ms because the slowest run so far took %2 ms and "
            "would not fit, with the final build, inside the %3 s transport "
            "budget. Continuing would "
            "mutate \"%4\" after this reply had stopped being awaited — the "
            "leaked-mutant failure `restored_clean` cannot report, since you "
            "would never receive it. Split the batch, lower `timeout_sec`, or "
            "raise `transport_budget_sec` if your client waits longer.")
                .arg(batchClock.elapsed()).arg(slowestRunMs)
                .arg(budgetSec).arg(allPaths);
    }
}

void MutationBatch::rebuildAfterMutants() {
    // ANTS-5512 — the build tree still holds the last mutant, so it is built
    // again from the restored source. Not on a file this probe could not put
    // back: that would build the mutant or another session's edit.
    if (mutantBuilt) {
        const bool restored = restoredClean && !concurrentEdit;
        const bool rebuilt = restored && buildSucceeded(runCommand(buildArgv));
        out[QStringLiteral("rebuilt_clean")] = rebuilt;
        if (!rebuilt)
            out[QStringLiteral("rebuild_hint")] = QStringLiteral(
                "the build tree may still hold a mutant. Check \"%1\" with git, "
                "then run build_command before trusting its binaries.")
                    .arg(allPaths);
    }
}

QJsonObject MutationBatch::clearJournalsAndReply() {
    // ANTS-5096 — the journal goes once the file is the baseline again, or once
    // a concurrent edit owns it. A failed restore keeps it for the next probe.
    QStringList editedPaths, unrestoredPaths;
    for (const Target &t : targets) {
        if (!t.restoreFailed || t.concurrentEdit)
            MutationJournal::clear(journalDir, t.resolved);
        if (t.concurrentEdit) editedPaths << t.rawPath;
        else if (t.restoreFailed) unrestoredPaths << t.rawPath;
    }

    out[QStringLiteral("ok")]             = true;
    out[QStringLiteral("path")]           = rawPath;
    if (targets.size() > 1)
        out[QStringLiteral("paths")] = QJsonArray::fromStringList(targetPaths);
    out[QStringLiteral("results")]        = results;
    out[QStringLiteral("restored_clean")] = restoredClean;
    if (!recovered.isEmpty()) {
        QJsonArray rec;
        for (const MutationJournal::Recovered &x : recovered)
            rec.append(QJsonObject{{QStringLiteral("path"), x.path},
                                   {QStringLiteral("outcome"), x.outcome}});
        out[QStringLiteral("recovered")] = rec;
    }
    if (concurrentEdit) {
        out[QStringLiteral("concurrent_edit")] = true;
        out[QStringLiteral("restore_hint")] = QStringLiteral(
            "\"%1\" changed during the batch to bytes that are neither the "
            "mutant nor the baseline, so nothing was written over it — that "
            "would have destroyed the other edit. Check it with git: it may "
            "still hold a mutation as well as the edit.")
                .arg(editedPaths.join(QStringLiteral("\", \"")));
        if (!unrestoredPaths.isEmpty())
            out[QStringLiteral("restore_hint")] =
                out.value(QStringLiteral("restore_hint")).toString()
                + QStringLiteral(" \"%1\" also could NOT be restored; check it with git.")
                      .arg(unrestoredPaths.join(QStringLiteral("\", \"")));
    } else if (!restoredClean) {
        out[QStringLiteral("restore_hint")] = QStringLiteral(
            "the source file could NOT be restored to its baseline — check "
            "\"%1\" with git before doing anything else. This is the failure "
            "mode the verb exists to prevent, so it is reported loudly rather "
            "than folded into a per-mutation outcome.")
                .arg(unrestoredPaths.join(QStringLiteral("\", \"")));
    }
    return out;
}

}  // namespace

// ANTS-4398 — mutation_probe: apply a mutation, run a test selector, restore.
//
// The guarantees are the reason this is a verb rather than a documented bash
// recipe. A shell loop can do the mechanics; it cannot promise them.
//
//  * An INERT mutation gets its own outcome, never "survived". See
//    mutationprobe.h — this is the field the whole verb is for.
//  * The restore is guaranteed, INCLUDING on a failed or timed-out run. The
//    hand-rolled version leaks a mutated source file when the run is
//    interrupted, which is genuinely dangerous in a repo the session then
//    commits. `restored_clean` is verified against the baseline bytes, not
//    assumed.
//  * Each mutation runs against a CLEAN baseline, so two cannot compound.
//  * Per-mutation pass/fail counts, so "died for the wrong reason" (a
//    collection error rather than the target assertion) is visible.
//
// `test_command` and `build_command` are ARGV ARRAYS, never shell strings, so
// no argument needs quoting. This does not narrow what runs: argv[0] may be
// any program, `sh -c` included, so the verb runs whatever command the client
// sends. A client that can call it can already run commands through Bash.
QJsonDocument RemoteControl::cmdMutationProbe(const QJsonObject &req) {
    const QString rootCanonical = resolveRootCanonical(m_roots, req);
    if (rootCanonical.isEmpty())
        return rlErr(QStringLiteral("bad_path"),
                     QStringLiteral("mutation_probe: no focused project"));

    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (rawPath.isEmpty())
        return rlErr(QStringLiteral("bad_args"),
                     QStringLiteral("mutation_probe: `path` is required"));
    const auto check = PathValidation::validatePath(
        rawPath, rootCanonical, QStringLiteral("mutation_probe"),
        QStringLiteral("path"));
    if (check.bad) return QJsonDocument(check.err);
    if (check.resolved.isEmpty())
        return rlErr(QStringLiteral("not_found"),
                     QStringLiteral("mutation_probe: \"%1\" does not exist")
                         .arg(rawPath));

    MutationBatch b;
    b.rootCanonical = rootCanonical;
    b.rawPath = rawPath;
    if (auto refusal = b.parseCommands(req)) return *refusal;
    if (auto refusal = b.parseTargets(req, check.resolved)) return *refusal;
    b.startDeadline(req);
    if (auto refusal = b.recoverAndReadBaselines()) return *refusal;
    if (auto refusal = b.baselineBuildGate()) return *refusal;
    if (req.value(QStringLiteral("require_green_baseline")).toBool(false)) {
        if (auto refusal = b.greenBaselineGate()) return *refusal;
    }
    for (qsizetype mi = 0; mi < b.muts.size(); ++mi) b.probeOne(mi);
    b.reportBudgetStop();
    b.rebuildAfterMutants();
    return QJsonDocument(b.clearJournalsAndReply());
}

// ANTS-1855 — read_log: filter a log file, return only matching lines.
// No `path` → the Ants debug log (DebugLog::logFilePath(), a known
// internal path read directly). A `path` → resolved under caller_cwd
// via the central PathValidation chokepoint (ANTS-1295). The filtering
// + streaming byte-cap + since_cursor logic lives in ReadLog::filter.
QJsonDocument RemoteControl::cmdReadLog(const QJsonObject &req) {
    const QString rawPath = req.value(QStringLiteral("path")).toString();
    QString resolved;
    if (rawPath.isEmpty()) {
        resolved = DebugLog::logFilePath();
    } else {
        const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
        if (rootCanonical.isEmpty()) return noFocusedProject("read_log");
        const auto check = PathValidation::validatePath(
            rawPath, rootCanonical,
            QStringLiteral("read_log"), QStringLiteral("path"));
        if (check.bad) return QJsonDocument(check.err);
        if (check.resolved.isEmpty()) {
            return rlErr(QStringLiteral("not_found"),
                QStringLiteral("read_log: \"%1\" does not exist")
                    .arg(rawPath));
        }
        resolved = check.resolved;
    }
    // A path that does not exist goes on to ReadLog::filter.
    if (rcNotRegularFile(resolved, RcMissingPath::PassesThrough)) {
        return QJsonDocument(rcNotRegularFileRefusal(
            "read_log", rawPath.isEmpty() ? resolved : rawPath));
    }

    ReadLog::Options opts;
    opts.include  = req.value(QStringLiteral("include")).toString();
    opts.exclude  = req.value(QStringLiteral("exclude")).toString();
    opts.contains = req.value(QStringLiteral("contains")).toString();
    opts.since    = req.value(QStringLiteral("since")).toString();
    opts.tail     = req.value(QStringLiteral("tail")).toInt(0);
    opts.maxBytes = req.value(QStringLiteral("max_bytes")).toInt(0);
    const QJsonValue cursorVal = req.value(QStringLiteral("since_cursor"));
    if (cursorVal.isString()) {
        opts.hasSinceCursor = true;
        opts.sinceCursor = cursorVal.toString();
    } else if (cursorVal.isDouble()) {
        opts.hasSinceCursor = true;
        opts.sinceCursor = QString::number(cursorVal.toInteger());
    }
    // ANTS-5707 — read per call, so a config change applies to the next one.
    opts.redactSecrets = rcRedactSecrets();
    // ANTS-6632 — the debug log's input and pty lines can hold typed
    // passwords, so they are left out unless the caller asks for them.
    const QString debugLog = DebugLog::logFilePath();
    const QString target = QFileInfo(resolved).canonicalFilePath();
    const bool isDebugLog = rawPath.isEmpty()
        || (!target.isEmpty()
            && (target == QFileInfo(debugLog).canonicalFilePath()
                || target == QFileInfo(debugLog + QStringLiteral(".1"))
                                 .canonicalFilePath()));
    opts.omitInputPty = isDebugLog
        && !req.value(QStringLiteral("include_input_pty")).toBool();

    // The echoed `path` stays the ABSOLUTE resolved path (the debug-log
    // default lives outside any project root, so no reframe — ANTS-1855
    // § 2.3).
    return QJsonDocument(ReadLog::filter(resolved, opts));
}

// ANTS-2021 — read_region: return a line range or a named symbol's body
// from a caller_cwd-relative project file. caller_cwd Required; the path is
// always supplied (no debug-log default). Selector validation + slicing
// live in the pure ReadRegion::extract helper.
QJsonDocument RemoteControl::cmdReadRegion(const QJsonObject &req) {
    const QString rawPath = req.value(QStringLiteral("path")).toString();
    if (rawPath.isEmpty()) {
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("read_region: \"path\" is required"));
    }
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
    if (rootCanonical.isEmpty()) return noFocusedProject("read_region");
    const auto check = PathValidation::validatePath(
        rawPath, rootCanonical,
        QStringLiteral("read_region"), QStringLiteral("path"));
    if (check.bad) return QJsonDocument(check.err);
    if (check.resolved.isEmpty()) {
        return rlErr(QStringLiteral("not_found"),
            QStringLiteral("read_region: \"%1\" does not exist").arg(rawPath));
    }
    if (rcNotRegularFile(check.resolved, RcMissingPath::CountsAsNotAFile))
        return QJsonDocument(rcNotRegularFileRefusal("read_region", rawPath));

    ReadRegion::Options opts;
    opts.symbol       = req.value(QStringLiteral("symbol")).toString();
    opts.section      = req.value(QStringLiteral("section")).toString();  // ANTS-2221
    opts.maxBytes     = req.value(QStringLiteral("max_bytes")).toInt(0);
    // ANTS-4700 — optional per-line clip, applied before the byte cap so it
    // makes room for more LINES rather than competing with the cap.
    opts.maxLineBytes = req.value(QStringLiteral("max_line_bytes")).toInt(0);
    opts.tailLines    = req.value(QStringLiteral("tail_lines")).toInt(0);  // ANTS-5281
    opts.callSequence =                                       // ANTS-2157
        req.value(QStringLiteral("call_sequence")).toBool(false);
    const QJsonValue startV = req.value(QStringLiteral("start_line"));
    const QJsonValue endV   = req.value(QStringLiteral("end_line"));
    if (startV.isDouble()) {
        opts.hasLine   = true;
        opts.startLine = startV.toInt();
        opts.endLine   = endV.isDouble() ? endV.toInt() : opts.startLine;
    }
    // ANTS-6642 — as read_log: read per call, so a config change applies to
    // the next one.
    opts.redactSecrets = rcRedactSecrets();
    return QJsonDocument(ReadRegion::extract(check.resolved, opts));
}

// ANTS-2219 — read_regions: batched multi-selector read, the read-side mirror
// of apply_edits' batched writes. Collapses "outline → read the 6 interesting
// symbols" from N calls to one. Thin wrapper: resolve the project root (same
// sentinel + caller_cwd path as cmdReadRegion), then delegate the per-item
// loop, validation, per-item etag/304 and shared-budget logic to the pure
// ReadRegion::extractBatch (core, unit-testable without a MainWindow).
QJsonDocument RemoteControl::cmdReadRegions(const QJsonObject &req) {
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
    if (rootCanonical.isEmpty()) return noFocusedProject("read_regions");
    // ANTS-3500 — accept `requests`/`paths`/`regions` as aliases for the
    // `items` batch key (natural first-guesses for the array of slice
    // selectors). Canonical `items` wins; otherwise the first array-valued
    // alias in preference order. If none is an array, pass `items` through so
    // extractBatch emits its precise "items array is required" bad_args error.
    QJsonValue itemsVal = req.value(QStringLiteral("items"));
    QString    itemsKey = QStringLiteral("items");
    if (!itemsVal.isArray()) {
        for (const char *alias : {"requests", "paths", "regions"}) {
            const QJsonValue v = req.value(QLatin1String(alias));
            if (v.isArray()) {
                itemsVal = v;
                itemsKey = QString::fromLatin1(alias);
                break;
            }
        }
    }
    // ANTS-4512 — two arrays for ONE parameter is a caller bug, and picking
    // one by preference order made it unreportable. A session sent `paths` as
    // bare filenames and `regions` as well-shaped objects; `paths` won, and
    // the reply was three copies of `item missing "path"` — true of the array
    // the verb chose, false of the array the caller meant, and naming neither.
    // So the natural next move was to re-inspect the array where nothing was
    // wrong. Refuse instead, naming every key supplied: the caller drops one
    // and is done. Same rule roadmap_query already applies to id vs section.
    QStringList suppliedKeys;
    for (const char *k : {"items", "requests", "paths", "regions"}) {
        if (req.value(QLatin1String(k)).isArray())
            suppliedKeys << QString::fromLatin1(k);
    }
    if (suppliedKeys.size() > 1) {
        QJsonObject o = mcp::refusal(QStringLiteral("bad_op_combo"),
            QStringLiteral(
                "read_regions: %1 are aliases for the same batch key and were "
                "sent together; pass exactly one")
                .arg(suppliedKeys.join(QStringLiteral(" and "))));
        o["supplied"] = QJsonArray::fromStringList(suppliedKeys);
        return QJsonDocument(o);
    }
    // ANTS-3589 — a top-level `path` is the per-item default: an item that
    // omits its own `path` reads from this instead, so the single-file case
    // (N slices of one module) passes the filename once. Per-item `path` wins.
    QJsonObject batch = ReadRegion::extractBatch(
        rootCanonical, itemsVal,
        req.value(QStringLiteral("max_bytes")).toInt(0),
        req.value(QStringLiteral("path")).toString(),
        rcRedactSecrets());   // ANTS-6642
    // ANTS-4512 — say which key the batch was read from. Without it a
    // per-item shape error cannot be attributed to an array at all, which is
    // what made the refusal above worth having.
    batch["items_key"] = itemsKey;
    return QJsonDocument(batch);
}

// ANTS-2094 — read_spill: re-read a body spilled by the offload path, by its
// content-addressed handle, byte-paged. The spill store is global (under
// ~/.cache, not project-scoped), so this verb takes no project root and
// resolves ONLY under the spill dir keyed by the validated handle — it adds
// no filesystem reach beyond that dir.
QJsonDocument RemoteControl::cmdReadSpill(const QJsonObject &req) {
    const QString handle = req.value(QStringLiteral("handle")).toString();
    static const QRegularExpression handleRe(QStringLiteral("^[0-9a-f]{64}$"));
    if (!handleRe.match(handle).hasMatch()) {
        return rlErr(QStringLiteral("bad_args"), QStringLiteral(
            "read_spill: \"handle\" must be a 64-char lowercase sha256"));
    }
    // ANTS-3545 — row mode: a numeric row_offset/row_count routes to
    // readSpillRows (row-paged), which owns the negative-arg / not_found /
    // too_large / not_array refusals. isDouble() (not mere presence) mirrors
    // byte mode's arg reads, so a non-numeric row arg falls to byte mode. When
    // a request mixes row keys with byte offset/max_bytes, row mode wins and
    // the byte args are ignored (§ 2.4.1).
    // Casting a double outside qint64's range is undefined ({"offset":1e30}),
    // so the argument is clamped first.
    const auto asI64 = [](const QJsonValue &v) -> qint64 {
        const double d = v.toDouble();
        if (d != d) return 0;   // NaN
        if (d >= 9.0e18)  return std::numeric_limits<qint64>::max();
        if (d <= -9.0e18) return std::numeric_limits<qint64>::min();
        return static_cast<qint64>(d);
    };
    const QJsonValue roV = req.value(QStringLiteral("row_offset"));
    const QJsonValue rcV = req.value(QStringLiteral("row_count"));
    if (roV.isDouble() || rcV.isDouble()) {
        const qint64 rowOffset = roV.isDouble() ? asI64(roV) : 0;
        const qint64 rowCount  = rcV.isDouble() ? asI64(rcV) : 0;
        const mcp::SpillRows r = mcp::readSpillRows(handle, rowOffset, rowCount);
        if (!r.ok) {
            QJsonObject o = mcp::refusal(r.code, QString());   // each branch sets `error`
            if (r.code == QStringLiteral("not_found")) {
                o["error"] = QStringLiteral(
                    "read_spill: handle not found (never spilled, or evicted — "
                    "re-issue the original call)");
            } else if (r.code == QStringLiteral("too_large")) {
                o["error"] = QStringLiteral(
                    "read_spill: body too large (> 1 MiB) to parse for "
                    "row-paging");
                o["hint"]  = QStringLiteral(
                    "byte-page it via offset/max_bytes — byte mode does not "
                    "parse the body");
            } else if (r.code == QStringLiteral("not_array")) {
                o["error"] = QStringLiteral(
                    "read_spill: body has no row-shaped array to page");
                o["hint"]  = QStringLiteral(
                    "byte-page it via offset/max_bytes instead");
            } else {  // bad_args
                o["error"] = QStringLiteral(
                    "read_spill: \"row_offset\"/\"row_count\" must be >= 0");
            }
            return QJsonDocument(o);
        }
        QJsonObject o;
        o["ok"]         = true;
        o["mode"]       = QStringLiteral("rows");
        o["key"]        = r.key;
        o["rows"]       = r.rows;
        o["row_offset"] = r.rowOffset;
        o["total_rows"] = r.totalRows;
        // ANTS-4375 — `total_rows` is the rows IN the file, which is what
        // paging is over. When the producing verb reported a larger
        // population, the file is short and paging to the end is NOT
        // completeness — say so rather than letting the last page read as the
        // whole answer.
        if (r.population >= 0) o["population"] = r.population;
        if (r.rowsArePartial) {
            o["rows_are_partial"] = true;
            o["rows_are_partial_reason"] = QStringLiteral(
                "the spilled array holds %1 row(s) but the producing verb "
                "reported a population of %2 — it capped the array BEFORE "
                "spilling, so paging to the end of this handle does not reach "
                "the whole answer. Re-run the original call with a narrower "
                "filter or an explicit limit.")
                    .arg(r.totalRows).arg(r.population);
        }
        o["truncated"]  = r.truncated;
        return QJsonDocument(o);
    }
    // Byte mode (§ 2.4) — unchanged; the negative-byte-arg gate below is now
    // reached only in byte mode (row mode returned above).
    const QJsonValue offV = req.value(QStringLiteral("offset"));
    const QJsonValue mbV  = req.value(QStringLiteral("max_bytes"));
    const qint64 offset   = offV.isDouble() ? asI64(offV) : 0;
    const qint64 maxBytes = mbV.isDouble()  ? asI64(mbV)  : 0;
    if (offset < 0 || (mbV.isDouble() && maxBytes < 0)) {
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("read_spill: \"offset\"/\"max_bytes\" must be >= 0"));
    }

    const mcp::SpillSlice s = mcp::readSpill(handle, offset, maxBytes);
    if (!s.ok) {
        return rlErr(s.code,
            (s.code == QStringLiteral("not_found"))
                ? QStringLiteral("read_spill: handle not found (never spilled, or "
                                 "evicted — re-issue the original call)")
                : QStringLiteral("read_spill: %1").arg(s.code));
    }
    QJsonObject o;
    o["ok"]          = true;
    o["content"]     = s.content;
    o["offset"]      = s.offset;
    o["bytes"]       = s.bytes;
    o["total_bytes"] = s.totalBytes;
    o["truncated"]   = s.truncated;
    return QJsonDocument(o);
}

namespace {

// ANTS-4089, ANTS-4936 — apply_edits' spellings of `old` and of `new`,
// canonical first: its own, the native Edit tool's, and roadmap_log
// op:"amend_body"'s. The clash check, the presence test and the value pick
// all read these lists (ANTS-7468).
const std::initializer_list<const char *> kApplyEditsOldKeys = {"old", "old_string", "old_text"};
const std::initializer_list<const char *> kApplyEditsNewKeys = {"new", "new_string", "new_text"};

// The value under the first of `keys` that `e` carries; nothing when it
// carries none of them.
std::optional<QString> firstSpelling(const QJsonObject &e,
                                     std::initializer_list<const char *> keys) {
    for (const char *k : keys) {
        const QString key = QString::fromLatin1(k);
        if (e.contains(key)) return e.value(key).toString();
    }
    return std::nullopt;
}

}  // namespace

// ANTS-2022 — apply_edits: apply N {path, old, new} edits across M project
// files in one call, atomic per file. caller_cwd Required. Path-escape is a
// fail-closed whole-call refusal (bad_path); a missing file / absent or
// ambiguous `old` / oversized file / failed commit is a per-edit soft skip.
QJsonDocument RemoteControl::cmdApplyEdits(const QJsonObject &req) {
    const QJsonValue editsV = req.value(QStringLiteral("edits"));
    if (!editsV.isArray() || editsV.toArray().isEmpty()) {
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral("apply_edits: \"edits\" must be a non-empty array"));
    }
    const QJsonArray edits = editsV.toArray();
    // ANTS-5414 — cap the batch, as file_outline caps `paths`.
    constexpr qsizetype kMaxApplyEdits = 100;
    if (edits.size() > kMaxApplyEdits) {
        return QJsonDocument(wsErr("bad_args",
            QStringLiteral("apply_edits: %1 edits exceeds the cap of %2; "
                           "split the batch").arg(edits.size()).arg(kMaxApplyEdits)));
    }

    // ANTS-2227 — dry_run preview: resolve + apply every edit IN MEMORY but
    // skip the atomic write, returning the would-be applied/skipped tallies so
    // a caller can pre-flight a multi-file edit (catch a no_match before any
    // partial write) without touching disk.
    // A non-boolean refuses: reading it as false would write the files.
    const QJsonValue dryArg = req.value(QStringLiteral("dry_run"));
    if (!dryArg.isUndefined() && !dryArg.isBool())
        return QJsonDocument(wsErr("bad_args",
            QStringLiteral("apply_edits: `dry_run` must be true or false")));
    const bool dryRun = dryArg.toBool(false);
    // ANTS-4723 — opt into WrapMatch's whitespace-tolerant rule as a fallback
    // for an `old` whose hard wrap falls elsewhere than the file's. Spelled
    // `match_wrapped` to match workspace_search (ANTS-4547), so a caller who
    // knows one knows the other.
    const bool matchWrapped =
        req.value(QStringLiteral("match_wrapped")).toBool(false);
    // ANTS-5155 — resolve every edit before writing any file, and refuse the
    // batch if one would be skipped. A non-boolean refuses: reading it as
    // false would write the partial batch the caller asked to prevent.
    const QJsonValue aonArg = req.value(QStringLiteral("all_or_nothing"));
    if (!aonArg.isUndefined() && !aonArg.isBool())
        return QJsonDocument(wsErr("bad_args",
            QStringLiteral("apply_edits: `all_or_nothing` must be true or false")));
    const bool allOrNothing = aonArg.toBool(false);

    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
    if (rootCanonical.isEmpty()) return noFocusedProject("apply_edits");

    // Pass 1 — validate args + paths (fail-closed on escape) before writing.
    // ANTS-3711 — an edit names its target EITHER by unique `old` text or by an
    // inclusive 1-based `start_line`/`end_line` range. Exactly one, never both.
    struct E {
        int index = 0; QString rawPath; QString resolved;
        QString oldStr; QString newStr; bool replaceAll = false;
        bool isRange = false;
        int startLine = 0, endLine = 0;
        QString expectFirst, expectLast;
        int expectCount = -1;   // ANTS-4838 — -1 = no count guard
    };
    QVector<E> es;
    es.reserve(edits.size());
    auto argErr = [](const QString &msg) {
        return rlErr(QStringLiteral("bad_args"), msg);
    };
    for (int i = 0; i < edits.size(); ++i) {
        const QJsonObject e = edits.at(i).toObject();
        // ANTS-6365 — two spellings of `old` or of `new` in one edit refuse.
        const QString where = QStringLiteral("apply_edits: edit %1").arg(i);
        for (const QJsonObject &clash :
             {aliasClash(e, where, kApplyEditsOldKeys),
              aliasClash(e, where, kApplyEditsNewKeys)})
            if (!clash.isEmpty()) return QJsonDocument(clash);
        // ANTS-4936 — a top-level `path` is the default for any edit that
        // omits one. A single-file batch reads naturally with the path stated
        // once, and until now that spelling was accepted, dropped into
        // ignored_args, and then refused for the missing per-edit key.
        const QString batchPath = req.value(QStringLiteral("path")).toString();
        const QString rawPath   = e.contains(QStringLiteral("path"))
            ? e.value(QStringLiteral("path")).toString()
            : batchPath;
        // ANTS-4089 — every session reaches this verb from the native Edit
        // tool, whose keys are old_string/new_string, so the first call is
        // written with those and refused on a message naming the key that is
        // missing but not the one that was sent. The pairing is unambiguous,
        // so accept both spellings; two together refuse (above).
        //
        // ANTS-4936 — and old_text/new_text, which is what roadmap_log's
        // op:"amend_body" calls the same pair. That is the OTHER sibling a
        // session arrives from, and arriving from it was the one consistent
        // guess this verb still refused: three spellings of one idea, two of
        // them inside this MCP.
        const std::optional<QString> oldArg = firstSpelling(e, kApplyEditsOldKeys);
        const std::optional<QString> newArg = firstSpelling(e, kApplyEditsNewKeys);
        const bool hasOld   = oldArg.has_value();
        const bool hasNew   = newArg.has_value();
        const bool hasStart = e.contains(QStringLiteral("start_line"));
        const bool hasEnd   = e.contains(QStringLiteral("end_line"));
        const bool hasRange = hasStart || hasEnd;
        // A number or null would read as "" and delete the matched text.
        for (const char *k : kApplyEditsNewKeys) {
            const QString key = QString::fromLatin1(k);
            if (e.contains(key) && !e.value(key).isString())
                return argErr(QStringLiteral("apply_edits: edit %1 \"%2\" must be a string")
                                  .arg(i).arg(key));
        }
        const QString oldStr = oldArg.value_or(QString());
        if (rawPath.isEmpty() || !hasNew) {
            return argErr(QStringLiteral("apply_edits: edit %1 needs a non-empty "
                                         "\"path\" and a \"new\"").arg(i));
        }
        if (hasOld && hasRange) {
            return argErr(QStringLiteral(
                "apply_edits: edit %1 has both \"old\" and a line range — an "
                "edit names its target one way or the other").arg(i));
        }
        if (!hasOld && !hasRange) {
            return argErr(QStringLiteral(
                "apply_edits: edit %1 needs either a non-empty \"old\" or a "
                "\"start_line\"/\"end_line\" range").arg(i));
        }
        E rec;
        rec.index      = i;
        rec.rawPath    = rawPath;
        rec.newStr     = newArg.value_or(QString());
        rec.replaceAll = e.value(QStringLiteral("replace_all")).toBool(false);
        // ANTS-4838 — an optional occurrence count for an `old` edit. A line
        // range replaces one span and has no count, so the pair is refused
        // rather than silently ignored.
        if (e.contains(QStringLiteral("expect_count"))) {
            const QJsonValue ec = e.value(QStringLiteral("expect_count"));
            const double d = ec.toDouble(-1);
            if (hasRange || !ec.isDouble() || d < 0 || d != double(qint64(d))) {
                return argErr(QStringLiteral(
                    "apply_edits: edit %1 \"expect_count\" must be a "
                    "non-negative integer on an `old` edit").arg(i));
            }
            rec.expectCount = int(d);
        }
        if (hasOld) {
            if (oldStr.isEmpty())
                return argErr(QStringLiteral("apply_edits: edit %1 needs a "
                                             "non-empty \"old\"").arg(i));
            rec.oldStr = oldStr;
        } else {
            // Both bounds, and both expectations. The expectations are NOT
            // optional: `old` carries its own uniqueness guard, a line number
            // carries none, so an unguarded range replace would corrupt on a
            // stale number exactly the way the Bash line splice this exists to
            // replace does. `read_region` returns the line text alongside the
            // numbers, so the caller is already holding them.
            if (!hasStart || !hasEnd) {
                return argErr(QStringLiteral(
                    "apply_edits: edit %1 needs both \"start_line\" and "
                    "\"end_line\"").arg(i));
            }
            if (!e.contains(QStringLiteral("expect_first_line")) ||
                !e.contains(QStringLiteral("expect_last_line"))) {
                return argErr(QStringLiteral(
                    "apply_edits: edit %1 is a line range and must carry "
                    "\"expect_first_line\" and \"expect_last_line\" (the "
                    "verbatim text of those lines) — a line number has no "
                    "uniqueness guard of its own, and a stale one would "
                    "replace the wrong lines silently").arg(i));
            }
            rec.isRange     = true;
            rec.startLine   = e.value(QStringLiteral("start_line")).toInt();
            rec.endLine     = e.value(QStringLiteral("end_line")).toInt();
            rec.expectFirst = e.value(QStringLiteral("expect_first_line")).toString();
            rec.expectLast  = e.value(QStringLiteral("expect_last_line")).toString();
        }
        const auto check = PathValidation::validatePath(
            rawPath, rootCanonical,
            QStringLiteral("apply_edits"), QStringLiteral("path"));
        if (check.bad) return QJsonDocument(check.err);  // fail-closed bad_path
        rec.resolved = check.resolved;
        es.push_back(rec);
    }

    // Pass 2 — group existing files (first-seen order), skip missing, then
    // apply each file's edits in array order and write atomically.
    QJsonArray applied, skipped;
    int editsApplied = 0, editsSkipped = 0, filesWritten = 0;
    QVector<int> perEdit(edits.size(), -1);   // ANTS-4838 — each edit's count
    QJsonArray wrappedIdx;   // ANTS-4723 — edit indices matched by the wrapped rule
    // The fields every skipped[] row carries; addSkip, addSkipNearMiss and the
    // count_mismatch row add theirs to it.
    auto skipRow = [](int index, const QString &path, const QString &reason) {
        QJsonObject s; s["index"] = index; s["path"] = path; s["reason"] = reason;
        return s;
    };
    auto addSkip = [&](int index, const QString &path, const QString &reason) {
        skipped.append(skipRow(index, path, reason)); ++editsSkipped;
    };
    // ANTS-4418 — addSkip plus the optional near-miss annotation. A separate
    // lambda rather than a widened addSkip: addSkip's other call sites have no
    // EditOutcome to carry and must stay byte-identical.
    auto addSkipNearMiss = [&](int index, const QString &path,
                               const QString &reason,
                               const ApplyEdits::EditOutcome &oc) {
        QJsonObject s = skipRow(index, path, reason);
        if (oc.nearMissLine > 0) {
            QJsonObject cand;
            cand["line"] = oc.nearMissLine;
            cand["text"] = oc.nearMissText;
            QJsonArray cands; cands.append(cand);
            s["candidates"]     = cands;
            s["near_miss_line"] = oc.nearMissLine;
            s["hint"] = oc.nearMissKind == QStringLiteral("wrapped") && matchWrapped
                ? QStringLiteral(
                      "`old` matches the file at line %1 except for where its "
                      "line breaks fall, and match_wrapped cannot take that span: "
                      "it holds an aligned line or a list item, or the edit has "
                      "replace_all. Copy that span's text verbatim.")
                      .arg(oc.nearMissLine)
                : oc.nearMissKind == QStringLiteral("wrapped")
                // ANTS-4723 — the multi-line case. Naming the flag is the
                // whole value: a caller who did not know it exists cannot ask
                // for it, and this is the one moment they are certain to read.
                ? QStringLiteral(
                      "`old` matches the file at line %1 except for where its "
                      "line breaks fall. Re-send with match_wrapped:true to "
                      "apply it, or copy that span's text verbatim.")
                      .arg(oc.nearMissLine)
                : QStringLiteral(
                      "%1-only mismatch at line %2 — the file's text differs from "
                      "`old` only in %3. Retry with that line's exact text, or "
                      "use the start_line/end_line form for line %2.")
                      .arg(oc.nearMissKind).arg(oc.nearMissLine)
                      // ANTS-4857 — name what the fold forgave.
                      .arg(oc.nearMissKind == QStringLiteral("punctuation")
                               ? QStringLiteral("spacing and punctuation "
                                                "(dashes, quotes, ellipses)")
                               : QStringLiteral("spacing"));
        } else if (!oc.matchLines.isEmpty()) {
            // ANTS-4473 — the `ambiguous` half, in the SAME fields. The two
            // outcomes are mutually exclusive by construction (a near miss is
            // only sought on `not_found`, occurrences only on `ambiguous`), so
            // one `candidates` key carries both and a caller keeps one code
            // path. Filed off a WORKED WELL report: `roadmap_log op:amend_body`
            // refuses an over-broad match with a hint naming the cause and the
            // retry, and the reporting session recovered in one call — while
            // this verb's `ambiguous`, correct but silent about WHERE, cost a
            // full file read.
            QJsonArray cands;
            QStringList lineNums;
            for (int i = 0; i < oc.matchLines.size(); ++i) {
                QJsonObject cand;
                cand["line"] = oc.matchLines.at(i);
                cand["text"] = oc.matchTexts.value(i);
                cands.append(cand);
                lineNums << QString::number(oc.matchLines.at(i));
            }
            s["candidates"]  = cands;
            s["match_count"] = oc.matchCount;
            // Say so when the list is shorter than the count. A cap with no
            // flag reads as completeness, which is the defect this verb's
            // siblings were fixed for.
            const bool capped = oc.matchCount > oc.matchLines.size();
            if (capped) s["candidates_truncated"] = true;
            s["hint"] = QStringLiteral(
                "`old` occurs %1 time(s) — apply_edits requires a unique match. "
                "%2 at line(s) %3%4. Extend `old` with surrounding context to "
                "single one out, use the start_line/end_line form for the one "
                "you mean, or pass replace_all:true to change all %1.")
                    .arg(oc.matchCount)
                    .arg(capped ? QStringLiteral("First %1")
                                      .arg(oc.matchLines.size())
                                : QStringLiteral("They are"))
                    .arg(lineNums.join(QStringLiteral(", ")))
                    .arg(capped ? QStringLiteral(" (list truncated)")
                                : QString());
        }
        skipped.append(s); ++editsSkipped;
    };

    // ANTS-4427 — a range_mismatch below an edit this call already applied is
    // usually that edit's doing: it added or removed lines, and the caller
    // computed every range from one read. Follow the applied shifts in order,
    // and claim the cause only when the expected lines sit at the shifted
    // place. Diagnosis only: resolving ranges against the original file would
    // change what a batch means, and the guard is what keeps it honest.
    auto annotateShiftedRange =
        [](const auto &e,
           const QVector<QPair<int, ApplyEdits::LineShift>> &shifts,
           const QString &working, QJsonArray &skippedRows) {
        int shift = 0;
        QJsonArray by;
        for (const auto &[idx, sh] : shifts) {
            if (sh.firstLine > e.startLine + shift) continue;   // edit was below
            shift += sh.lineDelta;
            by.append(idx);
        }
        const int start = e.startLine + shift, end = e.endLine + shift;
        if (shift == 0
            || !ApplyEdits::rangeMatchesAt(working, start, end,
                                           e.expectFirst, e.expectLast))
            return;
        QJsonObject s = skippedRows.last().toObject();
        s["shifted_by"]         = shift;
        s["shifted_by_edits"]   = by;
        s["current_start_line"] = start;
        s["current_end_line"]   = end;
        QStringList names;
        for (const auto &v : by) names << QString::number(v.toInt());
        s["hint"] = QStringLiteral(
            "Earlier edit %1 in this call moved these lines by %2; the range "
            "now sits at %3-%4. Retry with those lines, or order range edits "
            "bottom-up.")
                .arg(names.join(QStringLiteral(", ")))
                .arg(shift > 0 ? QStringLiteral("+%1").arg(shift)
                               : QString::number(shift))
                .arg(start).arg(end);
        skippedRows.replace(skippedRows.size() - 1, s);
    };

    // ANTS-5155 — under all_or_nothing a file's result waits here until every
    // file has been resolved.
    struct PendingWrite {
        QString resolved, rawPath, contents;
        int replacements = 0;
        QVector<int> appliedIdx;
        QByteArray readBytes;   // ANTS-6467 — the file as it was read
    };
    QVector<PendingWrite> pending;
    auto writeFile = [&](const PendingWrite &w) {
        // Atomic write — the applyRepair idiom (QSaveFile write-full-or-fail
        // + commit + fsyncParentDir). A whole-content substring replace, so
        // a trailing newline is preserved without split/rejoin. A dry run
        // (ANTS-2227) leaves the disk untouched; its tallies are the real ones
        // because every edit was already resolved against the contents.
        bool wrote = dryRun;
        // ANTS-6467 — re-read just before the write. Bytes other than those
        // the edits were applied to mean another writer changed the file in
        // between; writing would destroy that change, so the file is skipped.
        // This narrows the window to the re-read and the commit; it cannot
        // close it, since nothing locks a file against other writers.
        bool concurrent = false;
        if (!dryRun) {
            ApplyEdits::beforeWriteHookForTest(w.resolved);
            QFile now(w.resolved);
            concurrent = !now.open(QIODevice::ReadOnly) ||
                         now.readAll() != w.readBytes;
        }
        if (!dryRun && !concurrent) {
            QSaveFile sf(w.resolved);
            if (sf.open(QIODevice::WriteOnly)) {
                const QByteArray bytes = w.contents.toUtf8();
                if (sf.write(bytes) == bytes.size() && sf.commit()) {
                    fsyncParentDir(w.resolved);
                    wrote = true;
                }
            }
        }
        if (wrote) {
            QJsonObject a; a["path"] = w.rawPath; a["replacements"] = w.replacements;
            applied.append(a);
            ++filesWritten;
            editsApplied += w.appliedIdx.size();
        } else {
            for (int k : w.appliedIdx) {
                addSkip(es[k].index, w.rawPath,
                        concurrent ? QStringLiteral("concurrent_edit")
                                   : QStringLiteral("commit_failed"));
                perEdit[es[k].index] = -1;
            }
        }
    };

    QVector<QString> fileOrder;
    QHash<QString, QVector<int>> byFile;  // resolved → indices into es
    QHash<QString, QString> rawOf;        // resolved → first-seen rawPath
    for (int k = 0; k < es.size(); ++k) {
        if (es[k].resolved.isEmpty()) {   // in-root but file absent
            addSkip(es[k].index, es[k].rawPath, QStringLiteral("not_found"));
            continue;
        }
        if (!byFile.contains(es[k].resolved)) {
            fileOrder.push_back(es[k].resolved);
            rawOf[es[k].resolved] = es[k].rawPath;
        }
        byFile[es[k].resolved].push_back(k);
    }

    for (const QString &resolved : fileOrder) {
        const QString rawPath = rawOf.value(resolved);
        const QVector<int> &group = byFile[resolved];

        if (QFileInfo(resolved).size() > kReadToolMaxBytesCeiling) {
            for (int k : group) addSkip(es[k].index, rawPath, QStringLiteral("too_large"));
            continue;
        }
        if (rcNotRegularFile(resolved, RcMissingPath::CountsAsNotAFile)) {
            for (int k : group) addSkip(es[k].index, rawPath, QStringLiteral("not_regular_file"));
            continue;
        }
        QFile in(resolved);
        if (!in.open(QIODevice::ReadOnly)) {
            for (int k : group) addSkip(es[k].index, rawPath, QStringLiteral("not_found"));
            continue;
        }
        const QByteArray readBytes = in.readAll();   // ANTS-6467
        in.close();
        // ANTS-6534 — a lossy decode writes U+FFFD over every byte that is not
        // UTF-8, so such a file is skipped, never rewritten. A leading BOM is
        // kept as a character so the write puts it back.
        QStringDecoder utf8(QStringDecoder::Utf8,
                            QStringDecoder::Flag::Stateless
                                | QStringDecoder::Flag::ConvertInitialBom);
        QString working = utf8(readBytes);
        if (utf8.hasError()) {
            for (int k : group) addSkip(es[k].index, rawPath, QStringLiteral("not_utf8"));
            continue;
        }

        int fileReplacements = 0;
        QVector<int> appliedIdx;
        // ANTS-4427 — each applied edit's line shift, in order, so a later
        // range_mismatch can say an earlier edit in this call moved it.
        QVector<QPair<int, ApplyEdits::LineShift>> shifts;   // {edit index, shift}
        for (int k : group) {
            // ANTS-3711 — a range edit resolves against `working`, i.e. the
            // file as earlier edits in this same group have left it, not as it
            // was on disk. That is the only coherent choice when edits compose,
            // and it is exactly why expect_first_line/expect_last_line are
            // mandatory: an earlier edit that added or removed lines shifts
            // every later range, and the guard turns that into a loud
            // range_mismatch skip instead of a silent wrong-lines write.
            const auto oc = es[k].isRange
                ? ApplyEdits::applyRangeToContent(
                      working, es[k].startLine, es[k].endLine,
                      es[k].expectFirst, es[k].expectLast, es[k].newStr)
                : ApplyEdits::applyToContent(
                      working, es[k].oldStr, es[k].newStr, es[k].replaceAll,
                      matchWrapped);
            // ANTS-4838 — the count guard, checked before the edit reaches
            // `working`, so a mismatch leaves the file as earlier edits left it.
            if (oc.applied && es[k].expectCount >= 0
                && oc.replacements != es[k].expectCount) {
                QJsonObject s = skipRow(es[k].index, rawPath,
                                        QStringLiteral("count_mismatch"));
                s["match_count"] = oc.replacements;
                s["expect_count"] = es[k].expectCount;
                skipped.append(s); ++editsSkipped;
                continue;
            }
            if (oc.applied) {
                const auto sh = ApplyEdits::lineShiftBetween(working,
                                                             oc.newContents);
                if (sh.lineDelta != 0) shifts.append({es[k].index, sh});
                working = oc.newContents;
                fileReplacements += oc.replacements;
                appliedIdx.push_back(k);
                perEdit[es[k].index] = oc.replacements;
                // ANTS-4723 — a wrapped hit re-flowed the span it matched, so
                // it is never silent: the index is reported and the caller can
                // check that edit specifically.
                if (oc.wrappedMatch) wrappedIdx.append(es[k].index);
            } else {
                // ANTS-4418 — carry the near miss onto this skip row when the
                // helper found exactly one. `not_found` alone is equally
                // consistent with "the text is gone", "wrong file" and "you
                // are one space out", and this is the verb where the third is
                // most likely: the reported case differed only in the
                // run-length of interior spaces in a trailing-comment
                // alignment column. Costs one wasted round-trip per miss, and
                // is worst in a PARTIALLY-APPLIED batch — the file has already
                // moved under the caller, so the natural recovery (re-read and
                // retry) is also the riskiest one.
                //
                // Field names match the siblings a caller already handles:
                // read_region section-mode and roadmap_log's bullet locators
                // both return `candidates` on a miss, so one code path covers
                // all three. `near_miss_line` alone makes the line-range form
                // (ANTS-3711) usable as the immediate retry.
                addSkipNearMiss(es[k].index, rawPath, oc.skipReason, oc);
                if (oc.skipReason == QStringLiteral("range_mismatch")
                    && !shifts.isEmpty())
                    annotateShiftedRange(es[k], shifts, working, skipped);
            }
        }
        if (appliedIdx.isEmpty()) continue;  // nothing applied → don't touch
        const PendingWrite w{resolved, rawPath, working, fileReplacements,
                             appliedIdx, readBytes};
        if (allOrNothing) pending.push_back(w);
        else              writeFile(w);
    }

    if (allOrNothing) {
        if (editsSkipped > 0) {
            int wouldApply = 0;
            for (const PendingWrite &w : std::as_const(pending))
                wouldApply += w.appliedIdx.size();
            QJsonObject o = mcp::refusal(QStringLiteral("all_or_nothing_refused"),
                QStringLiteral(
                    "apply_edits: %1 of %2 edits would be skipped, so all_or_nothing "
                    "wrote no file. skipped[] names each miss and its candidates; "
                    "fix them and re-send the whole batch.")
                        .arg(editsSkipped).arg(edits.size()));
            o["skipped"]           = skipped;
            o["edits_total"]       = edits.size();
            o["edits_skipped"]     = editsSkipped;
            o["would_apply_count"] = wouldApply;
            if (dryRun) o["dry_run"] = true;
            return QJsonDocument(o);
        }
        // Every edit matched. A disk failure can still stop a later file after
        // an earlier one was written; that shows as commit_failed + partial.
        for (const PendingWrite &w : std::as_const(pending)) writeFile(w);
    }

    QJsonObject env;
    env["ok"]            = true;
    env["skipped"]       = skipped;
    env["edits_total"]   = edits.size();
    env["edits_skipped"] = editsSkipped;
    if (dryRun) {
        // ANTS-4834 — a preview reports in the FUTURE tense. ANTS-2227 gave
        // this verb a dry run whose envelope differed from the real write only
        // by carrying `dry_run:true`, so `files_written:1` came back from a
        // call that wrote no file and `applied` / `edits_applied` named edits
        // that were not applied.
        //
        // ANTS-4463 fixed the identical defect on roadmap_log and DROPPED the
        // past-tense keys rather than merely adding future-tense ones, because
        // `files_written` is the natural key to branch on and a caller that
        // does reads the preview as done and skips the real call. Two sibling
        // verbs disagreeing about the convention is worse than either alone:
        // a caller who learned the other shape reads this one wrong.
        //
        // skipped[] and its candidates / near_miss_line diagnostics stay as
        // they are — those are the reason to run a preview at all.
        env["dry_run"] = true;
        QJsonArray wouldWrite;
        for (const auto &a : std::as_const(applied))
            wouldWrite.append(a.toObject().value(QStringLiteral("path")));
        env["would_write"]       = wouldWrite;
        env["would_apply"]       = applied;
        env["would_apply_count"] = editsApplied;
    } else {
        env["applied"]       = applied;
        env["files_written"] = filesWritten;
        env["edits_applied"] = editsApplied;
    }
    // ANTS-4838 — each applied edit's own count, in input order. `applied[]`
    // sums them per file, so a replace_all that matched the wrong number was
    // invisible whenever one file took two edits. A match count, not a write
    // claim, so it carries the same name in a dry run.
    QJsonArray editCounts;
    for (int i = 0; i < perEdit.size(); ++i) {
        if (perEdit.at(i) < 0) continue;
        QJsonObject c; c["index"] = i; c["replacements"] = perEdit.at(i);
        editCounts.append(c);
    }
    env["edit_replacements"] = editCounts;
    // ANTS-4856 — a batch that applied some edits and skipped others leaves its
    // files holding neither the old text nor the new, and ok:true alone reads
    // as success. Announced only when both counts are non-zero, in the tense
    // ANTS-4834 gives a preview.
    if (editsApplied > 0 && editsSkipped > 0)
        env[dryRun ? QStringLiteral("would_be_partial")
                   : QStringLiteral("partial")] = true;
    // ANTS-4723 — announced only when it actually fired, so an absent key
    // means "every edit matched verbatim" rather than "nobody looked".
    if (!wrappedIdx.isEmpty()) {
        env["wrapped_match"]         = true;
        env["wrapped_match_indices"] = wrappedIdx;
    }
    return QJsonDocument(env);
}

// ANTS-1637 — codebase_index: serve a pre-computed project structural map.
// caller_cwd Required. A `file_path` selector routes through PathValidation
// (bad_path on escape, incl. an in-root symlink resolving outside root). The
// disk cache + lazy refresh live in CodebaseIndex::serve.
QJsonDocument RemoteControl::cmdCodebaseIndex(const QJsonObject &req) {
    // ANTS-6365 — `file_path` and its alias `path` together refuse.
    const QJsonObject clash =
        aliasClash(req, "codebase_index", {"file_path", "path"});
    if (!clash.isEmpty()) return QJsonDocument(clash);
    const QString rootCanonical = resolveRootOrGlobal(m_roots, req);
    if (rootCanonical.isEmpty()) return noFocusedProject("codebase_index");
    if (req.contains("mode") || req.contains("focus") || req.contains("budget_bytes"))
        return QJsonDocument(CodebaseIndex::ranked(rootCanonical, req));

    CodebaseIndex::QueryParams params;
    params.symbol = req.value(QStringLiteral("symbol")).toString();
    params.lane   = req.value(QStringLiteral("lane")).toString();
    params.topic  = req.value(QStringLiteral("topic")).toString().trimmed();
    // ANTS-3468 — summary-only opt-in: a per-lane source-file digest so the
    // caller (notably the session_orient bundle) gets a navigable map, not
    // just counts. Ignored when a selector is set (query() emits it only in
    // the n==0 summary branch).
    params.laneFiles = req.value(QStringLiteral("lane_files")).toBool();

    // ANTS-2149 — accept `path` as an alias for `file_path`, mirroring the
    // sibling file_outline verb (which keys on `path`). `file_path` stays
    // the source of truth; `path` only fills in when `file_path` is absent.
    QString rawFilePath = req.value(QStringLiteral("file_path")).toString();
    if (rawFilePath.isEmpty())
        rawFilePath = req.value(QStringLiteral("path")).toString();
    if (!rawFilePath.isEmpty()) {
        const auto check = PathValidation::validatePath(
            rawFilePath, rootCanonical,
            QStringLiteral("codebase_index"), QStringLiteral("file_path"));
        if (check.bad) return QJsonDocument(check.err);
        // Project-relative form for the index lookup (empty .resolved = a
        // not-yet-existing in-root path, still a valid soft-miss query).
        QString rel = check.resolved.isEmpty() ? rawFilePath : check.resolved;
        // ANTS-6464 — strip the root only at a path boundary, so a sibling
        // such as "<root>_Ants_MCP_Feedback.md" keeps its full path.
        if (rel == rootCanonical)
            rel.clear();
        else if (rel.startsWith(rootCanonical + QLatin1Char('/')))
            rel = rel.mid(rootCanonical.size() + 1);
        params.filePath = std::move(rel);
    }

    return QJsonDocument(
        CodebaseIndex::serve(rootCanonical, QDateTime::currentMSecsSinceEpoch(),
                             params));
}


namespace rcdetail {
// ANTS-5096 — co_change_family skips a match line longer than this while
// parsing. rg's own --max-columns does nothing under --json (ANTS-5530).
constexpr int kCoChangeMaxMatchColumns = 500;
}  // namespace rcdetail

// ANTS-3368 — co_change_family. Given one exemplar settings-field stem,
// return every edit site grouped by file: the JSON string key and the
// affixed derived names (setX, m_X, XChanged) a whole-word symbol search
// cannot reach. The matching rule, the role vocabulary and the widening all
// live in src/cochangefamily.{h,cpp} so a test can drive them without a live
// tab (INV-10); this handler is the ripgrep plumbing plus the envelope.
//
// The scan is deliberately repo-wide (INV-14): a config key's docs/ and
// CLAUDE.md mentions are co-change sites, which is exactly what a walk
// narrowed to the declared source roots would drop.
QJsonDocument RemoteControl::cmdCoChangeFamily(const QJsonObject &req) {
    // ANTS-6365 — `stems` and `stem` together refuse.
    const QJsonObject clash =
        aliasClash(req, "co_change_family", {"stems", "stem"});
    if (!clash.isEmpty()) return QJsonDocument(clash);
    QStringList rawStems;
    const QJsonArray stemsArr = req.value(QStringLiteral("stems")).toArray();
    for (const auto &v : stemsArr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) rawStems.append(s);
    }
    if (rawStems.isEmpty()) {
        // `stem` is sugar for a one-element `stems`.
        const QString one =
            req.value(QStringLiteral("stem")).toString().trimmed();
        if (!one.isEmpty()) rawStems.append(one);
    }
    if (rawStems.isEmpty()) {
        return QJsonDocument(wsErr("bad_args",
            QStringLiteral("co_change_family: pass \"stem\" or \"stems\"")));
    }
    // ANTS-5414 — keep the first 64 stems, cited_by's anchor bound, and say so.
    constexpr qsizetype kMaxCoChangeStems = kCitedByMaxAnchors;
    const bool stemsTruncated = rawStems.size() > kMaxCoChangeStems;
    if (stemsTruncated) rawStems.resize(kMaxCoChangeStems);

    const QString callerRaw =
        req.value(QStringLiteral("caller_cwd")).toString();
    const QString rootCanonical = QFileInfo(callerRaw).canonicalFilePath();
    if (rootCanonical.isEmpty()) {
        return QJsonDocument(wsErr("no_project",
            QStringLiteral("co_change_family: caller_cwd \"%1\" does not resolve")
                .arg(callerRaw)));
    }

    const bool hasMinRun = req.contains(QStringLiteral("min_run"));
    const int  reqMinRun = req.value(QStringLiteral("min_run")).toInt();

    QVector<CoChangeFamily::Stem> stems;
    QStringList patterns;
    for (const QString &raw : rawStems) {
        if (!CoChangeFamily::isValidStem(raw)) {
            return QJsonDocument(wsErr("bad_args",
                QStringLiteral("co_change_family: stem \"%1\" must match "
                               "^[A-Za-z0-9_.-]+$").arg(raw)));
        }
        const QStringList w = CoChangeFamily::splitWords(raw);
        if (w.isEmpty()) {
            return QJsonDocument(wsErr("bad_args",
                QStringLiteral("co_change_family: stem \"%1\" yields no words")
                    .arg(raw)));
        }
        if (CoChangeFamily::allStopwords(w)) {
            // Every run this stem could form would be dropped, so an empty
            // result would read as "this field is touched nowhere".
            return QJsonDocument(wsErr("bad_args",
                QStringLiteral("co_change_family: stem \"%1\" is all "
                               "stopwords; it can form no distinctive run")
                    .arg(raw)));
        }
        CoChangeFamily::Stem s;
        s.name   = raw;
        s.words  = w;
        s.minRun = hasMinRun
                       ? CoChangeFamily::clampMinRun(reqMinRun, w.size())
                       : CoChangeFamily::defaultMinRun(w.size());
        stems.append(s);
        patterns.append(CoChangeFamily::scanPattern(w, s.minRun));
    }

    // ANTS-5096 — workspace_search's thread cap. The column cap is applied
    // while parsing below: rg ignores --max-columns under --json (measured,
    // ripgrep 15.2.0).
    QStringList argv = rcRgJsonArgv(RgNoHeading::Omit);
    for (const QString &p : patterns) argv << QStringLiteral("-e") << p;
    argv << QStringLiteral("--") << rootCanonical;

    CoChangeFamily::Options opts;
    if (req.contains(QStringLiteral("max_sites"))) {
        opts.maxSites = CoChangeFamily::clampMaxSites(
            req.value(QStringLiteral("max_sites")).toInt());
    }
    // ANTS-3368 § 4, ANTS-5127 — each event is parsed and fed to the bounded
    // assembler as rg writes it, so neither the stream nor every candidate
    // site is held.
    CoChangeFamily::Assembler assembler(stems, opts);
    // ANTS-5096 — a parse budget of twice the default scan budget, on its own
    // clock started here. Past it the rest of the stream is not parsed and the
    // answer is reported partial, as a hard kill is.
    QElapsedTimer parseClock;
    parseClock.start();
    const qint64 parseBudgetMs = 2LL * kWorkspaceSearchHardKillMs;
    int parsedEvents = 0;
    bool parseOverBudget = false;
    const auto onLine = rcRgEventReader(parseClock, parseBudgetMs, parsedEvents,
                                        parseOverBudget,
                                        [&](const QJsonObject &ev) {
        if (ev.value(QStringLiteral("type")).toString() !=
            QLatin1String("match")) {
            return;
        }
        const QJsonObject data = ev.value(QStringLiteral("data")).toObject();
        const QString path = rcRgEventPath(data, rootCanonical);
        QString text = data.value(QStringLiteral("lines"))
                           .toObject().value(QStringLiteral("text")).toString();
        if (text.endsWith(QLatin1Char('\n'))) text.chop(1);
        // ANTS-5096 — the column cap: a line longer than it (minified or
        // generated code) is not assembled.
        if (text.size() > kCoChangeMaxMatchColumns) return;
        const QByteArray textUtf8 = text.toUtf8();

        const QJsonArray subs =
            data.value(QStringLiteral("submatches")).toArray();
        for (const auto &sv : subs) {
            const QJsonObject sm = sv.toObject();
            const int bs = sm.value(QStringLiteral("start")).toInt();
            const int be = sm.value(QStringLiteral("end")).toInt();
            if (bs < 0 || be < bs || be > textUtf8.size()) continue;
            CoChangeFamily::RawMatch m;
            m.path = path;
            m.line = data.value(QStringLiteral("line_number")).toInt();
            m.text = text;
            // ripgrep reports BYTE offsets into lines.text; the seam indexes
            // by QChar, so convert rather than assuming the line is ASCII.
            m.matchStart = static_cast<int>(
                QString::fromUtf8(textUtf8.left(bs)).size());
            m.matchEnd = static_cast<int>(
                QString::fromUtf8(textUtf8.left(be)).size());
            assembler.add(m);
        }
    });

    const RgRun run = rcRunRg(argv, rootCanonical, kWorkspaceSearchHardKillMs,
        rcRgStdoutCap(m_rgStdoutCapOverride), onLine);
    // ANTS-5052 — a run stopped at the output ceiling is partial: reported
    // through `truncated`, as a hard kill is.
    const bool cutShort = run.hardKilled || run.outputCapped || parseOverBudget;
    if (run.startFailed || run.crashed) {
        return QJsonDocument(wsErr("rg_failed",
            QStringLiteral("co_change_family: %1")
                .arg(run.startFailed ? run.startDiagnosis
                                     : QStringLiteral("ripgrep crashed mid-scan"))));
    }
    // Exit 1 is ripgrep's "no matches" — a valid empty answer, not a failure.
    // A hard kill is a PARTIAL answer and is reported through `truncated`;
    // rg_failed is reserved for a scanner that did not run (INV-7).
    if (run.exitCode != 0 && run.exitCode != 1 && !cutShort) {
        return QJsonDocument(wsErr("rg_failed",
            QStringLiteral("co_change_family: ripgrep exited %1")
                .arg(run.exitCode)));
    }

    const CoChangeFamily::Result res = assembler.finish();

    // assemble() already ordered the sites, so grouping is a single pass:
    // every row of one file is contiguous.
    QJsonArray files;
    QJsonObject curFile;
    QJsonArray curSites;
    QString curPath;
    bool haveFile = false;
    const auto flush = [&]() {
        if (!haveFile) return;
        curFile[QStringLiteral("sites")] = curSites;
        files.append(curFile);
    };
    for (const CoChangeFamily::Site &s : res.sites) {
        if (!haveFile || s.path != curPath) {
            flush();
            haveFile = true;
            curPath  = s.path;
            curFile  = QJsonObject();
            curFile[QStringLiteral("path")] = curPath;
            curSites = QJsonArray();
        }
        QJsonObject o;
        o[QStringLiteral("line")]    = s.line;
        o[QStringLiteral("stem")]    = s.stem;
        o[QStringLiteral("name")]    = s.name;
        o[QStringLiteral("role")]    =
            QString::fromLatin1(CoChangeFamily::roleStr(s.role));
        o[QStringLiteral("run")]     = QJsonArray::fromStringList(s.run);
        o[QStringLiteral("run_len")] = s.runLen;
        o[QStringLiteral("text")]    = s.text;
        curSites.append(o);
    }
    flush();

    QJsonArray stemNames;
    QJsonObject stemWords;
    QJsonObject minRuns;
    for (const CoChangeFamily::Stem &s : stems) {
        stemNames.append(s.name);
        stemWords[s.name] = QJsonArray::fromStringList(s.words);
        minRuns[s.name]   = s.minRun;
    }

    QJsonObject out;
    out[QStringLiteral("ok")]          = true;
    out[QStringLiteral("stems")]       = stemNames;
    out[QStringLiteral("stem_words")]  = stemWords;
    out[QStringLiteral("min_run")]     = minRuns;
    out[QStringLiteral("files")]       = files;
    out[QStringLiteral("files_count")] = files.size();
    out[QStringLiteral("sites_count")] = static_cast<int>(res.sites.size());
    out[QStringLiteral("truncated")]   = res.truncated || cutShort;
    out[QStringLiteral("stems_truncated")] = stemsTruncated;
    out[QStringLiteral("stems_limit")]     = int(kMaxCoChangeStems);
    // `etag` is NOT emitted here: the dispatcher injects it (mcp-tools.md
    // step 7), and a handler-written one would be overwritten or doubled.
    return QJsonDocument(out);
}

// ANTS-3745: build_target_for — which build target owns this file, and what
// would I run after editing it.
//
// The gap it closes is narrow and was hit four times in one session: after
// editing a `tests/features/<x>/test_<x>.cpp` you must know its bundle to
// build anything narrower than everything, and nothing in the toolkit said.
// The fallbacks were an `awk` walking backwards to the nearest bundle call,
// and running every `build/test_*` with `--gtest_list_tests` to find which one
// carried the suite. Both are the grep-happy shelling the MCP exists to
// replace, and the answer is static — it is in CMakeLists.txt.
//
// It returns the two things the answer is FOR — the `cmake --build --target`
// line and the `ctest -R` filter — rather than only the target name, because
// a caller that has to assemble those from the name is one CLAUDE.md lookup
// short of where it started.
//
// Read-only. A wired file opens two at most (the CMake file, and the source
// when suites are wanted); an unlisted source also reads each bundle's sources
// to suggest an owner. The parse lives in buildtargets.cpp.
namespace {

// What every path of one call shares, read once: 100 unlisted sources each
// re-reading it took 3 s.
struct BuildTargetLookup {
    QDir    root;
    QString cmakeRel;
    QString buildDir;
    bool    suites = true;
    QList<BuildTargets::Target> all;
    // A bundle source's own #include lines, filled as candidates are ranked.
    QHash<QString, QString> includeLines;
};
QJsonObject buildTargetAnswer(BuildTargetLookup &lookup, const QString &rel);

}  // namespace

QJsonDocument RemoteControl::cmdBuildTargetFor(const QJsonObject &req) {
    const QString rootCanonical = resolveRootCanonical(m_roots, req);
    if (rootCanonical.isEmpty()) {
        return rlErr(QStringLiteral("bad_path"),
            QStringLiteral(
                "build_target_for: no focused project"));
    }

    // ANTS-5421 — paths[] answers each file as its own call would.
    if (const QJsonObject clash =
            aliasClash(req, "build_target_for", {"path", "paths"});
        !clash.isEmpty())
        return QJsonDocument(clash);
    const QJsonValue pathsVal = req.value(QStringLiteral("paths"));
    const bool batch = !pathsVal.isUndefined() && !pathsVal.isNull();
    const QJsonArray paths = pathsVal.toArray();
    if (batch) {
        constexpr qsizetype kMaxPaths = 100;   // each entry reads files
        if (paths.isEmpty() || paths.size() > kMaxPaths
            || std::any_of(paths.begin(), paths.end(), [](const QJsonValue &v) {
                   return v.toString().isEmpty(); }))
            return rlErr(QStringLiteral("bad_args"),
                QStringLiteral("build_target_for: `paths` must be an array of 1 to "
                               "%1 non-empty paths").arg(kMaxPaths));
    }

    const QString pathRaw = req.value(QStringLiteral("path")).toString();
    if (!batch && pathRaw.isEmpty()) {
        return rlErr(QStringLiteral("missing_field"),
            QStringLiteral(
                "build_target_for: `path` is required (or `paths` for several)"));
    }
    const QDir root(rootCanonical);
    // The path as CMakeLists.txt would spell it: project-relative, forward
    // slashes, no leading `./`. A caller passing an absolute path or a
    // `./`-prefixed one must get the same answer as one passing the bare
    // relative form, or the verb is a lookup that only works when you already
    // know the convention. Empty with `*refusal` set for a bad path.
    const auto relOf = [&](const QString &raw, QJsonObject *refusal) {
        const auto check = PathValidation::validatePath(
            raw, rootCanonical, QStringLiteral("build_target_for"),
            QStringLiteral("path"));
        if (check.bad) {
            *refusal = check.err;
            return QString();
        }
        QString rel = check.resolved.isEmpty()
                          ? raw
                          : root.relativeFilePath(check.resolved);
        while (rel.startsWith(QLatin1String("./"))) rel = rel.mid(2);
        return rel;
    };
    QJsonObject refusal;
    const QString onlyRel = batch ? QString() : relOf(pathRaw, &refusal);
    if (!refusal.isEmpty()) return QJsonDocument(refusal);

    const QString cmakeRel = req.value(QStringLiteral("cmake_path")).toString(
        QStringLiteral("CMakeLists.txt"));
    // ANTS-5096 — `path` went through validatePath and `cmake_path` did not,
    // so `../../elsewhere/CMakeLists.txt` read a file outside the project.
    const auto cmakeCheck = PathValidation::validatePath(
        cmakeRel, rootCanonical, QStringLiteral("build_target_for"),
        QStringLiteral("cmake_path"));
    if (cmakeCheck.bad) return QJsonDocument(cmakeCheck.err);
    QFile cf(cmakeCheck.resolved.isEmpty() ? root.filePath(cmakeRel)
                                           : cmakeCheck.resolved);
    // A missing CMakeLists.txt goes on to the not_found below. A source that
    // is not a regular file is not read either (the isFile checks further down).
    if (rcNotRegularFile(cf.fileName(), RcMissingPath::PassesThrough)) {
        return QJsonDocument(rcNotRegularFileRefusal("build_target_for", cmakeRel,
                                                     /*quotePath=*/false));
    }
    if (!cf.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return rlErr(QStringLiteral("not_found"),
            QStringLiteral(
                "build_target_for: cannot read %1").arg(cmakeRel));
    }
    BuildTargetLookup lookup;
    lookup.root     = root;
    lookup.cmakeRel = cmakeRel;
    lookup.buildDir =
        req.value(QStringLiteral("build_dir")).toString(QStringLiteral("build"));
    lookup.suites = req.value(QStringLiteral("suites")).toBool(true);
    lookup.all = BuildTargets::parse(QString::fromUtf8(cf.readAll()));
    cf.close();

    if (!batch) return QJsonDocument(buildTargetAnswer(lookup, onlyRel));
    QJsonArray files;
    int found = 0;
    for (const QJsonValue &p : paths) {
        QJsonObject bad;
        const QString rel = relOf(p.toString(), &bad);
        const QJsonObject answer = bad.isEmpty() ? buildTargetAnswer(lookup, rel) : bad;
        if (answer.value(QStringLiteral("found")).toBool()) ++found;
        files.append(answer);
    }
    QJsonObject out;
    out[QStringLiteral("ok")]          = true;
    out[QStringLiteral("files")]       = files;
    out[QStringLiteral("count")]       = files.size();
    out[QStringLiteral("files_found")] = found;
    return QJsonDocument(out);
}

namespace {

// One path's reply. `rel` is project-relative.
QJsonObject buildTargetAnswer(BuildTargetLookup &lookup, const QString &rel) {
    const QDir &root = lookup.root;
    const QString &buildDir = lookup.buildDir;
    const QList<BuildTargets::Target> &all = lookup.all;

    QJsonArray targets;
    const QList<BuildTargets::Target> owners = BuildTargets::ownersOf(all, rel);
    for (const BuildTargets::Target &t : owners) {
        QJsonObject o;
        o[QStringLiteral("name")]          = t.name;
        o[QStringLiteral("kind")]          = t.kind;
        o[QStringLiteral("command")]       = t.command;
        o[QStringLiteral("line")]          = t.line;
        o[QStringLiteral("source_count")]  = int(t.sources.size());
        o[QStringLiteral("build_command")] =
            QStringLiteral("cmake --build %1 --target %2").arg(buildDir, t.name);
        targets.append(o);
    }

    QJsonObject out;
    out[QStringLiteral("ok")]             = true;
    out[QStringLiteral("path")]           = rel;
    out[QStringLiteral("cmake_path")]     = lookup.cmakeRel;
    out[QStringLiteral("targets")]        = targets;
    out[QStringLiteral("targets_parsed")] = int(all.size());
    // `found:false` is a real answer, not a refusal: a header, a doc, or a
    // source reached only through a variable is genuinely owned by no target
    // this parser resolves, and saying so beats naming the wrong one.
    out[QStringLiteral("found")]          = !targets.isEmpty();
    if (targets.isEmpty()) {
        out[QStringLiteral("hint")] = QStringLiteral(
            "no target's SOURCES names this path. A header is usually not "
            "listed (build the target owning its .cpp); a new test source is "
            "not listed until it is added to a bundle's SOURCES, which is the "
            "ANTS-3745 trap — the build then succeeds silently and runs the "
            "old binary. Sources named through a CMake variable or "
            "target_sources() are not resolved.");

        // ANTS-5251 — a new source's next question is where to put it. This
        // one branch reads every bundle source, so it stays off the wired
        // path. Includes sit at a file's top, so a prefix of each will do.
        static const QRegularExpression rxSource(
            QStringLiteral("\\.(c|cc|cpp|cxx)$"));
        QFile newFile(root.filePath(rel));
        if (rxSource.match(rel).hasMatch()
            && QFileInfo(newFile.fileName()).isFile()
            && newFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            constexpr qint64 kIncludePrefixBytes = 64 * 1024;
            const auto readIncludes = [&lookup](const QString &source) {
                const auto known = lookup.includeLines.constFind(source);
                if (known != lookup.includeLines.cend()) return *known;
                QString lines;
                QFile f(lookup.root.filePath(source));
                if (QFileInfo(f.fileName()).isFile()
                    && f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                    const QStringList names = BuildTargets::quotedIncludes(
                        QString::fromUtf8(f.read(kIncludePrefixBytes)));
                    for (const QString &name : names)
                        lines += QStringLiteral("#include \"%1\"\n").arg(name);
                }
                return *lookup.includeLines.insert(source, lines);
            };
            QJsonArray candidates;
            for (const BuildTargets::Candidate &c : BuildTargets::candidateBundles(
                     all, BuildTargets::quotedIncludes(QString::fromUtf8(
                              newFile.read(kIncludePrefixBytes))),
                     readIncludes)) {
                QJsonObject o;
                o[QStringLiteral("name")] = c.name;
                o[QStringLiteral("build_command")] =
                    QStringLiteral("cmake --build %1 --target %2")
                        .arg(buildDir, c.name);
                o[QStringLiteral("headers_covered")] =
                    QJsonArray::fromStringList(c.headersCovered);
                o[QStringLiteral("headers_missing")] =
                    QJsonArray::fromStringList(c.headersMissing);
                candidates.append(o);
            }
            if (!candidates.isEmpty())
                out[QStringLiteral("candidate_targets")] = candidates;
        }
    }

    // The gtest suites, so `ctest -R` is usable straight from the answer
    // instead of costing a `--gtest_list_tests` launch per bundle. Skipped for
    // a non-source path and suppressible for a caller that only wants the
    // target.
    if (lookup.suites) {
        QFile sf(root.filePath(rel));
        if (QFileInfo(sf.fileName()).isFile()
            && sf.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const QStringList suites =
                BuildTargets::gtestSuites(QString::fromUtf8(sf.readAll()));
            if (!suites.isEmpty()) {
                out[QStringLiteral("suites")] =
                    QJsonArray::fromStringList(suites);
                // ctest -R is a REGEX and is case-sensitive, so the filter is
                // built rather than left to the caller to spell.
                out[QStringLiteral("ctest_filter")] =
                    QStringLiteral("^(%1)\\.").arg(suites.join(QLatin1Char('|')));
                out[QStringLiteral("ctest_command")] = QStringLiteral(
                    "ctest --test-dir %1 -R '^(%2)\\.' --output-on-failure")
                        .arg(buildDir, suites.join(QLatin1Char('|')));
            }
        }
    }
    return out;
}

}  // namespace

// ANTS-1636 — find_sources. Project-scoped topic-to-files discovery.
QJsonDocument RemoteControl::cmdFindSources(const QJsonObject &req) {
    QJsonObject out;
    // ANTS-3415 — accept `symbol` as an alias for `topic` (fills in only
    // when `topic` is absent), mirroring the file_outline path/file_path
    // and workspace_search query/pattern idioms. `topic` stays canonical;
    // both together refuse (ANTS-6365).
    const QJsonObject clash =
        aliasClash(req, "find_sources", {"topic", "symbol"});
    if (!clash.isEmpty()) return QJsonDocument(clash);
    QString topic = req.value(QStringLiteral("topic")).toString().trimmed();
    if (topic.isEmpty())
        topic = req.value(QStringLiteral("symbol")).toString().trimmed();
    if (topic.isEmpty()) {
        return rlErr(QStringLiteral("bad_args"),
            QStringLiteral(
                "find_sources: missing or empty \"topic\" (alias: \"symbol\")"));
    }

    // Project root from caller_cwd (Required contract — dispatcher
    // refuses the empty case upstream). We still resolve to a
    // canonical path here so the underlying file walk can join paths
    // safely.
    const QString callerCwd =
        req.value(QStringLiteral("caller_cwd")).toString();
    const QString root = QFileInfo(callerCwd).canonicalFilePath();
    if (root.isEmpty() || !QFileInfo(root).isDir()) {
        return rlErr(QStringLiteral("bad_path"),
            QStringLiteral(
                "find_sources: caller_cwd does not canonicalise to a directory"));
    }

    FindSources::Options opts;
    const QJsonValue maxVal = req.value(QStringLiteral("max_results"));
    if (maxVal.isDouble()) {
        const int requested = maxVal.toInt();
        if (requested > 0) opts.maxResults = requested;
    }
    const FindSources::Result res =
        FindSources::findSources(topic, root, opts);

    QJsonArray files;
    for (const FindSources::FileHit &h : res.files) {
        QJsonObject f;
        f[QStringLiteral("path")]  = h.path;
        f[QStringLiteral("score")] = h.score;
        f[QStringLiteral("role")]  = h.role;
        QJsonArray ev;
        for (const QString &e : h.evidence) ev.append(e);
        f[QStringLiteral("evidence")] = ev;
        files.append(f);
    }
    QJsonArray unmatched;
    for (const QString &t : res.unmatchedTerms) unmatched.append(t);

    out[QStringLiteral("ok")]              = true;
    out[QStringLiteral("files")]           = files;
    out[QStringLiteral("files_count")]     = static_cast<int>(res.files.size());
    out[QStringLiteral("unmatched_terms")] = unmatched;
    out[QStringLiteral("files_scanned")]   = res.filesScanned;
    // ANTS-5103 — the scan stopped at its file cap; a miss may be past it.
    if (res.walkCapped) out[QStringLiteral("walk_capped")] = true;
    out[QStringLiteral("truncated")]       = res.truncated;
    // ANTS-3435 — an empty result must not read as a genuine "no such code".
    // find_sources ranks by FILENAME + keyword frequency, so a topic that
    // leads with a bare symbol name (e.g. "FooBar does X and Y") often
    // matches nothing here even though the symbol exists. Redirect the caller
    // to the exact-match verbs rather than letting them conclude absence.
    // ANTS-3489 — distinguish an EMPTY CANDIDATE SET (files_scanned:0 — no
    // C/C++ source under the resolved roots) from "scanned but nothing
    // scored". The former means find_sources is the wrong tool for this
    // project (a non-C/C++ layout, or code under an undeclared root), not
    // that the code is absent — so the hint names that cause explicitly.
    if (files.isEmpty() && res.filesScanned == 0) {
        out[QStringLiteral("hint")] = QStringLiteral(
            "scanned 0 files: no C/C++ source found under the project's "
            "source roots. find_sources ranks C/C++ only — for a Python or "
            "other-language project use codebase_index / workspace_search. "
            "If this IS a C/C++ project laid out beyond src/ + tests/, "
            "declare its source_roots in .ants/project.json "
            "(project_settings op:init) so the walk can reach it.");
    } else if (files.isEmpty()) {
        out[QStringLiteral("hint")] = QStringLiteral(
            "no files matched by filename/keyword ranking — for a specific "
            "symbol, try workspace_search (exact string/regex), "
            "find_definition (where it's defined), or find_caller (call "
            "sites); find_sources is best for a topical/prose description");
    }
    return QJsonDocument(out);
}

QJsonDocument RemoteControl::cmdSessionLoad(const QJsonObject &req) {
    QJsonObject refusal;
    const QString root = ants::requiredCallerCwd(m_roots, req, QStringLiteral("session_load"), &refusal);
    if (root.isEmpty()) return QJsonDocument(refusal);
    return QJsonDocument(SessionLoad::run(root));
}
