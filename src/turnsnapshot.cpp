#include "turnsnapshot.h"

#include "turnstore.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cerrno>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace turnsnapshot {

void (*g_beforeWriteForTest)() = nullptr;

namespace {

// Paths are bytes from here to git and back: a file name need not be UTF-8.
using Path = QByteArray;
using Skips = QMap<Path, QString>;

constexpr qint64 kMaxFileBytes = 20LL * 1024 * 1024;
constexpr qint64 kMaxTotalBytes = 50LL * 1024 * 1024;
constexpr char kLink[] = "120000";
constexpr char kSubmodule[] = "160000";

const QString kSize = QStringLiteral("size");
const QString kUnreadable = QStringLiteral("unreadable");
const QString kRepository = QStringLiteral("repository");
const QString kFilter = QStringLiteral("filter");
const QString kIgnored = QStringLiteral("ignored");
const QString kRefused = QStringLiteral("refused");
const QString kName = QStringLiteral("name");

QStringList words(const char *text) {
    return QString::fromLatin1(text).split(QLatin1Char(' '));
}

QList<QByteArray> parts(const QByteArray &out) {
    QList<QByteArray> p = out.split('\0');
    p.removeLast();  // what follows the last NUL is no whole entry
    return p;
}

QByteArray joined(const QSet<Path> &paths) {
    QByteArray out;
    for (const Path &p : paths) out += p + '\0';
    return out;
}

// The reason `path`, or a folder above it, was skipped; empty when none was.
QString reason(const Skips &skips, const Path &path) {
    if (const auto it = skips.constFind(path); it != skips.cend()) return *it;
    for (qsizetype slash = path.indexOf('/'); slash >= 0; slash = path.indexOf('/', slash + 1))
        if (const auto it = skips.constFind(path.left(slash + 1)); it != skips.cend()) return *it;
    return {};
}

// The project's files, asked without following a link.
class Disk {
public:
    explicit Disk(const QString &root) : m_root(QFile::encodeName(root) + '/') {}

    QByteArray absolute(const Path &path) const { return m_root + path; }
    bool stat(const Path &path, struct stat *st) const {
        return ::lstat(absolute(path).constData(), st) == 0;
    }

    // The first folder above `path` that is something else, a link for one;
    // empty when all are folders or the rest does not exist.
    Path blockedAt(const Path &path) const {
        for (qsizetype slash = path.indexOf('/'); slash >= 0; slash = path.indexOf('/', slash + 1)) {
            struct stat st;
            const Path folder = path.left(slash);
            if (!stat(folder, &st)) return {};
            if (!S_ISDIR(st.st_mode)) return folder;
        }
        return {};
    }

    // The first folder above `path` this user may not look into.
    Path closedAt(const Path &path) const {
        for (qsizetype slash = path.indexOf('/'); slash >= 0; slash = path.indexOf('/', slash + 1))
            if (::access(absolute(path.left(slash)).constData(), X_OK) != 0 && errno == EACCES)
                return path.left(slash + 1);
        return {};
    }

private:
    QByteArray m_root;
};

struct Entry {
    QByteArray mode;
    QByteArray object;
};

// The files as they are now, as a git tree, with what that tree leaves out.
struct Files {
    QString tree;  // empty: could not be taken
    Skips skipped;
    QMap<Path, QString> modes;       // bits other than the usual ones
    QMap<QString, QString> usual;    // git's 644 or 755 or kFolder, and the bits most such have here
};

const QString kFolder = QStringLiteral("folder");

QString plainBits(const QString &kind) { return kind == kFolder ? QStringLiteral("755") : kind; }

class Taker {
public:
    explicit Taker(const Store &store) : m_store(store), m_disk(store.project().root) {}

    Files take() {
        Files files;
        // write-tree fails on an entry whose object the project has lost. A
        // fresh index names only what the project still knows.
        for (int attempt = 0; attempt < 2 && files.tree.isEmpty() && !m_store.outOfTime(); ++attempt) {
            if (attempt > 0) QFile::remove(m_store.indexPath());
            files = once();
        }
        return files;
    }

private:
    Files once() {
        Files files;
        if (!QFile::exists(m_store.indexPath()) && !copyProjectIndex()) return files;
        m_skipped.clear();
        m_dropped.clear();
        m_behindLink.clear();
        if (!readIndex() || !addTracked() || !readChanges() || !skipIgnored() || !skipFiltered()) return files;
        skipByFile();
        if (!updateIndex() || !readIndex()) return files;
        const GitRun tree = m_store.files(words("write-tree"));
        if (!tree.ok()) return files;
        files.tree = QString::fromLatin1(tree.out.trimmed());
        files.skipped = m_skipped;
        readModes(files);
        return files;
    }

