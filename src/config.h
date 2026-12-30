// Ants' settings: reads and writes config.json, and holds each setting's
// default.

#pragma once

#include <QString>
#include <QJsonObject>
#include <QJsonArray>
#include <QList>
#include <QPair>
#include <QSize>
#include <QVector>

#include <memory>

// Forward declare
class QObject;
struct SshBookmark;

class Config {
public:
    Config();
    ~Config();   // ANTS-5106 — writes a save that has not landed yet
    Config(const Config &) = default;
    Config &operator=(const Config &) = default;

    // ANTS-6297 — a Config holding no settings, so every getter returns its
    // own default. The Settings dialog's Restore Defaults buttons read it,
    // which keeps each default in its getter alone. Never loads or saves.
    static Config defaults();

    // Absolute path to config.json (~/.config/ants-terminal/config.json).
    // Public so callers can stat the file for change-detection without
    // re-parsing it — e.g. the ANTS-2116 mtime-guarded Config cache in the
    // status-bar refreshers. Side effect: ensures the parent dir exists.
    static QString configPath();

    QString theme() const;
    void setTheme(const QString &name);

    // Font size bounds and default, for Settings and the zoom keys alike.
    static constexpr int kMinFontSize = 4;
    static constexpr int kMaxFontSize = 48;
    static constexpr int kDefaultFontSize = 11;
    int fontSize() const;
    void setFontSize(int size);

    int windowWidth() const;
    int windowHeight() const;
    int windowX() const;
    int windowY() const;
    void setWindowGeometry(int x, int y, int w, int h);
    // ANTS-6742 — open every window at columns × rows of text, in place
    // of the last-used pixel size.
    bool windowFixedSize() const;
    void setWindowFixedSize(bool fixed);
    int windowColumns() const;
    void setWindowColumns(int columns);
    int windowRows() const;
    void setWindowRows(int rows);

    // Qt saveGeometry/restoreGeometry (handles WM frame offsets reliably)
    QString windowGeometryBase64() const;
    void setWindowGeometryBase64(const QString &base64);

    // ANTS-1842 — generic per-dialog persisted SIZE (D3). Keyed by the
    // DialogChrome sizeKey (a stable dialog id). Stores width/height only:
    // D3/D4 forbid persisting position (the dialog re-centers on open).
    // Returns an invalid QSize when unset. Backed by a single
    // "dialog_sizes" object so new dialogs need no per-key schema growth.
    QSize dialogSize(const QString &key) const;
    void setDialogSize(const QString &key, const QSize &size);

    // ANTS-1150 — UI / chrome state persistence Phase 1.
    //
    // SettingsDialog last-active tab index. Caller (SettingsDialog
    // ctor) clamps the read int to [0, m_tabs->count()-1]; Config
    // doesn't know how many tabs the dialog has.
    int settingsDialogLastTab() const;
    void setSettingsDialogLastTab(int index);

    // RoadmapDialog active preset — one of "full", "history",
    // "current", "next", "far_future", "custom". Unknown / missing
    // → "full". For Custom-preset persistence to be honoured, the
    // RoadmapDialog ctor must also have valid roadmap_status_filters
    // (otherwise the dialog falls back to Full to avoid an empty-
    // render dead-end — see docs/specs/ANTS-1150-ui-chrome-state-persistence-phase.md).
    QString roadmapActivePreset() const;
    void setRoadmapActivePreset(const QString &name);

    // RoadmapDialog Kind facet checkbox set: values from
    // RoadmapParse::canonicalKinds(). Persisted sorted (ASCII
    // codepoint) for diffability. Unknown values are silently
    // dropped on read.
    QStringList roadmapKindFilters() const;
    void setRoadmapKindFilters(const QStringList &kinds);

    // RoadmapDialog status-emoji checkboxes — applies only when
    // roadmap_active_preset == "custom". JSON shape:
    //   { "done", "planned", "in_progress", "considered", "dropped", "current" }
    // each value bool. Empty/missing object → caller falls back
    // to Preset::Full defaults. ANTS-4977 — an absent "dropped" key
    // reads as shown.
    QJsonObject roadmapStatusFilters() const;
    void setRoadmapStatusFilters(const QJsonObject &filters);

