#include "claudeallowlist.h"

#include "configbackup.h"
#include "debuglog.h"
#include "dialogchrome.h"
#include "jsonlayout.h"
#include "secureio.h"

#include <QDebug>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonParseError>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QRegularExpression>

namespace {

constexpr char kSudoPrefix[] = "SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A ";

// ANTS-6759 — why a rule envWildcardVariable() names was not added.
QString envWildcardHint(const QString &variable) {
    return QStringLiteral("Not added: Claude Code reads the * inside %1=… as "
                          "\"any command\" and warns. Use an exact value there.")
        .arg(variable);
}

// Commands the dialog never widens to `cmd *` and never pairs with a
// `cd * && cmd *` companion: an over-broad rm or sudo rule is one click from
// granting too much, and each wrapper here runs its arguments as a command,
// so `env *` would allow any command at all (ANTS-7249). Under sudo,
// generalizeRule() refuses a wider set.
bool isDangerousCommand(const QString &cmd) {
    static const QStringList kDangerous = {
        QStringLiteral("rm"),      QStringLiteral("sudo"),
        QStringLiteral("env"),     QStringLiteral("exec"),
        QStringLiteral("eval"),    QStringLiteral("command"),
        QStringLiteral("nice"),    QStringLiteral("nohup"),
        QStringLiteral("setsid"),  QStringLiteral("stdbuf"),
        QStringLiteral("time"),    QStringLiteral("timeout"),
        QStringLiteral("xargs"),
    };
    return kDangerous.contains(cmd);
}

}  // namespace

ClaudeAllowlistDialog::ClaudeAllowlistDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle("Claude Code - Edit Allowlist");
    setMinimumSize(550, 400);
    resize(650, 500);

    // ANTS-1242 — frameless + theme-aware TitleBar.
    auto chrome = DialogChrome::install(this, QString(), /*resizable=*/true,
                                        QStringLiteral("ClaudeAllowlistDialog"));
    QWidget *content = chrome.contentArea;

    auto *mainLayout = new QVBoxLayout(content);

    // Info label
    auto *infoLabel = new QLabel(
        "Manage permission rules for Claude Code. "
        "Rules are saved to <code>.claude/settings.local.json</code> in the shell's working directory.",
        this);
    infoLabel->setWordWrap(true);
    infoLabel->setStyleSheet("color: gray; font-size: 11px; margin-bottom: 4px;");
    mainLayout->addWidget(infoLabel);

    // Tabs for Allow / Deny / Ask
    m_tabs = new QTabWidget(this);

    m_allowList = new QListWidget(this);
    m_tabs->addTab(m_allowList, "Allow");

    m_denyList = new QListWidget(this);
    m_tabs->addTab(m_denyList, "Deny");

    m_askList = new QListWidget(this);
    m_tabs->addTab(m_askList, "Ask");

    mainLayout->addWidget(m_tabs, 1);

    // Rule input row
    auto *inputLayout = new QHBoxLayout();

    m_ruleInput = new QLineEdit(this);
    m_ruleInput->setPlaceholderText("e.g. Bash(git *), Read, Edit(src/**)");
    connect(m_ruleInput, &QLineEdit::returnPressed, this, &ClaudeAllowlistDialog::onAddRule);
    connect(m_ruleInput, &QLineEdit::textChanged, this, [this](const QString &text) {
        // Live preview of normalization
        if (text.trimmed().isEmpty()) {
            showValidationHint("");
            return;
        }
        QString normalized = normalizeRule(text.trimmed());
        if (normalized != text.trimmed()) {
            showValidationHint(QString("Will be corrected to: %1").arg(normalized));
        } else {
            const QString redundant = redundancyReason(currentList(), normalized);
            if (!redundant.isEmpty()) {
                showValidationHint(redundant);
            } else {
                // Suggest generalization for specific Bash commands
                QString generalized = generalizeRule(normalized);
                if (!generalized.isEmpty() && generalized != normalized) {
                    showValidationHint(
                        QString("Tip: use %1 to cover all subcommands").arg(generalized));
                } else {
                    showValidationHint("");
                }
            }
        }
    });
    inputLayout->addWidget(m_ruleInput, 1);

    // Presets dropdown
    m_presetsCombo = new QComboBox(this);
    m_presetsCombo->addItem("Presets...");
    m_presetsCombo->addItem("Bash(git *)");
    m_presetsCombo->addItem("Bash(make *)");
    m_presetsCombo->addItem("Bash(cmake *)");
    m_presetsCombo->addItem("Bash(npm *)");
    m_presetsCombo->addItem("Bash(python3 *)");
    m_presetsCombo->addItem("Bash(pip *)");
    m_presetsCombo->addItem("Bash(cargo *)");
    m_presetsCombo->addItem("Bash(ls *)");
    m_presetsCombo->addItem("Bash(cat *)");
    m_presetsCombo->addItem("Bash(mkdir *)");
    m_presetsCombo->addItem("Bash(gh *)");
    m_presetsCombo->addItem("Read");
    m_presetsCombo->addItem("Edit");
    m_presetsCombo->addItem("Write");
    m_presetsCombo->addItem("Glob");
    m_presetsCombo->addItem("Grep");
    m_presetsCombo->addItem("WebFetch");
    m_presetsCombo->addItem("WebSearch");
    connect(m_presetsCombo, &QComboBox::activated, this, &ClaudeAllowlistDialog::onPresetSelected);
    inputLayout->addWidget(m_presetsCombo);

    mainLayout->addLayout(inputLayout);

    // Validation hint label (below input)
    m_validationLabel = new QLabel(this);
    m_validationLabel->setWordWrap(true);
    m_validationLabel->setStyleSheet("font-size: 11px; margin: 0; padding: 0;");
    m_validationLabel->hide();
    mainLayout->addWidget(m_validationLabel);

    // Add / Remove buttons
    auto *btnLayout = new QHBoxLayout();

    auto *addBtn = new QPushButton("Add Rule", this);
    connect(addBtn, &QPushButton::clicked, this, &ClaudeAllowlistDialog::onAddRule);
    btnLayout->addWidget(addBtn);

    auto *removeBtn = new QPushButton("Remove Selected", this);
    connect(removeBtn, &QPushButton::clicked, this, &ClaudeAllowlistDialog::onRemoveRule);
    btnLayout->addWidget(removeBtn);

    btnLayout->addStretch();
    mainLayout->addLayout(btnLayout);

    // Dialog buttons
    auto *dialogBtns = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel,
        this);
    connect(dialogBtns, &QDialogButtonBox::accepted, this, [this]() {
        if (!saveSettings()) {
            showValidationHint(m_saveError, /*isError=*/true);
            return;  // Don't accept() a failed save — user keeps the dialog open to retry
        }
        accept();
    });
    connect(dialogBtns, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(dialogBtns->button(QDialogButtonBox::Apply), &QPushButton::clicked,
            this, &ClaudeAllowlistDialog::onApply);
    mainLayout->addWidget(dialogBtns);
}