    // The copy keeps what git knows about unchanged files, so they are not
    // read again, and its time: git compares that to find a file changed in
    // the second the index was written. It gets its name last, so one cut
    // short is not used.
    bool copyProjectIndex() {
        const QByteArray from = QFile::encodeName(m_store.project().index);
        const QString half = m_store.indexPath() + QStringLiteral(".new");
        const QByteArray to = QFile::encodeName(half);
        struct stat st;
        if (::stat(from.constData(), &st) != 0) return errno == ENOENT;
        QFile::remove(half);
        QFile::remove(half + QStringLiteral(".lock"));
        if (!QFile::copy(m_store.project().index, half)) return false;
        const struct timespec times[2] = {st.st_atim, st.st_mtim};
        return ::utimensat(AT_FDCWD, to.constData(), times, 0) == 0 && clearMarks(half)
               && QFile::rename(half, m_store.indexPath());
    }

    // A file marked assume-unchanged or skip-worktree would not be looked at.
    bool clearMarks(const QString &index) {
        const GitRun run = m_store.files(words("ls-files -z -v"), {}, index);
        if (!run.ok()) return false;
        QSet<Path> assumed, skipped;
        for (const QByteArray &line : parts(run.out)) {
            const char tag = line.at(0);
            if (tag >= 'a' && tag <= 'z') assumed << line.mid(2);
            if (tag == 'S' || tag == 's') skipped << line.mid(2);
        }
        return (assumed.isEmpty()
                || m_store.files(words("update-index -z --no-assume-unchanged --stdin"), joined(assumed), index).ok())
               && (skipped.isEmpty()
                   || m_store.files(words("update-index -z --no-skip-worktree --stdin"), joined(skipped), index).ok());
    }

    bool readIndex() {
        m_index.clear();
        m_unmerged.clear();
        const GitRun run = m_store.files(words("ls-files -z --stage"));
        if (!run.ok()) return false;
        for (const QByteArray &line : parts(run.out)) {  // <mode> <object> <stage>\t<path>
            const qsizetype tab = line.indexOf('\t');
            const Path path = line.mid(tab + 1);
            if (line.at(tab - 1) != '0') m_unmerged << path;
            m_index.insert(path, {line.left(6), line.mid(7, tab - 9)});
        }
        return true;
    }

    // Files the project tracks although it ignores them. git leaves an ignored
    // file out unless the index in use names it, so one the project added since
    // is named here too.
    bool addTracked() {
        m_tracked.clear();
        const GitRun own = m_store.plain(words("ls-files -z --stage --cached --ignored --exclude-standard"));
        if (!own.ok()) return false;
        QByteArray missing;
        for (const QByteArray &line : parts(own.out)) {
            const Path path = line.mid(line.indexOf('\t') + 1);
            m_tracked << path;
            if (!m_index.contains(path)) missing += line + '\0';
        }
        return missing.isEmpty()
               || (m_store.files(words("update-index -z --index-info"), missing).ok() && readIndex());
    }

    bool readChanges() {
        m_changed = m_unmerged;
        const GitRun run = m_store.files(words("ls-files -z --modified --others --exclude-standard"));
        if (!run.ok()) return false;
        skipClosedFolders(run.err);
        for (const Path &path : parts(run.out)) {
            if (path.endsWith('/')) m_skipped.insert(path, kRepository);
            else m_changed << path;
        }
        for (auto it = m_index.cbegin(); it != m_index.cend(); ++it) {
            // Both forms: the step may delete its .git, and then its files show.
            if (it->mode == kSubmodule) {
                m_skipped.insert(it.key(), kRepository);
                m_skipped.insert(it.key() + '/', kRepository);
            }
            // git looks through a link that took a folder's place, and finds the
            // same file there.
            if (behindLink(it.key())) m_changed << it.key();
        }
        return true;
    }

    bool behindLink(const Path &path) {
        const qsizetype slash = path.lastIndexOf('/');
        if (slash < 0) return false;
        const Path folder = path.left(slash);
        if (const auto it = m_behindLink.constFind(folder); it != m_behindLink.cend()) return *it;
        struct stat st;
        const bool behind = behindLink(folder) || (m_disk.stat(folder, &st) && !S_ISDIR(st.st_mode));
        m_behindLink.insert(folder, behind);
        return behind;
    }

    // git only warns about a folder it cannot open.
    void skipClosedFolders(const QByteArray &warnings) {
        static const QByteArray start("warning: could not open directory '");
        for (const QByteArray &line : warnings.split('\n')) {
            const qsizetype end = line.lastIndexOf("': ");
            if (!line.startsWith(start) || end < 0) continue;
            Path folder = line.mid(start.size(), end - start.size());
            if (!folder.endsWith('/')) folder += '/';
            m_skipped.insert(folder, kUnreadable);
        }
    }

