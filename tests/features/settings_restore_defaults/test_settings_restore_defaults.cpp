// Feature-conformance test for spec.md —
//
// Source-grep test. Every primary tab must declare a Restore
// Defaults QPushButton with a stable objectName, and the reset
// slot must mutate widgets only (no m_config-> calls inside the
// reset lambda body).

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"

#include "claudesessionrequest.h"
#include "config.h"
#include "settingsdialog.h"
#include "workflowpack.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>

#include <functional>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"
#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#  error "SRC_SETTINGSDIALOG_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




using ants_test::contains;

// Locate the restore-defaults lambda body for a given objectName.
// We anchor on `setObjectName(QStringLiteral("<name>"))` and walk
// to the next `connect(...)`'s lambda body.
std::string extractResetLambda(const std::string &src,
                               const std::string &objectName) {
    const std::string anchor = "setObjectName(QStringLiteral(\""
                             + objectName + "\"))";
    const size_t a = src.find(anchor);
    if (a == std::string::npos) return {};
    // Find next "[this]() {" after the anchor, which is the reset
    // lambda body.
    const size_t lambda = src.find("[this]() {", a);
    if (lambda == std::string::npos) return {};
    return ants_test::slurpFunctionBody(src.substr(lambda), "[this]() {");
}

}  // namespace

static int runMain() {
    expect_reset();
    const std::string src = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);

    // I1 — every primary tab declares its Restore Defaults button.
    expect(contains(src,
               "setObjectName(QStringLiteral(\"restoreDefaultsGeneral\"))"),
           "I1/general-restore-defaults-button");
    expect(contains(src,
               "setObjectName(QStringLiteral(\"restoreDefaultsAppearance\"))"),
           "I1/appearance-restore-defaults-button");
    expect(contains(src,
               "setObjectName(QStringLiteral(\"restoreDefaultsTerminal\"))"),
           "I1/terminal-restore-defaults-button");
    expect(contains(src,
               "setObjectName(QStringLiteral(\"restoreDefaultsAi\"))"),
           "I1/ai-restore-defaults-button");

    // I2 — each tab's reset slot resets the documented controls.
    {
        const std::string body = extractResetLambda(src, "restoreDefaultsGeneral");
        expect(!body.empty(), "extract/general-reset-body");
        // ANTS-7404 — the loader opening the dialog uses; the
        // GeneralTabRestoresEverySetting test checks every control.
        expect(contains(body, "loadGeneral(Config::defaults())"),
               "I2/general-loads-defaults");
        // I3 — no m_config-> in the reset body.
        expect(!contains(body, "m_config->"),
               "I3/general-reset-no-direct-config-write");
    }
    {
        const std::string body = extractResetLambda(src, "restoreDefaultsAppearance");
        expect(!body.empty(), "extract/appearance-reset-body");
        expect(contains(body, "m_fontSize->setValue(defaults.fontSize())"),
               "I2/appearance-resets-fontSize");
        expect(contains(body, "m_themeCombo->setCurrentText(defaults.theme())"),
               "I2/appearance-resets-theme");
        expect(contains(body, "m_opacitySlider->setValue(static_cast<int>(defaults.opacity() * 100))"),
               "I2/appearance-resets-opacity");
        expect(contains(body, "m_paddingSpinner->setValue(defaults.terminalPadding())"),
               "I2/appearance-resets-padding");
        expect(!contains(body, "m_config->"),
               "I3/appearance-reset-no-direct-config-write");
    }
    {
        const std::string body = extractResetLambda(src, "restoreDefaultsTerminal");
        expect(!body.empty(), "extract/terminal-reset-body");
        expect(contains(body, "m_scrollbackLines->setValue(defaults.scrollbackLines())"),
               "I2/terminal-resets-scrollback");
        expect(contains(body, "m_showCommandMarks->setChecked(defaults.showCommandMarks())"),
               "I2/terminal-resets-showCommandMarks");
        expect(contains(body, "m_quakeMode->setChecked(defaults.quakeMode())"),
               "I2/terminal-resets-quakeMode");
        expect(contains(body, "m_quakeHotkey->setText(defaults.quakeHotkey())"),
               "I2/terminal-resets-quakeHotkey");
        expect(!contains(body, "m_config->"),
               "I3/terminal-reset-no-direct-config-write");
    }
    {
        const std::string body = extractResetLambda(src, "restoreDefaultsAi");
        expect(!body.empty(), "extract/ai-reset-body");
        expect(contains(body, "m_aiEnabled->setChecked(defaults.aiEnabled())"),
               "I2/ai-resets-aiEnabled");
        expect(contains(body, "m_aiModel->setText(defaults.aiModel())"),
               "I2/ai-resets-aiModel");
        expect(contains(body, "m_aiContextLines->setValue(defaults.aiContextLines())"),
               "I2/ai-resets-aiContextLines");
        expect(!contains(body, "m_config->"),
               "I3/ai-reset-no-direct-config-write");
    }

    return expect_finish();
}

