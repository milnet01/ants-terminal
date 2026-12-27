// Feature-conformance test for the window ants-secret-box shows: INV-1, INV-7
// and INV-8 of docs/specs/ANTS-7223-secret-box.md.

#include "debuglog.h"
#include "envsecret.h"
#include "secretbox.h"

#include <gtest/gtest.h>

#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>

namespace {

struct Asked {
    QTemporaryDir dir;
    SecretBox box;
    explicit Asked(const QString &reason = "to run the payment tests")
        : box({dir.path(), "STRIPE_KEY", ".env", reason}, /*replaces=*/false) {
        box.show();
        box.activateWindow();
        QCoreApplication::processEvents();
    }
    QLineEdit *field() { return box.findChild<QLineEdit *>("secretValue"); }
    QPushButton *save() { return box.findChild<QPushButton *>("secretSave"); }
    QString text(const char *label) { return box.findChild<QLabel *>(label)->text(); }
    QByteArray saved() {
        QFile f(dir.filePath(".env"));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
    }
};

QByteArray g_messages;
void keepMessage(QtMsgType, const QMessageLogContext &, const QString &text) {
    g_messages += text.toUtf8() + '\n';
}

}  // namespace

TEST(SecretBox, Inv1TheValueGoesOnlyIntoTheFile) {
    const QString value = "marker-4471";
    DebugLog::setActive(DebugLog::All);
    g_messages.clear();
    const QtMessageHandler before = qInstallMessageHandler(keepMessage);
    testing::internal::CaptureStderr();

    Asked a;
    a.field()->setText(value);
    QDir(a.dir.path()).mkdir(".env");
    a.save()->click();
    EXPECT_TRUE(a.box.isVisible());
    EXPECT_EQ(a.field()->text(), value) << "a failed save loses what was typed";
    EXPECT_TRUE(a.text("secretProblem").startsWith("Not saved")) << a.text("secretProblem").toStdString();
    EXPECT_FALSE(a.text("secretProblem").contains(value));
    EXPECT_EQ(a.box.answer().value("last_error").toString(), "file_unusable");

    QDir(a.dir.path()).rmdir(".env");
    a.save()->click();
    EXPECT_FALSE(a.box.isVisible());
    EXPECT_TRUE(a.field()->text().isEmpty());
    EXPECT_EQ(a.saved(), "STRIPE_KEY=marker-4471\n");

    const std::string standardError = testing::internal::GetCapturedStderr();
    qInstallMessageHandler(before);
    DebugLog::setActive(DebugLog::None);
    const QByteArray answer = QJsonDocument(a.box.answer()).toJson(QJsonDocument::Compact);
    EXPECT_EQ(answer, R"({"gitignore_added":false,"replaced":false,"status":"saved"})");
    QFile log(DebugLog::logFilePath());
    ASSERT_TRUE(log.open(QIODevice::ReadOnly)) << "no debug log to read";
    EXPECT_FALSE(log.readAll().contains(value.toUtf8()));
    EXPECT_FALSE(g_messages.contains(value.toUtf8()));
    EXPECT_EQ(standardError.find(value.toStdString()), std::string::npos);
}

TEST(SecretBox, Inv7KeysTypedForAnotherWindowDoNothing) {
    Asked a;
    EXPECT_TRUE(a.box.testAttribute(Qt::WA_ShowWithoutActivating));
    ASSERT_EQ(QApplication::focusWidget(), &a.box);
    QWindow *const window = a.box.windowHandle();
    for (const char c : {'a', 'b', 'c'}) QTest::keyClick(window, c);
    for (const Qt::Key key : {Qt::Key_Space, Qt::Key_Return, Qt::Key_Enter}) QTest::keyClick(window, key);
    EXPECT_TRUE(a.box.isVisible());
    EXPECT_TRUE(a.field()->text().isEmpty());
    EXPECT_FALSE(a.box.findChild<QCheckBox *>("secretShow")->isChecked());
    for (const QPushButton *button : a.box.findChildren<QPushButton *>())
        EXPECT_FALSE(button->isDefault() || button->autoDefault()) << button->text().toStdString();

    QTest::keyClick(window, Qt::Key_Tab);
    EXPECT_EQ(QApplication::focusWidget(), a.field());
    for (const char c : {'a', 'b', 'c'}) QTest::keyClick(window, c);
    EXPECT_EQ(a.field()->text(), "abc");
    EXPECT_EQ(a.field()->echoMode(), QLineEdit::Password);
}

