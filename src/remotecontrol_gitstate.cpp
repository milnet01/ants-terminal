// ANTS-3833 TU 12/31 — the git_state verb: cmdGitState's op dispatch, its
// status, log, diff and rename_sweep ops, and their helpers (gitErr,
// gitFailure, isValidRange). op:"hooks" is GitHooksReport's. Cut from
// remotecontrol_feedback.cpp and remotecontrol_state.cpp (ANTS-7431).
#include "remotecontrol.h"
#include "mcprefusal.h"
#include "remotecontrol_internal.h"
#include "githooksreport.h"   // ANTS-5505 — git_state op:"hooks"
#include "gitrepo.h"
#include "gitwrap.h"
#include "pathvalidation.h"
#include "utf8cut.h"   // ANTS-6269
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

using namespace rcdetail;  // ANTS-3833

// ANTS-1250: git_state — one tool over status / log / diff / rename_sweep /
// hooks, behind an `op` discriminator. All git invocations go
// through gitwrap (shell-less argv, 5 s + 200 ms kill, 4 KiB stderr
// cap). Argv-injection guards: strict regex on `range`, `--`
// separator before user-derived positional args, `./` prefix on
// `-`-leading paths.
namespace rcdetail {
constexpr int kGitLogMaxN          = 100;   // ANTS-1250-INV-3
constexpr int kGitLogBodyCapBytes  = 1024;  // ANTS-1250-INV-3

QJsonObject gitErr(const char *code, const QString &message,
                   const QByteArray &stderrTail) {
    QJsonObject o = mcp::refusal(QString::fromLatin1(code), message);
    if (!stderrTail.isEmpty()) {
        o["stderr"] = QString::fromUtf8(stderrTail);
    }
    return o;
}

// How every git_state op sorts a failed git run into a refusal. `sub` names
// the git subcommand in the message. `badRange` holds the stderr phrases that
// mean an unknown revision, which each subcommand words its own way. Under
// `exit1IsNoMatch` (git grep), exit 1 with empty stderr is a success.
// Returns an empty object when git succeeded.
static QJsonObject gitFailure(const GitWrap::Result &g, const QString &sub,
                              const QStringList &badRange = {},
                              bool exit1IsNoMatch = false) {
    if (!g.started) {
        return gitErr("git_missing",
            QStringLiteral("git_state: git binary not found on PATH"));
    }
    if (g.timedOut) {
        QJsonObject e = gitErr("git_failed",
            QStringLiteral("git_state: git %1 exceeded %2 s wall budget")
                .arg(sub).arg(GitWrap::kWallBudgetMs / 1000),
            g.stderrTail);
        // ANTS-6167 — a grep that matches little walks the whole history
        // before it can fill `n`, and on a cold disk cache that can pass the
        // budget. Say what narrows it.
        if (sub == QLatin1String("log"))
            e[QStringLiteral("hint")] = QStringLiteral(
                "the walk covers every commit until `n` match; narrow it with "
                "`path`, or retry once, since a walk can be far slower on a "
                "cold disk cache");
        return e;
    }
    if (g.crashed) {
        return gitErr("git_failed",
            QStringLiteral("git_state: git %1 crashed").arg(sub), g.stderrTail);
    }
    if (g.exitCode == 0 ||
        (exit1IsNoMatch && g.exitCode == 1 && g.stderrTail.isEmpty())) {
        return {};
    }
    // ANTS-1250-INV-11: not-a-git-repo → distinct code.
    const QString s = QString::fromUtf8(g.stderrTail);
    if (s.contains(QStringLiteral("not a git repository"), Qt::CaseInsensitive)) {
        return gitErr("not_git_repo",
            QStringLiteral("git_state: not a git repository"));
    }
    for (const QString &needle : badRange) {
        if (s.contains(needle, Qt::CaseInsensitive)) {
            return gitErr("bad_range",
                QStringLiteral("git_state: range refers to unknown revision"),
                g.stderrTail);
        }
    }
    return gitErr("git_failed",
        QStringLiteral("git_state: git %1 exit %2").arg(sub).arg(g.exitCode),
        g.stderrTail);
}

// ANTS-1250-INV-4: stricter range regex — first char of each
// rev-component MUST NOT be `-` (closes leading-flag injection).
// Subsequent chars allow `-` so `HEAD~3..HEAD-1` style is still valid.
bool isValidRange(const QString &range) {
    static const QRegularExpression re(
        QStringLiteral(
            R"(^[a-zA-Z0-9._/^~][a-zA-Z0-9._/^~\-]*)"
            R"((\.\.\.?[a-zA-Z0-9._/^~][a-zA-Z0-9._/^~\-]*)?$)"));
    const auto m = re.match(range);
    return m.hasMatch() && m.capturedLength(0) == range.size();
}

// The project root a git_state op runs in; when empty, `err` holds its
// bad_path refusal.
QString gitStateRoot(const ants::RootProvider *roots, const QJsonObject &req,
                     QJsonObject &err) {
    const QString root = resolveRootCanonical(roots, req);
    if (root.isEmpty())
        err = gitErr("bad_path",
            QStringLiteral("git_state: project root does not exist"));
    return root;
}

// The bad_range refusal for a `range` given but failing isValidRange, else
// an empty object.
QJsonObject gitRangeRefusal(const QString &range) {
    if (range.isEmpty() || isValidRange(range)) return {};
    return gitErr("bad_range",
        QStringLiteral("git_state: \"range\" failed validation"));
}

// ANTS-1250-INV-8 / ANTS-1295: per-call path validation now lives in
// the central PathValidation chokepoint. See src/pathvalidation.{h,cpp}.

// Status header line: `## branch...origin/branch [ahead 1, behind 2]`
// or `## branch` for an untracked branch. A repository with no commits says
// `## No commits yet on branch`, and a deleted upstream reads `[gone]`.
void parseStatusHeader(const QString &headerLine, QJsonObject &out) {
    // Strip leading "## ".
    QString rest = headerLine;
    if (rest.startsWith(QStringLiteral("## "))) rest = rest.mid(3);
    const QString unborn = QStringLiteral("No commits yet on ");
    if (rest.startsWith(unborn)) rest = rest.mid(unborn.size());
    // Split off the bracketed ahead/behind suffix if present.
    int aheadN = 0;
    int behindN = 0;
    int bracket = rest.indexOf(QLatin1Char('['));
    if (bracket >= 0) {
        const int close = rest.indexOf(QLatin1Char(']'), bracket);
        if (close > bracket) {
            const QString inside = rest.mid(bracket + 1, close - bracket - 1);
            // tokens: "ahead N", "behind N", or "ahead N, behind N"
            const QStringList parts = inside.split(QLatin1Char(','),
                                                   Qt::SkipEmptyParts);
            for (const QString &raw : parts) {
                const QString t = raw.trimmed();
                if (t.startsWith(QStringLiteral("ahead "))) {
                    aheadN = QStringView{t}.mid(6).toInt();
                } else if (t.startsWith(QStringLiteral("behind "))) {
                    behindN = QStringView{t}.mid(7).toInt();
                } else if (t == QStringLiteral("gone")) {
                    out["upstream_gone"] = true;   // 0/0 below is not "in sync"
                }
            }
            rest.truncate(bracket);
            rest = rest.trimmed();
        }
    }
    // rest is now "branch" or "branch...upstream" or "branch...upstream"
    // or just "HEAD (no branch)" for detached.
    QString branch  = rest;
    QString upstream;
    const int dots = rest.indexOf(QStringLiteral("..."));
    if (dots >= 0) {
        branch   = rest.left(dots);
        upstream = rest.mid(dots + 3);
    }
    out["branch"]   = branch;
    out["upstream"] = upstream;
    out["ahead"]    = aheadN;
    out["behind"]   = behindN;
}

// ANTS-1495 — the repository's working folders, when it has more than one:
// git's first one, then the rest by path. A second git runs only where the git
// directory shows a linked one.
static void addWorktrees(const QString &rootCanonical, QJsonObject &out) {
    const QString top = GitRepo::rootOf(rootCanonical);
    const QDir gitDir(GitRepo::gitDirOf(top + QStringLiteral("/.git")));
    const bool linked = QFileInfo(gitDir.path()).dir().dirName() == QLatin1String("worktrees");
    if (!linked && QDir(gitDir.filePath(QStringLiteral("worktrees")))
                       .isEmpty(QDir::Dirs | QDir::NoDotAndDotDot))
        return;
    // Not -z, which needs git 2.36.
    const GitWrap::Result g = GitWrap::run(rootCanonical,
        {QStringLiteral("worktree"), QStringLiteral("list"), QStringLiteral("--porcelain")});
    if (!gitFailure(g, QStringLiteral("worktree list")).isEmpty() || g.stdoutTruncated) return;

    QList<QJsonObject> all;
    const QString here = QFileInfo(top).canonicalFilePath();
    const QStringList lines = QString::fromUtf8(g.stdoutBytes).split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.startsWith(QLatin1String("worktree "))) {
            const QString path = line.mid(9);
            QJsonObject w{{"path", path}, {"branch", QString()}};
            if (!QFileInfo::exists(path)) w["missing"] = true;
            else if (QFileInfo(path).canonicalFilePath() == here) w["current"] = true;
            all.append(w);
        } else if (!all.isEmpty() && line.startsWith(QLatin1String("branch refs/heads/"))) {
            all.last()["branch"] = line.mid(18);
        } else if (!all.isEmpty() && line == QLatin1String("bare")) {
            all.removeLast();   // it holds no working files
        }
    }
    if (all.size() < 2) return;
    std::sort(all.begin() + 1, all.end(), [](const QJsonObject &a, const QJsonObject &b) {
        return a.value("path").toString() < b.value("path").toString();
    });
    QJsonArray worktrees;
    for (const QJsonObject &w : all) worktrees.append(w);
    out["worktrees"] = worktrees;
}