    // RoadmapDialog view state PER PROJECT (user request 2026-09-29), keyed
    // by the canonical path of the roadmap the dialog shows. Shape:
    //   { "active": "<preset>",
    //     "tabs": { "<preset>": { "status": {<the six keys above>},
    //                             "kinds": [<kind values>] } },
    //     "expanded_items": [<ids>], "expanded_sections": [<slugs>],
    //     "scroll": { "<preset>": {<anchor, as roadmapScrollAnchors>} } }
    // A roadmap tab absent from "tabs" is at its own defaults. An empty
    // object means the project was never saved. The three global keys above,
    // and the expanded-items, expanded-sections and scroll-anchor keys below
    // (ANTS-5214), are read only to seed the first project after upgrade.
    // ANTS-6511: a write drops entries whose path no longer exists, then
    // keeps at most kMaxPathKeyedEntries. Same for audit_rule_pack_trust.
    static constexpr int kMaxPathKeyedEntries = 128;
    QJsonObject roadmapViewState(const QString &roadmapPath) const;
    void setRoadmapViewState(const QString &roadmapPath, const QJsonObject &state);
    bool hasRoadmapViewStates() const;
    // ANTS-7887 — the whole map, for ConfigMove. The setter neither prunes nor
    // saves: the move's caller saves once for its batch.
    QJsonObject roadmapViewStates() const;
    void setRoadmapViewStates(const QJsonObject &all);

    // ANTS-1735 §2.7 — autonomous Claude-Code model-switcher knobs.
    // claudeAutoModel() returns a QJsonObject keyed by:
    //   "switch_enabled"   bool — claude.auto_model_switch, default false
    //   "min_dwell_sec"    int  — claude.auto_model_min_dwell_sec,
    //                              default 90, clamp [30, 1800]
    //   "floor"            str  — claude.auto_model_floor, "haiku" | "sonnet",
    //                              default "haiku"
    //   "home_tier"        str  — claude.auto_model_home_tier, "haiku" |
    //                              "sonnet" | "opus", default "sonnet"; the
    //                              auto-switcher's baseline/neutral tier
    //                              (ANTS-1974), clamped up to floor.
    //   "composer_stale_ms" int — claude.auto_model_composer_stale_ms,
    //                              default -1 (the gate's own default)
    //   "idle_ceiling_sec" int — claude.auto_model_idle_ceiling_sec,
    //                              default 180; <= 0 disables the gate
    //   "debug"            bool — claude.auto_model_debug, default false
    // The one list of keys. A new knob must be inserted in config.cpp too.
    QJsonObject claudeAutoModel() const;
    // The Settings dialog exposes the bool toggle + the home-tier dropdown
    // (ANTS-1974); dwell + floor stay config-file-only per §2.7.
    // claude.auto_model_switch; claudeAutoModel() reports it as switch_enabled.
    bool claudeAutoModelSwitchEnabled() const;
    void setClaudeAutoModelSwitch(bool enabled);
    // ANTS-1974 — persist the home/baseline tier ("haiku"|"sonnet"|"opus");
    // unrecognised values normalise to "sonnet".
    void setClaudeAutoModelHomeTier(const QString &tier);

    // ANTS-1735 §8 OQ-3 first-run nudge — set true once the user has
    // either accepted or dismissed the one-time prompt to enable the
    // auto-switch. Off by default; the prompt only fires when Claude
    // Code has been detected in a tab and this flag is still false.
    bool claudeAutoModelNudgeShown() const;
    void setClaudeAutoModelNudgeShown(bool shown);

    // ANTS-5558 — the welcome dialog opened automatically once. Absent reads
    // false, so an upgrading user whose config lacks it sees it once too.
    bool welcomeShown() const;
    void setWelcomeShown(bool shown);

    // ANTS-5560 — the self-updater's check. update.check_on_startup (default
    // true) gates the startup check only; update.skipped_version hides that
    // one version from the startup check, never from Help → Check for Updates.
    bool updateCheckOnStartup() const;
    void setUpdateCheckOnStartup(bool enabled);
    QString updateSkippedVersion() const;
    void setUpdateSkippedVersion(const QString &version);

    // ANTS-1893 — switch-event surfacing mute toggles. All three
    // default TRUE; flipping any off persists `false` and immediately
    // disables that surface. The master gate
    // `claude.auto_model_switch` short-circuits all three when off
    // (refreshAutoModelSwitch returns early before emitSwitchSurfacing
    // ever runs). Mirrors `claudeAutoModelNudgeShown` (the only other
    // bool get/set pair in the auto-model family).
    bool claudeAutoModelToastEnabled() const;
    void setClaudeAutoModelToastEnabled(bool enabled);
    bool claudeAutoModelChipPulseEnabled() const;
    void setClaudeAutoModelChipPulseEnabled(bool enabled);
    bool claudeAutoModelUndoEnabled() const;
    void setClaudeAutoModelUndoEnabled(bool enabled);

    // ANTS-5754 — the status-bar model-suggestion chip ("→ Haiku") on its
    // own, independent of the autonomous switcher. Key
    // claude.model_suggestion_chip_enabled, default true.
    bool claudeModelSuggestionChipEnabled() const;
    void setClaudeModelSuggestionChipEnabled(bool enabled);

