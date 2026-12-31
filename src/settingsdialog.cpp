#include "settingsdialog.h"
#include "auditengine.h"
#include "claudesessionrequest.h"  // ANTS-7912 — ReplyPagesSwitch
#include "claudesetup.h"      // ANTS-5558 — the hook installers
#include "config.h"
#include "configbackup.h"
#include "configpaths.h"
#include "dialogchrome.h"
#include "globalshortcutsportal.h"
#include "mcporientation.h"  // ANTS-1897 — apply toggle immediately on Apply.
#include "mcpprojection.h"   // ANTS-2085 — mcp::setTerseDefault on Apply.
#include "mcpspill.h"        // ANTS-2094 — mcp::setOffloadConfig on Apply.
#include "pluginpermissions.h"
#include "secureio.h"
#include "themes.h"
#include "workflowpack.h"     // ANTS-5570 — WorkflowPackSwitch

#include <QFormLayout>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QColorDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScrollArea>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QMessageBox>
#include <limits>
#include <vector>

SettingsDialog::SettingsDialog(Config *config, QWidget *parent)
    : QDialog(parent), m_config(config) {
    setWindowTitle("Settings");
    setMinimumSize(700, 550);
    // Taller default so the busiest tab (General) shows without an
    // immediate scrollbar; the per-tab scroll areas (below) keep every
    // tab readable at the 550 minimum and on short screens.
    resize(800, 700);

    // ANTS-1242 — frameless + theme-aware TitleBar. m_config is
    // available so we can pull the persisted theme name directly
    // rather than relying on the module-cached active theme.
    auto chrome = DialogChrome::install(
        this, m_config ? m_config->theme() : QString(),
        /*resizable=*/true, QStringLiteral("SettingsDialog"));
    QWidget *content = chrome.contentArea;

    auto *mainLayout = new QVBoxLayout(content);

    m_tabs = new QTabWidget(this);

    // Wrap every tab page in a scroll area so a tab with more rows than
    // fit the current dialog height scrolls instead of compressing its
    // input widgets below their natural height — which clips the text,
    // because QFormLayout distributes the vertical deficit across every
    // row when the page is shorter than the form's minimum. This keeps
    // the form fully readable at any dialog size (ANTS-1980, dialogs.md
    // D5). The
    // Plugins tab keeps its own inner scroll area for the dynamically
    // populated list; the outer wrap is inert there since that inner
    // area already bounds the page height.
    auto addScrollableTab = [this](QWidget *page, const QString &label) {
        auto *scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(page);
        m_tabs->addTab(scroll, label);
    };

    auto *generalTab = new QWidget();
    setupGeneralTab(generalTab);
    addScrollableTab(generalTab, "General");

    auto *appearanceTab = new QWidget();
    setupAppearanceTab(appearanceTab);
    addScrollableTab(appearanceTab, "Appearance");

    auto *terminalTab = new QWidget();
    setupTerminalTab(terminalTab);
    addScrollableTab(terminalTab, "Terminal");

    auto *aiTab = new QWidget();
    setupAiTab(aiTab);
    addScrollableTab(aiTab, "AI Assistant");

    auto *highlightsTab = new QWidget();
    setupHighlightsTab(highlightsTab);
    addScrollableTab(highlightsTab, "Highlights");

    auto *triggersTab = new QWidget();
    setupTriggersTab(triggersTab);
    addScrollableTab(triggersTab, "Triggers");

    auto *keybindingsTab = new QWidget();
    setupKeybindingsTab(keybindingsTab);
    addScrollableTab(keybindingsTab, "Keybindings");

    auto *profilesTab = new QWidget();
    setupProfilesTab(profilesTab);
    addScrollableTab(profilesTab, "Profiles");

    auto *pluginsTab = new QWidget();
    setupPluginsTab(pluginsTab);
    addScrollableTab(pluginsTab, "Plugins");

    mainLayout->addWidget(m_tabs, 1);

    auto *buttonBox = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply, this);
    connect(buttonBox, &QDialogButtonBox::accepted, this, [this]() {
        if (!patternsSaveable()) return;
        applySettings();
        accept();
    });
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttonBox->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this]() {
        if (!patternsSaveable()) return;
        applySettings();
    });
    mainLayout->addWidget(buttonBox);

    loadSettings();

    // ANTS-1150 — connect FIRST, then restore under a QSignalBlocker
    // so the blocker actually defends against the restore writing
    // back through the handler. Order matters: the previous shape
    // (set-then-connect) made the blocker dead defense — no slot
    // existed yet to suppress. Defends two-windows-with-different-
    // tab-counts: window A persisted 5, window B opens with 4 tabs,
    // clamps to 3, blocker prevents B from writing 3 over A's 5.
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int idx) {
        if (m_config) m_config->setSettingsDialogLastTab(idx);
    });
    if (m_config) {
        const int saved = m_config->settingsDialogLastTab();
        const int clamped = qBound(0, saved, m_tabs->count() - 1);
        QSignalBlocker block(m_tabs);
        m_tabs->setCurrentIndex(clamped);
    }
}

