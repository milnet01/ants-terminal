#include "worktreesession.h"

#include "gitrepo.h"
#include "gitwrap.h"

#include <QSet>

namespace WorktreeSession {
namespace {

constexpr int kOperationMs = 5 * 60 * 1000;

GitWrap::Result run(const QString &dir, const QStringList &args) {
    return GitWrap::runWithin(dir, args, GitWrap::kStdoutCapBytes, kOperationMs, false);
}

bool ok(const GitWrap::Result &r) {
    return r.started && !r.crashed && !r.timedOut && r.exitCode == 0;
}

QString reason(const GitWrap::Result &r) {
    if (r.stdoutTruncated) return "Git listed too many files to check safely.";
    const QString said = QString::fromUtf8(r.stderrTail.isEmpty() ? r.stdoutBytes : r.stderrTail).trimmed();
    return said.isEmpty() ? "Git " + GitWrap::failureReason(r) : said.left(500);
}

QString ref(const QString &branch) {
    return "refs/heads/" + branch;
}

QString key(const QString &branch) {
    return "branch." + branch + ".ants-base";
}

QString currentBranch(const QString &dir) {
    const auto r = GitWrap::run(dir, {"symbolic-ref", "--quiet", "HEAD"});
    if (!ok(r) || !r.stdoutBytes.startsWith("refs/heads/")) return {};
    return QString::fromUtf8(r.stdoutBytes.mid(11).chopped(1));
}

bool occupied(const QString &path) {
    const QFileInfo info(path);
    return info.exists() || info.isSymLink();
}

QStringList statusArgs() {
    return {"status", "--porcelain=v1", "-z", "--untracked-files=all"};
}

QString changed(const State &shown, const State &now) {
    if (!now.error.isEmpty()) return now.error;
    if (shown.root != now.root || shown.mainRoot != now.mainRoot
        || shown.branch != now.branch || shown.base != now.base)
        return "The branch changed. Open Finish This Branch again.";
    if (now.changes) return "Save all changes in a commit first.";
    return {};
}

}  // namespace

QString folderFor(const Start &plan, QString branch) {
    return plan.mainRoot + ".worktrees/" + branch.replace('/', '-');
}

Start prepare(const QString &folder) {
    Start plan;
    plan.root = GitRepo::rootOf(QFileInfo(folder).canonicalFilePath());
    if (plan.root.isEmpty()) {
        plan.error = "This folder isn't in a Git project.";
        return plan;
    }
    plan.mainRoot = GitRepo::linkedMainCheckout(plan.root);
    if (plan.mainRoot.isEmpty()) plan.mainRoot = plan.root;
    plan.base = currentBranch(plan.root);
    if (plan.base.isEmpty()) {
        plan.error = "Switch to a branch first.";
        return plan;
    }
    if (!ok(GitWrap::run(plan.root, {"rev-parse", "--verify", "HEAD"}))) {
        plan.error = "This project has no commits yet. Make a commit first.";
        return plan;
    }
    const auto status = run(plan.root, statusArgs());
    const auto names = GitWrap::run(plan.root, {"for-each-ref", "--format=%(refname)", "refs/heads/claude"});
    if (!ok(status) || !ok(names) || names.stdoutTruncated) {
        plan.error = reason(!ok(status) ? status : names);
        return plan;
    }
    plan.dirty = !status.stdoutBytes.isEmpty();
    const auto lines = names.stdoutBytes.split('\n');
    const QSet<QByteArray> taken(lines.cbegin(), lines.cend());
    constexpr int kMaxSuggestions = 100000;
    for (int n = 1; n <= kMaxSuggestions; ++n) {
        plan.suggestion = "claude/" + QString::number(n);
        if (!taken.contains(ref(plan.suggestion).toUtf8()) && !occupied(folderFor(plan, plan.suggestion)))
            return plan;
    }
    plan.suggestion.clear();
    return plan;
}

QString problem(const Start &plan, const QString &branch) {
    if (!plan.error.isEmpty()) return plan.error;
    if (branch.isEmpty()) return "Enter a branch name.";
    if (branch.startsWith('-') || branch.contains(QChar::Null)) return "Choose another branch name.";
    const auto check = GitWrap::run(plan.root, {"check-ref-format", "--branch", branch});
    // Git expands previous-checkout shorthand. Only accept the name as typed.
    if (!ok(check) || check.stdoutBytes != branch.toUtf8() + '\n')
        return "Git can't use this branch name.";
    const auto existing = GitWrap::run(plan.root, {"show-ref", "--verify", "--quiet", ref(branch)});
    if (ok(existing)) return "This branch already exists.";
    if (existing.exitCode != 1 || existing.crashed || existing.timedOut) return reason(existing);
    if (QFileInfo(plan.mainRoot + ".worktrees").isSymLink())
        return "The folder for new branches is a link. Choose another project.";
    if (occupied(folderFor(plan, branch))) return "This folder already exists.";
    return {};
}

QString create(const Start &plan, const QString &branch) {
    if (const auto error = problem(plan, branch); !error.isEmpty()) return error;
    if (currentBranch(plan.root) != plan.base) return "The branch changed. Start again.";
    QString start = "HEAD";
    if (plan.root != plan.mainRoot) {
        const auto head = GitWrap::run(plan.root, {"rev-parse", "--verify", "HEAD"});
        if (!ok(head)) return reason(head);
        start = QString::fromLatin1(head.stdoutBytes.trimmed());
    }
    const auto added = run(plan.mainRoot, {"worktree", "add", "-b", branch, "--", folderFor(plan, branch), start});
    if (!ok(added)) return reason(added);
    const auto saved = GitWrap::run(plan.mainRoot, {"config", "--local", key(branch), plan.base});
    return ok(saved) ? QString() : "The folder was created but Git couldn't save its starting branch. " + reason(saved);
}

State inspect(const QString &folder) {
    State s;
    s.root = GitRepo::rootOf(QFileInfo(folder).canonicalFilePath());
    s.mainRoot = GitRepo::linkedMainCheckout(s.root);
    s.error = "This isn't a branch folder Ants made.";
    if (s.mainRoot.isEmpty()) return s;
    s.branch = currentBranch(s.root);
    if (s.branch.isEmpty() || s.branch.startsWith('-')) return s;
    const auto marker = GitWrap::run(s.mainRoot, {"config", "--local", "--get", key(s.branch)});
    if (!ok(marker) || marker.stdoutTruncated || marker.stdoutBytes.isEmpty()) return s;
    s.base = QString::fromUtf8(marker.stdoutBytes.chopped(1));
    if (s.base == s.branch || !ok(GitWrap::run(s.root, {"check-ref-format", ref(s.base)}))) return s;

    const auto list = GitWrap::run(s.mainRoot, {"worktree", "list", "--porcelain", "-z"});
    if (!ok(list) || list.stdoutTruncated) {
        s.error = reason(list);
        return s;
    }
    QString path;
    bool found = false;
    for (const auto &field : list.stdoutBytes.split('\0')) {
        if (field.startsWith("worktree ")) path = QFileInfo(QString::fromUtf8(field.mid(9))).canonicalFilePath();
        if (field == "branch " + ref(s.base).toUtf8()) s.baseRoot = path;
        if (path != s.root) continue;
        if (field == "branch " + ref(s.branch).toUtf8()) found = true;
        if (field.startsWith("locked")) s.locked = true;
    }
    if (!found) return s;
    const auto count = GitWrap::run(s.root, {"rev-list", "--count", ref(s.base) + "..HEAD", "--"});
    if (ok(count)) {
        s.ahead = count.stdoutBytes.trimmed().toInt();
    } else {
        const auto base = GitWrap::run(s.root, {"show-ref", "--verify", "--quiet", ref(s.base)});
        if (base.exitCode != 1 || base.crashed || base.timedOut) {
            s.error = reason(count);
            return s;
        }
        s.ahead = -1;
    }
    const auto status = run(s.root, statusArgs() << "--ignored");
    if (!ok(status) || status.stdoutTruncated) {
        s.error = reason(status);
        return s;
    }
    QSet<QString> ignored;
    const auto files = status.stdoutBytes.split('\0');
    for (qsizetype i = 0; i < files.size(); ++i) {
        const auto &line = files.at(i);
        if (line.isEmpty()) continue;
        if (line.startsWith("!! ")) {
            s.ignoredPaths += line + '\0';
            ignored.insert(QString::fromUtf8(line.mid(3)).section('/', 0, 0));
        } else {
            ++s.changes;
            if (line.left(2).contains('R') || line.left(2).contains('C')) ++i;
        }
    }
    s.ignored = ignored.values();
    s.ignored.sort();
    s.error.clear();
    return s;
}

QString merge(const State &shown) {
    const State now = inspect(shown.root);
    if (const auto error = changed(shown, now); !error.isEmpty()) return error;
    const QString dir = now.baseRoot;
    if (now.ahead < 0) return "Branch " + now.base + " no longer exists.";
    if (dir.isEmpty() || currentBranch(dir) != now.base)
        return "Open branch " + now.base + " in a folder first.";
    const auto status = run(dir, {"status", "--porcelain=v1", "-z", "--untracked-files=no"});
    if (!ok(status)) return reason(status);
    if (!status.stdoutBytes.isEmpty()) return "Save the changes on " + now.base + " in a commit first.";
    const QString merging = GitRepo::gitDirOf(dir + "/.git") + "/MERGE_HEAD";
    if (occupied(merging)) return "Finish the other merge first.";
    // An ignored file in the receiving folder may be the user's only copy.
    const auto result = run(dir, {"merge", "--no-edit", "--no-autostash", "--no-overwrite-ignore", "--", ref(now.branch)});
    if (ok(result)) return {};
    QString error = reason(result);
    if (occupied(merging)) {
        const auto abort = run(dir, {"merge", "--abort"});
        if (!ok(abort)) error += "\nCouldn't undo the merge. " + reason(abort);
    }
    return error;
}

bool inUse(const State &state, const QStringList &shells) {
    for (const auto &dir : shells)
        if (GitRepo::worktreeHolding(dir, state.mainRoot) == state.root) return true;
    return false;
}

Removal removeFolder(const State &shown, const QStringList &shells, bool confirmed) {
    const State now = inspect(shown.root);
    if (const auto error = changed(shown, now); !error.isEmpty()) return {error};
    if (now.locked) return {"Unlock this folder first."};
    if (inUse(now, shells)) return {"Close the tabs and panes using this folder first."};

    // The index lists every tracked path, even in a clean checkout.
    constexpr int kIndexBytes = 32 * 1024 * 1024;
    const auto files = GitWrap::runWithin(now.root, {"ls-files", "--stage", "-z"}, kIndexBytes, kOperationMs, false);
    if (!ok(files) || files.stdoutTruncated) return {reason(files)};
    for (const auto &line : files.stdoutBytes.split('\0')) {
        if (!line.startsWith("160000 ")) continue;
        const auto path = QString::fromUtf8(line.mid(line.indexOf('\t') + 1));
        if (occupied(now.root + "/" + path + "/.git"))
            return {"This folder contains another Git project. Keep the folder."};
    }
    if (!now.ignored.isEmpty() && (!confirmed || now.ignoredPaths != shown.ignoredPaths))
        return {{}, {}, true};

    const auto removed = run(now.mainRoot, {"worktree", "remove", "--", now.root});
    if (!ok(removed)) return {reason(removed)};
    const auto ancestor = GitWrap::run(now.mainRoot, {"merge-base", "--is-ancestor", ref(now.branch), ref(now.base)});
    const QString dir = now.baseRoot.isEmpty() ? now.mainRoot : now.baseRoot;
    // Git removes the branch’s local settings together with the branch.
    if (ok(ancestor) && ok(GitWrap::run(dir, {"branch", "-d", "--", now.branch})))
        return {{}, "Folder and branch removed.", false, true};
    return {{}, "The work is kept on branch " + now.branch + ".", false, true};
}

}  // namespace WorktreeSession
