// ANTS-4622 TU 22/31 — the `session_message` handler: the cross-session mailbox's verb.
// Contract: docs/specs/ANTS-4622-cross-session-mailbox.md § 2.3.
//
// Thin by design, like its roadmap_migrate sibling. Everything that touches a
// store is RoadmapStore's (send/inbox/ack/prune), which `test_core` links
// without dragging RemoteControl and MainWindow in behind it. What lives here
// is the part that cannot: resolving caller_cwd to a project, reading the clock
// once, and shaping the envelope.
//
// Every argument this file reads via req.value() MUST be declared in the verb's
// inputSchema.properties in claudeintegration.cpp — INV-7, and ANTS-4621 is why
// it is an invariant rather than a habit. The schema sets
// additionalProperties:false, so an undeclared argument is refused by a strict
// client before the handler runs, and on the permissive path the dispatcher
// refuses it against those same properties (ANTS-4659).

#include "remotecontrol.h"
#include "remotecontrol_internal.h"

#include "gitorigin.h"         // ANTS-6720 — op:"projects"' github_repo
#include "mcprefusal.h"
#include "projectsettings.h"   // ANTS-5667 — repoRootOf
#include "resolvedroot.h"
#include "roadmapstore.h"

#include <cmath>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>

#include <optional>

// ANTS-5699 — see the header.
QJsonObject RemoteControl::mailBodyFields(const QString &body, bool wholeBody) {
    QString subject;
    const QStringList lines = body.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        subject = line.trimmed();
        if (!subject.isEmpty()) break;
    }
    const bool clipped = subject.size() > RoadmapStore::kMailPreviewChars;
    if (wholeBody || (!clipped && subject == body.trimmed()))
        return QJsonObject{{QStringLiteral("body"), body}};
    if (clipped)
        subject = subject.left(RoadmapStore::kMailPreviewChars) + QChar(0x2026);
    return QJsonObject{{QStringLiteral("subject"), subject},
                       {QStringLiteral("body_bytes"), body.toUtf8().size()}};
}

QString RemoteControl::mailBodyWithSubject(const QString &subject, const QString &body) {
    if (subject.isEmpty()) return body;
    if (body.isEmpty()) return subject;
    return subject + QStringLiteral("\n\n") + body;
}

namespace {

// ANTS-6758 — the longest a message can be snoozed, or given to lapse.
constexpr int kMaxDays = 365;
// ANTS-8149 — the folders one op:"unread" call may name.
constexpr int kMaxFolders = 200;

QJsonDocument refuse(const char *code, const QString &message) {
    return QJsonDocument(mcp::refusal(QString::fromLatin1(code), message));
}

// ANTS-5473 — an unknown recipient refusal names the slugs probably meant,
// so a hyphen-for-underscore slip is fixable without guessing.
QJsonDocument refuseUnknownProject(const RoadmapStore &store, const QString &to,
                                   const QString &message) {
    // ANTS-6637 — prefixed here, so the send, preview and outbox paths agree.
    QJsonObject e =
        refuse("unknown_project", QStringLiteral("session_message: %1").arg(message)).object();
    e[QStringLiteral("candidates")] =
        QJsonArray::fromStringList(store.slugCandidates(to));
    return QJsonDocument(e);
}

// ANTS-6758 — each key absent when the message has no such time.
void addTiming(QJsonObject &o, const QString &snoozedUntil, const QString &expiresAt) {
    if (!snoozedUntil.isEmpty())
        o[QStringLiteral("snoozed_until")] = snoozedUntil;
    if (!expiresAt.isEmpty())
        o[QStringLiteral("expires_at")] = expiresAt;
}

QJsonObject messageToJson(const RoadmapStore::Message &m, bool wholeBody) {
    QJsonObject o = RemoteControl::mailBodyFields(m.body, wholeBody);
    o[QStringLiteral("message_id")]   = double(m.id);
    o[QStringLiteral("from")]         = m.fromSlug;
    o[QStringLiteral("from_session")] = m.fromSession;
    o[QStringLiteral("created_at")]   = m.createdAt;
    // Absent rather than null when unread: `acked_at` present IS the read
    // state, so a null would make a client test the value instead of the key.
    if (!m.ackedAt.isEmpty())
        o[QStringLiteral("acked_at")] = m.ackedAt;
    addTiming(o, m.snoozedUntil, m.expiresAt);
    return o;
}

QJsonDocument refuseStore(const QString &code, const QString &err) {
    return refuse(code.isEmpty() ? "io_error" : code.toLatin1().constData(),
                  QStringLiteral("session_message: %1").arg(err));
}

QString stamp(const QDateTime &utc) {
    return utc.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ssZ"));
}

// What every op shares, read once by cmdSessionMessage.
struct MailCall {
    RoadmapStore &store;
    qint64 self;             // the caller's project
    const QJsonObject &req;
    QString now;             // read once, so every stamp this call writes agrees
    bool dryRun;
    QJsonObject out;         // {ok, op}; each op adds its fields