// ANTS-1391: req carries optional caller_cwd; pass-through to the
// read-verb resolveRootCanonical overload.
QJsonObject runStatusOp(const ants::RootProvider *roots, const QJsonObject &req) {
    QJsonObject rootErr;
    const QString rootCanonical = gitStateRoot(roots, req, rootErr);
    if (rootCanonical.isEmpty()) return rootErr;
    QStringList argv;
    argv << QStringLiteral("status")
         << QStringLiteral("--porcelain=v1")
         << QStringLiteral("-z")
         << QStringLiteral("-b")
         // Counts, whatever status.aheadBehind says: off, it prints only
         // "different".
         << QStringLiteral("--ahead-behind");
    GitWrap::Result g = GitWrap::run(rootCanonical, argv);
    if (const QJsonObject e = gitFailure(g, QStringLiteral("status"));
        !e.isEmpty())
        return e;

    QJsonObject out;
    out["ok"]   = true;
    out["op"]   = QStringLiteral("status");
    QJsonArray files;
    QJsonArray untracked;
    // -z: paths come as they are, unquoted, each entry ended by a NUL.
    QList<QByteArray> lines = g.stdoutBytes.split('\0');
    // ANTS-5098 — past GitWrap's stdout cap the last line can be a path cut
    // mid-name: drop it, and say the list is incomplete.
    if (g.stdoutTruncated && !lines.isEmpty()) {
        lines.removeLast();
        out["truncated"] = true;
    }
    for (qsizetype i = 0; i < lines.size(); ++i) {
        if (lines.at(i).isEmpty()) continue;
        const QString line = QString::fromUtf8(lines.at(i));
        if (line.startsWith(QStringLiteral("## "))) {
            parseStatusHeader(line, out);
            continue;
        }
        // porcelain v1 format: "XY path"
        if (line.size() < 3) continue;
        const QString xy   = line.left(2);
        const QString path = line.mid(3);
        if (xy == QStringLiteral("??")) {
            // ANTS-1522 — merge untracked paths into files[] with
            // `index:"?"` + `worktree:"?"` so callers iterating
            // files[] hit `git status --porcelain` parity. untracked[]
            // is still populated in parallel as a derived field, marked
            // DEPRECATED in the tool description; no removal date.
            QJsonObject f;
            f["path"]     = path;
            f["index"]    = QStringLiteral("?");
            f["worktree"] = QStringLiteral("?");
            files.append(f);
            untracked.append(path);
            continue;
        }
        QJsonObject f;
        f["path"]     = path;
        f["index"]    = QString(xy.at(0));
        f["worktree"] = QString(xy.at(1));
        // A rename or copy is followed by the name it came from.
        if ((xy.contains(QLatin1Char('R')) || xy.contains(QLatin1Char('C')))
            && i + 1 < lines.size() && !lines.at(i + 1).isEmpty())
            f["orig_path"] = QString::fromUtf8(lines.at(++i));
        files.append(f);
    }
    // Backstop fields if header missing (e.g. detached HEAD without
    // -b output — porcelain emits at least the branch line, but be safe).
    if (!out.contains("branch"))   out["branch"]   = QString();
    if (!out.contains("upstream")) out["upstream"] = QString();
    if (!out.contains("ahead"))    out["ahead"]    = 0;
    if (!out.contains("behind"))   out["behind"]   = 0;
    out["files"]     = files;
    out["untracked"] = untracked;
    addWorktrees(rootCanonical, out);
    return out;
}

