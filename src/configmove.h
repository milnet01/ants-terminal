// Moves a project's saved terminal state when the project's folder moves.

#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

class Config;

// ANTS-7887 — a rerooted project's saved terminal state follows it.
// roadmap_migrate op:"reroot" runs in ants-mcpd, but the running terminal owns
// config.json, so the verb queues a request file and the terminal applies it.
// Contract: docs/specs/ANTS-7887-reroot-config-move.md.
namespace ConfigMove {

// GenericDataLocation + "/ants-terminal/config-moves".
QString requestDir();

// § 2.1 — writes one request moving `from` to `to` into `dir`, created 0700.
// False with `error` set when it could not.
bool queue(const QString &dir, const QString &from, const QString &to,
           QString *error);

// The key `key` becomes when `from` moves to `to`: `to` plus the remainder
// when `key` is `from` or a path under it, otherwise a null QString. By path,
// not by string prefix: /p/a moves /p/a/x and leaves /p/a-old.
QString movedKey(const QString &key, const QString &from, const QString &to);

struct Maps { QJsonObject tokensByProject; QJsonObject roadmapViewState; };
// § 2.3 — moves every entry keyed by `from`, or by a path under `from/`, to
// the same key under `to`. Returns true when either map changed.
bool apply(Maps &maps, const QString &from, const QString &to);

struct Request { QString from, to, claimedPath; };
// § 2.2 steps 1-3 over `dir`, claiming as `ownPid`: the valid requests,
// oldest first. Deletes each file that fails § 2.4.
QList<Request> claim(const QString &dir, qint64 ownPid);
// Deletes the claimed files when `saved`; otherwise touches nothing.
void settle(const QList<Request> &claimed, bool saved);
// apply() over `config`'s two maps, stored without a save or a prune.
bool applyToConfig(Config &config, const QString &from, const QString &to);

}  // namespace ConfigMove
