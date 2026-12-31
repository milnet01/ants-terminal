#include "config.h"

#include <algorithm>

#include "claudemodelchoice.h"
#include "configbackup.h"
#include "configpaths.h"
#include "debuglog.h"
#include "roadmapparse.h"
#include "secureio.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QObject>
#include <QStandardPaths>
#include <QTimer>

namespace {
// PATH_MAX-sized cap on user-typable path settings. The
// path/command setters below run user-supplied strings through this
// gate. A nul-embedded value is also rejected — POSIX path
// semantics treat nul as a terminator, so a value like
// "/safe\0;/etc/shadow" would otherwise be saved to JSON intact and
// reinterpreted differently at downstream read sites.
constexpr int kMaxPathSetterLen = 4096;

bool acceptablePathValue(const QString &v) {
    if (v.size() > kMaxPathSetterLen) return false;
    if (v.contains(QChar(0))) return false;
    return true;
}

// ANTS-6511: bound a map keyed by file or directory path. Drop entries
// whose path is gone, then the lowest keys until it fits; `keep` stays.
void prunePathKeyedMap(QJsonObject &map, const QString &keep) {
    for (auto it = map.begin(); it != map.end();) {
        if (it.key() != keep && !QFileInfo::exists(it.key())) it = map.erase(it);
        else ++it;
    }
    for (auto it = map.begin();
         map.size() > Config::kMaxPathKeyedEntries && it != map.end();) {
        if (it.key() != keep) it = map.erase(it);
        else ++it;
    }
}
} // namespace

Config::Config() {
    load();
}

Config Config::defaults() {
    return Config(NoLoad{});
}

void Config::migrate(int from, int to) {
    // Placeholder. Future on-disk renames ship as a new
    // arm:
    //
    //   if (from < 2) { ... rename "opacity" → "terminal_opacity"; }
    //   if (from < 3) { ... split "shell_command" into argv array; }
    //
    // Migrations stack: a v0 → v3 jump runs each arm in order. The
    // top-level `_schema` key is stamped on the next save().
    Q_UNUSED(to);
    if (from < 1) {
        // No-op for the v0 → v1 transition: the keys that exist at
        // v1 are exactly the keys that existed before the schema
        // stamp landed. Future bumps add real arms here.
    }
}

QString Config::configPath() {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)
                  + "/ants-terminal";
    QDir().mkpath(dir);
    return dir + "/config.json";
}

void Config::load() {
    const QString path = configPath();
    QFile file(path);
    // First run: fall through to defaults. Not file.exists(), which is true for
    // a link whose target is missing, and would latch a load failure below.
    if (!QFileInfo::exists(path)) return;

    if (!file.open(QIODevice::ReadOnly)) {
        // File exists but we can't read it — treat as a load failure
        // so we don't clobber it with defaults on next save(). Same
        // policy as the parse-failure path below.
        m_loadFailed = true;
        ANTS_LOG(DebugLog::Config,
                 "config.json exists but could not be opened for reading "
                 "— save() suppressed");
        return;
    }

    const QByteArray raw = file.readAll();
    file.close();

    QJsonParseError parseErr{};
    QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
    if (doc.isObject()) {
        adopt(doc.object());
        return;
    }

    // Parse failed — don't silently fall through to empty defaults and
    // have the next save() overwrite the user's (corrupt but possibly
    // hand-fixable) config. Instead: rotate the broken file aside,
    // latch a "load failed" flag, and refuse to save for this session
    // until the user intervenes. See
    // tests/features/config_parse_failure_guard/spec.md.
    m_loadFailed = true;

    // Rotate the broken bytes aside via the shared helper (see
    // configbackup.h — millisecond timestamp + retry-on-collision).
    m_loadFailureBackupPath = rotateCorruptFileAside(path);

    if (!m_loadFailureBackupPath.isEmpty()) {
        ANTS_LOG(DebugLog::Config,
                 "config.json failed to parse at offset %d: %s — rotated to "
                 "%s, save() suppressed until next successful load",
                 parseErr.offset,
                 qUtf8Printable(parseErr.errorString()),
                 qUtf8Printable(m_loadFailureBackupPath));
    } else {
        // Backup copy failed entirely (disk full, perms, 10 collisions
        // in one ms — pathological). The live config.json is still
        // untouched thanks to the save() suppression, but the user has
        // no separate recovery file. Log the failure distinctly so
        // debugging doesn't mistake this for the success path.
        ANTS_LOG(DebugLog::Config,
                 "config.json failed to parse at offset %d: %s — backup copy "
                 "FAILED (no .corrupt-* written); save() still suppressed, "
                 "live file left in place for the user to inspect",
                 parseErr.offset,
                 qUtf8Printable(parseErr.errorString()));
    }
}

void Config::adopt(const QJsonObject &fileData) {
    m_data = fileData;
    m_base = m_data;   // before migration, so migrated keys count as changed
    // Schema migration. Pre-stamp configs (no
    // `_schema` key) are v0; everything written by 0.7.78+
    // carries the current version. Newer-than-current values
    // are read as-is — the binary that wrote them owned the
    // forward-compat decision.
    const int onDisk = m_data.value(QStringLiteral("_schema")).toInt(0);
    if (onDisk < kSchemaVersion) migrate(onDisk, kSchemaVersion);
}

namespace {
// `onto` with every top-level change between `was` and `now` made to it.
QJsonObject withChanges(QJsonObject onto, const QJsonObject &was, const QJsonObject &now) {
    for (auto it = now.constBegin(); it != now.constEnd(); ++it)
        if (was.value(it.key()) != it.value()) onto[it.key()] = it.value();
    for (auto it = was.constBegin(); it != was.constEnd(); ++it)
        if (!now.contains(it.key())) onto.remove(it.key());
    return onto;
}
}  // namespace

bool Config::reload() {
    const QString path = configPath();
    QJsonObject fileData;
    if (QFileInfo::exists(path)) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return false;
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        if (!doc.isObject()) return false;
        fileData = doc.object();
    }
    const QJsonObject was = m_base, mine = m_data;
    // After a failed load nothing here came from the file, so the file wins.
    const bool keepMine = !m_loadFailed;
    m_loadFailed = false;
    m_loadFailureBackupPath.clear();
    m_lastWrittenBytes.clear();
    m_tookFileChanges = false;
    ++m_autoProfileRulesGen;
    adopt(fileData);
    if (keepMine) m_data = withChanges(m_data, was, mine);
    return true;
}

Config Config::scratch(const QJsonObject &data) {
    Config c(NoLoad{});
    c.m_data = data;
    c.m_scratch = true;
    return c;
}

void Config::takeChanges(const QJsonObject &was, const QJsonObject &now) {
    setRawData(withChanges(m_data, was, now));
}

namespace {
// ANTS-5106 — a save that did not land is retried this long after, at most this many
// times in a row; after that the next save() or ~Config writes it.
constexpr int kSaveRetryDelayMs = 1000;
constexpr int kMaxSaveRetries = 5;
}  // namespace

Config::SaveRetry::SaveRetry() = default;
Config::SaveRetry::SaveRetry(const SaveRetry &) {}
Config::SaveRetry &Config::SaveRetry::operator=(const SaveRetry &other) {
    if (this == &other) return *this;
    // Drop any pending save; deleting the context cancels its timer.
    pending = scheduled = fullWait = false;
    retries = 0;
    context.reset();
    return *this;
}
Config::SaveRetry::~SaveRetry() = default;

Config::~Config() {
    // A short stall while Ants closes beats losing the setting.
    if (m_saveRetry.pending) {
        m_saveRetry.fullWait = true;
        save();
    }
}

void Config::scheduleSaveRetry() {
    SaveRetry &r = m_saveRetry;
    if (r.fullWait || r.scheduled || r.retries >= kMaxSaveRetries) return;
    if (!r.context) r.context = std::make_unique<QObject>();
    r.scheduled = true;
    ++r.retries;
    QTimer::singleShot(r.delayMs > 0 ? r.delayMs : kSaveRetryDelayMs,
                       r.context.get(), [this] {
        m_saveRetry.scheduled = false;
        if (m_saveRetry.pending) save();
    });
}

