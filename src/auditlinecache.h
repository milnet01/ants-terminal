#pragma once

// ANTS-6520 — the lines of each file an audit run reads for snippets and
// inline suppressions, read from disk once per file. A file of
// kMaxFileBytes or more reads as one empty line, and one that cannot be
// opened as no lines. The cache holds at most kMaxBytes of memory, as
// lineBytes() estimates it: a file that would pass it clears the cache
// first. Its spec: tests/features/audit_line_cache/spec.md.

#include <QFile>
#include <QHash>
#include <QString>
#include <QStringList>

class AuditLineCache {
public:
    static constexpr qint64 kMaxFileBytes = 4LL * 1024 * 1024;
    static constexpr qsizetype kMaxBytes = 64LL * 1024 * 1024;
    // ANTS-7313 — the heap a cached line costs beyond its UTF-16 text: its
    // QString in the list, plus the text block's header and rounding. A
    // short line costs more here than in text.
    static constexpr qsizetype kLineOverheadBytes = qsizetype(sizeof(QString)) + 32;

    static qsizetype lineBytes(const QString &line) {
        return kLineOverheadBytes + line.size() * qsizetype(sizeof(QChar));
    }

    QStringList lines(const QString &absPath) {
        const auto it = m_files.constFind(absPath);
        if (it != m_files.constEnd()) return it.value();
        QStringList out;
        QFile f(absPath);
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray all =
                f.size() < kMaxFileBytes ? f.read(kMaxFileBytes) : QByteArray();
            out = QString::fromUtf8(all).split(QLatin1Char('\n'), Qt::KeepEmptyParts);
        }
        qsizetype bytes = 0;
        for (const QString &l : out) bytes += lineBytes(l);
        if (m_bytes + bytes > kMaxBytes) clear();   // start over at the cap
        m_files.insert(absPath, out);
        m_bytes += bytes;
        return out;
    }

    void clear() {
        m_files.clear();
        m_bytes = 0;
    }

    // Bytes held across every cached file, by lineBytes().
    qsizetype cachedBytes() const { return m_bytes; }

private:
    QHash<QString, QStringList> m_files;
    qsizetype m_bytes = 0;
};