void ClaudeAllowlistDialog::setSettingsPath(const QString &path) {
    m_settingsPath = path;
    // Clear transient editing state so a stale unsaved
    // rule + validation hint from the previous open don't carry over
    // to a fresh project's allowlist. Cleared BEFORE loading, so a load
    // error reported below survives (ANTS-5092).
    if (m_ruleInput)        m_ruleInput->clear();
    if (m_validationLabel)  showValidationHint({});  // ANTS-6627 — hides the row too
    loadSettings();
}

void ClaudeAllowlistDialog::prefillRule(const QString &rule) {
    m_tabs->setCurrentIndex(0); // Switch to Allow tab

    // Normalize and generalize the rule before prefilling
    QString normalized = normalizeRule(rule);
    QString generalized = generalizeRule(normalized);
    QString finalRule = generalized.isEmpty() ? normalized : generalized;

    m_ruleInput->setText(finalRule);
    m_ruleInput->selectAll();

    if (finalRule.isEmpty()) return;

    // ANTS-6759 — left in the rule box, so the user can make it exact.
    const QString wildcardVariable = envWildcardVariable(finalRule);
    if (!wildcardVariable.isEmpty()) {
        showValidationHint(envWildcardHint(wildcardVariable), true);
        return;
    }

    // Pre-check for duplicates / subsumption BEFORE auto-adding so the
    // user always sees feedback when the rule is already present.
    // Without the hint, prefill would silently drop the auto-add (Add
    // button became a no-op) and the user couldn't tell whether the
    // rule was saved or already existed. User spec 2026-04-18: "the
    // pop-up window should check for duplicate commands first before
    // adding any command."
    const int preCount = m_allowList->count();
    const QString redundant = redundancyReason(m_allowList, finalRule);
    if (!redundant.isEmpty()) {
        showValidationHint(redundant, false);
        return;
    }
    addRuleWithCompanion(m_allowList, finalRule);
    if (m_allowList->count() > preCount) {
        showValidationHint(
            QStringLiteral("Added to Allow list. Click OK or Apply to save it."),
            false);
    }
}

