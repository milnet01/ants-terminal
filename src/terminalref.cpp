// ANTS-7882 — see terminalref.h.

#include "terminalref.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

namespace terminalref {

std::optional<Reference> referenceAt(const QString &line, qsizetype at) {
    // A `-`, `.` or `/` beside it makes it part of a longer word: a UUID, a
    // file name, a branch. A hash needs a digit, so "defaced" is not one.
    static const QRegularExpression re(QStringLiteral(
        "(?<![\\w/-])(?<!\\w\\.)(?:((?=[a-f]*[0-9])[0-9a-f]{7,40})|([A-Z][A-Z0-9]{1,9}-[0-9]{1,6}))(?![\\w/-]|\\.\\w)"));
    auto it = re.globalMatch(line);
    while (it.hasNext()) {
        const auto m = it.next();
        if (at < m.capturedStart()) break;
        if (at >= m.capturedEnd()) continue;
        return Reference{m.capturedStart(1) >= 0 ? Reference::Kind::Commit : Reference::Kind::RoadmapItem,
                         m.captured()};
    }
    return std::nullopt;
}

bool roadmapHasItem(const QString &roadmapPath, const QString &archiveDir, const QString &id) {
    const QByteArray needle = '[' + id.toUtf8() + ']';
    QStringList files{roadmapPath};
    if (!archiveDir.isEmpty()) {
        const QFileInfoList old =
            QDir(archiveDir).entryInfoList({QStringLiteral("*.md")}, QDir::Files);
        for (const QFileInfo &fi : old) files << fi.absoluteFilePath();
    }
    for (const QString &path : std::as_const(files)) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        while (!f.atEnd()) {
            // An item's own line: `- <status> [ID] headline`.
            const QByteArray line = f.readLine().trimmed();
            if (!line.startsWith("- ")) continue;
            const qsizetype found = line.indexOf(needle);
            if (found >= 0 && line.indexOf('[') == found) return true;
        }
    }
    return false;
}

}  // namespace terminalref
