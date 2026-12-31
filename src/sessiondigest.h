// Sums up what the last Claude session in a project was doing.

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QFileInfo>
#include <QStringList>

namespace SessionDigest {

struct Facts {
    QString session, started, ended, branch;
    QString prompt, reply;
    QStringList todo, files, ids, commits;
    qsizetype fileCount = 0;
    QJsonArray failures;
    bool interrupted = false;

    // The compact byte budget includes the record notice and any selection rule.
    QJsonObject json(const QString &pickedBy = {}) const;
};

// One main transcript, newest entries first. An unreadable file gives no session.
Facts read(const QString &path, const QString &root);

// Main transcripts in this project's own folder, newest first.
QFileInfoList sessions(const QString &folder, const QString &root);

// The optional session_orient block. The clock and projects folders are caller-supplied.
QJsonObject previous(const QStringList &projectsDirs, const QString &root, qint64 nowMs);

}  // namespace SessionDigest