void ClaudeAllowlistDialog::loadSettings() {
    m_allowList->clear();
    m_denyList->clear();
    m_askList->clear();

    if (m_settingsPath.isEmpty()) return;

    // ANTS-5092, ANTS-6490 — a file that is there but cannot be opened or
    // parsed showed three empty lists and no reason. Say so; saveSettings()
    // already refuses to overwrite it. A missing file is a fresh install.
    const auto reportUnreadable = [this](const QString &reason) {
        if (m_validationLabel) {
            showValidationHint(
                tr("%1 could not be read (%2), so no rules are shown and saving is refused.")
                    .arg(m_settingsPath, reason),
                true);
        }
    };
    QFile file(m_settingsPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (file.exists()) reportUnreadable(file.errorString());
        return;
    }
    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!doc.isObject()) {
        reportUnreadable(parseError.error == QJsonParseError::NoError
                             ? tr("not a JSON object") : parseError.errorString());
        return;
    }

    QJsonObject perms = doc.object().value("permissions").toObject();

    auto loadList = [](QListWidget *list, const QJsonArray &arr) {
        for (const auto &v : arr) {
            if (v.isString())
                list->addItem(v.toString());
        }
    };

    loadList(m_allowList, perms.value("allow").toArray());
    loadList(m_denyList, perms.value("deny").toArray());
    loadList(m_askList, perms.value("ask").toArray());
}

