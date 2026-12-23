#include "colonyspawn.h"

#include "colonyqueue.h"   // requireQueued
#include "gitrepo.h"
#include "mcprefusal.h"
#include "roadmapstore.h"
#include "shellutils.h"

#include <QDir>
#include <QFileInfo>
#include <QSet>

#include <algorithm>
#include <utility>

namespace ColonySpawn {
namespace {

QJsonObject refuse(const char *code, const QString &message) {
    return mcp::refusal(QLatin1String(code), QStringLiteral("colony_spawn: ") + message);
}

// The canonical root of the linked worktree of `mainRoot` that holds `folder`;
// empty when there is none. A repository inside the worktree, a submodule say,
// is walked out of.
QString worktreeHolding(const QString &folder, const QString &mainRoot) {
    if (mainRoot.isEmpty())
        return {};
    for (QString root = GitRepo::rootOf(folder); !root.isEmpty();) {
        if (GitRepo::linkedMainCheckout(root) == mainRoot)
            return QFileInfo(root).canonicalFilePath();
        QDir above(root);
        root = above.cdUp() ? GitRepo::rootOf(above.path()) : QString();
    }
    return {};
}

QJsonObject workerLimit(const Facts &facts, qsizetype open) {
    QJsonObject r = refuse("worker_limit", facts.maxWorkers == 0
        ? QStringLiteral("colony_max_workers is 0, so no worker may be started")
        : QStringLiteral("%1 worktrees of this project already hold a shell, and "
                         "colony_max_workers is %2").arg(open).arg(facts.maxWorkers));
    r[QStringLiteral("limit")] = facts.maxWorkers;
    r[QStringLiteral("open")]  = int(open);
    return r;
}

// Whether every shell in quotesLikePosix(), and the line editor in front of it,
// takes `text` as it stands inside single quotes. A control character edits the
// line; so does a byte over 0x7F where the shell runs in a C locale. A backslash
// ends the quote in fish, which a bash or zsh startup file may hand over to.
bool typesSafely(const QString &text) {
    return std::all_of(text.cbegin(), text.cend(), [](QChar c) {
        return c >= QLatin1Char(' ') && c <= QLatin1Char('~') && c != QLatin1Char('\\');
    });
}

}  // namespace

Plan plan(const RoadmapStore &store, qint64 projectId, const Request &request,
          const Facts &facts) {
    Plan p;
    const auto refused = [&p](QJsonObject refusal) {
        p.refusal = std::move(refusal);
        return p;
    };

    QSet<QString> open;
    for (const QString &folder : facts.shellCwds)
        if (const QString wt = worktreeHolding(folder, facts.mainRoot); !wt.isEmpty())
            open.insert(wt);
    if (facts.maxWorkers == 0)   // the verb is turned off, whatever was asked
        return refused(workerLimit(facts, open.size()));

    if (!quotesLikePosix(facts.shell))
        return refused(refuse("unsupported_shell",
                              QStringLiteral("the tab shell \"%1\" is not bash, zsh, sh, dash, "
                                             "ksh, mksh or fish").arg(facts.shell)));
    if (request.prompt.isEmpty())
        return refused(refuse("bad_args", QStringLiteral("\"prompt\" is empty")));

    if (hasControlChar(request.cwd) || request.cwd.contains(QLatin1Char('\\')))
        return refused(refuse("bad_cwd",
                              QStringLiteral("cwd contains control or backslash characters")));
    // A relative path would be read against the terminal's folder, not the caller's.
    const QString cwd = QFileInfo(request.cwd).isAbsolute()
        ? QFileInfo(request.cwd).canonicalFilePath() : QString();
    if (cwd.isEmpty() || worktreeHolding(cwd, facts.mainRoot) != cwd)
        return refused(refuse("not_a_worktree",
                              QStringLiteral("\"%1\" is not the root of a git worktree of %2")
                                  .arg(request.cwd, facts.mainRoot)));

    if (QJsonObject bad = ColonyQueue::requireQueued(store, projectId, request.id, &p.id);
        !bad.isEmpty())
        return refused(std::move(bad));

    if (open.contains(cwd))
        return refused(refuse("worktree_busy",
                              QStringLiteral("a tab already has a shell in %1; two workers there "
                                             "would be one owner to the queue").arg(cwd)));
    if (open.size() >= facts.maxWorkers)
        return refused(workerLimit(facts, open.size()));

    // The fixed opening keeps the prompt from being read as a flag, a
    // subcommand or a slash command.
    const QString text = QStringLiteral("Colony task %1: ").arg(p.id) + request.prompt;
    if (!typesSafely(text))
        return refused(refuse("bad_args",
                              QStringLiteral("the prompt must be one line of printable ASCII with "
                                             "no backslash. Put anything else in a file it names")));
    const QString line = QStringLiteral("claude ") + singleQuote(text) + QLatin1Char('\n');
    if (const qsizetype bytes = line.toUtf8().size(); bytes > kLineMaxBytes)
        return refused(refuse("bad_args",
                              QStringLiteral("the line to type is %1 bytes, over %2. Put the "
                                             "instructions in a file the prompt names")
                                  .arg(bytes).arg(kLineMaxBytes)));
    p.cwd = cwd;
    p.command = line;
    return p;
}

}  // namespace ColonySpawn