TEST(SettingsRestoreDefaults, Main) {
    ASSERT_EQ(0, runMain());
}

namespace {

// Opens the dialog on a fresh config, lets `edit` change the General tab,
// presses Apply and returns the config file Apply wrote.
QJsonObject applyGeneral(const std::function<void(QWidget *general)> &edit) {
    QFile::remove(Config::configPath());
    Config cfg;
    SettingsDialog dlg(&cfg);
    auto *tabs = dlg.findChild<QTabWidget *>();
    if (!tabs) return {};
    QWidget *general = nullptr;
    for (int i = 0; i < tabs->count(); ++i) {
        if (tabs->tabText(i) == QLatin1String("General"))
            general = qobject_cast<QScrollArea *>(tabs->widget(i))->widget();
    }
    if (!general) return {};
    edit(general);
    dlg.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply)->click();
    QFile f(Config::configPath());
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

}  // namespace

// ANTS-7970 — each add-on switch's row takes its answer from the runner the
// window keeps. Only the answer is emitted, so no claude command runs.
TEST(SettingsRestoreDefaults, AddOnSwitchRowsFollowTheirRunner) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("HOME", tmp.path().toUtf8());
    guard.setEnv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    guard.setEnv("XDG_DATA_HOME", (tmp.path() + "/data").toUtf8());

    Config cfg;
    QWidget window;
    SettingsDialog dlg(&cfg, &window);
    const auto follows = [&dlg](auto *runner, const char *name) {
        ASSERT_NE(runner, nullptr) << name;
        auto *check = dlg.findChild<QCheckBox *>(QLatin1String(name));
        ASSERT_NE(check, nullptr) << name;
        check->setEnabled(false);
        const QString answer = QStringLiteral("answer for ") + QLatin1String(name);
        emit runner->finished(true, answer);
        EXPECT_TRUE(check->isChecked()) << name;
        EXPECT_TRUE(check->isEnabled()) << name;
        int shown = 0;
        for (auto *label : dlg.findChildren<QLabel *>())
            shown += label->text() == answer;
        EXPECT_EQ(shown, 1) << name;
    };
    follows(window.findChild<ReplyPagesSwitch *>(), "replyPagesSwitch");
    follows(window.findChild<WorkflowPackSwitch *>(), "workflowPackSwitch");
}

// ANTS-7404 — Restore Defaults puts back every General-tab setting: change
// every control, restore, apply, and nothing is saved, as from an untouched one.
TEST(SettingsRestoreDefaults, GeneralTabRestoresEverySetting) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("HOME", tmp.path().toUtf8());
    guard.setEnv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    guard.setEnv("XDG_DATA_HOME", (tmp.path() + "/data").toUtf8());

    // ANTS-8090 — Apply saves only what was changed.
    EXPECT_TRUE(applyGeneral([](QWidget *) {}).isEmpty());

    int changed = 0;
    bool sawSwitches = false;
    const auto changeAll = [&](QWidget *general) {
        // These two install or remove Claude Code add-ons when toggled.
        const QStringList actions = {QStringLiteral("replyPagesSwitch"),
                                     QStringLiteral("workflowPackSwitch")};
        int actionsSeen = 0;
        for (auto *box : general->findChildren<QCheckBox *>()) {
            if (actions.contains(box->objectName())) { ++actionsSeen; continue; }
            box->setChecked(!box->isChecked());
            ++changed;
        }
        sawSwitches = actionsSeen == actions.size();
        for (auto *spin : general->findChildren<QSpinBox *>()) {
            spin->setValue(spin->value() == spin->minimum() ? spin->maximum() : spin->minimum());
            ++changed;
        }
        for (auto *edit : general->findChildren<QLineEdit *>()) {
            if (edit->parent() && qobject_cast<QSpinBox *>(edit->parent())) continue;
            edit->setText(QStringLiteral("changed-by-test"));
            ++changed;
        }
        for (auto *combo : general->findChildren<QComboBox *>()) {
            combo->setCurrentIndex((combo->currentIndex() + 1) % combo->count());
            ++changed;
        }
    };
    EXPECT_GT(applyGeneral(changeAll).size(), 15) << "the changes are saved without the restore";
    changed = 0;
    const QJsonObject restored = applyGeneral([&](QWidget *general) {
        changeAll(general);
        general->findChild<QPushButton *>(QStringLiteral("restoreDefaultsGeneral"))->click();
    });
    ASSERT_TRUE(sawSwitches) << "the add-on switches have no objectName; the test would toggle them";
    EXPECT_GT(changed, 20);

    EXPECT_TRUE(restored.isEmpty()) << "not restored: "
                                    << restored.keys().join(", ").toStdString();
}