bool ClaudeAllowlistDialog::saveSettings() {
    m_saveError.clear();
    if (m_settingsPath.isEmpty()) {
        m_saveError = QStringLiteral("Save failed: no settings file is set.");
        return false;
    }

    // Create .claude directory if needed; the lock file lives in it.
    if (!QDir().mkpath(QFileInfo(m_settingsPath).absolutePath())) {
        m_saveError = QStringLiteral("Save failed: could not create the folder for %1.")
                          .arg(m_settingsPath);
        return false;
    }

    // Serialize against concurrent writers. The hook installers in
    // claudesetup.cpp write the same file; an Allowlist save racing a hook
    // install could lose either the permissions block or the hooks block.
    // Held from before the read (ANTS-5109), so a writer landing between
    // this read and the write below is not overwritten.
    ConfigWriteLock writeLock(m_settingsPath);
    if (!writeLock.acquired()) {
        ANTS_LOG(DebugLog::Claude,
                 "allowlist saveSettings: could not acquire write lock on %s "
                 "within 5 s — refusing to save (another writer is active)",
                 qUtf8Printable(m_settingsPath));
        m_saveError = QStringLiteral("Not saved: another program is writing %1. "
                                     "Try again in a moment.").arg(m_settingsPath);
        return false;
    }

    // Read existing file to preserve non-permission keys (model, editor
    // prefs, custom hooks, ...). If the file EXISTS but fails to parse,
    // refuse to save — otherwise the write below would produce a file
    // containing only {"permissions": {...}} and silently destroy every
    // other key the user had. Copy the corrupt file aside first (the
    // original stays) so the user can hand-recover.
    QJsonObject root;
    QByteArray raw;
    {
        QFile file(m_settingsPath);
        if (file.exists()) {
            if (!file.open(QIODevice::ReadOnly)) {
                ANTS_LOG(DebugLog::Claude,
                         "allowlist saveSettings: %s exists but cannot be "
                         "read — refusing to save (would risk clobbering "
                         "non-permission keys)",
                         qUtf8Printable(m_settingsPath));
                m_saveError = QStringLiteral("Not saved: %1 cannot be read. "
                                             "Check its permissions.").arg(m_settingsPath);
                return false;
            }
            raw = file.readAll();
            file.close();
            QJsonParseError err{};
            QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
            if (doc.isObject()) {
                root = doc.object();
            } else {
                const QString backup = rotateCorruptFileAside(m_settingsPath);
                ANTS_LOG(DebugLog::Claude,
                         "allowlist saveSettings: %s failed to parse at "
                         "offset %d: %s — rotated to %s, refusing to save",
                         qUtf8Printable(m_settingsPath),
                         err.offset,
                         qUtf8Printable(err.errorString()),
                         qUtf8Printable(backup.isEmpty()
                                        ? QStringLiteral("(backup FAILED)")
                                        : backup));
                m_saveError = backup.isEmpty()
                    ? QStringLiteral("Not saved: %1 is not valid JSON, and a copy "
                                     "could not be made. Fix or remove it, then "
                                     "save again.").arg(m_settingsPath)
                    : QStringLiteral("Not saved: %1 is not valid JSON. A copy is "
                                     "at %2. Fix or remove it, then save again.")
                          .arg(m_settingsPath, backup);
                return false;
            }
        }
        // else: fresh install, no settings file yet — root stays empty
        // object, save proceeds and writes the file for the first time.
    }

    // Rewrite only the three rule lists; other "permissions" keys
    // (defaultMode, additionalDirectories, ...) stay. An empty list is
    // removed to keep the file clean.
    QJsonObject perms = root.value("permissions").toObject();
    auto putList = [&perms](const char *key, QListWidget *list) {
        QJsonArray arr;
        for (int i = 0; i < list->count(); ++i)
            arr.append(list->item(i)->text());
        if (arr.isEmpty()) perms.remove(QLatin1String(key));
        else perms[QLatin1String(key)] = arr;
    };
    putList("allow", m_allowList);
    putList("deny", m_denyList);
    putList("ask", m_askList);
    root["permissions"] = perms;

    // Atomic write with 0600 permissions.
    //
    // Belt-and-suspenders perms: setOwnerOnlyPerms(file) sets 0600 on
    // the QSaveFile temp fd, and setOwnerOnlyPerms(m_settingsPath) sets
    // it again on the final path after commit. Most local filesystems
    // carry fd permissions across rename, but FAT/exFAT on removable
    // media, some SMB/NFS mounts, and edge cases where Qt falls back to
    // copy+unlink instead of rename do not. This file can hold API keys
    // (Claude Code bearer tokens in ~/.claude/settings.json); a
    // world-readable final file on those filesystems would leak them
    // to any UID on the host. Post-commit chmod closes the gap.
    m_saveError = QStringLiteral("Save failed: could not write %1. Check its "
                                 "permissions and free disk space.")
                      .arg(m_settingsPath);  // cleared once the write lands
    QSaveFile file(m_settingsPath);
    if (!file.open(QIODevice::WriteOnly)) return false;
    // ANTS-2205 — this file can hold Claude Code bearer tokens; a failed chmod
    // leaves them world-readable on FAT/SMB/copy-fallback filesystems. Log so
    // the leak is diagnosable rather than silent (the write still proceeds —
    // dropping the save would be worse than a logged perms gap).
    if (!setOwnerOnlyPerms(file))
        qWarning() << "ClaudeAllowlist: failed to set owner-only perms on the"
                   << "settings temp file (tokens may be world-readable):"
                   << m_settingsPath;
    const QByteArray payload = JsonLayout::write(raw, root);
    if (file.write(payload) != payload.size()) {
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) return false;
    m_saveError.clear();
    if (!setOwnerOnlyPerms(m_settingsPath))
        qWarning() << "ClaudeAllowlist: failed to set owner-only perms on"
                   << m_settingsPath << "(tokens may be world-readable)";
    return true;
}

QListWidget *ClaudeAllowlistDialog::currentList() const {
    switch (m_tabs->currentIndex()) {
    case 0: return m_allowList;
    case 1: return m_denyList;
    case 2: return m_askList;
    default: return m_allowList;
    }
}

// --- Rule validation and correction ---

