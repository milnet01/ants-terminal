// Feature-conformance test for spec.md (ANTS-6520).

#include "auditlinecache.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QTemporaryDir>

namespace {
QString writeLines(const QTemporaryDir &dir, const QString &name, int lines, int width) {
    QString path = dir.filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return {};
    const QByteArray line = QByteArray(width - 1, 'a') + '\n';
    for (int i = 0; i < lines; ++i) f.write(line);
    return path;
}
}  // namespace

// INV-1
TEST(AuditLineCache, ReadsAFileOnce) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString p = writeLines(tmp, QStringLiteral("a.txt"), 3, 10);
    AuditLineCache cache;
    const QStringList first = cache.lines(p);
    ASSERT_TRUE(QFile::remove(p));
    EXPECT_EQ(cache.lines(p), first) << "the second read went back to disk";
    EXPECT_EQ(first.size(), 4);   // three lines and the empty tail
}

// INV-2
TEST(AuditLineCache, HoldsAtMostItsCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    AuditLineCache cache;
    QString last;
    // Each file is 30,000 lines of 99 characters: about 7.6 MB as cached,
    // so twelve pass the 64 MiB cap.
    const qsizetype textBytes = 30000LL * 99 * qsizetype(sizeof(QChar));
    for (int i = 0; i < 12; ++i) {
        last = writeLines(tmp, QStringLiteral("f%1.txt").arg(i), 30000, 100);
        ASSERT_FALSE(last.isEmpty());
        ASSERT_EQ(cache.lines(last).size(), 30001);
        EXPECT_LE(cache.cachedBytes(), AuditLineCache::kMaxBytes)
            << "after file " << i << " the cache holds " << cache.cachedBytes();
        // ANTS-7313 — the cap counts bytes and per-line overhead, not characters.
        EXPECT_GT(cache.cachedBytes(), textBytes)
            << "a file's cost does not count its UTF-16 bytes and line overhead";
    }
    const qsizetype held = cache.cachedBytes();
    EXPECT_GT(held, 0) << "the file just read was not kept";
    ASSERT_TRUE(QFile::remove(last));
    EXPECT_EQ(cache.lines(last).size(), 30001) << "the file just read was not kept";
    EXPECT_EQ(cache.cachedBytes(), held);
}

// INV-3
TEST(AuditLineCache, LargeAndMissingFiles) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString big = writeLines(tmp, QStringLiteral("big.txt"),
                                   int(AuditLineCache::kMaxFileBytes / 64), 64);
    AuditLineCache cache;
    EXPECT_EQ(cache.lines(big), QStringList{QString()});
    EXPECT_TRUE(cache.lines(tmp.filePath(QStringLiteral("absent.txt"))).isEmpty());
}