// ANTS-8090 — a dialog left open while config.json changes saves what the user
// changed in it, and leaves the other change alone.
TEST(SettingsRestoreDefaults, Ants8090ApplyKeepsAChangeMadeElsewhere) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("HOME", tmp.path().toUtf8());
    guard.setEnv("XDG_CONFIG_HOME", (tmp.path() + "/config").toUtf8());
    Config cfg;
    cfg.setOpacity(0.9);
    SettingsDialog dlg(&cfg);

    Config otherWindow;
    otherWindow.setOpacity(0.5);
    otherWindow.setScrollbackLines(12345);
    ASSERT_TRUE(cfg.reload());

    // The user's own edit: the first shortcut is cleared.
    auto *table = [&dlg]() -> QTableWidget * {
        for (auto *t : dlg.findChildren<QTableWidget *>())
            if (t->rowCount() == Config::defaultKeybindings().size()) return t;
        return nullptr;
    }();
    ASSERT_NE(table, nullptr);
    qobject_cast<QKeySequenceEdit *>(table->cellWidget(0, 1))->clear();
    auto *apply = dlg.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply);
    apply->click();

    const QString action = Config::defaultKeybindings().at(0).first;
    for (const Config &c : {Config(), cfg}) {
        EXPECT_DOUBLE_EQ(c.opacity(), 0.5);
        EXPECT_EQ(c.scrollbackLines(), 12345);
        EXPECT_EQ(c.keybinding(action), QString()) << "the cleared shortcut came back";
    }
    EXPECT_EQ(cfg.rawData().value("keybindings").toObject().size(), 1)
        << "shortcuts nobody touched were pinned";
}

// ANTS-8058 — Settings → Plugins turns a plugin off and on.
TEST(SettingsRestoreDefaults, Ants8058ThePluginsTabHasAnOnOffSwitch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    Config cfg;
    SettingsDialog dlg(&cfg);
    SettingsDialog::PluginDisplay one, two;
    one.folder = one.name = QStringLiteral("one");
    two.folder = QStringLiteral("two");
    two.name = QStringLiteral("Second");   // the manifest may name it otherwise
    dlg.setPlugins({one, two});
    const auto boxes = [&dlg] {
        QList<QCheckBox *> out;
        for (QCheckBox *box : dlg.findChildren<QCheckBox *>())
            if (box->text() == QLatin1String("Enabled") && box->parentWidget()->inherits("QGroupBox"))
                out << box;
        return out;
    };
    ASSERT_EQ(boxes().size(), 2);
    auto *apply = dlg.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Apply);
    apply->click();
    EXPECT_FALSE(cfg.rawData().contains(QStringLiteral("disabled_plugins"))) << "no switch moved";

    boxes().at(1)->setChecked(false);
    apply->click();
    EXPECT_EQ(cfg.disabledPlugins(), QStringList{QStringLiteral("two")});
    EXPECT_TRUE(cfg.enabledPlugins().isEmpty()) << "a plugin added later still loads";
    boxes().at(1)->setChecked(true);
    apply->click();
    EXPECT_TRUE(cfg.disabledPlugins().isEmpty());

    // With a hand-written list, turning one on adds it.
    QJsonObject raw = cfg.rawData();
    raw[QStringLiteral("enabled_plugins")] = QJsonArray{QStringLiteral("one")};
    cfg.setRawData(raw);
    cfg.setPluginEnabled(QStringLiteral("two"), true);
    EXPECT_EQ(cfg.enabledPlugins(), (QStringList{QStringLiteral("one"), QStringLiteral("two")}));
}

// ANTS-8142 — a plugin's description is drawn in the theme's text colour.
TEST(SettingsRestoreDefaults, Ants8142ThePluginDescriptionFollowsTheTheme) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    qApp->setStyleSheet(QStringLiteral("QLabel { color: #cdd6f4; }"));
    Config cfg;
    SettingsDialog dlg(&cfg);
    SettingsDialog::PluginDisplay one;
    one.folder = one.name = QStringLiteral("one");
    one.description = QStringLiteral("Says hello");
    dlg.setPlugins({one});
    QLabel *description = nullptr;
    for (QLabel *label : dlg.findChildren<QLabel *>())
        if (label->text() == one.description) description = label;
    ASSERT_NE(description, nullptr);
    description->ensurePolished();
    EXPECT_EQ(description->palette().color(QPalette::WindowText), QColor(QStringLiteral("#cdd6f4")));
    qApp->setStyleSheet(QString());
}