QString ClaudeAllowlistDialog::normalizeRule(const QString &raw) {
    QString rule = raw.trimmed();
    if (rule.isEmpty()) return rule;

    // Fix Bash(cmd:*) → Bash(cmd *) (colon format is invalid)
    static QRegularExpression colonGlob(R"(^Bash\((.+?):(\*)\)$)");
    auto m = colonGlob.match(rule);
    if (m.hasMatch()) {
        rule = QStringLiteral("Bash(") + m.captured(1) + " " + m.captured(2) + ")";
    }

    // Fix Bash(cmd: *) → Bash(cmd *)
    static QRegularExpression colonSpaceGlob(R"(^Bash\((.+?):\s+(\*)\)$)");
    m = colonSpaceGlob.match(rule);
    if (m.hasMatch()) {
        rule = QStringLiteral("Bash(") + m.captured(1) + " " + m.captured(2) + ")";
    }

    // Convert bare sudo to SUDO_ASKPASS form
    // Matches: Bash(sudo cmd ...) or Bash(sudo -X cmd ...)
    static QRegularExpression bareSudo(R"(^Bash\(sudo\s+(.+)\)$)");
    m = bareSudo.match(rule);
    if (m.hasMatch() && !rule.contains("SUDO_ASKPASS")) {
        QString rest = m.captured(1);
        // Strip any existing -A flag to avoid doubling
        static const QRegularExpression reDashA(R"(^-A\s+)");  // ANTS-1647
        rest.remove(reDashA);
        rule = QStringLiteral("Bash(") + QLatin1String(kSudoPrefix) + rest + ")";
    }

    // A bare Bash command gains a wildcard: Bash(git) → Bash(git *).
    static QRegularExpression bashNoWild(R"(^Bash\(([a-zA-Z0-9_./-]+)\)$)");
    m = bashNoWild.match(rule);
    if (m.hasMatch()) {
        QString cmd = m.captured(1);
        // A dangerous command stays bare (isDangerousCommand), and so does
        // make: `make *` runs any target or makefile, where bare `make`
        // builds only the default target.
        if (cmd != "make" && !isDangerousCommand(cmd)) {
            rule = QStringLiteral("Bash(") + cmd + " *)";
        }
    }

    // WebFetch domain without prefix: WebFetch(example.com) → WebFetch(domain:example.com)
    static QRegularExpression webNoDomain(R"(^WebFetch\(([a-zA-Z0-9][\w.-]+\.\w+)\)$)");
    m = webNoDomain.match(rule);
    if (m.hasMatch()) {
        rule = QStringLiteral("WebFetch(domain:") + m.captured(1) + ")";
    }

    // Read/Edit/Write with absolute path missing // prefix: Read(/etc/foo) → Read(//etc/foo)
    static QRegularExpression absPath(R"(^(Read|Edit|Write)\(/([^/].*)\)$)");
    m = absPath.match(rule);
    if (m.hasMatch()) {
        rule = m.captured(1) + "(//" + m.captured(2) + ")";
    }

    return rule;
}

