// ANTS-5390 — the About dialog never clips its body. See spec.md.

#include "aboutdialogs.h"

#include <QApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QPointer>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <string>

namespace {

QDialog *findAboutDialog() {
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w->objectName() == QLatin1String("aboutAntsDialog"))
            return qobject_cast<QDialog *>(w);
    return nullptr;
}

}  // namespace

TEST(AboutDialogFits, BodyIsNeverClipped) {
    AboutDialogs::showAboutAnts(nullptr, {});
    QPointer<QDialog> dlg = findAboutDialog();
    ASSERT_TRUE(dlg) << "showAboutAnts opened no dialog named aboutAntsDialog";

    // A size far below the text, as a saved size from an older build was.
    dlg->resize(200, 120);
    QApplication::processEvents();
    QDialog *const shown = dlg.data();
    ASSERT_NE(shown, nullptr) << "the dialog closed while events were processed";

    EXPECT_GE(shown->width(), 560) << "INV-1: the minimum width was not held";
    const auto *label = dlg->findChild<QLabel *>(QStringLiteral("aboutAntsBody"));
    ASSERT_TRUE(label);
    EXPECT_GE(label->height(), label->heightForWidth(label->width()))
        << "INV-2: the body label is shorter than its wrapped text at width "
        << label->width();

    // ANTS-7972 — let the Ants MCP worker answer before the test ends: a
    // thread left running carries on into the process's teardown.
    const QString pending = QStringLiteral("checking…");
    QElapsedTimer wait;
    wait.start();
    while (label->text().contains(pending) && wait.elapsed() < 15000)
        QApplication::processEvents(QEventLoop::AllEvents, 50);
    EXPECT_FALSE(label->text().contains(pending)) << "the Ants MCP line never arrived";

    dlg->close();
    QApplication::processEvents();
}

// ANTS-7335 — the dialog opens before ants-mcpd answers; the Ants MCP line
// follows. The fake ants-mcpd, registered in a temporary HOME, outlasts
// queryVersion's 2 s limit, so the line always ends as "no version from".
TEST(AboutDialogFits, Ants7335OpensBeforeTheMcpdAnswers) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    const QString mcpd = home.path() + QStringLiteral("/ants-mcpd");
    {
        QFile f(mcpd);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("#!/bin/sh\nsleep 5\necho 9.9.9-ants7335\n");
        f.close();
        ASSERT_TRUE(f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                     | QFileDevice::ExeOwner));
        QFile j(home.path() + QStringLiteral("/.claude.json"));
        ASSERT_TRUE(j.open(QIODevice::WriteOnly));
        j.write(QStringLiteral("{\"mcpServers\":{\"ants\":{\"command\":\"%1\"}}}")
                    .arg(mcpd).toUtf8());
    }
    const QByteArray realHome = qgetenv("HOME");
    qputenv("HOME", home.path().toUtf8());   // until the worker has read it

    QElapsedTimer t;
    t.start();
    AboutDialogs::showAboutAnts(nullptr, {});
    const qint64 openedMs = t.elapsed();
    QPointer<QDialog> dlg = findAboutDialog();
    QPointer<QLabel> label =
        dlg ? dlg->findChild<QLabel *>(QStringLiteral("aboutAntsBody")) : nullptr;
    bool answered = false;
    while (label && !answered && t.elapsed() < 15000) {
        QApplication::processEvents(QEventLoop::AllEvents, 50);
        answered = label->text().contains(QStringLiteral("no version from ") + mcpd);
    }
    qputenv("HOME", realHome);

    ASSERT_TRUE(dlg) << "showAboutAnts opened no dialog";
    EXPECT_LT(openedMs, 1500) << "showAboutAnts waited for ants-mcpd before showing";
    EXPECT_TRUE(answered) << "the Ants MCP line never arrived: "
                          << (label ? label->text().toStdString() : std::string());
    if (dlg) dlg->close();
    QApplication::processEvents();
}