// ANTS-1340 / ANTS-5508 — a single `path` or a `paths` array, each validated
// through PathValidation (INV-5 argv `--` follows). False → `err` holds the
// refusal.
static bool gitPathArgv(const QJsonObject &req, const QString &rootCanonical,
                        QStringList &argv, QJsonObject &err) {
    // Dropping a value that names no path would answer for the whole
    // repository, so it refuses.
    const auto refuse = [&err](const QString &what) {
        err = gitErr("bad_args", QStringLiteral("git_state: ") + what);
        return false;
    };
    const QJsonValue pathsVal = req.value("paths");
    if (!pathsVal.isUndefined() && !pathsVal.isNull() && !pathsVal.isArray())
        return refuse(QStringLiteral("`paths` must be an array of paths"));
    const QJsonValue pathVal = req.value("path");
    if (!pathVal.isUndefined() && !pathVal.isNull() && !pathVal.isString())
        return refuse(QStringLiteral("`path` must be text"));
    if (pathsVal.isArray()) {
        for (const auto elems = pathsVal.toArray(); const QJsonValue &pv : elems) {
            if (pv.toString().trimmed().isEmpty())
                return refuse(QStringLiteral("each entry of `paths` must be a path"));
            const auto pcp = PathValidation::validatePath(
                pv.toString(), rootCanonical,
                QStringLiteral("git_state"), QStringLiteral("paths"));
            if (pcp.bad) { err = pcp.err; return false; }
            if (!pcp.argvForm.isEmpty()) argv << pcp.argvForm;
        }
        return true;
    }
    const auto pc = PathValidation::validatePath(
        req.value("path").toString(), rootCanonical,
        QStringLiteral("git_state"), QStringLiteral("path"));
    if (pc.bad) { err = pc.err; return false; }
    if (!pc.argvForm.isEmpty()) argv << pc.argvForm;
    return true;
}

