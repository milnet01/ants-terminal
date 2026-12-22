// reviewwip — the Review Changes "Work in progress" lines (ANTS-6806).
//
// Names uncommitted work the way its commit will be named: one
// "<ID>: <summary>" line per roadmap id the diff adds. The summary is the
// CHANGELOG bullet the diff adds citing that id, else the id's roadmap
// headline. Qt6::Core only, so it is testable without the dialog.
#pragma once

#include <QHash>
#include <QString>
#include <QStringList>

namespace reviewwip {

// `diff` is `git diff --patch HEAD` output. Only added lines count: an id in
// a removed or context line is not this work. Only ids `headlineById` holds
// count, so a token shaped like an id ("UTF-8") is not one. Each id once, in
// the order the diff first adds it.
QStringList lines(const QString &diff,
                  const QHash<QString, QString> &headlineById);

// A roadmap file's id -> headline map, with the size and mtime it was read at.
struct Headlines {
    QString path;
    qint64 size = -1;
    qint64 mtimeMs = 0;
    QHash<QString, QString> byId;

    // True while the file at `roadmapPath` is the one `byId` was read from.
    bool isCurrentFor(const QString &roadmapPath) const;
};

// Reads and parses the roadmap at `roadmapPath`; `byId` is empty when the file
// is absent or unreadable. Slow on a large roadmap (ANTS-7956); safe on any
// thread.
Headlines readHeadlines(const QString &roadmapPath);

}  // namespace reviewwip
