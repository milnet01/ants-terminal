#include "commandledger.h"

#include "configbackup.h"
#include "debuglog.h"
#include "gitwrap.h"
#include "injectionhint.h"
#include "mcprefusal.h"
#include "pathvalidation.h"
#include "roadmapstore.h"
#include "secretredact.h"
#include "sqlitestore.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QPromise>
#include <QSet>
#include <QSqlError>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <climits>
#include <memory>

namespace {
constexpr int kMaxRows = 20000;
constexpr int kMaxBytes = 32 * 1024 * 1024;
constexpr int kBatch = 512;
constexpr int kCommandChars = 1000;
constexpr int kQueueLimit = 256;

// Keep short flags scoped to programs that use them for credentials.
void scrubArguments(QString &text) {
    static const QString word = QStringLiteral(
        R"re((?:[^\\'"\s;|&]++|\\[^\n]|"(?:(?:\\.|[^"\\\n])*)"?|'[^'\n]*'?)+)re");
    static const QRegularExpression options(QStringLiteral(
        R"((?i)(?<![\w-])(--(?:(?:[\w-]*-)?(?:password|passphrase|pass|passwd|token|secret|api-key)|user)(?:=| +))"
        R"(|\w*(?:pass|secret|token|key)\w*=))") + word);
    static const QRegularExpression password(QStringLiteral(
        R"((\b(?:mysql|mariadb)\b[^\n;|&]*? -p|\bsshpass\b[^\n;|&]*? -p +|\bcurl\b[^\n;|&]*? -u +))") + word);
    text.replace(options, QStringLiteral("\\1[REDACTED]"));
    text.replace(password, QStringLiteral("\\1[REDACTED]"));
}

QString tailOf(QString text) {
    text = CommandLedger::redacted(text);
    // A key longer than the scan window may have neither PEM marker.
    static const QRegularExpression keyLines(QStringLiteral(
        R"((?m)^(?:[A-Za-z0-9+/=]{60,76}(?:\n|\z)){3,})"));
    text.remove(keyLines);
    if (text.endsWith('\n')) text.chop(1);
    text = text.section('\n', -CommandLedger::kTailLines);
    if (text.size() <= CommandLedger::kTailChars) return text;
    const auto cut = text.indexOf('\n', text.size() - CommandLedger::kTailChars - 1);
    return cut < 0 ? QString() : text.mid(cut + 1);
}

bool openReader(SqliteStore::Connection &reader, const QFileInfo &file, int busyMs) {
    if (!file.isFile() || file.isSymLink() || file.size() > kMaxBytes) return false;
    reader.db().setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=%1").arg(busyMs));
    if (!reader.db().open()) return false;
    QSqlQuery version(reader.db());
    return version.exec("PRAGMA user_version") && version.next() && version.value(0).toInt() == 1;
}

bool createSchema(QSqlDatabase &db) {
    if (!RoadmapStore::enableWal(db, nullptr, 100)) return false;
    QSqlQuery q(db);
    if (!q.exec("BEGIN IMMEDIATE") || !q.exec("PRAGMA user_version") || !q.next()) return false;
    if (q.value(0).toInt() != 0) return false;
    return q.exec("CREATE TABLE commands (id INTEGER PRIMARY KEY, tab TEXT, cwd TEXT NOT NULL,"
                  " command TEXT NOT NULL, exit_code INTEGER, started_ms INTEGER NOT NULL,"
                  " duration_ms INTEGER NOT NULL, tail TEXT, fingerprint TEXT)")
        && q.exec("CREATE INDEX by_time ON commands(started_ms, id)")
        && q.exec("CREATE INDEX failed_by_time ON commands(started_ms, id) WHERE exit_code <> 0")
        && q.exec("CREATE TABLE meta (forgotten_ms INTEGER NOT NULL)")
        && q.exec("INSERT INTO meta VALUES (-1)")
        && q.exec("PRAGMA user_version = 1") && db.commit();
}

// Leave room for the next row and index splits. Freed pages are reused.
bool prune(QSqlDatabase &db) {
    QSqlQuery q(db);
    constexpr int reserve = 64 * 1024;
    for (;;) {
        if (!q.exec("SELECT (SELECT count(*) FROM commands),"
                    " (page_count - freelist_count) * page_size"
                    " FROM pragma_page_count, pragma_freelist_count, pragma_page_size")
            || !q.next()) return false;
        if (q.value(0).toInt() <= kMaxRows && q.value(1).toLongLong() <= kMaxBytes - reserve)
            return true;
        if (!SqliteStore::bindAndRun(q, "DELETE FROM commands WHERE id IN"
                " (SELECT id FROM commands ORDER BY started_ms, id LIMIT ?)", {kBatch})
            || q.numRowsAffected() == 0) return false;
    }
}

}  // namespace

