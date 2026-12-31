// The connection and file helpers that the small SQLite stores share.

#pragma once

#include "secureio.h"

#include <QSqlDatabase>
#include <QSqlQuery>
#include <QVariant>
#include <atomic>

namespace SqliteStore {

// One QSqlDatabase per call, named uniquely: two threads must not share one.
class Connection {
public:
    explicit Connection(const QString &path) {
        static std::atomic<quint64> counter{0};
        m_name = QStringLiteral("ants_store_%1").arg(counter.fetch_add(1));
        m_db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_name);
        m_db.setDatabaseName(path);
    }
    ~Connection() {
        m_db.close();
        m_db = QSqlDatabase();
        QSqlDatabase::removeDatabase(m_name);
    }
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;
    QSqlDatabase &db() { return m_db; }

private:
    QString m_name;
    QSqlDatabase m_db;
};

inline bool bindAndRun(QSqlQuery &q, const QString &sql, const QVariantList &binds = {}) {
    if (!q.prepare(sql))
        return false;
    for (const QVariant &v : binds)
        q.addBindValue(v);
    return q.exec();
}

inline QStringList storeFiles(const QString &path) {
    return {path, path + QStringLiteral("-wal"), path + QStringLiteral("-shm")};
}

// The store's files that exist and could not be made owner-only.
inline QStringList unsecuredFiles(const QString &path) {
    QStringList bad;
    for (const QString &f : storeFiles(path)) {
        if (QFileInfo::exists(f) && !setOwnerOnlyPerms(f))
            bad << f;
    }
    return bad;
}

}  // namespace SqliteStore
