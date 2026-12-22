// Verify log splitting and test-audit report lifetime — see spec.md. ANTS-5102.

#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>

namespace {

QString body(const char *rel, const QString &signature) {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/") + QString::fromUtf8(rel));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    const QString src = QString::fromUtf8(f.readAll());
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int end = src.indexOf(QStringLiteral("\n}\n"), start);
    return end < 0 ? QString() : src.mid(start, end - start);
}

QString wholeFile(const char *rel) {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/") + QString::fromUtf8(rel));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

}  // namespace

// INV-1
TEST(VerifyAndAuditGuards, LinesSplitBeforeSingleLineCap) {
    const QString b = body("verifyengine.cpp", QStringLiteral("QStringList LineSplitter::feed("));
    ASSERT_FALSE(b.isEmpty());
    const int split = b.indexOf(QStringLiteral("m_carry.indexOf(QChar('\\n'))"));
    const int cap = b.indexOf(QStringLiteral("m_carry.toUtf8().size() > maxPartialBytes"));
    ASSERT_GE(split, 0);
    ASSERT_GE(cap, 0);
    EXPECT_LT(split, cap) << "the single-line cap runs before complete lines are split out";
}

// ANTS-7999: testrunners.cpp holds the one pytest-config rule; verifyengine
// asks it instead of keeping its own pyproject.toml probe.
TEST(VerifyAndAuditGuards, PytestConfigRuleLivesInTestRunnersOnly) {
    const QString runners = wholeFile("testrunners.cpp");
    const QString verify = wholeFile("verifyengine.cpp");
    ASSERT_FALSE(runners.isEmpty());
    ASSERT_FALSE(verify.isEmpty());
    EXPECT_TRUE(runners.contains(QStringLiteral("[tool.pytest")));
    EXPECT_FALSE(verify.contains(QStringLiteral("[tool.pytest")));
    EXPECT_TRUE(verify.contains(QStringLiteral("TestRunners::pytestConfigMarker")));
}
