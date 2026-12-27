// Where Claude Code keeps the transcripts of a session's helper agents:
// <session>/subagents/agent-<id>.jsonl beside <session>.jsonl, each with an
// agent-<id>.meta.json saying what it was started to do.

#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace claudehelperfiles {

// The folder of `session`'s helpers, which need not exist.
inline QString folderOf(const QFileInfo &session) {
    return session.dir().filePath(session.completeBaseName() + QStringLiteral("/subagents"));
}

inline QFileInfoList transcriptsIn(const QString &folder) {
    return QDir(folder).entryInfoList({QStringLiteral("agent-*.jsonl")}, QDir::Files);
}

// Empty when the helper has no readable meta file.
inline QJsonObject metaOf(const QFileInfo &transcript) {
    QFile f(transcript.dir().filePath(transcript.completeBaseName() + QStringLiteral(".meta.json")));
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                       : QJsonObject();
}

}  // namespace claudehelperfiles
