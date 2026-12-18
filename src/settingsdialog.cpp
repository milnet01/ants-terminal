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

}  // namespace

void SettingsDialog::setupGeneralTab(QWidget *tab) {
    auto *layout = new QFormLayout(tab);

    m_shellCombo = new QComboBox(tab);
    m_shellCombo->addItems({"Default (login shell)", "bash", "zsh", "fish", "Custom..."});
    m_shellCustom = new QLineEdit(tab);
    m_shellCustom->setPlaceholderText("/path/to/shell");
    m_shellCustom->setVisible(false);
    connect(m_shellCombo, &QComboBox::currentTextChanged, this, [this](const QString &text) {
        m_shellCustom->setVisible(text == "Custom...");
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

    m_autoCopy = new QCheckBox("Auto-copy text on selection", tab);
    layout->addRow(m_autoCopy);

    m_confirmDangerousPaste = new QCheckBox(
        "Confirm multi-line / dangerous pastes (sudo, curl | sh, control chars)", tab);
    layout->addRow(m_confirmDangerousPaste);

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
    // Writes ~/.config/ants-terminal/hooks/claude-forward.sh and merges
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
    m_replyPagesCheck = new QCheckBox(
        "Draw Claude's answers as pages (Ants copy of Intelligent UI)", tab);
    m_replyPagesCheck->setToolTip(
        "Installs Ants' copy of the Intelligent UI add-on for Claude Code, "
        "which draws Claude's answers as formatted pages and gives each code "
        "block a \"Resume in new session\" button. Turns the original add-on "
        "off while it is on.");
    m_replyPagesCheck->setChecked(m_config->claudeReplyPagesEnabled());
    m_replyPagesStatus = new QLabel(tab);
    m_replyPagesStatus->setWordWrap(true);
    // The switch belongs to the window, so a run survives the dialog closing
    // (a config change elsewhere rebuilds it); a reopened dialog finds it.
    QObject *owner = parentWidget() ? static_cast<QObject *>(parentWidget()) : this;
    m_replyPagesSwitch = owner->findChild<ReplyPagesSwitch *>(QString(), Qt::FindDirectChildrenOnly);
    if (!m_replyPagesSwitch) m_replyPagesSwitch = new ReplyPagesSwitch(m_config, owner);
    if (m_replyPagesSwitch->isRunning()) {
        m_replyPagesCheck->setEnabled(false);
        m_replyPagesStatus->setText("Working…");
    }
    connect(m_replyPagesCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_replyPagesCheck->setEnabled(false);
        m_replyPagesStatus->setText(on ? "Turning on…" : "Turning off…");
        if (on) m_replyPagesSwitch->turnOn();
        else m_replyPagesSwitch->turnOff();
    });
    connect(m_replyPagesSwitch, &ReplyPagesSwitch::finished, this,
            [this](bool on, const QString &status) {
                const QSignalBlocker block(m_replyPagesCheck);
                m_replyPagesCheck->setChecked(on);
                m_replyPagesCheck->setEnabled(true);
                m_replyPagesStatus->setText(status);
            });
    layout->addRow(QString(), m_replyPagesCheck);
    layout->addRow(QString(), m_replyPagesStatus);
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
        "tool routing) into ~/.claude/hooks/ and adds them to "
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
        "permission prompt, a question, or a plan to approve.");
    layout->addRow(m_claudeTabStatusIndicator);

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
        "observing your Claude sessions; the model picker and the MCP "
        "options below grey out. Enabling takes effect on the next Ants launch; "
        "disabling takes effect immediately.");
    layout->addRow(m_claudeMcpEnabled);

    // ANTS-3572 — status-bar "tokens saved" pill on/off. Independent of the
    // auto-switcher; default on (a token-saving surface ships enabled). The
    // ledger keeps accruing when off — only the widget is hidden (INV-11).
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

    // ANTS-5754 — the model-suggestion chip, on its own. Independent of the
    // auto-switcher below, which hides the chip anyway while it is on.
    m_claudeModelSuggestionChip = new QCheckBox(
        "Show model suggestions in the status bar", tab);
    m_claudeModelSuggestionChip->setToolTip(
        "When on, a button such as \"→ Haiku\" appears in the status bar "
        "when Ants thinks a different Claude model suits the current work. "
        "Clicking it switches; nothing switches on its own. On by default.");
    layout->addRow(m_claudeModelSuggestionChip);

    // ANTS-1735 §2.7 — single prominent toggle for the autonomous
    // model switcher. Quietly swaps Claude Code between Haiku /
    // Sonnet / Opus at turn boundaries so the user never has to
    // think about it. The dwell + floor knobs stay config-file-only
    // (`claude.auto_model_min_dwell_sec`, `claude.auto_model_floor`).
    m_claudeAutoModelSwitch = new QCheckBox(
        "Let Ants pick the Claude model for me", tab);
    m_claudeAutoModelSwitch->setToolTip(
        "When on, Ants swaps Claude Code between fast/cheap and big/slow "
        "models for you — only ever between turns and before you start "
        "typing, so it never interrupts. Off by default. The Shape A "
        "recommender chip is suppressed while this is on.");
    layout->addRow(m_claudeAutoModelSwitch);

    // ANTS-1974 — home/baseline tier dropdown. The auto-switcher centres on
    // this tier (neutral band → home; only downgrades below it on clear
    // evidence, only upgrades above it on heavy work). Default Sonnet
    // reproduces the pre-1974 behaviour.
    m_claudeAutoModelHomeTier = new QComboBox(tab);
    m_claudeAutoModelHomeTier->addItem("Haiku (cheapest baseline)", "haiku");
    m_claudeAutoModelHomeTier->addItem("Sonnet (balanced baseline)", "sonnet");
    m_claudeAutoModelHomeTier->addItem("Opus (most capable baseline)", "opus");
    m_claudeAutoModelHomeTier->setToolTip(
        "The model Ants treats as your baseline. The auto-switcher stays on "
        "this tier for ordinary work, steps down only on clear mechanical "
        "evidence, and steps up only on heavy work. Pick Opus to keep Claude "
        "on the most capable model and only drop to Sonnet/Haiku when the work "
        "is clearly cheap. Default: Sonnet.");
    layout->addRow("  Home model (auto-switch baseline)", m_claudeAutoModelHomeTier);

    // ANTS-1893 — surfacing mute sub-toggles. Greyed out when the
    // master toggle above is off (INV-14 master mirror).
    m_claudeAutoModelToast = new QCheckBox(
        "  Show a toast when a switch fires", tab);
    m_claudeAutoModelToast->setToolTip(
        "When on, a brief status-bar message announces each auto-switch "
        "(e.g. \"Ants switched: Opus → Haiku (commit intent)\"). On by "
        "default. Mute if you find it noisy; the chip-pulse and Undo "
        "button still work.");
    layout->addRow(m_claudeAutoModelToast);

    m_claudeAutoModelChipPulse = new QCheckBox(
        "  Pulse the model chip when a switch fires", tab);
    m_claudeAutoModelChipPulse->setToolTip(
        "When on, the per-tab model chip in the status bar flashes a "
        "brief accent border (~0.6 s) on every auto-switch — peripheral "
        "catch without reading. On by default.");
    layout->addRow(m_claudeAutoModelChipPulse);

    m_claudeAutoModelUndo = new QCheckBox(
        "  Show an \"Undo\" button for 10 s after a switch", tab);
    m_claudeAutoModelUndo->setToolTip(
        "When on, an \"Undo: back to <Tier>\" button appears in the "
        "status bar for 10 seconds after each switch — click to revert. "
        "The undo trips the 10-minute cool-down so the switcher won't "
        "immediately re-fire the same pick. On by default.");
    layout->addRow(m_claudeAutoModelUndo);

    // INV-14 — sub-toggles mirror the master toggle's enabled state
    // live. Greyed-but-checked is the muted-default state; flipping
    // master back on restores the user's prior choice. `allowed` false
    // greys them all whatever the checkbox says (the MCP master is off).
    auto mirrorMaster = [this](bool allowed = true) {
        const bool on = allowed && m_claudeAutoModelSwitch->isChecked();
        if (m_claudeAutoModelHomeTier)  m_claudeAutoModelHomeTier->setEnabled(on);
        if (m_claudeAutoModelToast)     m_claudeAutoModelToast->setEnabled(on);
        if (m_claudeAutoModelChipPulse) m_claudeAutoModelChipPulse->setEnabled(on);
        if (m_claudeAutoModelUndo)      m_claudeAutoModelUndo->setEnabled(on);
    };
    // ANTS-1983 — use toggled(bool), not stateChanged(int). The handler
    // ignores the payload (it re-reads isChecked() via mirrorMaster), and
    // this is a 2-state checkbox, so toggled is behaviourally identical.
    // toggled has existed since Qt 5 and is not deprecated, so it builds
    // on the Qt 6.2 release floor AND silences the Qt 6.9+ deprecation of
    // stateChanged(int) — without the version guard that
    // checkStateChanged(Qt::CheckState) (Qt 6.7+) would have required.
    // ANTS-6620 — pass the MCP master's state, so loading switch_enabled=true
    // with MCP off does not re-enable the sub-toggles mirrorMcpMaster greyed.
    connect(m_claudeAutoModelSwitch, &QCheckBox::toggled, this,
            [this, mirrorMaster](bool) {
                mirrorMaster(m_claudeMcpEnabled->isChecked());
            });
    mirrorMaster();   // initial state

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

    // The status bar's context meter measures against this. Claude Code does
    // not record the window size anywhere Ants can read, so it is a setting.
    // Not gated by the MCP master toggle: the meter reads the transcript.
    m_claudeContextWindow = new QSpinBox(tab);
    m_claudeContextWindow->setRange(Config::kMinContextWindowTokens,
                                    Config::kMaxContextWindowTokens);
    m_claudeContextWindow->setSingleStep(100'000);
    m_claudeContextWindow->setGroupSeparatorShown(true);
    m_claudeContextWindow->setSuffix(tr(" tokens"));
    m_claudeContextWindow->setToolTip(tr(
        "How much Claude Code can hold in its context. The status bar's "
        "\"Context\" meter shows how full it is against this number. "
        "1,000,000 suits the large-context models; use 200,000 for a "
        "standard one."));
    layout->addRow(tr("Claude context window:"), m_claudeContextWindow);

    // ANTS-1901 — the MCP master toggle gates the whole Claude group.
    // Defined here (after every child widget exists) so it can reference
    // them. When off, the auto-switch checkbox, orientation hook, and
    // terse and offload toggles grey out — and the auto-switch sub-toggles
    // with them. The tokens-saved pill, the model-suggestion chip and the
    // context window stay live: they only show or size a status-bar widget;
    // when on, the sub-toggles still follow the auto-switch checkbox
    // (mirrorMaster), so the two-level hierarchy composes. Disabling a
    // checkbox never unchecks it, so flipping the master back on restores
    // each child's prior choice. loadSettings()'s setChecked fires this
    // via the toggled signal, so the loaded state is reflected with no
    // restart.
    auto mirrorMcpMaster = [this, mirrorMaster]() {
        const bool on = m_claudeMcpEnabled->isChecked();
        if (m_claudeAutoModelSwitch) m_claudeAutoModelSwitch->setEnabled(on);
        if (m_claudeMcpOrientation)  m_claudeMcpOrientation->setEnabled(on);
        if (m_claudeMcpTerse)        m_claudeMcpTerse->setEnabled(on);
        if (m_claudeMcpOffload)      m_claudeMcpOffload->setEnabled(on);
        mirrorMaster(on);   // sub-toggles follow the auto-switch checkbox
    };
    connect(m_claudeMcpEnabled, &QCheckBox::toggled,
            this, [mirrorMcpMaster](bool) { mirrorMcpMaster(); });
    mirrorMcpMaster();   // initial combined state

    // Restore Defaults — resets ONLY the General-tab controls to the
    // defaults Config's getters return (ANTS-6297: read from
    // Config::defaults(), never a second copy). Doesn't touch m_config
    // until the user clicks Apply or OK; Cancel rolls everything back.
    auto *generalDefaultsBtn = new QPushButton("Restore Defaults (General tab)", tab);
    generalDefaultsBtn->setObjectName(QStringLiteral("restoreDefaultsGeneral"));
    connect(generalDefaultsBtn, &QPushButton::clicked, this, [this]() {
        const Config defaults = Config::defaults();
        m_shellCombo->setCurrentIndex(0);  // Default (login shell): shellCommand() is ""
        m_shellCustom->clear();
        m_tabTitleFormat->setCurrentIndex(
            m_tabTitleFormat->findData(defaults.tabTitleFormat()));
        m_sessionPersistence->setChecked(defaults.sessionPersistence());
        m_sessionLogging->setChecked(defaults.sessionLogging());
        m_autoCopy->setChecked(defaults.autoCopyOnSelect());
        m_confirmDangerousPaste->setChecked(defaults.confirmDangerousPaste());
        m_confirmCloseWithProcesses->setChecked(defaults.confirmCloseWithProcesses());
        m_updateCheckOnStartup->setChecked(defaults.updateCheckOnStartup());
        m_editorCmd->setText(defaults.editorCommand());
        m_imagePasteDir->setText(defaults.imagePasteDir());
        m_notificationTimeout->setValue(defaults.notificationTimeoutMs() / 1000);
        m_claudeTabStatusIndicator->setChecked(defaults.claudeTabStatusIndicator());
        const QJsonObject autoModel = defaults.claudeAutoModel();
        if (m_claudeAutoModelSwitch)
            m_claudeAutoModelSwitch->setChecked(autoModel.value("switch_enabled").toBool());
        if (m_claudeModelSuggestionChip)  // ANTS-5754
            m_claudeModelSuggestionChip->setChecked(defaults.claudeModelSuggestionChipEnabled());
        if (m_claudeTokensSavedChip)  // ANTS-7174
            m_claudeTokensSavedChip->setChecked(defaults.claudeTokensSavedChipEnabled());
        if (m_claudeAutoModelHomeTier)  // ANTS-1974
            m_claudeAutoModelHomeTier->setCurrentIndex(
                m_claudeAutoModelHomeTier->findData(autoModel.value("home_tier").toString()));
        // ANTS-1893 — surfacing toggles.
        if (m_claudeAutoModelToast)
            m_claudeAutoModelToast->setChecked(defaults.claudeAutoModelToastEnabled());
        if (m_claudeAutoModelChipPulse)
            m_claudeAutoModelChipPulse->setChecked(defaults.claudeAutoModelChipPulseEnabled());
        if (m_claudeAutoModelUndo)
            m_claudeAutoModelUndo->setChecked(defaults.claudeAutoModelUndoEnabled());
        if (m_claudeMcpEnabled) m_claudeMcpEnabled->setChecked(defaults.claudeMcpEnabled());
        if (m_claudeMcpOrientation)
            m_claudeMcpOrientation->setChecked(defaults.claudeMcpOrientationEnabled());
        if (m_claudeMcpTerse) m_claudeMcpTerse->setChecked(defaults.claudeMcpTerseResponses());
        if (m_claudeMcpOffload)
            m_claudeMcpOffload->setChecked(defaults.claudeMcpOffloadLargeResults());
        if (m_claudeContextWindow)
            m_claudeContextWindow->setValue(defaults.claudeContextWindowTokens());
    });
    layout->addRow(QString(), generalDefaultsBtn);
}

