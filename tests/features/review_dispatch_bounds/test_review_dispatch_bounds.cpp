// Review dispatcher reply deadline and size cap — see spec.md. ANTS-5101.

#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>

#include "../../_support/srcgrep.h"

#include <string>

namespace {

QString dispatcherSource() {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/indiereviewdispatcher.cpp"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromStdString(
        ants_test::stripComments(f.readAll().toStdString()));
}

// From `anchor` up to the next `end`, or empty.
QString region(const QString &s, const char *anchor, const char *end) {
    const int from = s.indexOf(QString::fromLatin1(anchor));
    if (from < 0) return QString();
    const int to = s.indexOf(QString::fromLatin1(end), from);
    return to < 0 ? QString() : s.mid(from, to - from);
}

}  // namespace

// INV-1
TEST(ReviewDispatchBounds, LaneHasWallClockDeadline) {
    const QString s = dispatcherSource();
    ASSERT_FALSE(s.isEmpty());
    EXPECT_TRUE(s.contains(QStringLiteral("QTimer::singleShot(req.perLaneTimeoutMs, reply,")))
        << "only the transfer (inactivity) timeout bounds a lane";
    EXPECT_TRUE(region(s, "QTimer::singleShot(req.perLaneTimeoutMs, reply,", "});")
                    .contains(QStringLiteral("reply->abort()")))
        << "the deadline fires but does not abort the lane";
}

// INV-2
TEST(ReviewDispatchBounds, ReplyIsCapped) {
    const QString s = dispatcherSource();
    ASSERT_FALSE(s.isEmpty());
    EXPECT_TRUE(s.contains(QStringLiteral("received > LlmClient::kMaxBytes")))
        << "an LLM reply is read whole with no size cap";
    EXPECT_TRUE(region(s, "received > LlmClient::kMaxBytes", "}")
                    .contains(QStringLiteral("reply->abort()")))
        << "an over-size reply is marked but not cut off";
    EXPECT_TRUE(s.contains(QStringLiteral("reply->property(\"antsTooLarge\")")));
}