namespace {

// The Shell combo's last item; any shell no other item names is custom.
constexpr char kCustomShell[] = "Custom...";

// Selects the item holding `data`; leaves the combo as it is when none does.
void selectData(QComboBox *combo, const QVariant &data) {
    if (const int i = combo->findData(data); i >= 0) combo->setCurrentIndex(i);
}

// ANTS-5570 — the token-cost warning and disclaimer, before the pack goes in.
bool confirmWorkflowPack(QWidget *parent) {
    const QString pack = WorkflowPackSwitch::findPack(WorkflowPackSwitch::defaultPackDirs());
    const QString readme = pack.isEmpty()
        ? QStringLiteral("its README")
        : pack + QStringLiteral("/plugins/ants-workflow/README.md");
    const auto answer = QMessageBox::warning(
        parent, QStringLiteral("Add the Claude Code workflow pack?"),
        QStringLiteral(
            "The pack adds skills, standards and a project skeleton to Claude "
            "Code, in every project.\n\n"
            "It costs tokens. Each skill reads thousands of tokens when it runs, "
            "and its steps read more files, so a task costs noticeably more. "
            "The cost of each skill is listed in:\n%1\n\n"
            "The pack is shared as is, with no warranty. Ants Terminal is not "
            "responsible for the tokens it uses.\n\n"
            "You can turn it off here at any time.").arg(readme),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    return answer == QMessageBox::Yes;
}

// ANTS-7970 — adds `check`, a Settings switch that runs `claude plugin`
// commands, with its status line. The Switch that runs them belongs to the
// window, so a run survives the dialog closing (a config change elsewhere
// rebuilds it) and a reopened dialog finds it. `confirm`, when set, is asked
// before turning on.
template <class Switch, class... Args>
void addPluginSwitchRow(QDialog *dialog, QFormLayout *layout, QCheckBox *check,
                        const std::function<bool()> &confirm, Args &&...args) {
    QObject *owner = dialog->parentWidget() ? static_cast<QObject *>(dialog->parentWidget())
                                            : dialog;
    auto *sw = owner->findChild<Switch *>(QString(), Qt::FindDirectChildrenOnly);
    if (!sw) sw = new Switch(std::forward<Args>(args)..., owner);
    auto *status = new QLabel(check->parentWidget());
    status->setWordWrap(true);
    if (sw->isRunning()) {
        check->setEnabled(false);
        status->setText("Working…");
    }
    // `check` is the context, so both connections end with the dialog.
    QObject::connect(check, &QCheckBox::toggled, check, [=](bool on) {
        if (on && confirm && !confirm()) {
            const QSignalBlocker block(check);
            check->setChecked(false);
            return;
        }
        check->setEnabled(false);
        status->setText(on ? "Turning on…" : "Turning off…");
        if (on) sw->turnOn();
        else sw->turnOff();
    });
    QObject::connect(sw, &Switch::finished, check, [=](bool on, const QString &text) {
        const QSignalBlocker block(check);
        check->setChecked(on);
        check->setEnabled(true);
        status->setText(text);
    });
    layout->addRow(QString(), check);
    layout->addRow(QString(), status);
}

}  // namespace

void SettingsDialog::setupGeneralTab(QWidget *tab) {
    auto *layout = new QFormLayout(tab);

    m_shellCombo = new QComboBox(tab);
    m_shellCombo->addItems({"Default (login shell)", "bash", "zsh", "fish", kCustomShell});
    m_shellCustom = new QLineEdit(tab);
    m_shellCustom->setPlaceholderText("/path/to/shell");
    m_shellCustom->setVisible(false);
    connect(m_shellCombo, &QComboBox::currentTextChanged, this, [this](const QString &text) {
        m_shellCustom->setVisible(text == QLatin1String(kCustomShell));
    });
    layout->addRow("Shell:", m_shellCombo);
    layout->addRow("Custom Shell:", m_shellCustom);

    m_tabTitleFormat = new QComboBox(tab);
    m_tabTitleFormat->addItem("Shell Title", "title");
    m_tabTitleFormat->addItem("Working Directory", "cwd");
    m_tabTitleFormat->addItem("Running Process", "process");
    m_tabTitleFormat->addItem("CWD - Process", "cwd-process");
    layout->addRow("Tab Title:", m_tabTitleFormat);

    m_sessionPersistence = new QCheckBox("Save and restore sessions on exit/start", tab);
    layout->addRow(m_sessionPersistence);

    m_sessionLogging = new QCheckBox("Log session output to files", tab);
    layout->addRow(m_sessionLogging);

    m_sessionLogKeepDays = new QSpinBox(tab);
    m_sessionLogKeepDays->setObjectName(QStringLiteral("sessionLogKeepDays"));
    m_sessionLogKeepDays->setRange(0, 3650);
    m_sessionLogKeepDays->setSuffix(" days");
    m_sessionLogKeepDays->setSpecialValueText("Forever");
    m_sessionLogKeepDays->setToolTip(
        "Ants deletes a session log this many days after it was last written.\n"
        "It looks once a day, and when a window opens. The lowest value, "
        "Forever, keeps every log.");
    layout->addRow("Keep Session Logs:", m_sessionLogKeepDays);

    m_autoCopy = new QCheckBox("Auto-copy text on selection", tab);
    layout->addRow(m_autoCopy);

    m_menuAccessKeys = new QCheckBox("Alt keys open the menus (Alt+F for File)", tab);
    m_menuAccessKeys->setToolTip(
        "Turn this off to send Alt+F, Alt+E and the rest to the shell instead,\n"
        "where Alt+F moves one word forward.");
    layout->addRow(m_menuAccessKeys);

    m_confirmDangerousPaste = new QCheckBox(
        "Confirm multi-line / dangerous pastes (sudo, curl | sh, control chars)", tab);
    layout->addRow(m_confirmDangerousPaste);

    m_backgroundClipboardWrites = new QCheckBox(
        "Let programs in other tabs and panes change the clipboard", tab);
    m_backgroundClipboardWrites->setToolTip(
        "When off, a program can put text on the clipboard only while you are\n"
        "in its pane, so nothing in another tab can swap what you copied.\n"
        "Off by default. Turn it on if you start a long job that copies its\n"
        "result while you work elsewhere.");
    layout->addRow(m_backgroundClipboardWrites);

    m_confirmCloseWithProcesses = new QCheckBox(
        "Confirm before closing tabs running non-shell processes "
        "(vim, top, claude, tail -f, ...)", tab);
    layout->addRow(m_confirmCloseWithProcesses);

    // ANTS-5560 — the startup update check; Help → Check for Updates always works.
    m_updateCheckOnStartup = new QCheckBox(
        "Check for a new version when Ants Terminal starts", tab);
    layout->addRow(m_updateCheckOnStartup);

    m_editorCmd = new QLineEdit(tab);
    m_editorCmd->setPlaceholderText("code, vim, nano, etc.");
    layout->addRow("Editor Command:", m_editorCmd);

    m_imagePasteDir = new QLineEdit(tab);
    m_imagePasteDir->setPlaceholderText("~/Pictures/ClaudePaste");
    layout->addRow("Image Paste Dir:", m_imagePasteDir);

    // Status-bar notification display time. User spec 2026-04-18:
    // "should have a timeout that can be adjusted in the settings with
    // a default of 5 seconds." Applies only to the transient message
    // slot (the ephemeral "Config loaded", "Theme: Dark" kind of toast).
    // The git branch chip, Claude status, and permission prompt all
    // have independent lifecycles and are not affected by this value.
    m_notificationTimeout = new QSpinBox(tab);
    m_notificationTimeout->setRange(1, 60);
    m_notificationTimeout->setSuffix(" s");
    m_notificationTimeout->setToolTip(
        "How long transient status-bar toasts remain visible.\n"
        "Pinned messages (Claude permission prompts) are unaffected.");
    layout->addRow("Notification Timeout:", m_notificationTimeout);

    // Claude Code hook installer (0.6.33, user-requested 2026-04-18).
    // Writes <config>/ants-terminal/hooks/claude-forward.sh and merges
    // hook entries into ~/.claude/settings.json so that tool-use /
    // permission / session events reach the ants-terminal status bar in
    // real time instead of via the ~50ms transcript-file debounce path.
    // See README §"Claude Code integration" for the full scheme.
    m_installClaudeHooksBtn = new QPushButton("Install Claude Code status-bar hooks", tab);
    m_claudeHooksStatus = new QLabel(tab);
    m_claudeHooksStatus->setWordWrap(true);
    connect(m_installClaudeHooksBtn, &QPushButton::clicked,
            this, &SettingsDialog::installClaudeHooks);
    layout->addRow("Claude Code:", m_installClaudeHooksBtn);
    layout->addRow(QString(), m_claudeHooksStatus);
    refreshClaudeHooksStatus();

    // ANTS-7912 — Ants' copy of Intelligent UI, from this repository's Claude
    // Code marketplace. On installs it and turns the original add-on off; off
    // reverses both. The claude commands run in the background.
    auto *replyPages = new QCheckBox(
        "Draw Claude's answers as pages (Ants copy of Intelligent UI)", tab);
    replyPages->setObjectName(QStringLiteral("replyPagesSwitch"));
    replyPages->setToolTip(
        "Installs Ants' copy of the Intelligent UI add-on for Claude Code, "
        "which draws Claude's answers as formatted pages and gives a resume "
        "prompt a \"Resume in new session\" button. Turns the original add-on "
        "off while it is on.");
    replyPages->setChecked(m_config->claudeReplyPagesEnabled());
    addPluginSwitchRow<ReplyPagesSwitch>(this, layout, replyPages, {}, m_config);
    addWorkflowPackRow(tab, layout);

    // Claude Code `UserPromptSubmit` git-context hook (user ask 2026-04-24).
    // Independent of the status-bar hooks above — this one runs in the
    // opposite direction: Claude pulls git state from the script on every
    // user prompt, so the model gets `git status` context without spending
    // tokens on a Bash tool call. Global across every project because the
    // hook lives in ~/.claude/settings.json (user-scope). Installed
    // separately so users can opt into one and not the other.
    // See tests/features/claude_git_context_hook/spec.md.
    m_installClaudeGitContextBtn = new QPushButton("Install git-context hook", tab);
    m_installClaudeGitContextBtn->setToolTip(
        "Adds a UserPromptSubmit hook to ~/.claude/settings.json that "
        "injects a <git-context> block into every Claude Code prompt. "
        "Claude sees the current branch, staged/unstaged/untracked counts, "
        "and upstream sync state without spending tokens on `git status`.");
    m_claudeGitContextStatus = new QLabel(tab);
    m_claudeGitContextStatus->setWordWrap(true);
    connect(m_installClaudeGitContextBtn, &QPushButton::clicked,
            this, &SettingsDialog::installClaudeGitContextHook);
    layout->addRow(QString(), m_installClaudeGitContextBtn);
    layout->addRow(QString(), m_claudeGitContextStatus);
    refreshClaudeGitContextStatus();

    // ANTS-6708 — the ants-*.sh hook pack, which only tools/install-hooks.sh
    // installed before; its status also names any hook whose script is gone.
    m_installHookPackBtn = new QPushButton("Install the Ants hook pack", tab);
    m_installHookPackBtn->setToolTip(
        "Copies the Ants hook scripts (session orientation, inbox notices, "
        "tool routing, .env guard) into ~/.claude/hooks/ and adds them to "
        "~/.claude/settings.json.");
    m_hookPackStatus = new QLabel(tab);
    m_hookPackStatus->setWordWrap(true);
    connect(m_installHookPackBtn, &QPushButton::clicked,
            this, &SettingsDialog::installHookPack);
    layout->addRow(QString(), m_installHookPackBtn);
    layout->addRow(QString(), m_hookPackStatus);
    refreshHookPackStatus();

    // Per-tab Claude activity glyph. When enabled, each tab whose shell
    // has a Claude Code child process draws a small state-dependent dot
    // on the tab chrome — muted grey for idle/thinking, blue for most
    // tool-use, green for Bash, cyan for plan mode, violet for
    // compacting, and red when Claude waits on the user (a permission
    // prompt, a question, a plan to approve; ANTS-5718). Off → the tracker isn't constructed and the
    // paint pass is skipped entirely. See
    // tests/features/claude_tab_status_indicator/spec.md.
    m_claudeTabStatusIndicator = new QCheckBox(
        "Show per-tab Claude activity dot (idle/tool/bash/awaiting-input/…)", tab);
    m_claudeTabStatusIndicator->setToolTip(
        "Renders a small coloured dot on each tab whose shell is running "
        "Claude Code. Red means Claude is waiting on you in that tab: a "
        "permission prompt, a question, or a plan to approve. Another program "
        "that tells Ants what it is doing gets a dot too.");
    layout->addRow(m_claudeTabStatusIndicator);

    // ANTS-5181
    m_claudeWaitAlerts = new QComboBox(tab);
    m_claudeWaitAlerts->setObjectName(QStringLiteral("claudeWaitAlerts"));
    m_claudeWaitAlerts->addItem("When it waits for my answer", "waiting");
    m_claudeWaitAlerts->addItem("When it waits or finishes", "finished");
    m_claudeWaitAlerts->addItem("Never", "off");
    m_claudeWaitAlerts->setToolTip(
        "Shows a desktop notice for a Claude in a tab you are not looking at, "
        "or another program that tells Ants what it is doing. Several at once share one notice. The window title always shows how "
        "many tabs wait for your answer.");
    layout->addRow("Tell Me About Claude:", m_claudeWaitAlerts);

    auto *sessions = new QGroupBox(tr("Claude Session Manager"), tab);
    auto *memory = new QFormLayout(sessions);
    m_sessionManagerEnabled = new QCheckBox(tr("Track memory and warn when it runs low"), sessions);
    m_sessionManagerEnabled->setToolTip(tr("Turning this off clears parked sessions from this list. "
                                            "You can still resume them from Projects and Sessions."));
    memory->addRow(m_sessionManagerEnabled);
    const auto amount = [sessions, memory](const QString &label, const QString &unit) {
        auto *box = new QSpinBox(sessions);
        box->setRange(0, std::numeric_limits<int>::max());
        box->setSuffix(unit);
        memory->addRow(label, box);
        return box;
    };
    m_sessionWarnMb = amount(tr("Warn below"), tr(" MB available"));
    m_sessionCriticalMb = amount(tr("Memory is critical below"), tr(" MB available"));
    m_sessionAutoPark = new QCheckBox(tr("When critical, park the longest idle session first"), sessions);
    memory->addRow(m_sessionAutoPark);
    m_sessionMinIdle = amount(tr("Only park automatically after"), tr(" minutes idle"));
    m_sessionBusyCpu = amount(tr("Keep running if CPU time per minute reaches"), tr(" ms"));
    layout->addRow(sessions);

    // ANTS-1901 — master on/off for the whole Ants MCP integration.
    // Sits above the per-feature toggles as the top of the hierarchy;
    // when off it greys the ones mirrorMcpMaster lists. Default on. Enabling takes effect on the next launch
    // (the MCP socket binds at startup); disabling is honoured immediately.
    m_claudeMcpEnabled = new QCheckBox(
        "Enable Ants MCP integration", tab);
    m_claudeMcpEnabled->setToolTip(
        "Master switch for the Ants/Claude Code helper — the MCP "
        "integration that lets Claude use Ants's cheaper tools and read "
        "terminal state. On by default. Turn it off to stop Ants "
        "observing your Claude sessions; the MCP options "
        "below grey out. Enabling takes effect on the next Ants launch; "
        "disabling takes effect immediately.");
    layout->addRow(m_claudeMcpEnabled);

    // ANTS-3572 — status-bar "tokens saved" pill on/off; default on (a
    // token-saving surface ships enabled). The ledger keeps accruing when off —
    // only the widget is hidden (INV-11).
    m_claudeTokensSavedChip = new QCheckBox(
        "Show \"tokens saved\" pill in the status bar", tab);
    m_claudeTokensSavedChip->setToolTip(
        "When on, a small pill on the status bar shows how many tokens the "
        "Ants MCP has saved you this session; hover it for this-month / "
        "this-year / all-time totals. On by default. Turning it off just "
        "hides the pill — the running totals keep accruing.");
    layout->addRow(m_claudeTokensSavedChip);

    // ANTS-7844 — the claude wrapper reads this at each launch, so it applies
    // to the next session started in any tab.
    m_claudeUpdateBeforeSession = new QCheckBox(
        "Update Claude Code before each session starts", tab);
    m_claudeUpdateBeforeSession->setToolTip(
        "When on, starting Claude Code in an Ants tab first checks for a new "
        "version and installs it, so the session starts on the newest one. "
        "Takes about two seconds when there is nothing new. If the check "
        "fails, for example offline, the session starts anyway. On by default.");
    layout->addRow(m_claudeUpdateBeforeSession);

    // ANTS-5754 — the model-suggestion chip.
    m_claudeModelSuggestionChip = new QCheckBox(
        "Show model suggestions in the status bar", tab);
    m_claudeModelSuggestionChip->setToolTip(
        "When on, a button such as \"→ Haiku\" appears in the status bar "
        "when Ants thinks a different Claude model suits the current work. "
        "Clicking it switches; nothing switches on its own. On by default.");
    layout->addRow(m_claudeModelSuggestionChip);

    // ANTS-1974 — home/baseline tier dropdown: the model suggested for
    // ordinary work. Greyed while the suggestions are off.
    m_claudeAutoModelHomeTier = new QComboBox(tab);
    m_claudeAutoModelHomeTier->addItem("Haiku (cheapest baseline)", "haiku");
    m_claudeAutoModelHomeTier->addItem("Sonnet (balanced baseline)", "sonnet");
    m_claudeAutoModelHomeTier->addItem("Opus (most capable baseline)", "opus");
    m_claudeAutoModelHomeTier->setToolTip(
        "The model Ants suggests for ordinary work. It suggests a cheaper one "
        "when the work is clearly simple, and a more capable one when the work "
        "is heavy. Default: Sonnet.");
    layout->addRow("  Home model (baseline for suggestions)", m_claudeAutoModelHomeTier);
    connect(m_claudeModelSuggestionChip, &QCheckBox::toggled,
            m_claudeAutoModelHomeTier, &QWidget::setEnabled);
    m_claudeAutoModelHomeTier->setEnabled(m_claudeModelSuggestionChip->isChecked());

    // ANTS-7225 — running sessions follow this too: the add-on re-reads it.
    m_claudeMaskSecrets = new QCheckBox(
        "Hide passwords and keys from Claude", tab);
    m_claudeMaskSecrets->setToolTip(
        "When on, a password or key that shows up in a command's output, a "
        "file or your message is replaced by a placeholder before Claude "
        "reads it, in sessions started in an Ants tab. When Claude uses the "
        "placeholder in a command, the command gets the real value. It finds "
        "the values in the project's .env files and the usual kinds of key. "
        "On by default.");
    layout->addRow(m_claudeMaskSecrets);

    // ANTS-5164 — as above.
    m_claudeWarnRepeats = new QCheckBox("Warn when Claude goes round in circles", tab);
    m_claudeWarnRepeats->setObjectName(QStringLiteral("claudeWarnRepeats"));
    m_claudeWarnRepeats->setToolTip(
        "When Claude does the very same thing three times and gets the same "
        "answer each time, Ants tells Claude to try another way, and tells you: "
        "in the status bar for the tab you are looking at, as a desktop notice "
        "for another. In sessions started in an Ants tab. On by default.");
    layout->addRow(m_claudeWarnRepeats);

    // ANTS-5171 — read at each prompt, so a change acts on the next one.
    m_claudeTurnSnapshots = new QCheckBox(tr("Keep a copy of the files before each Claude step"), tab);
    m_claudeTurnSnapshots->setObjectName(QStringLiteral("claudeTurnSnapshots"));
    m_claudeTurnSnapshots->setToolTip(
        tr("Lets you go back to before a step with Tools → Claude Code → Go Back to "
           "Before a Step, also when Claude deleted a file with a command. In projects "
           "that use Git, and with the Ants hook pack installed. The copies stay on this "
           "computer for 7 days. On by default."));
    layout->addRow(m_claudeTurnSnapshots);

    // ANTS-1897 — MCP discoverability via SessionStart hook. On by
    // default. Installs a small script + a hook entry in
    // ~/.claude/settings.json that prints a short cheat-sheet at every
    // Claude Code session start. Toggling off removes the hook entry
    // on the next Ants launch.
    m_claudeMcpOrientation = new QCheckBox(
        "Show MCP cheat-sheet at Claude session start", tab);
    m_claudeMcpOrientation->setToolTip(
        "When on, Ants installs a small SessionStart hook in "
        "~/.claude/settings.json so every Claude Code session opens "
        "with a short cheat-sheet listing the Ants MCP tools (cheaper "
        "than the built-in Edit/Write/Bash for many ops). On by "
        "default. Untick to remove the hook entry on the next launch.");
    layout->addRow(m_claudeMcpOrientation);

    // ANTS-2085 — terse-by-default for Ants MCP read replies. On by
    // default (token-saving out of the box). Drops dead-weight empty
    // fields the model never reads from list/read responses, so a Claude
    // session needn't pass `compact:true` on every call.
    m_claudeMcpTerse = new QCheckBox(
        "Keep Ants MCP replies lean by default", tab);
    m_claudeMcpTerse->setToolTip(
        "When on, Ants trims empty fields out of its MCP read replies "
        "(roadmap_query, file_outline, read_region, …) so Claude Code "
        "sessions spend fewer tokens — without having to ask for it each "
        "call. On by default. A tool call can still pass compact:false to "
        "get the full, untrimmed reply when it needs to tell an empty "
        "value apart from a missing one.");
    layout->addRow(m_claudeMcpTerse);

    // ANTS-2094 — offload large MCP read bodies to a head + pointer. On by
    // default (token-saving out of the box). A huge read result becomes a
    // short preview plus a handle the session re-reads (via read_spill) only
    // if it needs the rest — fails open, so untrimmed delivery resumes if
    // the scratch cache can't be written.
    m_claudeMcpOffload = new QCheckBox(
        "Offload huge Ants MCP replies to a preview + pointer", tab);
    m_claudeMcpOffload->setToolTip(
        "When on, an oversized MCP read reply is saved to a scratch file and "
        "Ants hands Claude a short preview plus a pointer instead of the whole "
        "thing — Claude fetches the rest only if it needs it, saving tokens. "
        "On by default. If the scratch file can't be written, the full reply "
        "is sent as normal.");
    layout->addRow(m_claudeMcpOffload);

    // The status bar's context meter measures against this until the add-on
    // in a chat reports that chat's own window (ANTS-5174).
    // Not gated by the MCP master toggle: the meter reads the transcript.
    m_claudeContextWindow = new QSpinBox(tab);
    m_claudeContextWindow->setRange(Config::kMinContextWindowTokens,
                                    Config::kMaxContextWindowTokens);
    m_claudeContextWindow->setSingleStep(100'000);
    m_claudeContextWindow->setGroupSeparatorShown(true);
    m_claudeContextWindow->setSuffix(tr(" tokens"));
    m_claudeContextWindow->setToolTip(tr(
        "How much Claude Code can hold in its context, for chats that have not "
        "told Ants themselves. The status bar's \"Context\" meter shows how "
        "full such a chat is against this number. "
        "1,000,000 suits the large-context models; use 200,000 for a "
        "standard one."));
    layout->addRow(tr("Claude context window:"), m_claudeContextWindow);

    // ANTS-5174
    m_claudeContextWarn = new QSpinBox(tab);
    m_claudeContextWarn->setObjectName(QStringLiteral("claudeContextWarn"));
    m_claudeContextWarn->setRange(0, 100);
    m_claudeContextWarn->setSingleStep(5);
    m_claudeContextWarn->setSuffix(tr("% full"));
    m_claudeContextWarn->setSpecialValueText(tr("Never"));
    m_claudeContextWarn->setToolTip(tr(
        "Tells you once when a Claude chat's memory gets this full: in the "
        "status bar for the tab you are looking at, as a desktop notice for "
        "another. Click the Context meter to see what fills it."));
    layout->addRow(tr("Warn when a chat is:"), m_claudeContextWarn);

    // ANTS-1901 — the MCP master toggle gates the whole Claude group.
    // Defined here (after every child widget exists) so it can reference
    // them. When off, the orientation hook, terse and offload toggles grey
    // out. The tokens-saved pill, the model-suggestion chip with its home
    // model, and the context window stay live: they only show, tune or size a
    // status-bar widget. Disabling a checkbox never unchecks it, so flipping the master back on restores
    // each child's prior choice. loadGeneral's setChecked fires this
    // via the toggled signal, so the loaded state is reflected with no
    // restart.
    auto mirrorMcpMaster = [this]() {
        const bool on = m_claudeMcpEnabled->isChecked();
        if (m_claudeMcpOrientation)  m_claudeMcpOrientation->setEnabled(on);
        if (m_claudeMcpTerse)        m_claudeMcpTerse->setEnabled(on);
        if (m_claudeMcpOffload)      m_claudeMcpOffload->setEnabled(on);
    };
    connect(m_claudeMcpEnabled, &QCheckBox::toggled,
            this, [mirrorMcpMaster](bool) { mirrorMcpMaster(); });
    mirrorMcpMaster();   // initial state

    // Restore Defaults — resets ONLY the General-tab controls to the
    // defaults Config's getters return (ANTS-6297: read from
    // Config::defaults(), never a second copy; ANTS-7404: through the same
    // loadGeneral that opening the dialog uses). Doesn't touch m_config
    // until the user clicks Apply or OK; Cancel rolls everything back.
    auto *generalDefaultsBtn = new QPushButton("Restore Defaults (General tab)", tab);
    generalDefaultsBtn->setObjectName(QStringLiteral("restoreDefaultsGeneral"));
    connect(generalDefaultsBtn, &QPushButton::clicked, this, [this]() {
        loadGeneral(Config::defaults());
    });
    layout->addRow(QString(), generalDefaultsBtn);
}

// ANTS-5570 — the Claude Code workflow pack Ants carries. On asks first,
// with the token-cost warning, then installs it; off uninstalls it. Like
// the reply-pages switch, it belongs to the window and runs in the background.
void SettingsDialog::addWorkflowPackRow(QWidget *tab, QFormLayout *layout) {
    auto *check = new QCheckBox("Add the Claude Code workflow pack (uses extra tokens)", tab);
    check->setObjectName(QStringLiteral("workflowPackSwitch"));
    check->setToolTip(
        "Installs the ants-workflow plugin for Claude Code: skills that write, "
        "test, document and check code with a check at each step, plus "
        "standards and a project skeleton. It makes tasks cost more tokens.");
    check->setChecked(m_config->claudeWorkflowPackEnabled());
    addPluginSwitchRow<WorkflowPackSwitch>(
        this, layout, check, [this] { return confirmWorkflowPack(this); }, m_config,
        WorkflowPackSwitch::defaultPackDirs());
}

void SettingsDialog::setupAppearanceTab(QWidget *tab) {
    auto *layout = new QFormLayout(tab);

    m_fontFamily = new QFontComboBox(tab);
    m_fontFamily->setFontFilters(QFontComboBox::MonospacedFonts);
    layout->addRow("Font:", m_fontFamily);

    m_fontSize = new QSpinBox(tab);
    m_fontSize->setRange(Config::kMinFontSize, Config::kMaxFontSize);
    layout->addRow("Font Size:", m_fontSize);

    m_themeCombo = new QComboBox(tab);
    for (const QString &name : Themes::names())
        m_themeCombo->addItem(name);
    layout->addRow("Theme:", m_themeCombo);
    m_themeNote = new QLabel("Your system's light or dark mode picks the theme "
                             "while auto-switch, below, is on.", tab);
    m_themeNote->setWordWrap(true);
    layout->addRow(QString(), m_themeNote);

    m_opacitySlider = new QSlider(Qt::Horizontal, tab);
    m_opacitySlider->setRange(10, 100);
    m_opacityLabel = new QLabel("100%", tab);
    connect(m_opacitySlider, &QSlider::valueChanged, this, [this](int val) {
        m_opacityLabel->setText(QString("%1%").arg(val));
    });
    auto *opacityLayout = new QHBoxLayout();
    opacityLayout->addWidget(m_opacitySlider, 1);
    opacityLayout->addWidget(m_opacityLabel);
    layout->addRow("Window Opacity:", opacityLayout);

    m_backgroundBlur = new QCheckBox("Enable background blur (KDE/KWin)", tab);
    layout->addRow(m_backgroundBlur);

    m_paddingSpinner = new QSpinBox(tab);
    m_paddingSpinner->setRange(0, 32);
    m_paddingSpinner->setSuffix(" px");
    layout->addRow("Terminal Padding:", m_paddingSpinner);

    // ANTS-6742 — off: a window reopens at its last size.
    m_fixedWindowSize = new QCheckBox("Open windows at a fixed size", tab);
    layout->addRow(m_fixedWindowSize);
    m_windowColumns = new QSpinBox(tab);
    m_windowColumns->setRange(20, 1000);
    m_windowRows = new QSpinBox(tab);
    m_windowRows->setRange(5, 500);
    auto *cellSize = new QHBoxLayout();
    cellSize->addWidget(m_windowColumns);
    cellSize->addWidget(new QLabel("columns ×", tab));
    cellSize->addWidget(m_windowRows);
    cellSize->addWidget(new QLabel("rows", tab));
    cellSize->addStretch(1);
    layout->addRow("Window Size:", cellSize);
    auto syncFixedSize = [this]() {
        const bool on = m_fixedWindowSize->isChecked();
        m_windowColumns->setEnabled(on);
        m_windowRows->setEnabled(on);
    };
    connect(m_fixedWindowSize, &QCheckBox::toggled, this, syncFixedSize);
    syncFixedSize();

    // Badge text (watermark in terminal background)
    m_badgeEdit = new QLineEdit(tab);
    m_badgeEdit->setPlaceholderText("e.g. hostname, project name...");
    layout->addRow("Badge Text:", m_badgeEdit);

    // Dark/light auto-switching
    layout->addRow(new QLabel(""));  // spacer
    m_autoColorScheme = new QCheckBox("Auto-switch theme with system dark/light mode", tab);
    layout->addRow(m_autoColorScheme);

    m_darkThemeCombo = new QComboBox(tab);
    m_lightThemeCombo = new QComboBox(tab);
    for (const QString &name : Themes::names()) {
        m_darkThemeCombo->addItem(name);
        m_lightThemeCombo->addItem(name);
    }
    layout->addRow("Dark Theme:", m_darkThemeCombo);
    layout->addRow("Light Theme:", m_lightThemeCombo);

    // Dependency-UI gating: dark/light combos only matter when
    // auto-switching is on. Disabled controls are visibly greyed but
    // keep their current value, so toggling auto-switch back on
    // restores the user's prior selection rather than resetting it.
    // ANTS-7047 — the main picker is the other way round: while the system
    // decides, a theme chosen there would not stay.
    auto syncAutoColor = [this]() {
        const bool on = m_autoColorScheme->isChecked();
        m_darkThemeCombo->setEnabled(on);
        m_lightThemeCombo->setEnabled(on);
        // Before Qt 6.5 the system's mode cannot be read, so auto-switch
        // does nothing and the main picker still decides.
        const bool systemDecides = on && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0);
        m_themeCombo->setEnabled(!systemDecides);
        m_themeNote->setVisible(systemDecides);
    };
    connect(m_autoColorScheme, &QCheckBox::toggled, this, syncAutoColor);
    syncAutoColor();

    auto *appearanceDefaultsBtn = new QPushButton(
        "Restore Defaults (Appearance tab)", tab);
    appearanceDefaultsBtn->setObjectName(QStringLiteral("restoreDefaultsAppearance"));
    connect(appearanceDefaultsBtn, &QPushButton::clicked, this, [this]() {
        const Config defaults = Config::defaults();
        m_fontFamily->setCurrentFont(QFont());  // fontFamily() "" = the system font
        m_fontSize->setValue(defaults.fontSize());
        m_themeCombo->setCurrentText(defaults.theme());
        m_opacitySlider->setValue(static_cast<int>(defaults.opacity() * 100));
        m_backgroundBlur->setChecked(defaults.backgroundBlur());
        m_paddingSpinner->setValue(defaults.terminalPadding());
        m_fixedWindowSize->setChecked(defaults.windowFixedSize());
        m_windowColumns->setValue(defaults.windowColumns());
        m_windowRows->setValue(defaults.windowRows());
        m_badgeEdit->setText(defaults.badgeText());
        m_autoColorScheme->setChecked(defaults.autoColorScheme());
        m_darkThemeCombo->setCurrentText(defaults.darkTheme());
        m_lightThemeCombo->setCurrentText(defaults.lightTheme());
    });
    layout->addRow(QString(), appearanceDefaultsBtn);
}

void SettingsDialog::showForgetResult(bool ok) {
    m_forgetResult->setText(ok ? "Forgotten."
        : "Could not forget them all. Close other Ants windows and try again.");
}

void SettingsDialog::setupTerminalTab(QWidget *tab) {
    auto *layout = new QFormLayout(tab);

    m_scrollbackLines = new QSpinBox(tab);
    m_scrollbackLines->setRange(1000, 1000000);
    m_scrollbackLines->setSingleStep(10000);
    layout->addRow("Scrollback Lines:", m_scrollbackLines);

    // ANTS-4534 — the per-tab memory cap beside the line cap.
    m_scrollbackMaxMib = new QSpinBox(tab);
    m_scrollbackMaxMib->setRange(16, 65536);
    m_scrollbackMaxMib->setSingleStep(64);
    m_scrollbackMaxMib->setSuffix(" MiB");
    m_scrollbackMaxMib->setToolTip(
        "Most memory each tab's scrollback may use. Past it, the oldest "
        "lines are dropped.");
    layout->addRow("Scrollback Memory per Tab:", m_scrollbackMaxMib);

    m_showCommandMarks = new QCheckBox("Show command markers in scrollbar gutter", tab);
    m_showCommandMarks->setToolTip(
        "Draw a tick next to the scrollbar for each OSC 133 prompt region. "
        "Color indicates last exit status: green (success), red (failure), "
        "gray (in-progress). No-op when shell integration isn't installed.");
    layout->addRow(m_showCommandMarks);

    m_rememberCommands = new QCheckBox("Remember the commands run in each tab", tab);
    m_rememberCommands->setObjectName(QStringLiteral("rememberCommands"));
    layout->addRow(m_rememberCommands);
    auto *forget = new QPushButton("Forget Them All", tab);
    forget->setObjectName(QStringLiteral("forgetCommands"));
    layout->addRow("Commands and the last lines of errors stay on this computer.", forget);
    m_forgetResult = new QLabel(tab);
    m_forgetResult->setObjectName(QStringLiteral("forgetCommandsResult"));
    m_forgetResult->setWordWrap(true);
    layout->addRow(m_forgetResult);
    connect(forget, &QPushButton::clicked, this, [this] {
        auto *prompt = new QMessageBox(QMessageBox::Question, "Forget commands?",
            "Forget all saved commands and error output for every project on this computer?",
            QMessageBox::Yes | QMessageBox::Cancel, this);
        prompt->setAttribute(Qt::WA_DeleteOnClose);
        prompt->setDefaultButton(QMessageBox::Cancel);
        connect(prompt, &QMessageBox::finished, this, [this](int answer) {
            if (answer != QMessageBox::Yes) return;
            m_forgetResult->clear();
            emit forgetCommandsRequested();
        });
        prompt->open();
    });

    auto *quakeGroup = new QGroupBox("Dropdown/Quake Mode", tab);
    auto *quakeLayout = new QFormLayout(quakeGroup);
    m_quakeMode = new QCheckBox("Enable dropdown mode", quakeGroup);
    quakeLayout->addRow(m_quakeMode);
    m_quakeHotkey = new QLineEdit(quakeGroup);
    m_quakeHotkey->setPlaceholderText("F12");
    quakeLayout->addRow("Global Hotkey:", m_quakeHotkey);

    // Portal-binding status hint (0.6.41). Reports whether the global
    // hotkey can escape focus via the Freedesktop Portal GlobalShortcuts
    // D-Bus API (KDE Plasma 6 / Hyprland / wlroots) or falls back to the
    // in-app QShortcut (GNOME as of 2026-04, or any session where
    // xdg-desktop-portal isn't registered). Static check at dialog
    // construction — accurate because portal availability is a per-
    // session property that doesn't change while the app is running.
    auto *portalStatus = new QLabel(quakeGroup);
    portalStatus->setWordWrap(true);
    // ANTS-5109 — status colours come from the theme (dialogs.md D1):
    // ANSI green for active, ANSI yellow for unavailable.
    const QString portalThemeName =
        m_config ? m_config->theme() : DialogChrome::activeTheme();
    const Theme &portalTheme = Themes::byName(portalThemeName);
    if (GlobalShortcutsPortal::isAvailable()) {
        portalStatus->setText(QStringLiteral(
            "<span style='color:%1;'>&#x2713; Portal binding active</span> "
            "&mdash; hotkey works when Ants is unfocused.")
            .arg(portalTheme.ansi[2].name()));
    } else {
        portalStatus->setText(QStringLiteral(
            "<span style='color:%1;'>&#9888; Portal unavailable</span> "
            "&mdash; hotkey works only while Ants is focused "
            "(install <tt>xdg-desktop-portal-kde</tt> / "
            "<tt>-hyprland</tt> / <tt>-wlr</tt> for out-of-focus support).")
            .arg(portalTheme.ansi[3].name()));
    }
    quakeLayout->addRow(portalStatus);

    layout->addRow(quakeGroup);

    // Dependency-UI gating: hotkey field is meaningless when Quake
    // mode is off. The portal-status label greys with it but stays
    // shown, so its diagnostic (binding ok / portal absent) can still
    // be read before the user enables Quake.
    auto syncQuake = [this, portalStatus]() {
        const bool on = m_quakeMode->isChecked();
        m_quakeHotkey->setEnabled(on);
        portalStatus->setEnabled(on);
    };
    connect(m_quakeMode, &QCheckBox::toggled, this, syncQuake);
    syncQuake();

    auto *terminalDefaultsBtn = new QPushButton(
        "Restore Defaults (Terminal tab)", tab);
    terminalDefaultsBtn->setObjectName(QStringLiteral("restoreDefaultsTerminal"));
    connect(terminalDefaultsBtn, &QPushButton::clicked, this, [this]() {
        const Config defaults = Config::defaults();
        m_scrollbackLines->setValue(defaults.scrollbackLines());
        m_scrollbackMaxMib->setValue(defaults.scrollbackMaxMib());
        m_showCommandMarks->setChecked(defaults.showCommandMarks());
        m_rememberCommands->setChecked(defaults.rememberCommands());
        m_quakeMode->setChecked(defaults.quakeMode());
        m_quakeHotkey->setText(defaults.quakeHotkey());
    });
    layout->addRow(QString(), terminalDefaultsBtn);
}

void SettingsDialog::setupAiTab(QWidget *tab) {
    auto *layout = new QFormLayout(tab);

    m_aiEnabled = new QCheckBox("Enable AI features", tab);
    layout->addRow(m_aiEnabled);

    m_aiEndpoint = new QLineEdit(tab);
    m_aiEndpoint->setPlaceholderText("http://localhost:11434/v1/chat/completions");
    layout->addRow("API Endpoint:", m_aiEndpoint);

    m_aiApiKey = new QLineEdit(tab);
    m_aiApiKey->setEchoMode(QLineEdit::Password);
    // ANTS-1178: Password echo alone isn't enough — Qt forwards the
    // line edit to the IME / virtual-keyboard, which on some
    // platforms keeps a predictive cache of recently-typed text.
    // The Imh hints below tell the IME to treat the field as
    // sensitive (no auto-uppercase, no predictive completion, no
    // auto-correct), matching what desktop GUIs do for password
    // managers and OAuth-token fields.
    m_aiApiKey->setInputMethodHints(Qt::ImhSensitiveData |
                                     Qt::ImhHiddenText |
                                     Qt::ImhNoAutoUppercase |
                                     Qt::ImhNoPredictiveText);
    m_aiApiKey->setPlaceholderText("API key (optional for local models)");
    layout->addRow("API Key:", m_aiApiKey);

    m_aiModel = new QLineEdit(tab);
    m_aiModel->setPlaceholderText("llama3, gpt-4, etc.");
    layout->addRow("Model:", m_aiModel);

    m_aiContextLines = new QSpinBox(tab);
    m_aiContextLines->setRange(10, 500);
    layout->addRow("Context Lines:", m_aiContextLines);

    // Dependency-UI gating: every AI field below the master
    // checkbox is unreachable when AI is off. Disabling them
    // surfaces that intent visually instead of letting the user
    // type an endpoint or paste a key into a feature-disabled
    // dialog.
    auto syncAi = [this]() {
        const bool on = m_aiEnabled->isChecked();
        m_aiEndpoint->setEnabled(on);
        m_aiApiKey->setEnabled(on);
        m_aiModel->setEnabled(on);
        m_aiContextLines->setEnabled(on);
    };
    connect(m_aiEnabled, &QCheckBox::toggled, this, syncAi);
    syncAi();

    auto *aiDefaultsBtn = new QPushButton("Restore Defaults (AI tab)", tab);
    aiDefaultsBtn->setObjectName(QStringLiteral("restoreDefaultsAi"));
    connect(aiDefaultsBtn, &QPushButton::clicked, this, [this]() {
        const Config defaults = Config::defaults();
        m_aiEnabled->setChecked(defaults.aiEnabled());
        m_aiEndpoint->setText(defaults.aiEndpoint());
        m_aiApiKey->setText(defaults.aiApiKey());
        m_aiModel->setText(defaults.aiModel());
        m_aiContextLines->setValue(defaults.aiContextLines());
    });
    layout->addRow(QString(), aiDefaultsBtn);
}

void SettingsDialog::setupHighlightsTab(QWidget *tab) {
    auto *layout = new QVBoxLayout(tab);

    auto *desc = new QLabel("Define regex patterns to always highlight in terminal output.", tab);
    desc->setWordWrap(true);
    layout->addWidget(desc);

    m_highlightTable = new QTableWidget(0, 4, tab);
    m_highlightTable->setHorizontalHeaderLabels({"Pattern", "FG Color", "BG Color", "Enabled"});
    m_highlightTable->horizontalHeader()->setStretchLastSection(true);
    m_highlightTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_highlightTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(m_highlightTable, 1);

    auto *btnLayout = new QHBoxLayout();
    auto *addBtn = new QPushButton("Add Rule", tab);
    connect(addBtn, &QPushButton::clicked, this, [this]() { addHighlightRow(); });
    btnLayout->addWidget(addBtn);

    auto *removeBtn = new QPushButton("Remove Selected", tab);
    connect(removeBtn, &QPushButton::clicked, this, [this]() {
        int row = m_highlightTable->currentRow();
        if (row >= 0) m_highlightTable->removeRow(row);
    });
    btnLayout->addWidget(removeBtn);
    btnLayout->addStretch();
    layout->addLayout(btnLayout);
}

void SettingsDialog::setupTriggersTab(QWidget *tab) {
    auto *layout = new QVBoxLayout(tab);

    auto *desc = new QLabel(
        "Triggers run actions when a regex pattern matches terminal output.\n"
        "<b>Dispatch:</b> notify (desktop), sound (bell), command (shell cmd), "
        "bell (visual+audible), inject (write to PTY), run_script (plugin event).\n"
        "<b>Grid mutation:</b> highlight_line (Action Value = <code>#fg</code> or "
        "<code>#fg/#bg</code>) recolors the whole line; highlight_text same value "
        "format but only the matched substring; make_hyperlink (Action Value = "
        "URL template with <code>$0..$9</code> backrefs) turns the match into a "
        "clickable OSC 8-equivalent link.", tab);
    desc->setWordWrap(true);
    desc->setTextFormat(Qt::RichText);
    layout->addWidget(desc);

    m_triggerTable = new QTableWidget(0, 4, tab);
    m_triggerTable->setHorizontalHeaderLabels({"Pattern", "Action Type", "Action Value", "Enabled"});
    m_triggerTable->horizontalHeader()->setStretchLastSection(true);
    m_triggerTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_triggerTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(m_triggerTable, 1);

    auto *btnLayout = new QHBoxLayout();
    auto *addBtn = new QPushButton("Add Trigger", tab);
    connect(addBtn, &QPushButton::clicked, this, [this]() { addTriggerRow(); });
    btnLayout->addWidget(addBtn);

    auto *removeBtn = new QPushButton("Remove Selected", tab);
    connect(removeBtn, &QPushButton::clicked, this, [this]() {
        int row = m_triggerTable->currentRow();
        if (row >= 0) m_triggerTable->removeRow(row);
    });
    btnLayout->addWidget(removeBtn);
    btnLayout->addStretch();
    layout->addLayout(btnLayout);
}

void SettingsDialog::setupKeybindingsTab(QWidget *tab) {
    auto *layout = new QVBoxLayout(tab);

    m_keybindingTable = new QTableWidget(0, 2, tab);
    m_keybindingTable->setHorizontalHeaderLabels({"Action", "Shortcut"});
    m_keybindingTable->horizontalHeader()->setStretchLastSection(true);
    m_keybindingTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    layout->addWidget(m_keybindingTable, 1);

    auto *resetBtn = new QPushButton("Reset to Defaults", tab);
    connect(resetBtn, &QPushButton::clicked, this, [this]() {
        m_keybindingTable->setRowCount(0);
        for (const auto &[action, key] : Config::defaultKeybindings()) {
            int row = m_keybindingTable->rowCount();
            m_keybindingTable->insertRow(row);
            auto *actionItem = new QTableWidgetItem(action);
            actionItem->setFlags(actionItem->flags() & ~Qt::ItemIsEditable);
            m_keybindingTable->setItem(row, 0, actionItem);
            auto *keyEdit = new QKeySequenceEdit(QKeySequence(key));
            m_keybindingTable->setCellWidget(row, 1, keyEdit);
        }
    });
    layout->addWidget(resetBtn);
}

void SettingsDialog::setupProfilesTab(QWidget *tab) {
    auto *layout = new QVBoxLayout(tab);

    auto *desc = new QLabel(
        "Profiles save collections of settings (theme, font, opacity, etc.) "
        "that you can quickly switch between.", tab);
    desc->setWordWrap(true);
    layout->addWidget(desc);

    auto *selectLayout = new QHBoxLayout();
    m_profileCombo = new QComboBox(tab);
    m_profileCombo->setMinimumWidth(200);
    selectLayout->addWidget(new QLabel("Profile:", tab));
    selectLayout->addWidget(m_profileCombo, 1);
    m_profileLoad = new QPushButton("Load", tab);
    selectLayout->addWidget(m_profileLoad);
    layout->addLayout(selectLayout);

    layout->addSpacing(10);

    auto *nameLayout = new QHBoxLayout();
    nameLayout->addWidget(new QLabel("Name:", tab));
    m_profileName = new QLineEdit(tab);
    m_profileName->setPlaceholderText("Profile name");
    nameLayout->addWidget(m_profileName, 1);
    layout->addLayout(nameLayout);

    auto *btnLayout = new QHBoxLayout();
    m_profileSave = new QPushButton("Save Current as Profile", tab);
    btnLayout->addWidget(m_profileSave);
    m_profileDelete = new QPushButton("Delete Profile", tab);
    btnLayout->addWidget(m_profileDelete);
    btnLayout->addStretch();
    layout->addLayout(btnLayout);

    layout->addStretch();

    // Save/Delete/Load mutate the pending state, never m_config
    // directly. applySettings() commits the pending state on OK /
    // Apply; reject() leaves m_config untouched so Cancel rolls
    // back the user's profile edits cleanly.
    connect(m_profileSave, &QPushButton::clicked, this, [this]() {
        QString name = m_profileName->text().trimmed();
        if (name.isEmpty()) return;

        QJsonObject p;
        p["theme"] = m_themeCombo->currentText();
        p["font_family"] = m_fontFamily->currentFont().family();
        p["font_size"] = m_fontSize->value();
        p["opacity"] = m_opacitySlider->value() / 100.0;
        p["scrollback_lines"] = m_scrollbackLines->value();
        m_pendingProfiles[name] = p;

        if (m_profileCombo->findText(name) < 0)
            m_profileCombo->addItem(name);
    });

    connect(m_profileDelete, &QPushButton::clicked, this, [this]() {
        QString name = m_profileCombo->currentText();
        if (name.isEmpty()) return;
        m_pendingProfiles.remove(name);
        if (m_pendingActiveProfile == name)
            m_pendingActiveProfile.clear();
        m_profileCombo->removeItem(m_profileCombo->currentIndex());
    });

    connect(m_profileLoad, &QPushButton::clicked, this, [this]() {
        QString name = m_profileCombo->currentText();
        if (name.isEmpty()) return;
        QJsonObject p = m_pendingProfiles.value(name).toObject();
        if (p.isEmpty()) return;

        if (p.contains("theme"))
            m_themeCombo->setCurrentText(p["theme"].toString());
        if (p.contains("font_family"))
            m_fontFamily->setCurrentFont(QFont(p["font_family"].toString()));
        if (p.contains("font_size"))
            m_fontSize->setValue(p["font_size"].toInt());
        if (p.contains("opacity"))
            m_opacitySlider->setValue(static_cast<int>(p["opacity"].toDouble() * 100));
        if (p.contains("scrollback_lines"))
            m_scrollbackLines->setValue(p["scrollback_lines"].toInt());

        m_pendingActiveProfile = std::move(name);
    });
}

// -----------------------------------------------------------------------------
// Plugins tab — manifest v2 capability audit UI (0.6.11)
// -----------------------------------------------------------------------------
// Settings → Plugins lists every discovered plugin and, for each, the full
// set of permissions it declared in manifest.json. Each permission is rendered
// as a checkbox whose initial state reflects what's currently granted
// (config.plugin_grants[name]). Unchecking + Apply revokes that capability at
// next plugin reload — same semantics as the first-load permission prompt in
// MainWindow. The Enabled box above them turns the plugin off or on, on Apply. The tab is always present; when no plugins are loaded (either
// Lua is not compiled in or the user has no plugins installed), we show an
// explanatory label and hide the scroll list.
void SettingsDialog::setupPluginsTab(QWidget *tab) {
    auto *layout = new QVBoxLayout(tab);

    auto *header = new QLabel(
        "Uncheck <i>Enabled</i> to turn a plugin off; that takes effect on Apply. "
        "Below it are the permissions the plugin "
        "declared in its <code>manifest.json</code>. Uncheck any capability "
        "to revoke it; revocations take effect at the next plugin reload.",
        tab);
    header->setWordWrap(true);
    header->setTextFormat(Qt::RichText);
    layout->addWidget(header);

    m_pluginsEmptyLabel = new QLabel(
        "<i>No plugins discovered. See PLUGINS.md for the authoring guide "
        "and set <code>plugin_dir</code> in config.json to a directory "
        "containing plugin folders.</i>",
        tab);
    m_pluginsEmptyLabel->setWordWrap(true);
    m_pluginsEmptyLabel->setTextFormat(Qt::RichText);
    layout->addWidget(m_pluginsEmptyLabel);

    auto *scroll = new QScrollArea(tab);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    m_pluginsContainer = new QWidget(scroll);
    auto *containerLayout = new QVBoxLayout(m_pluginsContainer);
    containerLayout->setContentsMargins(0, 0, 0, 0);
    containerLayout->addStretch(1);
    scroll->setWidget(m_pluginsContainer);
    layout->addWidget(scroll, 1);
}

void SettingsDialog::setPlugins(const QList<PluginDisplay> &plugins) {
    m_plugins = plugins;
    populatePluginsTab();
}

void SettingsDialog::populatePluginsTab() {
    if (!m_pluginsContainer) return;

    // Clear existing group boxes + checkbox map. Takes ownership via
    // deleteLater so destroyed widgets don't stale-reference the map.
    m_pluginPermissionChecks.clear();
    m_pluginEnabledChecks.clear();
    auto *layout = qobject_cast<QVBoxLayout *>(m_pluginsContainer->layout());
    if (!layout) return;
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (QWidget *w = item->widget()) w->deleteLater();
        delete item;
    }

