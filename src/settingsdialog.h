// The Settings window.

#pragma once

#include <QDialog>
#include <QTabWidget>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QSlider>
#include <QFontComboBox>
#include <QTableWidget>
#include <QKeySequenceEdit>
#include <QPushButton>
#include <QLabel>
#include <QJsonObject>
#include <QList>
#include <QMap>

#include <span>

class Config;
class QFormLayout;

class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    // Lightweight plugin display struct — decouples SettingsDialog from
    // pluginmanager.h (which pulls in luaengine.h and the Lua-gated build).
    // MainWindow translates its PluginInfo list into this form before
    // handing it to the dialog.
    struct PluginDisplay {
        QString folder;       // its folder's name, the key of the on/off switch
        bool enabled = true;
        QString name;
        QString version;
        QString description;
        QString author;
        QStringList permissions;
    };

    explicit SettingsDialog(Config *config, QWidget *parent = nullptr);
    void showForgetResult(bool ok);

    // Populate the Plugins tab. Must be called before show() (or the tab
    // will display "no plugins discovered"). Tab is always present; empty
    // list just changes the message.
    void setPlugins(const QList<PluginDisplay> &plugins);

    // ANTS-6979 — the patterns of one tab that would not be saved, one
    // line each naming the tab, the pattern and why. Empty when all are
    // usable (an empty pattern counts as usable).
    static QStringList unusablePatterns(const QString &tabName,
                                        const QStringList &patterns);

signals:
    void settingsChanged();
    void forgetCommandsRequested();

