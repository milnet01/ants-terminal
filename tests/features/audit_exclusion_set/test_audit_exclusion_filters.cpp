// ANTS-1709/1710 — the catalogue's own output filters, applied to the lines
// each rule must drop (spec.md INV-9, INV-12, INV-14). The check list comes
// from a real AuditDialog, so this case lives in test_dialogs.

#include "auditdialog.h"
#include "auditengine.h"
#include "config.h"

#include <gtest/gtest.h>
#include "../../_support/xdg_guard.h"

#include <QFile>
#include <QString>
#include <QTemporaryDir>

namespace {

// The lines rule `id`'s own filter keeps, from a dialog on a Qt project.
QString keptBy(const QString &id, const QString &raw) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    QFile f(project.filePath(QStringLiteral("CMakeLists.txt")));
    if (!f.open(QIODevice::WriteOnly)) return QStringLiteral("<no fixture>");
    f.write("project(x CXX)\nfind_package(Qt6 REQUIRED COMPONENTS Core)\n");
    f.close();
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    for (const AuditCheck &c : dlg.checksForTest())
        if (c.id == id)
            return AuditEngine::applyFilter(raw, c.filter, project.path()).body.trimmed();
    return QStringLiteral("<no such rule>");
}

}  // namespace

// INV-9
TEST(AuditExclusionSet, ApplyFilterDropsFromLocalFileLine) {
    const QString kept = QStringLiteral("src/foo.cpp:7: QDesktopServices::openUrl(url);");
    const QString raw = QStringLiteral(
        "src/foo.cpp:42: QDesktopServices::openUrl(QUrl::fromLocalFile(p));\n") + kept;
    EXPECT_EQ(keptBy(QStringLiteral("qt_openurl_unchecked"), raw).toStdString(),
              kept.toStdString());
}

// INV-12
TEST(AuditExclusionSet, ApplyFilterDropsLicenseUrlLine) {
    const QString kept = QStringLiteral("src/foo.cpp:8: get(\"http://live.invalid/api\");");
    const QString raw = QStringLiteral(
        "src/foo.cpp:3: // http://www.apache.org/licenses/LICENSE-2.0\n"
        "src/foo.cpp:4: // http://www.gnu.org/licenses/\n") + kept;
    EXPECT_EQ(keptBy(QStringLiteral("insecure_http"), raw).toStdString(),
              kept.toStdString());
}

// INV-14
TEST(AuditExclusionSet, ApplyFilterDropsEnvReadSecretLine) {
    const QString kept = QStringLiteral("src/foo.cpp:12: password = \"q9w8e7r6t5y4u3i2o1\";");
    const QString raw = QStringLiteral(
        "src/foo.cpp:9: password = qEnvironmentVariable(\"APP_PASSWORD\");\n"
        "src/foo.cpp:10: password = getenv(\"APP_PASSWORD\");\n") + kept;
    EXPECT_EQ(keptBy(QStringLiteral("secrets_scan"), raw).toStdString(),
              kept.toStdString());
}