    if (m_plugins.isEmpty()) {
        m_pluginsEmptyLabel->setVisible(true);
        layout->addStretch(1);
        return;
    }
    m_pluginsEmptyLabel->setVisible(false);

    for (const auto &info : std::as_const(m_plugins)) {
        auto *group = new QGroupBox(
            QString("%1 (v%2)%3")
                .arg(info.name, info.version,
                     info.author.isEmpty() ? QString() : QString(" — ") + info.author),
            m_pluginsContainer);
        auto *groupLayout = new QVBoxLayout(group);

        auto *enabled = new QCheckBox("Enabled", group);
        enabled->setChecked(info.enabled);
        groupLayout->addWidget(enabled);
        m_pluginEnabledChecks[info.folder] = enabled;

        if (!info.description.isEmpty()) {
            auto *desc = new QLabel(info.description, group);
            desc->setTextFormat(Qt::PlainText);   // the plugin's text, not ours
            desc->setWordWrap(true);
            groupLayout->addWidget(desc);
        }

        if (info.permissions.isEmpty()) {
            auto *none = new QLabel(
                "<i>This plugin declared no permissions.</i>", group);
            none->setTextFormat(Qt::RichText);
            groupLayout->addWidget(none);
        } else {
            QStringList granted = m_config->pluginGrants(info.name);
            for (const QString &perm : info.permissions) {
                auto *cb = new QCheckBox(perm, group);
                cb->setChecked(granted.contains(perm));
                QString tip = PluginPermission::describe(perm);
                if (!tip.isEmpty()) cb->setToolTip(tip);
                groupLayout->addWidget(cb);
                m_pluginPermissionChecks[info.name][perm] = cb;
            }
        }

        // groupLayout is owned by group (new QVBoxLayout(group)).
        // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks)
        layout->addWidget(group);
    }
    layout->addStretch(1);
}