QJsonObject runLogOp(const ants::RootProvider *roots, const QJsonObject &req) {
    // ANTS-1391: prefer caller_cwd when present.
    QJsonObject rootErr;
    const QString rootCanonical = gitStateRoot(roots, req, rootErr);
    if (rootCanonical.isEmpty()) return rootErr;
    // ANTS-7202 — `limit` is n's alias, the name roadmap_query uses.
    const QJsonObject clash = aliasClash(req, QStringLiteral("git_state"), {"n", "limit"});
    if (!clash.isEmpty()) return clash;
    // ANTS-1250-INV-3: server-clamp n to [1, 100].
    int n = 10;
    const QJsonValue nVal = req.value(req.contains("n") ? QStringLiteral("n")
                                                        : QStringLiteral("limit"));
    if (nVal.isDouble()) {
        const int requested = nVal.toInt();
        if (requested > 0) n = std::min(requested, kGitLogMaxN);
    }
    const bool wantBody = req.value("body").toBool(false);

    // ANTS-1340 — a `paths` array lets the lane recent_changes composer
    // (cmdSubsystem) resolve the union of touching commits in ONE git call.
    // `git log -- f1 f2 …` already dedups + date-sorts.
    QStringList pathArgv;
    QJsonObject pathErr;
    if (!gitPathArgv(req, rootCanonical, pathArgv, pathErr)) return pathErr;
    // ANTS-5508 — grep keeps commits whose message holds the text, any case;
    // stat adds each commit's --numstat files.
    const QString grep = req.value("grep").toString();
    const bool wantStat = req.value("stat").toBool(false);

    // Format: SHA<US>SUBJECT<US>DATE(<US>BODY)?<RS>
    // Use 0x1f (US) between fields, 0x1e (RS) between commits.
    const QChar US(0x1f);
    const QChar RS(0x1e);
    const QString fmtNoBody = QStringLiteral("%h\x1f%s\x1f%cs");
    const QString fmtWith   = QStringLiteral("%h\x1f%s\x1f%cs\x1f%b");

    QStringList argv;
    argv << QStringLiteral("log")
         << QStringLiteral("--no-color") << QStringLiteral("-z");
    if (wantStat) {
        // ANTS-5508 — RS opens each record and 0x1d closes its fields, so the
        // numstat lines git prints after them stay with their commit.
        argv << QStringLiteral("--numstat")
             << QStringLiteral("--pretty=format:") + QChar(0x1e)
                    + (wantBody ? fmtWith : fmtNoBody) + QChar(0x1d);
    } else {
        // -z emits NUL between commits. Override the inter-commit separator
        // by adding %x1e at end of format and splitting on RS.
        argv << QStringLiteral("--pretty=format:")
                    + (wantBody ? fmtWith : fmtNoBody) + QChar(0x1e);
    }
    if (!grep.isEmpty())
        argv << QStringLiteral("--fixed-strings")
             << QStringLiteral("--regexp-ignore-case")
             << QStringLiteral("--grep=") + grep;
    // Fetch n+1 to detect truncation (INV-3).
    argv << QStringLiteral("-n") << QString::number(n + 1);
    // ANTS-1250-INV-5: argv -- separator before user-derived path(s).
    argv << QStringLiteral("--");
    argv << pathArgv;

    GitWrap::Result g = GitWrap::run(rootCanonical, argv);
    if (const QJsonObject e = gitFailure(g, QStringLiteral("log"));
        !e.isEmpty())
        return e;

    // Parse: split on 0x1e, then per record split on 0x1f.
    QVector<GitWrap::LogRecord> records;
    if (wantStat) {
        records = GitWrap::parseLogNumstat(g.stdoutBytes);
    } else {
        const QString stdoutAll = QString::fromUtf8(g.stdoutBytes);
        for (const QString &rec : stdoutAll.split(RS, Qt::SkipEmptyParts)) {
            // Trim leading NUL that -z inserts between records.
            QString r = rec;
            while (!r.isEmpty() && r.at(0) == QLatin1Char('\0')) r = r.mid(1);
            if (r.isEmpty()) continue;
            records.append({r.split(US), {}});
        }
    }
    // Past GitWrap's stdout cap the last commit may be cut.
    const bool cut = g.stdoutTruncated;
    if (cut && !records.isEmpty()) records.removeLast();
    QJsonArray commits;
    for (const GitWrap::LogRecord &rec : std::as_const(records)) {
        const QStringList &fields = rec.fields;
        if (fields.size() < 3) continue;
        QJsonObject c;
        c["sha"]     = fields.value(0);
        c["subject"] = fields.value(1);
        c["date"]    = fields.value(2);
        if (wantBody && fields.size() >= 4) {
            QString body = fields.value(3);
            // Strip trailing NUL (-z emits one between records that ends
            // up after the body in the final field of all but the last).
            while (!body.isEmpty() && body.endsWith(QLatin1Char('\0'))) {
                body.chop(1);
            }
            const QByteArray b = body.toUtf8();
            if (b.size() > kGitLogBodyCapBytes) {
                // The ellipsis is 3 bytes of UTF-8, inside the cap.
                body = QString::fromUtf8(Utf8Cut::prefix(b, kGitLogBodyCapBytes - 3)) +
                       QChar(0x2026);
            }
            c["body"] = body;
        }
        if (wantStat) {
            QJsonArray files;
            for (const GitWrap::NumstatRow &f : rec.files) {
                QJsonObject fo;
                fo["path"]    = f.path;
                if (!f.oldPath.isEmpty()) fo["old_path"] = f.oldPath;
                // null for a binary file, as op:"diff" reports it
                fo["added"]   = f.added   < 0 ? QJsonValue() : QJsonValue(f.added);
                fo["removed"] = f.removed < 0 ? QJsonValue() : QJsonValue(f.removed);
                files.append(fo);
            }
            c["files"] = files;
        }
        commits.append(c);
    }
    bool truncated = cut;
    if (commits.size() > n) {
        truncated = true;
        // Drop the n+1th probe commit.
        while (commits.size() > n) commits.removeLast();
    }
    QJsonObject out;
    out["ok"]        = true;
    out["op"]        = QStringLiteral("log");
    out["commits"]   = commits;
    out["truncated"] = truncated;
    return out;
}