    // § 2.6 — the prune fires on ops that ALREADY write, never on a read and
    // never on a dry run. A dry_run send is an op too, and INV-10 forbids a
    // preview from writing anything.
    void pruneAfterWrite() const {
        if (dryRun)
            return;
        QString ignored;
        store.pruneAckedMail(self, daysFromNow(-RoadmapStore::kMailAckedTtlDays), &ignored);
    }

    QString daysFromNow(int days) const {
        return stamp(QDateTime::fromString(now, Qt::ISODate).addDays(days));
    }
};

// One copy per recipient: who received it and who was refused, or on a dry
// run who would be. Shared by to:"*" and a `to` list.
QJsonDocument fanOutReply(MailCall &c,
                          const QVector<RoadmapStore::BroadcastOutcome> &outcomes,
                          const QJsonValue &toEcho) {
    QJsonArray went, refused;
    for (const auto &o : outcomes) {
        if (!o.code.isEmpty()) {
            QJsonObject r;
            r[QStringLiteral("to")]   = o.toSlug;
            r[QStringLiteral("code")] = o.code;
            if (!o.aliasOf.isEmpty())
                r[QStringLiteral("alias_of")] = o.aliasOf;   // ANTS-7888 § 2.5
            refused.append(r);
        } else if (!c.dryRun) {
            QJsonObject s;
            s[QStringLiteral("to")]         = o.toSlug;
            s[QStringLiteral("message_id")] = double(o.messageId);
            if (!o.aliasOf.isEmpty())
                s[QStringLiteral("alias_of")] = o.aliasOf;
            went.append(s);
        } else {
            went.append(o.toSlug);
        }
    }
    c.out[QStringLiteral("to")] = toEcho;
    if (c.dryRun) {
        c.out[QStringLiteral("dry_run")]       = true;
        c.out[QStringLiteral("would_send_to")] = went;
        c.out[QStringLiteral("would_refuse")]  = refused;
        return QJsonDocument(c.out);
    }
    c.pruneAfterWrite();
    c.out[QStringLiteral("sent")]       = went;
    c.out[QStringLiteral("refused")]    = refused;
    c.out[QStringLiteral("created_at")] = c.now;
    return QJsonDocument(c.out);
}

// ANTS-5741 (§ 2.7) — `to:"*"` addresses every registered project. The store
// owns the walk, the cap split and the dry-run split; this only shapes the
// reply.
QJsonDocument sendBroadcast(MailCall &c, const QString &body, const QString &from,
                            const QString &expiresAt) {
    const bool includeSelf = c.req.value(QStringLiteral("include_self")).toBool(false);
    QVector<RoadmapStore::BroadcastOutcome> outcomes;
    QString code, err;
    if (!c.store.broadcastMessage(c.self, body, from, c.now, includeSelf, c.dryRun,
                                  &outcomes, &code, &err, expiresAt))
        return refuseStore(code, err);
    return fanOutReply(c, outcomes, QStringLiteral("*"));
}

// ANTS-5700 — `to` as a list of slugs. The store owns the walk; the reply is
// the broadcast's.
QJsonDocument sendToList(MailCall &c, const QJsonArray &to, const QString &body,
                         const QString &from, const QString &expiresAt) {
    QStringList slugs;
    for (const QJsonValue &v : to) {
        if (!v.isString() || v.toString().isEmpty() || v.toString() == QLatin1String("*"))
            return refuse("bad_args",
                          QStringLiteral("session_message: a `to` list holds "
                                         "export_slug strings; \"*\" goes alone"));
        slugs << v.toString();
    }
    if (slugs.isEmpty())
        return refuse("bad_args",
                      QStringLiteral("session_message: the `to` list is empty"));
    QVector<RoadmapStore::BroadcastOutcome> outcomes;
    QString code, err;
    if (!c.store.sendToMany(c.self, slugs, body, from, c.now, c.dryRun, &outcomes,
                            &code, &err, expiresAt))
        return refuseStore(code, err);
    return fanOutReply(c, outcomes, to);
}

// ANTS-4463 — a preview carries NO past-tense field: `would_send` rather than
// `message_id`, so a caller branching on either cannot read a preview as a
// completed write.
//
// It runs the checks the real call runs — the recipient, the arguments
// (RoadmapStore::mailArgsError()), a duplicate, the inbox cap — and stops
// before the insert. Nothing here writes, and § 2.6's prune is skipped for the same
// reason, so a preview cannot destroy aged mail to measure itself.
QJsonDocument sendPreview(MailCall &c, const QString &to, const QString &body,
                          const QString &from, bool dedupe) {
    // ANTS-7888 — the real send's lookup, aliases included.
    QString lookupErr;
    const auto target = c.store.resolveSlugOrAlias(to, &lookupErr);
    if (!target && !lookupErr.isEmpty())
        return refuseStore(QString(), lookupErr);
    if (!target)
        return refuseUnknownProject(c.store, to,
                      QStringLiteral("no project is registered under "
                                     "export_slug \"%1\", so mail to it "
                                     "could never be delivered").arg(to));
    if (const QString bad = RoadmapStore::mailArgsError(body, from); !bad.isEmpty())
        return refuse("bad_args", bad);
    // ANTS-6720 — the read the real send makes, without its transaction.
    qint64 duplicate = 0;
    if (dedupe) {
        QString err;
        const auto dup = c.store.unackedDuplicate(c.self, target->projectId, body, &err);
        if (!dup)
            return refuseStore(QString(), err);
        duplicate = *dup;
    }
    // The cap, which a duplicate does not meet: the list send's dry run counts it.
    if (duplicate == 0) {
        QVector<RoadmapStore::BroadcastOutcome> o;
        QString code, err;
        if (!c.store.sendToMany(c.self, {to}, body, from, c.now, true, &o, &code, &err))
            return refuseStore(code, err);
        if (!o.isEmpty() && !o.first().code.isEmpty())
            return refuse(o.first().code.toLatin1().constData(),
                          QStringLiteral("session_message: \"%1\" would refuse it: its "
                                         "inbox is full").arg(to));
    }
    c.out[QStringLiteral("dry_run")]    = true;
    c.out[QStringLiteral("would_send")] = duplicate == 0;
    if (duplicate != 0) {
        c.out[QStringLiteral("duplicate_of")] = double(duplicate);
        c.out.remove(QStringLiteral("expires_at"));
    }
    c.out[QStringLiteral("to")]         = to;
    if (target->viaAlias)
        c.out[QStringLiteral("alias_of")] = target->exportSlug;
    return QJsonDocument(c.out);
}

QJsonDocument opSend(MailCall &c) {
    const QString to      = c.req.value(QStringLiteral("to")).toString();
    rcdetail::RcScrubLog scrub;
    QString subject = c.req.value(QStringLiteral("subject")).toString();
    scrub.scrub(subject);
    subject = subject.trimmed();
    if (subject.contains(QLatin1Char('\n')))
        return refuse("bad_args",
                      QStringLiteral("session_message: `subject` is one line; "
                                     "put the rest in `body`"));
    QString text = c.req.value(QStringLiteral("body")).toString();
    scrub.scrub(text);
    scrub.addTo(c.out);
    // ANTS-7825 — the subject is the body's first line, as the inbox shows it.
    const QString body = RemoteControl::mailBodyWithSubject(subject, text);
    const QString from = c.req.value(QStringLiteral("from_session")).toString();
    // ANTS-6758 — the message lapses after `days`; absent, it never does.
    int days = 0;
    if (const QJsonObject bad = mcp::boundedInt(c.req, QStringLiteral("session_message"),
                                                QStringLiteral("days"), 0, 1, kMaxDays, &days);
        !bad.isEmpty())
        return QJsonDocument(bad);
    const QString expiresAt = days > 0 ? c.daysFromNow(days) : QString();
    addTiming(c.out, QString(), expiresAt);
    if (c.req.value(QStringLiteral("to")).isArray()) {
        if (c.req.value(QStringLiteral("dedupe")).toBool(false))
            return refuse("bad_args",
                          QStringLiteral("session_message: `dedupe` applies to one "
                                         "recipient, not to a list"));
        return sendToList(c, c.req.value(QStringLiteral("to")).toArray(), body, from,
                          expiresAt);
    }
    if (to.isEmpty())
        return refuse("bad_args",
                      QStringLiteral("session_message: op:\"send\" needs a "
                                     "`to` export_slug"));
    const bool dedupe = c.req.value(QStringLiteral("dedupe")).toBool(false);
    if (to == QLatin1String("*")) {
        if (dedupe)
            return refuse("bad_args",
                          QStringLiteral("session_message: `dedupe` applies to one "
                                         "recipient, not to:\"*\""));
        return sendBroadcast(c, body, from, expiresAt);
    }
    if (c.dryRun)
        return sendPreview(c, to, body, from, dedupe);

    qint64 id = 0;
    bool deduplicated = false;
    QString code, err, aliasOf;
    const bool sent =
        dedupe ? c.store.sendMessageDeduped(c.self, to, body, from, c.now, &id,
                                            &deduplicated, &code, &err, &aliasOf,
                                            expiresAt)
               : c.store.sendMessage(c.self, to, body, from, c.now, &id, &code, &err,
                                     &aliasOf, expiresAt);
    if (!sent) {
        if (code == QLatin1String("unknown_project"))
            return refuseUnknownProject(c.store, to, err);
        QJsonObject e = refuseStore(code, err).object();
        if (!aliasOf.isEmpty())
            e[QStringLiteral("alias_of")] = aliasOf;   // ANTS-7888 § 2.5
        return QJsonDocument(e);
    }
    c.out[QStringLiteral("message_id")] = double(id);
    c.out[QStringLiteral("to")]         = to;
    if (!aliasOf.isEmpty())
        c.out[QStringLiteral("alias_of")] = aliasOf;
    if (deduplicated) {
        // Nothing was written, so there is no new created_at and no prune.
        c.out[QStringLiteral("deduplicated")] = true;
        c.out.remove(QStringLiteral("expires_at"));   // the older copy keeps its own
        return QJsonDocument(c.out);
    }
    c.pruneAfterWrite();
    c.out[QStringLiteral("created_at")] = c.now;
    return QJsonDocument(c.out);
}

// ANTS-6720 — every registered project, so a caller outside Claude (a stats
// server) can map a GitHub repo to the export_slug `to` takes. A read.
QJsonDocument opProjects(MailCall &c) {
    QString err;
    const QVector<RoadmapStore::ProjectRow> rows = c.store.listProjects(&err);
    if (!err.isEmpty())
        return refuseStore(QString(), err);
    QJsonArray arr;
    for (const auto &p : rows) {
        QJsonObject o;
        o[QStringLiteral("export_slug")] = p.exportSlug;
        o[QStringLiteral("name")]        = p.name;
        o[QStringLiteral("root")]        = p.root;
        // Absent rather than null when the origin is not on GitHub.
        if (const QString gh = GitOrigin::githubRepo(p.root); !gh.isEmpty())
            o[QStringLiteral("github_repo")] = gh;
        // ANTS-6726 — every GitHub remote, so a fork whose origin is the
        // upstream still matches. Absent when there is none.
        if (const QStringList all = GitOrigin::githubRepos(p.root); !all.isEmpty())
            o[QStringLiteral("github_repos")] = QJsonArray::fromStringList(all);
        arr.append(o);
    }
    c.out[QStringLiteral("projects")] = arr;
    c.out[QStringLiteral("count")]    = arr.size();
    return QJsonDocument(c.out);
}

// ANTS-8149 — the waiting mail of a list of project folders, for a caller that
// shows many projects at once. A read of each inbox, so no mailbox of its own is
// needed: a folder in no project answers for itself.
QJsonDocument unreadOf(const RoadmapStore &store, const QJsonObject &req) {
    QStringList folders;
    if (const QJsonObject bad = mcp::stringList(req, QStringLiteral("session_message"),
                                                QStringLiteral("folders"), &folders);
        !bad.isEmpty())
        return QJsonDocument(bad);
    if (folders.isEmpty() || folders.size() > kMaxFolders)
        return refuse("bad_args",
                      QStringLiteral("session_message: op:\"unread\" needs `folders`, "
                                     "1 to %1 project folders").arg(kMaxFolders));
    QJsonArray inboxes;
    for (const QString &folder : std::as_const(folders)) {
        QJsonObject o{{QStringLiteral("folder"), folder}};
        QString err;
        // A relative path would be read against the server's own folder.
        const auto project = QDir::isAbsolutePath(folder)
            ? store.projectIdContaining(ProjectSettings::repoRootOf(folder), &err)
            : std::nullopt;
        if (!err.isEmpty())
            return refuseStore(QString(), err);
        if (!project) {
            o[QStringLiteral("code")] = QStringLiteral("no_project");
            inboxes.append(o);
            continue;
        }
        QVector<RoadmapStore::Message> newest;
        int unacked = 0;
        if (!store.inboxFor(*project, false, 1, 0, &newest, &unacked, &err))
            return refuseStore(QString(), err);
        o[QStringLiteral("unacked_count")] = unacked;
        if (!newest.isEmpty()) {
            o[QStringLiteral("message_id")] = double(newest.first().id);
            o[QStringLiteral("from")]       = newest.first().fromSlug;
        }
        inboxes.append(o);
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("ok"), true},
                                     {QStringLiteral("op"), QStringLiteral("unread")},
                                     {QStringLiteral("inboxes"), inboxes}});
}