// A Highlights colour button keeps its colour here, empty for none, so
// applySettings never reads the "Default" / "None" label back as a colour.
static constexpr char kHighlightColour[] = "highlightColour";

void SettingsDialog::addHighlightRow(const QString &pattern, const QString &fg,
                                      const QString &bg, bool enabled) {
    int row = m_highlightTable->rowCount();
    m_highlightTable->insertRow(row);

    m_highlightTable->setItem(row, 0, new QTableWidgetItem(pattern));

    // FG color button
    auto *fgBtn = new QPushButton(fg.isEmpty() ? "Default" : fg);
    fgBtn->setProperty(kHighlightColour, fg);
    if (!fg.isEmpty())
        fgBtn->setStyleSheet(QString("background-color: %1; color: white;").arg(fg));
    connect(fgBtn, &QPushButton::clicked, this, [this, fgBtn]() {
        QColor c = QColorDialog::getColor(
            QColor(fgBtn->property(kHighlightColour).toString()), this, "Foreground Color");
        if (c.isValid()) {
            fgBtn->setText(c.name());
            fgBtn->setProperty(kHighlightColour, c.name());
            fgBtn->setStyleSheet(QString("background-color: %1; color: white;").arg(c.name()));
        }
    });
    m_highlightTable->setCellWidget(row, 1, fgBtn);

    // BG color button
    auto *bgBtn = new QPushButton(bg.isEmpty() ? "None" : bg);
    bgBtn->setProperty(kHighlightColour, bg);
    if (!bg.isEmpty())
        bgBtn->setStyleSheet(QString("background-color: %1; color: white;").arg(bg));
    connect(bgBtn, &QPushButton::clicked, this, [this, bgBtn]() {
        QColor c = QColorDialog::getColor(
            QColor(bgBtn->property(kHighlightColour).toString()), this, "Background Color");
        if (c.isValid()) {
            bgBtn->setText(c.name());
            bgBtn->setProperty(kHighlightColour, c.name());
            bgBtn->setStyleSheet(QString("background-color: %1; color: white;").arg(c.name()));
        }
    });
    m_highlightTable->setCellWidget(row, 2, bgBtn);

    auto *check = new QCheckBox();
    check->setChecked(enabled);
    m_highlightTable->setCellWidget(row, 3, check);
}

