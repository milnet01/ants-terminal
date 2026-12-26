// ANTS-7900 — see filemap.h.

#include "filemap.h"

#include "filepurpose.h"
#include "gitwrap.h"
#include "hostexec.h"
#include "naturalorder.h"
#include "processdrain.h"

#include <QByteArray>
#include <QDeadlineTimer>
#include <QFile>
#include <QHash>
#include <QMutex>
#include <QProcess>
#include <QStringList>
#include <QThreadPool>

#include <algorithm>
#include <functional>
#include <utility>
#include <vector>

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
constexpr qint64 kMaxScanBytes = 64LL * 1024 * 1024;
constexpr qint64 kChunk = 64 * 1024;
constexpr qint64 kUncounted = -2;   // no count yet; -1 is a file that has none
// Requests a hard disk is given at once, so it can put them in its own order.
constexpr int kReaders = 16;
// One git process per this many files, up to kMaxGits.
constexpr int kFilesPerGit = 1000;
constexpr int kMaxGits = 4;
constexpr int kMaxRemembered = 200000;

// Counts lines in text that arrives in pieces.
class LineCounter {
public:
    void add(const char *data, qint64 n) {
        if (m_binary || n <= 0) return;
        // Only the start is checked: a NUL later is very rare in a file whose
        // head is clean, and checking it all doubles the work.
        const char *end = data + n;
        const char *headEnd = data + std::clamp<qint64>(kChunk - m_seen, 0, n);
        m_binary = std::find(data, headEnd, '\0') != headEnd;
        m_seen += n;
        m_lines += std::count(data, end, '\n');
        m_last = end[-1];
    }
    // An unterminated last line counts; -1 for a binary file.
    qint64 lines() const { return m_binary ? -1 : m_last == '\n' ? m_lines : m_lines + 1; }

private:
    qint64 m_seen = 0;
    qint64 m_lines = 0;
    char m_last = '\n';
    bool m_binary = false;
};

// A listed file while its numbers are gathered.
struct Pending {
    Entry entry;
    QByteArray blob;   // git's id for the contents; empty for a changed or new file
    ino_t inode = 0;
};

// What git's copies held, by blob id and file name (the purpose is read by the
// name). The id is made from the contents, so an entry never goes stale; it is
// kept until Ants closes. The project's file can still differ from the copy, so
// its size is compared.
struct Counted {
    qint64 bytes = -1;
    qint64 lines = kUncounted;
    QString purpose;
};
QMutex s_countsMutex;
QHash<QByteArray, Counted> s_counts;

QByteArray countedKey(const Pending &file) {
    return file.blob + ' ' + file.entry.path.section(QLatin1Char('/'), -1).toUtf8();
}

// Runs `work(0)` to `work(jobs - 1)`, `threads` at once, and waits.
void runAll(int jobs, int threads, const std::function<void(int)> &work) {
    if (jobs <= 0) return;
    QThreadPool pool;
    pool.setMaxThreadCount(std::min(jobs, threads));
    for (int i = 0; i < jobs; ++i) pool.start([&work, i] { work(i); });
    pool.waitForDone();
}

// Sets the size and inode of `path`. False when nothing is there: a tracked
// file since deleted. Only a regular file is left to count.
bool measure(const QString &path, Pending &file) {
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0)
        return errno != ENOENT && errno != ENOTDIR;
    if (!S_ISREG(st.st_mode)) return true;
    file.entry.bytes = st.st_size;
    file.inode = st.st_ino;
    if (st.st_size <= kMaxScanBytes) file.entry.lines = kUncounted;
    return true;
}