QString ClaudeAllowlistDialog::generalizeRule(const QString &rule) {
    // Already a wildcard pattern — nothing useful to do.
    if (rule.endsWith(" *)") || rule.endsWith(" **)"))
        return {};

    // Extract Bash(...) content. Non-Bash rules (Read/Write/Edit/WebFetch/
    // etc.) have no shell-operator generalisation path.
    static QRegularExpression bashWrap(R"(^Bash\((.*)\)$)");
    auto bm = bashWrap.match(rule);
    if (!bm.hasMatch()) return {};
    const QString content = bm.captured(1);

    // Split on shell operators (&& || ; |), preserving them.
    //
    // Regex rule: the operator must be followed by whitespace (\s+), but
    // the preceding-whitespace is optional (\s*). This catches the common
    // idiomatic form `cmd1; cmd2` (no space before ;, one after) without
    // false-positively splitting quoted operators like `grep 'a|b'` (no
    // whitespace after the |) — the `\s+` trailing requirement keeps
    // quoted/embedded operators safe. Trade-off: rare form `cmd1 ;cmd2`
    // (space before, none after) also won't split, but it's uncommon
    // enough in permission-prompt scrapes that the safety win is worth
    // it.
    //
    // Order matters within the alternation: `||` and `&&` must come
    // before the bare `|` (otherwise `|` captures half of `||`).
    // ruleSubsumes() splits on any operator instead; why the two differ is
    // at its splitter.
    static QRegularExpression opRe(R"(\s*(&&|\|\||;|\|)\s+)");

    QStringList segments;
    QStringList operators;
    qsizetype pos = 0;
    auto it = opRe.globalMatch(content);
    while (it.hasNext()) {
        auto m = it.next();
        segments << content.mid(pos, m.capturedStart() - pos);
        operators << m.captured(1);
        pos = m.capturedEnd();
    }
    segments << content.mid(pos);

    // Safety denylist — any segment that is rm, bare sudo, or a
    // SUDO_* variable assignment (other than SUDO_ASKPASS — that's the
    // project-standard form handled separately below) means we refuse to
    // generalise. Over-broad rm/sudo rules are the kind of thing we
    // don't want the button offering with a single click.
    for (const QString &seg : std::as_const(segments)) {
        const QString s = seg.trimmed();
        if (isDangerousCommand(s.section(QLatin1Char(' '), 0, 0))) return {};
        if (s.startsWith("SUDO_") && !s.startsWith("SUDO_ASKPASS=")) return {};
    }

    // Project-standard SUDO_ASKPASS form — a single-segment rule of
    // shape `SUDO_ASKPASS=… sudo -A <cmd> <args>` generalises to the
    // same prefix with wildcarded args on the specific subcommand.
    if (segments.size() == 1) {
        static QRegularExpression sudoSpecific(
            R"(^SUDO_ASKPASS=\S+\s+sudo\s+-A\s+(\S+)\s+.+$)");
        auto m = sudoSpecific.match(content);
        if (m.hasMatch()) {
            const QString cmd = m.captured(1);
            // ANTS-6435 — the denylist above sees only the SUDO_ASKPASS
            // prefix. Under root, rm or anything that runs other code (a
            // shell, an interpreter, env) widened to `*` grants everything.
            static const QRegularExpression rootDeny(
                R"(^(rm|sh|bash|zsh|dash|ksh|fish|env|python[0-9.]*|perl|ruby|node)$)");
            if (rootDeny.match(cmd.section(QLatin1Char('/'), -1)).hasMatch()) return {};
            return QStringLiteral("Bash(") + QLatin1String(kSudoPrefix) + cmd + " *)";
        }
    }

    // Generalise each segment independently: base command + " *" if the
    // segment carries args, otherwise keep the bare command. This is
    // how the user's own settings.local.json encodes compound allowlist
    // entries (e.g. `Bash(cd * && git *)`, `Bash(cat * | *)`).
    static QRegularExpression segCmd(R"(^([A-Za-z_][\w./-]*)(\s+.+)?$)");
    QStringList genSegments;
    for (const QString &seg : std::as_const(segments)) {
        const QString s = seg.trimmed();
        auto m = segCmd.match(s);
        if (!m.hasMatch()) {
            // Can't parse a leading command — leave as-is so a partial
            // generalisation is still offered rather than returning
            // empty for the whole rule.
            genSegments << s;
            continue;
        }
        const QString base = m.captured(1);
        const bool hasArgs = m.capturedLength(2) > 0;
        genSegments << (hasArgs ? base + " *" : base);
    }

    // Reassemble with original operators, space-padded to match the
    // format the user's settings.local.json uses throughout.
    QString result = genSegments.value(0);
    for (int i = 0; i < operators.size(); ++i) {
        result += " " + operators[i] + " " + genSegments.value(i + 1);
    }

    // If nothing actually changed (e.g. single-segment Bash(make) with
    // no args), there's no useful generalisation to offer.
    if (result == content) return {};

    return QStringLiteral("Bash(") + result + ")";
}