private:
    void setupGeneralTab(QWidget *tab);
    // ANTS-5570 — the workflow-pack switch, its warning and status line.
    void addWorkflowPackRow(QWidget *tab, QFormLayout *layout);
    void setupAppearanceTab(QWidget *tab);
    void setupTerminalTab(QWidget *tab);
    void setupAiTab(QWidget *tab);
    void setupHighlightsTab(QWidget *tab);
    void setupTriggersTab(QWidget *tab);
    void setupKeybindingsTab(QWidget *tab);
    void setupProfilesTab(QWidget *tab);
    void setupPluginsTab(QWidget *tab);
    void populatePluginsTab();

    void loadSettings();
    // ANTS-7404 — one row per General-tab checkbox setting; loadGeneral and
    // applySettings walk it, so a new one cannot miss either.
    struct GeneralCheck;
    static std::span<const GeneralCheck> generalChecks();
    // Shows `from`'s General-tab values: loadSettings passes the live
    // config, Restore Defaults passes Config::defaults().
    void loadGeneral(const Config &from);
    // ANTS-6979 — false, after a warning, when a Highlights or Triggers
    // pattern would not be saved; OK and Apply then save nothing.
    bool patternsSaveable();
    void applySettings();
    // The settings as the dialog's widgets show them, over the ones it was
    // loaded with. Plugin rows are not in it.
    QJsonObject formValues() const;
    QJsonObject m_loadedConfig;   // the settings loadSettings() read
    QJsonObject m_loadedForm;     // formValues() then, or at the last Apply
    void addHighlightRow(const QString &pattern = {}, const QString &fg = "#FF0000",
                         const QString &bg = {}, bool enabled = true);
    void addTriggerRow(const QString &pattern = {}, const QString &actionType = "notify",
                       const QString &actionValue = {}, bool enabled = true);

    Config *m_config;
    QTabWidget *m_tabs;

    // General
    QComboBox *m_shellCombo;
    QLineEdit *m_shellCustom;
    QCheckBox *m_sessionPersistence;
    QCheckBox *m_sessionLogging;
    QSpinBox *m_sessionLogKeepDays;
    QCheckBox *m_autoCopy;
    QCheckBox *m_menuAccessKeys;  // ANTS-6813
    QCheckBox *m_confirmDangerousPaste;
    QCheckBox *m_backgroundClipboardWrites;  // ANTS-8108
    QCheckBox *m_confirmCloseWithProcesses;
    QCheckBox *m_updateCheckOnStartup = nullptr;  // ANTS-5560
    QLineEdit *m_editorCmd;
    QLineEdit *m_imagePasteDir;
    QComboBox *m_tabTitleFormat;
    QSpinBox *m_notificationTimeout = nullptr;    // status-bar toast timeout
    QPushButton *m_installClaudeHooksBtn = nullptr;
    QLabel *m_claudeHooksStatus = nullptr;
    QPushButton *m_installClaudeGitContextBtn = nullptr;
    QLabel *m_claudeGitContextStatus = nullptr;
    QPushButton *m_installHookPackBtn = nullptr;  // ANTS-6708
    QLabel *m_hookPackStatus = nullptr;
    // Per-tab Claude activity glyph gate. See Config::claudeTabStatusIndicator.
    QCheckBox *m_claudeTabStatusIndicator = nullptr;
    // ANTS-5754 — show or hide the status-bar model-suggestion chip.
    QCheckBox *m_claudeModelSuggestionChip = nullptr;
    // ANTS-1974 — home/baseline tier dropdown (haiku|sonnet|opus).
    QComboBox *m_claudeAutoModelHomeTier = nullptr;
    QComboBox *m_claudeWaitAlerts = nullptr;
    QCheckBox *m_sessionManagerEnabled = nullptr;
    QSpinBox *m_sessionWarnMb = nullptr;
    QSpinBox *m_sessionCriticalMb = nullptr;
    QCheckBox *m_sessionAutoPark = nullptr;
    QSpinBox *m_sessionMinIdle = nullptr;
    QSpinBox *m_sessionBusyCpu = nullptr;
    QCheckBox *m_claudeTokensSavedChip    = nullptr;  // ANTS-3572
    QCheckBox *m_claudeUpdateBeforeSession = nullptr; // ANTS-7844
    QCheckBox *m_claudeMaskSecrets = nullptr;         // ANTS-7225
    QCheckBox *m_claudeWarnRepeats = nullptr;         // ANTS-5164
    QCheckBox *m_claudeTurnSnapshots = nullptr;       // ANTS-5171
    // ANTS-1901 — master on/off toggle for the whole Ants MCP
    // integration (default on). When off it greys the controls
    // mirrorMcpMaster in settingsdialog.cpp lists.
    QCheckBox *m_claudeMcpEnabled = nullptr;
    // ANTS-1897 — master toggle for the MCP discoverability hook.
    QCheckBox *m_claudeMcpOrientation = nullptr;
    // ANTS-2085 — terse-by-default for Ants MCP read replies (default on).
    QCheckBox *m_claudeMcpTerse = nullptr;
    // ANTS-2094 — offload large MCP read bodies to a head+pointer (default on).
    QCheckBox *m_claudeMcpOffload = nullptr;
    QSpinBox  *m_claudeContextWarn = nullptr;     // ANTS-5174, percent
    QSpinBox  *m_claudeContextWindow = nullptr;   // context meter's window, tokens
    void installClaudeHooks();
    void refreshClaudeHooksStatus();
    void installClaudeGitContextHook();
    void refreshClaudeGitContextStatus();
    void installHookPack();
    void refreshHookPackStatus();

    // Appearance
    QFontComboBox *m_fontFamily;
    QSpinBox *m_fontSize;
    QComboBox *m_themeCombo;
    QLabel *m_themeNote;  // ANTS-7047 — why the theme picker is greyed
    QSlider *m_opacitySlider;
    QLabel *m_opacityLabel;
    QCheckBox *m_backgroundBlur;
    QSpinBox *m_paddingSpinner;
    // ANTS-6742 — open at a fixed columns × rows.
    QCheckBox *m_fixedWindowSize;
    QSpinBox *m_windowColumns;
    QSpinBox *m_windowRows;
    QLineEdit *m_badgeEdit;
    QCheckBox *m_autoColorScheme;
    QComboBox *m_darkThemeCombo;
    QComboBox *m_lightThemeCombo;

    // Terminal
    QSpinBox *m_scrollbackLines;
    QSpinBox *m_scrollbackMaxMib;  // ANTS-4534
    QCheckBox *m_showCommandMarks;
    QCheckBox *m_rememberCommands;
    QLabel *m_forgetResult;
    QCheckBox *m_quakeMode;
    QLineEdit *m_quakeHotkey;

    // AI
    QCheckBox *m_aiEnabled;
    QLineEdit *m_aiEndpoint;
    QLineEdit *m_aiApiKey;
    QLineEdit *m_aiModel;
    QSpinBox *m_aiContextLines;

    // Highlights
    QTableWidget *m_highlightTable;

    // Triggers
    QTableWidget *m_triggerTable;

    // Keybindings
    QTableWidget *m_keybindingTable;

    // Profiles
    QComboBox *m_profileCombo;
    QLineEdit *m_profileName;
    QPushButton *m_profileSave;
    QPushButton *m_profileDelete;
    QPushButton *m_profileLoad;
    // Pending (uncommitted) profile state — Save/Delete buttons stage
    // edits here so Cancel can roll back. Initialized from m_config in
    // loadSettings(); committed back via applySettings(). Without
    // staging, Save/Delete bypassed the OK/Cancel pattern entirely.
    QJsonObject m_pendingProfiles;
    QString     m_pendingActiveProfile;

    // Plugins — manifest v2 capability audit UI (0.6.11)
    // m_pluginsContainer holds the scrollable vertical list of plugin
    // group boxes that is rebuilt whenever setPlugins() is called.
    // m_pluginPermissionChecks maps plugin name → (permission → checkbox)
    // so applySettings() can collect granted permissions without re-parsing
    // the layout.
    QWidget *m_pluginsContainer = nullptr;
    QLabel *m_pluginsEmptyLabel = nullptr;
    QList<PluginDisplay> m_plugins;
    QMap<QString, QMap<QString, QCheckBox *>> m_pluginPermissionChecks;
    QMap<QString, QCheckBox *> m_pluginEnabledChecks;   // by PluginDisplay::folder
};