// ANTS-5098 — range-checked before the cast. A fractional, negative or
// out-of-range double cast to qint64 is undefined behaviour or names a
// different row. Shared by ack and by inbox's single-message read. 0 when
// absent; nullopt when present and bad.
std::optional<qint64> messageIdArg(const QJsonObject &req) {
    if (!req.contains(QStringLiteral("message_id")))
        return 0;
    constexpr double kMaxExactDouble = 9007199254740992.0;   // 2^53
    const double raw = req.value(QStringLiteral("message_id")).toDouble(-1);
    if (!(raw >= 1.0 && raw <= kMaxExactDouble) || raw != std::floor(raw))
        return std::nullopt;
    return qint64(raw);
}

// The dry run of an ack or a snooze: the read both make, and no write.
QJsonDocument markPreview(MailCall &c, qint64 id, const QString &wouldKey) {
    RoadmapStore::Message m;
    QString code, err;
    if (!c.store.messageFor(c.self, id, &m, &code, &err))
        return refuseStore(code, err);
    const bool already = !m.ackedAt.isEmpty();
    c.out[QStringLiteral("dry_run")]       = true;
    c.out[QStringLiteral("message_id")]    = double(id);
    c.out[QStringLiteral("already_acked")] = already;
    c.out[wouldKey]                        = !already;
    return QJsonDocument(c.out);
}

