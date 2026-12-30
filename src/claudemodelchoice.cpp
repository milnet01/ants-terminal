#include "claudemodelchoice.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QLocale>
#include <QStringList>

#include <algorithm>

namespace {
QString tr(const char *text) {
    return QCoreApplication::translate("ClaudeChoice", text);
}
}  // namespace

QString ClaudeChoice::text() const {
    QStringList parts;
    // "opus" reads as a name; a full id stays as it is.
    const bool name = std::ranges::all_of(model, [](QChar c) { return c.isLetter(); });
    if (!model.isEmpty()) parts << (name ? model.left(1).toUpper() + model.mid(1) : model);
    if (!effort.isEmpty()) parts << tr("%1 thinking").arg(effort);
    return parts.join(QStringLiteral(", "));
}

QString ClaudeOverride::endText() const {
    if (untilSecs == 0) return tr("until switched off");
    const QDateTime end = QDateTime::fromSecsSinceEpoch(untilSecs);
    const QString time = QLocale().toString(end.time(), QLocale::ShortFormat);
    return end.date() == QDate::currentDate()
        ? tr("until %1").arg(time)
        : tr("until %1 %2").arg(QLocale().dayName(end.date().dayOfWeek(), QLocale::ShortFormat), time);
}
