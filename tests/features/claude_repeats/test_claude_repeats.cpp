// Contract: spec.md beside this file (ANTS-5164). What the add-on does is in
// test_repeats.mjs; the notice is in ../claude_context_report.

#include "claudeaddon.h"
#include "config.h"
#include "settingsdialog.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <gtest/gtest.h>

#include <QCheckBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPushButton>

namespace {
const QString kChat = QStringLiteral("c17cfddc-0438-4f68-b104-d728c37aedc9");
}  // namespace

// INV-6
TEST(ClaudeRepeats, AReportIsGivenOnceAndOnlyWhileItIsNews) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    const QString dir = QFileInfo(ClaudeAddon::requestsPath()).path() + "/contexts/";
    ASSERT_TRUE(QDir().mkpath(dir));
    const QString report = dir + kChat + ".repeat";
    EXPECT_FALSE(ClaudeAddon::takeRepeatedTool(kChat));

    ants_test::writeFile(report, "Bash");
    EXPECT_EQ(ClaudeAddon::takeRepeatedTool(kChat).value_or("none"), "Bash");
    EXPECT_FALSE(ClaudeAddon::takeRepeatedTool(kChat)) << "told twice";

    ants_test::writeFile(report, "mcp__plugin_a__read_region");
    EXPECT_EQ(ClaudeAddon::takeRepeatedTool(kChat).value_or("none"), "read_region");

    for (const QByteArray &odd : {QByteArray("<b>x</b>"), QByteArray(), QByteArray("a\nb"), QByteArray(65, 'a')}) {
        ants_test::writeFile(report, odd);
        EXPECT_FALSE(ClaudeAddon::takeRepeatedTool(kChat)) << odd.toStdString();
    }

    ants_test::writeFile(report, "Bash");
    QFile f(report);
    ASSERT_TRUE(f.open(QIODevice::ReadWrite));
    ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addSecs(-180), QFileDevice::FileModificationTime));
    f.close();
    EXPECT_FALSE(ClaudeAddon::takeRepeatedTool(kChat)) << "old news";
    EXPECT_FALSE(QFileInfo::exists(report));

    ants_test::writeFile(dir + "x.repeat", "Bash");
    EXPECT_FALSE(ClaudeAddon::takeRepeatedTool("x")) << "no session id";
}

// INV-4
TEST(ClaudeRepeats, TheSwitchIsASetting) {
    ants_test::WindowSandbox box;
    ASSERT_TRUE(box.init());
    Config config;
    EXPECT_TRUE(config.claudeWarnRepeats());
    SettingsDialog dialog(&config);
    auto *warn = dialog.findChild<QCheckBox *>("claudeWarnRepeats");
    ASSERT_NE(warn, nullptr);
    EXPECT_TRUE(warn->isChecked());
    warn->setChecked(false);
    dialog.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply)->click();
    EXPECT_FALSE(Config().claudeWarnRepeats());
}