QJsonDocument opAck(MailCall &c, qint64 id) {
    if (id == 0)
        return refuse("bad_args",
                      QStringLiteral("session_message: op:\"ack\" needs a "
                                     "`message_id`"));
    if (c.dryRun)
        return markPreview(c, id, QStringLiteral("would_ack"));
    bool already = false;
    QString code, err;
    if (!c.store.ackMessage(c.self, id, c.now, &already, &code, &err))
        return refuseStore(code, err);
    c.pruneAfterWrite();
    c.out[QStringLiteral("message_id")]    = double(id);
    c.out[QStringLiteral("already_acked")] = already;
    if (!already)
        c.out[QStringLiteral("acked_at")] = c.now;
    return QJsonDocument(c.out);
}

// ANTS-6758 (§ 2.8) — puts one message aside for `days`; 0 brings it back.
QJsonDocument opSnooze(MailCall &c, qint64 id) {
    int days = -1;
    if (const QJsonObject bad = mcp::boundedInt(c.req, QStringLiteral("session_message"),
                                                QStringLiteral("days"), -1, 0, kMaxDays, &days);
        !bad.isEmpty())
        return QJsonDocument(bad);
    if (id == 0 || days < 0)
        return refuse("bad_args",
                      QStringLiteral("session_message: op:\"snooze\" needs a "
                                     "`message_id` and `days` (0 brings the "
                                     "message back now)"));
    if (c.dryRun)
        return markPreview(c, id, QStringLiteral("would_snooze"));
    QString code, err;
    // Nothing to bring back: a write here would only undo the sender's end date.
    if (days == 0) {
        RoadmapStore::Message m;
        if (!c.store.messageFor(c.self, id, &m, &code, &err))
            return refuseStore(code, err);
        if (m.snoozedUntil.isEmpty()) {
            c.out[QStringLiteral("message_id")]    = double(id);
            c.out[QStringLiteral("already_acked")] = !m.ackedAt.isEmpty();
            return QJsonDocument(c.out);
        }
    }
    const QString until = c.daysFromNow(days);
    bool already = false;
    if (!c.store.snoozeMessage(c.self, id, until, &already, &code, &err))
        return refuseStore(code, err);
    c.pruneAfterWrite();
    c.out[QStringLiteral("message_id")]    = double(id);
    c.out[QStringLiteral("already_acked")] = already;
    if (!already)
        c.out[QStringLiteral("snoozed_until")] = until;
    return QJsonDocument(c.out);
}