    // ANTS-1951 — auto-confirm CC's "Switch model?" dialog for user-typed
    // /model commands too (the auto-switch/chip paths already confirm via
    // performModelSwitchHandshake). Config-file-only key
    // claude.auto_model_confirm_user_switch, default true.
    bool claudeAutoModelConfirmUserSwitch() const;

    // ANTS-1924 — text sent to CC after a model switch completes so it
    // continues working without user input. Empty string = no prompt.
    // Config key: claude.auto_model_switch_continuation_prompt (default
    // "please continue"). Config-file-only; not exposed in Settings UI.
    QString claudeAutoModelContinuationPrompt() const;

    // ANTS-1897 — MCP discoverability via SessionStart hook. Master
    // toggle (default true) gates the install of the orientation
    // script + the merge into ~/.claude/settings.json. The nudge
    // latch fires the first-run toast exactly once.
    bool claudeMcpOrientationEnabled() const;
    void setClaudeMcpOrientationEnabled(bool enabled);
    bool claudeMcpOrientationNudgeShown() const;
    void setClaudeMcpOrientationNudgeShown(bool shown);

    // ANTS-5169 — hide secrets in terminal text the MCP verbs hand to
    // Claude (get_scrollback, get_text, recent_errors, last_selection).
    // Default true.
    bool claudeMcpRedactSecrets() const;
    void setClaudeMcpRedactSecrets(bool enabled);

    // ANTS-1901 — master on/off gate for the whole Ants MCP integration
    // (default true). When false: no socket binds, no ANTS_MCP_SOCKET
    // export, the orientation hook is removed, the auto model switcher
    // stands down, and every MCP verb refuses with `mcp_disabled`.
    bool claudeMcpEnabled() const;
    void setClaudeMcpEnabled(bool enabled);
    // ANTS-4471 — shared root of the *_Ants_MCP_Feedback.md corpus. Empty
    // (the default) means "the parent of caller_cwd", the pre-existing rule.
    QString claudeMcpFeedbackRoot() const;
    void setClaudeMcpFeedbackRoot(const QString &dir);
    // ANTS-5247 — the folder roadmap_migrate's pre-migration snapshot goes to
    // when no backup_to is passed. Empty (the default) falls back to the weekly
    // snapshot's recorded folder, then beside the store (ANTS-3855 § 2.4).
    QString claudeRoadmapSnapshotDir() const;

    // ANTS-2085 — terse-by-default for Ants MCP read responses. Default
    // true: token-saving on out of the box. Drives mcp::setTerseDefault()
    // so the dispatcher compacts field-projection read responses without a
    // per-call compact:true (an explicit per-call compact:false still wins).
    bool claudeMcpTerseResponses() const;
    void setClaudeMcpTerseResponses(bool enabled);
    // ANTS-7912 — claude.reply_pages_enabled (default false): Ants' copy of
    // Intelligent UI is on, and the session socket listens.
    // claude.reply_pages_disabled_upstream: that switch turned the original
    // add-on off, so turning it off turns the original back on.
    bool claudeReplyPagesEnabled() const;
    void setClaudeReplyPagesEnabled(bool enabled);
    bool claudeReplyPagesDisabledUpstream() const;
    void setClaudeReplyPagesDisabledUpstream(bool disabled);
    // ANTS-5570 — claude.workflow_pack_enabled (default false): the bundled
    // ants-workflow plugin is installed (WorkflowPackSwitch).
    bool claudeWorkflowPackEnabled() const;
    void setClaudeWorkflowPackEnabled(bool enabled);

    // ANTS-3550 — advisory-hint "already-taught" latch. Default true: the
    // per-call next_call_hint / leaner_call_hint nudges are emitted once per
    // process then suppressed. Getter-only; drives mcp::setHintLatchEnabled().
    bool claudeMcpHintLatch() const;

    // ANTS-2094 — proactive result offload (observation masking).
    // Default ON since the 2026-06-25 fast-follow: large read bodies are
    // offloaded to a head+pointer out of the box (token-savers default ON).
    // The master bool has a Settings toggle + setter; threshold/head remain
    // config-file-only tuning keys. Threshold clamps to [4096, 1048576],
    // head to [256, 16384] in mcp::setOffloadConfig. See docs/specs/ANTS-2094-proactive-server-side-result-offload.md.
    bool claudeMcpOffloadLargeResults() const;
    // The Claude context window the status-bar meter measures against, in
    // tokens. claude.context_window_tokens, default 1,000,000, clamped to
    // [kMinContextWindowTokens, kMaxContextWindowTokens].
    static constexpr int kMinContextWindowTokens = 10'000;
    static constexpr int kMaxContextWindowTokens = 10'000'000;
    int  claudeContextWindowTokens() const;
    void setClaudeContextWindowTokens(int tokens);
    void setClaudeMcpOffloadLargeResults(bool enabled);
    int  claudeMcpOffloadThresholdBytes() const;
    int  claudeMcpOffloadHeadBytes() const;

