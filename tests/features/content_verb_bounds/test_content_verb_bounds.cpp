// Content verb argument bounds — see spec.md. ANTS-5098.

#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

namespace {

QString source(const char *rel) {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/") + QString::fromUtf8(rel));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

}  // namespace

// INV-1
TEST(ContentVerbBounds, InboxPageIsBounded) {
    const QString s = source("remotecontrol_session_message.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_TRUE(s.contains(QStringLiteral("const int limit = RoadmapStore::inboxPageLimit(")))
        << "the inbox limit bypasses the page ceiling, so a limit of 0 or less "
           "can return the whole mailbox";
    EXPECT_TRUE(s.contains(QStringLiteral("const int offset = qMax(0,")));
}

// INV-2
TEST(ContentVerbBounds, MessageIdIsRangeChecked) {
    const QString s = source("remotecontrol_session_message.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_FALSE(s.contains(QStringLiteral(
        "qint64(req.value(QStringLiteral(\"message_id\")).toDouble())")))
        << "message_id is cast from a double with no range check";
    EXPECT_TRUE(s.contains(QStringLiteral("must be a \"\n")))
        << "no refusal for an out-of-range message_id";

    // One reader of the argument, whatever a cast elsewhere would be spelled,
    // and that reader range-checks before it converts.
    const std::string code = ants_test::stripComments(s.toStdString());
    EXPECT_EQ(ants_test::countOccurrences(
                  code, "req.value(QStringLiteral(\"message_id\"))"), 1u)
        << "message_id is read outside messageIdArg";
    const std::string body = ants_test::slurpFunctionBody(
        code, "std::optional<qint64> messageIdArg(");
    EXPECT_NE(body.find("if (!(raw >= 1.0 && raw <= kMaxExactDouble) || "
                        "raw != std::floor(raw))"), std::string::npos);
    EXPECT_NE(body.find("return std::nullopt;"), std::string::npos);
}

// INV-3
TEST(ContentVerbBounds, AddBatchIsCapped) {
    const QString s = source("remotecontrol_changelog.cpp");
    ASSERT_FALSE(s.isEmpty());
    EXPECT_TRUE(s.contains(QStringLiteral("entries.size() > kMaxBatchEntries")))
        << "add_batch's entries array has no cap";
    const std::string branch = ants_test::slurpFunctionBody(
        ants_test::stripComments(s.toStdString()),
        "if (entries.size() > kMaxBatchEntries)");
    EXPECT_NE(branch.find("return clErr(QStringLiteral(\"bad_args\")"),
              std::string::npos)
        << "an oversized batch must be refused as bad_args, not cut short";
}