// `id` 0 reads a page of the inbox; otherwise that one message.
QJsonDocument opInbox(MailCall &c, qint64 id) {
    QVector<RoadmapStore::Message> rows;
    int unacked = 0;
    QString err;
    if (id != 0) {
        // ANTS-5601 — one message by id, acked or not, so a note citing
        // "mailbox 295" costs one read rather than a paged scan.
        RoadmapStore::Message m;
        QString code;
        if (!c.store.messageFor(c.self, id, &m, &code, &err))
            return refuseStore(code, err);
        rows.append(m);
        if (!c.store.inboxFor(c.self, false, 0, 0, nullptr, &unacked, &err))
            return refuseStore(QString(), err);
    } else {
        const bool includeAcked =
            c.req.value(QStringLiteral("include_acked")).toBool(false);
        // ANTS-5098 bounds the page; ANTS-5591 maps 0 or less to that bound.
        const int limit = RoadmapStore::inboxPageLimit(
            c.req.value(QStringLiteral("limit")).toInt(20));
        const int offset = qMax(0, c.req.value(QStringLiteral("offset")).toInt(0));
        if (!c.store.inboxFor(c.self, includeAcked, limit, offset, &rows, &unacked, &err))
            return refuseStore(QString(), err);
    }

    // ANTS-5699 — a page lists subject lines; one message by id, or
    // include_body, returns bodies.
    const bool wholeBody =
        id != 0 || c.req.value(QStringLiteral("include_body")).toBool(false);
    QJsonArray arr;
    int omitted = 0;
    for (const auto &m : rows) {
        const QJsonObject row = messageToJson(m, wholeBody);
        if (!row.contains(QStringLiteral("body"))) ++omitted;
        arr.append(row);
    }
    c.out[QStringLiteral("messages")]      = arr;
    c.out[QStringLiteral("unacked_count")] = unacked;
    c.out[QStringLiteral("count")]         = arr.size();
    // ANTS-6758 — said, so that mail put aside is not forgotten.
    const auto snoozed = c.store.snoozedCount(c.self, &err);
    if (!snoozed)
        return refuseStore(QString(), err);
    if (*snoozed > 0)
        c.out[QStringLiteral("snoozed_count")] = *snoozed;
    if (omitted > 0) {
        c.out[QStringLiteral("bodies_omitted")] = omitted;
        c.out[QStringLiteral("bodies_hint")] = QStringLiteral(
            "a row with `subject` has more text: pass include_body:true for "
            "every body, or message_id for one");
    }
    return QJsonDocument(c.out);
}