QJsonObject runDiffOp(const ants::RootProvider *roots, const QJsonObject &req) {
    // ANTS-1391: prefer caller_cwd when present.
    QJsonObject rootErr;
    const QString rootCanonical = gitStateRoot(roots, req, rootErr);
    if (rootCanonical.isEmpty()) return rootErr;
    const QString range = req.value("range").toString();
    // ANTS-3377 — staged: diff the index vs HEAD (`git diff --cached`) so a
    // commit split can verify what has been staged. A cached diff of an
    // explicit range is nonsensical, so refuse the combination rather than
    // silently picking one.
    const bool staged = req.value("staged").toBool();
    if (staged && !range.isEmpty()) {
        return gitErr("bad_args",
            QStringLiteral("git_state: \"staged\" and \"range\" are "
                           "mutually exclusive"));
    }
    // ANTS-2074: range omitted (and not staged) → the working-tree diff
    // (unstaged changes vs the index), matching bare `git diff`. This is the
    // single most common "what have I changed so far" call, so it needs no args.
    const bool worktreeDiff = range.isEmpty() && !staged;
    // ANTS-1250-INV-4: strict regex; first char excludes `-`.
    if (QJsonObject e = gitRangeRefusal(range); !e.isEmpty()) return e;
    QStringList pathArgv;   // ANTS-5508 — path or paths[]
    QJsonObject pathErr;
    if (!gitPathArgv(req, rootCanonical, pathArgv, pathErr)) return pathErr;

    // ANTS-3377 — hunks: emit per-file `@@` hunk headers (for a clean commit
    // split) instead of the --numstat line counts. include_lines attaches the
    // raw hunk body; context sets the unified-context width (default 3,
    // clamped 0..10).
    const bool hunks        = req.value("hunks").toBool();
    const bool includeLines = req.value("include_lines").toBool();
    int context = req.contains(QStringLiteral("context"))
                      ? req.value("context").toInt(3) : 3;
    if (context < 0)  context = 0;
    if (context > 10) context = 10;
    // ANTS-5508 — only the lines the diff added; added_match narrows them.
    const QString addedMatch = req.value("added_match").toString();
    const bool addedOnly = req.value("added_lines").toBool() || !addedMatch.isEmpty();
    if (addedOnly && hunks) {
        return gitErr("bad_args",
            QStringLiteral("git_state: \"added_lines\" and \"hunks\" are "
                           "mutually exclusive"));
    }

    // ANTS-6650 — plain a/ and b/ headers, whatever the user's diff
    // settings say, for GitWrap::diffHeaderPath.
    QStringList argv;
    argv << QStringLiteral("-c") << QStringLiteral("core.quotePath=false")
         << QStringLiteral("diff")
         << QStringLiteral("--no-color") << QStringLiteral("--no-ext-diff")
         << QStringLiteral("--src-prefix=a/") << QStringLiteral("--dst-prefix=b/");
    if (addedOnly)  argv << QStringLiteral("--unified=0");
    else if (hunks) argv << QStringLiteral("--unified=%1").arg(context);
    else            argv << QStringLiteral("--numstat") << QStringLiteral("-z");
    if (staged)           argv << QStringLiteral("--cached");
    if (!range.isEmpty()) argv << range;
    argv << QStringLiteral("--");
    argv << pathArgv;

    GitWrap::Result g = GitWrap::run(rootCanonical, argv);
    if (const QJsonObject e = gitFailure(g, QStringLiteral("diff"),
            {QStringLiteral("unknown revision"), QStringLiteral("bad revision")});
        !e.isEmpty())
        return e;

    // The envelope flags which diff the caller received.
    auto stampKind = [&](QJsonObject &out) {
        if (staged)            out["staged"]   = true;
        else if (worktreeDiff) out["worktree"] = true;
        else                   out["range"]    = range;
    };

    if (addedOnly) {
        QJsonArray afiles;
        int lineTotal = 0;
        for (const GitWrap::DiffFile &df :
             GitWrap::parseDiffHunks(g.stdoutBytes, true)) {
            const QVector<GitWrap::AddedLine> lines =
                GitWrap::addedLines(df, addedMatch);
            if (lines.isEmpty()) continue;
            QJsonArray ls;
            for (const GitWrap::AddedLine &l : lines) {
                QJsonObject lo;
                lo["line"] = l.line;
                lo["text"] = l.text;
                ls.append(lo);
            }
            QJsonObject f;
            f["path"]  = df.path;
            f["added"] = ls;
            afiles.append(f);
            lineTotal += lines.size();
        }
        QJsonObject out;
        out["ok"] = true;
        out["op"] = QStringLiteral("diff");
        stampKind(out);
        if (!addedMatch.isEmpty()) out["added_match"] = addedMatch;
        out["files"] = afiles;
        QJsonObject totals;
        totals["files"] = afiles.size();
        totals["lines"] = lineTotal;
        out["totals"] = totals;
        if (g.stdoutTruncated) out["truncated"] = true;
        return out;
    }

    // ANTS-3377 — hunk-header mode: parse the unified diff into per-file
    // `@@` headers via the pure GitWrap helper (git-free, unit-tested).
    if (hunks) {
        const QVector<GitWrap::DiffFile> parsed =
            GitWrap::parseDiffHunks(g.stdoutBytes, includeLines);
        QJsonArray hfiles;
        for (const GitWrap::DiffFile &df : parsed) {
            QJsonObject f;
            f["path"] = df.path;
            QJsonArray hs;
            for (const GitWrap::DiffHunk &h : df.hunks) {
                QJsonObject ho;
                ho["header"]    = h.header;
                ho["old_start"] = h.oldStart;
                ho["old_count"] = h.oldCount;
                ho["new_start"] = h.newStart;
                ho["new_count"] = h.newCount;
                if (includeLines) {
                    QJsonArray ls;
                    for (const QString &l : h.lines) ls.append(l);
                    ho["lines"] = ls;
                }
                hs.append(ho);
            }
            f["hunks"] = hs;
            hfiles.append(f);
        }
        QJsonObject out;
        out["ok"] = true;
        out["op"] = QStringLiteral("diff");
        stampKind(out);
        out["files"] = hfiles;
        QJsonObject totals;
        totals["files"] = hfiles.size();
        out["totals"] = totals;
        // ANTS-1839 — flag a diff that hit the 1 MiB stdout cap (the parsed
        // tail may be incomplete).
        if (g.stdoutTruncated) out["truncated"] = true;
        return out;
    }

    QJsonArray files;
    int totalAdded   = 0;
    int totalRemoved = 0;
    for (const GitWrap::NumstatRow &row : GitWrap::parseNumstatZ(g.stdoutBytes)) {
        QJsonObject f;
        f["path"] = row.path;
        if (!row.oldPath.isEmpty()) f["old_path"] = row.oldPath;
        // null for a binary file
        f["added"]   = row.added   < 0 ? QJsonValue() : QJsonValue(row.added);
        f["removed"] = row.removed < 0 ? QJsonValue() : QJsonValue(row.removed);
        totalAdded   += qMax(0, row.added);
        totalRemoved += qMax(0, row.removed);
        files.append(f);
    }
    QJsonObject totals;
    totals["added"]   = totalAdded;
    totals["removed"] = totalRemoved;
    totals["files"]   = files.size();

    QJsonObject out;
    out["ok"]     = true;
    out["op"]     = QStringLiteral("diff");
    // ANTS-2074: echo the explicit range when given; otherwise flag the
    // working-tree (or ANTS-3377 staged) default so the caller knows which
    // diff it received.
    stampKind(out);
    out["files"]  = files;
    out["totals"] = totals;
    if (g.stdoutTruncated) out["truncated"] = true;
    return out;
}

