#include "planusage.h"

#include "claudecachereport.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>
#include <iterator>
#include <utility>

namespace {
constexpr qint64 kMaxFileBytes = 64 * 1024;
constexpr qint64 kGoodForMs = qint64{24} * 60 * 60 * 1000;
constexpr double kNearlyUsedPercent = 80;
}  // namespace

QString PlanUsage::path() {
    // Beside the add-on's folder, which claudeupdatewrapper.cpp installs.
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
         + QStringLiteral("/ants-terminal/plan-usage.json");
}

std::optional<PlanUsage> PlanUsage::read(const QString &file) {
    PlanUsage usage;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return usage;
    // Dated first: a write during the read then shows as a newer file.
    usage.readMs = QFileInfo(f).lastModified().toMSecsSinceEpoch();
    const QJsonDocument json = QJsonDocument::fromJson(f.read(kMaxFileBytes));
    if (json.isNull()) return std::nullopt;
    const QJsonArray limits = json.object().value(QLatin1String("rateLimits")).toArray();
    for (const auto &[kind, limit] : {std::pair{"five_hour", Limit::FiveHours}, {"seven_day", Limit::Week},
                                      {"spend_limit", Limit::Spend}})
        for (const QJsonValue &value : limits) {
            const QJsonObject o = value.toObject();
            const QJsonValue percent = o.value(QLatin1String("percentUsed"));
            if (o.value(QLatin1String("kind")).toString() != QLatin1String(kind) || !percent.isDouble()) continue;
            const QDateTime resets = QDateTime::fromString(o.value(QLatin1String("resetsAt")).toString(), Qt::ISODate);
            usage.windows.append({limit, std::clamp(percent.toDouble(), 0.0, 999.0),
                                  resets.isValid() ? resets.toMSecsSinceEpoch() : 0});
            break;
        }
    return usage;
}

QList<PlanUsage::Window> PlanUsage::current(qint64 nowMs) const {
    QList<Window> left;
    // The account may have changed since, or have left the plan.
    if (nowMs - readMs > kGoodForMs) return left;
    std::copy_if(windows.begin(), windows.end(), std::back_inserter(left),
                 [nowMs](const Window &w) { return w.resetsMs == 0 || w.resetsMs > nowMs; });
    return left;
}

QString PlanUsage::face(qint64 nowMs) const {
    QStringList parts;
    for (const Window &w : current(nowMs)) {
        const QString text = w.limit == Limit::FiveHours ? QObject::tr("5 h %1%")
                           : w.limit == Limit::Week      ? QObject::tr("week %1%")
                                                         : QObject::tr("spend %1%");
        parts << text.arg(int(w.percentUsed));   // rounded down: 100% means all of it
    }
    return parts.isEmpty() ? QString() : QObject::tr("Plan: %1").arg(parts.join(QStringLiteral(" · ")));
}

QString PlanUsage::tooltip(qint64 nowMs) const {
    using claudecachereport::clockText;
    const QList<Window> left = current(nowMs);
    if (left.isEmpty()) return {};
    QStringList lines{QObject::tr("How much of your Claude plan is used. The limits count every chat on the account."), QString()};
    for (const Window &w : left) {
        const QString text = w.limit == Limit::FiveHours ? QObject::tr("Five-hour limit: %1% used")
                           : w.limit == Limit::Week      ? QObject::tr("Weekly limit: %1% used")
                                                         : QObject::tr("Spending limit: %1% used");
        QString line = text.arg(w.percentUsed);
        if (w.resetsMs) line += QObject::tr(", starts again at %1").arg(clockText(w.resetsMs, nowMs));
        if (w.percentUsed >= 100) line += QObject::tr(". Used up");
        else if (w.percentUsed >= kNearlyUsedPercent) line += QObject::tr(". Nearly used up");
        lines << line + u'.';
    }
    lines << QString() << QObject::tr("These figures last changed at %1.").arg(clockText(readMs, nowMs));
    return lines.join(u'\n');
}
