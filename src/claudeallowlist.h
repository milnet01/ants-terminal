// The window that edits Claude Code's permission rules in
// .claude/settings.local.json.

#pragma once

#include <QDialog>
#include <QListWidget>
#include <QLineEdit>
#include <QComboBox>
#include <QTabWidget>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QLabel>

// Dialog for editing Claude Code's .claude/settings.local.json permission rules
class ClaudeAllowlistDialog : public QDialog {
    Q_OBJECT

public:
    explicit ClaudeAllowlistDialog(QWidget *parent = nullptr);

    void setSettingsPath(const QString &path);
    void prefillRule(const QString &rule);
    // Returns true on a successful write. On false, saveError() says why in
    // a sentence the caller shows the user: no path, no folder, the lock held
    // by another writer, an unreadable or invalid file, or a failed write.
    bool saveSettings();
    QString saveError() const { return m_saveError; }

    // Rule normalization (public so mainwindow can pre-process rules)
    static QString normalizeRule(const QString &raw);
    static QString generalizeRule(const QString &rule);

    // Returns true iff `broad` is a superset of `narrow` under Claude Code's
    // segment-aware matching semantics. A simple "Bash(cmd *)" rule only
    // subsumes a compound narrow rule (split on &&, ||, ;, |) if *every*
    // segment starts with "cmd "; otherwise Claude Code would still prompt
    // for the un-covered segments. Public so the feature test can exercise
    // the contract directly (no widget harness required).
    static bool ruleSubsumes(const QString &broad, const QString &narrow);

    // ANTS-6759 — the name of the first leading NAME=value assignment in a
    // Bash rule whose value holds a `*`, or empty. Claude Code warns on such
    // an allow rule ("allows any command at the * in its value").
    static QString envWildcardVariable(const QString &rule);

private slots:
    void onAddRule();
    void onRemoveRule();
    void onPresetSelected(int index);
    void onApply();

private:
    void loadSettings();
    QListWidget *currentList() const;

    // Rule validation and correction
    bool isDuplicate(QListWidget *list, const QString &rule) const;
    QString findSubsumingRule(QListWidget *list, const QString &rule) const;
    // Why adding `rule` to `list` would change nothing: it is already there,
    // or a broader rule covers it. Empty when it would add something. The
    // caller picks the severity: an error only when the user pressed Add.
    QString redundancyReason(QListWidget *list, const QString &rule) const;
    void showValidationHint(const QString &msg, bool isError = false);

    // Add rule with companion "cd * && cmd *" variant for Bash rules
    void addRuleWithCompanion(QListWidget *list, const QString &rule);

    QTabWidget *m_tabs = nullptr;
    QListWidget *m_allowList = nullptr;
    QListWidget *m_denyList = nullptr;
    QListWidget *m_askList = nullptr;
    QLineEdit *m_ruleInput = nullptr;
    QComboBox *m_presetsCombo = nullptr;
    QLabel *m_validationLabel = nullptr;

    QString m_settingsPath;
    QString m_saveError;  // why the last saveSettings() refused
};