    bool skipIgnored() {
        const GitRun run = m_store.files(
            words("ls-files -z --others --ignored --exclude-standard --directory"));
        if (!run.ok()) return false;
        skipClosedFolders(run.err);
        QList<Path> ignored = parts(run.out);
        std::sort(ignored.begin(), ignored.end());
        for (qsizetype i = 0; i < ignored.size(); ++i) {
            // git also names a folder that only holds ignored files, and then
            // those: that folder itself is not ignored.
            const Path &path = ignored.at(i);
            if (path.endsWith('/') && i + 1 < ignored.size() && ignored.at(i + 1).startsWith(path))
                continue;
            m_skipped.insert(path, kIgnored);
        }
        // A project inside which the stores themselves live.
        const Path stores = QFile::encodeName(
            QDir(m_store.project().root).relativeFilePath(QFileInfo(storesFolder()).canonicalFilePath()));
        if (!stores.startsWith("../")) m_skipped.insert(stores + '/', kIgnored);

        // A file an earlier snapshot holds may be ignored since. One the
        // project itself tracks is no ignored file.
        const GitRun kept = m_store.files(words("ls-files -z --cached --ignored --exclude-standard"));
        if (!kept.ok()) return false;
        for (const Path &path : parts(kept.out)) {
            struct stat st;
            if (m_tracked.contains(path) || !m_disk.stat(path, &st)) continue;
            m_skipped.insert(path, kIgnored);
            m_dropped << path;
        }
        return true;
    }

    // A large-file or encryption filter would write in the project's .git, or
    // keep one form of the file and bring back another.
    bool skipFiltered() {
        QSet<Path> all = m_changed;
        for (auto it = m_index.cbegin(); it != m_index.cend(); ++it) all << it.key();
        if (all.isEmpty()) return true;
        const GitRun run = m_store.files(words("check-attr -z --stdin filter"), joined(all));
        if (!run.ok()) return false;
        const QList<QByteArray> p = parts(run.out);  // path, "filter", value
        for (qsizetype i = 0; i + 2 < p.size(); i += 3) {
            struct stat st;
            if (p.at(i + 2) != "unspecified" && p.at(i + 2) != "unset" && m_disk.stat(p.at(i), &st))
                m_skipped.insert(p.at(i), kFilter);
        }
        return true;
    }

    void skipByFile() {
        QList<std::pair<qint64, Path>> bySize;
        for (const Path &path : std::as_const(m_changed)) {
            if (!reason(m_skipped, path).isEmpty()) continue;
            struct stat st;
            if (!m_disk.stat(path, &st)) {
                if (errno != EACCES) continue;
                const Path closed = m_disk.closedAt(path);
                m_skipped.insert(closed.isEmpty() ? path : closed, kUnreadable);
            } else if (S_ISREG(st.st_mode)) {
                if (::access(m_disk.absolute(path).constData(), R_OK) != 0)
                    m_skipped.insert(path, kUnreadable);
                else if (st.st_size > kMaxFileBytes)
                    m_skipped.insert(path, kSize);
                else
                    bySize.append({st.st_size, path});
            }
        }
        std::sort(bySize.begin(), bySize.end());
        qint64 total = 0;
        for (const auto &[size, path] : std::as_const(bySize)) {
            total += size;
            if (total > kMaxTotalBytes) m_skipped.insert(path, kSize);
        }
    }

    bool updateIndex() {
        QSet<Path> gone = m_dropped, present;
        for (const Path &path : std::as_const(m_changed)) {
            if (!reason(m_skipped, path).isEmpty()) {
                if (m_unmerged.contains(path)) gone << path;  // write-tree fails on one
                continue;
            }
            struct stat st;
            const bool file = m_disk.stat(path, &st) && (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode))
                              && !behindLink(path);
            (file ? present : gone) << path;
        }
        // Two calls: in one, git stops at a file that became a folder.
        if (!gone.isEmpty()
            && !m_store.files(words("update-index -z --force-remove --stdin"), joined(gone)).ok())
            return false;
        while (!present.isEmpty()) {
            const GitRun run = m_store.files(words("update-index -z --add --stdin"), joined(present));
            QSet<Path> refused;
            for (const Path &path : std::as_const(present))
                if (run.err.contains("Ignoring path " + path + '\n')
                    || run.err.contains("Unable to process path " + path + '\n'))
                    refused << path;
            for (const Path &path : std::as_const(refused)) m_skipped.insert(path, kRefused);
            if (run.ok()) return true;
            if (refused.isEmpty()) return false;
            present.subtract(refused);
        }
        return true;
    }