bool Config::save() {
    if (m_scratch) return false;
    // Refuse to save when load() latched a parse failure — otherwise a
    // setter-triggered save would overwrite the user's (corrupt but
    // possibly hand-fixable) config.json with whatever empty/default
    // state m_data has now. The corrupt file was already rotated aside
    // by load(); this is the write-side guard. See
    // tests/features/config_parse_failure_guard/spec.md.
    // Setters still change m_data, so every change applies for this session
    // and none is saved (user, 2026-10-29; replaces ANTS-1141's refusal in
    // four setters).
    if (m_loadFailed) {
        ANTS_LOG(DebugLog::Config,
                 "save() skipped — earlier load failure latched "
                 "(backup at %s)",
                 qUtf8Printable(m_loadFailureBackupPath));
        return false;
    }

    const QString path = configPath();
    // A config.json linked into a dotfiles folder is written where it points,
    // not replaced by a plain file.
    const QFileInfo link(path);
    const QString target = !link.isSymLink() ? path
        : link.exists() ? link.canonicalFilePath() : link.symLinkTarget();
    const QString tmpPath = target + QStringLiteral(".tmp");

    // Serialize against concurrent Ants instances writing the same
    // config.json, so two saves never share the `.tmp` file. The lock
    // alone would not keep both processes' changes: each holds a whole
    // copy, so the merge below (ANTS-6473) re-reads the file inside the
    // lock. flock(2) on a sibling .lock file is advisory but covers
    // cooperating callers.
    // ANTS-5106 — save() runs on the GUI thread, so it waits only briefly;
    // the write takes microseconds, so a longer wait means a hung holder.
    ConfigWriteLock writeLock(path, m_saveRetry.fullWait
                                        ? ConfigWriteLock::kDefaultTimeoutMs
                                        : ConfigWriteLock::kGuiTimeoutMs);
    if (!writeLock.acquired()) {
        ANTS_LOG(DebugLog::Config,
                 "save() deferred — could not acquire write lock on %s "
                 "(another Ants process likely mid-save); will retry",
                 qUtf8Printable(path));
        m_saveRetry.pending = true;
        scheduleSaveRetry();
        return false;
    }
    // ANTS-8094 — a write that fails (a full disk) is tried again too, or the
    // change is lost when Ants closes.
    m_saveRetry.pending = true;
    if (!mergeFileChanges(path)) {
        scheduleSaveRetry();
        return false;
    }

    // Stamp schema version on every save so the next load
    // can decide whether to migrate. Cheap; idempotent.
    // ANTS-5106 — never LOWER it: an older build stamping its own version
    // over a newer one made the newer build re-run its migrations.
    m_data[QStringLiteral("_schema")] =
        qMax(kSchemaVersion, m_data.value(QStringLiteral("_schema")).toInt(0));

    // config.json may hold ai_api_key, so it is written owner-only.
    const QByteArray json = QJsonDocument(m_data).toJson();
    QString why;
    if (!writeFileAtomicOwnerOnly(target, tmpPath, json, "config", TempPerms::Warn,
                                  &why)) {
        ANTS_LOG(DebugLog::Config, "%s", qUtf8Printable(why));
        scheduleSaveRetry();
        return false;
    } else {
        // Record exactly what we wrote so MainWindow's config watcher can
        // recognise this event as our own echo and skip the external-edit
        // hot-reload (which would tear down an open Settings dialog on
        // Apply / tab-switch). ANTS-1981.
        m_lastWrittenBytes = json;
        m_base = m_data;
        m_saveRetry.pending = false;
        m_saveRetry.retries = 0;
    }
    return true;
}

// ANTS-6473 — a three-way merge at top-level key granularity. A key m_data
// changed or removed since m_base keeps this process's value; every other
// key takes the file's, so another process's save since our load survives.
// A missing or empty file merges nothing: m_data is written whole. One that is
// not a JSON object is a hand edit with a mistake in it, so it is copied aside
// first, and left alone when it cannot be read or copied (ANTS-8090).
bool Config::mergeFileChanges(const QString &path) {
    if (!QFileInfo::exists(path)) return true;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        ANTS_LOG(DebugLog::Config, "save() skipped — config.json cannot be read");
        return false;
    }
    const QByteArray raw = file.readAll();
    if (raw.trimmed().isEmpty()) return true;
    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject()) {
        const QString kept = rotateCorruptFileAside(path);
        ANTS_LOG(DebugLog::Config, "save() over a config.json that does not parse — %s",
                 kept.isEmpty() ? "skipped, it could not be copied aside"
                                : qUtf8Printable(QStringLiteral("kept as ") + kept));
        return !kept.isEmpty();
    }
    if (doc.object() != m_base) m_tookFileChanges = true;
    m_data = withChanges(doc.object(), m_base, m_data);
    m_base = doc.object();
    return true;
}

// Idempotent helper. Compare-then-assign on m_data; returns true only when
// the stored value differed from the new value (in which case caller does
// the save()). Used by the setters below that go through it. Loop-prevention
// rationale lives at MainWindow::onConfigFileChanged — short-circuiting a
// no-op save() at the setter is the primary defense against the
// inotify-fileChanged-loop class of bug. The setters that edit one entry of a
// nested object (setKeybinding, setPluginGrants, addPluginAskedPermissions,
// setPluginSetting,
// trustAuditRulePack, untrustAuditRulePack) assign m_data directly and carry
// their own equal-value early return; setRawData compares the whole object.
bool Config::storeIfChanged(const QString &key, const QJsonValue &value) {
    if (m_data.value(key) == value) return false;
    m_data[key] = value;
    return true;
}

// Fixed-value settings. Each set is listed once and read by both ends: the
// getter falls back to its default on an unknown value, and the setter drops
// (or normalises) one, so a zombie string never lingers on disk.
static const QSet<QString> &knownRoadmapPresets() {
    static const QSet<QString> kKnown = {
        QStringLiteral("full"), QStringLiteral("history"),
        QStringLiteral("current"), QStringLiteral("next"),
        QStringLiteral("far_future"), QStringLiteral("custom"),
    };
    return kKnown;
}

static const QSet<QString> &knownRoadmapDensities() {
    static const QSet<QString> kKnown = {
        QStringLiteral("compact"), QStringLiteral("cozy"),
        QStringLiteral("comfortable"),
    };
    return kKnown;
}

// ANTS-1974 — the model suggestion's home tier.
static const QSet<QString> &knownHomeTiers() {
    static const QSet<QString> kKnown = {
        QStringLiteral("haiku"), QStringLiteral("sonnet"), QStringLiteral("opus"),
    };
    return kKnown;
}

// Tab title format. updateTabTitles (mainwindow.cpp) matches exactly these
// values; any other string degrades every tab to the "Shell" fallback
// (ANTS-1764).
static const QSet<QString> &knownTabTitleFormats() {
    static const QSet<QString> kKnown = {
        QStringLiteral("title"), QStringLiteral("cwd"),
        QStringLiteral("process"), QStringLiteral("cwd-process"),
    };
    return kKnown;
}

QString Config::theme() const {
    return m_data.value("theme").toString("Dark");
}

void Config::setTheme(const QString &name) {
    if (!storeIfChanged("theme", name)) return;
    save();
}

int Config::fontSize() const {
    return qBound(kMinFontSize, m_data.value("font_size").toInt(kDefaultFontSize), kMaxFontSize);
}

void Config::setFontSize(int size) {
    if (!storeIfChanged("font_size", qBound(kMinFontSize, size, kMaxFontSize))) return;
    save();
}

int Config::windowWidth() const  { return m_data.value("window_w").toInt(900); }
int Config::windowHeight() const { return m_data.value("window_h").toInt(700); }
int Config::windowX() const      { return m_data.value("window_x").toInt(-1); }
int Config::windowY() const      { return m_data.value("window_y").toInt(-1); }

void Config::setWindowGeometry(int x, int y, int w, int h) {
    // Four-field setter: write all four through the helper, save only when
    // at least one differed. The OR-fold is intentional — `||` short-
    // circuits, but each storeIfChanged call has the side effect of
    // writing when changed, so we use `|` (bitwise) so every call runs.
    const bool dirty =
        int(storeIfChanged("window_x", x)) |
        int(storeIfChanged("window_y", y)) |
        int(storeIfChanged("window_w", w)) |
        int(storeIfChanged("window_h", h));
    if (!dirty) return;
    save();
}

bool Config::windowFixedSize() const { return m_data.value("window_fixed_size").toBool(false); }

void Config::setWindowFixedSize(bool fixed) {
    if (!storeIfChanged("window_fixed_size", fixed)) return;
    save();
}

int Config::windowColumns() const {
    return qBound(20, m_data.value("window_columns").toInt(120), 1000);
}

void Config::setWindowColumns(int columns) {
    if (!storeIfChanged("window_columns", qBound(20, columns, 1000))) return;
    save();
}

int Config::windowRows() const { return qBound(5, m_data.value("window_rows").toInt(36), 500); }

void Config::setWindowRows(int rows) {
    if (!storeIfChanged("window_rows", qBound(5, rows, 500))) return;
    save();
}

QString Config::windowGeometryBase64() const {
    return m_data.value("window_geometry").toString("");
}

void Config::setWindowGeometryBase64(const QString &base64) {
    if (!storeIfChanged("window_geometry", base64)) return;
    save();
}

