// The GitHub owner/name a checkout's remotes point at, read from .git/config
// without running git. Used by the status bar's repo visibility
// (mainwindow_repo.cpp), by session_message op:"projects" (ANTS-6720,
// ANTS-6726) and, for githubSlugOf, by ci_report (ANTS-7278).
#pragma once

#include <QFile>
#include <QPair>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

namespace GitOrigin {

// "owner/repo" for a GitHub remote url; empty otherwise. It reads the URL
// form (`https://`, `http://`, `ssh://` or `git://`, with an optional
// user or token before github.com and port after it) and the scp form
// (`git@github.com:owner/repo`), each with or without `.git` and a trailing
// "/". The one GitHub address reader: the status bar, session_message and
// ci_report use it.
inline QString githubSlugOf(const QString &url) {
    static const QRegularExpression re(QStringLiteral(
        "^(?:(?:https?|ssh|git)://(?:[^@/]*@)?github\\.com(?::\\d+)?/|[\\w.-]+@github\\.com:)"
        "([\\w.-]+/[\\w.-]+?)(?:\\.git)?/?$"));
    const QRegularExpressionMatch m = re.match(url);
    return m.hasMatch() ? m.captured(1) : QString();
}

// One `key = value` line of a git config file, under a `[kind "name"]`
// header. `section` numbers the file's headers from 1, so two entries share it
// only when they sit under the same header.
struct ConfigEntry {
    int section = 0;
    QString kind, name, key, value;
};

// Every entry of the git config file at `path` under a header with a quoted
// name (`[remote "origin"]`, `[branch "main"]`), in file order. Empty when
// the file cannot be read. The one .git/config reader: remoteUrls below and
// ci_report's remote scan (ANTS-7904).
inline QVector<ConfigEntry> namedSectionEntries(const QString &path) {
    QVector<ConfigEntry> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;
    static const QRegularExpression header(QStringLiteral("^\\[([\\w.-]+) \"(.*)\"\\]$"));
    int section = 0;
    QString kind, name;   // empty outside a named section
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.startsWith(QLatin1Char('['))) {
            const QRegularExpressionMatch m = header.match(line);
            ++section;
            kind = m.hasMatch() ? m.captured(1) : QString();
            name = m.hasMatch() ? m.captured(2) : QString();
            continue;
        }
        if (kind.isEmpty() || line.isEmpty() || line.startsWith(QLatin1Char('#'))
            || line.startsWith(QLatin1Char(';')))
            continue;
        const int eq = line.indexOf(QLatin1Char('='));
        out.append({section, kind, name, (eq < 0 ? line : line.left(eq)).trimmed(),
                    eq < 0 ? QString() : line.mid(eq + 1).trimmed()});
    }
    return out;
}

// Every `[remote "<name>"] url = ...` in `<repoRoot>/.git/config`, in file
// order, as {name, url}. Empty where .git is not a directory (a worktree's
// .git file is not followed) or has no config.
inline QVector<QPair<QString, QString>> remoteUrls(const QString &repoRoot) {
    QVector<QPair<QString, QString>> out;
    for (const ConfigEntry &e : namedSectionEntries(repoRoot + QStringLiteral("/.git/config")))
        if (e.kind == QLatin1String("remote") && e.key == QLatin1String("url"))
            out.append({e.name, e.value});
    return out;
}

// The `origin` remote's GitHub owner/name; empty for a non-GitHub or missing
// origin.
inline QString githubRepo(const QString &repoRoot) {
    for (const auto &[name, url] : remoteUrls(repoRoot))
        if (name == QStringLiteral("origin")) return githubSlugOf(url);
    return {};
}

// Every GitHub remote's owner/name: origin's first, then the rest in file
// order, each once. A fork whose origin is the upstream lists both.
inline QStringList githubRepos(const QString &repoRoot) {
    QStringList out;
    if (const QString origin = githubRepo(repoRoot); !origin.isEmpty())
        out.append(origin);
    for (const auto &[name, url] : remoteUrls(repoRoot)) {
        const QString slug = githubSlugOf(url);
        if (!slug.isEmpty() && !out.contains(slug)) out.append(slug);
    }
    return out;
}

}  // namespace GitOrigin