    // ANTS-2093 — project_query gating. Master bool has a Settings toggle +
    // setter; timeout/result-cap remain config-file-only tuning keys, clamped
    // in their accessors to [100, 5000] ms and [1024, 1048576] bytes. Default
    // ON per the token-savers rule. See docs/specs/ANTS-2093-sandboxed-server-side-query-verb.md.
    bool claudeMcpProjectQueryEnabled() const;
    void setClaudeMcpProjectQueryEnabled(bool enabled);
    int  claudeMcpProjectQueryTimeoutMs() const;
    int  claudeMcpProjectQueryResultCapBytes() const;

    // ANTS-3572 — persisted "MCP tokens saved" aggregate feeding the
    // status-bar chip's tooltip + the token_usage verb. The DATA setters
    // (these three, plus the by-project store below) are STORE-ONLY (they
    // write m_data but do NOT save()), so the fold on MainWindow batches them
    // behind one save(); the chip flag follows the normal save-on-set idiom. See docs/specs/ANTS-3572-mcp-tokens-saved-status-bar.md.
    QJsonObject claudeTokensSavedMonthly() const;             // {"YYYY-MM": n}
    void        setClaudeTokensSavedMonthly(const QJsonObject &monthly);
    qint64      claudeTokensSavedLifetime() const;            // exact all-time
    void        setClaudeTokensSavedLifetime(qint64 tokens);
    QString     claudeTokensSavedSince() const;               // ISO first-fold date
    void        setClaudeTokensSavedSince(const QString &isoDate);
    bool        claudeTokensSavedChipEnabled() const;         // default true
    void        setClaudeTokensSavedChipEnabled(bool enabled);
    bool        claudeUpdateBeforeSession() const;            // default true, ANTS-7844
    void        setClaudeUpdateBeforeSession(bool enabled);
    bool        claudeMaskSecrets() const;                    // default true, ANTS-7225
    void        setClaudeMaskSecrets(bool enabled);
    // ANTS-3579 — per-project tokens-saved store: {"<canonicalRoot>": {monthly,
    // lifetime, since, updated}}. Store-only (folded behind MainWindow's single
    // save(), INV-6). See docs/specs/ANTS-3579-scope-tokens-saved-status-bar.md § 2.3.
    QJsonObject claudeTokensSavedByProject() const;
    void        setClaudeTokensSavedByProject(const QJsonObject &byProject);

    // ANTS-1863 — persist the Tools → Debug Mode category bit-mask across
    // relaunch. The runtime mask (DebugLog::active()) otherwise reset to off on
    // every restart, forcing the user to re-tick categories before each Claude
    // session. Stored as a plain int (only ~15 category bits are used); 0 = all
    // off. Restored at startup unless ANTS_DEBUG overrides. See DebugLog.
    quint32 debugCategoryMask() const;
    void    setDebugCategoryMask(quint32 mask);

    // ANTS-1154 v2 card-renderer state. Each set stores the IDs /
    // slugs the user has manually toggled to "expanded" or
    // "table-view". Restored on dialog open; updated on close.
    //
    // - roadmap_expanded_items: ANTS-NNNN ids of cards the user
    //   has opened. Missing → all cards start collapsed.
    // - roadmap_expanded_sections: slugified ## / ### heading
    //   text (lowercase, non-alnum → `-`). Missing → all sections
    //   start collapsed.
    QStringList roadmapExpandedItems() const;
    void setRoadmapExpandedItems(const QStringList &ids);

    QStringList roadmapExpandedSections() const;
    void setRoadmapExpandedSections(const QStringList &slugs);


    // RoadmapDialog per-tab scroll anchor. JSON shape:
    //   {
    //     "full": { "slug": "0-7-82", "id": "ANTS-1145", "offset": 14 },
    //     "history": { ... },
    //     ...
    //   }
    // Restored on open: if `id` still exists, scroll to its top + offset;
    // else to the section's first card; else leave the scroll alone.
    // Missing/empty → no restore.
    QJsonObject roadmapScrollAnchors() const;
    void setRoadmapScrollAnchors(const QJsonObject &anchors);

    // ANTS-1238 — RoadmapDialog density tier. Values: "compact" /
    // "cozy" / "comfortable". Unknown / missing / non-string-JSON
    // → "cozy" (graceful fallback — spec INV-4). Persistence-write
    // failure is silent — see ANTS-1238 § 3.h.
    QString roadmapDensity() const;
    void setRoadmapDensity(const QString &name);

