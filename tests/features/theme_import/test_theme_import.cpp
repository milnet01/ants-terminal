// Importing a theme file: the checks' report, what is written, and the menu.
// Contract: spec.md. ANTS-7878.

#include "config.h"
#include "mainwindow.h"
#include "themeimport.h"
#include "terminalwidget.h"
#include "themes.h"

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QMessageBox>
#include <QTimer>

#include <gtest/gtest.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

using ants_test::waitUntil;
using ThemeImport::Replaces;

const QByteArray kSixteen = "[" + QByteArray("\"#808080\",").repeated(15) + "\"#ffffff\"]";

QByteArray sound(const QByteArray &name, const QByteArray &background = "#101010") {
    return R"({"name": ")" + name + R"(", "bg_primary": ")" + background
           + R"(", "text_primary": "#f0f0f0", "accent": "#80c0ff", "ansi": )" + kSixteen + "}";
}

class ThemeImports : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(m_box.init());
        m_box.guard.setTestMode(false);  // test mode ignores XDG_CONFIG_HOME
        Themes::reload();
    }
    void TearDown() override {
        for (const QString &f : files()) QFile::remove(Themes::userDir() + "/" + f);
        Themes::reload();
    }
    QString shared(const QString &name, const QByteArray &body) {
        const QString path = m_box.tmp.filePath(name);
        EXPECT_TRUE(ants_test::writeFile(path, body));
        return path;
    }
    static QString own(const QString &name, const QByteArray &body) {
        const QString path = Themes::userDir() + "/" + name;
        EXPECT_TRUE(QDir().mkpath(Themes::userDir()) && ants_test::writeFile(path, body));
        return path;
    }
    static QStringList files() { return QDir(Themes::userDir()).entryList(QDir::Files); }

    // Imports the file and answers the question it asks; returns its text.
    static QString answer(MainWindow &w, const QString &file, const QString &button, bool useIt = true) {
        QString asked;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            poll.stop();
            asked = box->text() + '\n' + box->informativeText();
            if (box->checkBox()) box->checkBox()->setChecked(useIt);
            for (QAbstractButton *b : box->buttons())
                if (b->text().remove('&') == button) return b->click();
            ADD_FAILURE() << "no button " << button.toStdString();
            box->reject();
        });
        poll.start(20);
        QMetaObject::invokeMethod(&w, "importTheme", Q_ARG(QString, file));
        return asked;
    }

    ants_test::WindowSandbox m_box;
};

}  // namespace

TEST_F(ThemeImports, Inv1TheReportSaysWhatWasFound) {
    const auto good = ThemeImport::plan(shared("good.json", sound("Good")));
    EXPECT_EQ(good.refusal, "");
    EXPECT_EQ(good.notes, QStringList{});

    const auto poor = ThemeImport::plan(shared("poor.json", R"({"name": "Poor", "bg_primary": "#101010",
        "text_primary": "#181818", "border": "blurple", "ansi": ["#ff0000", "nope"], "font": "Mono"})"));
    const QString notes = poor.notes.join('\n');
    EXPECT_EQ(poor.notes.size(), 5) << notes.toStdString();
    for (const char *part : {"no “accent”", "“border” is not a colour (blurple)", "1 of the 16", ": font.",
                             "the contrast is 1.1 to 1"})
        EXPECT_TRUE(notes.contains(part)) << part << " is missing from:\n" << notes.toStdString();

    QByteArray many = "{\"name\": \"Many\"";
    for (int i = 0; i < 30; ++i) many += ",\"%1part" + QByteArray::number(i) + "\": 1";
    const QString long_ = ThemeImport::plan(shared("many.json", many + "}")).notes.join('\n');
    EXPECT_TRUE(long_.contains("and 22 more")) << long_.toStdString();
    EXPECT_TRUE(long_.contains("It sets no terminal colours"));

    const auto clear = ThemeImport::plan(shared("clear.json", sound("Clear").replace("#f0f0f0", "#00f0f0f0")));
    EXPECT_TRUE(clear.notes.join('\n').contains("“text_primary” is see-through")) << clear.notes.join('\n').toStdString();
}