void SettingsDialog::addTriggerRow(const QString &pattern, const QString &actionType,
                                    const QString &actionValue, bool enabled) {
    int row = m_triggerTable->rowCount();
    m_triggerTable->insertRow(row);

    m_triggerTable->setItem(row, 0, new QTableWidgetItem(pattern));

    auto *typeCombo = new QComboBox();
    // Dispatch types (fire a signal, side-effect outside the grid):
    //   notify, sound, command, bell, inject, run_script
    // Grid-mutation types (recolor cells / add hyperlink spans in place):
    //   highlight_line, highlight_text, make_hyperlink
    // The two groups dispatch via different code paths (checkTriggers vs
    // onGridLineCompleted) but share the same rule schema so the UI can
    // list them in one combo.
    typeCombo->addItems({
        "notify", "sound", "command", "bell", "inject", "run_script",
        "highlight_line", "highlight_text", "make_hyperlink"
    });
    typeCombo->setCurrentText(actionType);
    m_triggerTable->setCellWidget(row, 1, typeCombo);

    m_triggerTable->setItem(row, 2, new QTableWidgetItem(actionValue));

    auto *check = new QCheckBox();
    check->setChecked(enabled);
    m_triggerTable->setCellWidget(row, 3, check);
}

struct SettingsDialog::GeneralCheck {
    QCheckBox *SettingsDialog::*box;
    bool (Config::*get)() const;
    void (Config::*set)(bool);
    // Runs after Apply stores the value, for a setting that acts at once.
    void (*applied)(const Config &config, bool was, bool now) = nullptr;
};

