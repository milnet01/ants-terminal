// ANTS-5171 — the private store behind turnsnapshot: one bare git repository
// per project, outside the project, and the two ways git runs against it.
// Nothing here writes in the project's own .git.
//
// Contract: docs/specs/ANTS-5171-undo-claude-step.md § 2.2, § 2.3 and § 2.7.
#pragma once

#include <QByteArray>
#include <QDeadlineTimer>
#include <QList>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <optional>

namespace turnsnapshot {

struct GitRun {
    int code = -1;
    bool timedOut = false;
    QByteArray out;
    QByteArray err;
    bool ok() const { return code == 0; }
};

// The work tree a folder belongs to.
struct Project {
    QString root;     // canonical
    QString objects;  // the common objects folder; a linked work tree shares it
    QString index;    // the project's own; may not exist yet
    bool sha256 = false;
};

// Nothing for a folder outside a git work tree, a bare repository or a sparse
// checkout.
std::optional<Project> projectAt(const QString &dir, const QDeadlineTimer &deadline);

struct Ref {
    QString name;        // whole, with refs/
    QString commit;
    QString tree;
    // The name's last part is <ms>-<label>.
    qint64 ms() const;  // 0 when it holds none
    QString label() const;
};

inline const QString kTurns = QStringLiteral("refs/turns/");
inline const QString kUndone = QStringLiteral("refs/undone/");

class Store {
public:
    Store(Project project, QDeadlineTimer deadline);
    ~Store();
    Store(const Store &) = delete;
    Store &operator=(const Store &) = delete;

    enum class Open { Existing, Create };
    // Takes the lock and holds it until this goes away. False: no store, or
    // someone else kept the lock past the deadline.
    bool open(Open how);

    // Whether there is one to open; nothing waits for its lock.
    bool exists() const;

    const Project &project() const { return m_project; }
    QString indexPath() const { return m_dir + QStringLiteral("/git/index"); }
    void setDeadline(const QDeadlineTimer &deadline) { m_deadline = deadline; }
    bool outOfTime() const { return m_deadline.hasExpired(); }

    // git on the project's files, with this store's objects and, unless
    // `index` names another, this store's index. Never for a call that names
    // a ref: those would be read from, or written to, the project's .git.
    GitRun files(const QStringList &args, const QByteArray &input = {},
                 const QString &index = {}) const;
    // As `files`, for the call that writes the project's files: what it makes
    // is closed to other users until its bits are set.
    GitRun write(const QStringList &args) const;
    // git on the store's own refs and objects.
    GitRun own(const QStringList &args, const QByteArray &input = {}) const;
    // git on the project as it stands, reading only.
    GitRun plain(const QStringList &args) const;

    // Newest first. `prefix` is kTurns, kUndone or one ref's whole name.
    QList<Ref> refs(const QString &prefix) const;
    QByteArray message(const Ref &ref) const;  // one JSON object
    // The new commit's id, empty on failure.
    QString commit(const QString &tree, const QByteArray &message, const QString &parent = {}) const;
    bool addRef(const QString &name, const QString &commit) const;  // false when it exists
    bool dropRefs(const QStringList &names) const;
    // Waits until all of the store is on the disk, not only in memory.
    bool flush() const;

    // § 2.7: drops the refs over the limits; true when the daily prune is due.
    bool dropOldRefs(qint64 nowMs) const;
    void prune(qint64 nowMs) const;

    // A project that keeps running out of time is left alone for a while, so
    // it does not hold up every prompt.
    bool paused(qint64 nowMs) const;
    void noteTimeUp(qint64 nowMs) const;
    void noteTaken() const;

private:
    bool lock();
    bool create();
    QStringList fileSettings() const;
    QProcessEnvironment fileEnvironment(const QString &index) const;
    QByteArray identity() const;  // what the file `root` holds once the store is whole

    Project m_project;
    QDeadlineTimer m_deadline;
    QString m_dir;
    int m_lockFd = -1;
};

// Where every project's store lives.
QString storesFolder();
// One project's store; it need not exist.
QString storeFolder(const QString &root);

// Deletes each store whose newest ref is over a week old. Waits for git.
void deleteOldStores(qint64 nowMs);

}  // namespace turnsnapshot