// ANTS-5570 — the Claude Code workflow pack Ants carries. On asks first,
// with the token-cost warning, then installs it; off uninstalls it. Like
// the reply-pages switch, it belongs to the window and runs in the background.
void SettingsDialog::addWorkflowPackRow(QWidget *tab, QFormLayout *layout) {
    m_workflowPackCheck = new QCheckBox("Add the Claude Code workflow pack (uses extra tokens)", tab);
    m_workflowPackCheck->setToolTip(
        "Installs the ants-workflow plugin for Claude Code: skills that write, "
        "test, document and check code with a check at each step, plus "
        "standards and a project skeleton. It makes tasks cost more tokens.");
    m_workflowPackCheck->setChecked(m_config->claudeWorkflowPackEnabled());
    m_workflowPackStatus = new QLabel(tab);
    m_workflowPackStatus->setWordWrap(true);
    QObject *owner = parentWidget() ? static_cast<QObject *>(parentWidget()) : this;
    m_workflowPackSwitch = owner->findChild<WorkflowPackSwitch *>(QString(), Qt::FindDirectChildrenOnly);
    if (!m_workflowPackSwitch)
        m_workflowPackSwitch = new WorkflowPackSwitch(
            m_config, WorkflowPackSwitch::defaultPackDirs(), owner);
    if (m_workflowPackSwitch->isRunning()) {
        m_workflowPackCheck->setEnabled(false);
        m_workflowPackStatus->setText("Working…");
    }
    connect(m_workflowPackCheck, &QCheckBox::toggled, this, [this](bool on) {
        if (on && !confirmWorkflowPack(this)) {
            const QSignalBlocker block(m_workflowPackCheck);
            m_workflowPackCheck->setChecked(false);
            return;
        }
        m_workflowPackCheck->setEnabled(false);
        m_workflowPackStatus->setText(on ? "Turning on…" : "Turning off…");
        if (on) m_workflowPackSwitch->turnOn();
        else m_workflowPackSwitch->turnOff();
    });
    connect(m_workflowPackSwitch, &WorkflowPackSwitch::finished, this,
            [this](bool on, const QString &status) {
                const QSignalBlocker block(m_workflowPackCheck);
                m_workflowPackCheck->setChecked(on);
                m_workflowPackCheck->setEnabled(true);
                m_workflowPackStatus->setText(status);
            });
    layout->addRow(QString(), m_workflowPackCheck);
    layout->addRow(QString(), m_workflowPackStatus);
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
    auto syncAutoColor = [this]() {
        const bool on = m_autoColorScheme->isChecked();
        m_darkThemeCombo->setEnabled(on);
        m_lightThemeCombo->setEnabled(on);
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
// MainWindow. The tab is always present; when no plugins are loaded (either
// Lua is not compiled in or the user has no plugins installed), we show an
// explanatory label and hide the scroll list.
void SettingsDialog::setupPluginsTab(QWidget *tab) {
    auto *layout = new QVBoxLayout(tab);

    auto *header = new QLabel(
        "Plugin capability audit. Each plugin lists the permissions it "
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

QString SettingsDialog::describePluginPermission(const QString &p) {
    if (p == "clipboard.write") return "Write to the system clipboard.";
    if (p == "settings")        return "Store key/value settings under the plugin's name.";
    if (p == "net")             return "Reserved for future use (network access).";
    if (p == "terminal.read")   return "Read what the terminal prints.";
    if (p == "input.keys")      return "See the keys you type, never while you type a password.";
    return QString();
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

        if (!info.description.isEmpty()) {
            auto *desc = new QLabel(info.description, group);
            desc->setWordWrap(true);
            desc->setStyleSheet("color: palette(mid);");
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
                QString tip = describePluginPermission(perm);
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

void SettingsDialog::loadSettings() {
    // General
    QString shell = m_config->shellCommand();
    if (shell.isEmpty()) {
        m_shellCombo->setCurrentIndex(0);
    } else if (shell == "bash" || shell == "zsh" || shell == "fish") {
        m_shellCombo->setCurrentText(shell);
    } else {
        m_shellCombo->setCurrentText("Custom...");
        m_shellCustom->setText(shell);
        m_shellCustom->setVisible(true);
    }
    m_sessionPersistence->setChecked(m_config->sessionPersistence());
    m_sessionLogging->setChecked(m_config->sessionLogging());
    m_autoCopy->setChecked(m_config->autoCopyOnSelect());
    m_confirmDangerousPaste->setChecked(m_config->confirmDangerousPaste());
    m_confirmCloseWithProcesses->setChecked(m_config->confirmCloseWithProcesses());
    m_updateCheckOnStartup->setChecked(m_config->updateCheckOnStartup());
    m_editorCmd->setText(m_config->editorCommand());
    m_imagePasteDir->setText(m_config->imagePasteDir());
    if (m_notificationTimeout)
        m_notificationTimeout->setValue(m_config->notificationTimeoutMs() / 1000);
    if (m_claudeTabStatusIndicator)
        m_claudeTabStatusIndicator->setChecked(m_config->claudeTabStatusIndicator());
    if (m_claudeAutoModelSwitch)
        m_claudeAutoModelSwitch->setChecked(
            m_config->claudeAutoModel().value("switch_enabled").toBool());
    if (m_claudeAutoModelHomeTier) {
        const QString home = m_config->claudeAutoModel()
            .value("home_tier").toString(QStringLiteral("sonnet"));
        const int idx = m_claudeAutoModelHomeTier->findData(home);
        m_claudeAutoModelHomeTier->setCurrentIndex(idx >= 0 ? idx
            : m_claudeAutoModelHomeTier->findData(QStringLiteral("sonnet")));
    }
    // ANTS-1893 — load the three surfacing mute toggles (default TRUE).
    if (m_claudeAutoModelToast)
        m_claudeAutoModelToast->setChecked(m_config->claudeAutoModelToastEnabled());
    if (m_claudeAutoModelChipPulse)
        m_claudeAutoModelChipPulse->setChecked(m_config->claudeAutoModelChipPulseEnabled());
    if (m_claudeAutoModelUndo)
        m_claudeAutoModelUndo->setChecked(m_config->claudeAutoModelUndoEnabled());
    if (m_claudeModelSuggestionChip)  // ANTS-5754
        m_claudeModelSuggestionChip->setChecked(
            m_config->claudeModelSuggestionChipEnabled());
    if (m_claudeTokensSavedChip)  // ANTS-3572
        m_claudeTokensSavedChip->setChecked(m_config->claudeTokensSavedChipEnabled());
    if (m_claudeUpdateBeforeSession)  // ANTS-7844
        m_claudeUpdateBeforeSession->setChecked(m_config->claudeUpdateBeforeSession());
    if (m_claudeMcpEnabled)
        m_claudeMcpEnabled->setChecked(m_config->claudeMcpEnabled());
    if (m_claudeMcpOrientation)
        m_claudeMcpOrientation->setChecked(m_config->claudeMcpOrientationEnabled());
    if (m_claudeMcpTerse)
        m_claudeMcpTerse->setChecked(m_config->claudeMcpTerseResponses());
    if (m_claudeMcpOffload)
        m_claudeMcpOffload->setChecked(m_config->claudeMcpOffloadLargeResults());
    if (m_claudeContextWindow)
        m_claudeContextWindow->setValue(m_config->claudeContextWindowTokens());

    int fmtIdx = m_tabTitleFormat->findData(m_config->tabTitleFormat());
    if (fmtIdx >= 0) m_tabTitleFormat->setCurrentIndex(fmtIdx);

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

void SettingsDialog::applySettings() {
    // General
    QString shell;
    if (m_shellCombo->currentIndex() == 0) {
        shell = "";
    } else if (m_shellCombo->currentText() == "Custom...") {
        shell = m_shellCustom->text().trimmed();
    } else {
        shell = m_shellCombo->currentText();
    }
    m_config->setShellCommand(shell);
    m_config->setSessionPersistence(m_sessionPersistence->isChecked());
    m_config->setSessionLogging(m_sessionLogging->isChecked());
    m_config->setAutoCopyOnSelect(m_autoCopy->isChecked());
    m_config->setConfirmDangerousPaste(m_confirmDangerousPaste->isChecked());
    m_config->setConfirmCloseWithProcesses(m_confirmCloseWithProcesses->isChecked());
    m_config->setUpdateCheckOnStartup(m_updateCheckOnStartup->isChecked());
    m_config->setEditorCommand(m_editorCmd->text().trimmed());
    m_config->setImagePasteDir(m_imagePasteDir->text().trimmed());
    m_config->setTabTitleFormat(m_tabTitleFormat->currentData().toString());
    if (m_notificationTimeout)
        m_config->setNotificationTimeoutMs(m_notificationTimeout->value() * 1000);
    if (m_claudeTabStatusIndicator)
        m_config->setClaudeTabStatusIndicator(m_claudeTabStatusIndicator->isChecked());
    if (m_claudeMcpEnabled)
        m_config->setClaudeMcpEnabled(m_claudeMcpEnabled->isChecked());
    if (m_claudeAutoModelSwitch)
        m_config->setClaudeAutoModelSwitch(m_claudeAutoModelSwitch->isChecked());
    if (m_claudeAutoModelHomeTier)
        m_config->setClaudeAutoModelHomeTier(
            m_claudeAutoModelHomeTier->currentData().toString());
    // ANTS-1893 — persist the three surfacing mute toggles.
    if (m_claudeAutoModelToast)
        m_config->setClaudeAutoModelToastEnabled(m_claudeAutoModelToast->isChecked());
    if (m_claudeAutoModelChipPulse)
        m_config->setClaudeAutoModelChipPulseEnabled(m_claudeAutoModelChipPulse->isChecked());
    if (m_claudeAutoModelUndo)
        m_config->setClaudeAutoModelUndoEnabled(m_claudeAutoModelUndo->isChecked());
    if (m_claudeModelSuggestionChip)  // ANTS-5754
        m_config->setClaudeModelSuggestionChipEnabled(
            m_claudeModelSuggestionChip->isChecked());
    if (m_claudeTokensSavedChip)  // ANTS-3572
        m_config->setClaudeTokensSavedChipEnabled(m_claudeTokensSavedChip->isChecked());
    if (m_claudeUpdateBeforeSession)  // ANTS-7844
        m_config->setClaudeUpdateBeforeSession(m_claudeUpdateBeforeSession->isChecked());
    if (m_claudeMcpOrientation) {
        const bool wasEnabled = m_config->claudeMcpOrientationEnabled();
        const bool nowEnabled = m_claudeMcpOrientation->isChecked();
        m_config->setClaudeMcpOrientationEnabled(nowEnabled);
        // ANTS-1897 — apply toggle immediately so the user does not
        // have to restart Ants to see the hook entry appear/disappear
        // in ~/.claude/settings.json.
        if (wasEnabled != nowEnabled) {
            if (nowEnabled) ants::mcp_orientation::install();
            else ants::mcp_orientation::uninstall();
        }
    }

    // ANTS-2085 — persist + apply the terse-by-default toggle live, so the
    // dispatcher honours it without a relaunch (a self-write echo
    // short-circuits onConfigFileChanged, so push it directly).
    if (m_claudeMcpTerse) {
        const bool terse = m_claudeMcpTerse->isChecked();
        m_config->setClaudeMcpTerseResponses(terse);
        mcp::setTerseDefault(terse);
    }

    // ANTS-2094 — persist + apply the result-offload toggle live (same
    // self-write-echo reasoning as the terse toggle above). Threshold/head
    // stay config-file-only; re-publish them with the new enabled bit.
    if (m_claudeMcpOffload) {
        const bool offload = m_claudeMcpOffload->isChecked();
        m_config->setClaudeMcpOffloadLargeResults(offload);
        mcp::setOffloadConfig(offload,
                              m_config->claudeMcpOffloadThresholdBytes(),
                              m_config->claudeMcpOffloadHeadBytes());
    }

    if (m_claudeContextWindow)
        m_config->setClaudeContextWindowTokens(m_claudeContextWindow->value());

    // Appearance
    m_config->setFontFamily(m_fontFamily->currentFont().family());
    m_config->setFontSize(m_fontSize->value());
    m_config->setTheme(m_themeCombo->currentText());
    m_config->setOpacity(m_opacitySlider->value() / 100.0);
    m_config->setBackgroundBlur(m_backgroundBlur->isChecked());
    m_config->setTerminalPadding(m_paddingSpinner->value());
    m_config->setWindowFixedSize(m_fixedWindowSize->isChecked());
    m_config->setWindowColumns(m_windowColumns->value());
    m_config->setWindowRows(m_windowRows->value());
    m_config->setBadgeText(m_badgeEdit->text().trimmed());
    m_config->setAutoColorScheme(m_autoColorScheme->isChecked());
    m_config->setDarkTheme(m_darkThemeCombo->currentText());
    m_config->setLightTheme(m_lightThemeCombo->currentText());

    // Terminal
    m_config->setScrollbackLines(m_scrollbackLines->value());
    m_config->setScrollbackMaxMib(m_scrollbackMaxMib->value());
    m_config->setShowCommandMarks(m_showCommandMarks->isChecked());
    m_config->setQuakeMode(m_quakeMode->isChecked());
    m_config->setQuakeHotkey(m_quakeHotkey->text().trimmed());

    // AI
    m_config->setAiEnabled(m_aiEnabled->isChecked());
    m_config->setAiEndpoint(m_aiEndpoint->text().trimmed());
    m_config->setAiApiKey(m_aiApiKey->text().trimmed());
    m_config->setAiModel(m_aiModel->text().trimmed());
    m_config->setAiContextLines(m_aiContextLines->value());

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
    m_config->setHighlightRules(highlights);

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
    m_config->setTriggerRules(triggers);

    // Keybindings
    for (int row = 0; row < m_keybindingTable->rowCount(); ++row) {
        auto *actionItem = m_keybindingTable->item(row, 0);
        auto *keyEdit = qobject_cast<QKeySequenceEdit *>(m_keybindingTable->cellWidget(row, 1));
        if (actionItem && keyEdit) {
            m_config->setKeybinding(actionItem->text(), keyEdit->keySequence().toString());
        }
    }

    // Profiles — commit the pending state. Save/Delete/Load slots
    // mutated m_pendingProfiles + m_pendingActiveProfile only; this
    // is the single point where they reach m_config. Cancel skips
    // applySettings entirely so the pending edits are discarded with
    // the dialog.
    m_config->setProfiles(m_pendingProfiles);
    m_config->setActiveProfile(m_pendingActiveProfile);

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

    emit settingsChanged();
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