std::span<const SettingsDialog::GeneralCheck> SettingsDialog::generalChecks() {
    using D = SettingsDialog;
    using C = Config;
    static const GeneralCheck kChecks[] = {
        {&D::m_sessionPersistence, &C::sessionPersistence, &C::setSessionPersistence},
        {&D::m_sessionLogging, &C::sessionLogging, &C::setSessionLogging},
        {&D::m_autoCopy, &C::autoCopyOnSelect, &C::setAutoCopyOnSelect},
        {&D::m_menuAccessKeys, &C::menuAccessKeys, &C::setMenuAccessKeys},
        {&D::m_confirmDangerousPaste, &C::confirmDangerousPaste, &C::setConfirmDangerousPaste},
        {&D::m_backgroundClipboardWrites, &C::backgroundClipboardWrites,
         &C::setBackgroundClipboardWrites},
        {&D::m_confirmCloseWithProcesses, &C::confirmCloseWithProcesses,
         &C::setConfirmCloseWithProcesses},
        {&D::m_updateCheckOnStartup, &C::updateCheckOnStartup, &C::setUpdateCheckOnStartup},
        {&D::m_claudeTabStatusIndicator, &C::claudeTabStatusIndicator,
         &C::setClaudeTabStatusIndicator},
        {&D::m_claudeMcpEnabled, &C::claudeMcpEnabled, &C::setClaudeMcpEnabled},
        {&D::m_claudeModelSuggestionChip, &C::claudeModelSuggestionChipEnabled,
         &C::setClaudeModelSuggestionChipEnabled},
        {&D::m_claudeTokensSavedChip, &C::claudeTokensSavedChipEnabled,
         &C::setClaudeTokensSavedChipEnabled},
        {&D::m_claudeUpdateBeforeSession, &C::claudeUpdateBeforeSession,
         &C::setClaudeUpdateBeforeSession},
        {&D::m_claudeMaskSecrets, &C::claudeMaskSecrets, &C::setClaudeMaskSecrets},
        {&D::m_claudeWarnRepeats, &C::claudeWarnRepeats, &C::setClaudeWarnRepeats},
        {&D::m_claudeTurnSnapshots, &C::claudeTurnSnapshots, &C::setClaudeTurnSnapshots},
        // ANTS-1897 — add or remove the hook entry now, not at the next launch.
        {&D::m_claudeMcpOrientation, &C::claudeMcpOrientationEnabled,
         &C::setClaudeMcpOrientationEnabled,
         [](const Config &, bool was, bool now) {
             if (was == now) return;
             if (now) ants::mcp_orientation::install();
             else ants::mcp_orientation::uninstall();
         }},
        // ANTS-2085, ANTS-2094 — push these to the dispatcher directly: the
        // config watcher skips Ants' own writes. The offload threshold and
        // head size stay config-file-only.
        {&D::m_claudeMcpTerse, &C::claudeMcpTerseResponses, &C::setClaudeMcpTerseResponses,
         [](const Config &, bool, bool now) { mcp::setTerseDefault(now); }},
        {&D::m_claudeMcpOffload, &C::claudeMcpOffloadLargeResults,
         &C::setClaudeMcpOffloadLargeResults,
         [](const Config &config, bool, bool now) {
             mcp::setOffloadConfig(now, config.claudeMcpOffloadThresholdBytes(),
                                   config.claudeMcpOffloadHeadBytes());
         }},
    };
    return kChecks;
}

