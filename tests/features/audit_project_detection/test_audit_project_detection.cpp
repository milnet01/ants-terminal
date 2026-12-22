// ANTS-8020 — which languages the Project Audit window detects. Contract:
// spec.md beside this file.

#include "auditdialog.h"
#include "config.h"

#include <gtest/gtest.h>
#include "../../_support/xdg_guard.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QTemporaryDir>
#include <QTextDocumentFragment>

namespace {

// The "Detected:" line of the window opened on `path`.
QString detectedIn(const QString &path) {
    Config cfg;
    AuditDialog dlg(path, nullptr, &cfg);
    for (const QLabel *l : dlg.findChildren<QLabel *>())
        if (l->text().contains(QStringLiteral("Detected:")))
            return QTextDocumentFragment::fromHtml(l->text()).toPlainText();
    return QStringLiteral("no Detected line");
}

// The same, for a project holding `files`.
QString detected(const QStringList &files) {
    QTemporaryDir project;
    for (const QString &rel : files) {
        const QString path = project.filePath(rel);
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return QStringLiteral("cannot write ") + rel;
    }
    return detectedIn(project.path());
}

}  // namespace

// INV-1
TEST(AuditProjectDetection, PythonFromAMarkerPackageOrScript) {
    ants_test::XdgGuard env;
    for (const QStringList &files : {QStringList{"pyproject.toml"}, QStringList{"setup.py"},
                                     QStringList{"setup.cfg"}, QStringList{"moon/__init__.py"},
                                     QStringList{"src/moon/__init__.py"},
                                     QStringList{"tools/release.py"}})
        EXPECT_TRUE(detected(files).contains(QStringLiteral("Python")))
            << files.first().toStdString() << ": " << detected(files).toStdString();
}

// INV-2
TEST(AuditProjectDetection, ShellFromToolsOrScripts) {
    ants_test::XdgGuard env;
    EXPECT_TRUE(detected({"tools/build.sh"}).contains(QStringLiteral("Shell")));
    EXPECT_TRUE(detected({"scripts/build.sh"}).contains(QStringLiteral("Shell")));
}

// INV-3
TEST(AuditProjectDetection, SkippedFoldersDoNotCount) {
    ants_test::XdgGuard env;
    const QString line = detected({"node_modules/gyp/__init__.py", ".venv/x/__init__.py",
                                   "build/x/__init__.py", "docs/deep/er/__init__.py"});
    EXPECT_TRUE(line.contains(QStringLiteral("Unknown"))) << line.toStdString();

    QTemporaryDir elsewhere;
    ASSERT_TRUE(QFile(elsewhere.filePath("__init__.py")).open(QIODevice::WriteOnly));
    QTemporaryDir project;
    ASSERT_TRUE(QFile::link(elsewhere.path(), project.filePath("linked")));
    const QString linked = detectedIn(project.path());
    EXPECT_TRUE(linked.contains(QStringLiteral("Unknown"))) << linked.toStdString();
}
