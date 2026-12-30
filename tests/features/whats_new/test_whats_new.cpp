// ANTS-2171 — What's New opens once after an update. See this folder's spec.md.

#include <gtest/gtest.h>

#include <QDialog>
#include <QFile>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>

#include <memory>

#include "../../_support/testfiles.h"
#include "../../_support/xdg_guard.h"
#include "config.h"
#include "whatsnew.h"

namespace {

QStringList versions(const QList<WhatsNew::Release> &releases) {
    QStringList out;
    for (const auto &r : releases) out << r.version;
    return out;
}

class WhatsNewTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(base.isValid());
        guard.setTestMode(false);
        guard.setEnv("XDG_CONFIG_HOME", QFile::encodeName(base.path()));
        config = std::make_unique<Config>();
        config->setWelcomeShown(true);
    }
    // The versions a start of `running` shows; empty when no window opens.
    QStringList start(const char *running) {
        QStringList shown;
        WhatsNew::maybeAutoShow(*config, QLatin1String(running),
                                [&](const QList<WhatsNew::Release> &fresh) { shown = versions(fresh); });
        return shown;
    }

    QTemporaryDir base;
    ants_test::XdgGuard guard;   // restored before `base` goes
    std::unique_ptr<Config> config;
};

TEST_F(WhatsNewTest, Inv1ReadsTheReleases) {
    const auto found = WhatsNew::parse(QStringLiteral(
        "# Title\n\nintro\n\n## Unreleased\n\n- Not out yet.\n\n## 1.10.0\n\n- **Ten.** a\n- two\n\n## 1.9.0\n\n\n## 1.8.0\n- old"));
    ASSERT_EQ(versions(found), (QStringList{QStringLiteral("1.10.0"), QStringLiteral("1.8.0")}));
    EXPECT_EQ(found[0].highlights, QStringLiteral("- **Ten.** a\n- two"));
    EXPECT_TRUE(WhatsNew::parse(QString()).isEmpty());
    // The built-in text may already hold a release newer than the running build.
    EXPECT_TRUE(WhatsNew::releases(QString(), QStringLiteral("0.0.1")).isEmpty());
}

TEST_F(WhatsNewTest, Inv2ShownOnceAfterAnUpdate) {
    config->setLastSeenVersion(QStringLiteral("0.7.116"));
    EXPECT_EQ(start("0.7.118"), (QStringList{QStringLiteral("0.7.118"), QStringLiteral("0.7.117")}));
    EXPECT_EQ(config->lastSeenVersion(), QStringLiteral("0.7.118"));
    EXPECT_TRUE(start("0.7.118").isEmpty());
    config = std::make_unique<Config>();
    EXPECT_TRUE(start("0.7.118").isEmpty()) << "the record is saved";
    EXPECT_TRUE(start("0.7.118.1").isEmpty()) << "a version with no notes opens no window";
    EXPECT_EQ(config->lastSeenVersion(), QStringLiteral("0.7.118")) << "and still can once it has them";
}

TEST_F(WhatsNewTest, Inv3FirstStartAndOldSettings) {
    config->setWelcomeShown(false);
    EXPECT_TRUE(start("0.7.118").isEmpty());
    EXPECT_EQ(config->lastSeenVersion(), QStringLiteral("0.7.118"));

    config->setWelcomeShown(true);
    config->setLastSeenVersion(QString());
    EXPECT_EQ(start("0.7.118"), QStringList{QStringLiteral("0.7.118")});
}

TEST_F(WhatsNewTest, Inv4OlderVersionChangesNothing) {
    config->setLastSeenVersion(QStringLiteral("0.10.0"));
    EXPECT_TRUE(start("0.7.118").isEmpty());
    EXPECT_EQ(config->lastSeenVersion(), QStringLiteral("0.10.0"));
}

TEST_F(WhatsNewTest, Inv5MenuAndStartUpOrder) {
    const QByteArray menus = ants_test::slurpBytes(QStringLiteral(ANTS_SOURCE_DIR "/src/mainwindow_menus.cpp"));
    const auto help = menus.indexOf("addMenu(\"&Help\")");
    const auto action = menus.indexOf("helpWhatsNewAction", help);
    ASSERT_GT(help, 0);
    ASSERT_GT(action, help);
    EXPECT_GT(menus.indexOf("WhatsNew::releases(QString(), QStringLiteral(ANTS_VERSION))", action), 0);
    EXPECT_GT(menus.indexOf("addMenu(tr(\"&Donate\"))"), action);

    const QByteArray window = ants_test::slurpBytes(QStringLiteral(ANTS_SOURCE_DIR "/src/mainwindow.cpp"));
    const auto news = window.indexOf("WhatsNew::maybeAutoShow(");
    ASSERT_GT(news, 0);
    EXPECT_GT(window.indexOf("welcome::maybeAutoShow("), news);
    EXPECT_EQ(WhatsNew::releases(QString(), QStringLiteral("0.7.117")).value(0).version, QStringLiteral("0.7.117"));
}

TEST_F(WhatsNewTest, Inv6WindowShowsTheText) {
    QPointer<QDialog> dialog = WhatsNew::createDialog(
        nullptr, {{QStringLiteral("2.0.0"), QStringLiteral("- **Two.** b")}, {QStringLiteral("1.0.0"), QStringLiteral("- **One.** a")}});
    dialog->show();
    const auto *view = dialog->findChild<QTextBrowser *>(QStringLiteral("whatsNewText"));
    ASSERT_NE(view, nullptr);
    const QString text = view->toPlainText();
    qsizetype at = -1;
    for (const char *next : {"Ants Terminal 2.0.0", "Two. b", "Ants Terminal 1.0.0", "One. a"}) {
        const auto found = text.indexOf(QLatin1String(next), at + 1);
        EXPECT_GT(found, at) << next;
        at = found;
    }
    const auto *all = dialog->findChild<QLabel *>(QStringLiteral("whatsNewAll"));
    ASSERT_NE(all, nullptr);
    EXPECT_TRUE(all->openExternalLinks());
    for (auto *button : dialog->findChildren<QPushButton *>())
        if (button->isDefault()) button->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_TRUE(dialog.isNull()) << "closing deletes the window";
}

TEST_F(WhatsNewTest, Inv7BuiltInTextIsPlain) {
    // The lines not released yet are read as one more release.
    const QString file = QString::fromUtf8(ants_test::slurpBytes(QStringLiteral(ANTS_SOURCE_DIR "/assets/whats-new.md")));
    ASSERT_TRUE(file.contains(QStringLiteral("\n## Unreleased\n")));
    const auto all = WhatsNew::parse(QString(file).replace(QStringLiteral("## Unreleased"), QStringLiteral("## 9999.0")));
    ASSERT_FALSE(all.isEmpty());    EXPECT_EQ(versions(WhatsNew::releases(QString(), QStringLiteral("9998"))), versions(WhatsNew::parse(file)))
        << "the built-in copy is this file";
    static const QRegularExpression entry(QStringLiteral("^- \\*\\*[^*]+[.?!]\\*\\* \\S"));
    static const QRegularExpression id(QStringLiteral("\\b[A-Z]{2,}-\\d+"));
    for (const auto &r : all)
        for (const QString &line : r.highlights.split(QLatin1Char('\n'))) {
            EXPECT_TRUE(entry.match(line).hasMatch()) << line.toStdString();
            EXPECT_FALSE(id.match(line).hasMatch()) << line.toStdString();
        }
}

}  // namespace