void SettingsDialog::loadGeneral(const Config &from) {
    const QString shell = from.shellCommand();
    const int named = shell == QLatin1String(kCustomShell) ? -1 : m_shellCombo->findText(shell);
    const bool custom = !shell.isEmpty() && named < 1;
    m_shellCombo->setCurrentIndex(shell.isEmpty() ? 0
                                  : custom ? m_shellCombo->findText(kCustomShell) : named);
    m_shellCustom->setText(custom ? shell : QString());
    selectData(m_tabTitleFormat, from.tabTitleFormat());
    m_editorCmd->setText(from.editorCommand());
    m_imagePasteDir->setText(from.imagePasteDir());
    m_notificationTimeout->setValue(from.notificationTimeoutMs() / 1000);
    m_sessionLogKeepDays->setValue(from.sessionLogKeepDays());
    m_claudeContextWindow->setValue(from.claudeContextWindowTokens());
    m_claudeContextWarn->setValue(from.claudeContextWarnPercent());
    // The getter only returns one of the combo's tiers.
    selectData(m_claudeAutoModelHomeTier, from.claudeAutoModelHomeTier());
    selectData(m_claudeWaitAlerts, from.claudeWaitAlerts());
    const auto sessions = from.sessionManager();
    m_sessionManagerEnabled->setChecked(sessions.enabled);
    m_sessionWarnMb->setValue(sessions.warnMb);
    m_sessionCriticalMb->setValue(sessions.criticalMb);
    m_sessionAutoPark->setChecked(sessions.autoPark);
    m_sessionMinIdle->setValue(sessions.minIdleMinutes);
    m_sessionBusyCpu->setValue(sessions.busyCpuMs);
    for (const GeneralCheck &row : generalChecks())
        (this->*row.box)->setChecked((from.*row.get)());
}

void SettingsDialog::loadSettings() {
    loadGeneral(*m_config);

    // Appearance
    QString family = m_config->fontFamily();
    if (!family.isEmpty()) m_fontFamily->setCurrentFont(QFont(family));
    m_fontSize->setValue(m_config->fontSize());
    m_themeCombo->setCurrentText(m_config->theme());
    m_opacitySlider->setValue(static_cast<int>(m_config->opacity() * 100));
    m_backgroundBlur->setChecked(m_config->backgroundBlur());
    m_paddingSpinner->setValue(m_config->terminalPadding());
    m_fixedWindowSize->setChecked(m_config->windowFixedSize());
    m_windowColumns->setValue(m_config->windowColumns());
    m_windowRows->setValue(m_config->windowRows());
    m_badgeEdit->setText(m_config->badgeText());
    m_autoColorScheme->setChecked(m_config->autoColorScheme());
    m_darkThemeCombo->setCurrentText(m_config->darkTheme());
    m_lightThemeCombo->setCurrentText(m_config->lightTheme());

    // Terminal
    m_scrollbackLines->setValue(m_config->scrollbackLines());
    m_scrollbackMaxMib->setValue(m_config->scrollbackMaxMib());
    m_showCommandMarks->setChecked(m_config->showCommandMarks());
    m_rememberCommands->setChecked(m_config->rememberCommands());
    m_quakeMode->setChecked(m_config->quakeMode());
    m_quakeHotkey->setText(m_config->quakeHotkey());

    // AI
    m_aiEnabled->setChecked(m_config->aiEnabled());
    m_aiEndpoint->setText(m_config->aiEndpoint());
    m_aiApiKey->setText(m_config->aiApiKey());
    m_aiModel->setText(m_config->aiModel());
    m_aiContextLines->setValue(m_config->aiContextLines());

    // Highlights
    QJsonArray highlights = m_config->highlightRules();
    for (const QJsonValue &v : highlights) {
        QJsonObject obj = v.toObject();
        addHighlightRow(obj["pattern"].toString(), obj["fg"].toString(),
                        obj["bg"].toString(), obj["enabled"].toBool(true));
    }

    // Triggers
    QJsonArray triggers = m_config->triggerRules();
    for (const QJsonValue &v : triggers) {
        QJsonObject obj = v.toObject();
        addTriggerRow(obj["pattern"].toString(), obj["action_type"].toString("notify"),
                      obj["action_value"].toString(), obj["enabled"].toBool(true));
    }

    // Keybindings
    for (const auto &[action, defaultKey] : Config::defaultKeybindings()) {
        int row = m_keybindingTable->rowCount();
        m_keybindingTable->insertRow(row);
        auto *actionItem = new QTableWidgetItem(action);
        actionItem->setFlags(actionItem->flags() & ~Qt::ItemIsEditable);
        m_keybindingTable->setItem(row, 0, actionItem);
        QString key = m_config->keybinding(action, defaultKey);
        auto *keyEdit = new QKeySequenceEdit(QKeySequence(key));
        m_keybindingTable->setCellWidget(row, 1, keyEdit);
    }

    // Profiles — load into pending state. Save/Delete/Load buttons
    // mutate m_pendingProfiles; applySettings() commits, reject()
    // discards. m_profileCombo is a derived view of m_pendingProfiles
    // (not m_config->profiles()) so an in-dialog "Save" + "Cancel"
    // sequence visibly removes the never-committed profile from the
    // list rather than silently leaving it in m_config.
    m_pendingProfiles = m_config->profiles();
    m_pendingActiveProfile = m_config->activeProfile();
    m_profileCombo->clear();
    for (auto it = m_pendingProfiles.begin(); it != m_pendingProfiles.end(); ++it)
        m_profileCombo->addItem(it.key());
    if (!m_pendingActiveProfile.isEmpty()) {
        const int idx = m_profileCombo->findText(m_pendingActiveProfile);
        if (idx >= 0) m_profileCombo->setCurrentIndex(idx);
    }

    m_loadedConfig = m_config->rawData();
    m_loadedForm = formValues();
}

// ANTS-1178 — a Highlights or Triggers row is saved only when its pattern
// is empty, or valid and not the catastrophic-regex shape (`(.+)+`,
// alternation under a quantifier, and so on).
static bool isUsablePattern(const QString &pattern) {
    if (pattern.isEmpty()) return true;
    return QRegularExpression(pattern).isValid()
        && !AuditEngine::isCatastrophicRegex(pattern);
}

QStringList SettingsDialog::unusablePatterns(const QString &tabName,
                                             const QStringList &patterns) {
    QStringList bad;
    for (const QString &pattern : patterns) {
        if (isUsablePattern(pattern)) continue;
        const QRegularExpression re(pattern);
        const QString why = re.isValid() ? QStringLiteral("it could freeze the terminal")
                                         : re.errorString();
        bad << QStringLiteral("%1: \"%2\" (%3)").arg(tabName, pattern, why);
    }
    return bad;
}

static QStringList patternColumn(const QTableWidget *table) {
    QStringList patterns;
    for (int row = 0; row < table->rowCount(); ++row) {
        const auto *item = table->item(row, 0);
        patterns << (item ? item->text() : QString());
    }
    return patterns;
}

bool SettingsDialog::patternsSaveable() {
    const QStringList bad =
        unusablePatterns(QStringLiteral("Highlights"), patternColumn(m_highlightTable))
        + unusablePatterns(QStringLiteral("Triggers"), patternColumn(m_triggerTable));
    if (bad.isEmpty()) return true;
    // Plain text: a pattern such as `<b>(` must show as typed.
    QMessageBox box(QMessageBox::Warning, QStringLiteral("Settings not saved"),
        QStringLiteral("These patterns have a mistake, so nothing was saved yet:\n\n%1\n\n"
                       "Fix them, or delete the rows, then save again.")
            .arg(bad.join(QChar('\n'))),
        QMessageBox::Ok, this);
    box.setTextFormat(Qt::PlainText);
    box.exec();
    return false;
}

