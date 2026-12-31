// The comments a user puts on lines in Review Changes, and the one message that
// gives them all to Claude.

#pragma once

#include <QStringList>

#include <functional>
#include <optional>

namespace diffcomments {

struct Line {
    QString path;
    qint64 number;
    bool removed;
    QString code;
};

struct Comment {
    Line line;
    QString text;
};

// Resolves a zero-based display line. Removed lines use the old file and number.
std::optional<Line> lineAt(const QStringList &lines, qsizetype index);

// Formats comments in the order they were added. `clean` takes secrets and
// control characters out of each file name, comment and whole line of code: a
// quote cut first could keep a part of a secret that no longer looks like one.
QString message(const QList<Comment> &comments,
                const std::function<QString(const QString &)> &clean);

}  // namespace diffcomments
