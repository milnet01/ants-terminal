// ANTS-1504 — changed-file resolution for `audit_run` narrowing scopes.

#include "auditscope.h"

#include "gitwrap.h"
#include "hostexec.h"   // ANTS-5527 — tools run on the host inside a Flatpak

#include <QFileInfo>
#include <QDir>
#include <QProcess>
#include <QSet>

namespace AuditScope {

namespace {

constexpr int kGitTimeoutMs = 1'500;

// The one git runner here: start, wait, kill on timeout. True only for a
// normal exit with code 0; `out`, when given, gets stdout untrimmed.
bool execGit(const QString &root, const QStringList &args, QString *out) {
    QProcess p;
    p.setWorkingDirectory(root);
    p.setProcessChannelMode(QProcess::SeparateChannels);
    p.setProcessEnvironment(GitWrap::readOnlyEnvironment());   // ANTS-4999
    HostExec::start(p, QStringLiteral("git"), args);
    if (!p.waitForStarted(kGitTimeoutMs)) return false;
    if (!p.waitForFinished(kGitTimeoutMs)) {
        p.kill();
        p.waitForFinished(500);
        return false;
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) return false;
    if (out) *out = QString::fromUtf8(p.readAllStandardOutput());
    return true;
}

// Like runGit but WITHOUT trimming — `git status --porcelain` leads each
// line with a significant 2-column XY status, and a whole-output trim would
// eat the first line's leading space and mis-parse that entry.
QString runGitRaw(const QString &root, const QStringList &args,
                  bool *ok = nullptr) {
    QString out;
    const bool good = execGit(root, args, &out);
    if (ok) *ok = good;
    return out;
}

// True iff git exits 0 (for predicate commands like `cat-file -e` that emit
// no stdout). runGit can't be used — empty stdout is ambiguous with failure.
bool runGitSucceeds(const QString &root, const QStringList &args) {
    return execGit(root, args, nullptr);
}

const QStringList &cppExts() {
    static const QStringList e = {QStringLiteral(".c"),   QStringLiteral(".cc"),
                                  QStringLiteral(".cpp"), QStringLiteral(".cxx"),
                                  QStringLiteral(".c++"), QStringLiteral(".h"),
                                  QStringLiteral(".hh"),  QStringLiteral(".hpp"),
                                  QStringLiteral(".hxx")};
    return e;
}
const QStringList &pyExts() {
    static const QStringList e = {QStringLiteral(".py"), QStringLiteral(".pyi")};
    return e;
}
const QStringList &jsExts() {
    static const QStringList e = {QStringLiteral(".js"),  QStringLiteral(".jsx"),
                                  QStringLiteral(".mjs"), QStringLiteral(".cjs"),
                                  QStringLiteral(".ts"),  QStringLiteral(".tsx"),
                                  QStringLiteral(".mts"), QStringLiteral(".cts")};
    return e;
}
const QStringList &shExts() {
    static const QStringList e = {QStringLiteral(".sh"), QStringLiteral(".bash")};
    return e;
}

bool hasExt(const QString &path, const QStringList &exts) {
    const QString lower = path.toLower();
    for (const QString &e : exts)
        if (lower.endsWith(e)) return true;
    return false;
}

}  // namespace

QString runGit(const QString &root, const QStringList &args, bool *ok) {
    QString out;
    const bool good = execGit(root, args, &out);
    if (ok) *ok = good;
    return out.trimmed();
}

namespace {

// `git status` for the project's own folder. `prefix` is that folder as seen
// from the repository root: "", or "sub/dir/".
QString projectStatus(const QString &canonProject, QString *prefix, bool *ok) {
    *prefix = runGit(canonProject, {QStringLiteral("rev-parse"),
                                    QStringLiteral("--show-prefix")}, ok);
    if (!*ok) return {};
    return runGitRaw(canonProject, {QStringLiteral("status"),
                                    QStringLiteral("--porcelain"),
                                    // ANTS-6622 — list each file in a new
                                    // directory, not just "newdir/".
                                    QStringLiteral("--untracked-files=all"),
                                    QStringLiteral("--"), QStringLiteral(".")},
                     ok);
}

}  // namespace

QStringList uncommittedFiles(const QString &canonProject, bool *ok) {
    bool good = false;
    QString prefix;
    const QString status = projectStatus(canonProject, &prefix, &good);
    if (ok) *ok = good;
    return parseChangedFiles(QString(), status, true, prefix);
}

bool hasRequirements(const QString &root) {
    const QFileInfo file(QDir(root).filePath("requirements.txt"));
    return file.isFile() && !file.isSymLink();
}

bool isFileScopedTool(const QString &tool) {
    return tool != QLatin1String("gitleaks") && tool != QLatin1String("trivy")
        && tool != QLatin1String("deptry") && tool != QLatin1String("pip-audit");
}

bool isWorkflowTool(const QString &tool) {
    return tool == "zizmor" || tool == "actionlint";
}

QStringList workflowFiles(const QString &root) {
    const QString prefix = QStringLiteral(".github/workflows/");
    const QDir dir(QDir(root).filePath(prefix));
    if (dir.canonicalPath() != QDir(root).canonicalPath() + "/.github/workflows") return {};
    QStringList files = dir.entryList({"*.yml", "*.yaml"},
        QDir::Files | QDir::NoSymLinks | QDir::Hidden | QDir::CaseSensitive);
    for (QString &file : files) file.prepend(prefix);
    return files;
}

QStringList filterForTool(const QStringList &files, const QString &tool) {
    if (isWorkflowTool(tool)) {
        QStringList kept;
        for (const QString &file : files) {
            const QString path = QDir::cleanPath(file);
            if (path.startsWith(".github/workflows/") && path.count('/') == 2
                && (path.endsWith(".yml") || path.endsWith(".yaml")))
                kept << file;
        }
        return kept;
    }
    const QStringList *exts = nullptr;
    if (tool == QLatin1String("cppcheck") || tool == QLatin1String("clazy")
        || tool == QLatin1String("clang-tidy"))
        exts = &cppExts();
    else if (tool == QLatin1String("ruff") || tool == QLatin1String("bandit")
             || tool == QLatin1String("mypy") || tool == "vulture")
        exts = &pyExts();
    else if (tool == QLatin1String("shellcheck"))
        exts = &shExts();
    else if (tool == QLatin1String("eslint"))
        exts = &jsExts();

    // semgrep + any unknown file-scoped tool self-select → take every file.
    if (!exts) return files;

    QStringList out;
    for (const QString &f : files)
        if (hasExt(f, *exts)) out.append(f);
    return out;
}

QStringList parseChangedFiles(const QString &diffNameOnly,
                              const QString &statusPorcelain,
                              bool includeWorkingTree,
                              const QString &statusPrefix) {
    QStringList out;
    QSet<QString> seen;
    auto add = [&](const QString &path) {
        if (path.isEmpty()) return;
        if (seen.contains(path)) return;
        seen.insert(path);
        out.append(path);
    };

    // `git diff --name-only` output: one project-relative path per line
    // (callers pass --diff-filter=ACMR, so deletions are already excluded).
    const auto diffLines = diffNameOnly.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    // git quotes a name holding a space or a non-ASCII letter (ANTS-8094).
    for (const QString &raw : diffLines) add(GitWrap::unquotePath(raw.trimmed()));

    if (!includeWorkingTree) return out;

    // `git status --porcelain` v1 line: XY<space>path. Drop deletions
    // (X=='D' or Y=='D'); keep untracked ("?? path") and renames
    // ("R  old -> new" → take the new path).
    const auto statusLines = statusPorcelain.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : statusLines) {
        if (line.size() < 4) continue;
        const QChar x = line.at(0);
        const QChar y = line.at(1);
        if (x == QLatin1Char('D') || y == QLatin1Char('D')) continue;  // deleted
        QString path = line.mid(3).trimmed();
        const int arrow = path.indexOf(QStringLiteral(" -> "));
        if (arrow >= 0) path = path.mid(arrow + 4).trimmed();  // rename → new name
        path = GitWrap::unquotePath(path);
        if (!path.startsWith(statusPrefix)) continue;   // outside the project
        add(path.mid(statusPrefix.size()));
    }
    return out;
}