    // ANTS-4415 — roadmap dialog table-of-contents pane visibility.
    // Missing / non-bool → true (the pane's shipped state).
    bool roadmapTocVisible() const;
    void setRoadmapTocVisible(bool visible);

    // AuditDialog severity-filter pills. JSON shape:
    //   { "blocker", "critical", "major", "minor", "info" }
    // each value bool. Empty/missing → all 5 on.
    QJsonObject auditSeverityFilters() const;
    void setAuditSeverityFilters(const QJsonObject &filters);

    // AuditDialog "Show new since baseline" toggle. Persisted bool
    // is honoured at restore only when m_hasBaseline is true; the
    // bool stays through baseline deletion (lazy-invalidate — re-
    // honours on next saveBaseline).
    bool auditShowNewOnly() const;
    void setAuditShowNewOnly(bool enabled);

    int scrollbackLines() const;
    void setScrollbackLines(int lines);
    int scrollbackMaxMib() const;
    void setScrollbackMaxMib(int mib);

    double opacity() const;
    void setOpacity(double value);

    bool sessionLogging() const;
    void setSessionLogging(bool enabled);

    bool autoCopyOnSelect() const;
    void setAutoCopyOnSelect(bool enabled);

    // ANTS-6813 — Alt+F, Alt+E and the rest open the menus. Off, they reach
    // the shell instead.
    bool menuAccessKeys() const;
    void setMenuAccessKeys(bool enabled);

    // Confirm pastes that look dangerous (multi-line, sudo, curl | sh, control
    // chars). Stored under the older key "confirm_multiline_paste".
    bool confirmDangerousPaste() const;
    void setConfirmDangerousPaste(bool enabled);

    // ANTS-8108 — let a program write the clipboard (OSC 52) from a pane that
    // has no keyboard focus. Default off.
    bool backgroundClipboardWrites() const;
    void setBackgroundClipboardWrites(bool enabled);

    // Confirm before closing a tab whose shell has non-shell descendant
    // processes (vim, top, claude, tail -f, etc.). Default on.
    bool confirmCloseWithProcesses() const;
    void setConfirmCloseWithProcesses(bool enabled);

    QString editorCommand() const;
    void setEditorCommand(const QString &cmd);

    // Image paste auto-save directory
    QString imagePasteDir() const;
    void setImagePasteDir(const QString &dir);

    // Background blur (KDE/KWin)
    bool backgroundBlur() const;
    void setBackgroundBlur(bool enabled);

    // Custom keybindings (action -> key sequence string)
    // ANTS-6146 — every configurable action and its default shortcut, the one
    // copy: the menus bind from it and the Settings table lists and resets it.
    static const QVector<QPair<QString, QString>> &defaultKeybindings();
    // The user's shortcut for `action`, else its defaultKeybindings() entry.
    QString keybinding(const QString &action) const;
    QString keybinding(const QString &action, const QString &defaultKey) const;
    void setKeybinding(const QString &action, const QString &key);

    // Session persistence
    bool sessionPersistence() const;
    void setSessionPersistence(bool enabled);

    // Remote-control listener (Kitty-style rc_protocol socket).
    // Defaults to FALSE — any process under the user's UID can otherwise
    // drive the terminal via the socket, including injecting arbitrary
    // keystrokes via send-text. Opt-in per the 0.7.12 /indie-review
    // finding. X25519 auth deferred to 0.8.0.
    bool remoteControlEnabled() const;
    void setRemoteControlEnabled(bool enabled);

    // Per-tab Claude Code activity indicator. When true (default), each
    // tab whose shell has a Claude Code child process draws a small
    // state-dependent dot on the tab chrome — idle, thinking, tool-use,
    // planning, compacting, or awaiting-input. When false, no per-tab
    // tracking runs and no glyph renders (the bottom status bar still
    // shows the active tab's state). See
    // tests/features/claude_tab_status_indicator/spec.md.
    bool claudeTabStatusIndicator() const;
    void setClaudeTabStatusIndicator(bool enabled);

    // Per-project trust store for <project>/audit_rules.json rule packs
    // that carry `command` fields. `command` strings are bash-exec'd
    // verbatim when the Audit dialog runs, so an untrusted cloned repo
    // with a hostile rule pack is a local-RCE chain. Trust is scoped to
    // (canonical projectPath → sha256 of the rule-pack bytes), so a user
    // who trusts project A does not implicitly trust project B, and any
    // edit to the rule pack invalidates trust (re-prompt on next open).
    // 0.7.13: replaces the global audit_trust_command_rules bool.
    bool isAuditRulePackTrusted(const QString &projectPath,
                                const QByteArray &rulesBytes) const;
    void trustAuditRulePack(const QString &projectPath,
                            const QByteArray &rulesBytes);
    void untrustAuditRulePack(const QString &projectPath);