// ANTS-1842 — per-dialog size map. Width/height only (position is never
// persisted; the dialog re-centers per D4).
QSize Config::dialogSize(const QString &key) const {
    const QJsonArray wh =
        m_data.value("dialog_sizes").toObject().value(key).toArray();
    if (wh.size() != 2) return QSize();
    return QSize(wh.at(0).toInt(), wh.at(1).toInt());
}

void Config::setDialogSize(const QString &key, const QSize &size) {
    if (key.isEmpty() || !size.isValid() || size.isEmpty()) return;
    QJsonObject sizes = m_data.value("dialog_sizes").toObject();
    QJsonArray wh;
    wh.append(size.width());
    wh.append(size.height());
    sizes[key] = wh;
    if (!storeIfChanged("dialog_sizes", sizes)) return;
    save();
}

// ANTS-1150 — UI / chrome state persistence Phase 1.

int Config::settingsDialogLastTab() const {
    return m_data.value("settings_dialog_last_tab").toInt(0);
}

void Config::setSettingsDialogLastTab(int index) {
    if (!storeIfChanged("settings_dialog_last_tab", index)) return;
    save();
}

bool Config::reviewByStep() const {
    return m_data.value("review_by_step").toBool();
}

void Config::setReviewByStep(bool enabled) {
    if (!storeIfChanged("review_by_step", enabled)) return;
    save();
}

QString Config::roadmapActivePreset() const {
    const QString name = m_data.value("roadmap_active_preset").toString("full");
    // Unknown strings (corrupt hand-edits, older Ants writing a future enum
    // value) fall back to "full".
    return knownRoadmapPresets().contains(name) ? name : QStringLiteral("full");
}

void Config::setRoadmapActivePreset(const QString &name) {
    if (!knownRoadmapPresets().contains(name)) return;
    if (!storeIfChanged("roadmap_active_preset", name)) return;
    save();
}

QStringList Config::roadmapKindFilters() const {
    const QSet<QString> &kKnown = RoadmapParse::canonicalKinds();
    const QJsonArray arr = m_data.value("roadmap_kind_filters").toArray();
    QStringList result;
    result.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        const QString s = v.toString();
        // Drop unknowns silently — defends against a stale entry
        // surviving a future kind rename.
        if (kKnown.contains(s)) result.append(s);
    }
    return result;
}

void Config::setRoadmapKindFilters(const QStringList &kinds) {
    // Filter to the known kind set so unknowns can't
    // sneak through the setter and live on as zombies in the JSON
    // file. The getter checks the same set.
    const QSet<QString> &kKnown = RoadmapParse::canonicalKinds();
    QStringList filtered;
    filtered.reserve(kinds.size());
    for (const QString &k : kinds) {
        if (kKnown.contains(k)) filtered.append(k);
    }
    // Sort ASCII codepoint-wise for stable on-disk ordering. Diffs
    // across kind-toggle saves stay readable; QSet iteration order
    // is unspecified, so an unsorted setter would re-write the
    // same-content array in different orders. ASCII-only — every
    // KindEntry value in roadmapdialog.cpp is ASCII.
    filtered.sort();
    QJsonArray arr;
    for (const QString &k : filtered) arr.append(k);
    if (!storeIfChanged("roadmap_kind_filters", arr)) return;
    save();
}

QJsonObject Config::roadmapStatusFilters() const {
    return m_data.value("roadmap_status_filters").toObject();
}

void Config::setRoadmapStatusFilters(const QJsonObject &filters) {
    if (!storeIfChanged("roadmap_status_filters", filters)) return;
    save();
}

QJsonObject Config::roadmapViewState(const QString &roadmapPath) const {
    return m_data.value("roadmap_view_state").toObject().value(roadmapPath).toObject();
}

void Config::setRoadmapViewState(const QString &roadmapPath, const QJsonObject &state) {
    if (roadmapPath.isEmpty()) return;
    QJsonObject all = m_data.value("roadmap_view_state").toObject();
    if (state.isEmpty()) all.remove(roadmapPath);
    else {
        all.insert(roadmapPath, state);
        prunePathKeyedMap(all, roadmapPath);
    }
    if (!storeIfChanged("roadmap_view_state", all)) return;
    save();
}

bool Config::hasRoadmapViewStates() const {
    return m_data.contains("roadmap_view_state");
}

QJsonObject Config::roadmapViewStates() const {
    return m_data.value("roadmap_view_state").toObject();
}

void Config::setRoadmapViewStates(const QJsonObject &all) {
    storeIfChanged("roadmap_view_state", all);   // no save(), no prune
}

// ANTS-1974 — the tier suggested for ordinary work.
QString Config::claudeAutoModelHomeTier() const {
    const QString t = m_data.value("claude.auto_model_home_tier").toString();
    return knownHomeTiers().contains(t) ? t : QStringLiteral("sonnet");
}

// ANTS-1974 — persist the home/baseline tier. Accepts "haiku"|"sonnet"|"opus";
// anything else is normalised to "sonnet" before storing.
void Config::setClaudeAutoModelHomeTier(const QString &tier) {
    const QString t = knownHomeTiers().contains(tier) ? tier : QStringLiteral("sonnet");
    if (!storeIfChanged("claude.auto_model_home_tier", t)) return;
    save();
}

QString Config::claudeWaitAlerts() const {
    const QString when = m_data.value("claude.wait_alerts").toString();
    return when == QLatin1String("off") || when == QLatin1String("finished") ? when : QStringLiteral("waiting");
}

qint64 Config::claudeCompactOfferTokens() const {
    return qMax(qint64{0}, m_data.value("claude.compact_offer_tokens").toInteger(100000));
}

void Config::setClaudeWaitAlerts(const QString &when) {
    if (!storeIfChanged("claude.wait_alerts", when)) return;
    save();
}

QString Config::lastSeenVersion() const {
    return m_data.value("ui.last_seen_version").toString();
}

void Config::setLastSeenVersion(const QString &version) {
    if (!storeIfChanged("ui.last_seen_version", version)) return;
    save();
}

bool Config::welcomeShown() const {
    return m_data.value("ui.welcome_shown").toBool(false);
}

void Config::setWelcomeShown(bool shown) {
    if (!storeIfChanged("ui.welcome_shown", shown)) return;
    save();
}

bool Config::updateCheckOnStartup() const {
    return m_data.value("update.check_on_startup").toBool(true);
}

void Config::setUpdateCheckOnStartup(bool enabled) {
    if (!storeIfChanged("update.check_on_startup", enabled)) return;
    save();
}

QString Config::updateSkippedVersion() const {
    return m_data.value("update.skipped_version").toString();
}

void Config::setUpdateSkippedVersion(const QString &version) {
    if (!storeIfChanged("update.skipped_version", version)) return;
    save();
}

bool Config::claudeModelSuggestionChipEnabled() const {
    return m_data.value("claude.model_suggestion_chip_enabled").toBool(true);
}

void Config::setClaudeModelSuggestionChipEnabled(bool enabled) {
    if (!storeIfChanged("claude.model_suggestion_chip_enabled", enabled)) return;
    save();
}

