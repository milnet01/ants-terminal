#include "turnstore.h"

#include "gitwrap.h"
#include "hostexec.h"
#include "processdrain.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QThread>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace turnsnapshot {
namespace {

constexpr qsizetype kErrorCap = 1024 * 1024;  // skipped folders are read from it
constexpr int kMaxRefs = 200;
constexpr qint64 kDayMs = 24LL * 60 * 60 * 1000;
constexpr qint64 kMaxAgeMs = 7 * kDayMs;
constexpr qint64 kMaxStoreBytes = 1024LL * 1024 * 1024;
constexpr int kTimeUpsBeforePause = 3;
constexpr qint64 kPauseMs = 60LL * 60 * 1000;

QProcessEnvironment environment() {
    QProcessEnvironment env = GitWrap::readOnlyEnvironment();
    // Some of git's messages are read here, so they come untranslated.
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    // `git replace` would put another object's content in a file.
    env.insert(QStringLiteral("GIT_NO_REPLACE_OBJECTS"), QStringLiteral("1"));
    return env;
}

GitRun runGit(const QString &dir, const QStringList &args, const QProcessEnvironment &env,
              const QByteArray &input, const QDeadlineTimer &deadline, bool closedToOthers = false) {
    GitRun r;
    if (deadline.hasExpired()) {
        r.timedOut = true;
        return r;
    }
    QProcess p;
    p.setWorkingDirectory(dir);
    p.setProcessEnvironment(env);
    if (closedToOthers) p.setChildProcessModifier([] { ::umask(077); });
    HostExec::start(p, QStringLiteral("git"), args);
    if (!p.waitForStarted(static_cast<int>(deadline.remainingTime()))) {
        r.timedOut = deadline.hasExpired();
        return r;
    }
    p.write(input);
    p.closeWriteChannel();
    ProcessDrain::Result out =
        ProcessDrain::run(p, static_cast<int>(deadline.remainingTime()), -1,
                          ProcessDrain::Keep::Head, GitWrap::kKillGraceMs, kErrorCap);
    r.timedOut = out.timedOut;
    r.out = std::move(out.bytes);
    r.err = std::move(out.stderrBytes);
    // Folders git could not open are named there, so a cut list is no answer.
    if (!r.timedOut && p.exitStatus() == QProcess::NormalExit && r.err.size() < kErrorCap)
        r.code = p.exitCode();
    return r;
}

// git reads a path in quotes with C escapes, so one holding a colon stays whole.
QByteArray quoted(const QString &path) {
    QByteArray p = QFile::encodeName(path);
    p.replace('\\', "\\\\").replace('"', "\\\"");
    return '"' + p + '"';
}

QByteArray readAll(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool writeIfChanged(const QString &path, const QByteArray &bytes) {
    if (readAll(path) == bytes) return true;
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit();
}

bool privateFolder(const QString &path) {
    const QByteArray p = QFile::encodeName(path);
    struct stat st;
    if (::mkdir(p.constData(), 0700) != 0
        && (::lstat(p.constData(), &st) != 0 || !S_ISDIR(st.st_mode)))
        return false;
    return ::chmod(p.constData(), 0700) == 0;
}

qint64 bytesUnder(const QString &folder) {
    qint64 total = 0;
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

QString pauseFile(const QString &dir) { return dir + QStringLiteral("/slow"); }
QString pruneFile(const QString &dir) { return dir + QStringLiteral("/pruned"); }

}  // namespace

std::optional<Project> projectAt(const QString &dir, const QDeadlineTimer &deadline) {
    const QProcessEnvironment env = environment();
    // git answers with paths relative to the folder it ran in, links resolved.
    const QString here = QFileInfo(dir).canonicalFilePath();
    if (here.isEmpty()) return {};
    const GitRun where = runGit(here,
                                {QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel"),
                                 QStringLiteral("--git-path"), QStringLiteral("objects"),
                                 QStringLiteral("--git-path"), QStringLiteral("index"),
                                 QStringLiteral("--show-object-format")},
                                env, {}, deadline);
    if (!where.ok()) return {};
    // A folder name holding a line break gives more lines, and no answer.
    const QStringList lines = QFile::decodeName(where.out).split(QLatin1Char('\n'));
    if (lines.size() != 5) return {};
    Project p;
    p.root = QFileInfo(lines.at(0)).canonicalFilePath();
    if (p.root.isEmpty()) return {};
    p.objects = QFileInfo(QDir(here).absoluteFilePath(lines.at(1))).canonicalFilePath();
    p.index = QDir::cleanPath(QDir(here).absoluteFilePath(lines.at(2)));
    p.sha256 = lines.at(3) == QLatin1String("sha256");
    const GitRun sparse = runGit(here,
                                 {QStringLiteral("config"), QStringLiteral("--type=bool"),
                                  QStringLiteral("--get"), QStringLiteral("core.sparseCheckout")},
                                 env, {}, deadline);
    if (sparse.timedOut || sparse.out.trimmed() == "true") return {};
    return p;
}

qint64 Ref::ms() const {
    return name.section(QLatin1Char('/'), 2, 2).section(QLatin1Char('-'), 0, 0).toLongLong();
}

QString Ref::label() const { return name.section(QLatin1Char('/'), 2, 2).section(QLatin1Char('-'), 1); }

QString storesFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
           + QStringLiteral("/ants-terminal/turns");
}

QString storeFolder(const QString &root) {
    const QByteArray hash =
        QCryptographicHash::hash(QFile::encodeName(root), QCryptographicHash::Sha256).toHex();
    return storesFolder() + QLatin1Char('/') + QString::fromLatin1(hash.left(16));
}

Store::Store(Project project, QDeadlineTimer deadline)
    : m_project(std::move(project)), m_deadline(deadline), m_dir(storeFolder(m_project.root)) {}

Store::~Store() {
    if (m_lockFd >= 0) ::close(m_lockFd);
}

bool Store::lock() {
    const QByteArray path = QFile::encodeName(m_dir + QStringLiteral("/lock"));
    for (;;) {
        const int fd = ::open(path.constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) return false;
        while (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
            if (m_deadline.hasExpired()) {
                ::close(fd);
                return false;
            }
            QThread::msleep(20);
        }
        // deleteOldStores may have removed the folder while this waited.
        struct stat held, named;
        if (::fstat(fd, &held) == 0 && ::stat(path.constData(), &named) == 0
            && held.st_ino == named.st_ino && held.st_dev == named.st_dev) {
            m_lockFd = fd;
            return true;
        }
        ::close(fd);
    }
}

bool Store::create() {
    if (!QDir().mkpath(QFileInfo(storesFolder()).path()) || !privateFolder(storesFolder())
        || !privateFolder(m_dir))
        return false;
    return lock();
}

QByteArray Store::identity() const {
    return QFile::encodeName(m_project.root) + (m_project.sha256 ? "\nsha256\n" : "\n");
}

// `root` is written last, so a store without it was cut short. One of another
// kind belonged to a project that was here before.
bool Store::exists() const { return readAll(m_dir + QStringLiteral("/root")) == identity(); }

bool Store::open(Open how) {
    if (how == Open::Existing ? !exists() || !lock() : !create()) return false;
    const QString git = m_dir + QStringLiteral("/git");
    if (!exists()) {
        if (how == Open::Existing) return false;
        QDir(git).removeRecursively();
        // No template: a user's template may hold hooks.
        QStringList init{QStringLiteral("init"), QStringLiteral("-q"), QStringLiteral("--bare"),
                         QStringLiteral("--template=")};
        if (m_project.sha256) init << QStringLiteral("--object-format=sha256");
        if (!runGit(m_dir, init << git, environment(), {}, m_deadline).ok()) return false;
        if (!QDir(git).mkpath(QStringLiteral("objects/info"))) return false;
    }
    if (!writeIfChanged(git + QStringLiteral("/objects/info/alternates"),
                        quoted(m_project.objects) + '\n'))
        return false;
    // No git holds it: this has the lock. A stopped one can leave it behind.
    QFile::remove(indexPath() + QStringLiteral(".lock"));
    return writeIfChanged(m_dir + QStringLiteral("/root"), identity());
}

QProcessEnvironment Store::fileEnvironment(const QString &index) const {
    QProcessEnvironment env = environment();
    env.insert(QStringLiteral("GIT_INDEX_FILE"), index.isEmpty() ? indexPath() : index);
    env.insert(QStringLiteral("GIT_OBJECT_DIRECTORY"), m_dir + QStringLiteral("/git/objects"));
    env.insert(QStringLiteral("GIT_ALTERNATE_OBJECT_DIRECTORIES"),
               QFile::decodeName(quoted(m_project.objects)));
    return env;
}

// Without the first, git writes a shared index into the project's .git. Without
// the second, one file with other line endings stops the run. Without the third,
// a file git wrote or added is never looked at again.
QStringList Store::fileSettings() const {
    return {QStringLiteral("-c"), QStringLiteral("core.splitIndex=false"),
            QStringLiteral("-c"), QStringLiteral("core.safecrlf=false"),
            QStringLiteral("-c"), QStringLiteral("core.ignoreStat=false"),
            QStringLiteral("-c"), QStringLiteral("submodule.recurse=false")};
}

GitRun Store::files(const QStringList &args, const QByteArray &input, const QString &index) const {
    return runGit(m_project.root, fileSettings() + args, fileEnvironment(index), input, m_deadline);
}

GitRun Store::write(const QStringList &args) const {
    return runGit(m_project.root, fileSettings() + args, fileEnvironment({}), {}, m_deadline, true);
}

GitRun Store::own(const QStringList &args, const QByteArray &input) const {
    // commit-tree fails where the user has set no name and address.
    const QStringList settings{QStringLiteral("--git-dir=") + m_dir + QStringLiteral("/git"),
                               QStringLiteral("-c"), QStringLiteral("user.name=Ants Terminal"),
                               QStringLiteral("-c"), QStringLiteral("user.email=ants@localhost"),
                               QStringLiteral("-c"), QStringLiteral("i18n.commitEncoding=UTF-8")};
    return runGit(m_project.root, settings + args, environment(), input, m_deadline);
}

GitRun Store::plain(const QStringList &args) const {
    return runGit(m_project.root, args, environment(), {}, m_deadline);
}

// Without their messages: each names every ignored file.
QList<Ref> Store::refs(const QString &prefix) const {
    const GitRun run = own({QStringLiteral("for-each-ref"), QStringLiteral("--sort=-refname"),
                            QStringLiteral("--format=%(refname) %(objectname) %(tree)"), prefix});
    QList<Ref> out;
    if (!run.ok()) return out;
    for (const QString &line : QString::fromUtf8(run.out).split(QLatin1Char('\n')))
        if (const QStringList f = line.split(QLatin1Char(' ')); f.size() == 3) out.append({f.at(0), f.at(1), f.at(2)});
    return out;
}

QByteArray Store::message(const Ref &ref) const {
    return own({QStringLiteral("for-each-ref"), QStringLiteral("--format=%(contents:subject)"), ref.name}).out;
}

QString Store::commit(const QString &tree, const QByteArray &message, const QString &parent) const {
    QStringList args{QStringLiteral("commit-tree"), tree};
    if (!parent.isEmpty()) args << QStringLiteral("-p") << parent;
    const GitRun run = own(args, message);
    return run.ok() ? QString::fromLatin1(run.out.trimmed()) : QString();
}

bool Store::addRef(const QString &name, const QString &commit) const {
    return own({QStringLiteral("update-ref"), name, commit, QString(commit.size(), QLatin1Char('0'))})
        .ok();
}

bool Store::dropRefs(const QStringList &names) const {
    if (names.isEmpty()) return true;
    QByteArray input;
    for (const QString &n : names) input += "delete " + n.toUtf8() + '\n';
    return own({QStringLiteral("update-ref"), QStringLiteral("--stdin")}, input).ok();
}

bool Store::flush() const {
    const int fd = ::open(QFile::encodeName(m_dir).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = ::syncfs(fd) == 0;
    ::close(fd);
    return ok;
}

bool Store::dropOldRefs(qint64 nowMs) const {
    QStringList old;
    for (const QString &prefix : {kTurns, kUndone}) {
        const QList<Ref> all = refs(prefix);
        for (qsizetype i = 0; i < all.size(); ++i)
            if (i >= kMaxRefs || nowMs - all.at(i).ms() > kMaxAgeMs) old << all.at(i).name;
    }
    dropRefs(old);
    return nowMs - readAll(pruneFile(m_dir)).trimmed().toLongLong() > kDayMs;
}

void Store::prune(qint64 nowMs) const {
    // Written first: a prune that keeps failing is not started at every prompt.
    writeIfChanged(pruneFile(m_dir), QByteArray::number(nowMs) + '\n');
    const auto run = [this] {
        return own({QStringLiteral("prune"), QStringLiteral("--expire=now")}).ok();
    };
    if (!run()) {
        // git stops at a tree the project lost: drop what needs one.
        const auto readable = [this](const QString &tree) {
            return own({QStringLiteral("ls-tree"), QStringLiteral("-r"), tree}).ok();
        };
        QStringList broken;
        for (const Ref &r : refs(kTurns))
            if (!readable(r.tree)) broken << r.name;
        for (const Ref &r : refs(kUndone))
            if (!readable(r.tree) || !readable(r.commit + QStringLiteral("^1"))) broken << r.name;
        if (outOfTime() || !dropRefs(broken) || !run()) return;
    }
    const QString objects = m_dir + QStringLiteral("/git/objects");
    while (bytesUnder(objects) > kMaxStoreBytes) {
        const QList<Ref> all = refs(kTurns);
        if (all.size() < 2) return;
        QStringList older;
        for (qsizetype i = (all.size() + 1) / 2; i < all.size(); ++i) older << all.at(i).name;
        if (!dropRefs(older) || !run()) return;
    }
}

bool Store::paused(qint64 nowMs) const {
    const QJsonObject o = QJsonDocument::fromJson(readAll(pauseFile(m_dir))).object();
    // The clock may have gone back: then try again.
    const qint64 since = nowMs - o.value(QStringLiteral("last")).toInteger();
    return o.value(QStringLiteral("timeUps")).toInt() >= kTimeUpsBeforePause && since >= 0
           && since < kPauseMs;
}

void Store::noteTimeUp(qint64 nowMs) const {
    QJsonObject o = QJsonDocument::fromJson(readAll(pauseFile(m_dir))).object();
    o[QStringLiteral("timeUps")] = o.value(QStringLiteral("timeUps")).toInt() + 1;
    o[QStringLiteral("last")] = nowMs;
    writeIfChanged(pauseFile(m_dir), QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void Store::noteTaken() const { QFile::remove(pauseFile(m_dir)); }

void deleteOldStores(qint64 nowMs) {
    const QString aside = QStringLiteral(".old");
    const QFileInfoList stores =
        QDir(storesFolder()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const QFileInfo &store : stores) {
        const QString dir = store.filePath();
        if (dir.endsWith(aside)) {  // a deletion that was cut short
            QDir(dir).removeRecursively();
            continue;
        }
        const int fd = ::open(QFile::encodeName(dir + QStringLiteral("/lock")).constData(),
                              O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
            const GitRun run = runGit(dir,
                                      {QStringLiteral("--git-dir=") + dir + QStringLiteral("/git"),
                                       QStringLiteral("for-each-ref"),
                                       QStringLiteral("--format=%(refname)")},
                                      environment(), {}, QDeadlineTimer(10000));
            // A store that never got its first ref counts from its lock's last use.
            qint64 newest = QFileInfo(dir + QStringLiteral("/lock")).birthTime().toMSecsSinceEpoch();
            for (const QByteArray &name : run.out.split('\n'))
                newest = std::max(newest, Ref{QString::fromUtf8(name), {}, {}}.ms());
            // Where git cannot read the refs of a finished store, nothing says
            // the copies are old.
            const bool finished = QFile::exists(dir + QStringLiteral("/root"));
            // Out of the way first: once its lock file is gone, a new store could
            // be made here while the rest of the old one is being deleted.
            if ((run.ok() || !finished) && nowMs - newest > kMaxAgeMs && QDir().rename(dir, dir + aside))
                QDir(dir + aside).removeRecursively();
        }
        ::close(fd);
    }
}

}  // namespace turnsnapshot