    // AI assistant
    QString aiEndpoint() const;
    void setAiEndpoint(const QString &url);
    QString aiApiKey() const;
    void setAiApiKey(const QString &key);
    QString aiModel() const;
    void setAiModel(const QString &model);
    int aiContextLines() const;
    void setAiContextLines(int lines);
    int aiReviewConcurrency() const;        // ANTS-1727; default 2, clamp [1,4]
    void setAiReviewConcurrency(int n);
    bool aiEnabled() const;
    void setAiEnabled(bool enabled);

    // SSH bookmarks
    QJsonArray sshBookmarksJson() const;
    void setSshBookmarksJson(const QJsonArray &arr);

    // SSH ControlMaster auto-multiplexing. When true (default), ssh
    // invocations from the bookmark dialog add -o ControlMaster=auto /
    // -o ControlPath=~/.ssh/cm-%r@%h:%p / -o ControlPersist=10m so a
    // second tab to the same host reuses the first connection's auth.
    bool sshControlMaster() const;
    void setSshControlMaster(bool enabled);

    // Plugin system
    QString pluginDir() const;
    void setPluginDir(const QString &dir);
    QStringList enabledPlugins() const;
    // Folder names turned off in Settings; they never load, whatever
    // enabledPlugins says. An empty enabledPlugins means every plugin.
    QStringList disabledPlugins() const;
    void setPluginEnabled(const QString &folder, bool enabled);

    // Manifest v2: per-plugin permission grants, persisted across runs.
    QStringList pluginGrants(const QString &pluginName) const;
    void setPluginGrants(const QString &pluginName, const QStringList &grants);
    // ANTS-8075 — permissions already put to the user, refused or revoked
    // ones included, so they are not prompted for again.
    QStringList pluginAskedPermissions(const QString &pluginName) const;
    void addPluginAskedPermissions(const QString &pluginName, const QStringList &perms);
    // Plugin-owned key/value settings (backing store for ants.settings.get/set)
    QString pluginSetting(const QString &pluginName, const QString &key) const;
    // ANTS-5419 — limits in UTF-8 bytes. The total is every key and value one
    // plugin stores. Returns an empty string on success, else why the write
    // was refused; a refused write changes nothing.
    static constexpr qsizetype kPluginSettingKeyMaxBytes = 256;
    static constexpr qsizetype kPluginSettingValueMaxBytes = qsizetype{64} * 1024;
    static constexpr qsizetype kPluginSettingsTotalMaxBytes = qsizetype{1024} * 1024;
    QString setPluginSetting(const QString &pluginName, const QString &key, const QString &value);

    // Claude Code project directories (where to look for / create projects)
    QStringList claudeProjectDirs() const;
    void setClaudeProjectDirs(const QStringList &dirs);
    // ANTS-7884 — the Claude Projects list's order: "name" (the default) or
    // "recent". Any other value reads as "name" and is not stored.
    QString claudeProjectSort() const;
    void setClaudeProjectSort(const QString &order);

    // Highlight rules: [{pattern, fg, bg, enabled}]
    QJsonArray highlightRules() const;
    void setHighlightRules(const QJsonArray &rules);

    // Trigger rules: [{pattern, action_type, action_value, enabled}]
    QJsonArray triggerRules() const;
    void setTriggerRules(const QJsonArray &rules);

    // Profiles: {name -> {theme, font_size, opacity, ...}}
    QJsonObject profiles() const;
    void setProfiles(const QJsonObject &profiles);
    QString activeProfile() const;
    void setActiveProfile(const QString &name);

    // Quake mode
    bool quakeMode() const;
    void setQuakeMode(bool enabled);
    QString quakeHotkey() const;
    void setQuakeHotkey(const QString &key);

    // Command-mark gutter (0.6.41): draw tick marks next to the
    // scrollbar for OSC 133 A prompt boundaries. Default on so the
    // feature is discoverable when shell integration is installed; the
    // gutter is a no-op (width 0) when promptRegions() is empty, so
    // users without shell integration see no change.
    bool showCommandMarks() const;
    void setShowCommandMarks(bool enabled);

    // Font family
    QString fontFamily() const;
    void setFontFamily(const QString &family);

    // Shell command override
    QString shellCommand() const;
    void setShellCommand(const QString &cmd);

    // ANTS-4909 — how many worktrees of one project may hold a shell when the
    // `colony_spawn` verb opens another. 0 turns the verb off. Set by hand in
    // config.json; clamped to 0..16.
    int colonyMaxWorkers() const;