// ANTS-7160 — whether the top-level .gitattributes sets linguist-vendored on
// any pattern. Nested .gitattributes files are not read.
static bool marksVendored(const QString &rootCanonical) {
    QFile f(QDir(rootCanonical).filePath(QStringLiteral(".gitattributes")));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.startsWith(QLatin1Char('#'))) continue;
        const QStringList tok = line.split(QRegularExpression(QStringLiteral("\\s+")),
                                           Qt::SkipEmptyParts);
        for (int i = 1; i < tok.size(); ++i)
            if (tok[i] == QLatin1String("linguist-vendored")
                || tok[i] == QLatin1String("linguist-vendored=true"))
                return true;
    }
    return false;
}

// ANTS-5508 — every line still using `old`, as a whole word, in the tracked
// files: at the range's last commit, or in the working tree without one.
// ANTS-7160 — a sweep naming no path skips vendored files unless
// include_vendored is set, and says it did.
QJsonObject runRenameSweepOp(const ants::RootProvider *roots,
                             const QJsonObject &req) {
    QJsonObject rootErr;
    const QString rootCanonical = gitStateRoot(roots, req, rootErr);
    if (rootCanonical.isEmpty()) return rootErr;
    const QString old = req.value("old").toString();
    if (old.isEmpty()) {
        return gitErr("bad_args",
            QStringLiteral("git_state: rename_sweep needs \"old\""));
    }
    const QString range = req.value("range").toString();
    if (QJsonObject e = gitRangeRefusal(range); !e.isEmpty()) return e;
    QStringList pathArgv;
    QJsonObject pathErr;
    if (!gitPathArgv(req, rootCanonical, pathArgv, pathErr)) return pathErr;
    const bool skipVendored = pathArgv.isEmpty()
        && !req.value(QStringLiteral("include_vendored")).toBool()
        && marksVendored(rootCanonical);
    if (skipVendored)
        pathArgv << QStringLiteral(":(exclude,attr:linguist-vendored)");

    const QString rev = range.isEmpty() ? QString() : GitWrap::rangeTip(range);
    QStringList argv;
    // -e keeps an `old` that starts with `-` from reading as an option.
    argv << QStringLiteral("grep") << QStringLiteral("--no-color")
         << QStringLiteral("-n") << QStringLiteral("-z")
         << QStringLiteral("-I") << QStringLiteral("-F")
         << QStringLiteral("-w") << QStringLiteral("-e") << old;
    if (!rev.isEmpty()) argv << rev;
    argv << QStringLiteral("--") << pathArgv;

    GitWrap::Result g = GitWrap::run(rootCanonical, argv);
    // ANTS-6835 — a sweep stopped at the wall budget keeps the hits git
    // printed before it stopped, marked incomplete, with the next step.
    const bool timedOut = g.started && g.timedOut;
    if (!timedOut) {
        if (const QJsonObject e = gitFailure(g, QStringLiteral("grep"),
                {QStringLiteral("unable to resolve revision")}, true);
            !e.isEmpty())
            return e;
    }

    QByteArray bytes = g.stdoutBytes;
    if (g.stdoutTruncated || timedOut) {   // drop a hit cut mid-line
        const int nl = bytes.lastIndexOf('\n');
        bytes.truncate(nl < 0 ? 0 : nl + 1);
    }
    QJsonArray hits;
    QSet<QString> files;
    for (const GitWrap::GrepHit &h : GitWrap::parseGrepZ(bytes, rev)) {
        QJsonObject o;
        o["path"] = h.path;
        o["line"] = h.line;
        o["text"] = h.text;
        hits.append(o);
        files.insert(h.path);
    }
    QJsonObject out;
    out["ok"]  = true;
    out["op"]  = QStringLiteral("rename_sweep");
    out["old"] = old;
    if (rev.isEmpty()) out["worktree"] = true;
    else               out["rev"]      = rev;
    out["hits"]  = hits;
    out["files"] = files.size();
    if (skipVendored) {
        out["vendored_skipped"] = true;
        out["vendored_hint"] = QStringLiteral(
            "files .gitattributes marks linguist-vendored were not searched; "
            "pass include_vendored:true to search them");
    }
    if (g.stdoutTruncated || timedOut) out["truncated"] = true;
    if (timedOut) {
        out["timed_out"] = true;
        out["hint"] = QStringLiteral(
            "git grep stopped at the %1 s wall budget, so these hits cover "
            "only the files it reached; narrow the sweep with `path` or "
            "`paths`, or retry once, since a cold disk cache makes the first "
            "read of a large tree slow").arg(GitWrap::kWallBudgetMs / 1000);
    }
    return out;
}
}  // namespace rcdetail