bool ClaudeAllowlistDialog::ruleSubsumes(const QString &broad, const QString &narrow) {
    if (broad == narrow) return true;

    // Exact tool match (bare tool covers all uses): "Read" subsumes "Read(path)"
    if (!broad.contains('(') && narrow.startsWith(broad + "("))
        return true;

    // Bash glob: Bash(git *) subsumes Bash(git status *).
    //
    // Claude Code's allowlist matcher evaluates compound commands
    // (chained with &&, ||, ;, |) segment-by-segment — a simple
    // "Bash(cmd *)" rule therefore covers a compound narrow rule only
    // when *every* segment starts with "cmd ". A flat prefix check
    // (the pre-0.6.23 behavior) would wrongly claim "Bash(make *)"
    // subsumes "Bash(make x | tail y && ctest z | tail w)" because the
    // whole string starts with "make "; the dialog would then block the
    // user from adding the compound rule Claude Code actually needs and
    // keep re-prompting on every invocation.
    static const QRegularExpression bashGlob(R"(^Bash\((.+?)(\s+\*)\)$)");
    auto bm = bashGlob.match(broad);

    if (bm.hasMatch()) {
        QString broadPrefix = bm.captured(1);

        static const QRegularExpression bashInner(R"(^Bash\((.+)\)$)");
        auto ni = bashInner.match(narrow);
        if (!ni.hasMatch()) return false;

        const QString narrowInner = ni.captured(1);

        // generalizeRule()'s operators (&&, ||, ;, |), but unlike its opRe
        // no whitespace is required after one, so `grep 'a|b'` splits here
        // and not there. Neither regex knows shell quoting, so each errs
        // the way that is safe for its job. generalizeRule() rewrites the
        // rule, so it splits only where an operator is plainly one and never
        // cuts a quoted pattern in two. Here every piece must be covered, so
        // splitting too often only answers "not covered" and lets a harmless
        // duplicate in; splitting too rarely could answer "covered" and
        // block a rule the user needs.
        static const QRegularExpression splitter(R"(\s*(?:&&|\|\||;|\|)\s*)");

        // A compound broadPrefix would need segment-wise matching against
        // the narrow in both directions, which the current matcher
        // semantics don't model cleanly. Return false rather than risk a
        // false positive — duplicate compound rules in the Allow list are
        // benign; a false-positive "already covered" warning blocks a
        // rule the user actually needs.
        if (broadPrefix.contains(splitter)) return false;

        const QStringList segments =
            narrowInner.split(splitter, Qt::SkipEmptyParts);
        if (segments.isEmpty()) return false;

        for (const QString &segRaw : segments) {
            const QString seg = segRaw.trimmed();
            if (!(seg.startsWith(broadPrefix + " ") || seg == broadPrefix))
                return false;
        }
        return true;
    }

    // SUDO_ASKPASS: Bash(SUDO...sudo -A zypper *) subsumes Bash(SUDO...sudo -A zypper install *)
    // This is handled by the Bash glob logic above

    // Read/Edit/Write path globs: Read(//etc/**) subsumes Read(//etc/hosts)
    static QRegularExpression pathGlob(R"(^(Read|Edit|Write)\((.+?)(\*\*)\)$)");
    auto pm = pathGlob.match(broad);
    if (pm.hasMatch()) {
        QString tool = pm.captured(1);
        QString pathPrefix = pm.captured(2);
        static QRegularExpression pathInner(R"(^(Read|Edit|Write)\((.+)\)$)");
        auto pi = pathInner.match(narrow);
        if (pi.hasMatch() && pi.captured(1) == tool) {
            if (pi.captured(2).startsWith(pathPrefix))
                return true;
        }
    }

    return false;
}

QString ClaudeAllowlistDialog::envWildcardVariable(const QString &rule) {
    static const QRegularExpression bashWrap(R"(^Bash\((.*)\)$)");
    const auto bm = bashWrap.match(rule);
    if (!bm.hasMatch()) return {};
    const QString s = bm.captured(1);
    const qsizetype n = s.size();
    qsizetype i = 0;

    const auto isOperator = [](QChar c) {
        return c == QLatin1Char(';') || c == QLatin1Char('|') || c == QLatin1Char('&');
    };
    // Consumes one shell word from `i`, quotes included, and reports whether
    // it held a `*`. A quoted or escaped `*` counts: Claude Code reads the
    // rule text, where every `*` is a wildcard.
    const auto wordHasStar = [&]() {
        bool star = false;
        QChar quote;
        for (; i < n; ++i) {
            const QChar c = s[i];
            if (c == QLatin1Char('*')) star = true;
            if (!quote.isNull()) {
                if (c == quote) quote = QChar();
            } else if (c == QLatin1Char('\\')) {
                if (i + 1 < n && s[i + 1] == QLatin1Char('*')) star = true;
                ++i;
            } else if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
                quote = c;
            } else if (c.isSpace() || isOperator(c)) {
                break;
            }
        }
        return star;
    };
    const auto skipSpace = [&]() { while (i < n && s[i].isSpace()) ++i; };

    static const QRegularExpression assign(R"(([A-Za-z_][A-Za-z0-9_]*)=)");
    while (i < n) {
        // Each command of a compound rule starts after an operator.
        while (i < n && (s[i].isSpace() || isOperator(s[i]))) ++i;
        for (;;) {
            const auto m = assign.match(s, i, QRegularExpression::NormalMatch,
                                        QRegularExpression::AnchorAtOffsetMatchOption);
            if (!m.hasMatch()) break;
            i = m.capturedEnd();
            if (wordHasStar()) return m.captured(1);
            skipSpace();
        }
        // The command and its arguments: a `*` here is an ordinary glob.
        while (i < n && !isOperator(s[i])) {
            wordHasStar();
            skipSpace();
        }
    }
    return {};
}

bool ClaudeAllowlistDialog::isDuplicate(QListWidget *list, const QString &rule) const {
    for (int i = 0; i < list->count(); ++i) {
        if (list->item(i)->text() == rule)
            return true;
    }
    return false;
}