// ANTS-5255 — the mail this project sent. A read, so it never prunes. `to` is an
// optional filter; an unknown slug refuses, because an empty list would read as
// "nothing was sent there".
QJsonDocument opOutbox(MailCall &c) {
    const QString to = c.req.value(QStringLiteral("to")).toString();
    qint64 toProject = 0;
    if (!to.isEmpty()) {
        const auto id = c.store.projectIdForSlug(to);
        if (!id)
            return refuseUnknownProject(c.store, to,
                          QStringLiteral("no project is registered under "
                                         "export_slug \"%1\"").arg(to));
        toProject = *id;
    }
    const int limit = RoadmapStore::inboxPageLimit(
        c.req.value(QStringLiteral("limit")).toInt(20));
    const int offset = qMax(0, c.req.value(QStringLiteral("offset")).toInt(0));

    QVector<RoadmapStore::SentMessage> rows;
    int unacked = 0;
    QString err;
    if (!c.store.outboxFor(c.self, toProject, limit, offset, &rows, &unacked, &err))
        return refuseStore(QString(), err);

    QJsonArray arr;
    for (const auto &m : rows) {
        QJsonObject o;
        o[QStringLiteral("message_id")] = double(m.id);
        o[QStringLiteral("to")]         = m.toSlug;
        o[QStringLiteral("created_at")] = m.createdAt;
        o[QStringLiteral("preview")]    = m.preview;
        if (!m.ackedAt.isEmpty())
            o[QStringLiteral("acked_at")] = m.ackedAt;
        addTiming(o, m.snoozedUntil, m.expiresAt);
        arr.append(o);
    }
    c.out[QStringLiteral("messages")]      = arr;
    c.out[QStringLiteral("unacked_count")] = unacked;
    c.out[QStringLiteral("count")]         = arr.size();
    return QJsonDocument(c.out);
}

}  // namespace