QJsonObject SettingsDialog::formValues() const {
    Config to = Config::scratch(m_loadedConfig);
    // General
    QString shell;   // index 0, the login shell, stores ""
    if (m_shellCombo->currentText() == QLatin1String(kCustomShell))
        shell = m_shellCustom->text().trimmed();
    else if (m_shellCombo->currentIndex() > 0)
        shell = m_shellCombo->currentText();
    to.setShellCommand(shell);
    to.setTabTitleFormat(m_tabTitleFormat->currentData().toString());
    to.setEditorCommand(m_editorCmd->text().trimmed());
    to.setImagePasteDir(m_imagePasteDir->text().trimmed());
    to.setNotificationTimeoutMs(m_notificationTimeout->value() * 1000);
    to.setSessionLogKeepDays(m_sessionLogKeepDays->value());
    to.setClaudeContextWindowTokens(m_claudeContextWindow->value());
    to.setClaudeContextWarnPercent(m_claudeContextWarn->value());
    to.setClaudeAutoModelHomeTier(m_claudeAutoModelHomeTier->currentData().toString());
    to.setClaudeWaitAlerts(m_claudeWaitAlerts->currentData().toString());
    to.setSessionManager({m_sessionManagerEnabled->isChecked(), m_sessionWarnMb->value(),
                          m_sessionCriticalMb->value(), m_sessionAutoPark->isChecked(),
                          m_sessionMinIdle->value(), m_sessionBusyCpu->value()});
    for (const GeneralCheck &row : generalChecks())
        (to.*row.set)((this->*row.box)->isChecked());

    // Appearance
    to.setFontFamily(m_fontFamily->currentFont().family());
    to.setFontSize(m_fontSize->value());
    to.setTheme(m_themeCombo->currentText());
    to.setOpacity(m_opacitySlider->value() / 100.0);
    to.setBackgroundBlur(m_backgroundBlur->isChecked());
    to.setTerminalPadding(m_paddingSpinner->value());
    to.setWindowFixedSize(m_fixedWindowSize->isChecked());
    to.setWindowColumns(m_windowColumns->value());
    to.setWindowRows(m_windowRows->value());
    to.setBadgeText(m_badgeEdit->text().trimmed());
    to.setAutoColorScheme(m_autoColorScheme->isChecked());
    to.setDarkTheme(m_darkThemeCombo->currentText());
    to.setLightTheme(m_lightThemeCombo->currentText());

    // Terminal
    to.setScrollbackLines(m_scrollbackLines->value());
    to.setScrollbackMaxMib(m_scrollbackMaxMib->value());
    to.setShowCommandMarks(m_showCommandMarks->isChecked());
    to.setRememberCommands(m_rememberCommands->isChecked());
    to.setQuakeMode(m_quakeMode->isChecked());
    to.setQuakeHotkey(m_quakeHotkey->text().trimmed());

    // AI
    to.setAiEnabled(m_aiEnabled->isChecked());
    to.setAiEndpoint(m_aiEndpoint->text().trimmed());
    to.setAiApiKey(m_aiApiKey->text().trimmed());
    to.setAiModel(m_aiModel->text().trimmed());
    to.setAiContextLines(m_aiContextLines->value());

    // Highlights. ANTS-1178: drop rows whose pattern is invalid or
    // matches the catastrophic-regex shape (`(.+)+`, alternation
    // under a quantifier, etc.). A pattern that backtracks
    // pathologically inside the terminal hot path crashes responsive
    // typing without crashing the process — the worst kind of latent
    // UX bug. OK and Apply refuse such a row first, with a warning
    // (patternsSaveable, ANTS-6979); this drop is the backstop.
    QJsonArray highlights;
    for (int row = 0; row < m_highlightTable->rowCount(); ++row) {
        QJsonObject obj;
        auto *item = m_highlightTable->item(row, 0);
        const QString pattern = item ? item->text() : QString();
        if (!isUsablePattern(pattern)) continue;
        obj["pattern"] = pattern;
        auto *fgBtn = qobject_cast<QPushButton *>(m_highlightTable->cellWidget(row, 1));
        obj["fg"] = fgBtn ? fgBtn->property(kHighlightColour).toString() : QString();
        auto *bgBtn = qobject_cast<QPushButton *>(m_highlightTable->cellWidget(row, 2));
        obj["bg"] = bgBtn ? bgBtn->property(kHighlightColour).toString() : QString();
        auto *check = qobject_cast<QCheckBox *>(m_highlightTable->cellWidget(row, 3));
        obj["enabled"] = check ? check->isChecked() : true;
        highlights.append(obj);
    }
    to.setHighlightRules(highlights);

    // Triggers. Same isUsablePattern gate as Highlights above.
    QJsonArray triggers;
    for (int row = 0; row < m_triggerTable->rowCount(); ++row) {
        QJsonObject obj;
        auto *item = m_triggerTable->item(row, 0);
        const QString pattern = item ? item->text() : QString();
        if (!isUsablePattern(pattern)) continue;
        obj["pattern"] = pattern;
        auto *typeCombo = qobject_cast<QComboBox *>(m_triggerTable->cellWidget(row, 1));
        obj["action_type"] = typeCombo ? typeCombo->currentText() : "notify";
        auto *valItem = m_triggerTable->item(row, 2);
        obj["action_value"] = valItem ? valItem->text() : "";
        auto *check = qobject_cast<QCheckBox *>(m_triggerTable->cellWidget(row, 3));
        obj["enabled"] = check ? check->isChecked() : true;
        triggers.append(obj);
    }
    to.setTriggerRules(triggers);

    // Keybindings
    for (int row = 0; row < m_keybindingTable->rowCount(); ++row) {
        auto *actionItem = m_keybindingTable->item(row, 0);
        auto *keyEdit = qobject_cast<QKeySequenceEdit *>(m_keybindingTable->cellWidget(row, 1));
        if (!actionItem || !keyEdit) continue;
        // Compared as keys: the edit can spell the same shortcut differently.
        const QKeySequence key = keyEdit->keySequence();
        if (key != QKeySequence(to.keybinding(actionItem->text())))
            to.setKeybinding(actionItem->text(), key.toString());
    }

    // Profiles — the pending state. Save/Delete/Load slots
    // mutated m_pendingProfiles + m_pendingActiveProfile only; this
    // is the single point where they reach the settings. Cancel skips
    // applySettings entirely so the pending edits are discarded with
    // the dialog.
    to.setProfiles(m_pendingProfiles);
    to.setActiveProfile(m_pendingActiveProfile);

    return to.rawData();
}

// ANTS-8090 — only what the user changed here is saved. A setting changed
// elsewhere while the dialog was open, in another window or by hand, stands.
void SettingsDialog::applySettings() {
    std::vector<bool> was;
    for (const GeneralCheck &row : generalChecks()) was.push_back((m_config->*row.get)());
    const QJsonObject form = formValues();
    m_config->takeChanges(m_loadedForm, form);
    m_loadedForm = form;
    size_t i = 0;
    for (const GeneralCheck &row : generalChecks()) {
        if (row.applied) row.applied(*m_config, was[i], (m_config->*row.get)());
        ++i;
    }

    // Plugins — collect checked permissions per plugin and persist. We write
    // for every plugin we know about (including ones with zero checked boxes
    // so that revocation-to-none is persisted as an empty array rather than
    // leaving the old grant list in place).
    for (auto pit = m_pluginPermissionChecks.constBegin();
         pit != m_pluginPermissionChecks.constEnd(); ++pit) {
        QStringList granted;
        for (auto cit = pit.value().constBegin(); cit != pit.value().constEnd(); ++cit) {
            if (cit.value() && cit.value()->isChecked()) granted << cit.key();
        }
        m_config->setPluginGrants(pit.key(), granted);
    }
    // Only the switches that moved: writing the rest would pin every plugin
    // that loads today into a list the user never made.
    for (PluginDisplay &info : m_plugins) {
        const QCheckBox *box = m_pluginEnabledChecks.value(info.folder);
        if (!box || box->isChecked() == info.enabled) continue;
        info.enabled = box->isChecked();
        m_config->setPluginEnabled(info.folder, info.enabled);
    }

    emit settingsChanged();

    // ANTS-7047 — the system's light or dark mode may have picked another
    // theme just now; the greyed picker names the one on screen.
    m_themeCombo->setCurrentText(m_config->theme());
    m_loadedForm = formValues();
}

// --- Claude Code hooks ---
//
// ANTS-5558 — the file work lives in ants::claude_setup (src/claudesetup.cpp),
// shared with the welcome dialog so the two cannot drift. These keep the
// Settings tab's buttons, status labels and message boxes.

void SettingsDialog::refreshClaudeHooksStatus() {
    if (!m_claudeHooksStatus) return;
    m_claudeHooksStatus->setText(ants::claude_setup::statusHooksStatus().detail);
}

void SettingsDialog::installClaudeHooks() {
    const ants::claude_setup::Outcome o = ants::claude_setup::installStatusHooks();
    refreshClaudeHooksStatus();
    if (o.ok) QMessageBox::information(this, "Install hooks", o.message);
    else      QMessageBox::warning(this, "Install hooks", o.message);
}

void SettingsDialog::refreshClaudeGitContextStatus() {
    if (!m_claudeGitContextStatus) return;
    m_claudeGitContextStatus->setText(ants::claude_setup::gitContextStatus().detail);
}

void SettingsDialog::installClaudeGitContextHook() {
    const ants::claude_setup::Outcome o = ants::claude_setup::installGitContextHook();
    refreshClaudeGitContextStatus();
    if (o.ok) QMessageBox::information(this, "Install git-context hook", o.message);
    else      QMessageBox::warning(this, "Install git-context hook", o.message);
}

void SettingsDialog::refreshHookPackStatus() {
    if (!m_hookPackStatus) return;
    const ants::claude_setup::Status s =
        ants::claude_setup::hookPackStatus(ants::claude_setup::defaultHookPackDirs());
    m_hookPackStatus->setText(s.detail);
    m_installHookPackBtn->setEnabled(s.state != ants::claude_setup::State::Unavailable);
}

void SettingsDialog::installHookPack() {
    const ants::claude_setup::Outcome o =
        ants::claude_setup::installHookPack(ants::claude_setup::defaultHookPackDirs());
    refreshHookPackStatus();
    if (o.ok) QMessageBox::information(this, "Install hook pack", o.message);
    else      QMessageBox::warning(this, "Install hook pack", o.message);
}