QString ClaudeAllowlistDialog::findSubsumingRule(QListWidget *list, const QString &rule) const {
    for (int i = 0; i < list->count(); ++i) {
        QString existing = list->item(i)->text();
        if (existing != rule && ruleSubsumes(existing, rule))
            return existing;
    }
    return {};
}

QString ClaudeAllowlistDialog::redundancyReason(QListWidget *list,
                                                const QString &rule) const {
    if (isDuplicate(list, rule))
        return QStringLiteral("Already in the list: %1").arg(rule);
    const QString subsumer = findSubsumingRule(list, rule);
    if (!subsumer.isEmpty())
        return QStringLiteral("Already covered by: %1").arg(subsumer);
    return {};
}

void ClaudeAllowlistDialog::showValidationHint(const QString &msg, bool isError) {
    if (msg.isEmpty()) {
        m_validationLabel->hide();
        return;
    }
    m_validationLabel->setText(msg);
    m_validationLabel->setStyleSheet(
        isError ? "color: #F38BA8; font-size: 11px; margin: 0; padding: 0;"
                : "color: #A6ADC8; font-size: 11px; margin: 0; padding: 0;");
    m_validationLabel->show();
}

void ClaudeAllowlistDialog::addRuleWithCompanion(QListWidget *list, const QString &rule) {
    // Add the primary rule if not already covered
    bool primaryAdded = false;
    if (!isDuplicate(list, rule) && findSubsumingRule(list, rule).isEmpty()) {
        // Remove narrower rules that this new rule would subsume
        for (int i = list->count() - 1; i >= 0; --i) {
            if (ruleSubsumes(rule, list->item(i)->text()))
                delete list->item(i);
        }
        list->addItem(rule);
        primaryAdded = true;
    }

    // For Bash(cmd *) rules, also add Bash(cd * && cmd *) companion
    // Claude Code often uses "cd path && cmd args" form
    static QRegularExpression bashWild(R"(^Bash\(([a-zA-Z0-9_./-]+) \*\)$)");
    auto m = bashWild.match(rule);
    if (m.hasMatch()) {
        QString cmd = m.captured(1);
        if (cmd != QLatin1String("cd") && !isDangerousCommand(cmd)) {
            QString companion = QStringLiteral("Bash(cd * && ") + cmd + " *)";
            if (!isDuplicate(list, companion) && findSubsumingRule(list, companion).isEmpty()) {
                list->addItem(companion);
            }
        }
    }

    if (primaryAdded)
        list->scrollToBottom();
}

void ClaudeAllowlistDialog::onAddRule() {
    QString raw = m_ruleInput->text().trimmed();
    if (raw.isEmpty()) return;

    QString rule = normalizeRule(raw);

    // Validate: must be a known tool name or tool(args) pattern
    static QRegularExpression validFormat(R"(^(\w+)(\(.+\))?$)");
    // Also allow mcp__* tools
    static QRegularExpression mcpFormat(R"(^mcp__\w+__\w+$)");
    if (!validFormat.match(rule).hasMatch() && !mcpFormat.match(rule).hasMatch()) {
        showValidationHint("Invalid rule format. Use: ToolName or ToolName(pattern)", true);
        return;
    }

    QListWidget *list = currentList();

    // ANTS-6759 — the warning is about allow rules only.
    if (list == m_allowList) {
        const QString variable = envWildcardVariable(rule);
        if (!variable.isEmpty()) {
            showValidationHint(envWildcardHint(variable), true);
            return;
        }
    }

    const QString redundant = redundancyReason(list, rule);
    if (!redundant.isEmpty()) {
        showValidationHint(redundant, true);
        return;
    }

    addRuleWithCompanion(list, rule);
    m_ruleInput->clear();
    showValidationHint("");
}

void ClaudeAllowlistDialog::onRemoveRule() {
    QListWidget *list = currentList();
    auto *item = list->currentItem();
    if (item) delete item;
}

void ClaudeAllowlistDialog::onPresetSelected(int index) {
    if (index <= 0) return; // Skip "Presets..." header
    m_ruleInput->setText(m_presetsCombo->currentText());
    m_presetsCombo->setCurrentIndex(0);
}

void ClaudeAllowlistDialog::onApply() {
    if (saveSettings()) {
        showValidationHint(QStringLiteral("Saved."), /*isError=*/false);
    } else {
        showValidationHint(m_saveError, /*isError=*/true);
    }
}
