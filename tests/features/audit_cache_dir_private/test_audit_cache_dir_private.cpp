// The audit cache directory is created private — see spec.md.
// ANTS-5085. Source-scrape of the AuditDialog sources and src/auditrunner.cpp.

#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

namespace {

QString source(const char *rel) {
    const QString path = QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
        + QStringLiteral("/../../../") + QString::fromUtf8(rel);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

}  // namespace

TEST(AuditCacheDirPrivate, ExportButtonsUseEnsurePrivateDir) {
    const QString src = QString::fromStdString(ants_test::slurpAuditDialog());
    ASSERT_FALSE(src.isEmpty());
    EXPECT_FALSE(src.contains(QStringLiteral("mkpath(m_projectPath + \"/.audit_cache\")")))
        << "an export creates .audit_cache at umask permissions";

    const std::string body = ants_test::stripComments(ants_test::slurpFunctionBody(
        ants_test::slurpAuditDialog(), "void AuditDialog::saveReportPrivately("));
    ASSERT_FALSE(body.empty()) << "saveReportPrivately not found";
    const std::size_t made = body.find("ensurePrivateDir(");
    const std::size_t open = body.find("QSaveFile ");
    ASSERT_NE(made, std::string::npos) << "the export never makes a private directory";
    ASSERT_NE(open, std::string::npos);
    EXPECT_LT(made, open);
    EXPECT_EQ(body.find("mkpath("), std::string::npos)
        << "the export creates its directory at umask permissions";
}

TEST(AuditCacheDirPrivate, GitleaksConfigUsesEnsurePrivateDir) {
    const QString src = source("src/auditrunner.cpp");
    ASSERT_FALSE(src.isEmpty());
    const int fn = src.indexOf(QStringLiteral("writeGitleaksExcludeConfig("));
    ASSERT_GE(fn, 0);
    const int end = src.indexOf(QStringLiteral("\n}\n"), fn);
    ASSERT_GT(end, fn);
    const QString body = src.mid(fn, end - fn);
    EXPECT_TRUE(body.contains(QStringLiteral("ensurePrivateDir(dir)")));
    EXPECT_FALSE(body.contains(QStringLiteral("mkpath(dir)")));
}
