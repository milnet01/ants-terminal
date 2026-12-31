#pragma once

// version_check (ANTS-5510) — does every file `.claude/bump.json` lists hold the
// version its `version_source` holds, and does a tracked file it does not name
// hold that version too? Contract: tests/features/mcp_version_check/spec.md.
// version_bump (ANTS-1108) changes that version in every listed file. Contract:
// tests/features/mcp_version_bump/spec.md.
// Its own translation unit so a test links it without RemoteControl.

#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <functional>

class QSaveFile;

namespace VersionCheck {

// A recipe's `version_pattern`, compiled the one way every reader uses it: ^ and
// $ match at the start and end of any line.
inline QRegularExpression versionRegex(const QString &pattern) {
    return QRegularExpression(pattern, QRegularExpression::MultilineOption);
}

// `root` is the canonical project root. `trackedFiles` are project-relative. Its
// emptiness means the file list could not be had: the unlisted scan is then named
// in `skipped` rather than read as clean.
QJsonObject run(const QString &root, const QStringList &trackedFiles);

// Changes the version to `newVersion` in every file the recipe lists, or in
// none. `dryRun` writes nothing. The recipe's todos and post_check are
// returned, never run. `commit` puts one written file in its place; only a
// test passes one, to make that step fail part way.
using CommitFn = std::function<bool(QSaveFile &)>;
QJsonObject bump(const QString &root, const QString &newVersion, bool dryRun, const CommitFn &commit = {});

}  // namespace VersionCheck
