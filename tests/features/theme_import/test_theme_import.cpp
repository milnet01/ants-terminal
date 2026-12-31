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
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTimer>

#include <gtest/gtest.h>

#include <fcntl.h>
#include <functional>
#include <initializer_list>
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

QAction *action(const MainWindow &window, const QString &text) {
    for (QAction *item : window.findChildren<QAction *>())
        if (item->text() == text) return item;
    return nullptr;
}

QPushButton *button(const QDialog &dialog, const QString &text) {
    for (QPushButton *item : dialog.findChildren<QPushButton *>())
        if (item->text().remove('&') == text) return item;
    return nullptr;
}

QAbstractButton *cancelButton(const QDialog &dialog) {
    if (const auto *box = qobject_cast<const QMessageBox *>(&dialog)) return box->button(QMessageBox::Cancel);
    const auto *buttons = dialog.findChild<QDialogButtonBox *>();
    return buttons ? buttons->button(QDialogButtonBox::Cancel) : nullptr;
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

    static void report(MainWindow &w, const QString &file, const std::function<void(QDialog &)> &inspect) {
        bool handled = false;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, [&] {
            QPointer box = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!box || box->windowTitle() != "Import Theme") return;
            poll.stop();
            inspect(*box);
            if (QDialog *still = box.data()) {
                if (still->isVisible()) still->reject();
            }
            handled = true;
        });
        poll.start(0);
        ASSERT_TRUE(QMetaObject::invokeMethod(&w, "importTheme", Q_ARG(QString, file)));
        EXPECT_TRUE(waitUntil([&] { return handled; })) << "Import Theme did not show its report";
    }

    static QString answer(MainWindow &w, const QString &file, const QString &text, bool useIt = true) {
        QString asked;
        report(w, file, [&](QDialog &box) {
            if (const auto *message = qobject_cast<const QMessageBox *>(&box))
                asked = message->text() + '\n' + message->informativeText();
            else if (const auto *label = box.findChild<QLabel *>("themeImportReport"))
                asked = label->text();
            if (auto *check = box.findChild<QCheckBox *>()) check->setChecked(useIt);
            auto *item = button(box, text);
            ASSERT_NE(item, nullptr) << "no button " << text.toStdString();
            item->click();
        });
        return asked;
    }

    static void save(MainWindow &window, const QString &path, const std::function<void(QFileDialog &)> &inspect,
                     const std::function<void(QMessageBox &)> &answer = {}) {
        auto *saveAction = action(window, "Save Current Theme As...");
        ASSERT_NE(saveAction, nullptr) << "View → Themes needs Save Current Theme As...";
        bool picked = false;
        bool asked = false;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, [&] {
            if (auto *chooser = qobject_cast<QFileDialog *>(QApplication::activeModalWidget()); chooser && !picked) {
                picked = true;
                inspect(*chooser);
                chooser->selectFile(path);
                QMetaObject::invokeMethod(chooser, "accept");
            } else if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); box && picked) {
                poll.stop();
                asked = true;
                if (answer) answer(*box);
                else {
                    ADD_FAILURE() << "Unexpected save question: " << box->text().toStdString();
                    box->reject();
                }
            }
        });
        poll.start(0);
        saveAction->trigger();
        EXPECT_TRUE(waitUntil([&] { return picked && !QApplication::activeModalWidget(); }))
            << "Save Current Theme As did not finish";
        EXPECT_EQ(asked, bool(answer)) << "Save question for " << path.toStdString();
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

TEST_F(ThemeImports, Inv7SaveReadsBackWithTheSameColours) {
    const ThemeFile original = Themes::readFile(own("mine.json", sound("Mine", "#161718")));
    ASSERT_TRUE(original.theme.has_value()) << original.refusal.toStdString();
    Themes::reload();
    Config().setTheme("Mine");
    MainWindow window;
    const QString path = m_box.tmp.filePath("Sea.green.json");
    save(window, path, [](const QFileDialog &chooser) {
        EXPECT_EQ(chooser.directory().absolutePath(), QDir::homePath());
        EXPECT_EQ(QFileInfo(chooser.selectedFiles().value(0)).fileName(), "Mine copy.json");
    });

    const ThemeFile saved = Themes::readFile(path);
    ASSERT_TRUE(saved.theme.has_value()) << saved.refusal.toStdString();
    EXPECT_EQ(saved.theme->name, "Sea.green");
    EXPECT_EQ(saved.notes, original.notes);
    const QJsonObject json = QJsonDocument::fromJson(saved.json).object();
    const Theme &theme = *original.theme;
    for (const auto &[key, field] : std::initializer_list<std::pair<QString, QColor Theme::*>>{
             {"bg_primary", &Theme::bgPrimary}, {"bg_secondary", &Theme::bgSecondary},
             {"text_primary", &Theme::textPrimary}, {"text_secondary", &Theme::textSecondary},
             {"accent", &Theme::accent}, {"border", &Theme::border}, {"cursor", &Theme::cursor}}) {
        EXPECT_EQ(json.value(key).toString(), (theme.*field).name()) << key.toStdString();
        EXPECT_EQ((*saved.theme).*field, theme.*field) << key.toStdString();
    }
    const QJsonArray ansi = json.value("ansi").toArray();
    ASSERT_EQ(ansi.size(), 16) << "the saved ANSI palette";
    for (int i = 0; i < 16; ++i) {
        EXPECT_EQ(ansi.at(i).toString(), theme.ansi[i].name()) << "saved ANSI colour " << i;
        EXPECT_EQ(saved.theme->ansi[i], theme.ansi[i]) << "loaded ANSI colour " << i;
    }
}