QJsonDocument RemoteControl::cmdSessionMessage(const QJsonObject &req) {
    // caller_cwd absent is the dispatcher's refusal (CallerCwdContract::
    // Required, ANTS-1404), so the only case here is a path that does not
    // resolve to a directory.
    QJsonObject refusal;
    const QString cwd =
        ants::requiredCallerCwd(m_roots, req, QStringLiteral("session_message"), &refusal);
    if (cwd.isEmpty())
        return QJsonDocument(refusal);

    const QString op = req.value(QStringLiteral("op")).toString(
        QStringLiteral("inbox"));
    if (op != QStringLiteral("send") && op != QStringLiteral("inbox")
        && op != QStringLiteral("outbox") && op != QStringLiteral("ack")
        && op != QStringLiteral("snooze") && op != QStringLiteral("projects")
        && op != QStringLiteral("unread"))
        return refuse("bad_mode",
                      QStringLiteral("session_message: unknown op \"%1\" — "
                                     "expected send, inbox, outbox, ack, snooze, "
                                     "projects or unread").arg(op));

    RoadmapStore store(RoadmapStore::defaultPath());
    QString err;
    if (!store.open(&err))
        return refuse("io_error",
                      QStringLiteral("session_message: cannot open the roadmap "
                                     "store: %1").arg(err));

    if (op == QStringLiteral("unread"))
        return unreadOf(store, req);

    // § 2.3 — every other op requires the CALLER's project to be registered.
    // `from_project_id` is NOT NULL and inbox/ack resolve the caller the same
    // way, so this is one condition with one code. Deliberately NOT
    // registerProject(): that is upsert-shaped and would silently register any
    // root handed to it, which is the machine-global hazard ANTS-4600 guards.
    // ANTS-5594 — the nearest registered root at or above caller_cwd, so a
    // session in a project's subdirectory still reaches that project's mail.
    // ANTS-5667 — an outer folder declaring `repo_root` asks for its clone.
    const auto self =
        store.projectIdContaining(ProjectSettings::repoRootOf(cwd), &err);
    if (!self)
        return refuse("no_project",
                      QStringLiteral("session_message: \"%1\" is not inside a "
                                     "project registered in the roadmap store, "
                                     "so it has no mailbox. Run roadmap_migrate "
                                     "first.")
                          .arg(cwd));

    MailCall c{store, *self, req,
               stamp(QDateTime::currentDateTimeUtc()),
               req.value(QStringLiteral("dry_run")).toBool(false),
               QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("op"), op}}};
    if (op == QStringLiteral("send"))
        return opSend(c);
    if (op == QStringLiteral("outbox"))
        return opOutbox(c);
    if (op == QStringLiteral("projects"))
        return opProjects(c);
    const std::optional<qint64> id = messageIdArg(req);
    if (!id)
        return refuse("bad_args",
                      QStringLiteral("session_message: `message_id` must be a "
                                     "positive integer"));
    if (op == QStringLiteral("ack"))
        return opAck(c, *id);
    return op == QStringLiteral("snooze") ? opSnooze(c, *id) : opInbox(c, *id);
}