TEST(SecretBox, Inv7ClosingSavesNothing) {
    for (const bool escape : {true, false}) {
        Asked a;
        a.field()->setText("typed");
        if (escape) QTest::keyClick(a.box.windowHandle(), Qt::Key_Escape);
        else a.box.close();
        EXPECT_FALSE(a.box.isVisible());
        EXPECT_EQ(a.box.answer().value("status").toString(), "declined");
        EXPECT_EQ(a.saved(), "<none>");
    }
    // The end of input ends the program, which destroys the window.
    QTemporaryDir dir;
    {
        SecretBox box({dir.path(), "KEY", ".env", "x"}, /*replaces=*/false);
        box.show();
        box.findChild<QLineEdit *>("secretValue")->setText("typed");
    }
    EXPECT_FALSE(QFile::exists(dir.filePath(".env")));
}

TEST(SecretBox, Inv7SaveIsOffForAValueThatCannotBeSaved) {
    Asked a;
    EXPECT_FALSE(a.save()->isEnabled());
    a.field()->setText("it's $5");
    EXPECT_FALSE(a.save()->isEnabled());
    EXPECT_EQ(a.text("secretProblem"), EnvSecret::valueProblem("it's $5"));
    EXPECT_TRUE(a.box.findChild<QLabel *>("secretProblem")->isVisible());
    QTest::keyClick(a.field(), Qt::Key_Return);
    EXPECT_TRUE(a.box.isVisible());
    a.field()->setText("fine");
    EXPECT_TRUE(a.save()->isEnabled());
    EXPECT_FALSE(a.box.findChild<QLabel *>("secretProblem")->isVisible());
}

// ANTS-1178 — Qt drops these hints when the mask goes.
TEST(SecretBox, ShownOrNotTheValueIsNotForAnInputMethodToLearn) {
    Asked a;
    auto *show = a.box.findChild<QCheckBox *>("secretShow");
    for (const bool on : {false, true, false}) {
        show->setChecked(on);
        EXPECT_EQ(a.field()->echoMode(), on ? QLineEdit::Normal : QLineEdit::Password);
        const Qt::InputMethodHints never = Qt::ImhSensitiveData | Qt::ImhNoPredictiveText;
        EXPECT_EQ(a.field()->inputMethodHints() & never, never) << on;
    }
}

// The real program: a first line opens the window, the end of input closes it.
TEST(SecretBox, Inv7TheEndOfInputEndsTheProgram) {
    QTemporaryDir dir;
    QProcess program;
    program.start(ANTS_SECRET_BOX_BIN, QStringList());
    program.write(QJsonDocument(QJsonObject{{"root", dir.path()}, {"name", "KEY"}, {"file", ".env"},
                                            {"reason", "x"}}).toJson(QJsonDocument::Compact) + '\n');
    EXPECT_FALSE(program.waitForFinished(1500)) << program.readAllStandardError().toStdString();
    EXPECT_EQ(program.readAllStandardOutput(), "") << "it answered before the user did";
    program.closeWriteChannel();
    ASSERT_TRUE(program.waitForFinished(10000));
    EXPECT_EQ(program.exitStatus(), QProcess::NormalExit);
    EXPECT_EQ(program.readAllStandardOutput().trimmed(), R"({"status":"declined"})");
}

TEST(SecretBox, TheProgramRefusesAFileItCannotUse) {
    QTemporaryDir dir;
    QDir(dir.path()).mkdir(".env");
    QProcess program;
    program.start(ANTS_SECRET_BOX_BIN, QStringList());
    program.write(QJsonDocument(QJsonObject{{"root", dir.path()}, {"name", "KEY"}, {"file", ".env"},
                                            {"reason", "x"}}).toJson(QJsonDocument::Compact) + '\n');
    ASSERT_TRUE(program.waitForFinished(10000));
    EXPECT_EQ(QJsonDocument::fromJson(program.readAllStandardOutput()).object().value("code").toString(),
              "file_unusable");
}

TEST(SecretBox, Inv8ClaudesWordsAreShownAsText) {
    Asked a(QString::fromUtf8("<b>x</b>\n\xe2\x80\xaeyek"));
    EXPECT_EQ(a.text("secretReason"), "Claude says: <b>x</b>  yek");
    for (const char *label : {"secretHeading", "secretReason", "secretProject", "secretFile", "secretProblem"})
        EXPECT_EQ(a.box.findChild<QLabel *>(label)->textFormat(), Qt::PlainText) << label;
}