TEST_F(ThemeImports, Inv7SaveRefusesTheSameNameAsImport) {
    MainWindow window;
    const QString path = m_box.tmp.filePath("Two  spaces.json");
    const QString refusal = ThemeImport::plan(shared("bad-name.json", sound("Two  spaces"))).refusal;
    ASSERT_FALSE(refusal.isEmpty()) << "Import should refuse the doubled space";
    save(window, path, [](const QFileDialog &) {}, [&](QMessageBox &box) {
        EXPECT_TRUE((box.text() + box.informativeText()).contains(refusal)) << box.text().toStdString();
        box.accept();
    });
    EXPECT_FALSE(QFileInfo::exists(path)) << path.toStdString();
}

TEST_F(ThemeImports, Inv8AddsJsonBeforeAskingToOverwrite) {
    MainWindow window;
    const QString path = shared("Copy.json", "keep these bytes");
    const auto choose = [](const QFileDialog &) {};
    save(window, path.chopped(5), choose, [](QMessageBox &box) { box.reject(); });
    EXPECT_EQ(ants_test::slurpBytes(path), "keep these bytes");
    save(window, path.chopped(5), choose, [](QMessageBox &box) {
        auto *yes = box.button(QMessageBox::Yes);
        ASSERT_NE(yes, nullptr) << "a way to confirm the overwrite";
        yes->click();
    });
    EXPECT_EQ(ThemeImport::plan(path).name, "Copy") << "the file with the .json extension";
    EXPECT_FALSE(QFileInfo::exists(path.chopped(5))) << "no file without the extension";
}

TEST_F(ThemeImports, Inv8SavingInTheUserFolderReloadsBothMenus) {
    MainWindow window, other;
    ASSERT_TRUE(QDir().mkpath(Themes::userDir()));
    save(window, QDir(Themes::userDir()).filePath("Local.copy"), [](const QFileDialog &) {});
    EXPECT_NE(action(window, "Local.copy"), nullptr) << "the saving window's menu";
    EXPECT_NE(action(other, "Local.copy"), nullptr) << "the other window's menu";
}

TEST_F(ThemeImports, Inv9TryOnAndOffOnlyRepaintsThisWindow) {
    Config().setTheme("Nord");
    MainWindow window, other;
    auto *pane = window.findChild<TerminalWidget *>();
    auto *otherPane = other.findChild<TerminalWidget *>();
    ASSERT_NE(pane, nullptr);
    ASSERT_NE(otherPane, nullptr);
    const QColor before = pane->grid()->defaultBg();
    const QColor otherBefore = otherPane->grid()->defaultBg();
    const QString appStyle = qApp->styleSheet();
    pane->setBackgroundOpacity(0.5);
    report(window, shared("try.json", sound("Nord", "#111213")), [&](QDialog &box) {
        auto *tryIt = button(box, "Try It");
        ASSERT_NE(tryIt, nullptr) << "Try It is missing from the import report";
        ASSERT_TRUE(tryIt->isCheckable()) << "Try It must be a toggle";
        tryIt->click();
        ASSERT_TRUE(box.isVisible()) << "Try It must leave the report open";
        EXPECT_EQ(pane->grid()->defaultBg(), QColor("#111213")) << "Try It is on";
        EXPECT_EQ(otherPane->grid()->defaultBg(), otherBefore) << "the other window";
        EXPECT_EQ(qApp->styleSheet(), appStyle) << "the shared stylesheet";
        EXPECT_NEAR(pane->backgroundOpacity(), 0.5, 0.01) << "while trying";
        tryIt->click();
        EXPECT_EQ(pane->grid()->defaultBg(), before) << "Try It is off";
        EXPECT_NEAR(pane->backgroundOpacity(), 0.5, 0.01) << "after trying";
    });
    report(window, shared("refused.json", "[]"), [](QDialog &box) {
        EXPECT_EQ(button(box, "Try It"), nullptr) << "a refused file";
    });
}

