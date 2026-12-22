// The About dialog describes the current renderer — see spec.md. ANTS-5082.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>

#include "../../_support/srcgrep.h"


TEST(AboutTextCurrent, NoGpuRenderingClaim) {
    const QDir src = QDir(QStringLiteral(SRC_DIR));
    QFile f(src.filePath(QStringLiteral("aboutdialogs.cpp")));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly | QIODevice::Text));
    const std::string code =
        ants_test::stripComments(QString::fromUtf8(f.readAll()).toStdString());
    const QString body = QString::fromStdString(
        ants_test::slurpFunctionBody(code, "void showAboutAnts("));
    ASSERT_FALSE(body.isEmpty()) << "showAboutAnts not found";
    EXPECT_FALSE(body.contains(QStringLiteral("GPU")))
        << "the About text still advertises GPU rendering";
}