    // git keeps only whether a file is executable, and of a folder nothing.
    void readModes(Files &files) const {
        QHash<Path, std::pair<QString, QString>> bits;  // git's or kFolder, its own
        QHash<QString, QHash<QString, int>> counts;
        const auto note = [&](const Path &path, const QString &git, mode_t mode) {
            const QString own = QString::number(mode & 07777, 8);
            bits.insert(path, {git, own});
            ++counts[git][own];
        };
        struct stat st;
        for (auto it = m_index.cbegin(); it != m_index.cend(); ++it)
            if (it->mode != kLink && it->mode != kSubmodule && m_disk.stat(it.key(), &st) && S_ISREG(st.st_mode))
                note(it.key(), QString::fromLatin1(it->mode.right(3)), st.st_mode);
        for (auto it = m_behindLink.cbegin(); it != m_behindLink.cend(); ++it)
            if (m_disk.stat(it.key(), &st) && S_ISDIR(st.st_mode)) note(it.key() + '/', kFolder, st.st_mode);
        // Under a umask of 002 every file is 664: said once, not per file.
        for (auto git = counts.cbegin(); git != counts.cend(); ++git) {
            QString most = plainBits(git.key());
            for (auto own = git->cbegin(); own != git->cend(); ++own)
                if (own.value() > git->value(most)) most = own.key();
            if (most != plainBits(git.key())) files.usual.insert(git.key(), most);
        }
        for (auto it = bits.cbegin(); it != bits.cend(); ++it)
            if (it->second != files.usual.value(it->first, plainBits(it->first)))
                files.modes.insert(it.key(), it->second);
    }

    const Store &m_store;
    const Disk m_disk;
    QHash<Path, Entry> m_index;
    QSet<Path> m_unmerged;
    QSet<Path> m_tracked;  // of those git would ignore
    QSet<Path> m_changed;
    QHash<Path, bool> m_behindLink;  // each folder, and whether a link stands at or above it
    QSet<Path> m_dropped;  // index entries to take out although their file is there
    Skips m_skipped;
};

QJsonObject toJson(const QMap<Path, QString> &map) {
    QJsonObject o;
    for (auto it = map.cbegin(); it != map.cend(); ++it) o.insert(QString::fromUtf8(it.key()), it.value());
    return o;
}