Resolution resolveChangedFiles(const QString &canonProject,
                               const QString &scope,
                               const QString &priorCommit) {
    Resolution res;

    // Non-narrowing scopes: leave narrowed=false → caller runs a full scan.
    if (scope.isEmpty() || scope == QLatin1String("auto")) return res;
    res.narrowed = true;

    // Every narrowing scope needs a git work tree.
    if (runGit(canonProject, {QStringLiteral("rev-parse"),
                              QStringLiteral("--is-inside-work-tree")})
            != QLatin1String("true")) {
        res.demotedReason = QStringLiteral("not_git");
        return res;
    }

    const QString diffFilter = QStringLiteral("--diff-filter=ACMR");
    QString base;             // commit/ref to diff HEAD against
    bool includeWorkTree = true;

    if (scope == QLatin1String("since-last-run")) {
        if (priorCommit.isEmpty()) {
            res.demotedReason = QStringLiteral("no_prior_run");
            return res;
        }
        if (priorCommit == QLatin1String("nogit")) {
            res.demotedReason = QStringLiteral("no_prior_commit");
            return res;
        }
        // Reachable in current history? (rebase / force-push drops it.)
        if (!runGitSucceeds(canonProject,
                {QStringLiteral("cat-file"), QStringLiteral("-e"),
                 priorCommit + QStringLiteral("^{commit}")})) {
            res.demotedReason = QStringLiteral("prior_commit_unreachable");
            return res;
        }
        base = priorCommit;
        res.anchorCommit = priorCommit;
    } else if (scope == QLatin1String("files")) {
        // merge-base with the remote default branch, then HEAD~1, then demote.
        const QString originHead = runGit(canonProject,
            {QStringLiteral("rev-parse"), QStringLiteral("--abbrev-ref"),
             QStringLiteral("origin/HEAD")});
        if (!originHead.isEmpty())
            base = runGit(canonProject,
                {QStringLiteral("merge-base"), QStringLiteral("HEAD"), originHead});
        if (base.isEmpty()) {
            base = runGit(canonProject,
                {QStringLiteral("rev-parse"), QStringLiteral("--verify"),
                 QStringLiteral("--quiet"), QStringLiteral("HEAD~1")});
        }
        if (base.isEmpty()) {
            res.demotedReason = QStringLiteral("no_merge_base");
            return res;
        }
        res.anchorCommit = base;
    } else if (scope == QLatin1String("branch-diff")) {
        base = QStringLiteral("main");
        includeWorkTree = false;  // committed-branch comparison only
    } else if (scope.startsWith(QLatin1String("since-tag:"))) {
        base = scope.mid(10);  // strip "since-tag:" (as runAudit's INV-15 isScopeTagSafe check does)
        res.anchorCommit = base;
    } else {
        // Unknown narrowing scope — treat as full scan rather than refuse.
        res.narrowed = false;
        return res;
    }

    // ANTS-5043 — a failed git call returns the same "" as a clean tree, so
    // an unresolvable base (branch-diff's "main" on a master-only repo, a
    // mistyped tag) or a diff/status that fails or times out used to read
    // as "no changes" and skip every tool. Demote to a full scan instead.
    if (!runGitSucceeds(canonProject,
            {QStringLiteral("rev-parse"), QStringLiteral("--verify"),
             QStringLiteral("--quiet"), base + QStringLiteral("^{commit}")})) {
        res.anchorCommit.clear();
        res.demotedReason = QStringLiteral("ref_unresolved");
        return res;
    }

    bool diffOk = false;
    const QString diff = runGit(canonProject,
        {QStringLiteral("diff"), QStringLiteral("--name-only"),
         QStringLiteral("--relative"), diffFilter,   // ANTS-8093
         base + QStringLiteral("..HEAD")}, &diffOk);
    bool statusOk = !includeWorkTree;
    QString prefix;
    const QString status = includeWorkTree
        ? projectStatus(canonProject, &prefix, &statusOk) : QString();
    if (!diffOk || !statusOk) {
        res.anchorCommit.clear();
        res.demotedReason = QStringLiteral("git_failed");
        return res;
    }

    res.files = parseChangedFiles(diff, status, includeWorkTree, prefix);
    res.noChanges = res.files.isEmpty();
    return res;
}