// Fills in the lines and purpose of `files` from git's copies. A file whose copy is missing
// or of another size is left uncounted.
void countBlobs(const QString &root, const std::vector<Pending *> &files,
                const std::atomic_bool &stop, const QDeadlineTimer &deadline) {
    QByteArray ids;
    for (const Pending *file : files) ids += file->blob + '\n';
    QProcess p;
    p.setWorkingDirectory(root);
    p.setProcessEnvironment(GitWrap::readOnlyEnvironment());
    // HostExec's guard keeps a partial clone from downloading a missing copy.
    HostExec::start(p, QStringLiteral("git"),
                    {QStringLiteral("cat-file"), QStringLiteral("--batch"),
                     QStringLiteral("--buffer")});
    if (!p.waitForStarted()) return;
    p.write(ids);
    p.closeWriteChannel();

    // The reply, in the order asked: "<id> blob <size>\n<contents>\n", or
    // "<id> missing\n".
    size_t next = 0;
    QByteArray header;
    qint64 left = -1;   // contents still to come; -1 while in a header
    bool wanted = false;
    LineCounter counter;
    QByteArray start;   // of the contents, for the purpose
    const auto onStdout = [&](const QByteArray &chunk) {
        const char *at = chunk.constData();
        const char *const end = at + chunk.size();
        while (at < end) {
            if (left < 0) {
                const char *newline = std::find(at, end, '\n');
                header.append(at, newline - at);
                if (newline == end) break;
                at = newline + 1;
                if (next == files.size()) return true;
                const QList<QByteArray> words = header.split(' ');
                header.clear();
                bool ok = false;
                const qint64 size = words.size() == 3 ? words.at(2).toLongLong(&ok) : -1;
                if (!ok) { ++next; continue; }
                left = size;
                wanted = size == files[next]->entry.bytes;
                counter = {};
                start.clear();
            }
            const qint64 n = std::min<qint64>(left, end - at);
            if (wanted) {
                counter.add(at, n);
                start.append(at, std::min<qint64>(n, FilePurpose::kHeadBytes - start.size()));
            }
            at += n;
            left -= n;
            if (left > 0 || at == end) break;
            ++at;   // the newline after the contents
            if (wanted) {
                Entry &entry = files[next]->entry;
                entry.lines = counter.lines();
                entry.purpose = FilePurpose::fromHead(entry.path, start);
            }
            ++next;
            left = -1;
        }
        return stop.load();
    };
    ProcessDrain::StreamOptions options;
    options.termGraceMs = GitWrap::kKillGraceMs;
    ProcessDrain::run(p, static_cast<int>(deadline.remainingTime()), onStdout, options);
}

void countFile(const QString &path, Entry &entry) {
    entry.lines = -1;
    // O_NOFOLLOW, O_NONBLOCK: the file may have become a link or a FIFO since
    // it was measured.
    const int fd = ::open(QFile::encodeName(path).constData(),
                          O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st{};
    QFile f;
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)
        && f.open(fd, QIODevice::ReadOnly, QFileDevice::DontCloseHandle)) {
        entry.purpose = FilePurpose::fromHead(entry.path, f.peek(FilePurpose::kHeadBytes));
        entry.lines = countLines(f);
    }
    ::close(fd);
}

// Fills in every line count still wanted, and what each file is for: remembered,
// from git, or by reading the file.
void countAll(const QString &root, std::vector<Pending> &files, Listing &out,
              const std::atomic_bool &stop) {
    const QDeadlineTimer deadline(kReadBudgetMs);
    const auto uncounted = [&files](bool withBlob) {
        std::vector<Pending *> some;
        for (Pending &file : files)
            if (file.entry.lines == kUncounted && (!withBlob || !file.blob.isEmpty()))
                some.push_back(&file);
        return some;
    };
    {
        QMutexLocker lock(&s_countsMutex);
        for (Pending *file : uncounted(true)) {
            const Counted known = s_counts.value(countedKey(*file));
            if (known.bytes != file->entry.bytes) continue;
            file->entry.lines = known.lines;
            file->entry.purpose = known.purpose;
        }
    }
    const std::vector<Pending *> blobs = uncounted(true);
    out.askedOfGit = static_cast<int>(blobs.size());
    const int gits = std::min(kMaxGits, (out.askedOfGit + kFilesPerGit - 1) / kFilesPerGit);
    runAll(gits, kMaxGits, [&](int i) {
        const auto part = [&](int n) { return blobs.begin() + blobs.size() * n / gits; };
        countBlobs(root, {part(i), part(i + 1)}, stop, deadline);
    });
    {
        QMutexLocker lock(&s_countsMutex);
        if (s_counts.size() + out.askedOfGit > kMaxRemembered) s_counts.clear();
        for (const Pending *file : blobs)
            if (file->entry.lines != kUncounted)
                s_counts.insert(countedKey(*file),
                                {file->entry.bytes, file->entry.lines, file->entry.purpose});
    }

    std::vector<Pending *> rest = uncounted(false);
    // About the order they lie on the disk.
    std::sort(rest.begin(), rest.end(),
              [](const Pending *a, const Pending *b) { return a->inode < b->inode; });
    std::atomic_int opened{0};
    runAll(static_cast<int>(rest.size()), kReaders, [&](int i) {
        if (stop || deadline.hasExpired()) return;
        countFile(root + QLatin1Char('/') + rest[i]->entry.path, rest[i]->entry);
        ++opened;
    });
    out.filesOpened = opened;
    int missed = 0;
    for (Pending *file : uncounted(false)) {
        file->entry.lines = -1;
        ++missed;
    }
    if (missed > 0)
        out.notice = QStringLiteral("Stopped after %1 seconds: %2 files have no line count")
                         .arg(kReadBudgetMs / 1000).arg(missed);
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
    if (f.size() > kMaxScanBytes) return -1;
    // Read in chunks: a project holds multi-MiB files, and counting newlines
    // needs none of them whole.
    QByteArray buf(kChunk, Qt::Uninitialized);
    LineCounter counter;
    for (qint64 n; (n = f.read(buf.data(), kChunk)) > 0 && counter.lines() >= 0;)
        counter.add(buf.constData(), n);
    return counter.lines();
}