TEST_F(ThemeImports, Inv2AFileThatIsNoThemeIsRefused) {
    // A pipe can hold the window up for as long as nothing is written to it.
    const QString pipe = m_box.tmp.filePath("pipe.json");
    ASSERT_EQ(::mkfifo(qPrintable(pipe), 0600), 0);
    const int writer = ::open(qPrintable(pipe), O_RDWR | O_CLOEXEC);
    ASSERT_EQ(::write(writer, "{}", 2), 2);
    const std::pair<QString, const char *> refused[] = {
        {m_box.tmp.filePath("missing.json"), "cannot be read"},
        {m_box.tmp.path(), "cannot be read"},
        {pipe, "cannot be read"},
        {shared("big.json", QByteArray(1024 * 1024 + 1, ' ')), "larger than 1 MB"},
        {shared("list.json", "[1]"), "not a JSON object"},
        {shared("broken.json", "{\"name\": "), "not valid JSON"},
        {shared(".json", "{}"), "no name"},
        {shared("lines.json", sound("Two\\nlines")), "does not fit a menu"},
        {shared("long.json", sound(QByteArray(51, 'x'))), "does not fit a menu"}};
    for (const auto &[file, why] : refused) {
        const auto plan = ThemeImport::plan(file);
        EXPECT_TRUE(plan.refusal.contains(why)) << file.toStdString() << ": " << plan.refusal.toStdString();
    }
    ::close(writer);
    MainWindow w;
    EXPECT_TRUE(answer(w, m_box.tmp.filePath("list.json"), "OK").contains("list.json cannot be added"));
    EXPECT_EQ(files(), QStringList{});
}