QByteArray messageOf(const Files &files, const QString &session, qint64 ms, const QString &head) {
    QJsonObject o{{QStringLiteral("v"), 1},
                  {QStringLiteral("session"), session},
                  {QStringLiteral("ms"), ms},
                  {QStringLiteral("head"), head},
                  {QStringLiteral("skipped"), toJson(files.skipped)},
                  {QStringLiteral("modes"), toJson(files.modes)}};
    if (!files.usual.isEmpty()) {
        QJsonObject usual;
        for (auto it = files.usual.cbegin(); it != files.usual.cend(); ++it)
            usual.insert(it.key(), it.value());
        o.insert(QStringLiteral("usual"), usual);
    }
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QString headOf(const Store &store) {
    return QString::fromLatin1(store.plain(words("rev-parse -q --verify HEAD^{commit}")).out.trimmed());
}

// Refs are looked up by name here, never in `files`: git would look for them
// in the project's .git.
Ref find(const Store &store, const QString &name) {
    return name.startsWith(kTurns) || name.startsWith(kUndone) ? store.refs(name).value(0) : Ref();
}

bool isGone(const Entry &e) { return e.mode == "000000"; }

struct Difference {
    Path path;
    Entry from;  // may be gone
    Entry to;
    char status = 'M';  // A, D, M or T, going from the first tree to the second
};

// False when git could not compare them.
bool compare(const Store &store, const QString &from, const QString &to, QList<Difference> &out) {
    const GitRun run = store.files(words("diff-tree -r -z --raw --no-renames --no-abbrev") << from << to);
    if (!run.ok()) return false;
    const QList<QByteArray> p = parts(run.out);  // :<mode> <mode> <object> <object> <status>, path
    for (qsizetype i = 0; i + 1 < p.size(); i += 2) {
        const QList<QByteArray> f = p.at(i).mid(1).split(' ');
        if (f.size() != 5) return false;
        out.append({p.at(i + 1), {f.at(0), f.at(2)}, {f.at(1), f.at(3)}, f.at(4).at(0)});
    }
    return true;
}

QString named(const QList<Path> &paths) {
    constexpr qsizetype most = 5;
    QStringList names;
    for (const Path &p : paths.first(std::min(most, paths.size()))) names << QString::fromUtf8(p);
    QString text = names.join(QStringLiteral(", "));
    if (paths.size() > most) text += QStringLiteral(" and %1 more").arg(paths.size() - most);
    return text;
}

QString busy() { return QObject::tr("The kept copies are in use. Try again in a moment."); }
QString cannotRead() { return QObject::tr("Git could not read the files as they are now."); }
QString noCopy() { return QObject::tr("That copy is no longer kept."); }
QString noProject() {
    return QObject::tr("This folder is not in a Git project whose files Ants can copy.");
}

// Long enough for a big project; a snapshot holds the lock for seconds.
QDeadlineTimer patience() { return QDeadlineTimer(5 * 60 * 1000); }

// One set of files to write and remove: from `now`, which is what is on disk,
// to the same files with `changes` made.
class Restorer {
public:
    Restorer(Store &store, Files now, QList<Difference> changes, QByteArray message)
        : m_store(store), m_disk(store.project().root), m_now(std::move(now)),
          m_changes(std::move(changes)), m_message(std::move(message)) {
        for (const Difference &d : std::as_const(m_changes))
            if (d.status == 'D') m_removed << d.path;
    }

    // Each returns the reason it cannot go on; empty means it can.
    QString check() const {
        if (const QString e = objectsMissing(); !e.isEmpty()) return e;
        return blocked();
    }

    QString buildTarget() {
        const QString index = m_store.indexPath() + QStringLiteral(".target");
        QFile::remove(index);
        QByteArray removals, additions;
        for (const Difference &d : std::as_const(m_changes)) {
            // A changed kind goes too: the old entry may be in the new one's way.
            if (d.status == 'D') removals += "0 " + d.to.object + '\t' + d.path + '\0';
            else additions += d.to.mode + ' ' + d.to.object + '\t' + d.path + '\0';
        }
        m_entries = removals + additions;
        const QStringList tree = words("read-tree") << m_now.tree;
        const bool ok = m_store.files(tree, {}, index).ok()
                        && m_store.files(words("update-index -z --index-info"), m_entries, index).ok();
        const GitRun run = ok ? m_store.files(words("write-tree"), {}, index) : GitRun();
        QFile::remove(index);
        m_target = QString::fromLatin1(run.out.trimmed());
        return run.ok() ? QString() : QObject::tr("Git could not prepare the files to go back to.");
    }

    // Keeps both versions, and gives the ref's name through `undone`.
    QString keepBoth(const QString &label, QString *undone) const {
        const QString target = m_store.commit(m_target, "{}");
        const QString commit =
            target.isEmpty() ? QString() : m_store.commit(m_now.tree, m_message, target);
        const qint64 ms = QDateTime::currentMSecsSinceEpoch();
        for (int i = 0; !commit.isEmpty() && i < 100; ++i) {  // two in one millisecond
            *undone = kUndone + QStringLiteral("%1-%2").arg(ms + i, 13, 10, QLatin1Char('0')).arg(label);
            if (!m_store.addRef(*undone, commit)) continue;
            // On the disk, not only in memory: the write may be the last thing
            // before the power fails.
            if (m_store.flush()) return {};
            m_store.dropRefs({*undone});
            break;
        }
        undone->clear();
        return QObject::tr("Nothing was changed: a copy of the files as they are now could not be kept.");
    }

    // `modes` and `usual` are the bits the files had. `untouched` is set when
    // no file was written.
    QString write(const QJsonObject &modes, const QJsonObject &usual, bool *untouched) {
        if (g_beforeWriteForTest) g_beforeWriteForTest();
        // Again, as close to the write as can be: git overwrites an ignored file
        // without a word.
        if (const QString e = blocked(); !e.isEmpty()) return *untouched = true, e;
        refreshIndex();
        const QSet<Path> folders = newFolders();
        // Stopping git halfway would leave a mix.
        m_store.setDeadline(QDeadlineTimer(QDeadlineTimer::Forever));
        const GitRun run = m_store.write(words("read-tree -m -u") << m_now.tree << m_target);
        if (!run.ok()) {
            *untouched = refusedToStart(run.err);
            if (!*untouched) noteWritten();
            return QObject::tr("Git stopped: %1")
                .arg(QString::fromUtf8(run.err.trimmed().split('\n').constFirst()));
        }
        QList<Path> closed;
        const auto set = [&](const Path &path, const QString &kind) {
            const QString name = QString::fromUtf8(kind == kFolder ? path + '/' : path);
            const QString bits = modes.value(name).toString(usual.value(kind).toString(plainBits(kind)));
            const int fd = ::open(m_disk.absolute(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            if (fd < 0 || ::fchmod(fd, bits.toUInt(nullptr, 8)) != 0) closed << path;
            if (fd >= 0) ::close(fd);
        };
        for (const Difference &d : std::as_const(m_changes))
            if (d.status != 'D' && d.to.mode != kLink) set(d.path, QString::fromLatin1(d.to.mode.right(3)));
        for (const Path &folder : folders) set(folder, kFolder);
        if (closed.isEmpty()) return {};
        return QObject::tr("The files went back, but who may open these could not be set: %1").arg(named(closed));
    }

private:
    // Without the present version's objects, nothing could be put back.
    QString objectsMissing() const {
        QByteArray wanted;
        for (const Difference &d : m_changes)
            for (const Entry &e : {d.from, d.to})
                if (!isGone(e)) wanted += e.object + '\n';
        const GitRun run = m_store.files(words("cat-file --batch-check"), wanted);
        if (run.ok() && !run.out.contains(" missing\n")) return {};
        return QObject::tr("Nothing was changed: Git has lost a version of these files.");
    }

    QString blocked() const {
        QList<Path> paths;
        for (const Difference &d : m_changes)
            if (d.status != 'D')
                if (const Path in = inTheWay(d); !in.isEmpty() && !paths.contains(in)) paths << in;
        if (paths.isEmpty()) return {};
        return QObject::tr("Nothing was changed: something that would be lost is in the way: %1").arg(named(paths));
    }

    // The folders git is about to make.
    QSet<Path> newFolders() const {
        QSet<Path> out;
        for (const Difference &d : m_changes) {
            if (d.status == 'D') continue;
            for (qsizetype slash = d.path.lastIndexOf('/'); slash > 0; slash = d.path.lastIndexOf('/', slash - 1)) {
                struct stat st;
                const Path folder = d.path.left(slash);
                if (out.contains(folder) || (m_disk.stat(folder, &st) && S_ISDIR(st.st_mode))) break;
                out << folder;
            }
        }
        return out;
    }

    // git stopped halfway and left the index as it was. Tell it what each file
    // was to become: one that was written then counts as unchanged, however
    // big it is, and the others as changed.
    void noteWritten() const {
        m_store.files(words("update-index -z --index-info"), m_entries);
        refreshIndex();
    }

    // read-tree goes by a file's times alone, and refuses one that was written
    // again with the same content. This notes the new times of such a file, and
    // leaves one with other content as changed.
    void refreshIndex() const { m_store.files(words("update-index -q --refresh")); }

    Path inTheWay(const Difference &d) const {
        const Path above = m_disk.blockedAt(d.path);
        if (!above.isEmpty()) return m_removed.contains(above) ? Path() : above;
        struct stat st;
        // Anything but 'A' is in the current tree under this very name.
        if (d.status != 'A' || !m_disk.stat(d.path, &st)) return {};
        return S_ISDIR(st.st_mode) ? keptIn(d.path) : d.path;
    }

    // The first thing in a folder that is not chosen for removal.
    Path keptIn(const Path &folder) const {
        const QDir dir(QFile::decodeName(m_disk.absolute(folder)));
        const QStringList names =
            dir.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        // An empty folder holds nothing to lose; one that cannot be read may.
        if (names.isEmpty())
            return ::access(m_disk.absolute(folder).constData(), R_OK | X_OK) == 0 ? Path() : folder + '/';
        for (const QString &name : names) {
            const Path path = folder + '/' + QFile::encodeName(name);
            struct stat st;
            if (!m_disk.stat(path, &st)) return path;
            if (S_ISDIR(st.st_mode)) {
                if (const Path kept = keptIn(path); !kept.isEmpty()) return kept;
            } else if (!m_removed.contains(path)) {
                return path;
            }
        }
        return {};
    }

    // git checks every file before it writes the first one.
    static bool refusedToStart(const QByteArray &err) {
        static const QRegularExpression re(QStringLiteral(
            "^error: (Entry '.*' not uptodate|Untracked working tree file '|Updating '.*' would lose)"));
        return re.match(QString::fromUtf8(err)).hasMatch();
    }

    Store &m_store;
    const Disk m_disk;
    const Files m_now;
    const QList<Difference> m_changes;
    const QByteArray m_message;
    QSet<Path> m_removed;
    QByteArray m_entries;  // m_changes, as update-index reads them
    QString m_target;
};

Outcome failed(const QString &why) { return {{}, why}; }

QJsonObject messageObject(const QByteArray &message) { return QJsonDocument::fromJson(message).object(); }

}  // namespace

Taking fromHookPayload(const QByteArray &json, qint64 nowMs) {
    static const QRegularExpression sessionId(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    Taking t;
    const QString session = o.value(QStringLiteral("session_id")).toString();
    // A helper's prompt is no step of the user's.
    if (!o.value(QStringLiteral("agent_id")).toString().isEmpty() || !sessionId.match(session).hasMatch())
        return t;
    t.cwd = o.value(QStringLiteral("cwd")).toString();
    t.session = session;
    t.ms = nowMs;
    return t;
}

TakeResult take(const Taking &what) {
    TakeResult result;
    const QDeadlineTimer deadline(what.budgetMs);
    if (what.cwd.isEmpty() || what.session.isEmpty()) return {Taken::NotHere, false};
    const std::optional<Project> project = projectAt(what.cwd, deadline);
    if (!project) return {deadline.hasExpired() ? Taken::TimeUp : Taken::NotHere, false};
    Store store(*project, deadline);
    if (!store.open(Store::Open::Create)) return {deadline.hasExpired() ? Taken::TimeUp : Taken::Failed, false};
    if (store.paused(what.ms)) return {Taken::Paused, false};

    const Files files = Taker(store).take();
    if (!files.tree.isEmpty()) {
        const QString commit =
            store.commit(files.tree, messageOf(files, what.session, what.ms, headOf(store)));
        const QString name = kTurns
                             + QStringLiteral("%1-%2").arg(what.ms, 13, 10, QLatin1Char('0')).arg(what.session);
        if (!commit.isEmpty() && store.addRef(name, commit)) result.taken = Taken::Yes;
    }
    if (result.taken == Taken::Yes) {
        store.noteTaken();
        result.pruneDue = store.dropOldRefs(what.ms);
    } else if (deadline.hasExpired()) {
        result.taken = Taken::TimeUp;
        store.noteTimeUp(what.ms);
    }
    return result;
}

void prune(const QString &root, qint64 nowMs) {
    const QDeadlineTimer deadline = patience();
    const std::optional<Project> project = projectAt(root, deadline);
    if (!project) return;
    Store store(*project, deadline);
    if (store.open(Store::Open::Existing)) store.prune(nowMs);
}

Kept kept(const QString &root, qint64 nowMs) {
    Kept out;
    const QDeadlineTimer deadline = patience();
    const std::optional<Project> project = projectAt(root, deadline);
    if (!project) return out.error = noProject(), out;
    Store store(*project, deadline);
    if (!store.exists()) return out;  // no copy yet
    if (!store.open(Store::Open::Existing)) return out.error = busy(), out;
    out.paused = store.paused(nowMs);
    for (auto [prefix, copies] : {std::pair{&kTurns, &out.steps}, {&kUndone, &out.restores}})
        for (const Ref &ref : store.refs(*prefix)) copies->append({ref.name, ref.label(), ref.ms(), {}, {}});
    return out;
}

Plan plan(const QString &root, const Snapshot &from) {
    Plan p;
    p.from = from;
    const QDeadlineTimer deadline = patience();
    const std::optional<Project> project = projectAt(root, deadline);
    if (!project) return p.error = noProject(), p;
    Store store(*project, deadline);
    if (!store.open(Store::Open::Existing)) return p.error = store.exists() ? busy() : noCopy(), p;
    const Ref copy = find(store, from.id);
    const QJsonObject message = messageObject(store.message(copy));
    if (copy.name.isEmpty() || message.value(QStringLiteral("v")).toInt() != 1) return p.error = noCopy(), p;
    const Files now = Taker(store).take();
    if (now.tree.isEmpty()) return p.error = cannotRead(), p;
    QList<Difference> changes, restored;
    if (!compare(store, copy.tree, now.tree, changes)) return p.error = noCopy(), p;
    if (copy.name.startsWith(kUndone)) {
        if (!compare(store, copy.tree, copy.commit + QStringLiteral("^1^{tree}"), restored))
            return p.error = noCopy(), p;
        QHash<Path, Entry> present;
        for (const Difference &d : std::as_const(changes)) present.insert(d.path, d.to);
        for (const Difference &d : std::as_const(restored))
            if (const auto it = present.constFind(d.path); it != present.cend())
                if (isGone(*it) || (it->object == d.to.object && it->mode == d.to.mode))
                    p.restored << QString::fromUtf8(d.path);
    }
    p.root = project->root;
    p.head = headOf(store);
    p.seen = now.tree;
    p.from.head = message.value(QStringLiteral("head")).toString();

    Skips then;
    const QJsonObject skipped = message.value(QStringLiteral("skipped")).toObject();
    for (auto it = skipped.begin(); it != skipped.end(); ++it) {
        p.from.skipped.insert(it.key(), it->toString());
        then.insert(it.key().toUtf8(), it->toString());
    }

    const Disk disk(p.root);
    const auto gone = [&disk](const Path &path) {
        struct stat st;
        return !disk.stat(path, &st) && errno != EACCES;
    };
    QSet<Path> listed;
    for (const Difference &d : std::as_const(changes)) {
        Row row;
        row.path = QString::fromUtf8(d.path);
        row.change = d.status == 'A'   ? Change::IsRemoved
                     : d.status == 'D' ? Change::ComesBack
                                       : Change::ChangesBack;
        row.why = reason(then, d.path);
        if (row.why.isEmpty()) row.why = reason(now.skipped, d.path);
        if (row.why.isEmpty() && (d.from.mode == kSubmodule || d.to.mode == kSubmodule)) row.why = kRepository;
        // The window and the snapshot's record hold text, not bytes.
        if (row.why.isEmpty() && row.path.toUtf8() != d.path) row.why = kName;
        // git may ignore a file now that is still there.
        if (!row.why.isEmpty() && row.change == Change::ComesBack && !gone(d.path)) row.change = Change::ChangesBack;
        listed << d.path;
        p.rows.append(row);
    }

    // What has no copy on one side may differ in neither tree. Say what is gone
    // now, and what was changed or made since, but not of what git ignores.
    const auto tell = [&](const Skips &skips, const Path &path, Change change) {
        const bool twin = path.endsWith('/') && skips.contains(path.chopped(1));  // a submodule has both
        if (skips.value(path) != kIgnored && !twin && !listed.contains(path))
            p.rows.append({QString::fromUtf8(path), change, skips.value(path)});
    };
    for (auto it = then.cbegin(); it != then.cend(); ++it)
        if (gone(it.key())) tell(then, it.key(), Change::ComesBack);
    for (auto it = now.skipped.cbegin(); it != now.skipped.cend(); ++it)
        if (reason(then, it.key()).isEmpty()) tell(now.skipped, it.key(), Change::ChangesBack);
    return p;
}

Outcome restore(const QString &root, const Plan &plan, const QStringList &paths) {
    QSet<Path> chosen;
    const QSet<QString> asked(paths.cbegin(), paths.cend());
    for (const Row &row : plan.rows)
        if (row.why.isEmpty() && asked.contains(row.path)) chosen << row.path.toUtf8();
    if (chosen.isEmpty() || chosen.size() != asked.size())
        return failed(QObject::tr("Nothing was changed: not every file chosen can go back."));

    const QDeadlineTimer deadline = patience();
    const std::optional<Project> project = projectAt(root, deadline);
    if (!project) return failed(noProject());
    Store store(*project, deadline);
    if (!store.open(Store::Open::Existing)) return failed(busy());
    const Ref copy = find(store, plan.from.id);
    if (copy.name.isEmpty()) return failed(noCopy());

    const Files now = Taker(store).take();
    QList<Difference> since;
    if (now.tree.isEmpty() || !compare(store, plan.seen, now.tree, since)) return failed(cannotRead());
    QList<Path> changed;
    for (const Difference &d : std::as_const(since))
        if (chosen.contains(d.path)) changed << d.path;
    for (const Path &path : std::as_const(chosen))
        if (!changed.contains(path) && !reason(now.skipped, path).isEmpty()) changed << path;
    if (!changed.isEmpty())
        return failed(QObject::tr("Nothing was changed: these files changed since you looked: %1").arg(named(changed)));

    QList<Difference> changes;
    if (!compare(store, now.tree, copy.tree, changes)) return failed(noCopy());
    changes.removeIf([&chosen](const Difference &d) { return !chosen.contains(d.path); });
    const QJsonObject from = messageObject(store.message(copy));
    const QByteArray message =
        messageOf(now, plan.from.session, QDateTime::currentMSecsSinceEpoch(), headOf(store));
    Restorer restorer(store, now, changes, message);
    if (const QString e = restorer.check(); !e.isEmpty()) return failed(e);
    if (const QString e = restorer.buildTarget(); !e.isEmpty()) return failed(e);
    Outcome outcome;
    const QString label = copy.name.startsWith(kUndone) ? kOfRestore : kOfStep;
    if (const QString e = restorer.keepBoth(label, &outcome.undone); !e.isEmpty()) return failed(e);
    bool untouched = false;
    outcome.error = restorer.write(from.value(QStringLiteral("modes")).toObject(),
                                   from.value(QStringLiteral("usual")).toObject(), &untouched);
    if (untouched && store.dropRefs({outcome.undone})) outcome.undone.clear();
    return outcome;
}

Snapshot before(const QList<Snapshot> &snapshots, const QString &session, const QList<StepTimes> &steps,
                qsizetype index) {
    constexpr qint64 kEarlyMs = 500;  // the hook may start before the prompt is written down
    if (index < 0 || index >= steps.size()) return {};
    const StepTimes &step = steps.at(index);
    qint64 earlierCall = 0;
    for (qsizetype i = 0; i < index; ++i) earlierCall = std::max(earlierCall, steps.at(i).lastCallMs);
    qint64 end = step.firstCallMs;
    if (end == 0) end = index + 1 < steps.size() ? steps.at(index + 1).startedMs - 1 : 0;
    Snapshot best;
    for (const Snapshot &s : snapshots)
        if (s.session == session && s.ms >= step.startedMs - kEarlyMs && s.ms > earlierCall
            && (end == 0 || s.ms <= end) && s.ms > best.ms)
            best = s;
    return best;
}

}  // namespace turnsnapshot