    // Tab title format: "title", "cwd", "process", "cwd-process"
    QString tabTitleFormat() const;
    void setTabTitleFormat(const QString &fmt);

    // Visual bell
    bool visualBell() const;
    void setVisualBell(bool enabled);

    // Background image
    QString backgroundImage() const;
    void setBackgroundImage(const QString &path);

    // Per-style font families
    QString boldFontFamily() const;
    void setBoldFontFamily(const QString &family);
    QString italicFontFamily() const;
    void setItalicFontFamily(const QString &family);
    QString boldItalicFontFamily() const;
    void setBoldItalicFontFamily(const QString &family);

    // Terminal padding
    int terminalPadding() const;
    void setTerminalPadding(int px);

    // ANTS-5645 — the side tab list panel. Shown or hidden; whether the
    // top tab bar hides while it shows; its width in pixels.
    bool tabListPanel() const;
    void setTabListPanel(bool shown);
    bool tabListPanelHidesTabBar() const;
    void setTabListPanelHidesTabBar(bool hides);
    int tabListPanelWidth() const;
    void setTabListPanelWidth(int px);
    // ANTS-6743 — the panel's side of the window; false is the left.
    bool tabListPanelOnRight() const;
    void setTabListPanelOnRight(bool right);
    // ANTS-5656 — the panel's row order: colour, colour_az, az, tab_order.
    QString tabListPanelSort() const;
    void setTabListPanelSort(const QString &key);

    // ANTS-7218 — the Claude panel, on the right: shown or hidden, and its
    // width in pixels.
    bool claudePanel() const;
    void setClaudePanel(bool shown);
    int claudePanelWidth() const;
    void setClaudePanelWidth(int px);

    // Tab groups (color labels)
    QJsonObject tabGroups() const;
    void setTabGroups(const QJsonObject &groups);
    // ANTS-7333 — tab_groups and tab_color_sequence behind one save.
    void setTabColors(const QJsonObject &groups, const QJsonArray &seq);

    // Tab color sequence — an ordered list of "#rrggbb" strings (empty
    // string for "no color") matching the tab order at save time. This
    // is the fallback path used when session_persistence is disabled —
    // the UUID-keyed tab_groups map relies on the same UUID being
    // regenerated on restore, which only happens with session
    // persistence on. The ordered sequence matches by index instead,
    // so tab colors survive restart regardless of whether scrollback
    // is persisted. User spec 2026-04-18.
    QJsonArray tabColorSequence() const;
    void setTabColorSequence(const QJsonArray &seq);

    // Command snippets
    QJsonArray snippets() const;
    void setSnippets(const QJsonArray &snippets);

    // Auto-profile switching rules: [{pattern, type, profile}]
    QJsonArray autoProfileRules() const;
    void setAutoProfileRules(const QJsonArray &rules);
    // ANTS-1138 — generation counter bumped on every successful
    // setAutoProfileRules write. MainWindow's checkAutoProfileRules
    // compares this to its locally-cached generation to invalidate
    // the s_patternCache + s_warnedInvalid statics when the rules
    // change. Without this, retired patterns linger in the cache
    // and `s_warnedInvalid` never re-warns when a fixed pattern
    // gets edited again.
    quint64 autoProfileRulesGeneration() const { return m_autoProfileRulesGen; }

    // Badge text (displayed as watermark in terminal background)
    QString badgeText() const;
    void setBadgeText(const QString &text);

    // Status-bar notification display duration for showStatusMessage()
    // calls that omit an explicit timeout. Default 5000ms matches
    // desktop-notification conventions. Callers that need a permanent
    // pinned notification (e.g. "Claude waiting for permission") pass
    // 0 explicitly; callers that need a custom timeout pass that value
    // in milliseconds.
    int notificationTimeoutMs() const;
    void setNotificationTimeoutMs(int ms);

    // Dark/light mode auto-switching
    bool autoColorScheme() const;
    void setAutoColorScheme(bool enabled);
    QString darkTheme() const;
    void setDarkTheme(const QString &name);
    QString lightTheme() const;
    void setLightTheme(const QString &name);

    // Raw JSON access for settings dialog
    QJsonObject rawData() const { return m_data; }
    void setRawData(const QJsonObject &data) {
        if (m_data == data) return;
        m_data = data;
        save();
    }

    // True only when config.json was written; false when a load failure
    // latched, the lock was busy (retried later) or the write failed.
    bool save();

    // The exact bytes save() last wrote to config.json. MainWindow's
    // config-file watcher compares the on-disk bytes against these to
    // tell its OWN writes (a Settings-dialog Apply, a persisted tab
    // index, an in-app toggle) from a genuine external hand-edit — only
    // the latter should trigger a hot-reload + open-dialog teardown.
    // Empty until the first successful save() of the session.
    const QByteArray &lastWrittenBytes() const { return m_lastWrittenBytes; }

