// ANTS-1897 — implementation. See mcporientation.h + docs/specs/ANTS-1897-ants-mcp-discoverability-sessionstart.md.

#include "mcporientation.h"
#include "antsversion.h"
#include "configbackup.h"  // ConfigWriteLock

#include "secureio.h"

#include <QByteArray>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringLiteral>

namespace ants {
namespace mcp_orientation {

namespace {

// INV-3 — substring that identifies an Ants-owned SessionStart hook
// entry. Suffix-only (the filename + parent dir) so the match is
// robust to directory-name variants: until ANTS-5730 the script sat in
// the folder Qt derives from `applicationName` ("Ants Terminal" — capital
// + space), and an entry written then still names it. Both forms end in
// the same `/hooks/mcp-orientation.sh` suffix. ANTS-1901.
constexpr const char *kMarkerSubstring = "/hooks/mcp-orientation.sh";

// ANTS-6471 — see setBeforeCommitHookForTest(). Never set outside a test.
std::function<void()> g_beforeCommitHook;

// INV-1 — marker prefix at the start of the second line of the script.
// The version token that follows is parsed only to detect marker
// PRESENCE (Ants-managed vs user-owned); its value is not compared —
// the ANTS-2038 rewrite gate is a full-body byte compare.
constexpr const char *kScriptMarkerPrefix = "# ants-orientation-version:";

// Script body template. INV-12 byte-equality target after
// `arg(ANTS_VERSION)`. Contains exactly one `%1`; no other `%N`.
constexpr const char *kOrientationScriptBody =
    "#!/bin/bash\n"
    "# ants-orientation-version: %1\n"
    "# ants-terminal MCP orientation prelude (ANTS-1897).\n"
    "# This file is managed by Ants Terminal — edits to this managed\n"
    "# body are overwritten on the next launch. To take ownership,\n"
    "# delete the '# ants-orientation-version:' marker line above.\n"
    "# Disable: Settings → General → uncheck \"Show MCP cheat-sheet\n"
    "# at Claude session start\", OR delete this file and restart\n"
    "# Ants Terminal.\n"
    // ANTS-7233 — reachable in an Ants tab (its socket), or anywhere when
    // ~/.claude.json registers the ants server for every project: the
    // top-level mcpServers.ants, in the two-space layout Claude Code writes.
    // A session started outside a tab (an Agent SDK app, say) gets it then.
    "if { [ -z \"${ANTS_MCP_SOCKET:-}\" ] || [ ! -S \"$ANTS_MCP_SOCKET\" ]; } &&\n"
    "   ! awk '/^  \"mcpServers\": [{]$/ {m=1; next} m && /^  [^ ]/ {m=0}\n"
    "          m && /^    \"ants\": [{]/ {f=1; exit} END {exit !f}' \\\n"
    "        \"$HOME/.claude.json\" 2>/dev/null; then\n"
    "  exit 0   # Ants MCP not reachable; stay silent\n"
    "fi\n"
    "cat <<'EOF'\n"
    // ANTS-5715 — this text rides every session's context, so it carries
    // only what a session cannot learn from the tool list: where to start,
    // and the traps. The four always-loaded verbs need no line here; the
    // rest are one tool_info call away. INV-10 caps it at 500 bytes.
    "Ants MCP is connected. Its mcp__ants__* verbs cost less than\n"
    "Bash/grep/Read for the same job; start with session_orient.\n"
    // ANTS-6169 — trace first: it answers "who calls?" in every language
    // src/trace/languages.cpp parses, and sessions outside this project
    // hear of it nowhere else. ANTS-3619 — find_sources' C/C++ qualifier
    // has to be HERE, pre-call: a zero result read as "nothing calls this"
    // is the most dangerous wrong answer when checking a blast radius.
    "\"Who calls X, where is it defined?\": trace, in most languages\n"
    "(Python, JS/TS, Rust, Go, Shell, Lua, C/C++...). find_sources is\n"
    "C/C++ only; codebase_index maps the project. read_log is the Ants\n"
    // ANTS-4422 — read_regions is a distinct batching win, not a plural
    // of read_region.
    "debug log, not git log. read_regions reads N slices in one call.\n"
    "Full catalog: tool_info {\"catalog\":true}. ToolSearch \"mcp__ants\"\n"
    "loads a verb's schema.\n"
    // ANTS-6761 — know_how is NOT named here: hooks/ants-know-how-notice.sh
    // already says it, and only when the store exists. Say it once.
    "EOF\n"
    // ANTS-1971 — feedback_query / feedback_log are kept OUT of the
    // always-on prelude (it must stay under the INV-10 500-byte cap,
    // ANTS-1970) and surfaced CONDITIONALLY: only when the project
    // CC launched in keeps a cross-session *_Ants_MCP_Feedback.md
    // file, point contributors at the read/write tools so they stop
    // hand-editing it (format-drift risk). The glob is anchored to
    // $CLAUDE_PROJECT_DIR (CC sets it to the project root) falling
    // back to $PWD. Prints nothing — and so does not count against the
    // INV-10 cap — when no such file is present (the test case).
    "if compgen -G \"${CLAUDE_PROJECT_DIR:-$PWD}/*_Ants_MCP_Feedback.md\""
    " >/dev/null 2>&1; then\n"
    "  echo\n"
    "  echo \"This project keeps a *_Ants_MCP_Feedback.md — use"
    " feedback_query (read the\"\n"
    "  echo \"un-triaged tail) / feedback_log (append a finding or"
    " tracking block)\"\n"
    "  echo \"instead of hand-editing it.\"\n"
    "fi\n";

// Resolve `<config>/ants-terminal/hooks/mcp-orientation.sh`, the folder
// config.json and the other hooks use. ANTS-5730 — it was
// AppConfigLocation, which Qt builds from the application name: a second
// folder, "Ants Terminal". GenericConfigLocation still follows
// XDG_CONFIG_HOME, which the split-tree guard in installAt relies on.
// Caller may pass an explicit home to bypass $HOME (test seam).
QString resolveScriptPath(const QString &homeOverride) {
    QString configRoot;
    if (!homeOverride.isEmpty()) {
        configRoot = homeOverride + QLatin1String("/.config");
    } else {
        configRoot = QStandardPaths::writableLocation(
                         QStandardPaths::GenericConfigLocation);
        if (configRoot.isEmpty())
            configRoot = QDir::homePath() + QLatin1String("/.config");
    }
    return configRoot + QLatin1String("/ants-terminal/hooks/mcp-orientation.sh");
}

// Where the script sat before ANTS-5730. Empty when Qt names no such folder.
QString resolveLegacyScriptPath(const QString &homeOverride) {
    const QString base = homeOverride.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
        : homeOverride + QLatin1String("/.config/Ants Terminal");
    if (base.isEmpty()) return QString();
    return base + QLatin1String("/hooks/mcp-orientation.sh");
}

QString resolveSettingsPath(const QString &homeOverride) {
    const QString home = homeOverride.isEmpty()
        ? QDir::homePath()
        : homeOverride;
    return home + QLatin1String("/.claude/settings.json");
}

// Parse the marker version from the second line of an existing script.
// Returns empty when the file is absent, unreadable, or the marker line
// is missing (case 3: user-owned, do not overwrite — INV-2).
QString parseScriptMarkerVersion(const QString &path) {
    QFile f(path);
    if (!f.exists()) return QString();
    if (!f.open(QIODevice::ReadOnly)) return QString();
    // Read first ~256 bytes — the marker is always on line 2.
    const QByteArray head = f.read(256);
    f.close();
    const QList<QByteArray> lines = head.split('\n');
    if (lines.size() < 2) return QString();
    const QByteArray &markerLine = lines.at(1);
    const QByteArray prefix(kScriptMarkerPrefix);
    if (!markerLine.startsWith(prefix)) return QString();
    QByteArray rest = markerLine.mid(prefix.size()).trimmed();
    return QString::fromUtf8(rest);
}

bool writeScriptFile(const QString &path, const QByteArray &body,
                     QString *warn) {
    QFileInfo fi(path);
    QDir dir;
    if (!dir.mkpath(fi.absolutePath())) {
        if (warn) {
            *warn = QStringLiteral("could not create script dir: %1")
                    .arg(fi.absolutePath());
        }
        return false;
    }
    QSaveFile saver(path);
    if (!saver.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (warn) {
            *warn = QStringLiteral("could not open script for write: %1")
                    .arg(path);
        }
        return false;
    }
    if (saver.write(body) != body.size()) {
        if (warn) *warn = QStringLiteral("short write to %1").arg(path);
        return false;
    }
    if (!saver.commit()) {
        if (warn) {
            *warn = QStringLiteral("commit failed for %1").arg(path);
        }
        return false;
    }
    // INV-11 — owner-only perms (0600 baseline + +x for the user since
    // the hook runner invokes the script directly per the bash-prefix
    // schema; the file needs +x even though `bash <path>` would honour
    // mode-bit-stripped runs, future re-shapings may need it).
    if (!setOwnerOnlyPerms(path))
        warnNotOwnerOnly(path, "orientation hook script");
    QFile::setPermissions(path,
        QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return true;
}

// ANTS-5730 — bring the script out of the legacy folder. With nothing at
// the new path it moves, whoever wrote it; the caller's usual rules then
// refresh an Ants-written body or keep a user's. With the new path taken,
// only an Ants-written legacy copy is deleted: a user's file is never
// removed. The settings merge repoints the hook entry by itself.
void moveLegacyScript(const QString &legacy, const QString &current) {
    if (legacy.isEmpty() || legacy == current || !QFile::exists(legacy)) return;
    if (!QFile::exists(current)) {
        if (!QDir().mkpath(QFileInfo(current).absolutePath())
            || !QFile::rename(legacy, current)) {
            qWarning().noquote() << "[mcp-orientation] could not move" << legacy
                                 << "to" << current;
            return;
        }
    } else if (parseScriptMarkerVersion(legacy).isEmpty()
               || !QFile::remove(legacy)) {
        return;
    }
    QDir().rmdir(QFileInfo(legacy).absolutePath());  // only when now empty
}

// Bash-quote a path: wrap in single quotes; any embedded `'` becomes
// `'\''`. Required because a home or config folder may hold a space —
// unquoted, bash would split there. ANTS-1901.
QString bashQuote(const QString &s) {
    QString escaped = s;
    escaped.replace(QLatin1Char('\''), QLatin1String("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

// Build the `command` value Ants writes into settings.json. The path
// is bash-single-quoted so spaces survive hook-runner tokenisation.
QString hookCommand(const QString &scriptPath) {
    return QStringLiteral("bash ") + bashQuote(scriptPath);
}

// Build the {"type":"command", "command":"...", "timeout":3} entry.
QJsonObject hookCommandEntry(const QString &scriptPath) {
    QJsonObject entry;
    entry.insert(QStringLiteral("type"), QStringLiteral("command"));
    entry.insert(QStringLiteral("command"), hookCommand(scriptPath));
    entry.insert(QStringLiteral("timeout"), 3);
    return entry;
}

// INV-3 — sweep every SessionStart entry whose inner `hooks[]` array
// contains an entry with `command` matching the marker substring. The
// caller appends a single canonical entry afterwards. Walks back-to-
// front so removals don't invalidate later indices, and drops outer
// containers that become empty as their last inner entry is removed.
// Returns the number of entries removed. ANTS-1901 — earlier versions
// only updated the first match, leaving prior duplicates intact.
int removeAllAntsEntries(QJsonArray &sessionStart) {
    const QString marker = QString::fromUtf8(kMarkerSubstring);
    int removed = 0;
    for (int i = sessionStart.size() - 1; i >= 0; --i) {
        QJsonObject outer = sessionStart.at(i).toObject();
        QJsonArray inner = outer.value(QStringLiteral("hooks")).toArray();
        bool innerMutated = false;
        for (int j = inner.size() - 1; j >= 0; --j) {
            const QJsonObject e = inner.at(j).toObject();
            const QString cmd = e.value(QStringLiteral("command"))
                                 .toString();
            if (cmd.contains(marker)) {
                inner.removeAt(j);
                innerMutated = true;
                ++removed;
            }
        }
        if (!innerMutated) continue;
        if (inner.isEmpty()) {
            sessionStart.removeAt(i);
        } else {
            outer.insert(QStringLiteral("hooks"), inner);
            sessionStart.replace(i, outer);
        }
    }
    return removed;
}

// Merge / unmerge the Ants SessionStart entry into settings.json.
// `add=true` inserts (idempotent); `add=false` removes.
// Returns Kept, Added, Removed, Created, WriteFail, or ParseFail (the file
// could not be read or parsed).
enum class MergeOutcome { Kept, Added, Removed, ParseFail, WriteFail, Created };

// Reads settings.json into `root` and keeps the bytes read in `raw` (the
// write step compares them to the file's later state). False means the file
// could not be read or parsed; `warn` says why.
bool readSettingsFile(const QString &settingsPath, QJsonObject &root,
                      QByteArray &raw, QString *warn) {
    QFile f(settingsPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (warn) {
            *warn = QStringLiteral("could not open settings.json: %1")
                    .arg(settingsPath);
        }
        return false;
    }
    raw = f.readAll();
    f.close();
    if (raw.trimmed().isEmpty()) return true;
    QJsonParseError pe;
    QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        // INV-13 — refuse to overwrite a broken settings.json.
        if (warn) {
            *warn = QStringLiteral(
                "settings.json failed to parse (%1) — Ants "
                "will not overwrite. Fix the file or delete "
                "it to retry the merge.").arg(pe.errorString());
        }
        return false;
    }
    root = doc.object();
    return true;
}

// ANTS-5104 — refuse a hooks value of the wrong type. toObject() and
// toArray() read it as empty, so the write would silently drop the user's
// value: the same clobber INV-13 refuses for unparseable JSON.
bool hooksShapeIsMergeable(const QJsonValue &hooksValue,
                           const QJsonValue &startValue, QString *warn) {
    if ((!hooksValue.isUndefined() && !hooksValue.isObject()) ||
        (!startValue.isUndefined() && !startValue.isArray())) {
        if (warn) {
            *warn = QStringLiteral(
                "settings.json \"hooks\" is not an object, or its "
                "\"SessionStart\" is not an array — Ants will not overwrite. "
                "Fix the value to retry the merge.");
        }
        return false;
    }
    return true;
}

// The one SessionStart entry Ants installs.
QJsonObject canonicalSessionStartEntry(const QString &scriptPath) {
    QJsonObject canonical;
    QJsonArray inner;
    inner.append(hookCommandEntry(scriptPath));
    canonical.insert(QStringLiteral("hooks"), inner);
    // ANTS-5693 — once per conversation: a resumed transcript already
    // holds the banner, and a compaction is not a new conversation. An
    // older entry without the matcher is not canonical, so it is
    // replaced once and kept after that.
    canonical.insert(QStringLiteral("matcher"), QStringLiteral("startup|clear"));
    return canonical;
}

// Writes `root` to settings.json atomically. `raw` is what the merge read
// (empty when the file did not exist). False is a write failure; `warn`
// says which.
bool writeSettingsIfUnchanged(const QString &settingsPath,
                              const QJsonObject &root, bool fileExisted,
                              const QByteArray &raw, QString *warn) {
    QFileInfo fi(settingsPath);
    QDir dir;
    if (!dir.mkpath(fi.absolutePath())) {
        if (warn) {
            *warn = QStringLiteral("could not create settings dir: %1")
                    .arg(fi.absolutePath());
        }
        return false;
    }
    QSaveFile saver(settingsPath);
    if (!saver.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (warn) {
            *warn = QStringLiteral("could not open settings.json "
                                   "for write: %1").arg(settingsPath);
        }
        return false;
    }
    const QByteArray out = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (saver.write(out) != out.size()) {
        if (warn) *warn = QStringLiteral("short write to %1").arg(settingsPath);
        return false;
    }
    if (g_beforeCommitHook) g_beforeCommitHook();
    // ANTS-6471 — Claude Code writes this file too and takes no lock. If it
    // changed since our read, back off: renaming now would drop its edit.
    // This shrinks the window to this check; it cannot close it.
    const QFileInfo now(settingsPath);
    QFile again(settingsPath);
    const bool unchanged = fileExisted
        ? (again.open(QIODevice::ReadOnly) && again.readAll() == raw)
        : !now.exists();
    if (!unchanged) {
        saver.cancelWriting();
        if (warn) {
            *warn = QStringLiteral("%1 changed while Ants was merging; "
                                   "the next launch retries").arg(settingsPath);
        }
        return false;
    }
    if (!saver.commit()) {
        if (warn) {
            *warn = QStringLiteral("commit failed for %1").arg(settingsPath);
        }
        return false;
    }
    if (!setOwnerOnlyPerms(settingsPath))
        warnNotOwnerOnly(settingsPath, "Claude Code settings");
    return true;
}

// What a merge that wrote the file reports: a new file is Created, an add
// is Added, and a remove is Removed only if it took an entry out.
MergeOutcome outcomeAfterWrite(bool fileExisted, bool add, int entriesRemoved) {
    if (!fileExisted) return MergeOutcome::Created;
    if (add) return MergeOutcome::Added;
    return entriesRemoved > 0 ? MergeOutcome::Removed : MergeOutcome::Kept;
}

MergeOutcome mergeSettings(const QString &settingsPath,
                           const QString &scriptPath,
                           bool add,
                           QString *warn) {
    const bool fileExisted = QFile::exists(settingsPath);
    // Nothing to remove from a non-existent file.
    if (!fileExisted && !add) return MergeOutcome::Kept;

    // ANTS-6471 — one hold across read, merge and write, as the other Ants
    // writers of this file take it (claudesetup.cpp, ANTS-5109). The lock
    // file sits beside settings.json, so its directory must exist first.
    QDir().mkpath(QFileInfo(settingsPath).absolutePath());
    ConfigWriteLock writeLock(settingsPath, ConfigWriteLock::kGuiTimeoutMs);
    if (!writeLock.acquired()) {
        if (warn) {
            *warn = QStringLiteral("another writer holds the lock on %1; "
                                   "the next launch retries").arg(settingsPath);
        }
        return MergeOutcome::WriteFail;
    }

    QJsonObject root;
    QByteArray raw;
    if (fileExisted && !readSettingsFile(settingsPath, root, raw, warn))
        return MergeOutcome::ParseFail;

    const QJsonValue hooksValue = root.value(QStringLiteral("hooks"));
    const QJsonValue startValue =
        hooksValue.toObject().value(QStringLiteral("SessionStart"));
    if (!hooksShapeIsMergeable(hooksValue, startValue, warn))
        return MergeOutcome::ParseFail;
    const QJsonObject original = root;

    QJsonObject hooks = hooksValue.toObject();
    QJsonArray sessionStart = startValue.toArray();

    // ANTS-1901 — sweep every existing entry whose `command` carries
    // the marker. The add-path then appends a single canonical entry;
    // the remove-path simply stops after the sweep. Both operations
    // are idempotent and self-healing against settings.json files
    // that accumulated duplicates from buggy prior versions.
    //
    // ANTS-5569 — except when the one Ants entry there is already the
    // canonical one: then it stays where it is. Sweeping and re-appending
    // moved it behind any hook listed after it, and that move alone
    // rewrote the file on every launch.
    const QJsonObject canonical = canonicalSessionStartEntry(scriptPath);
    QJsonArray probe = sessionStart;
    const bool alreadyCanonical =
        add && removeAllAntsEntries(probe) == 1 && sessionStart.contains(canonical);
    int removed = 0;
    if (!alreadyCanonical) {
        removed = removeAllAntsEntries(sessionStart);
        if (add)
            sessionStart.append(canonical);
    }

    hooks.insert(QStringLiteral("SessionStart"), sessionStart);
    root.insert(QStringLiteral("hooks"), hooks);

    // ANTS-5104 — nothing changed: leave the file alone. Every launch used to
    // rewrite it, and each rewrite is a window in which an edit Claude Code
    // makes to the same file can be lost.
    if (fileExisted && root == original) return MergeOutcome::Kept;

    if (!writeSettingsIfUnchanged(settingsPath, root, fileExisted, raw, warn))
        return MergeOutcome::WriteFail;
    return outcomeAfterWrite(fileExisted, add, removed);
}

}  // namespace

QString orientationScriptTemplate() {
    return QString::fromUtf8(kOrientationScriptBody);
}

QString scriptInstallPath() { return resolveScriptPath(QString()); }
QString claudeSettingsPath() { return resolveSettingsPath(QString()); }
QString settingsMarkerSubstring() { return QString::fromUtf8(kMarkerSubstring); }

Result install() { return installAt(QString()); }
Result uninstall() { return uninstallAt(QString()); }

Result installAt(const QString &homeDir) {
    Result r;
    r.scriptPath = resolveScriptPath(homeDir);
    const QString settingsPath = resolveSettingsPath(homeDir);

    // ANTS-3562 — refuse to touch ~/.claude/settings.json when the resolved
    // orientation-script path lives OUTSIDE the settings file's home tree.
    // resolveScriptPath uses QStandardPaths::GenericConfigLocation, which under
    // --e2e is redirected to a throwaway /tmp config dir; resolveSettingsPath
    // keeps the REAL ~/.claude. A naive install then wrote the user's real
    // settings a SessionStart hook pointing at the temp script, which dangles
    // the moment the e2e dir is reaped — a non-blocking "No such file" hook
    // error on every later Claude Code session until a normal relaunch rewrote
    // the path. Skip the whole install in that split-tree case; a normal launch
    // (config dir + ~/.claude under the same home) is unaffected. Self-contained
    // guard so any config redirection — not just --e2e — is covered by
    // construction. ok:true — this is a deliberate no-op, not a failure.
    {
        const QString homeRoot = QDir::cleanPath(
            homeDir.isEmpty() ? QDir::homePath() : homeDir);
        const QString cleanScript = QDir::cleanPath(r.scriptPath);
        const bool scriptUnderHome =
            cleanScript == homeRoot ||
            cleanScript.startsWith(homeRoot + QLatin1Char('/'));
        if (!scriptUnderHome) {
            r.ok = true;
            r.warning = QStringLiteral(
                "skipped SessionStart hook install: orientation script path "
                "(%1) is outside the settings-file home tree (%2) — refusing to "
                "write a cross-tree hook that would dangle (ANTS-3562; e.g. an "
                "--e2e run with a redirected config dir).").arg(cleanScript, homeRoot);
            qWarning().noquote() << "[mcp-orientation]" << (r.warning);
            return r;
        }
    }

    moveLegacyScript(resolveLegacyScriptPath(homeDir), r.scriptPath);

    // Decide the script-write disposition per § 2.1.1.
    const QString runningVersion = QStringLiteral(ANTS_VERSION);
    const QString markerVersion = parseScriptMarkerVersion(r.scriptPath);
    if (QFile::exists(r.scriptPath)) {
        if (markerVersion.isEmpty()) {
            // INV-2 — user-owned (no marker). Log + skip script write.
            r.warning = QStringLiteral(
                "user-owned %1 — Ants will not overwrite. Delete it "
                "to let Ants reinstall.").arg(r.scriptPath);
            qWarning().noquote() << "[mcp-orientation]" << (r.warning);
        } else {
            // ANTS-2038 — marker present → Ants-managed. Keep the body
            // in lockstep with the rendered template: rewrite on ANY
            // byte difference. This covers a version bump (the marker
            // line itself changes) AND an in-version template edit — a
            // prelude reword shipped without a version bump, which the
            // prior version-only gate (markerVersion == runningVersion
            // → skip) left stale on disk until the next bump (e.g.
            // ANTS-1985's catalog repoint). A byte-identical body is
            // the idempotent skip. INV-1 / INV-12.
            const QByteArray body = orientationScriptTemplate()
                                    .arg(runningVersion).toUtf8();
            QByteArray onDisk;
            QFile rf(r.scriptPath);
            if (rf.open(QIODevice::ReadOnly)) {
                onDisk = rf.readAll();
                rf.close();
            }
            if (onDisk != body) {
                QString w;
                if (!writeScriptFile(r.scriptPath, body, &w))
                    r.warning = std::move(w);
            }
        }
    } else {
        // Case 1: file does not exist — fresh install.
        const QByteArray body = orientationScriptTemplate()
                                .arg(runningVersion).toUtf8();
        QString w;
        if (!writeScriptFile(r.scriptPath, body, &w))
            r.warning = std::move(w);
    }

    // Always attempt the settings merge — even if the script is
    // user-owned (case 3), the hook entry should still point at the
    // user's customised script.
    QString settingsWarn;
    MergeOutcome outcome = mergeSettings(settingsPath, r.scriptPath,
                                         /*add=*/true, &settingsWarn);
    if (outcome == MergeOutcome::ParseFail
        || outcome == MergeOutcome::WriteFail) {
        if (r.warning.isEmpty()) r.warning = settingsWarn;
        else r.warning += QLatin1String("; ") + settingsWarn;
        qWarning().noquote() << "[mcp-orientation]" << (settingsWarn);
        r.ok = false;
        return r;
    }
    r.ok = true;
    return r;
}

Result uninstallAt(const QString &homeDir) {
    Result r;
    r.scriptPath = resolveScriptPath(homeDir);
    const QString settingsPath = resolveSettingsPath(homeDir);

    QString settingsWarn;
    MergeOutcome outcome = mergeSettings(settingsPath, r.scriptPath,
                                         /*add=*/false, &settingsWarn);
    if (outcome == MergeOutcome::ParseFail
        || outcome == MergeOutcome::WriteFail) {
        r.warning = std::move(settingsWarn);
        r.ok = false;
        return r;
    }
    r.ok = true;
    return r;
}

void setBeforeCommitHookForTest(std::function<void()> hook) {
    g_beforeCommitHook = std::move(hook);
}

}  // namespace mcp_orientation
}  // namespace ants