QStringList enumerateSourceFiles(const QString &canonProject, bool *ok) {
    // Impure (shells git) — lives below resolveChangedFiles so the
    // pure-helpers region stays git-free (audit_run_since_last_run INV-9).
    // `git ls-files` returns one project-relative path per line with no
    // leading whitespace, so the trimming runGit is correct here.
    //
    // ANTS-3741 — the pathspec was hardcoded `src/`, so a project that keeps
    // its code anywhere else (DOOM Ants in `linuxdoom-1.10/`, Fin Break flat
    // at the root) enumerated NOTHING. `runAudit` then falls through
    // `perToolPaths[tool] = safe.isEmpty() ? req.paths : safe` to an empty
    // list, so every file-scoped tool reverted to its own whole-tree walk and
    // `changed_files_count` was recorded as 0 — an envelope saying the
    // opposite of what happened, on a run that had in fact scanned everything.
    // It also silently broke the one thing `scope:"full"` was added for
    // (ANTS-2015): giving clazy / clang-tidy real source positionals.
    //
    // Same detection ANTS-1456 already uses for cppcheck's own argv
    // (`srcRoot` in auditrunner.cpp), which this enumerator never got. An
    // empty pathspec means "the whole tracked tree" to git, which is the
    // correct answer for a flat layout; `filterForTool` stays the thing that
    // narrows it by language.
    const bool hasSrcDir =
        QFileInfo(canonProject + QLatin1String("/src")).isDir();
    QStringList args{QStringLiteral("ls-files")};
    if (hasSrcDir) args << QStringLiteral("src/");
    QStringList files = runGit(canonProject, args, ok)
                            .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString &f : files) f = GitWrap::unquotePath(f);
    return files;
}

}  // namespace AuditScope