    // True when `onDisk` is what save() last wrote and the screen already
    // shows it. False after a save that took in another writer's change
    // (ANTS-8090): the bytes are ours, but nothing has applied that change.
    bool isAppliedOwnWrite(const QByteArray &onDisk) const {
        return !m_tookFileChanges && !onDisk.isEmpty() && onDisk == m_lastWrittenBytes;
    }

    // ANTS-8090 — reads config.json again. A change not saved yet (a busy
    // lock) is kept and still saved later. False when the file cannot be read
    // or has a mistake in it: every setting then stays as it is. A missing file
    // gives the defaults, as a first run does.
    bool reload();

    // ANTS-8090 — a Config holding `data` that never writes config.json.
    static Config scratch(const QJsonObject &data);
    // Takes each top-level key that differs between `was` and `now`, and saves.
    void takeChanges(const QJsonObject &was, const QJsonObject &now);

    // True when the on-disk config.json existed at construction time but
    // failed to parse as a JSON object. In that mode save() becomes a
    // no-op so the next setter doesn't overwrite the user's (corrupt
    // but possibly recoverable) data with fresh defaults. The broken
    // file is rotated to `config.json.corrupt-<timestamp>` on load so
    // the user can hand-fix or copy-back. UI can surface this via a
    // one-time nag; the getter is the hook.
    bool loadFailed() const { return m_loadFailed; }
    const QString &loadFailureBackupPath() const { return m_loadFailureBackupPath; }

    // Schema version stamp. Bump kSchemaVersion when a
    // breaking on-disk rename / type change ships, and add the
    // corresponding migration arm in migrate(). Pre-stamp configs
    // (those written by Ants ≤ 0.7.77 with no `_schema` key) are
    // treated as v0 and migrated to v1 on first load. Persisted as
    // a top-level int key `"_schema"` — leading underscore so it
    // sorts ahead of user keys in any pretty-print and signals
    // "internal metadata, do not hand-edit."
    static constexpr int kSchemaVersion = 1;

    // Test seam: the wait before a deferred save is retried; 0 keeps the
    // built-in delay.
    void setSaveRetryDelayForTest(int ms) { m_saveRetry.delayMs = ms; }

private:
    struct NoLoad {};
    explicit Config(NoLoad) {}   // defaults(): skips load()
    void load();
    void adopt(const QJsonObject &fileData);   // m_data and m_base, migrated
    // Apply on-disk schema migrations from `from` to `to`. Empty
    // arms today; placeholder so a future rename has a canonical
    // home rather than ad-hoc per-getter compatibility shims.
    void migrate(int from, int to);

    // Idempotent setter helper. Compares `value` against m_data[key] and
    // assigns + returns true only when they differ; returns false (leaving
    // m_data untouched) when they match. Lets every public setter
    // short-circuit a no-op save() — the primary defense against the
    // inotify-loop class of bug (see MainWindow::onConfigFileChanged).
    bool storeIfChanged(const QString &key, const QJsonValue &value);

    // ANTS-5106 — save() waits only briefly for a lock another process
    // holds. A save it could not make stays pending and is retried shortly
    // after; ~Config writes one still pending, with the full wait.
    // A copy starts with nothing pending and no timer: the timer belongs to
    // the object that scheduled it, and MainWindow's hot reload assigns a
    // fresh Config over the old one, whose on-disk file then wins.
    struct SaveRetry {
        bool pending = false;
        bool scheduled = false;
        bool fullWait = false;
        int  retries = 0;   // consecutive; reset by a save that gets the lock
        int  delayMs = 0;   // see setSaveRetryDelayForTest
        std::unique_ptr<QObject> context;   // owns the retry timer
        SaveRetry();
        SaveRetry(const SaveRetry &);
        SaveRetry &operator=(const SaveRetry &);
        ~SaveRetry();
    };
    void scheduleSaveRetry();
    // ANTS-6473; caller holds the write lock. False: do not write the file.
    bool mergeFileChanges(const QString &path);
    SaveRetry m_saveRetry;

    QJsonObject m_data;
    // ANTS-6473 — config.json as this process last read or wrote it. save()
    // keeps the file's value for every key m_data has not changed since, so
    // another Ants process's change to that key survives.
    QJsonObject m_base;
    QByteArray m_lastWrittenBytes;  // bytes of the last successful save() — self-write detection
    bool m_tookFileChanges = false;   // see isAppliedOwnWrite
    bool m_scratch = false;
    bool m_loadFailed = false;
    // ANTS-1138 — see autoProfileRulesGeneration().
    quint64 m_autoProfileRulesGen = 0;
    QString m_loadFailureBackupPath;
};