TEST_F(ThemeImports, Inv9EveryCloseRestoresTheTheme) {
    // A new shell may still be running its startup programs, and the window
    // asks before closing over a program.
    Config().setConfirmCloseWithProcesses(false);
    const QString file = shared("try.json", sound("Candidate", "#111213"));
    for (const QString &way : QStringList{"Cancel", "Escape", "Close", "Parent", "Shutdown save", "Quit"}) {
        MainWindow window;
        window.show();
        auto *pane = window.findChild<TerminalWidget *>();
        ASSERT_NE(pane, nullptr) << way.toStdString();
        const QColor before = pane->grid()->defaultBg();
        report(window, file, [&](QDialog &box) {
            auto *tryIt = button(box, "Try It");
            ASSERT_NE(tryIt, nullptr) << way.toStdString();
            tryIt->click();
            ASSERT_EQ(pane->grid()->defaultBg(), QColor("#111213")) << way.toStdString();
            if (way == "Cancel") {
                auto *cancel = cancelButton(box);
                ASSERT_NE(cancel, nullptr) << way.toStdString();
                cancel->click();
            }
            if (way == "Escape") {
                QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(&box, &escape);
            }
            if (way == "Close") box.close();
            if (way == "Parent") {
                EXPECT_TRUE(window.close()) << way.toStdString();
            }
            if (way == "Shutdown save") window.saveSessionsForShutdown();
            if (way == "Quit") {
                EXPECT_TRUE(QMetaObject::invokeMethod(qApp, "aboutToQuit")) << way.toStdString();
            }
            EXPECT_FALSE(box.isVisible()) << way.toStdString();
            EXPECT_EQ(pane->grid()->defaultBg(), before) << way.toStdString();
        });
    }
}

TEST_F(ThemeImports, Inv10TryingDoesNotWriteAndAddingHonoursTheCheckbox) {
    Config().setTheme("Nord");
    MainWindow window;
    auto *pane = window.findChild<TerminalWidget *>();
    ASSERT_NE(pane, nullptr);
    const QColor before = pane->grid()->defaultBg();
    const QString file = shared("try.json", sound("Candidate", "#111213"));
    const QStringList namesBefore = Themes::names();
    for (bool useIt : {false, true}) {
        const QByteArray configBefore = ants_test::slurpBytes(Config::configPath());
        report(window, file, [&](QDialog &box) {
            auto *tryIt = button(box, "Try It");
            ASSERT_NE(tryIt, nullptr);
            tryIt->click();
            EXPECT_EQ(pane->grid()->defaultBg(), QColor("#111213")) << "the candidate is visible";
            EXPECT_EQ(ants_test::slurpBytes(Config::configPath()), configBefore) << "config changed during Try It";
            EXPECT_EQ(files().size(), useIt ? 1 : 0) << "theme files changed during Try It";
            EXPECT_EQ(Themes::names().contains("Candidate"), useIt) << "Themes::all changed during Try It";
            if (!useIt) {
                EXPECT_EQ(Themes::names(), namesBefore);
            }
            auto *check = box.findChild<QCheckBox *>();
            ASSERT_NE(check, nullptr) << "Use it now is missing";
            check->setChecked(useIt);
            auto *agree = button(box, useIt ? "Replace" : "Add");
            ASSERT_NE(agree, nullptr);
            agree->click();
        });
        EXPECT_EQ(pane->grid()->defaultBg(), useIt ? QColor("#111213") : before) << "Use it now = " << useIt;
        EXPECT_EQ(Config().theme(), useIt ? "Candidate" : "Nord");
    }
}

TEST_F(ThemeImports, Inv10AnotherWindowsNewChoiceWins) {
    const QString file = shared("try.json", sound("Candidate", "#111213"));
    for (const QString &starting : QStringList{"Dark", "Nord"}) {
        Config().setTheme(starting);
        MainWindow window, other;
        auto *pane = window.findChild<TerminalWidget *>();
        ASSERT_NE(pane, nullptr);
        auto *nord = action(other, "Nord");
        ASSERT_NE(nord, nullptr);
        report(window, file, [&](QDialog &box) {
            auto *tryIt = button(box, "Try It");
            ASSERT_NE(tryIt, nullptr) << "Try It starting from " << starting.toStdString();
            tryIt->click();
            ASSERT_EQ(pane->grid()->defaultBg(), QColor("#111213"));
            nord->trigger();
            EXPECT_TRUE(waitUntil([&] { return pane->grid()->defaultBg() == Themes::byName("Nord").bgPrimary; }))
                << "the importing window missed the other window's choice from " << starting.toStdString();
            auto *cancel = cancelButton(box);
            ASSERT_NE(cancel, nullptr);
            cancel->click();
            EXPECT_EQ(pane->grid()->defaultBg(), Themes::byName("Nord").bgPrimary) << "after closing the report";
            EXPECT_EQ(Config().theme(), "Nord");
        });
    }
}