TEST_F(ThemeImports, Inv4WhereItIsWritten) {
    // A name that is no file name, and a file another theme already uses.
    const QString other = own("a_b.json", sound("Other"));
    auto plan = ThemeImport::plan(shared("x.json", sound("a/b")));
    EXPECT_EQ(plan.replaces, Replaces::Nothing);
    EXPECT_EQ(ThemeImport::add(plan), "");
    EXPECT_EQ(files(), QStringList({"a_b-2.json", "a_b.json"}));
    EXPECT_EQ(ants_test::slurpBytes(other), sound("Other"));

    // The user's own theme of that name, whatever its file is called.
    plan = ThemeImport::plan(shared("y.json", sound("Other", "#202020")));
    EXPECT_EQ(plan.replaces, Replaces::UserTheme);
    EXPECT_EQ(ThemeImport::add(plan), "");
    EXPECT_EQ(ants_test::slurpBytes(other), sound("Other", "#202020"));
    EXPECT_EQ(files().size(), 2);

    // One already in the folder stays the only copy of itself.
    plan = ThemeImport::plan(other);
    EXPECT_EQ(plan.replaces, Replaces::Nothing);
    EXPECT_EQ(plan.target, other);

    // No name of its own.
    plan = ThemeImport::plan(shared("Sea.green.json", R"({"bg_primary": "#003020"})"));
    EXPECT_EQ(plan.name, "Sea.green");
    EXPECT_EQ(ThemeImport::add(plan), "");
    Themes::reload();
    EXPECT_EQ(Themes::byName("Sea.green").bgPrimary, QColor(0, 0x30, 0x20));

    // One that was set aside as broken, and is sound again.
    plan = ThemeImport::plan(own("mended.json.corrupt.1", sound("Mended")));
    EXPECT_EQ(QFileInfo(plan.target).fileName(), "Mended.json");

    // A folder that cannot be written.
    if (::geteuid() == 0) GTEST_SKIP() << "root writes to any folder";
    ASSERT_TRUE(QFile::setPermissions(Themes::userDir(), QFile::ReadOwner | QFile::ExeOwner));
    const QString error = ThemeImport::add(ThemeImport::plan(shared("z.json", sound("Zed"))));
    QFile::setPermissions(Themes::userDir(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    EXPECT_TRUE(error.contains("could not be saved")) << error.toStdString();
}

TEST_F(ThemeImports, Inv3And5AskedFirstThenInTheMenu) {
    MainWindow w;
    const auto menuHas = [&w](const QString &name) {
        for (const QAction *a : w.findChildren<QAction *>())
            if (a->data().toString() == name && a->isCheckable()) return true;
        return false;
    };
    const QString file = shared("tea.json", sound("Tea & Toast"));
    EXPECT_TRUE(answer(w, file, "Cancel").contains("no problems"));
    EXPECT_EQ(files(), QStringList{});
    EXPECT_FALSE(menuHas("Tea & Toast"));

    answer(w, file, "Add", false);
    EXPECT_EQ(files().size(), 1);
    EXPECT_TRUE(menuHas("Tea & Toast"));
    EXPECT_NE(Config().theme(), "Tea & Toast");

    EXPECT_TRUE(answer(w, file, "Replace").contains("overwrites your own"));
    EXPECT_EQ(Config().theme(), "Tea & Toast");
    for (const QAction *a : w.findChildren<QAction *>())
        if (a->data().toString() == "Tea & Toast") {
            EXPECT_TRUE(a->isChecked());
            EXPECT_EQ(a->text(), "Tea && Toast");
        }

    EXPECT_TRUE(answer(w, shared("nord.json", sound("Nord")), "Cancel").contains("comes with Ants"));
}

TEST_F(ThemeImports, Inv5TheMenuEntries) {
    MainWindow w, other;
    const auto action = [&](const MainWindow &in, const QString &text) -> QAction * {
        for (QAction *a : in.findChildren<QAction *>())
            if (a->text() == text) return a;
        return nullptr;
    };
    own("late.json", sound("Late"));
    ASSERT_NE(action(w, "Reload &User Themes"), nullptr);
    EXPECT_EQ(action(w, "Late"), nullptr);
    action(w, "Reload &User Themes")->trigger();
    EXPECT_TRUE(waitUntil([&] { return action(w, "Late") && action(other, "Late"); }));

    ASSERT_NE(action(w, "&Import Theme..."), nullptr);
    bool asked = false;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        poll.stop();
        asked = dialog->windowTitle() == "Import Theme";
        dialog->reject();
    });
    poll.start(20);
    action(w, "&Import Theme...")->trigger();
    EXPECT_TRUE(waitUntil([&] { return asked; }));
}

TEST_F(ThemeImports, Inv6TheThemeOnScreenIsRepainted) {
    own("mine.json", sound("Mine", "#111213"));
    Themes::reload();
    {   // an auto-profile shows a theme that is not the saved one
        Config cfg;
        cfg.setTheme("Nord");
        cfg.setProfiles({{"p", QJsonObject{{"theme", "Mine"}, {"opacity", 0.5}}}});
        cfg.setAutoProfileRules({QJsonObject{{"pattern", "."}, {"type", "cwd"}, {"profile", "p"}}});
    }
    MainWindow w;
    w.show();
    ASSERT_TRUE(waitUntil([] { return qApp->styleSheet().contains("#111213", Qt::CaseInsensitive); }));
    const auto *pane = w.findChild<TerminalWidget *>();
    ASSERT_NE(pane, nullptr);
    ASSERT_NEAR(pane->backgroundOpacity(), 0.5, 0.01);
    answer(w, shared("mine.json", sound("Mine", "#212223")), "Replace", false);
    EXPECT_NEAR(pane->backgroundOpacity(), 0.5, 0.01) << "the profile's";
    EXPECT_TRUE(qApp->styleSheet().contains("#212223", Qt::CaseInsensitive));
    EXPECT_EQ(Config().theme(), "Nord");
}
