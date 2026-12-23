// ANTS-8008 — run git in a repository nobody has vouched for.
//
// A repository's own .git/config can name programs, and git runs them while
// only reading: a file monitor, content filters, diff drivers, a signature
// checker, hooks. The terminal runs git in every directory a tab enters, so
// HostExec::start passes each git launch through here first. The user's global
// filters (git-lfs) keep working.
//
// Contract: tests/features/git_config_safety/spec.md.

#ifndef ANTS_GITSAFETY_H
#define ANTS_GITSAFETY_H

#include <QString>
#include <QStringList>

#include <algorithm>

namespace GitSafety {

// git's repository-local variables (`git rev-parse --local-env-vars`): each
// makes git read something other than the working directory's repository.
inline const QStringList &repositoryEnvVars() {
    static const QStringList vars{
        QStringLiteral("GIT_ALTERNATE_OBJECT_DIRECTORIES"), QStringLiteral("GIT_CONFIG"),
        QStringLiteral("GIT_CONFIG_PARAMETERS"), QStringLiteral("GIT_CONFIG_COUNT"),
        QStringLiteral("GIT_OBJECT_DIRECTORY"), QStringLiteral("GIT_DIR"),
        QStringLiteral("GIT_WORK_TREE"), QStringLiteral("GIT_IMPLICIT_WORK_TREE"),
        QStringLiteral("GIT_GRAFT_FILE"), QStringLiteral("GIT_INDEX_FILE"),
        QStringLiteral("GIT_NO_REPLACE_OBJECTS"), QStringLiteral("GIT_REPLACE_REF_BASE"),
        QStringLiteral("GIT_PREFIX"), QStringLiteral("GIT_SHALLOW_FILE"),
        QStringLiteral("GIT_COMMON_DIR")};
    return vars;
}

// The index of the subcommand in `args`, after git's own options; -1 when
// there is none.
inline qsizetype subcommandIndex(const QStringList &args) {
    static const QStringList takesValue{
        QStringLiteral("-C"), QStringLiteral("-c"), QStringLiteral("--git-dir"),
        QStringLiteral("--work-tree"), QStringLiteral("--namespace"),
        QStringLiteral("--exec-path"), QStringLiteral("--config-env")};
    for (qsizetype i = 0; i < args.size(); ++i) {
        if (!args.at(i).startsWith(QLatin1Char('-'))) return i;
        if (takesValue.contains(args.at(i))) ++i;
    }
    return -1;
}

inline QString subcommand(const QStringList &args) {
    return args.value(subcommandIndex(args));
}

// `args` with the switches that keep a diff from running the repository's
// diff drivers. No setting turns those off: git fails on an empty one. A
// submodule has its own config, so its working tree is not looked into.
inline QStringList safeArgs(const QStringList &args) {
    static const QStringList drawsDiff{
        QStringLiteral("diff"), QStringLiteral("log"), QStringLiteral("show"),
        QStringLiteral("diff-tree"), QStringLiteral("diff-index"),
        QStringLiteral("diff-files")};
    const QString cmd = subcommand(args);
    QStringList add;
    if (drawsDiff.contains(cmd))
        add << QStringLiteral("--no-ext-diff") << QStringLiteral("--no-textconv");
    if (cmd == QLatin1String("blame")) add << QStringLiteral("--no-textconv");
    if (drawsDiff.contains(cmd) || cmd == QLatin1String("status"))
        add << QStringLiteral("--ignore-submodules=dirty");
    QStringList out = args;
    // Right after the subcommand, so a switch the caller passed wins.
    for (qsizetype at = subcommandIndex(args) + 1; const QString &a : add)
        out.insert(at++, a);
    return out;
}

// The shell script that runs `git "$@"` with every other program the
// repository can name switched off. Settings go in the environment, which
// beats the repository's config and reaches a git started in a submodule.
// Filters and configured hooks have no single switch, so the script asks git
// which ones the repository defines. When it cannot tell, it ends as that
// lookup did, and git does not run. The user's global ones stay.
//
// A script and not code here: the lookup then runs in the launched process,
// so no caller waits for it, and a name keeps its exact bytes.
//
// `args` is what follows as "$@"; git's own options at its front, such as
// `-C`, go to the lookup too, so it asks the same repository.
inline QString guardScript(const QStringList &args) {
    QString settings = QStringLiteral(
        "core.fsmonitor=false log.showSignature=false "
        "diff.submodule=short status.submoduleSummary=false");
    // rev-parse runs no hook, and `--git-path hooks` must name the real folder.
    if (subcommand(args) != QLatin1String("rev-parse"))
        settings += QStringLiteral(" core.hooksPath=/dev/null");
    return QStringLiteral(R"sh(n=${GIT_CONFIG_COUNT:-0}
off() {
    export "GIT_CONFIG_KEY_$n=$1" "GIT_CONFIG_VALUE_$n=$2"
    n=$((n + 1))
}
for s in %1; do off "${s%%=*}" "${s#*=}"; done
# HostExec::hostStartFailed reads this as the host having no git.
command -v git >/dev/null || { echo 'Portal call failed: Failed to start command: git' >&2; exit 1; }
lookup() {
    all=$# i=0
    for a in "$@"; do
        [ $i -lt %2 ] && set -- "$@" "$a"
        i=$((i + 1))
    done
    shift $all
    LC_ALL=C git "$@" config --show-scope --name-only --get-regexp \
        '^(filter|hook)\..*\.(clean|smudge|process|command|event)$' </dev/null
}
names=$(lookup "$@")
rc=$?
[ $rc -gt 128 ] && kill -$((rc - 128)) $$   # it crashed, so this has too
[ $rc -le 1 ] || exit $rc
while IFS='	' read -r scope key; do
    case $scope in local|worktree) ;; *) continue ;; esac
    case $key in
    filter.*) off "$key" ''; off "${key%.*}.required" false ;;
    hook.*) off "${key%.*}.enabled" false ;;
    esac
done <<END
$names
END
# A partial clone fetches a missing object through a command the repository
# names. Only newer git has the first switch; the second allows no transport.
export GIT_CONFIG_COUNT=$n GIT_NO_LAZY_FETCH=1 GIT_ALLOW_PROTOCOL=none
exec git "$@")sh").arg(settings).arg(std::max<qsizetype>(subcommandIndex(args), 0));
}

}  // namespace GitSafety

#endif
