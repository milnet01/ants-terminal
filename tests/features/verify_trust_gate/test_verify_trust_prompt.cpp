// MD-1 to MD-3 of spec.md, checked on the dialog buildPromptBox builds
// (ANTS-5480). The rest of spec.md is test_verify_trust_gate.cpp, which
// lives in a bundle with no QApplication.

#include "verifytrustmodal.h"
#include "../../_support/srcgrep.h"

#include <QByteArray>
#include <QCheckBox>
#include <QMessageBox>

#include <gtest/gtest.h>

TEST(VerifyTrustPrompt, ShowsGatesAndCheckedReprompt) {
    QMessageBox box;
    const VerifyTrust::PromptControls c = VerifyTrust::buildPromptBox(
        box, QStringLiteral("/tmp/proj"), QString(64, QLatin1Char('a')),
        QByteArrayLiteral(R"({"build":{"command":"true"},"tests":{"command":"true"}})"));

    // MD-1 — the prompt names the gates the config would run.
    EXPECT_TRUE(box.informativeText().contains(QStringLiteral("<b>Gates:</b> 2")))
        << "MD-1: " << box.informativeText().toStdString();

    // MD-2 — "Trust this repo" carries a re-prompt checkbox, on by default.
    ASSERT_NE(c.reprompt, nullptr) << "MD-2: no re-prompt checkbox";
    EXPECT_EQ(box.checkBox(), c.reprompt) << "MD-2: checkbox not on the box";
    EXPECT_TRUE(c.reprompt->isChecked()) << "MD-2: checkbox starts unchecked";
    EXPECT_NE(c.trustRepo, nullptr) << "MD-2: no Trust this repo button";

    // ...and that button passes the box's state on. showPrompt blocks in
    // exec(), so the wiring is read from the source.
    const std::string src = ants_test::squashWhitespace(ants_test::stripComments(
        ants_test::slurpFile(SRC_DIR "/verifytrustmodal.cpp")));
    EXPECT_NE(src.find("if (clicked == c.trustRepo) { if (!addTrustedRepo(projectPath, "
                       "shaHex, c.reprompt->isChecked()))"),
              std::string::npos)
        << "MD-2: Trust this repo ignores the re-prompt checkbox";
}

// MD-3 (ANTS-6633) — a character that prints nothing is shown as <U+XXXX>
// in the preview and the full config, so the command the user trusts reads
// the same as the bytes that run.
TEST(VerifyTrustPrompt, ShowsHiddenCharactersVisibly) {
    // A raw U+202E RIGHT-TO-LEFT OVERRIDE and U+200B ZERO WIDTH SPACE, and
    // an ESC the JSON writes as \u001b.
    QByteArray config = QStringLiteral(
        "{\"build\":{\"command\":\"echo ok‮#​x\\u001b\"}}").toUtf8();
    // U+2028 LINE SEPARATOR and U+2029 PARAGRAPH SEPARATOR, as UTF-8 bytes.
    config.replace("#", "#\xE2\x80\xA8\xE2\x80\xA9");
    QMessageBox box;
    VerifyTrust::buildPromptBox(box, QStringLiteral("/tmp/proj"),
                                QString(64, QLatin1Char('a')), config);

    for (const QString &text : {box.informativeText(), box.detailedText()}) {
        EXPECT_FALSE(text.contains(QChar(0x202E))) << "MD-3: raw bidi override: "
                                                   << text.toStdString();
        EXPECT_FALSE(text.contains(QChar(0x200B))) << "MD-3: raw zero-width space";
        EXPECT_TRUE(text.contains(QStringLiteral("U+202E"))) << "MD-3: " << text.toStdString();
        EXPECT_TRUE(text.contains(QStringLiteral("U+200B"))) << "MD-3: " << text.toStdString();
        EXPECT_FALSE(text.contains(QChar(0x2028))) << "MD-3: raw line separator";
        EXPECT_FALSE(text.contains(QChar(0x2029))) << "MD-3: raw paragraph separator";
        EXPECT_TRUE(text.contains(QStringLiteral("U+2028"))) << "MD-3: " << text.toStdString();
        EXPECT_TRUE(text.contains(QStringLiteral("U+2029"))) << "MD-3: " << text.toStdString();
    }
    // The parsed first command holds the ESC itself.
    EXPECT_FALSE(box.informativeText().contains(QChar(0x1B))) << "MD-3: raw escape";
    EXPECT_TRUE(box.informativeText().contains(QStringLiteral("U+001B")))
        << "MD-3: " << box.informativeText().toStdString();
}

// MD-3 (ANTS-6988) — the preview's length cap never cuts a character in
// half: an emoji straddling the cut is dropped whole, not shown as the
// <U+D83D> of its first half.
TEST(VerifyTrustPrompt, PreviewCutKeepsSurrogatePairsWhole) {
    const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");   // two UTF-16 units
    const QString command =
        QString(199, QLatin1Char('a')) + emoji + QStringLiteral("tail");
    const QByteArray config = (QStringLiteral("{\"build\":{\"command\":\"")
                               + command + QStringLiteral("\"}}")).toUtf8();
    QMessageBox box;
    VerifyTrust::buildPromptBox(box, QStringLiteral("/tmp/proj"),
                                QString(64, QLatin1Char('a')), config);

    const QString text = box.informativeText();
    EXPECT_FALSE(text.contains(QStringLiteral("U+D83D"))) << "MD-3: " << text.toStdString();
    EXPECT_TRUE(text.contains(QString(199, QLatin1Char('a')) + QStringLiteral("…")))
        << "MD-3: " << text.toStdString();
}