QString CommandLedger::redacted(QString text) {
    SecretRedact::scrubCutPemHead(text);
    static const QRegularExpression controls(QStringLiteral("[\\p{Cf}\\x00-\\x09\\x0b-\\x1f\\x7f-\\x9f]"));
    static const QRegularExpression credentials(QStringLiteral("://[^/\\s\"]+@"));
    text.replace('\t', ' ');
    text.remove(controls);
    text.replace(credentials, QStringLiteral("://"));
    scrubArguments(text);
    return SecretRedact::scrub(text).text;
}

QString CommandLedger::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
           + QStringLiteral("/ants-terminal/commands.sqlite");
}

QString CommandLedger::fingerprint(const QString &tail) {
    static const QRegularExpression variable(QStringLiteral(
        R"re("[^"]*"|'[^']*'|`[^`]*`|(?:[\w.~+-]*[/\\])+[^\s]*|\b(?:0[xX][\da-fA-F]+|[\da-fA-F]{7,})\b|\d+(?:[:.]\d+)*)re"));
    QString normal = tail;
    normal.replace(variable, QStringLiteral("#"));
    return QString::fromLatin1(QCryptographicHash::hash(normal.simplified().toUtf8(),
                                                        QCryptographicHash::Sha256).toHex().left(16));
}

class CommandLedger::Writer : public QObject {
public:
    explicit Writer(QString file) : path(std::move(file)) {}
    std::atomic<int> queued{0};
    QThread *lastWrite = nullptr;

    bool openLocked() {
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (!QFileInfo::exists(path)) {
                QFile file;
                if (!openOwnerOnlyForWrite(file, path, O_EXCL)) return false;
            }
            for (const auto &file : SqliteStore::storeFiles(path)) {
                const QFileInfo info(file);
                if (info.isSymLink() || (info.exists() && !info.isFile())) return false;
            }
            if (!SqliteStore::unsecuredFiles(path).isEmpty()) return false;
            connection.emplace(path);
            auto &db = connection->db();
            db.setConnectOptions("QSQLITE_BUSY_TIMEOUT=100");
            if (!db.open()) return false;
            QSqlQuery q(db);
            const bool versionRead = q.exec("PRAGMA user_version") && q.next();
            const int version = versionRead ? q.value(0).toInt() : 0;
            if (version != 0 && version != 1) return false;
            if (!versionRead || !q.exec("PRAGMA quick_check(1)") || !q.next() || q.value(0).toString() != "ok") {
                if (!recover(q, attempt)) return false;
                continue;
            }
            q.finish();
            if (version == 0 && !createSchema(db)) return false;
            if (!q.exec("PRAGMA page_size") || !q.next()) return false;
            const int pages = kMaxBytes / q.value(0).toInt();
            return q.exec(QStringLiteral("PRAGMA max_page_count = %1").arg(pages))
                && q.exec("PRAGMA journal_size_limit = 0")
                && q.exec("PRAGMA secure_delete = ON") && q.exec("PRAGMA synchronous = FULL")
                && SqliteStore::unsecuredFiles(path).isEmpty();
        }
        return false;
    }

    bool append(const Entry &entry) {
        const QString command = CommandLedger::redacted(entry.command).replace('\n', ' ').left(kCommandChars);
        if (command.trimmed().isEmpty() || command.startsWith(' ')) return true;
        if (CommandLedger::redacted(entry.cwd) != entry.cwd || CommandLedger::redacted(entry.tab) != entry.tab) return true;
        const bool failed = entry.exitCode.value_or(0) != 0;
        const QString tail = failed ? tailOf(entry.tail) : QString();
        if (!connection) {
            if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
            ConfigWriteLock lock(path, 0);
            if (!lock.acquired() || !openLocked()) return false;
        }
        auto &db = connection->db();
        QSqlQuery q(db);
        lastWrite = QThread::currentThread();
        return q.exec("BEGIN IMMEDIATE")
            && SqliteStore::bindAndRun(q,
                "INSERT INTO commands(tab,cwd,command,exit_code,started_ms,duration_ms,tail,fingerprint)"
                " SELECT ?,?,?,?,?,?,?,? FROM meta WHERE ? > forgotten_ms",
                {entry.tab, entry.cwd, command, entry.exitCode ? QVariant(*entry.exitCode) : QVariant(),
                 entry.startedMs, entry.durationMs, tail, failed ? fingerprint(tail) : QString(), entry.startedMs})
            && prune(db) && db.commit();
    }

    bool forget(qint64 when) {
        if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
        QDeadlineTimer deadline(3000);
        while (!deadline.hasExpired() && !thread()->isInterruptionRequested()) {
            ConfigWriteLock lock(path, 100);
            if (lock.busy()) continue;
            if (!lock.acquired()) return false;
            if (!connection && !openLocked()) {
                // A busy database is still usable. Never unlink it.
                bool busy = false;
                if (connection && connection->db().isOpen()) {
                    QSqlQuery probe(connection->db());
                    busy = !probe.exec("BEGIN IMMEDIATE") && isBusy(probe.lastError());
                }
                connection.reset();
                if (busy) continue;
                const bool removed = removeFiles("");
                if (!removeFiles(".corrupt") || !removed || !openLocked()) return false;
            }
            if (!removeFiles(".corrupt")) return false;
            auto &db = connection->db();
            QSqlQuery q(db);
            if (!q.exec("BEGIN IMMEDIATE")) {
                if (isBusy(q.lastError())) continue;
                return false;
            }
            // An older Forget from another window must not lower the cutoff.
            if (!SqliteStore::bindAndRun(q, "UPDATE meta SET forgotten_ms = max(forgotten_ms, ?)", {when})
                || !q.exec("DELETE FROM commands") || !db.commit()) return false;
            while (!q.exec("VACUUM"))
                if (!isBusy(q.lastError()) || deadline.hasExpired() || thread()->isInterruptionRequested())
                    return false;
            do {
                if (!q.exec("PRAGMA wal_checkpoint(TRUNCATE)") || !q.next()) return false;
                if (q.value(0).toInt() == 0) return true;
            } while (!deadline.hasExpired() && !thread()->isInterruptionRequested());
        }
        return false;
    }

    void failed() {
        connection.reset();
        ANTS_LOG_ALWAYS("Command history: could not update the local database");
    }

private:
    static bool isBusy(const QSqlError &error) {
        const int code = error.nativeErrorCode().toInt() & 255;
        return code == 5 || code == 6; // SQLITE_BUSY or SQLITE_LOCKED
    }

    bool removeFiles(const QString &suffix) {
        bool ok = true;
        for (const auto &file : SqliteStore::storeFiles(path)) {
            QFile f(file + suffix);
            if ((f.exists() || QFileInfo(f).isSymLink()) && !f.remove()) ok = false;
        }
        return ok;
    }

    bool recover(QSqlQuery &q, int attempt) {
        // Only a failed integrity check, SQLITE_CORRUPT or SQLITE_NOTADB.
        // A busy or full database must stay where it is.
        const int code = q.lastError().nativeErrorCode().toInt() & 255;
        if (attempt || (!q.isValid() && code != 11 && code != 26)) return false;
        q.finish();
        connection->db().close();
        if (!removeFiles(".corrupt")) return false;
        for (const auto &file : SqliteStore::storeFiles(path))
            if (QFileInfo::exists(file) && !QFile::rename(file, file + ".corrupt")) return false;
        ANTS_LOG_ALWAYS("Command history: set aside a damaged database");
        return true;
    }

    QString path;
    std::optional<SqliteStore::Connection> connection;
};

CommandLedger::CommandLedger(QString path) : m_path(std::move(path)) {}

CommandLedger::Writer *CommandLedger::writer() {
    if (!m_writer) {
        auto *thread = new QThread;
        m_writer = new Writer(m_path);
        m_writer->moveToThread(thread);
        QObject::connect(thread, &QThread::finished, m_writer, &QObject::deleteLater);
        thread->start();
    }
    return m_writer;
}

CommandLedger::~CommandLedger() {
    if (!m_writer) return;
    QThread *thread = m_writer->thread();
    QMetaObject::invokeMethod(m_writer, [thread] { thread->quit(); }, Qt::QueuedConnection);
    // Leave time for a pending SQLite busy wait before joining.
    if (!thread->wait(700)) {
        thread->requestInterruption();
        thread->quit();
        thread->wait();
    }
    delete thread;
}

void CommandLedger::record(Entry entry) {
    if (entry.command.isEmpty() || entry.command.startsWith(' ') || entry.cwd.isEmpty()) return;
    Writer *w = writer();
    if (w->queued >= kQueueLimit) return;
    ++w->queued;
    QMetaObject::invokeMethod(w, [w, entry = std::move(entry)] {
        if (!w->thread()->isInterruptionRequested() && !w->append(entry)) w->failed();
        --w->queued;
    }, Qt::QueuedConnection);
}

QFuture<bool> CommandLedger::forgetAll() {
    Writer *w = writer();
    auto result = std::make_shared<QPromise<bool>>();
    result->start();
    const auto when = QDateTime::currentMSecsSinceEpoch();
    QMetaObject::invokeMethod(w, [w, result, when] {
        const bool ok = w->forget(when);
        if (!ok) w->failed();
        result->addResult(ok);
        result->finish();
    }, Qt::QueuedConnection);
    return result->future();
}

QThread *CommandLedger::waitForWritesForTest() {
    if (!m_writer) return nullptr;
    QMetaObject::invokeMethod(m_writer, [] {}, Qt::BlockingQueuedConnection);
    return m_writer->lastWrite;
}

QJsonObject CommandLedger::history(const QString &path, const QString &root, const QJsonObject &args) {
    const QString verb = QStringLiteral("command_history");
    int limit;
    const auto error = mcp::boundedInt(args, verb, "limit", 20, 1, 100, &limit);
    if (!error.isEmpty()) return error;
    const auto cwd = args.value("cwd");
    const auto grep = args.value("grep");
    const auto failures = args.value("failed_only");
    if ((!cwd.isUndefined() && !cwd.isString()) || cwd.toString().size() > PATH_MAX)
        return mcp::refusal("bad_args", "command_history: give a folder name for cwd.");
    if ((!grep.isUndefined() && !grep.isString()) || grep.toString().size() > kTailChars)
        return mcp::refusal("bad_args", "command_history: give up to 2000 characters of text for grep.");
    if (!failures.isUndefined() && !failures.isBool())
        return mcp::refusal("bad_args", "command_history: use true or false for failed_only.");

    QString folder = root;
    if (!cwd.toString().isEmpty()) {
        const auto check = PathValidation::validatePath(cwd.toString(), root, verb, "cwd");
        folder = check.resolved;
        if (check.bad || !PathValidation::isInsideProject(root, folder) || !QFileInfo(folder).isDir())
            return mcp::refusal("bad_path", "command_history: choose a folder inside the project.");
    }
    if (root.isEmpty() || !QFileInfo(root).isDir())
        return mcp::refusal("no_project", "command_history: give the project's folder as caller_cwd.");

    const auto since = args.value("since");
    qint64 start = 0;
    if (!since.isUndefined()) {
        bool minutes = false;
        const int n = since.isString() ? since.toString().toInt(&minutes) : since.toInt(-1);
        const auto time = QDateTime::fromString(since.toString(), Qt::ISODateWithMs);
        if ((minutes || since.isDouble()) && n >= 0)
            start = QDateTime::currentMSecsSinceEpoch() - n * 60000LL;
        else if (time.isValid())
            start = time.toMSecsSinceEpoch();
        else
            return mcp::refusal("bad_args", "command_history: give minutes back or an ISO time for since.");
    }

    QJsonObject result{{"ok", true}, {"rows", QJsonArray()}, {"total_matched", 0}, {"truncated", false}};
    const auto hint = QStringLiteral("Shell integration may be off, or no commands have run yet. "
                                     "Flatpak cannot verify the shell folder, so it saves no commands.");
    if (!QFileInfo::exists(path)) {
        result["hint"] = hint;
        return result;
    }
    const auto unreadable = [] {
        return mcp::refusal("io_error", "command_history: cannot read the history. Try again after the next command.");
    };
    SqliteStore::Connection reader(path);
    if (!openReader(reader, QFileInfo(path), 100)) return unreadable();
    QSqlQuery q(reader.db());
    q.setForwardOnly(true);

    const QString prefix = folder.endsWith('/') ? folder : folder + '/';
    QString sql = QStringLiteral("SELECT command,cwd,exit_code,started_ms,duration_ms,tail FROM commands"
                                 " WHERE started_ms >= ? AND (cwd = ? OR substr(cwd,1,length(?)) = ?)");
    if (failures.toBool()) sql += " AND exit_code <> 0";
    sql += " ORDER BY started_ms DESC, id DESC";
    if (!SqliteStore::bindAndRun(q, sql, {start, folder, prefix, prefix})) return unreadable();
    QJsonArray rows;
    int total = 0;
    QStringList warnings;
    const QString needle = grep.toString();
    while (q.next()) {
        const QString command = q.value(0).toString();
        const QString tail = q.value(5).toString();
        // Qt folds Unicode case and treats %, _ and backslash literally.
        if (!needle.isEmpty() && !command.contains(needle, Qt::CaseInsensitive)
            && !tail.contains(needle, Qt::CaseInsensitive)) continue;
        if (++total > limit) continue;
        const auto started = QDateTime::fromMSecsSinceEpoch(q.value(3).toLongLong()).toUTC();
        QJsonObject row{{"command", CommandLedger::redacted(command)}, {"cwd", CommandLedger::redacted(QDir(root).relativeFilePath(q.value(1).toString()))},
                        {"exit_code", q.isNull(2) ? QJsonValue(QJsonValue::Null) : QJsonValue(q.value(2).toInt())},
                        {"started", started.toString(Qt::ISODateWithMs)}, {"duration_ms", q.value(4).toLongLong()}};
        if (q.value(2).toInt() != 0) row["tail"] = CommandLedger::redacted(tail);
        warnings.append(InjectionHint::scan(command + '\n' + tail));
        rows.append(row);
    }
    if (q.lastError().isValid()) return unreadable();
    warnings.removeDuplicates();
    if (!warnings.isEmpty()) result["possible_prompt_injection"] = QJsonArray::fromStringList(warnings);
    if (!total) result["hint"] = hint;
    result["rows"] = rows;
    result["total_matched"] = total;
    result["truncated"] = total > limit;
    return result;
}

QList<CommandLedger::Recurrence> CommandLedger::seenBefore(
        const QString &path, const QString &root, qint64 nowMs) {
    if (root.isEmpty()) return {};
    SqliteStore::Connection reader(path);
    if (!openReader(reader, QFileInfo(path), 0)) return {};
    QSqlQuery q(reader.db());
    q.setForwardOnly(true);
    const QString prefix = root.endsWith('/') ? root : root + '/';
    if (!SqliteStore::bindAndRun(q,
            "SELECT started_ms, command, exit_code, fingerprint, cwd FROM commands"
            " WHERE started_ms <= ? AND (cwd = ? OR substr(cwd,1,length(?)) = ?)"
            " AND (exit_code = 0 OR (exit_code NOT IN (0,130,143) AND tail <> '' AND length(fingerprint) = 16))"
            " ORDER BY started_ms DESC, id DESC LIMIT ?", {nowMs, root, prefix, prefix, kMaxRows}))
        return {};

    // Walking by_time backwards, the last success visited is the first after this row.
    constexpr int maxCandidates = 50, maxReported = 5;
    const qint64 cutoff = nowMs - 24 * 60 * 60 * 1000;
    QHash<QPair<QString, QString>, qint64> nextPass;
    QHash<QString, int> positions;
    QList<Recurrence> candidates;
    int matchedPrefix = 0;
    while (q.next()) {
        const auto time = q.value(0).toLongLong();
        const bool accepting = time >= cutoff && candidates.size() < maxCandidates;
        if (!accepting && matchedPrefix == candidates.size()) break;
        const auto command = [&] { return qMakePair(q.value(4).toString(), q.value(1).toString().trimmed()); };
        if (q.value(2).toInt() == 0) {
            nextPass.insert(command(), time);
            continue;
        }
        const auto key = q.value(3).toString();
        auto found = positions.find(key);
        if (found == positions.end()) {
            if (!accepting) continue;
            const auto run = command();
            // A resolved newest occurrence also rules out older copies.
            if (nextPass.contains(run)) {
                positions.insert(key, -1);
                continue;
            }
            static const QRegularExpression hex(QStringLiteral("\\A[0-9a-f]{16}\\z"));
            if (!hex.match(key).hasMatch()) continue;
            positions.insert(key, candidates.size());
            candidates.append({run.second, key, time, -1, -1});
        } else if (*found >= 0) {
            auto &hit = candidates[*found];
            const auto pass = nextPass.value(command(), -1);
            if (time >= pass || pass >= hit.lastSeenMs) continue;
            *found = -1;
            hit.failedMs = time;
            hit.passedMs = pass;
            // An unmatched newer candidate can still displace the fifth match.
            while (matchedPrefix < candidates.size() && candidates[matchedPrefix].passedMs >= 0)
                ++matchedPrefix;
            if (matchedPrefix >= maxReported) break;
        }
    }
    if (q.lastError().isValid()) return {};
    candidates.removeIf([](const Recurrence &item) { return item.passedMs < 0; });
    candidates = candidates.mid(0, maxReported);
    for (auto &hit : candidates) hit.command = CommandLedger::redacted(hit.command).replace('\n', ' ');
    return candidates;
}

namespace {
QJsonObject likelyFix(const QString &root, const CommandLedger::Recurrence &hit,
                      const QDeadlineTimer &deadline, bool &timedOut) {
    constexpr qint64 hourMs = 60 * 60 * 1000;
    const auto end = std::min(hit.lastSeenMs - 1, hit.passedMs + hourMs);
    auto git = [&](const QStringList &args) -> QByteArray {
        if (deadline.hasExpired()) return {};
        const auto result = GitWrap::runWithin(root, args, GitWrap::kStdoutCapBytes,
                                               int(deadline.remainingTime()), true);
        timedOut = result.timedOut;
        if (!result.started || result.timedOut || result.crashed || result.exitCode != 0
            || result.stdoutTruncated) return {};
        return result.stdoutBytes;
    };
    const auto log = git({"log", "--format=%ct %H", "--since=@" + QString::number(hit.failedMs / 1000),
                          "--until=@" + QString::number(end / 1000), "HEAD", "--"});
    QByteArray before, after;
    qint64 latest = -1, earliest = end + 1;
    for (const auto &line : log.split('\n')) {
        const auto space = line.indexOf(' ');
        if (space < 0) continue;
        const auto time = line.left(space).toLongLong() * 1000;
        if (time < hit.failedMs || time > end) continue;
        if (time >= hit.passedMs && time < earliest) {
            earliest = time;
            after = line.mid(space + 1);
        } else if (time < hit.passedMs && time > latest) {
            latest = time;
            before = line.mid(space + 1);
        }
    }
    const auto commit = after.isEmpty() ? before : after;
    if (commit.isEmpty()) return {};
    const auto show = git({"show", "--abbrev=10", "--format=%h%x00%s", "--name-only", "-z",
                           QString::fromLatin1(commit), "--"});
    auto parts = show.split('\0');
    if (parts.size() < 3) return {};
    const auto oneLine = [](const QByteArray &bytes) {
        return CommandLedger::redacted(QString::fromUtf8(bytes)).replace('\n', ' ').left(kCommandChars);
    };
    const auto hash = oneLine(parts.takeFirst());
    const auto subject = oneLine(parts.takeFirst());
    if (parts.last().isEmpty()) parts.removeLast();
    QJsonArray files;
    constexpr int maxFiles = 5;
    for (const auto &name : parts) {
        if (files.size() == maxFiles) break;
        files.append(oneLine(name.startsWith('\n') ? name.mid(1) : name));
    }
    QJsonObject fix{{"commit", hash}, {"subject", subject}, {"files", files}};
    if (parts.size() > maxFiles) fix["files_total"] = parts.size();
    return fix;
}
}  // namespace

QString CommandLedger::withSeenBefore(const QString &body, const QString &path, const QString &root,
                                      qint64 nowMs, int gitBudgetMs) {
    const auto hits = seenBefore(path, root, nowMs);
    if (hits.isEmpty()) return body;
    auto reply = QJsonDocument::fromJson(body.toUtf8()).object();
    if (!reply.value("ok").toBool()) return body;
    QJsonArray rows;
    QDeadlineTimer deadline(gitBudgetMs);
    auto warnings = reply.value("possible_prompt_injection").toArray();
    for (const auto &hit : hits) {
        const auto seen = QDateTime::fromMSecsSinceEpoch(hit.lastSeenMs).toUTC();
        QJsonObject row{{"command", hit.command}, {"fingerprint", hit.fingerprint},
                        {"last_seen", seen.toString(Qt::ISODateWithMs)}};
        bool timedOut = false;
        const auto fix = likelyFix(root, hit, deadline, timedOut);
        QStringList text{hit.command};
        if (timedOut || deadline.hasExpired()) {
            row["fix_lookup"] = "timed_out";
        } else if (!fix.isEmpty()) {
            row["fixed_by"] = fix;
            text << fix.value("subject").toString();
            for (const auto &file : fix.value("files").toArray()) text << file.toString();
        }
        for (const auto &kind : InjectionHint::scan(text.join('\n')))
            if (!warnings.contains(kind)) warnings.append(kind);
        rows.append(row);
    }
    if (!warnings.isEmpty()) reply["possible_prompt_injection"] = warnings;
    reply["seen_before"] = rows;
    return QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact));
}