// ANTS-3572 — tokens-saved aggregate. The four data setters (monthly,
// lifetime, since, and ANTS-3579's by-project store) are STORE-ONLY
// (storeIfChanged writes m_data but does not persist); MainWindow's fold calls
// one save() after mutating them all (INV-7; the by-project store is INV-6 of
// ANTS-3579's own spec). The chip flag saves on set.
QJsonObject Config::claudeTokensSavedMonthly() const {
    return m_data.value("claude.tokens_saved_monthly").toObject();
}
void Config::setClaudeTokensSavedMonthly(const QJsonObject &monthly) {
    storeIfChanged("claude.tokens_saved_monthly", monthly);  // no save() — INV-7
}
qint64 Config::claudeTokensSavedLifetime() const {
    return static_cast<qint64>(
        m_data.value("claude.tokens_saved_lifetime").toDouble(0));
}
void Config::setClaudeTokensSavedLifetime(qint64 tokens) {
    storeIfChanged("claude.tokens_saved_lifetime",
                   static_cast<double>(tokens));            // no save() — INV-7
}
QString Config::claudeTokensSavedSince() const {
    return m_data.value("claude.tokens_saved_since").toString();
}
void Config::setClaudeTokensSavedSince(const QString &isoDate) {
    storeIfChanged("claude.tokens_saved_since", isoDate);     // no save() — INV-7
}
QJsonObject Config::claudeTokensSavedByProject() const {          // ANTS-3579
    return m_data.value("claude.tokens_saved_by_project").toObject();
}
void Config::setClaudeTokensSavedByProject(const QJsonObject &byProject) {
    storeIfChanged("claude.tokens_saved_by_project", byProject); // no save() — INV-6
}
bool Config::claudeTokensSavedChipEnabled() const {
    return m_data.value("claude.tokens_saved_chip_enabled").toBool(true);
}
void Config::setClaudeTokensSavedChipEnabled(bool enabled) {
    if (!storeIfChanged("claude.tokens_saved_chip_enabled", enabled)) return;
    save();
}
// ANTS-7844 — the claude wrapper reads this key from config.json itself, at
// each launch; keep the key name in step with packaging/claude-wrapper/claude.
bool Config::claudeUpdateBeforeSession() const {
    return m_data.value("claude.update_before_session").toBool(true);
}
void Config::setClaudeUpdateBeforeSession(bool enabled) {
    if (!storeIfChanged("claude.update_before_session", enabled)) return;
    save();
}
// ANTS-7225, ANTS-5164 — the add-on reads these two keys from config.json
// itself, while a session runs; keep their names in step with
// packaging/claude-mod/hooks/settings.js.
bool Config::claudeMaskSecrets() const {
    return m_data.value("claude.mask_secrets").toBool(true);
}
void Config::setClaudeMaskSecrets(bool enabled) {
    if (!storeIfChanged("claude.mask_secrets", enabled)) return;
    save();
}
bool Config::claudeTurnSnapshots() const {
    return m_data.value("claude.turn_snapshots").toBool(true);
}
void Config::setClaudeTurnSnapshots(bool enabled) {
    if (!storeIfChanged("claude.turn_snapshots", enabled)) return;
    save();
}
bool Config::claudeWarnRepeats() const {
    return m_data.value("claude.warn_repeats").toBool(true);
}
void Config::setClaudeWarnRepeats(bool enabled) {
    if (!storeIfChanged("claude.warn_repeats", enabled)) return;
    save();
}
// ANTS-6838 — the claude wrapper reads these keys from config.json itself, at
// each launch; keep their names in step with packaging/claude-wrapper/claude.
ClaudeOverride Config::claudeOverride() const {
    return {.choice = {.model = m_data.value("claude.override_model").toString(),
                       .effort = m_data.value("claude.override_effort").toString()},
            .untilSecs = m_data.value("claude.override_until").toInteger()};
}
void Config::setClaudeOverride(const ClaudeOverride &override) {
    const int changed = int(storeIfChanged("claude.override_model", override.choice.model)) |
                        int(storeIfChanged("claude.override_effort", override.choice.effort)) |
                        int(storeIfChanged("claude.override_until", override.untilSecs));
    if (changed) save();
}

// ANTS-1897.
bool Config::claudeMcpOrientationEnabled() const {
    return m_data.value("claude.mcp_orientation_enabled").toBool(true);
}

void Config::setClaudeMcpOrientationEnabled(bool enabled) {
    if (!storeIfChanged("claude.mcp_orientation_enabled", enabled)) return;
    save();
}

// ANTS-5169.
bool Config::claudeMcpRedactSecrets() const {
    return m_data.value("claude.mcp_redact_secrets").toBool(true);
}

void Config::setClaudeMcpRedactSecrets(bool enabled) {
    if (!storeIfChanged("claude.mcp_redact_secrets", enabled)) return;
    save();
}

// ANTS-1901 — master MCP gate (default true).
bool Config::claudeMcpEnabled() const {
    return m_data.value("claude.mcp_enabled").toBool(true);
}

void Config::setClaudeMcpEnabled(bool enabled) {
    if (!storeIfChanged("claude.mcp_enabled", enabled)) return;
    save();
}

// ANTS-4471 — where the cross-session *_Ants_MCP_Feedback.md corpus lives, for
// the feedback verbs' not-found candidate scan.
//
// Empty by default, and empty means "the parent of caller_cwd" — the rule the
// scan already used and the right answer for every project whose checkout sits
// beside the corpus. The key exists for the one shape that rule cannot reach: a
// project on a different filesystem branch entirely (~/.claude, whose feedback
// file is claude_config_Ants_MCP_Feedback.md under a scripts tree), where the
// caller's path is connected to the corpus by nothing.
//
// A config key rather than the roadmap store's project table: this is a HINT on
// a miss, and coupling the feedback verbs to the roadmap store to produce one
// buys a dependency for a convenience. Hardcoding the author's own path would
// be wrong on every other machine.
QString Config::claudeMcpFeedbackRoot() const {
    return m_data.value("claude.mcp_feedback_root").toString();
}

void Config::setClaudeMcpFeedbackRoot(const QString &dir) {
    if (!acceptablePathValue(dir)) return;
    if (!storeIfChanged("claude.mcp_feedback_root", dir)) return;
    save();
}

QString Config::claudeRoadmapSnapshotDir() const {
    return m_data.value("claude.roadmap_snapshot_dir").toString();
}

bool Config::claudeMcpOrientationNudgeShown() const {
    return m_data.value("claude.mcp_orientation_nudge_shown").toBool(false);
}

// ANTS-2085 — terse-by-default for Ants MCP read responses. Default TRUE:
// token-saving is on out of the box (user preference 2026-06-11). When on,
// the dispatcher compacts every field-projection read response (drops
// dead-weight null/false/""/[]/{} fields) without the caller passing
// compact:true; a per-call compact:false still wins.
bool Config::claudeMcpTerseResponses() const {
    return m_data.value("claude.mcp_terse_responses").toBool(true);
}

void Config::setClaudeMcpTerseResponses(bool enabled) {
    if (!storeIfChanged("claude.mcp_terse_responses", enabled)) return;
    save();
}

bool Config::claudeReplyPagesEnabled() const {
    return m_data.value("claude.reply_pages_enabled").toBool(false);
}

void Config::setClaudeReplyPagesEnabled(bool enabled) {
    if (!storeIfChanged("claude.reply_pages_enabled", enabled)) return;
    save();
}

bool Config::claudeReplyPagesDisabledUpstream() const {
    return m_data.value("claude.reply_pages_disabled_upstream").toBool(false);
}

void Config::setClaudeReplyPagesDisabledUpstream(bool disabled) {
    if (!storeIfChanged("claude.reply_pages_disabled_upstream", disabled)) return;
    save();
}

bool Config::claudeWorkflowPackEnabled() const {
    return m_data.value("claude.workflow_pack_enabled").toBool(false);
}

void Config::setClaudeWorkflowPackEnabled(bool enabled) {
    if (!storeIfChanged("claude.workflow_pack_enabled", enabled)) return;
    save();
}

// ANTS-3550 — the advisory-hint "already-taught" latch (next_call_hint /
// leaner_call_hint emitted once per process, then suppressed). Default TRUE:
// token-saving on out of the box. Getter-only: mainwindow publishes it to the
// mcp::setHintLatchEnabled module flag at config load + external reload; there
// is no Settings toggle (an advanced escape-hatch knob — flip the config key to
// re-enable the tips every call, live-reloaded on external edit).
bool Config::claudeMcpHintLatch() const {
    return m_data.value("claude.mcp_hint_latch").toBool(true);
}

// ANTS-2094 — result-offload config. Default ON since the ANTS-2094
// fast-follow (2026-06-25): read_spill round-tripping is field-proven, so
// per the "token-savers default ON" rule every session offloads large read
// bodies to a head+pointer out of the box. The master bool has a Settings
// toggle + setter; threshold/head stay config-file-only tuning keys. The
// raw values here are clamped by mcp::setOffloadConfig before they go live.
bool Config::claudeMcpOffloadLargeResults() const {
    return m_data.value("claude.mcp_offload_large_results").toBool(true);
}

void Config::setClaudeMcpOffloadLargeResults(bool enabled) {
    if (!storeIfChanged("claude.mcp_offload_large_results", enabled)) return;
    save();
}

int Config::claudeContextWarnPercent() const {
    return std::clamp(m_data.value("claude.context_warn_percent").toInt(80), 0, 100);
}

void Config::setClaudeContextWarnPercent(int percent) {
    if (!storeIfChanged("claude.context_warn_percent", std::clamp(percent, 0, 100))) return;
    save();
}

int Config::claudeContextWindowTokens() const {
    return std::clamp(m_data.value("claude.context_window_tokens").toInt(1'000'000),
                      kMinContextWindowTokens, kMaxContextWindowTokens);
}

void Config::setClaudeContextWindowTokens(int tokens) {
    tokens = std::clamp(tokens, kMinContextWindowTokens, kMaxContextWindowTokens);
    if (!storeIfChanged("claude.context_window_tokens", tokens)) return;
    save();
}

int Config::claudeMcpOffloadThresholdBytes() const {
    return m_data.value("claude.mcp_offload_threshold_bytes").toInt(16384);
}

int Config::claudeMcpOffloadHeadBytes() const {
    return m_data.value("claude.mcp_offload_head_bytes").toInt(2048);
}

