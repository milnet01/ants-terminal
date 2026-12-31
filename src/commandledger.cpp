#include "commandledger.h"

#include "configbackup.h"
#include "debuglog.h"
#include "injectionhint.h"
#include "mcprefusal.h"
#include "pathvalidation.h"
#include "roadmapstore.h"
#include "secretredact.h"
#include "sqlitestore.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QPromise>
#include <QSqlError>
#include <QStandardPaths>
#include <QThread>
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
        R"((?i)(?<![\w-])(--(?:password|pass|passwd|token|secret|api-key|user)(?:=| +))"
        R"(|\w*(?:pass|secret|token|key)\w*=))") + word);
    static const QRegularExpression password(QStringLiteral(
        R"((\b(?:mysql|mariadb)\b[^\n;|&]*? -p|\bsshpass\b[^\n;|&]*? -p +|\bcurl\b[^\n;|&]*? -u +))") + word);
    text.replace(options, QStringLiteral("\\1[REDACTED]"));
    text.replace(password, QStringLiteral("\\1[REDACTED]"));
}

QString clean(QString text) {
    SecretRedact::scrubCutPemHead(text);
    static const QRegularExpression controls(QStringLiteral("[\\p{Cf}\\x00-\\x09\\x0b-\\x1f\\x7f-\\x9f]"));
    static const QRegularExpression credentials(QStringLiteral("://[^/\\s\"]+@"));
    text.replace('\t', ' ');
    text.remove(controls);
    text.replace(credentials, QStringLiteral("://"));
    scrubArguments(text);
    return SecretRedact::scrub(text).text;
}

QString tailOf(QString text) {
    text = clean(text);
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
        const QString command = clean(entry.command).replace('\n', ' ').left(kCommandChars);
        if (command.trimmed().isEmpty() || command.startsWith(' ')) return true;
        if (clean(entry.cwd) != entry.cwd || clean(entry.tab) != entry.tab) return true;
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
    if (QFileInfo(path).isSymLink() || !QFileInfo(path).isFile()) return unreadable();
    SqliteStore::Connection reader(path);
    reader.db().setConnectOptions("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=100");
    if (!reader.db().open()) return unreadable();
    QSqlQuery q(reader.db());
    q.setForwardOnly(true);
    if (!q.exec("PRAGMA user_version") || !q.next() || q.value(0).toInt() != 1) return unreadable();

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
        QJsonObject row{{"command", clean(command)}, {"cwd", clean(QDir(root).relativeFilePath(q.value(1).toString()))},
                        {"exit_code", q.isNull(2) ? QJsonValue(QJsonValue::Null) : QJsonValue(q.value(2).toInt())},
                        {"started", started.toString(Qt::ISODateWithMs)}, {"duration_ms", q.value(4).toLongLong()}};
        if (q.value(2).toInt() != 0) row["tail"] = clean(tail);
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
