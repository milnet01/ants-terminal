// ANTS-7900 — see filemap.h.

#include "filemap.h"

#include "gitwrap.h"
#include "naturalorder.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <utility>

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace FileMap {

namespace {

constexpr int kMaxFiles = 50000;
constexpr int kMaxListBytes = 16 * 1024 * 1024;
constexpr int kGitBudgetMs = 10000;
constexpr int kReadBudgetMs = 20000;

// Measures `path`. False when nothing is there: a tracked file since deleted.
bool measure(const QString &path, Entry &entry) {
    // O_NOFOLLOW: a link is listed but not followed, so the map never reads
    // outside the project. O_NONBLOCK: opening a FIFO does not hang.
    const int fd = ::open(QFile::encodeName(path).constData(),
                          O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno != ENOENT && errno != ENOTDIR;
    struct stat st{};
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        entry.bytes = st.st_size;
        QFile f;
        if (f.open(fd, QIODevice::ReadOnly, QFileDevice::DontCloseHandle))
            entry.lines = countLines(f);
    }
    ::close(fd);
    return true;
}

// Adds each folder's totals from what is below it, and numbers its rows.
void finish(Node &node) {
    if (!node.folder) return;
    node.bytes = 0;
    node.lines = 0;
    for (size_t i = 0; i < node.children.size(); ++i) {
        Node &child = *node.children[i];
        finish(child);
        child.row = static_cast<int>(i);
        node.bytes += std::max<qint64>(child.bytes, 0);
        node.lines += std::max<qint64>(child.lines, 0);
        node.files += child.files;
    }
}

}  // namespace

qint64 countLines(QFile &f) {
    constexpr qint64 kMaxScanBytes = 64LL * 1024 * 1024;
    if (f.size() > kMaxScanBytes) return -1;
    // Read in chunks: a project holds multi-MiB files, and counting newlines
    // needs none of them whole.
    constexpr int kChunk = 64 * 1024;
    QByteArray buf(kChunk, Qt::Uninitialized);
    qint64 lines = 0;
    bool sawAny = false;
    char last = '\n';
    while (true) {
        const qint64 n = f.read(buf.data(), kChunk);
        if (n <= 0) break;
        const char *begin = buf.constData();
        // Only the first chunk is checked: a NUL later is very rare in a file
        // whose head is clean, and checking every chunk doubles the work.
        if (!sawAny && std::find(begin, begin + n, '\0') != begin + n) return -1;
        sawAny = true;
        lines += std::count(begin, begin + n, '\n');
        last = begin[n - 1];
    }
    return last == '\n' ? lines : lines + 1;
}

Listing read(const QString &root, const std::atomic_bool &stop) {
    Listing out;
    const GitWrap::Result git = GitWrap::runWithin(
        root,
        {QStringLiteral("ls-files"), QStringLiteral("--cached"), QStringLiteral("--others"),
         QStringLiteral("--exclude-standard"), QStringLiteral("-z")},
        kMaxListBytes, kGitBudgetMs, /*cLocale=*/false);
    if (!git.started || git.timedOut || git.crashed || (git.exitCode != 0 && !git.stdoutTruncated)) {
        out.error = GitWrap::failureReason(git);
        return out;
    }
    QByteArray listed = git.stdoutBytes;
    // The last name of a cut listing may be half a name.
    if (git.stdoutTruncated) listed.truncate(listed.lastIndexOf('\0') + 1);

    bool tooMany = git.stdoutTruncated;
    QSet<QByteArray> seen;   // a file in a merge conflict is listed once per side
    QElapsedTimer clock;
    clock.start();
    const QList<QByteArray> names = listed.split('\0');
    for (QByteArray name : names) {
        // A repository inside this one is listed as "name/".
        if (name.endsWith('/')) name.chop(1);
        if (name.isEmpty() || seen.contains(name)) continue;
        if (stop) return out;
        if (out.files.size() == kMaxFiles) { tooMany = true; break; }
        if (clock.elapsed() > kReadBudgetMs) {
            out.notice = QStringLiteral("Stopped after %1 seconds: some files are missing")
                             .arg(kReadBudgetMs / 1000);
            break;
        }
        seen.insert(name);
        Entry entry;
        entry.path = QFile::decodeName(name);
        if (measure(root + QLatin1Char('/') + entry.path, entry)) out.files.append(entry);
    }
    if (tooMany)
        out.notice = QStringLiteral("Only the first %1 files are shown").arg(out.files.size());
    return out;
}

std::unique_ptr<Node> tree(const QVector<Entry> &files) {
    auto root = std::make_unique<Node>();
    root->folder = true;
    QHash<QString, Node *> folders{{QString(), root.get()}};
    const auto add = [](Node *parent, const QString &name) {
        auto node = std::make_unique<Node>();
        node->name = name;
        node->parent = parent;
        parent->children.push_back(std::move(node));
        return parent->children.back().get();
    };
    for (const Entry &file : files) {
        const QStringList parts = file.path.split(QLatin1Char('/'));
        Node *at = root.get();
        QString path;
        for (qsizetype i = 0; i + 1 < parts.size(); ++i) {
            path += parts.at(i) + QLatin1Char('/');
            Node *&folder = folders[path];
            if (!folder) {
                folder = add(at, parts.at(i));
                folder->folder = true;
            }
            at = folder;
        }
        Node *leaf = add(at, parts.last());
        leaf->bytes = file.bytes;
        leaf->lines = file.lines;
        leaf->files = 1;
    }
    finish(*root);
    return root;
}

void sort(Node &root, SortBy by, bool descending) {
    const QCollator collator = naturalCollator();
    // The numbers compared, in turn; none when sorting by name.
    const auto key = [by](const Node &n) -> std::pair<qint64, qint64> {
        switch (by) {
            case SortBy::Name:  return {0, 0};
            case SortBy::Lines: return {n.lines, n.bytes};
            case SortBy::Bytes: return {n.bytes, 0};
            case SortBy::Files: return {n.files, 0};
        }
        return {0, 0};
    };
    const auto before = [&](const std::unique_ptr<Node> &a, const std::unique_ptr<Node> &b) {
        if (a->folder != b->folder) return a->folder;
        if (by == SortBy::Lines && (a->lines < 0) != (b->lines < 0)) return b->lines < 0;
        const auto x = key(*a), y = key(*b);
        if (x != y) return descending ? x > y : x < y;
        const int n = naturalCompare(a->name, b->name, collator);
        // Equal sizes read A to Z in either direction.
        return by == SortBy::Name && descending ? n > 0 : n < 0;
    };
    std::stable_sort(root.children.begin(), root.children.end(), before);
    for (size_t i = 0; i < root.children.size(); ++i) {
        root.children[i]->row = static_cast<int>(i);
        sort(*root.children[i], by, descending);
    }
}

}  // namespace FileMap