// ANTS-2093 — project_query gating + tuning. Master Settings toggle +
// setter; timeout/result-cap stay config-file-only tuning keys. Clamped in
// the accessor (no separate "go live" path like offload's mcp::setOffloadConfig).
bool Config::claudeMcpProjectQueryEnabled() const {
    return m_data.value("claude.mcp_project_query_enabled").toBool(true);
}

void Config::setClaudeMcpProjectQueryEnabled(bool enabled) {
    if (!storeIfChanged("claude.mcp_project_query_enabled", enabled)) return;
    save();
}

int Config::claudeMcpProjectQueryTimeoutMs() const {
    return std::clamp(
        m_data.value("claude.mcp_project_query_timeout_ms").toInt(1500), 100, 5000);
}

int Config::claudeMcpProjectQueryResultCapBytes() const {
    return std::clamp(
        m_data.value("claude.mcp_project_query_result_cap_bytes").toInt(65536),
        1024, 1048576);
}

// ANTS-1863 — persisted debug-log category mask. The runtime mask reset to
// off every relaunch, forcing a re-tick before each Claude session; persist it
// so the last selection is restored at startup. Stored as a plain int (only
// the ~15 DebugLog::Category bits are used). 0 = off.
quint32 Config::debugCategoryMask() const {
    return static_cast<quint32>(m_data.value("debug.category_mask").toInt(0));
}

void Config::setDebugCategoryMask(quint32 mask) {
    if (!storeIfChanged("debug.category_mask", static_cast<int>(mask))) return;
    save();
}

void Config::setClaudeMcpOrientationNudgeShown(bool shown) {
    if (!storeIfChanged("claude.mcp_orientation_nudge_shown", shown)) return;
    save();
}

// ANTS-1154 v2 card-renderer state. Three string-set keys for
// per-item / per-section expand state and table-mode toggles.
// Stored as JSON arrays of strings for diffability — the dialog
// reads them into QSet<QString> at open and writes them sorted
// at close, same pattern as roadmap_kind_filters.

// The one reader for a JSON array of strings. Empty strings and non-string
// entries are dropped: no list stored here (expanded ids, plugin names,
// grants, project dirs) has a meaningful empty entry.
static QStringList readStringList(const QJsonArray &arr) {
    QStringList out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        const QString s = v.toString();
        if (!s.isEmpty()) out.append(s);
    }
    return out;
}

QStringList Config::roadmapExpandedItems() const {
    return readStringList(m_data.value("roadmap_expanded_items").toArray());
}

void Config::setRoadmapExpandedItems(const QStringList &ids) {
    QStringList sorted = ids;
    sorted.removeDuplicates();
    sorted.sort();
    QJsonArray arr;
    for (const QString &s : sorted) arr.append(s);
    if (!storeIfChanged("roadmap_expanded_items", arr)) return;
    save();
}

QStringList Config::roadmapExpandedSections() const {
    return readStringList(m_data.value("roadmap_expanded_sections").toArray());
}

void Config::setRoadmapExpandedSections(const QStringList &slugs) {
    QStringList sorted = slugs;
    sorted.removeDuplicates();
    sorted.sort();
    QJsonArray arr;
    for (const QString &s : sorted) arr.append(s);
    if (!storeIfChanged("roadmap_expanded_sections", arr)) return;
    save();
}

QJsonObject Config::roadmapScrollAnchors() const {
    return m_data.value("roadmap_scroll_anchors").toObject();
}

void Config::setRoadmapScrollAnchors(const QJsonObject &anchors) {
    if (!storeIfChanged("roadmap_scroll_anchors", anchors)) return;
    save();
}

// ANTS-1238 — density tier selector. INV-4: unknown / missing /
// non-string JSON value → "cozy" fallback.
QString Config::roadmapDensity() const {
    const QString name = m_data.value("roadmap_density").toString("cozy");
    return knownRoadmapDensities().contains(name) ? name : QStringLiteral("cozy");
}

void Config::setRoadmapDensity(const QString &name) {
    if (!knownRoadmapDensities().contains(name)) return;
    if (!storeIfChanged("roadmap_density", name)) return;
    save();
}

// ANTS-4415 — is the roadmap dialog's table-of-contents pane shown? Default
// TRUE: the pane has been visible since the dialog shipped, so an absent key
// means "nobody has chosen", and hiding a pane a user never asked to lose is
// the worse of the two wrong answers.
bool Config::roadmapTocVisible() const {
    return m_data.value("roadmap_toc_visible").toBool(true);
}

void Config::setRoadmapTocVisible(bool visible) {
    if (!storeIfChanged("roadmap_toc_visible", visible)) return;
    save();
}

QJsonObject Config::auditSeverityFilters() const {
    return m_data.value("audit_severity_filters").toObject();
}

void Config::setAuditSeverityFilters(const QJsonObject &filters) {
    if (!storeIfChanged("audit_severity_filters", filters)) return;
    save();
}

bool Config::auditShowNewOnly() const {
    return m_data.value("audit_show_new_only").toBool(false);
}

void Config::setAuditShowNewOnly(bool enabled) {
    if (!storeIfChanged("audit_show_new_only", enabled)) return;
    save();
}

// The top, 1000000, is also SessionManager::restore()'s scrollback cap
// (kMaxRestoreScrollbackLines); raise the two together.
int Config::scrollbackLines() const {
    return qBound(1000, m_data.value("scrollback_lines").toInt(50000), 1000000);
}

void Config::setScrollbackLines(int lines) {
    if (!storeIfChanged("scrollback_lines", qBound(1000, lines, 1000000))) return;
    save();
}

// ANTS-4534 — the per-tab scrollback memory cap, in MiB of cell storage.
int Config::scrollbackMaxMib() const {
    return qBound(16, m_data.value("scrollback_max_mib").toInt(256), 65536);
}

void Config::setScrollbackMaxMib(int mib) {
    if (!storeIfChanged("scrollback_max_mib", qBound(16, mib, 65536))) return;
    save();
}

double Config::opacity() const {
    return qBound(0.1, m_data.value("opacity").toDouble(1.0), 1.0);
}

void Config::setOpacity(double value) {
    if (!storeIfChanged("opacity", qBound(0.1, value, 1.0))) return;
    save();
}

bool Config::sessionLogging() const {
    return m_data.value("session_logging").toBool(false);
}

void Config::setSessionLogging(bool enabled) {
    if (!storeIfChanged("session_logging", enabled)) return;
    save();
}

int Config::sessionLogKeepDays() const {
    // The user's answer is unknown where the file, or this value, cannot be
    // read, so nothing is deleted then.
    const QFileInfo file(configPath());
    if (m_loadFailed || (file.isSymLink() && !file.exists())) return 0;
    const QJsonValue days = m_data.value("session_log_keep_days");
    if (days.isUndefined()) return 30;
    return qBound(0, days.toInt(0), 3650);
}

void Config::setSessionLogKeepDays(int days) {
    if (!storeIfChanged("session_log_keep_days", qBound(0, days, 3650))) return;
    save();
}

bool Config::autoCopyOnSelect() const {
    return m_data.value("auto_copy_on_select").toBool(true);
}

void Config::setAutoCopyOnSelect(bool enabled) {
    if (!storeIfChanged("auto_copy_on_select", enabled)) return;
    save();
}

bool Config::menuAccessKeys() const {
    return m_data.value("menu_access_keys").toBool(true);
}

void Config::setMenuAccessKeys(bool enabled) {
    if (!storeIfChanged("menu_access_keys", enabled)) return;
    save();
}

bool Config::confirmDangerousPaste() const {
    return m_data.value("confirm_multiline_paste").toBool(true);  // default on
}

void Config::setConfirmDangerousPaste(bool enabled) {
    if (!storeIfChanged("confirm_multiline_paste", enabled)) return;
    save();
}

bool Config::backgroundClipboardWrites() const {
    return m_data.value("background_clipboard_writes").toBool(false);
}

void Config::setBackgroundClipboardWrites(bool enabled) {
    if (!storeIfChanged("background_clipboard_writes", enabled)) return;
    save();
}

bool Config::confirmCloseWithProcesses() const {
    return m_data.value("confirm_close_with_processes").toBool(true);  // default on
}

void Config::setConfirmCloseWithProcesses(bool enabled) {
    if (!storeIfChanged("confirm_close_with_processes", enabled)) return;
    save();
}

QString Config::editorCommand() const {
    return m_data.value("editor_command").toString("");
}

void Config::setEditorCommand(const QString &cmd) {
    if (!acceptablePathValue(cmd)) return;
    if (!storeIfChanged("editor_command", cmd)) return;
    save();
}

QString Config::imagePasteDir() const {
    return m_data.value("image_paste_dir").toString("");
}