QJsonDocument RemoteControl::cmdGitState(const QJsonObject &req) {
    // ANTS-1250-INV-1: dispatch on op ∈ {status, log, diff, rename_sweep,
    // hooks}.
    // ANTS-3365: the verb is advertised as a one-call "status + branch +
    // ahead/behind" read, so an omitted op defaults to "status" (a bare
    // git_state{caller_cwd} just works). A non-empty unknown op still
    // refuses with bad_mode below (ANTS-6771).
    QString op = req.value("op").toString();
    if (op.isEmpty()) op = QStringLiteral("status");
    if (op == QLatin1String("status")) {
        // ANTS-1391: thread req through so caller_cwd anchors the root.
        return QJsonDocument(runStatusOp(m_roots, req));
    }
    if (op == QLatin1String("log")) {
        return QJsonDocument(runLogOp(m_roots, req));
    }
    if (op == QLatin1String("diff")) {
        return QJsonDocument(runDiffOp(m_roots, req));
    }
    if (op == QLatin1String("rename_sweep")) {   // ANTS-5508
        return QJsonDocument(runRenameSweepOp(m_roots, req));
    }
    if (op == QLatin1String("hooks")) {   // ANTS-5505
        QJsonObject rootErr;
        const QString root = gitStateRoot(m_roots, req, rootErr);
        if (root.isEmpty()) return QJsonDocument(rootErr);
        return QJsonDocument(GitHooksReport::run(
            root, GitHooksReport::defaultMachineHooksDir()));
    }
    return QJsonDocument(gitErr("bad_mode",
        QStringLiteral("git_state: \"op\" must be one of "
                       "{status, log, diff, rename_sweep, hooks}, "
                       "got \"%1\"").arg(op)));
    // ANTS-1250-INV-2: parseStatusHeader handles `## branch...upstream
    //                  [ahead N, behind M]`.
    // ANTS-1250-INV-7: stderr cap enforced inside GitWrap::run.
    // ANTS-1250-INV-9: gitwrap.started=false → git_missing.
    // ANTS-1250-INV-10: non-zero exit → git_failed with stderr.
    // ANTS-1250-INV-13: reachability gate inherits from UDS + MCP socket
    //                  (SO_PEERCRED UID + 0700 + S_ISSOCK).
}
