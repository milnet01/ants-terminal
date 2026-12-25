// ANTS-5558 — see claudesetup.h. The two hook installers moved here from
// SettingsDialog unchanged in what they write; they return an Outcome where
// they used to raise a message box, so the welcome dialog and Settings share
// one copy. Contract: docs/specs/ANTS-5558-welcome-dialog.md.

#include "claudesetup.h"

#include "configbackup.h"
#include "configpaths.h"
#include "hookentry.h"
#include "mcpdversion.h"
#include "osc133keyfile.h"
#include "secureio.h"
#include "shellutils.h"

#include <QByteArrayList>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <cstdio>

#include <memory>
#include <optional>
#include <utility>

namespace ants::claude_setup {

namespace {

Outcome fail(const QString &message) { return {false, message}; }

QString claudeSettingsPath() { return ConfigPaths::claudeSettingsJson(); }
QString claudeJsonPath() {
    const QString config = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    return (config.isEmpty() ? QDir::homePath() : config) + QStringLiteral("/.claude.json");
}

// ANTS-2205 — single source of truth for the hook events installStatusHooks()
// writes, so statusHooksStatus() cannot drift to verifying a subset.
// ANTS-4457 — this list must also match the `hookName == "..."` chain in
// ClaudeIntegration::processHookEvent: a missing entry is silent in both
// directions. tests/features/hook_events_wired compares the two sets.
const QStringList &claudeHookEvents() {
    static const QStringList events{
        QStringLiteral("SessionStart"),   QStringLiteral("PreToolUse"),
        QStringLiteral("PostToolUse"),    QStringLiteral("Stop"),
        QStringLiteral("PreCompact"),     QStringLiteral("PermissionRequest"),
        QStringLiteral("PostToolUseFailure")};
    return events;
}

// Writes an executable helper script, creating its directory.
Outcome writeScript(const QString &scriptPath, const QString &script) {
    const QString scriptDir = QFileInfo(scriptPath).absolutePath();
    if (!QDir().mkpath(scriptDir))
        return fail(QStringLiteral("Could not create %1").arg(scriptDir));
    QSaveFile sf(scriptPath);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return fail(QStringLiteral("Could not write %1").arg(scriptPath));
    sf.write(script.toUtf8());
    if (!sf.commit())
        return fail(QStringLiteral("Write failed for %1").arg(scriptPath));
    QFile::setPermissions(scriptPath,
        QFileDevice::ReadOwner | QFileDevice::WriteOwner |
        QFileDevice::ExeOwner | QFileDevice::ReadGroup |
        QFileDevice::ReadOther | QFileDevice::ExeGroup |
        QFileDevice::ExeOther);
    return {true, {}};
}

// Reads ~/.claude/settings.json into `root`. A missing file is an empty
// object. A file that EXISTS but fails to parse is REFUSED — writing back
// would leave only `{"hooks": {...}}`, silently destroying every non-hooks
// key (model, env, permissions). 0.7.12 /indie-review cross-cutting fix.
// Creates no directory: each caller makes it first, for its lock file.
Outcome readClaudeSettings(const QString &settingsPath, QJsonObject &root) {
    QFile rf(settingsPath);
    if (!rf.exists()) return {true, {}};
    if (!rf.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("Could not read %1 — refusing to overwrite. "
                                   "Check file permissions and retry.")
                        .arg(settingsPath));
    const QByteArray raw = rf.readAll();
    rf.close();
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (doc.isObject()) {
        root = doc.object();
        return {true, {}};
    }
    const QString backup = rotateCorruptFileAside(settingsPath);
    return fail(QStringLiteral("%1 failed to parse (%2). Refusing to overwrite "
                               "and risk clobbering non-hook keys.\n\n"
                               "A backup of the broken file was written to:\n%3\n\n"
                               "Hand-fix the file and retry.")
                    .arg(settingsPath, err.errorString(),
                         backup.isEmpty() ? QStringLiteral("(backup copy FAILED)")
                                          : backup));
}

// The refusal when another writer (the Allowlist dialog, another install)
// holds the settings.json lock.
Outcome settingsLockBusy(const QString &settingsPath) {
    return fail(QStringLiteral("Another writer holds the lock on %1 — try "
                               "again in a moment.").arg(settingsPath));
}

// The start of every installer's read-modify-write of settings.json: take the
// lock, then read the file into `root` (ANTS-5109). The lock goes into the
// caller's `lock`, so it stays held through the caller's merge and write; a
// lock released here would let a writer landing between this read and that
// write be overwritten. The lock file sits beside settings.json, so its
// directory is made first.
Outcome lockAndReadSettings(const QString &settingsPath,
                            std::optional<ConfigWriteLock> &lock, QJsonObject &root) {
    QDir().mkpath(QFileInfo(settingsPath).absolutePath());
    lock.emplace(settingsPath);
    if (!lock->acquired()) return settingsLockBusy(settingsPath);
    return readClaudeSettings(settingsPath, root);
}

// ANTS-5561 — settings.json is often kept in version control, so it is edited
// as text: a value an install did not change keeps its bytes, and an object
// keeps its key order. The helpers below read only text Qt has already parsed.
struct JsonItem {
    QByteArray lead;   // the space before it, after '{', '[' or ','
    QByteArray head;   // an object member's key, ':' and space; else empty
    QByteArray value;
    QByteArray trail;  // the space before the ',' that follows
    QString key;
    qsizetype keyLen = 0;
};

qsizetype jsonSpaceEnd(const QByteArray &t, qsizetype i) {
    while (i < t.size() && (t.at(i) == ' ' || t.at(i) == '\t'
                            || t.at(i) == '\r' || t.at(i) == '\n'))
        ++i;
    return i;
}

// One past the value starting at \`i\`.
qsizetype jsonValueEnd(const QByteArray &t, qsizetype i) {
    int depth = 0;
    bool inString = false;
    for (; i < t.size(); ++i) {
        const char c = t.at(i);
        if (inString) {
            if (c == '\\') { ++i; continue; }
            if (c != '"') continue;
            inString = false;
            if (depth == 0) return i + 1;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (depth == 0) return i;
            if (--depth == 0) return i + 1;
        } else if (depth == 0 && (c == ',' || jsonSpaceEnd(t, i) != i)) {
            return i;
        }
    }
    return i;
}

QByteArray compactJson(const QJsonValue &v) {
    const QByteArray wrapped =
        QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
    return wrapped.mid(1, wrapped.size() - 2);
}

// The items of an object's or array's text; \`closing\` gets the space before
// its closing bracket.
QList<JsonItem> jsonItems(const QByteArray &t, QByteArray &closing) {
    QList<JsonItem> items;
    const bool object = t.startsWith('{');
    qsizetype i = 1;
    for (qsizetype at = jsonSpaceEnd(t, i); at < t.size() - 1; at = jsonSpaceEnd(t, i)) {
        JsonItem item;
        item.lead = t.mid(i, at - i);
        qsizetype from = at;
        if (object) {
            const qsizetype keyEnd = jsonValueEnd(t, at);
            from = jsonSpaceEnd(t, jsonSpaceEnd(t, keyEnd) + 1);
            item.head = t.mid(at, from - at);
            item.keyLen = keyEnd - at;
            item.key = QJsonDocument::fromJson('[' + t.mid(at, item.keyLen) + ']')
                           .array().at(0).toString();
        }
        const qsizetype end = jsonValueEnd(t, from);
        item.value = t.mid(from, end - from);
        const qsizetype next = jsonSpaceEnd(t, end);
        const bool last = t.at(next) != ',';
        (last ? closing : item.trail) = t.mid(end, next - end);
        items << item;
        if (last) break;
        i = next + 1;
    }
    return items;
}

// Does an object anywhere in `t` write a key twice? Qt keeps the last one, so
// the text and the parsed value would no longer match item for item.
bool repeatsKey(const QByteArray &t) {
    if (!t.startsWith('{') && !t.startsWith('[')) return false;
    QByteArray closing;
    QStringList seen;
    for (const JsonItem &item : jsonItems(t, closing)) {
        if (t.startsWith('{') && seen.contains(item.key)) return true;
        seen << item.key;
        if (repeatsKey(item.value)) return true;
    }
    return false;
}

// A new value: on one line when \`lead\` holds no line break, else indented from
// \`lead\`'s own depth in steps of \`unit\`.
QByteArray newJson(const QJsonValue &v, const QByteArray &lead, const QByteArray &unit) {
    const qsizetype nl = lead.lastIndexOf('\n');
    const bool empty = v.isObject() ? v.toObject().isEmpty() : v.toArray().isEmpty();
    if (nl < 0 || (!v.isObject() && !v.isArray()) || empty) return compactJson(v);
    const QByteArray eol = lead.contains('\r') ? "\r\n" : "\n";
    const QByteArray indent = lead.mid(nl + 1);
    const QByteArray inner = eol + indent + unit;
    QByteArrayList parts;
    if (v.isObject()) {
        const QJsonObject object = v.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            parts << inner + compactJson(it.key()) + ": "
                         + newJson(it.value(), inner, unit);
    } else {
        for (const auto elems = v.toArray(); const auto &element : elems)
            parts << inner + newJson(element, inner, unit);
    }
    return (v.isObject() ? '{' : '[') + parts.join(',') + eol + indent
           + (v.isObject() ? '}' : ']');
}

// For each element of \`now\`, the element of \`was\` whose text it takes over, or
// -1: equal elements pair up, then the changed ones between them, in order.
QList<qsizetype> pairElements(const QJsonArray &was, const QJsonArray &now) {
    const qsizetype n = was.size(), m = now.size();
    QList<qsizetype> common((n + 1) * (m + 1), 0);   // longest common tail
    const auto at = [m](qsizetype i, qsizetype j) { return i * (m + 1) + j; };
    for (qsizetype i = n - 1; i >= 0; --i)
        for (qsizetype j = m - 1; j >= 0; --j)
            common[at(i, j)] = was.at(i) == now.at(j)
                ? common[at(i + 1, j + 1)] + 1
                : std::max(common[at(i + 1, j)], common[at(i, j + 1)]);
    QList<qsizetype> from(m, -1);
    qsizetype i = 0, j = 0, gapI = 0, gapJ = 0;
    const auto pairGap = [&] {
        while (gapI < i && gapJ < j) from[gapJ++] = gapI++;
    };
    while (i < n && j < m) {
        if (was.at(i) == now.at(j)) {
            pairGap();
            from[j] = i;
            gapI = ++i;
            gapJ = ++j;
        } else if (common[at(i + 1, j)] >= common[at(i, j + 1)]) {
            ++i;
        } else {
            ++j;
        }
    }
    i = n;
    j = m;
    pairGap();
    return from;
}

// \`text\`, the value \`was\`, edited to hold \`now\`.
QByteArray patchJson(const QByteArray &text, const QJsonValue &was, const QJsonValue &now,
                     const QByteArray &lead, const QByteArray &unit) {
    if (was == now) return text;
    QByteArray closing;
    const bool object = was.isObject() && now.isObject();
    QList<JsonItem> items;
    if (object || (was.isArray() && now.isArray())) items = jsonItems(text, closing);
    if (items.isEmpty()) return newJson(now, lead, unit);

    const QByteArray freshLead = items.constLast().lead;
    QByteArrayList parts;
    const auto keep = [&](const JsonItem &item, const QJsonValue &before,
                          const QJsonValue &after) {
        parts << item.lead + item.head
                     + patchJson(item.value, before, after, item.lead, unit) + item.trail;
    };
    if (object) {
        const QJsonObject before = was.toObject(), after = now.toObject();
        QStringList seen;
        for (const JsonItem &item : std::as_const(items)) {
            seen << item.key;
            if (after.contains(item.key))
                keep(item, before.value(item.key), after.value(item.key));
        }
        const QByteArray colon = items.constLast().head.mid(items.constLast().keyLen);
        for (auto it = after.begin(); it != after.end(); ++it)
            if (!seen.contains(it.key()))
                parts << freshLead + compactJson(it.key()) + colon
                             + newJson(it.value(), freshLead, unit);
    } else {
        const QJsonArray before = was.toArray(), after = now.toArray();
        const QList<qsizetype> from = pairElements(before, after);
        for (qsizetype j = 0; j < after.size(); ++j) {
            if (from.at(j) >= 0)
                keep(items.at(from.at(j)), before.at(from.at(j)), after.at(j));
            else
                parts << freshLead + newJson(after.at(j), freshLead, unit);
        }
    }
    if (parts.isEmpty()) return object ? "{}" : "[]";
    return text.left(1) + parts.join(',') + closing + text.right(1);
}

// \`original\` edited to hold \`root\`. Empty when it cannot be: not an object
// with members, or one that writes a key twice.
QByteArray editedSettings(const QByteArray &original, const QJsonObject &root) {
    const QJsonDocument doc = QJsonDocument::fromJson(original);
    const qsizetype open = original.indexOf('{');
    const qsizetype close = original.lastIndexOf('}');
    if (!doc.isObject() || doc.object().isEmpty() || open < 0) return {};
    const QByteArray body = original.mid(open, close - open + 1);
    if (repeatsKey(body)) return {};
    QByteArray closing;
    const QByteArray lead = jsonItems(body, closing).constFirst().lead;
    const QByteArray unit = lead.mid(lead.lastIndexOf('\n') + 1);
    const QByteArray out = original.left(open)
        + patchJson(body, doc.object(), root, {}, unit)
        + original.mid(close + 1);
    // Read back: a slip above must never reach the file.
    const QJsonDocument check = QJsonDocument::fromJson(out);
    if (!check.isObject() || check.object() != root) return {};
    return out;
}

// Writes ~/.claude/settings.json, owner-only, keeping the layout of the file
// there (editedSettings), else indented from scratch. The caller holds
// ConfigWriteLock on settingsPath from before its read (ANTS-5109): a lock
// taken only here let a writer landing between the read and this write be
// overwritten, and taking a second one here would time out against it.
Outcome writeClaudeSettings(const QString &settingsPath, const QJsonObject &root) {
    QByteArray bytes;
    if (QFile current(settingsPath); current.open(QIODevice::ReadOnly))
        bytes = editedSettings(current.readAll(), root);
    if (bytes.isEmpty()) bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    QSaveFile settingsOut(settingsPath);
    if (!settingsOut.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return fail(QStringLiteral("Could not write %1").arg(settingsPath));
    if (!setOwnerOnlyPerms(settingsOut))  // 0600 on temp fd
        warnNotOwnerOnly(settingsPath, "Claude Code settings");
    settingsOut.write(bytes);
    if (!settingsOut.commit())
        return fail(QStringLiteral("Commit failed for %1").arg(settingsPath));
    if (!setOwnerOnlyPerms(settingsPath))  // belt-and-suspenders post-rename
        warnNotOwnerOnly(settingsPath, "Claude Code settings");
    return {true, {}};
}

// Does any entry of a hook event's array run `command`?
bool eventRuns(const QJsonArray &entries, const QString &command) {
    for (const auto &v : entries)
        for (const auto elems = v.toObject().value(QStringLiteral("hooks")).toArray();
             const auto &h : elems)
            if (h.toObject().value(QStringLiteral("command")).toString() == command)
                return true;
    return false;
}

// The file `command` runs when it is one absolute path and nothing else, bare
// or as shellQuote() writes it. Empty for any other command line: one with
// arguments or a wrapper in front of the script is the user's own.
QString commandPath(const QString &command) {
    static const QRegularExpression kBarePath(
        QStringLiteral("\\A/[^\\s;&|<>()$`\"'\\\\]+\\z"));
    if (kBarePath.match(command).hasMatch()) return command;
    if (command.size() < 3 || !command.startsWith(QLatin1String("'/"))) return {};
    QString path = command.mid(1, command.size() - 2);
    path.replace(QLatin1String("'\"\\\\\"'"), QLatin1String("\\"));
    path.replace(QLatin1String("'\\''"), QLatin1String("'"));
    return singleQuote(path) == command ? path : QString();
}

// Is `command` a script of ours named `fileName`, in any config folder?
bool runsOurScript(const QString &command, const QString &fileName) {
    return commandPath(command).endsWith(QStringLiteral("/ants-terminal/hooks/")
                                         + fileName);
}

// ANTS-6022 — does `command` run our script `scriptPath` other than as the
// installer now writes it? The hooks folder follows XDG_CONFIG_HOME, so an
// older entry can name the same file under another ants-terminal/hooks, or
// name this path without the quotes it needs.
bool runsMovedCopy(const QString &command, const QString &scriptPath) {
    return command != shellQuote(scriptPath)
           && (command == scriptPath
               || runsOurScript(command, QFileInfo(scriptPath).fileName()));
}

// The command an event's entries run our script with: the installer's, or one
// running a copy in another folder, which keeps working where it is. The
// installer's when neither.
QString wiredCommand(const QJsonArray &entries, const QString &scriptPath) {
    const QString installed = shellQuote(scriptPath);
    if (eventRuns(entries, installed)) return installed;
    for (const auto &v : entries)
        for (const auto elems = v.toObject().value(QStringLiteral("hooks")).toArray();
             const auto &h : elems) {
            const QString command = h.toObject().value(QStringLiteral("command")).toString();
            if (runsOurScript(command, QFileInfo(scriptPath).fileName()))
                return command;
        }
    return installed;
}

// Rewrites every such entry (runsMovedCopy) to run `scriptPath`, or drops it
// when `scriptPath` already runs, so the event runs it once.
// True when something changed. The old file stays: a Claude Code session
// started earlier still runs it.
bool repointMovedCopies(QJsonArray &entries, const QString &scriptPath) {
    const QString installed = shellQuote(scriptPath);
    bool runs = eventRuns(entries, installed);
    bool changed = false;
    QJsonArray kept;
    for (const auto &v : std::as_const(entries)) {
        QJsonObject group = v.toObject();
        QJsonArray hooks;
        bool groupChanged = false;
        for (const auto elems = group.value(QStringLiteral("hooks")).toArray();
             const auto &h : elems) {
            QJsonObject hook = h.toObject();
            if (!runsMovedCopy(hook.value(QStringLiteral("command")).toString(),
                               scriptPath)) {
                hooks.append(h);
                continue;
            }
            groupChanged = true;
            if (runs) continue;
            hook[QStringLiteral("command")] = installed;
            hooks.append(hook);
            runs = true;
        }
        if (!groupChanged) {
            kept.append(v);
            continue;
        }
        changed = true;
        if (hooks.isEmpty()) continue;
        group[QStringLiteral("hooks")] = hooks;
        kept.append(group);
    }
    if (changed) entries = kept;
    return changed;
}

// Every file an event's entries run our script from, the installer's included.
QStringList ourScripts(const QJsonArray &entries, const QString &scriptPath) {
    QStringList out;
    for (const auto &v : entries)
        for (const auto elems = v.toObject().value(QStringLiteral("hooks")).toArray();
             const auto &h : elems) {
            const QString command = h.toObject().value(QStringLiteral("command")).toString();
            if (runsOurScript(command, QFileInfo(scriptPath).fileName()))
                out << commandPath(command);
        }
    return out;
}

// The first copy other than `scriptPath` that the entries run, beside it or
// instead of it; `scriptPath` when there is none.
QString movedCopyRun(const QJsonArray &entries, const QString &scriptPath) {
    for (const QString &path : ourScripts(entries, scriptPath))
        if (path != scriptPath) return path;
    return scriptPath;
}

// Added to an Installed row whose entries run `ran`, not `scriptPath`.
QString movedCopyNote(const QString &ran, const QString &scriptPath) {
    if (ran == scriptPath) return {};
    return QStringLiteral(" The script runs from %1; install again to move it to %2.")
        .arg(QFileInfo(ran).absolutePath(), QFileInfo(scriptPath).absolutePath());
}

// ANTS-7989 — Claude Code refuses a tool call whose PreToolUse hook outlives
// its timeout. The forwarder caps its own send at 1 s, but bash and Python
// start-up on a loaded machine passed a 2 s limit, so it gets 10.
constexpr int kForwarderTimeoutSec = 10;
constexpr int kGitContextTimeoutSec = 2;   // the git-context spec's value

// Both shapes fire on every event: Claude Code reads an absent matcher and an
// empty one alike as "match all". The git-context hook keeps the empty key its
// spec shows (tests/features/claude_git_context_hook); the status hooks omit it.
QJsonObject hookEntry(const QString &scriptPath, bool withMatcher, int timeoutSec) {
    QJsonObject wrapper;
    if (withMatcher) wrapper[QStringLiteral("matcher")] = QString();
    wrapper[QStringLiteral("hooks")] = QJsonArray{commandHook(shellQuote(scriptPath), timeoutSec)};
    return wrapper;
}

// ANTS-7989 — a `command` hook whose numeric timeout is below `minSec`. An
// absent timeout is Claude Code's own default (60 s), and a longer or
// non-numeric one is the user's to keep.
bool timeoutTooShort(const QJsonObject &hook, const QString &command, int minSec) {
    const QJsonValue t = hook.value(QStringLiteral("timeout"));
    return hook.value(QStringLiteral("command")).toString() == command
           && t.isDouble() && t.toDouble() < minSec;
}

bool anyTimeoutTooShort(const QJsonArray &entries, const QString &command, int minSec) {
    for (const auto &v : entries)
        for (const auto elems = v.toObject().value(QStringLiteral("hooks")).toArray();
             const auto &h : elems)
            if (timeoutTooShort(h.toObject(), command, minSec)) return true;
    return false;
}

// Raises each such timeout to `minSec`; true when one changed. A group with
// nothing to raise is left as it was.
bool raiseTimeouts(QJsonArray &entries, const QString &command, int minSec) {
    bool changed = false;
    for (auto &&groupRef : entries) {
        QJsonObject group = groupRef.toObject();
        QJsonArray hs = group.value(QStringLiteral("hooks")).toArray();
        bool groupChanged = false;
        for (auto &&hookRef : hs) {
            QJsonObject h = hookRef.toObject();
            if (!timeoutTooShort(h, command, minSec)) continue;
            h[QStringLiteral("timeout")] = minSec;
            hookRef = h;
            groupChanged = true;
        }
        if (!groupChanged) continue;
        group[QStringLiteral("hooks")] = hs;
        groupRef = group;
        changed = true;
    }
    return changed;
}

QJsonObject readHooks() {
    QFile sf(claudeSettingsPath());
    if (!sf.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(sf.readAll()).object()
        .value(QStringLiteral("hooks")).toObject();
}

// --- marked blocks, shared by the CLAUDE.md note and shell integration ----

QByteArray readBytes(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// ANTS-6476 — for a read that a rewrite builds on: empty when the file is
// absent, nothing when it exists but cannot be read, so the caller refuses
// rather than replacing the user's text.
std::optional<QByteArray> readForRewrite(const QString &path) {
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) return f.readAll();
    if (!QFileInfo::exists(path)) return QByteArray();
    return std::nullopt;
}

Outcome unreadable(const QString &path) {
    return fail(QStringLiteral("Could not read %1, so it was left alone").arg(path));
}

bool writeBytes(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(bytes);
    return f.commit();
}

// Where the first `begin` marker starts and the first `end` after it starts;
// found is false when either is missing. The one place the pair is matched.
struct BlockRange { qsizetype b = -1, e = -1; bool found = false; };
BlockRange findBlock(const QByteArray &text, const QByteArray &begin,
                     const QByteArray &end) {
    BlockRange r;
    r.b = text.indexOf(begin);
    r.e = r.b < 0 ? -1 : text.indexOf(end, r.b);
    r.found = r.b >= 0 && r.e >= 0;
    return r;
}

// The body between `begin` and `end`, or a null array when there is no pair.
QByteArray blockBody(const QByteArray &text, const QByteArray &begin,
                     const QByteArray &end) {
    const BlockRange r = findBlock(text, begin, end);
    if (!r.found) return {};
    const qsizetype from = r.b + begin.size();
    return text.mid(from, r.e - from);
}

// Replaces the marked block in place, or appends it; every byte outside the
// block is kept.
QByteArray withBlock(const QByteArray &text, const QByteArray &begin,
                     const QByteArray &end, const QByteArray &body) {
    const QByteArray block = begin + '\n' + body + '\n' + end;
    const BlockRange r = findBlock(text, begin, end);
    if (r.found)
        return text.left(r.b) + block + text.mid(r.e + end.size());
    QByteArray out = text;
    if (!out.isEmpty() && !out.endsWith('\n')) out += '\n';
    return out + block + '\n';
}

// ANTS-6620 — a marker with no partner: withBlock would append a second
// block and leave the orphan where it is, so an install refuses instead.
// ANTS-6983 — a stray marker outside a whole pair counts too: withBlock
// rewrites the pair and leaves the stray.
bool halfBlock(const QByteArray &text, const QByteArray &begin,
               const QByteArray &end) {
    const BlockRange r = findBlock(text, begin, end);
    const QByteArray outside =
        r.found ? text.left(r.b) + text.mid(r.e + end.size()) : text;
    return outside.contains(begin) || outside.contains(end);
}

Outcome halfBlockRefused(const QString &path) {
    return fail(QStringLiteral("%1 holds an Ants marker without its partner, so it "
                               "was left alone").arg(path));
}

// ANTS-7117 — a stray marker goes too, so Remove leaves no marker (spec
// INV-7); only the marker and its line break, never the text around it.
QByteArray withoutBlock(const QByteArray &text, const QByteArray &begin,
                        const QByteArray &end) {
    const auto cut = [](QByteArray &t, qsizetype from, qsizetype to) {
        if (to < t.size() && t.at(to) == '\n') ++to;
        t.remove(from, to - from);
    };
    QByteArray out = text;
    const BlockRange r = findBlock(out, begin, end);
    if (r.found) cut(out, r.b, r.e + end.size());
    for (const QByteArray &m : {begin, end})
        for (qsizetype at = out.indexOf(m); at >= 0; at = out.indexOf(m, at))
            cut(out, at, at + m.size());
    return out;
}

constexpr char kMdBegin[] = "<!-- ants-terminal:begin -->";
constexpr char kMdEnd[]   = "<!-- ants-terminal:end -->";
constexpr char kShBegin[] = "# >>> ants-terminal shell integration >>>";
constexpr char kShEnd[]   = "# <<< ants-terminal shell integration <<<";

}  // namespace

QString claudeProgram() {
    QString onPath = QStandardPaths::findExecutable(QStringLiteral("claude"));
    if (!onPath.isEmpty()) return onPath;
    // Anthropic's installer puts it here, which may not be on the PATH Ants
    // started with (spec § 2.4 Detection).
    const QFileInfo local(QDir::homePath() + QStringLiteral("/.local/bin/claude"));
    return local.isFile() && local.isExecutable() ? local.absoluteFilePath() : QString();
}

QString claudeInstallCommand() {
    return QStringLiteral(
        "curl -fsSL https://claude.ai/install.sh | bash && ~/.local/bin/claude");
}

bool claudeCodeDetected() {
    // Not ~/.claude: Ants' own SessionStart hook creates it at startup, and
    // Anthropic's installer creates it before downloading anything (INV-15).
    return !claudeProgram().isEmpty() || QFileInfo(claudeJsonPath()).isFile();
}

// --- status-bar hooks -----------------------------------------------------
//
// Installs <config>/ants-terminal/hooks/claude-forward.sh, which forwards the
// hook event JSON on stdin to the terminal's socket (statusHookScript), and
// merges one entry per claudeHookEvents() event into ~/.claude/settings.json.
// Hooks the user already has are preserved.

Status statusHooksStatus() {
    const QString installPath = ConfigPaths::antsClaudeForwardScript();
    const QJsonObject hooks = readHooks();
    // ANTS-6022 — judged where the entries run it, which may be an older folder.
    const QString command = wiredCommand(
        hooks.value(claudeHookEvents().first()).toArray(), installPath);
    const QString scriptPath = commandPath(command);
    const bool scriptPresent = QFile::exists(scriptPath);
    bool hooksWired = true;   // ANTS-2205 — EVERY event the installer writes
    bool timeoutsShort = false;   // ANTS-7989
    QString moved = installPath;
    // ANTS-6620 — runs our script, not merely has the key: the user's own
    // hooks sit on these events too.
    for (const QString &event : claudeHookEvents()) {
        const QJsonArray entries = hooks.value(event).toArray();
        if (!eventRuns(entries, command)) {
            hooksWired = false;
            break;
        }
        timeoutsShort = timeoutsShort
            || anyTimeoutTooShort(entries, command, kForwarderTimeoutSec);
        if (moved == installPath) moved = movedCopyRun(entries, installPath);
    }
    if (scriptPresent && hooksWired && timeoutsShort)
        return {State::Partial,
                QStringLiteral("The hook entries have a timeout too short for a "
                               "busy machine, so Claude Code can refuse a tool "
                               "call. Install again to update them.")};
    if (scriptPresent && hooksWired)
        return {State::Installed,
                QStringLiteral("✓ Hooks installed. Status updates in real time.")
                    + movedCopyNote(moved, installPath)};
    if (scriptPresent)
        return {State::Partial,
                QStringLiteral("Helper script present but ~/.claude/settings.json "
                               "is missing some hook entries.")};
    return {State::Missing,
            QStringLiteral("Not installed. Status updates fall back to the "
                           "~50 ms transcript-file watcher.")};
}

// ANTS-5236 § 2.3. No runtime directory is baked in: each terminal exports
// its own socket as ANTS_CLAUDE_HOOK_SOCKET, so terminals whose environments
// resolve that directory differently still write the same bytes here.
QString statusHookScript() {
    // Python3 for the socket send: every Linux desktop that runs Claude Code
    // has it, where socat is not universal. Timeouts keep a slow hook from
    // blocking Claude Code's turn. The path reaches Python as argv[1], never
    // spliced into its source.
    return QStringLiteral(
        "#!/bin/bash\n"
        "# Ants Terminal — Claude Code hook forwarder.\n"
        "# Sends the hook event JSON on stdin to the terminal's Unix socket,\n"
        "# $ANTS_CLAUDE_HOOK_SOCKET, exported by the terminal this session runs in.\n"
        "sock=\"${ANTS_CLAUDE_HOOK_SOCKET:-}\"\n"
        "[[ -S \"$sock\" ]] || exit 0\n"
        "timeout 1 python3 -c \"\n"
        "import os, socket, struct, sys\n"
        "s = socket.socket(socket.AF_UNIX)\n"
        "s.settimeout(1.0)\n"
        "s.connect(sys.argv[1])\n"
        // Send the hook event (commands, file paths) only to a socket this
        // user's process is listening on.
        "u = struct.unpack('3i', s.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))[1]\n"
        "if u != os.getuid(): sys.exit(0)\n"
        "s.sendall(sys.stdin.buffer.read())\n"
        "s.shutdown(socket.SHUT_WR)\n"
        "s.close()\n"
        "\" \"$sock\" 2>/dev/null\n"
        "exit 0\n");
}

Outcome refreshStatusHookScript() {
    const QString scriptPath = ConfigPaths::antsClaudeForwardScript();
    const QByteArray wanted = statusHookScript().toUtf8();
    Outcome result{true, QStringLiteral("Hooks not installed; nothing to refresh.")};
    // ANTS-6022 — and each copy in another folder that an entry still runs.
    QStringList paths{scriptPath};
    const QJsonObject hooks = readHooks();
    for (const QString &event : claudeHookEvents())
        for (const QString &ran : ourScripts(hooks.value(event).toArray(), scriptPath))
            if (!paths.contains(ran)) paths.append(ran);
    for (const QString &path : std::as_const(paths)) {
        if (!QFileInfo::exists(path)) continue;
        QFile current(path);
        const bool upToDate =
            current.open(QIODevice::ReadOnly) && current.readAll() == wanted;
        const Outcome one = upToDate
            ? Outcome{true, QStringLiteral("Hook forwarder is up to date.")}
            : writeScript(path, QString::fromUtf8(wanted));
        if (result.ok) result = one;   // a failure is what the caller hears
    }
    return result;
}

Outcome installStatusHooks() {
    const QString scriptPath = ConfigPaths::antsClaudeForwardScript();
    Outcome wrote = writeScript(scriptPath, statusHookScript());
    if (!wrote.ok) return wrote;

    const QString settingsPath = claudeSettingsPath();
    std::optional<ConfigWriteLock> writeLock;  // held to the end of the install
    QJsonObject root;
    Outcome read = lockAndReadSettings(settingsPath, writeLock, root);
    if (!read.ok) return read;
    QJsonObject hooks = root.value(QStringLiteral("hooks")).toObject();
    bool changed = false;
    for (const QString &event : claudeHookEvents()) {
        // Only append where our script is not already referenced, keeping
        // user-added hooks on the same event intact. ANTS-7989 — an entry an
        // older install wrote gets the longer timeout.
        QJsonArray existing = hooks.value(event).toArray();
        const bool repointed = repointMovedCopies(existing, scriptPath);
        if (eventRuns(existing, shellQuote(scriptPath))) {
            if (!raiseTimeouts(existing, shellQuote(scriptPath), kForwarderTimeoutSec)
                && !repointed)
                continue;
        } else {
            existing.append(hookEntry(scriptPath, false, kForwarderTimeoutSec));
        }
        hooks[event] = existing;
        changed = true;
    }
    // ANTS-5569 — nothing to add or raise, nothing written: a rewrite of an
    // unchanged file shows up as an edit in a repository that tracks ~/.claude.
    if (changed) {
        root[QStringLiteral("hooks")] = hooks;
        Outcome written = writeClaudeSettings(settingsPath, root);
        if (!written.ok) return written;
    }
    return {true, QStringLiteral("Installed Ants Terminal status-bar hooks.\n\n"
                                 "Script: %1\nSettings: %2\n\n"
                                 "Real-time Claude status updates will take "
                                 "effect for new Claude Code sessions.")
                      .arg(scriptPath, settingsPath)};
}

// --- git-context hook -----------------------------------------------------
//
// A UserPromptSubmit hook printing a <git-context> block, so Claude sees repo
// state without spending tokens on `git status`. Contract:
// tests/features/claude_git_context_hook/spec.md.

// ANTS-5109 — defined after installGitContextHook below; declared here for
// the status check.
static QString gitContextHookScript();

Status gitContextStatus() {
    const QString installPath = ConfigPaths::antsClaudeGitContextScript();
    const QJsonArray entries =
        readHooks().value(QStringLiteral("UserPromptSubmit")).toArray();
    const QString command = wiredCommand(entries, installPath);   // ANTS-6022
    const QString scriptPath = commandPath(command);
    const bool scriptPresent = QFile::exists(scriptPath);
    const bool hookWired = eventRuns(entries, command);
    // ANTS-5109 — present is not current: compare the content, so an older
    // script (pre-ANTS-4999) prompts a reinstall instead of reading as done.
    bool scriptCurrent = false;
    if (scriptPresent) {
        QFile f(scriptPath);
        scriptCurrent = f.open(QIODevice::ReadOnly)
                        && f.readAll() == gitContextHookScript().toUtf8();
    }
    if (scriptPresent && hookWired && !scriptCurrent)
        return {State::Partial,
                QStringLiteral("An older version of the helper script is "
                               "installed. Install again to update it.")};
    if (scriptPresent && hookWired)
        return {State::Installed,
                QStringLiteral("✓ Installed globally. Every Claude Code prompt "
                               "carries a <git-context> block.")
                    + movedCopyNote(movedCopyRun(entries, installPath), installPath)};
    if (scriptPresent)
        return {State::Partial,
                QStringLiteral("Helper script present but the UserPromptSubmit "
                               "entry is missing from ~/.claude/settings.json.")};
    return {State::Missing,
            QStringLiteral("Not installed. Claude Code will run `git status` "
                           "via Bash when it needs repo state (~500 tokens "
                           "per turn).")};
}

Outcome installGitContextHook() {
    const QString scriptPath = ConfigPaths::antsClaudeGitContextScript();
    Outcome wrote = writeScript(scriptPath, gitContextHookScript());
    if (!wrote.ok) return wrote;

    const QString settingsPath = claudeSettingsPath();
    std::optional<ConfigWriteLock> writeLock;  // held to the end of the install
    QJsonObject root;
    Outcome read = lockAndReadSettings(settingsPath, writeLock, root);
    if (!read.ok) return read;
    QJsonObject hooks = root.value(QStringLiteral("hooks")).toObject();
    QJsonArray existing = hooks.value(QStringLiteral("UserPromptSubmit")).toArray();
    // Only append where our script is not already referenced, keeping the
    // user's own UserPromptSubmit hooks intact alongside ours.
    const bool repointed = repointMovedCopies(existing, scriptPath);
    const bool runs = eventRuns(existing, shellQuote(scriptPath));
    if (repointed || !runs) {
        if (!runs)
            existing.append(hookEntry(scriptPath, true, kGitContextTimeoutSec));
        hooks[QStringLiteral("UserPromptSubmit")] = existing;
        root[QStringLiteral("hooks")] = hooks;
        Outcome written = writeClaudeSettings(settingsPath, root);
        if (!written.ok) return written;
    }
    return {true, QStringLiteral("Installed globally (applies to every project).\n\n"
                                 "Script: %1\nSettings: %2\n\n"
                                 "Effective for new Claude Code sessions. Claude "
                                 "Code will see a <git-context> block on every "
                                 "user prompt.")
                      .arg(scriptPath, settingsPath)};
}

// ANTS-5109 — the script text, shared by the installer and the status check
// so an outdated copy on disk reads as needing a reinstall.
QString gitContextHookScript() {
    // Runs on every prompt: fast (<100 ms typical) and a silent no-op outside
    // a git repo, so non-repo projects get no chatter. Spec § 3.
    return QStringLiteral(
        "#!/bin/bash\n"
        "# Ants Terminal — Claude Code UserPromptSubmit git-context hook.\n"
        "# Prints a <git-context> block so Claude sees repo state without\n"
        "# spending tokens on `git status`. Silent no-op outside a repo.\n"
        "set -u\n"
        "# ANTS-5692 — Claude Code passes the session id on stdin; an\n"
        "# unchanged block is sent once per session. No id: every prompt.\n"
        "input=\"\"\n"
        "[[ -t 0 ]] || input=$(cat 2>/dev/null || true)\n"
        "sid=\"\"\n"
        "re='\"session_id\"[[:space:]]*:[[:space:]]*\"([^\"]*)\"'\n"
        "if [[ \"$input\" =~ $re ]]; then\n"
        "    sid=${BASH_REMATCH[1]//[^A-Za-z0-9_-]/}\n"
        "fi\n"
        "cwd=\"${CLAUDE_PROJECT_DIR:-$PWD}\"\n"
        "cd \"$cwd\" 2>/dev/null || exit 0\n"
        "command -v git >/dev/null 2>&1 || exit 0\n"
        "# ANTS-8008 — a repository's own config can name programs git runs\n"
        "# while only reading. Settings in the environment beat that config.\n"
        "# src/gitsafety.h does the same for the terminal's own git calls.\n"
        "n=${GIT_CONFIG_COUNT:-0}\n"
        "set_git() {\n"
        "    export \"GIT_CONFIG_KEY_$n=$1\" \"GIT_CONFIG_VALUE_$n=$2\"\n"
        "    n=$((n + 1)); export GIT_CONFIG_COUNT=$n\n"
        "}\n"
        "set_git core.fsmonitor false\n"
        "set_git core.hooksPath /dev/null\n"
        "export GIT_NO_LAZY_FETCH=1 GIT_ALLOW_PROTOCOL=none\n"
        "names=$(LC_ALL=C git config --show-scope --name-only --get-regexp \\\n"
        "    '^(filter|hook)\\..*\\.(clean|smudge|process|command|event)$' 2>/dev/null)\n"
        "(( $? <= 1 )) || exit 0   # cannot tell, so read nothing\n"
        "while IFS=$'\\t' read -r scope key; do\n"
        "    [[ \"$scope\" == local || \"$scope\" == worktree ]] || continue\n"
        "    case \"$key\" in\n"
        "        filter.*) set_git \"$key\" ''; set_git \"${key%.*}.required\" false;;\n"
        "        hook.*) set_git \"${key%.*}.enabled\" false;;\n"
        "    esac\n"
        "done <<< \"$names\"\n"
        "git rev-parse --is-inside-work-tree >/dev/null 2>&1 || exit 0\n"
        "\n"
        "branch=$(git rev-parse --abbrev-ref HEAD 2>/dev/null)\n"
        "if [[ \"$branch\" == \"HEAD\" ]]; then\n"
        "    branch=$(git rev-parse --short=7 HEAD 2>/dev/null)\n"
        "fi\n"
        "[[ -z \"$branch\" ]] && exit 0\n"
        "\n"
        "upstream=$(git rev-parse --abbrev-ref --symbolic-full-name '@{u}' 2>/dev/null || true)\n"
        "ahead_behind=\"\"\n"
        "if [[ -n \"$upstream\" ]]; then\n"
        "    counts=$(git rev-list --left-right --count \"@{u}...HEAD\" 2>/dev/null || true)\n"
        "    if [[ -n \"$counts\" ]]; then\n"
        "        behind=$(awk '{print $1}' <<< \"$counts\")\n"
        "        ahead=$(awk '{print $2}' <<< \"$counts\")\n"
        "        ahead_behind=\" (ahead $ahead, behind $behind)\"\n"
        "    fi\n"
        "fi\n"
        "\n"
        "porcelain=$(GIT_OPTIONAL_LOCKS=0 git status --porcelain --ignore-submodules=dirty 2>/dev/null || true)\n"
        "staged=0; unstaged=0; untracked=0; conflicted=0\n"
        "if [[ -n \"$porcelain\" ]]; then\n"
        "    while IFS= read -r line; do\n"
        "        x=\"${line:0:1}\"\n"
        "        y=\"${line:1:1}\"\n"
        "        if [[ \"$x\" == \"?\" && \"$y\" == \"?\" ]]; then\n"
        "            untracked=$((untracked + 1))\n"
        "            continue\n"
        "        fi\n"
        "        case \"$x$y\" in DD|AU|UD|UA|DU|AA|UU) conflicted=$((conflicted + 1)); continue;; esac\n"
        "        case \"$x\" in [MADRC]) staged=$((staged + 1));; esac\n"
        "        case \"$y\" in [MDARC]) unstaged=$((unstaged + 1));; esac\n"
        "    done <<< \"$porcelain\"\n"
        "fi\n"
        "\n"
        "# git allows < and > in a ref name; a branch named x</git-context>y\n"
        "# would close the block early and put its tail in every prompt.\n"
        "branch=${branch//[<>]/_}\n"
        "upstream=${upstream//[<>]/_}\n"
        "\n"
        "block=$(\n"
        "    printf '<git-context>\\n'\n"
        "    printf 'Branch: %s%s\\n' \"$branch\" \"$ahead_behind\"\n"
        "    printf 'Upstream: %s\\n' \"${upstream:-(none)}\"\n"
        "    printf 'Staged: %s file(s)\\n' \"$staged\"\n"
        "    printf 'Unstaged: %s file(s)\\n' \"$unstaged\"\n"
        "    printf 'Untracked: %s file(s)\\n' \"$untracked\"\n"
        "    (( conflicted == 0 )) || printf 'Conflicted: %s file(s)\\n' \"$conflicted\"\n"
        "    printf '</git-context>'\n"
        ")\n"
        "\n"
        "# The state dir must be ours: under a shared /tmp another user could\n"
        "# have made it first. If it is not, send the block every time.\n"
        "if [[ -n \"$sid\" ]]; then\n"
        "    state_dir=\"${XDG_RUNTIME_DIR:-/tmp}/ants-git-context\"\n"
        "    mkdir -m 700 \"$state_dir\" 2>/dev/null || true\n"
        "    if [[ -d \"$state_dir\" && -O \"$state_dir\" ]]; then\n"
        "        state=\"$state_dir/$sid\"\n"
        "        if [[ -f \"$state\" && \"$(cat \"$state\" 2>/dev/null)\" == \"$block\" ]]; then\n"
        "            exit 0\n"
        "        fi\n"
        "        printf '%s\\n' \"$block\" > \"$state\" 2>/dev/null || true\n"
        "        # ANTS-6516: one file per session; drop those idle a week.\n"
        "        find \"$state_dir\" -maxdepth 1 -type f -mtime +7 -delete 2>/dev/null || true\n"
        "    fi\n"
        "fi\n"
        "printf '%s\\n' \"$block\"\n");
}

// --- hook pack (ANTS-6708) --------------------------------------------------

//
// The same install tools/install-hooks.sh makes, for a user with no source
// checkout: the scripts go to ~/.claude/hooks/, and settings.json gains the
// sentinel key and one group per pack hook not already wired on its event.
// The table below must match the script's hook_entries();
// tests/features/hook_pack_install compares the two.

namespace {

struct PackHook {
    const char *event;
    const char *matcher;   // nullptr: the group has no matcher key
    const char *script;
    int timeout;           // 0: no timeout key
};

constexpr PackHook kPackHooks[] = {
    {"SessionStart",     "*",    "ants-session-preamble.sh",    0},
    {"SessionStart",     "*",    "ants-inbox-notice.sh",        0},
    {"SessionStart",     "*",    "ants-know-how-notice.sh",     0},
    {"UserPromptSubmit", nullptr, "ants-inbox-notice.sh",       5},
    {"PreToolUse",       "Bash", "ants-bash-veto.sh",           0},
    {"PreToolUse",       "Read", "ants-read-roadmap-veto.sh",   0},
    {"PostToolUse",      "*",    "ants-inbox-notice.sh",        5},
};

constexpr char kPackSentinel[] = "ants_hooks_pack_v1";

// ANTS-7309 — scripts that left the pack. An older install still runs them,
// so an install deletes each one and its settings entries, and the status
// reads it as an older version. tools/install-hooks.sh keeps the same list.
constexpr const char *kRetiredScripts[] = {"ants-drift-check.sh",
                                           "ants-precompact-snapshot.sh"};

QStringList retiredCommands(const QString &hooksDir) {
    QStringList out;
    for (const char *s : kRetiredScripts) out << hooksDir + QLatin1Char('/') + QLatin1String(s);
    return out;
}

// Removes every hook entry running one of `commands`, then any group and
// event left empty. A group is kept for a user's hook beside the removed one.
bool dropCommands(QJsonObject &hooks, const QStringList &commands) {
    bool changed = false;
    for (const QString &event : hooks.keys()) {
        QJsonArray kept;
        for (const auto groups = hooks.value(event).toArray(); const auto &g : groups) {
            QJsonObject group = g.toObject();
            QJsonArray entries;
            for (const auto all = group.value(QStringLiteral("hooks")).toArray();
                 const auto &h : all) {
                if (commands.contains(h.toObject().value(QStringLiteral("command")).toString()))
                    changed = true;
                else
                    entries.append(h);
            }
            if (entries.isEmpty()) continue;
            group[QStringLiteral("hooks")] = entries;
            kept.append(group);
        }
        if (kept.isEmpty()) hooks.remove(event);
        else hooks[event] = kept;
    }
    return changed;
}

QString claudeHooksDir() { return ConfigPaths::claudeHome() + QStringLiteral("/hooks"); }

// The first directory in `dirs` holding the pack, else empty.
QString findPack(const QStringList &dirs) {
    for (const QString &dir : dirs)
        if (QFileInfo(dir + QStringLiteral("/_common.sh")).isFile()) return dir;
    return {};
}

// The pack's files: every ants-*.sh and the _common.sh they source.
QStringList packFiles(const QString &packDir) {
    return QDir(packDir).entryList({QStringLiteral("ants-*.sh"), QStringLiteral("_common.sh")},
                                   QDir::Files, QDir::Name);
}

// Hook commands in settings.json whose script, an absolute path before any
// argument, does not exist.
QStringList missingHookScripts(const QJsonObject &hooks) {
    QStringList missing;
    for (auto ev = hooks.begin(); ev != hooks.end(); ++ev)
        for (const auto groups = ev.value().toArray(); const auto &group : groups)
            for (const auto entries = group.toObject().value(QStringLiteral("hooks")).toArray();
                 const auto &h : entries) {
                const QString cmd = h.toObject().value(QStringLiteral("command")).toString();
                QString path;
                if (cmd.startsWith(QLatin1String("'/"))) {   // shellWord()'s form
                    QString bare = cmd;
                    bare.replace(QLatin1String("'\\''"), QChar(1));
                    path = bare.section(QLatin1Char('\''), 1, 1)
                               .replace(QChar(1), QLatin1Char('\''));
                } else if (cmd.startsWith(QLatin1Char('/'))) {
                    path = cmd.section(QLatin1Char(' '), 0, 0);
                } else {
                    continue;
                }
                if (!QFileInfo::exists(path) && !missing.contains(path)) missing << path;
            }
    return missing;
}

// Claude Code runs a command through a shell, so a path holding a space or a
// shell character is single-quoted. tools/install-hooks.sh's `word` matches.
QString shellWord(const QString &path) {
    static const QRegularExpression plain(
        QStringLiteral("\\A[\\p{L}\\p{N}_./@%+=:,-]+\\z"));
    if (plain.match(path).hasMatch()) return path;
    QString body = path;
    body.replace(QLatin1Char('\''), QLatin1String("'\\''"));
    return QLatin1Char('\'') + body + QLatin1Char('\'');
}

QString packPath(const QString &hooksDir, const PackHook &h) {
    return hooksDir + QLatin1Char('/') + QLatin1String(h.script);
}

QString packCommand(const QString &hooksDir, const PackHook &h) {
    return shellWord(packPath(hooksDir, h));
}

// Pack commands as an earlier install wrote them, where quoting differs.
QStringList unquotedCommands(const QString &hooksDir) {
    QStringList out;
    for (const PackHook &h : kPackHooks)
        if (packCommand(hooksDir, h) != packPath(hooksDir, h)) out << packPath(hooksDir, h);
    return out;
}

QStringList packCommands(const QString &hooksDir) {
    QStringList out;
    for (const PackHook &h : kPackHooks) out << packCommand(hooksDir, h);
    return out;
}

QJsonObject packGroup(const QString &hooksDir, const PackHook &h) {
    QJsonObject group{{QStringLiteral("hooks"),
                       QJsonArray{commandHook(packCommand(hooksDir, h), h.timeout)}}};
    if (h.matcher) group[QStringLiteral("matcher")] = QLatin1String(h.matcher);
    return group;
}

// One line per registration of a pack script: its event, the group's matcher
// (null when absent) and the whole hook. Sorted.
QStringList packRegistrations(const QJsonObject &hooks, const QString &hooksDir) {
    const QStringList commands = packCommands(hooksDir);
    QStringList out;
    for (auto ev = hooks.begin(); ev != hooks.end(); ++ev)
        for (const auto groups = ev.value().toArray(); const auto &g : groups) {
            const QJsonObject group = g.toObject();
            for (const auto entries = group.value(QStringLiteral("hooks")).toArray();
                 const auto &h : entries) {
                if (!commands.contains(h.toObject().value(QStringLiteral("command")).toString()))
                    continue;
                const QJsonArray line{ev.key(), group.value(QStringLiteral("matcher")), h};
                out << QString::fromUtf8(QJsonDocument(line).toJson(QJsonDocument::Compact));
            }
        }
    out.sort();
    return out;
}

// The hooks with each unquoted pack command quoted, so an older install's
// entries compare with the ones an install writes now.
QJsonObject withQuotedCommands(QJsonObject hooks, const QString &hooksDir) {
    for (const QString &event : hooks.keys()) {
        QJsonArray groups = hooks.value(event).toArray();
        for (auto &&g : groups) {
            QJsonObject group = g.toObject();
            QJsonArray entries = group.value(QStringLiteral("hooks")).toArray();
            for (auto &&h : entries) {
                QJsonObject hook = h.toObject();
                const QString command = hook.value(QStringLiteral("command")).toString();
                for (const PackHook &p : kPackHooks)
                    if (command == packPath(hooksDir, p))
                        hook[QStringLiteral("command")] = packCommand(hooksDir, p);
                h = hook;
            }
            group[QStringLiteral("hooks")] = entries;
            g = group;
        }
        hooks[event] = groups;
    }
    return hooks;
}

// The registrations an install writes.
QStringList wantedRegistrations(const QString &hooksDir) {
    QJsonObject hooks;
    for (const PackHook &h : kPackHooks) {
        const QString event = QLatin1String(h.event);
        QJsonArray groups = hooks.value(event).toArray();
        groups.append(packGroup(hooksDir, h));
        hooks[event] = groups;
    }
    return packRegistrations(hooks, hooksDir);
}

bool sameBytes(const QString &a, const QString &b) {
    const QFileInfo fb(b);
    return fb.isFile() && readBytes(a) == readBytes(b);
}

}  // namespace

QStringList defaultHookPackDirs() {
    const QString rel = QStringLiteral("/share/ants-terminal/claude-hooks");
    return {QDir::cleanPath(QCoreApplication::applicationDirPath() +
                            QStringLiteral("/..") + rel),
            QStringLiteral("/usr/local") + rel, QStringLiteral("/usr") + rel};
}

Status hookPackStatus(const QStringList &packDirs) {
    const QString pack = findPack(packDirs);
    const QJsonObject hooks = readHooks();
    const QStringList missing = missingHookScripts(hooks);
    if (!missing.isEmpty()) {
        QStringList names;
        for (const QString &p : missing) names << QFileInfo(p).fileName();
        return {State::Partial,
                QStringLiteral("Claude Code settings name hook scripts that are "
                               "missing: %1. %2")
                    .arg(names.join(QStringLiteral(", ")),
                         pack.isEmpty()
                             ? QStringLiteral("This install does not carry the Ants "
                                              "hook pack to restore them.")
                             : QStringLiteral("Install to restore the Ants ones.")) };
    }
    if (pack.isEmpty())
        return {State::Unavailable, QStringLiteral("the hook pack is not in this install")};

    const QString dst = claudeHooksDir();
    int current = 0;
    const QStringList files = packFiles(pack);
    for (const QString &f : files)
        if (sameBytes(pack + QLatin1Char('/') + f, dst + QLatin1Char('/') + f)) ++current;
    bool wired = true;
    for (const PackHook &h : kPackHooks)
        if (!eventRuns(hooks.value(QLatin1String(h.event)).toArray(), packCommand(dst, h)))
            wired = false;
    const bool asWritten = packRegistrations(hooks, dst) == wantedRegistrations(dst);
    bool retiredLeft = false;   // an older install's script, or its entry
    for (const QString &path : retiredCommands(dst)) {
        retiredLeft = retiredLeft || QFileInfo(path).exists() || QFileInfo(path).isSymLink();
        for (auto ev = hooks.begin(); ev != hooks.end(); ++ev)
            retiredLeft = retiredLeft || eventRuns(ev.value().toArray(), path);
    }
    if (current == files.size() && asWritten && !retiredLeft)
        return {State::Installed,
                QStringLiteral("✓ Installed. Claude Code sessions get the Ants "
                               "orientation, inbox notices and tool routing.")};
    if (current == 0 && !wired)
        return {State::Missing,
                QStringLiteral("Not installed. Claude Code sessions start without "
                               "the Ants orientation and inbox notices.")};
    return {State::Partial,
            QStringLiteral("Partly installed, or an older version. Install again "
                           "to update it.")};
}

Outcome installHookPack(const QStringList &packDirs) {
    const QString pack = findPack(packDirs);
    if (pack.isEmpty()) return fail(QStringLiteral("The hook pack is not in this install."));
    const QString dst = claudeHooksDir();
    if (!QDir().mkpath(dst)) return fail(QStringLiteral("Could not create %1").arg(dst));

    const QString settingsPath = claudeSettingsPath();
    std::optional<ConfigWriteLock> writeLock;  // held to the end of the install
    QJsonObject root;
    Outcome read = lockAndReadSettings(settingsPath, writeLock, root);
    if (!read.ok) return read;

    // Scripts first, so settings.json never names one not yet there. A
    // symlinked target is skipped, never written through.
    for (const QString &f : packFiles(pack)) {
        const QString src = pack + QLatin1Char('/') + f;
        const QString out = dst + QLatin1Char('/') + f;
        if (QFileInfo(out).isSymLink() || sameBytes(src, out)) continue;
        const std::optional<QByteArray> script = readForRewrite(src);
        if (!script || script->isEmpty()) return unreadable(src);
        Outcome wrote = writeScript(out, QString::fromUtf8(*script));
        if (!wrote.ok) return wrote;
    }
    // ants-inbox-notice.sh finds ants-mcpd through this file when it is not
    // on PATH. An AppImage's mount path changes every launch, so it gets none,
    // and one left by a packaged install is removed.
    const QString mcpd = QCoreApplication::applicationDirPath() + QStringLiteral("/ants-mcpd");
    if (!qEnvironmentVariableIsEmpty("APPIMAGE"))
        QFile::remove(dst + QStringLiteral("/ants-mcpd.path"));
    else if (QFileInfo(mcpd).isExecutable())
        writeBytes(dst + QStringLiteral("/ants-mcpd.path"), mcpd.toUtf8() + '\n');

    // Settings first stop naming a retired script, then it goes.
    QJsonObject hooks = root.value(QStringLiteral("hooks")).toObject();
    bool changed = !root.value(QLatin1String(kPackSentinel)).toBool();
    changed = dropCommands(hooks, retiredCommands(dst)) || changed;
    const QStringList wanted = wantedRegistrations(dst);
    QStringList replaced;
    for (const QString &line : packRegistrations(withQuotedCommands(hooks, dst), dst))
        if (!wanted.contains(line)) replaced << line;
    changed = dropCommands(hooks, unquotedCommands(dst)) || changed;
    // A changed registration: take the pack's entries out, so its groups are
    // appended afresh. Current ones stay where they are.
    if (packRegistrations(hooks, dst) != wanted) changed = dropCommands(hooks, packCommands(dst)) || changed;
    for (const PackHook &h : kPackHooks) {
        const QString event = QLatin1String(h.event);
        QJsonArray groups = hooks.value(event).toArray();
        if (eventRuns(groups, packCommand(dst, h))) continue;
        groups.append(packGroup(dst, h));
        hooks[event] = groups;
        changed = true;
    }
    // A replaced registration may be the user's own edit: keep the old file.
    const QString backup = settingsPath + QStringLiteral(".ants-backup");
    if (!replaced.isEmpty()) {
        // Copied aside first, so a failed copy keeps the earlier backup.
        const QString fresh = backup + QStringLiteral(".new");
        QFile::remove(fresh);
        if (!QFile::copy(settingsPath, fresh) ||
            std::rename(QFile::encodeName(fresh).constData(),
                        QFile::encodeName(backup).constData()) != 0)
            return fail(QStringLiteral("Could not back up %1, so it was left alone")
                            .arg(settingsPath));
    }
    // ANTS-5569 — nothing to add, nothing written.
    if (changed) {
        root[QLatin1String(kPackSentinel)] = true;
        root[QStringLiteral("hooks")] = hooks;
        Outcome written = writeClaudeSettings(settingsPath, root);
        if (!written.ok) return written;
    }
    for (const QString &path : retiredCommands(dst)) QFile::remove(path);
    QString message = QStringLiteral("Installed the Ants hook pack.\n\nScripts: %1\n"
                                     "Settings: %2\n\nEffective for new Claude Code "
                                     "sessions.").arg(dst, settingsPath);
    if (!replaced.isEmpty())
        message += QStringLiteral("\n\nReplaced these changed registrations (the old "
                                  "file is %1):\n%2")
                       .arg(backup, replaced.join(QLatin1Char('\n')));
    return {true, message};
}

// --- MCP registration -----------------------------------------------------

QStringList mcpLaunchCommand(const QString &appImage, const QString &appDir) {
    // An AppImage's AppRun routes `--mcpd` to its bundled ants-mcpd; the mount
    // path of that binary changes every launch, so the AppImage is registered.
    if (!appImage.isEmpty()) return {appImage, QStringLiteral("--mcpd")};
    // The sibling, else PATH — never the registered command (spec § 2.4).
    const QString bin = mcpd::locateBinary(QString(), appDir);
    return bin.isEmpty() ? QStringList{} : QStringList{bin};
}

QList<QStringList> mcpRegistrationCommands(const QStringList &launch,
                                           bool alreadyRegistered) {
    QList<QStringList> commands;
    // `claude mcp add` refuses an existing name, so a re-registration removes
    // the user-scope entry first.
    if (alreadyRegistered)
        commands.append({QStringLiteral("mcp"), QStringLiteral("remove"),
                         QStringLiteral("--scope"), QStringLiteral("user"),
                         QStringLiteral("ants")});
    QStringList add{QStringLiteral("mcp"), QStringLiteral("add"),
                    QStringLiteral("--scope"), QStringLiteral("user"),
                    QStringLiteral("ants"), QStringLiteral("--")};
    add << launch;
    commands.append(add);
    return commands;
}

namespace {
QStringList thisBuildLaunch() {
    return mcpLaunchCommand(qEnvironmentVariable("APPIMAGE"),
                            QCoreApplication::applicationDirPath());
}
}  // namespace

Status mcpStatus() {
    if (claudeProgram().isEmpty())
        return {State::Unavailable, QStringLiteral("the claude program was not found")};
    const QStringList launch = thisBuildLaunch();
    if (launch.isEmpty())
        return {State::Unavailable,
                QStringLiteral("no ants-mcpd was found beside Ants Terminal or on PATH")};
    const QJsonObject claudeJson = mcpd::readClaudeJson(claudeJsonPath());   // ANTS-7335 — once
    const mcpd::Launch reg = mcpd::registeredLaunch(claudeJson);
    const int perProject = mcpd::projectRegistrationCount(claudeJson);
    const QString projectNote = perProject > 0
        ? QStringLiteral(" %1 per-project registration(s) named ants still win "
                         "in their own projects.").arg(perProject)
        : QString();
    if (reg.program.isEmpty())
        return {State::Missing,
                QStringLiteral("Not connected. Claude Code does not know the Ants "
                               "toolkit yet.") + projectNote};
    if (QStringList{reg.program} + reg.args == launch)
        return {State::Installed,
                QStringLiteral("✓ Connected to this build of Ants.") + projectNote};
    return {State::Partial,
            QStringLiteral("Connected to a different ants-mcpd (%1); reinstall "
                           "to use this build.").arg(reg.program) + projectNote};
}

namespace {
using McpDone = std::function<void(const Outcome &)>;

// Runs commands[i], then the rest in turn; the first failure ends the chain.
void runMcpCommand(QObject *owner, const QString &claude,
                   const QList<QStringList> &commands, int i, const McpDone &done) {
    if (i >= commands.size()) {
        done({true, QStringLiteral("Connected. Claude Code sessions started from now "
                                   "on have the Ants toolkit; running ones get it "
                                   "after /mcp reconnects.")});
        return;
    }
    const QStringList &argv = commands.at(i);
    auto *p = new QProcess(owner);   // argv form, never a shell string
    auto *limit = new QTimer(p);
    limit->setSingleShot(true);
    // FailedToStart emits errorOccurred and no finished; a timeout kills the
    // process, which then emits finished. `ended` keeps it to one report.
    auto ended = std::make_shared<bool>(false);
    // A null `why` is success: the chain goes on and `done` waits.
    auto report = [p, argv, done, ended](const QString &why) {
        if (std::exchange(*ended, true)) return;
        p->deleteLater();
        if (!why.isNull()) {
            const QString err = QString::fromUtf8(p->readAllStandardError()).trimmed();
            done(fail(QStringLiteral("`claude %1` failed: %2")
                          .arg(argv.join(QLatin1Char(' ')), err.isEmpty() ? why : err)));
        }
    };
    QObject::connect(limit, &QTimer::timeout, p, [p, report] {
        report(QStringLiteral("no answer within 30 s"));
        p->kill();
    });
    QObject::connect(p, &QProcess::errorOccurred, p, [p, report](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) report(p->errorString());
    });
    QObject::connect(p, &QProcess::finished, p,
                     [=](int code, QProcess::ExitStatus status) {
        if (*ended) return;
        if (status != QProcess::NormalExit || code != 0) {
            report(p->errorString());
            return;
        }
        report(QString());
        runMcpCommand(owner, claude, commands, i + 1, done);
    });
    p->start(claude, argv);
    limit->start(30000);
}
}  // namespace

void registerMcp(QObject *owner, const std::function<void(const Outcome &)> &done) {
    const QString claude = claudeProgram();
    if (claude.isEmpty()) return done(fail(QStringLiteral("the claude program was not found")));
    const QStringList launch = thisBuildLaunch();
    if (launch.isEmpty())
        return done(fail(QStringLiteral("no ants-mcpd was found beside Ants Terminal or on PATH")));
    const mcpd::Launch old = mcpd::registeredLaunch(claudeJsonPath());
    // A failure after the `remove` would leave no registration: add the old
    // one again.
    const McpDone restoring = [owner, claude, old, done](const Outcome &failed) {
        if (failed.ok || old.program.isEmpty()
            || !mcpd::registeredLaunch(claudeJsonPath()).program.isEmpty())
            return done(failed);
        const QStringList before = QStringList{old.program} + old.args;
        runMcpCommand(owner, claude, mcpRegistrationCommands(before, false), 0,
                      [failed, done](const Outcome &back) {
            done(fail(failed.message
                      + (back.ok ? QStringLiteral("\nThe previous registration was put back.")
                                 : QStringLiteral("\nThe previous registration was removed "
                                                  "and could not be put back."))));
        });
    };
    runMcpCommand(owner, claude,
                  mcpRegistrationCommands(launch, !old.program.isEmpty()), 0, restoring);
}

// --- the CLAUDE.md note ---------------------------------------------------

QString defaultClaudeMdPath() {
    return ConfigPaths::claudeHome() + QStringLiteral("/CLAUDE.md");
}

QString claudeMdNoteText() {
    return QStringLiteral(
        "## Ants Terminal\n"
        "\n"
        "When Claude Code runs inside Ants Terminal, its MCP tools are available "
        "as `mcp__ants__*`.\n"
        "They are usually cheaper than raw file reads and searches: prefer them "
        "where one fits.\n"
        "Call `session_orient` first in a new session.");
}

Status claudeMdNoteStatus(const QString &path) {
    const QByteArray text = readBytes(path);
    // ANTS-7117 — a stray marker beside a whole pair is Partial too.
    if (halfBlock(text, kMdBegin, kMdEnd))
        return {State::Partial,
                QStringLiteral("%1 holds a note marker without its partner.").arg(path)};
    if (findBlock(text, kMdBegin, kMdEnd).found)
        return {State::Installed, QStringLiteral("✓ The Ants note is in %1.").arg(path)};
    return {State::Missing, QStringLiteral("Not added. Optional.")};
}

Outcome installClaudeMdNote(const QString &path) {
    const std::optional<QByteArray> text = readForRewrite(path);
    if (!text) return unreadable(path);
    if (halfBlock(*text, kMdBegin, kMdEnd)) return halfBlockRefused(path);
    if (!writeBytes(path, withBlock(*text, kMdBegin, kMdEnd,
                                    claudeMdNoteText().toUtf8())))
        return fail(QStringLiteral("Could not write %1").arg(path));
    return {true, QStringLiteral("Added the Ants note to %1.").arg(path)};
}

Outcome removeClaudeMdNote(const QString &path) {
    const std::optional<QByteArray> text = readForRewrite(path);
    if (!text) return unreadable(path);
    if (!writeBytes(path, withoutBlock(*text, kMdBegin, kMdEnd)))
        return fail(QStringLiteral("Could not write %1").arg(path));
    return {true, QStringLiteral("Removed the Ants note from %1.").arg(path)};
}

// --- shell integration ----------------------------------------------------

namespace {

struct ShellPlan {
    Status  blocker;       // state Unavailable when the plan cannot run, else Missing
    QString shell;         // bash or zsh
    QString script;        // the script found in the search list
    QString sourced;       // the path the rc file sources
    QString keyFile;       // ANTS-6441: osc133KeyFilePath()
    QString profileFile;   // ~/.profile or ~/.zshenv: an old setup's key block
    QString rcFile;        // ~/.bashrc or ~/.zshrc
};

ShellPlan planShell(const QStringList &scriptDirs) {
    ShellPlan p;
    p.blocker.state = State::Missing;
    p.shell = QFileInfo(qEnvironmentVariable("SHELL")).fileName();
    if (p.shell != QLatin1String("bash") && p.shell != QLatin1String("zsh")) {
        p.blocker = {State::Unavailable,
                         QStringLiteral("supported for bash and zsh")};
        return p;
    }
    for (const QString &dir : scriptDirs) {
        const QString candidate =
            dir + QStringLiteral("/ants-osc133.") + p.shell;
        if (QFileInfo(candidate).isFile()) { p.script = candidate; break; }
    }
    if (p.script.isEmpty()) {
        p.blocker = {State::Unavailable,
                         QStringLiteral("the shell-integration scripts are not in "
                                        "this install")};
        return p;
    }
    const QString home = QDir::homePath();
    // An AppImage's mount path changes every launch; source a per-user copy.
    p.sourced = qEnvironmentVariableIsEmpty("APPIMAGE")
        ? p.script
        : home + QStringLiteral("/.local/share/ants-terminal/shell-integration/"
                                "ants-osc133.") + p.shell;
    const bool bash = p.shell == QLatin1String("bash");
    p.keyFile = osc133KeyFilePath();
    p.profileFile = home + (bash ? QStringLiteral("/.profile") : QStringLiteral("/.zshenv"));
    // zsh reads .zshrc from ZDOTDIR when it is set.
    const QString zdotdir = qEnvironmentVariable("ZDOTDIR");
    p.rcFile  = bash ? home + QStringLiteral("/.bashrc")
                     : (zdotdir.isEmpty() ? home : zdotdir) + QStringLiteral("/.zshrc");
    return p;
}

// The key a key file holds: 64 hex digits, else none.
QByteArray keyFileKey(const ShellPlan &p) {
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{64}$"));
    QByteArray inFile = readBytes(p.keyFile).trimmed();
    return hex.match(QString::fromUtf8(inFile)).hasMatch() ? inFile : QByteArray();
}

// The key a key file holds, else the one an old profile block exports, so a
// reinstall never changes a working key (ANTS-6441).
QByteArray existingKey(const ShellPlan &p) {
    const QByteArray inFile = keyFileKey(p);
    if (!inFile.isEmpty()) return inFile;
    static const QRegularExpression re(
        QStringLiteral(R"re(ANTS_OSC133_KEY="([0-9a-f]{64})")re"));
    const auto m = re.match(QString::fromUtf8(
        blockBody(readBytes(p.profileFile), kShBegin, kShEnd)));
    return m.hasMatch() ? m.captured(1).toUtf8() : QByteArray();
}

// The key file at mode 0600 from the moment it exists.
bool writeKeyFile(const QString &path, const QByteArray &key) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    // Replaced whole, so a failed write keeps the old key. A linked key file
    // stays a link.
    const QFileInfo info(path);
    const QString target = info.isSymLink() ? info.symLinkTarget() : path;
    return writeFileAtomicOwnerOnly(target, target + QStringLiteral(".tmp"), key + '\n',
                                    "OSC 133 key", TempPerms::Refuse);
}

QByteArray newKey() {
    QByteArray raw(32, Qt::Uninitialized);
    QRandomGenerator::system()->generate(
        reinterpret_cast<quint32 *>(raw.data()),
        reinterpret_cast<quint32 *>(raw.data() + raw.size()));
    return raw.toHex();
}

// ANTS-6620 — single quotes, so the shell expands nothing in the path.
QByteArray sourceLine(const QString &sourced) {
    const QByteArray q = singleQuote(sourced).toUtf8();
    return "[ -f " + q + " ] && source " + q;
}

}  // namespace

QStringList defaultShellScriptDirs() {
    const QString rel = QStringLiteral("/share/ants-terminal/shell-integration");
    return {QDir::cleanPath(QCoreApplication::applicationDirPath() +
                            QStringLiteral("/..") + rel),
            QStringLiteral("/usr/local") + rel, QStringLiteral("/usr") + rel};
}

QString shellIntegrationPreview(const QStringList &scriptDirs) {
    const ShellPlan p = planShell(scriptDirs);
    if (p.blocker.state == State::Unavailable) return p.blocker.detail;
    const bool reuse = !existingKey(p).isEmpty();
    QString text = QStringLiteral("%1, readable only by you:\n%2\n\nIn %3:\n%4\n%5\n%6\n")
        .arg(p.keyFile,
             reuse ? QStringLiteral("your existing key")
                   : QStringLiteral("a new random key"),
             p.rcFile, QString::fromUtf8(kShBegin),
             QString::fromUtf8(sourceLine(p.sourced)), QString::fromUtf8(kShEnd));
    if (!blockBody(readBytes(p.profileFile), kShBegin, kShEnd).isNull())
        text += QStringLiteral("\nThe old key block in %1 is removed.\n").arg(p.profileFile);
    return text + QStringLiteral("\nNew tabs pick up the key; the source line "
                                 "takes effect in a new shell.");
}

Status shellIntegrationStatus(const QStringList &scriptDirs) {
    const ShellPlan p = planShell(scriptDirs);
    if (p.blocker.state == State::Unavailable) return p.blocker;
    // ANTS-7295 — a key as the install reads it, so a corrupt file is none.
    const bool haveKey  = !keyFileKey(p).isEmpty();
    const bool oldBlock = !blockBody(readBytes(p.profileFile), kShBegin, kShEnd).isNull();
    const bool rcBlock  = !blockBody(readBytes(p.rcFile), kShBegin, kShEnd).isNull();
    // An AppImage's per-user copy is current only while it matches the
    // bundled script.
    const bool script   = QFileInfo(p.sourced).isFile()
        && (p.sourced == p.script || readBytes(p.sourced) == readBytes(p.script));
    if (haveKey && rcBlock && script && !oldBlock)
        return {State::Installed, QStringLiteral("✓ Installed for %1.").arg(p.shell)};
    if (haveKey || rcBlock || oldBlock)
        return {State::Partial,
                QStringLiteral("Partly installed; reinstall to repair it.")};
    return {State::Missing, QStringLiteral("Not installed.")};
}

Outcome installShellIntegration(const QStringList &scriptDirs) {
    const ShellPlan p = planShell(scriptDirs);
    if (p.blocker.state == State::Unavailable) return fail(p.blocker.detail);
    // Read before writing anything: the key file, the profile and the rc
    // file are each built on, so an unreadable one stops the install.
    if (!readForRewrite(p.keyFile)) return unreadable(p.keyFile);
    const std::optional<QByteArray> profile = readForRewrite(p.profileFile);
    if (!profile) return unreadable(p.profileFile);
    const std::optional<QByteArray> rc = readForRewrite(p.rcFile);
    if (!rc) return unreadable(p.rcFile);
    if (halfBlock(*rc, kShBegin, kShEnd)) return halfBlockRefused(p.rcFile);
    if (p.sourced != p.script) {
        const QByteArray body = readBytes(p.script);
        if (body.isEmpty() || !writeBytes(p.sourced, body))
            return fail(QStringLiteral("Could not copy %1 to %2").arg(p.script, p.sourced));
    }
    QByteArray key = existingKey(p);
    if (key.isEmpty()) key = newKey();
    if (!writeKeyFile(p.keyFile, key))
        return fail(QStringLiteral("Could not write %1").arg(p.keyFile));
    // ANTS-6441 — the old block exports the key to every program; drop it.
    if (!blockBody(*profile, kShBegin, kShEnd).isNull() &&
        !writeBytes(p.profileFile, withoutBlock(*profile, kShBegin, kShEnd)))
        return fail(QStringLiteral("Could not write %1").arg(p.profileFile));
    if (!writeBytes(p.rcFile, withBlock(*rc, kShBegin, kShEnd,
                                        sourceLine(p.sourced))))
        return fail(QStringLiteral("Could not write %1").arg(p.rcFile));
    return {true, QStringLiteral("Shell integration installed for %1. New tabs pick "
                                 "up the key; the source line takes effect in a "
                                 "new shell.").arg(p.shell)};
}

}  // namespace ants::claude_setup