void Config::setImagePasteDir(const QString &dir) {
    if (!acceptablePathValue(dir)) return;
    if (!storeIfChanged("image_paste_dir", dir)) return;
    save();
}

bool Config::backgroundBlur() const {
    return m_data.value("background_blur").toBool(false);
}

void Config::setBackgroundBlur(bool enabled) {
    if (!storeIfChanged("background_blur", enabled)) return;
    save();
}

// In menu order. next/prev_bookmark are Ctrl+Alt because TerminalWidget takes
// Ctrl+Shift+Up/Down for prompt navigation before any shortcut sees it.
const QVector<QPair<QString, QString>> &Config::defaultKeybindings() {
    static const QVector<QPair<QString, QString>> v = {
        {"new_tab", "Ctrl+Shift+T"},         {"close_tab", "Ctrl+Shift+W"},
        {"undo_close_tab", "Ctrl+Shift+Z"},  {"next_tab", "Ctrl+PgDown"},
        {"prev_tab", "Ctrl+PgUp"},           {"new_window", "Ctrl+Shift+N"},
        {"ssh_manager", "Ctrl+Shift+S"},     {"exit", "Ctrl+Shift+Q"},
        {"rich_copy", "Ctrl+Shift+Alt+C"},   {"clear_line", "Ctrl+Shift+U"},
        {"tab_list_panel", "Ctrl+Shift+Y"},  {"tab_switcher", "Ctrl+Shift+H"},
        {"command_palette", "Ctrl+Shift+P"}, {"copy_last_output", "Ctrl+Alt+O"},
        {"rerun_last_command", "Ctrl+Alt+R"},
        {"split_horizontal", "Ctrl+Shift+E"},
        {"split_vertical", "Ctrl+Shift+O"},  {"close_pane", "Ctrl+Shift+X"},
        {"ai_assistant", "Ctrl+Shift+A"},    {"claude_allowlist", "Ctrl+Shift+L"},
        {"claude_projects", "Ctrl+Shift+J"}, {"scratchpad", "Ctrl+Shift+Return"},
        {"session_manager", ""},
        {"snippets", "Ctrl+Shift+;"},        {"toggle_fold", "Ctrl+Shift+."},
        {"record_session", "Ctrl+Shift+R"},  {"toggle_bookmark", "Ctrl+Shift+B"},
        {"next_bookmark", "Ctrl+Alt+Down"},  {"prev_bookmark", "Ctrl+Alt+Up"},
        {"url_quick_select", "Ctrl+Shift+G"},
        {"broadcast_input", "Ctrl+Shift+I"}, {"preferences", "Ctrl+,"},
    };
    return v;
}

QString Config::keybinding(const QString &action) const {
    for (const auto &[name, key] : defaultKeybindings())
        if (name == action) return keybinding(action, key);
    return keybinding(action, QString());
}

QString Config::keybinding(const QString &action, const QString &defaultKey) const {
    QJsonObject kb = m_data.value("keybindings").toObject();
    return kb.value(action).toString(defaultKey);
}

void Config::setKeybinding(const QString &action, const QString &key) {
    // Against the shortcut in force, so clearing a default one is a change.
    if (keybinding(action) == key) return;
    QJsonObject kb = m_data.value("keybindings").toObject();
    kb[action] = key;
    m_data["keybindings"] = kb;
    save();
}

// Session persistence — default ON. Modern terminals (iTerm2, WezTerm,
// Kitty, Konsole) restore tabs out of the box; users expect the same here
// without hunting through Settings. The cost is one compressed session file
// per tab, holding its scrollback (50k lines by default) and capped at
// SessionManager::MAX_RESTORE_FILE_BYTES; saving is gated by a 5-second
// uptime floor in saveAllSessions() so crash-test launches don't wipe real
// state.
bool Config::sessionPersistence() const {
    return m_data.value("session_persistence").toBool(true);
}

void Config::setSessionPersistence(bool enabled) {
    if (!storeIfChanged("session_persistence", enabled)) return;
    save();
}

bool Config::remoteControlEnabled() const {
    return m_data.value("remote_control_enabled").toBool(false);
}

void Config::setRemoteControlEnabled(bool enabled) {
    if (!storeIfChanged("remote_control_enabled", enabled)) return;
    save();
}

Config::SessionManagerSettings Config::sessionManager() const {
    SessionManagerSettings s;
    const auto number = [this](const QString &key, int fallback) {
        const int n = m_data.value(key).toInt(fallback);
        return n >= 0 ? n : fallback;
    };
    s.enabled = m_data.value("session_manager_enabled").toBool(s.enabled);
    s.warnMb = number("session_manager_warn_mb", s.warnMb);
    s.criticalMb = number("session_manager_critical_mb", s.criticalMb);
    s.autoPark = m_data.value("session_manager_auto_park").toBool(s.autoPark);
    s.minIdleMinutes = number("session_manager_auto_park_min_idle_min", s.minIdleMinutes);
    s.busyCpuMs = number("session_manager_busy_cpu_ms", s.busyCpuMs);
    return s;
}

void Config::setSessionManager(const SessionManagerSettings &s) {
    const auto old = sessionManager();
    if (old == s) return;
    if (old.enabled != s.enabled) m_data["session_manager_enabled"] = s.enabled;
    if (old.warnMb != s.warnMb) m_data["session_manager_warn_mb"] = s.warnMb;
    if (old.criticalMb != s.criticalMb) m_data["session_manager_critical_mb"] = s.criticalMb;
    if (old.autoPark != s.autoPark) m_data["session_manager_auto_park"] = s.autoPark;
    if (old.minIdleMinutes != s.minIdleMinutes) m_data["session_manager_auto_park_min_idle_min"] = s.minIdleMinutes;
    if (old.busyCpuMs != s.busyCpuMs) m_data["session_manager_busy_cpu_ms"] = s.busyCpuMs;
    save();
}

bool Config::claudeTabStatusIndicator() const {
    // Default on: the feature is unobtrusive (a small dot on tabs with
    // Claude running) and its cost is negligible when no tab has Claude.
    return m_data.value("claude_tab_status_indicator").toBool(true);
}

void Config::setClaudeTabStatusIndicator(bool enabled) {
    if (!storeIfChanged("claude_tab_status_indicator", enabled)) return;
    save();
}

// Per-project audit rule-pack trust store. Key:
//   audit_rule_pack_trust = { <canonical projectPath> : <sha256Hex> }
// A project is trusted iff its canonicalized path appears and the stored
// hash matches the current bytes. Any rule-pack edit invalidates trust.
namespace {
QString canonicalizeProject(const QString &projectPath) {
    const QString c = QFileInfo(projectPath).canonicalFilePath();
    return c.isEmpty() ? projectPath : c;
}
QString rulePackSha256Hex(const QByteArray &rulesBytes) {
    return QString::fromLatin1(
        QCryptographicHash::hash(rulesBytes, QCryptographicHash::Sha256).toHex());
}
}

bool Config::isAuditRulePackTrusted(const QString &projectPath,
                                    const QByteArray &rulesBytes) const {
    const QJsonObject store = m_data.value("audit_rule_pack_trust").toObject();
    const QString stored = store.value(canonicalizeProject(projectPath)).toString();
    if (stored.isEmpty()) return false;
    return stored == rulePackSha256Hex(rulesBytes);
}

void Config::trustAuditRulePack(const QString &projectPath,
                                const QByteArray &rulesBytes) {
    QJsonObject store = m_data.value("audit_rule_pack_trust").toObject();
    const QString key = canonicalizeProject(projectPath);
    const QString hash = rulePackSha256Hex(rulesBytes);
    if (store.value(key).toString() == hash) return;
    store[key] = hash;
    prunePathKeyedMap(store, key);
    m_data["audit_rule_pack_trust"] = store;
    save();
}

void Config::untrustAuditRulePack(const QString &projectPath) {
    QJsonObject store = m_data.value("audit_rule_pack_trust").toObject();
    const QString key = canonicalizeProject(projectPath);
    if (!store.contains(key)) return;
    store.remove(key);
    m_data["audit_rule_pack_trust"] = store;
    save();
}

// AI assistant
QString Config::aiEndpoint() const {
    return m_data.value("ai_endpoint").toString("");
}

void Config::setAiEndpoint(const QString &url) {
    if (!storeIfChanged("ai_endpoint", url)) return;
    save();
}

QString Config::aiApiKey() const {
    return m_data.value("ai_api_key").toString("");
}

void Config::setAiApiKey(const QString &key) {
    if (!storeIfChanged("ai_api_key", key)) return;
    save();
}

QString Config::aiModel() const {
    return m_data.value("ai_model").toString("llama3");
}

void Config::setAiModel(const QString &model) {
    if (!storeIfChanged("ai_model", model)) return;
    save();
}