Listing read(const QString &root, const std::atomic_bool &stop) {
    Listing out;
    const QStringList args{QStringLiteral("ls-files"), QStringLiteral("--cached"),
                           QStringLiteral("--others"), QStringLiteral("--exclude-standard"),
                           QStringLiteral("--stage"), QStringLiteral("-t"),
                           QStringLiteral("-z")};
    const auto list = [&](const QStringList &extra) {
        return GitWrap::runWithin(root, args + extra, kMaxListBytes, kGitBudgetMs,
                                  /*cLocale=*/false);
    };
    GitWrap::Result git = list({QStringLiteral("--modified")});
    // In a copied or restored project git reads every file to find the changed
    // ones. Without that, no blob id can be trusted to be the file's.
    const bool changesKnown = !git.timedOut;
    if (!changesKnown && !stop) git = list({});
    if (!git.started || git.timedOut || git.crashed || (git.exitCode != 0 && !git.stdoutTruncated)) {
        out.error = GitWrap::failureReason(git);
        return out;
    }
    QByteArray listed = git.stdoutBytes;
    // The last name of a cut listing may be half a name.
    if (git.stdoutTruncated) listed.truncate(listed.lastIndexOf('\0') + 1);

    bool tooMany = git.stdoutTruncated;
    // Each row is "<tag> <mode> <blob id> <stage>\t<name>", or "? <name>" for a
    // new file. A changed file has a second row, tagged C, and a file in a
    // merge conflict one row per side: neither is git's copy.
    std::vector<Pending> files;
    QHash<QByteArray, size_t> indexOf;
    const QList<QByteArray> rows = listed.split('\0');
    for (const QByteArray &row : rows) {
        const bool isNew = row.startsWith("? ");
        const QList<QByteArray> words = isNew ? QList<QByteArray>{}
                                              : row.left(row.indexOf('\t')).split(' ');
        QByteArray name = isNew ? row.mid(2) : row.mid(row.indexOf('\t') + 1);
        // A repository inside this one is listed as "name/".
        if (name.endsWith('/')) name.chop(1);
        if (name.isEmpty()) continue;
        if (stop) return out;
        const auto known = indexOf.constFind(name);
        if (known != indexOf.cend()) {
            files[*known].blob.clear();
            continue;
        }
        if (files.size() == kMaxFiles) { tooMany = true; break; }
        indexOf.insert(name, files.size());
        Pending file;
        file.entry.path = QFile::decodeName(name);
        if (changesKnown && words.size() == 4) file.blob = words.at(2);
        files.push_back(std::move(file));
    }
    std::erase_if(files, [&root](Pending &file) {
        return !measure(root + QLatin1Char('/') + file.entry.path, file);
    });
    countAll(root, files, out, stop);
    if (stop) return out;
    QHash<QString, QString> purposes;
    for (const Pending &file : files)
        if (!file.entry.purpose.isEmpty()) purposes.insert(file.entry.path, file.entry.purpose);
    const auto purposeOf = [&purposes](const QString &path) { return purposes.value(path); };
    out.files.reserve(static_cast<qsizetype>(files.size()));
    for (const Pending &file : files) {
        out.files.append(file.entry);
        out.files.last().purpose =
            FilePurpose::resolved(file.entry.path, file.entry.purpose, purposeOf);
    }
    if (tooMany) {
        if (!out.notice.isEmpty()) out.notice += QStringLiteral(". ");
        out.notice += QStringLiteral("Only the first %1 files are shown").arg(out.files.size());
    }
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
        leaf->purpose = file.purpose;
        leaf->files = 1;
    }
    finish(*root);
    return root;
}

void sort(Node &root, SortBy by, bool descending) {
    const QCollator collator = naturalCollator();
    // The numbers compared, in turn; none when sorting by name or purpose.
    const auto key = [by](const Node &n) -> std::pair<qint64, qint64> {
        switch (by) {
            case SortBy::Name:
            case SortBy::Purpose: return {0, 0};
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
        if (by == SortBy::Purpose && a->purpose != b->purpose) {
            if (a->purpose.isEmpty() || b->purpose.isEmpty()) return b->purpose.isEmpty();
            const int p = naturalCompare(a->purpose, b->purpose, collator);
            if (p != 0) return descending ? p > 0 : p < 0;
        }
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