int Config::aiContextLines() const {
    return qBound(10, m_data.value("ai_context_lines").toInt(50), 500);
}

void Config::setAiContextLines(int lines) {
    if (!storeIfChanged("ai_context_lines", qBound(10, lines, 500))) return;
    save();
}

// ANTS-1727 — bounded-concurrency cap for the review-dialog LlmDispatcher.
// Default 2, clamped [1, 4] so a large partition can't open more sockets
// or exceed the transient RAM budget (spec § 4).
int Config::aiReviewConcurrency() const {
    return qBound(1, m_data.value("ai_review_concurrency").toInt(2), 4);
}

void Config::setAiReviewConcurrency(int n) {
    if (!storeIfChanged("ai_review_concurrency", qBound(1, n, 4))) return;
    save();
}

bool Config::aiEnabled() const {
    return m_data.value("ai_enabled").toBool(false);
}

void Config::setAiEnabled(bool enabled) {
    if (!storeIfChanged("ai_enabled", enabled)) return;
    save();
}

// SSH bookmarks
QJsonArray Config::sshBookmarksJson() const {
    return m_data.value("ssh_bookmarks").toArray();
}

void Config::setSshBookmarksJson(const QJsonArray &arr) {
    if (!storeIfChanged("ssh_bookmarks", arr)) return;
    save();
}

bool Config::sshControlMaster() const {
    return m_data.value("ssh_control_master").toBool(true);
}

void Config::setSshControlMaster(bool enabled) {
    if (!storeIfChanged("ssh_control_master", enabled)) return;
    save();
}

// Plugin system
QString Config::pluginDir() const {
    return m_data.value("plugin_dir").toString("");
}

void Config::setPluginDir(const QString &dir) {
    if (!acceptablePathValue(dir)) return;
    if (!storeIfChanged("plugin_dir", dir)) return;
    save();
}

QStringList Config::enabledPlugins() const {
    return readStringList(m_data.value("enabled_plugins").toArray());
}

QStringList Config::disabledPlugins() const {
    return readStringList(m_data.value("disabled_plugins").toArray());
}

void Config::setPluginEnabled(const QString &folder, bool enabled) {
    QStringList off = disabledPlugins();
    off.removeAll(folder);
    if (!enabled) off.append(folder);
    off.sort();
    bool changed = off != disabledPlugins() &&
                   storeIfChanged("disabled_plugins", QJsonArray::fromStringList(off));
    // A list written by hand names the only plugins that load.
    QStringList on = enabledPlugins();
    if (enabled && !on.isEmpty() && !on.contains(folder)) {
        on.append(folder);
        changed = storeIfChanged("enabled_plugins", QJsonArray::fromStringList(on)) || changed;
    }
    if (changed) save();
}

// --- Manifest v2 per-plugin grants + settings ---
// Config shape (JSON):
//   "plugin_grants": { "<pluginName>": ["perm1", "perm2"], ... }
//   "plugin_asked":  { "<pluginName>": ["perm1", "perm2"], ... }
//   "plugin_settings": { "<pluginName>": { "key": "value", ... }, ... }

QStringList Config::pluginGrants(const QString &pluginName) const {
    const QJsonObject grants = m_data.value("plugin_grants").toObject();
    return readStringList(grants.value(pluginName).toArray());
}

void Config::setPluginGrants(const QString &pluginName, const QStringList &grants) {
    QJsonObject all = m_data.value("plugin_grants").toObject();
    QJsonArray arr;
    for (const QString &g : grants) arr.append(g);
    if (all.value(pluginName).toArray() == arr) return;
    // ANTS-8075 — a revoked grant was asked about, so it stays remembered.
    addPluginAskedPermissions(pluginName, pluginGrants(pluginName));
    all[pluginName] = arr;
    m_data["plugin_grants"] = all;
    save();
}

QStringList Config::pluginAskedPermissions(const QString &pluginName) const {
    const QJsonObject asked = m_data.value("plugin_asked").toObject();
    return readStringList(asked.value(pluginName).toArray());
}

void Config::addPluginAskedPermissions(const QString &pluginName, const QStringList &perms) {
    QStringList merged = pluginAskedPermissions(pluginName);
    bool changed = false;
    for (const QString &p : perms) {
        if (merged.contains(p)) continue;
        merged << p;
        changed = true;
    }
    if (!changed) return;
    QJsonObject all = m_data.value("plugin_asked").toObject();
    all[pluginName] = QJsonArray::fromStringList(merged);
    m_data["plugin_asked"] = all;
    save();
}

QString Config::pluginSetting(const QString &pluginName, const QString &key) const {
    QJsonObject all = m_data.value("plugin_settings").toObject();
    QJsonObject plugin = all.value(pluginName).toObject();
    QJsonValue v = plugin.value(key);
    if (!v.isString()) return QString();
    return v.toString();
}

QString Config::setPluginSetting(const QString &pluginName, const QString &key, const QString &value) {
    // ANTS-5419 — a plugin may not grow config.json without bound.
    const qsizetype keyBytes = key.toUtf8().size();
    if (keyBytes > kPluginSettingKeyMaxBytes)
        return QStringLiteral("key is %1 bytes; the limit is %2")
            .arg(keyBytes).arg(kPluginSettingKeyMaxBytes);
    const qsizetype valueBytes = value.toUtf8().size();
    if (valueBytes > kPluginSettingValueMaxBytes)
        return QStringLiteral("value is %1 bytes; the limit is %2")
            .arg(valueBytes).arg(kPluginSettingValueMaxBytes);
    QJsonObject all = m_data.value("plugin_settings").toObject();
    QJsonObject plugin = all.value(pluginName).toObject();
    if (plugin.value(key).toString() == value) return {};
    // The new value replaces the old one, so the old one is not counted.
    qsizetype total = keyBytes + valueBytes;
    for (auto it = plugin.constBegin(); it != plugin.constEnd(); ++it) {
        if (it.key() != key)
            total += it.key().toUtf8().size() + it.value().toString().toUtf8().size();
    }
    if (total > kPluginSettingsTotalMaxBytes)
        return QStringLiteral("this plugin's settings would total %1 bytes; the limit is %2")
            .arg(total).arg(kPluginSettingsTotalMaxBytes);
    plugin[key] = value;
    all[pluginName] = plugin;
    m_data["plugin_settings"] = all;
    save();
    return {};
}

// Claude Code project directories
QStringList Config::claudeProjectDirs() const {
    return readStringList(m_data.value("claude_project_dirs").toArray());
}

void Config::setClaudeProjectDirs(const QStringList &dirs) {
    QJsonArray arr;
    for (const QString &d : dirs) {
        if (!acceptablePathValue(d)) continue;
        arr.append(d);
    }
    if (!storeIfChanged("claude_project_dirs", arr)) return;
    save();
}

QString Config::newProjectTemplate() const {
    return m_data.value("new_project_template").toString();
}

void Config::setNewProjectTemplate(const QString &dir) {
    if (!acceptablePathValue(dir)) return;
    if (!storeIfChanged("new_project_template", dir)) return;
    save();
}

QString Config::claudeProjectSort() const {
    return m_data.value("claude_project_sort").toString() == QLatin1String("recent")
               ? QStringLiteral("recent") : QStringLiteral("name");
}

void Config::setClaudeProjectSort(const QString &order) {
    if (order != QLatin1String("name") && order != QLatin1String("recent")) return;
    if (!storeIfChanged("claude_project_sort", order)) return;
    save();
}

// Highlight rules
QJsonArray Config::highlightRules() const {
    return m_data.value("highlight_rules").toArray();
}

void Config::setHighlightRules(const QJsonArray &rules) {
    if (!storeIfChanged("highlight_rules", rules)) return;
    save();
}

// Trigger rules
QJsonArray Config::triggerRules() const {
    return m_data.value("trigger_rules").toArray();
}

void Config::setTriggerRules(const QJsonArray &rules) {
    if (!storeIfChanged("trigger_rules", rules)) return;
    save();
}

// Profiles
QJsonObject Config::profiles() const {
    return m_data.value("profiles").toObject();
}

void Config::setProfiles(const QJsonObject &profiles) {
    if (!storeIfChanged("profiles", profiles)) return;
    save();
}

QString Config::activeProfile() const {
    return m_data.value("active_profile").toString("");
}

void Config::setActiveProfile(const QString &name) {
    if (!storeIfChanged("active_profile", name)) return;
    save();
}

// Quake mode
bool Config::quakeMode() const {
    return m_data.value("quake_mode").toBool(false);
}

void Config::setQuakeMode(bool enabled) {
    if (!storeIfChanged("quake_mode", enabled)) return;
    save();
}

QString Config::quakeHotkey() const {
    return m_data.value("quake_hotkey").toString("F12");
}

void Config::setQuakeHotkey(const QString &key) {
    if (!storeIfChanged("quake_hotkey", key)) return;
    save();
}

// Command-mark gutter (0.6.41).
bool Config::showCommandMarks() const {
    return m_data.value("show_command_marks").toBool(true);
}

void Config::setShowCommandMarks(bool enabled) {
    if (!storeIfChanged("show_command_marks", enabled)) return;
    save();
}

bool Config::readRememberCommands(const Config *loaded) {
    QJsonObject data;
    if (loaded) {
        if (loaded->m_loadFailed) return false;
        data = loaded->m_data;
    } else {
        // A normal load can back up a damaged file.
        QFile file(ConfigPaths::antsConfigHome() + "/config.json");
        if (file.exists()) {
            constexpr int maxConfigBytes = 1024 * 1024;
            if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly) || file.size() > maxConfigBytes)
                return false;
            const auto doc = QJsonDocument::fromJson(file.read(maxConfigBytes));
            if (!doc.isObject()) return false;
            data = doc.object();
        }
    }
    return data.value("commands.remember").toBool(true);
}

bool Config::rememberCommands() const {
    return readRememberCommands(this);
}

void Config::setRememberCommands(bool enabled) {
    if (!storeIfChanged("commands.remember", enabled)) return;
    save();
}

// Font family
QString Config::fontFamily() const {
    return m_data.value("font_family").toString("");
}

void Config::setFontFamily(const QString &family) {
    if (!storeIfChanged("font_family", family)) return;
    save();
}

// Shell command
QString Config::shellCommand() const {
    return m_data.value("shell_command").toString("");
}

void Config::setShellCommand(const QString &cmd) {
    if (!acceptablePathValue(cmd)) return;
    if (!storeIfChanged("shell_command", cmd)) return;
    save();
}

int Config::colonyMaxWorkers() const {
    return std::clamp(m_data.value("colony_max_workers").toInt(2), 0, 16);
}

QString Config::tabTitleFormat() const {
    QString fmt = m_data.value("tab_title_format").toString("title");
    if (knownTabTitleFormats().contains(fmt)) return fmt;
    return QStringLiteral("title");
}

void Config::setTabTitleFormat(const QString &fmt) {
    if (!knownTabTitleFormats().contains(fmt)) return;
    if (!storeIfChanged("tab_title_format", fmt)) return;
    save();
}

// Visual bell
bool Config::visualBell() const {
    return m_data.value("visual_bell").toBool(true);
}

void Config::setVisualBell(bool enabled) {
    if (!storeIfChanged("visual_bell", enabled)) return;
    save();
}

// Background image
QString Config::backgroundImage() const {
    return m_data.value("background_image").toString("");
}

void Config::setBackgroundImage(const QString &path) {
    if (!acceptablePathValue(path)) return;
    if (!storeIfChanged("background_image", path)) return;
    save();
}

// Per-style font families
QString Config::boldFontFamily() const {
    return m_data.value("bold_font_family").toString("");
}

void Config::setBoldFontFamily(const QString &family) {
    if (!storeIfChanged("bold_font_family", family)) return;
    save();
}

QString Config::italicFontFamily() const {
    return m_data.value("italic_font_family").toString("");
}

void Config::setItalicFontFamily(const QString &family) {
    if (!storeIfChanged("italic_font_family", family)) return;
    save();
}

QString Config::boldItalicFontFamily() const {
    return m_data.value("bold_italic_font_family").toString("");
}

void Config::setBoldItalicFontFamily(const QString &family) {
    if (!storeIfChanged("bold_italic_font_family", family)) return;
    save();
}

// Tab groups
// ANTS-5645 — the side tab list panel. Off by default: the tab bar is
// the familiar view, and the panel takes width from the terminal.
bool Config::tabListPanel() const {
    return m_data.value("tab_list_panel").toBool(false);
}

void Config::setTabListPanel(bool shown) {
    if (!storeIfChanged("tab_list_panel", shown)) return;
    save();
}

bool Config::tabListPanelHidesTabBar() const {
    return m_data.value("tab_list_panel_hides_tab_bar").toBool(false);
}

void Config::setTabListPanelHidesTabBar(bool hides) {
    if (!storeIfChanged("tab_list_panel_hides_tab_bar", hides)) return;
    save();
}

int Config::tabListPanelWidth() const {
    return qBound(120, m_data.value("tab_list_panel_width").toInt(280), 1200);
}

void Config::setTabListPanelWidth(int px) {
    if (!storeIfChanged("tab_list_panel_width", qBound(120, px, 1200))) return;
    save();
}

bool Config::tabListPanelOnRight() const {
    return m_data.value("tab_list_panel_right").toBool(false);
}

void Config::setTabListPanelOnRight(bool right) {
    if (!storeIfChanged("tab_list_panel_right", right)) return;
    save();
}

// ANTS-5656 — read as-is; TabListPanel::sortModeFromKey maps an unknown
// value to colour grouping.
QString Config::tabListPanelSort() const {
    return m_data.value("tab_list_panel_sort").toString(QStringLiteral("colour"));
}

void Config::setTabListPanelSort(const QString &key) {
    if (!storeIfChanged("tab_list_panel_sort", key)) return;
    save();
}

bool Config::claudePanel() const {
    return m_data.value("claude_panel").toBool(false);
}

void Config::setClaudePanel(bool shown) {
    if (!storeIfChanged("claude_panel", shown)) return;
    save();
}

int Config::claudePanelWidth() const {
    return qBound(120, m_data.value("claude_panel_width").toInt(320), 1200);
}

void Config::setClaudePanelWidth(int px) {
    if (!storeIfChanged("claude_panel_width", qBound(120, px, 1200))) return;
    save();
}

QJsonObject Config::tabGroups() const {
    return m_data.value("tab_groups").toObject();
}

void Config::setTabGroups(const QJsonObject &groups) {
    if (!storeIfChanged("tab_groups", groups)) return;
    save();
}

// Tab color sequence (ordered fallback path — see header comment).
QJsonArray Config::tabColorSequence() const {
    return m_data.value("tab_color_sequence").toArray();
}

void Config::setTabColorSequence(const QJsonArray &seq) {
    if (!storeIfChanged("tab_color_sequence", seq)) return;
    save();
}

void Config::setTabColors(const QJsonObject &groups, const QJsonArray &seq) {
    // `|`, not `||`, so both stores run (see setWindowGeometry).
    const bool dirty = int(storeIfChanged("tab_groups", groups))
                     | int(storeIfChanged("tab_color_sequence", seq));
    if (dirty) save();
}

int Config::terminalPadding() const {
    return m_data.value("terminal_padding").toInt(4);
}

void Config::setTerminalPadding(int px) {
    if (!storeIfChanged("terminal_padding", px)) return;
    save();
}

// Command snippets
QJsonArray Config::snippets() const {
    return m_data.value("snippets").toArray();
}

void Config::setSnippets(const QJsonArray &snippets) {
    if (!storeIfChanged("snippets", snippets)) return;
    save();
}

// Auto-profile switching rules
QJsonArray Config::autoProfileRules() const {
    return m_data.value("auto_profile_rules").toArray();
}

void Config::setAutoProfileRules(const QJsonArray &rules) {
    if (!storeIfChanged("auto_profile_rules", rules)) return;
    // ANTS-1138 — bump the generation counter so caches keyed on
    // pattern strings can invalidate stale entries.
    ++m_autoProfileRulesGen;
    save();
}

// Badge text
QString Config::badgeText() const {
    return m_data.value("badge_text").toString("");
}

void Config::setBadgeText(const QString &text) {
    if (!storeIfChanged("badge_text", text)) return;
    save();
}

// Status-bar notification timeout (default = 5 s, per user spec 2026-04-18).
int Config::notificationTimeoutMs() const {
    return m_data.value("notification_timeout_ms").toInt(5000);
}

void Config::setNotificationTimeoutMs(int ms) {
    if (!storeIfChanged("notification_timeout_ms", ms)) return;
    save();
}

// Dark/light auto-switching
bool Config::autoColorScheme() const {
    return m_data.value("auto_color_scheme").toBool(false);
}

void Config::setAutoColorScheme(bool enabled) {
    if (!storeIfChanged("auto_color_scheme", enabled)) return;
    save();
}

QString Config::darkTheme() const {
    return m_data.value("dark_theme").toString("Dark");
}

void Config::setDarkTheme(const QString &name) {
    if (!storeIfChanged("dark_theme", name)) return;
    save();
}

QString Config::lightTheme() const {
    return m_data.value("light_theme").toString("Light");
}

void Config::setLightTheme(const QString &name) {
    if (!storeIfChanged("light_theme", name)) return;
    save();
}
