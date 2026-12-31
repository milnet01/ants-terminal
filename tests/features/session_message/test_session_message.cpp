// Feature-conformance test for ANTS-4622 — the cross-session mailbox.
// Contract: tests/features/session_message/spec.md, which points at
// docs/specs/ANTS-4622-cross-session-mailbox.md.
//
// Every invariant here drives RoadmapStore directly against a store inside a
// QTemporaryDir. NEVER default-construct RoadmapStore in a test: the default
// path resolves to RoadmapStore::defaultPath() under XDG_DATA_HOME, which is
// the developer's REAL machine-global store.
//
// Timestamps are passed in rather than read from the clock, which is the
// store's existing convention (appendHistory takes `changedAt`). INV-8 is the
// reason it matters here: it needs rows on each side of a 30-day TTL, and a
// store that stamped internally could not be handed one.

#include <gtest/gtest.h>

#include "../../_support/srcgrep.h"
#include "gitorigin.h"
#include "roadmapstore.h"
#include "remotecontrol.h"
#include <QJsonObject>
#include "../../_support/roadmapstoreaccess.h"
#include "../../_support/xdg_guard.h"
#include "../../_support/testfiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QString>
#include <QTemporaryDir>
#include <QVariant>
#include <QVector>

#include <chrono>
#include <future>
#include <memory>
#include <thread>

namespace {

// A registered project needs a root that EXISTS: registerProject() canonicalises
// it (INV-8 there) and refuses a path that cannot be resolved.
struct Fixture {
    QTemporaryDir dir;
    std::unique_ptr<RoadmapStore> store;

    bool init() {
        if (!dir.isValid())
            return false;
        store = std::make_unique<RoadmapStore>(
            dir.filePath(QStringLiteral("mail.sqlite")));
        QString err;
        return store->open(&err);
    }

    qint64 addProject(const QString &slug) {
        const QString root = dir.filePath(slug);
        if (!QDir().mkpath(root))
            return 0;
        QString err;
        const auto pk = store->registerProject(root, slug, slug, &err);
        return pk ? *pk : 0;
    }
};

constexpr const char *kT1  = "2026-01-01T00:00:00Z";
constexpr const char *kOld = "2026-01-01T00:00:00Z";  // well before the cutoff
constexpr const char *kNew = "2026-06-01T00:00:00Z";  // well after it
constexpr const char *kCut = "2026-03-01T00:00:00Z";

int rowCount(RoadmapStore &s, const QString &sql) {
    QSqlQuery q(RoadmapStoreTestAccess::db(s));
    if (!q.exec(sql) || !q.next())
        return -1;
    return q.value(0).toInt();
}

}  // namespace

// INV-1 — a message is addressed to a PROJECT. A well-formed but unregistered
// slug refuses `unknown_project` and writes nothing.
//
// The slug is syntactically valid, so the export_slug CHECK cannot be what
// rejects it; only the resolution step can.
TEST(SessionMessage, Inv1UnknownRecipientRefusesAndWritesNothing) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    ASSERT_GT(a, 0);

    QString code, err;
    qint64 id = 0;
    EXPECT_FALSE(f.store->sendMessage(a, QStringLiteral("never-registered"),
                                      QStringLiteral("hello"), QString(),
                                      QString::fromLatin1(kT1), &id, &code, &err));
    EXPECT_EQ(code, QStringLiteral("unknown_project"));
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 0);
}

// ANTS-5473 — the refusal names the slugs that were probably meant. "doom_ants"
// for "doom-ants" was refused with nothing to go on.
TEST(SessionMessage, Ants5473UnknownSlugHasCandidates) {
    Fixture f;
    ASSERT_TRUE(f.init());
    ASSERT_GT(f.addProject(QStringLiteral("doom-ants")), 0);
    ASSERT_GT(f.addProject(QStringLiteral("vestige")), 0);
    ASSERT_GT(f.addProject(QStringLiteral("ants-terminal")), 0);

    const QStringList c = f.store->slugCandidates(QStringLiteral("Doom_Ants"));
    ASSERT_FALSE(c.isEmpty());
    EXPECT_EQ(c.first(), QStringLiteral("doom-ants"));
    EXPECT_FALSE(c.contains(QStringLiteral("vestige")))
        << "a slug sharing nothing with the request is noise, not a candidate";
    EXPECT_TRUE(f.store->slugCandidates(QStringLiteral("zzz")).isEmpty());
}

// INV-2 — inbox returns only the calling project's mail. Both messages are
// unacked and recent, so neither the ack filter nor retention can account for
// the exclusion; only the recipient predicate can.
TEST(SessionMessage, Inv2InboxIsScopedToTheCallingProject) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));
    ASSERT_GT(a, 0);
    ASSERT_GT(b, 0);

    QString code, err;
    qint64 id = 0;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"),
                                     QStringLiteral("for bravo"), QString(),
                                     QString::fromLatin1(kT1), &id, &code, &err)) << err.toStdString();
    ASSERT_TRUE(f.store->sendMessage(b, QStringLiteral("alpha"),
                                     QStringLiteral("for alpha"), QString(),
                                     QString::fromLatin1(kT1), &id, &code, &err)) << err.toStdString();

    QVector<RoadmapStore::Message> got;
    int unacked = 0;
    ASSERT_TRUE(f.store->inboxFor(b, false, 0, 0, &got, &unacked, &err)) << err.toStdString();
    ASSERT_EQ(got.size(), 1);
    EXPECT_EQ(got[0].body, QStringLiteral("for bravo"));
    EXPECT_EQ(got[0].fromSlug, QStringLiteral("alpha"));
    EXPECT_EQ(unacked, 1);

    ASSERT_TRUE(f.store->inboxFor(a, false, 0, 0, &got, &unacked, &err)) << err.toStdString();
    ASSERT_EQ(got.size(), 1);
    EXPECT_EQ(got[0].body, QStringLiteral("for alpha"));
}

// INV-3 — confirmation is two states in one nullable column, and ack is
// idempotent: the FIRST ack is the fact, so a second leaves the stamp alone.
TEST(SessionMessage, Inv3AckIsTwoStatesAndIdempotent) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));

    QString code, err;
    qint64 id = 0;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"),
                                     QStringLiteral("ping"), QString(),
                                     QString::fromLatin1(kT1), &id, &code, &err)) << err.toStdString();

    QVector<RoadmapStore::Message> got;
    ASSERT_TRUE(f.store->inboxFor(b, true, 0, 0, &got, nullptr, &err));
    ASSERT_EQ(got.size(), 1);
    EXPECT_TRUE(got[0].ackedAt.isEmpty()) << "unread is acked_at IS NULL";

    bool already = true;
    ASSERT_TRUE(f.store->ackMessage(b, id, QString::fromLatin1(kNew), &already,
                                    &code, &err)) << err.toStdString();
    EXPECT_FALSE(already);

    ASSERT_TRUE(f.store->inboxFor(b, true, 0, 0, &got, nullptr, &err));
    ASSERT_EQ(got.size(), 1);
    const QString firstStamp = got[0].ackedAt;
    EXPECT_EQ(firstStamp, QString::fromLatin1(kNew));

    // Second ack with a DIFFERENT stamp: succeeds, reports already, and must
    // not move the timestamp.
    already = false;
    ASSERT_TRUE(f.store->ackMessage(b, id, QStringLiteral("2026-12-25T00:00:00Z"),
                                    &already, &code, &err)) << err.toStdString();
    EXPECT_TRUE(already);
    ASSERT_TRUE(f.store->inboxFor(b, true, 0, 0, &got, nullptr, &err));
    EXPECT_EQ(got[0].ackedAt, firstStamp) << "the first ack is the fact";
}

// A message addressed elsewhere answers `not_found`, the same code an absent id
// gets, so a probe cannot use the refusal to learn that an id exists.
TEST(SessionMessage, AckOnAnotherProjectsMessageIsNotFound) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));

    QString code, err;
    qint64 id = 0;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"),
                                     QStringLiteral("ping"), QString(),
                                     QString::fromLatin1(kT1), &id, &code, &err));

    bool already = false;
    EXPECT_FALSE(f.store->ackMessage(a, id, QString::fromLatin1(kNew), &already,
                                     &code, &err));
    EXPECT_EQ(code, QStringLiteral("not_found"));

    // And the same code for an id that does not exist at all — the two are
    // deliberately indistinguishable.
    EXPECT_FALSE(f.store->ackMessage(b, 999999, QString::fromLatin1(kNew),
                                     &already, &code, &err));
    EXPECT_EQ(code, QStringLiteral("not_found"));
}

// ANTS-5591 — the page ceiling is ANTS-5098's 200. A limit of 0 or less asks
// for as many as allowed, so it maps to the ceiling; it was clamped to 1.
TEST(SessionMessage, Ants5591NonPositiveLimitAsksForTheCeiling) {
    EXPECT_EQ(RoadmapStore::inboxPageLimit(0), RoadmapStore::kMailInboxPageMax);
    EXPECT_EQ(RoadmapStore::inboxPageLimit(-1), RoadmapStore::kMailInboxPageMax);
    EXPECT_EQ(RoadmapStore::inboxPageLimit(1), 1);
    EXPECT_EQ(RoadmapStore::inboxPageLimit(20), 20);
    EXPECT_EQ(RoadmapStore::inboxPageLimit(RoadmapStore::kMailInboxPageMax + 1),
              RoadmapStore::kMailInboxPageMax);
}

// ANTS-5601 — one message by id, acked or not, scoped like ack: another
// project's id and an absent id are the same `not_found`.
TEST(SessionMessage, Ants5601MessageForReadsOneMessageScopedToTheInbox) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));

    QString code, err;
    qint64 first = 0, second = 0;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"),
                                     QStringLiteral("first"), QStringLiteral("s1"),
                                     QString::fromLatin1(kT1), &first, &code, &err));
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"),
                                     QStringLiteral("second"), QString(),
                                     QString::fromLatin1(kT1), &second, &code, &err));
    bool already = false;
    ASSERT_TRUE(f.store->ackMessage(b, first, QString::fromLatin1(kNew), &already,
                                    &code, &err));

    // The OLDER, acked message: neither newest-first order nor the unacked
    // filter can hand it back by accident.
    RoadmapStore::Message m;
    ASSERT_TRUE(f.store->messageFor(b, first, &m, &code, &err)) << err.toStdString();
    EXPECT_EQ(m.id, first);
    EXPECT_EQ(m.body, QStringLiteral("first"));
    EXPECT_EQ(m.fromSlug, QStringLiteral("alpha"));
    EXPECT_EQ(m.fromSession, QStringLiteral("s1"));
    EXPECT_EQ(m.ackedAt, QString::fromLatin1(kNew));

    EXPECT_FALSE(f.store->messageFor(a, first, &m, &code, &err));
    EXPECT_EQ(code, QStringLiteral("not_found"));
    EXPECT_FALSE(f.store->messageFor(b, 999999, &m, &code, &err));
    EXPECT_EQ(code, QStringLiteral("not_found"));
}

// INV-14 (ANTS-5255) — outbox returns only what the calling project sent, newest
// first, and shows which of it was acked. bravo's own message to alpha is what
// separates the sender predicate from "every row touching alpha".
TEST(SessionMessage, Inv14OutboxShowsSentMailAndItsAcks) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));
    const qint64 c = f.addProject(QStringLiteral("charlie"));
    ASSERT_GT(c, 0);

    QString code, err;
    qint64 first = 0, second = 0, third = 0, incoming = 0;
    const QString t = QString::fromLatin1(kT1);
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"), QStringLiteral("first"),
                                     QString(), t, &first, &code, &err));
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("charlie"), QStringLiteral("second"),
                                     QString(), t, &second, &code, &err));
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"), QStringLiteral("third"),
                                     QString(), t, &third, &code, &err));
    ASSERT_TRUE(f.store->sendMessage(b, QStringLiteral("alpha"), QStringLiteral("incoming"),
                                     QString(), t, &incoming, &code, &err));
    bool already = false;
    ASSERT_TRUE(f.store->ackMessage(b, first, QString::fromLatin1(kNew), &already,
                                    &code, &err));

    QVector<RoadmapStore::SentMessage> rows;
    int unacked = -1;
    ASSERT_TRUE(f.store->outboxFor(a, 0, 20, 0, &rows, &unacked, &err)) << err.toStdString();
    ASSERT_EQ(rows.size(), 3);
    EXPECT_EQ(rows.at(0).id, third);
    EXPECT_EQ(rows.at(1).id, second);
    EXPECT_EQ(rows.at(2).id, first);
    EXPECT_EQ(rows.at(1).toSlug, QStringLiteral("charlie"));
    EXPECT_EQ(rows.at(2).preview, QStringLiteral("first"));
    EXPECT_EQ(rows.at(2).createdAt, t);
    EXPECT_EQ(rows.at(2).ackedAt, QString::fromLatin1(kNew));
    EXPECT_TRUE(rows.at(0).ackedAt.isEmpty());
    EXPECT_EQ(unacked, 2);

    // The recipient filter narrows the rows and the total; a page does not
    // narrow the total.
    ASSERT_TRUE(f.store->outboxFor(a, b, 1, 1, &rows, &unacked, &err));
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(rows.at(0).id, first);
    EXPECT_EQ(unacked, 1);

    // The preview counts characters, so a multi-byte body is never split.
    qint64 longId = 0;
    ASSERT_TRUE(f.store->sendMessage(c, QStringLiteral("alpha"),
                                     QString(RoadmapStore::kMailPreviewChars + 5, QChar(0x00E9)),
                                     QString(), t, &longId, &code, &err));
    ASSERT_TRUE(f.store->outboxFor(c, 0, 20, 0, &rows, &unacked, &err));
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(rows.at(0).preview,
              QString(RoadmapStore::kMailPreviewChars, QChar(0x00E9)));
}

// INV-5 — deregistering KEEPS a project's mail at both ends (ANTS-5366 § 2.2,
// which withdrew the old clear-both-ends rule): the project row stays, so the
// mail it sent and the mail sent to it both still have a row to point at.
TEST(SessionMessage, Inv5DeregisterKeepsMailAtBothEnds) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));
    const qint64 c = f.addProject(QStringLiteral("charlie"));

    QString code, err;
    qint64 id = 0;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"), QStringLiteral("a->b"),
                                     QString(), QString::fromLatin1(kT1), &id, &code, &err));
    ASSERT_TRUE(f.store->sendMessage(b, QStringLiteral("alpha"), QStringLiteral("b->a"),
                                     QString(), QString::fromLatin1(kT1), &id, &code, &err));
    ASSERT_TRUE(f.store->sendMessage(c, QStringLiteral("bravo"), QStringLiteral("c->b"),
                                     QString(), QString::fromLatin1(kT1), &id, &code, &err));
    ASSERT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 3);

    RoadmapStore::DeregisterCounts counts;
    ASSERT_TRUE(f.store->deregisterProject(a, QString::fromLatin1(kNew), &counts, &err))
        << err.toStdString();

    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 3)
        << "deregistering deleted mail";
    // The mail alpha SENT is still in bravo's inbox, sender intact.
    QVector<RoadmapStore::Message> got;
    ASSERT_TRUE(f.store->inboxFor(b, true, 0, 0, &got, nullptr, &err));
    ASSERT_EQ(got.size(), 2);
    bool senderKept = false;
    for (const RoadmapStore::Message &m : std::as_const(got))
        senderKept = senderKept
            || (m.fromSlug == QStringLiteral("alpha") && m.body == QStringLiteral("a->b"));
    EXPECT_TRUE(senderKept) << "alpha's message lost its sender";
    // And the mail alpha RECEIVED is still in its own.
    ASSERT_TRUE(f.store->inboxFor(a, true, 0, 0, &got, nullptr, &err));
    ASSERT_EQ(got.size(), 1);
    EXPECT_EQ(got[0].body, QStringLiteral("b->a"));
}

// INV-8 — the prune removes acked mail past the TTL and unacked mail at NO
// age. Both legs are required and neither alone is sufficient: the surviving
// row alone passes against a prune that never runs, and the deleted row alone
// passes against one that ignores acked_at and filters on age.
TEST(SessionMessage, Inv8PruneSparesUnackedAtAnyAge) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));

    QString code, err;
    qint64 stale = 0, unread = 0;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"), QStringLiteral("acked+old"),
                                     QString(), QString::fromLatin1(kOld), &stale, &code, &err));
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"), QStringLiteral("unacked+old"),
                                     QString(), QString::fromLatin1(kOld), &unread, &code, &err));

    bool already = false;
    ASSERT_TRUE(f.store->ackMessage(b, stale, QString::fromLatin1(kOld), &already,
                                    &code, &err)) << err.toStdString();

    const int pruned = f.store->pruneAckedMail(b, QString::fromLatin1(kCut), &err);
    EXPECT_EQ(pruned, 1) << err.toStdString();

    QVector<RoadmapStore::Message> got;
    ASSERT_TRUE(f.store->inboxFor(b, true, 0, 0, &got, nullptr, &err));
    ASSERT_EQ(got.size(), 1);
    EXPECT_EQ(got[0].body, QStringLiteral("unacked+old"))
        << "unacked mail is spared at any age; an age filter alone would take it";
}

// The prune is scoped to the calling project's own INBOX. Scoped to
// from_project_id it would prune rows in OTHER projects' inboxes and never its
// own — the reading under which INV-8 passes without exercising anything.
TEST(SessionMessage, PruneIsScopedToTheCallersOwnInbox) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));

    QString code, err;
    qint64 id = 0;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"), QStringLiteral("a->b"),
                                     QString(), QString::fromLatin1(kOld), &id, &code, &err));
    bool already = false;
    ASSERT_TRUE(f.store->ackMessage(b, id, QString::fromLatin1(kOld), &already, &code, &err));

    // alpha SENT that message. Pruning as alpha must not reach bravo's inbox.
    EXPECT_EQ(f.store->pruneAckedMail(a, QString::fromLatin1(kCut), &err), 0) << err.toStdString();
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 1);

    // bravo owns the inbox, so bravo's prune takes it.
    EXPECT_EQ(f.store->pruneAckedMail(b, QString::fromLatin1(kCut), &err), 1) << err.toStdString();
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 0);
}

// INV-9 — a full inbox refuses rather than dropping the oldest. A silently
// dropped message is indistinguishable from one that was never sent.
TEST(SessionMessage, Inv9FullInboxRefusesRatherThanDropping) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));

    QString code, err;
    qint64 id = 0;
    for (int i = 0; i < RoadmapStore::kMailInboxCap; ++i) {
        ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"),
                                         QStringLiteral("msg %1").arg(i), QString(),
                                         QString::fromLatin1(kT1), &id, &code, &err))
            << "failed at " << i << ": " << err.toStdString();
    }
    const int before = rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message"));
    ASSERT_EQ(before, RoadmapStore::kMailInboxCap);

    EXPECT_FALSE(f.store->sendMessage(a, QStringLiteral("bravo"),
                                      QStringLiteral("one too many"), QString(),
                                      QString::fromLatin1(kT1), &id, &code, &err));
    EXPECT_EQ(code, QStringLiteral("inbox_full"));
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), before)
        << "the refusal must not have dropped anything to make room";

    // Acking frees a slot: the cap counts UNACKED rows (§ 2.6).
    QVector<RoadmapStore::Message> got;
    ASSERT_TRUE(f.store->inboxFor(b, false, 1, 0, &got, nullptr, &err));
    ASSERT_EQ(got.size(), 1);
    bool already = false;
    ASSERT_TRUE(f.store->ackMessage(b, got[0].id, QString::fromLatin1(kNew),
                                    &already, &code, &err));
    EXPECT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"),
                                     QStringLiteral("now there is room"), QString(),
                                     QString::fromLatin1(kT1), &id, &code, &err)) << err.toStdString();
}

// § 2.2 — the body cap is BYTE-valued. SQLite's length() counts characters on
// a TEXT value, so a character-valued cap would admit up to 4x the budget.
TEST(SessionMessage, BodyCapIsBytesNotCharacters) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    f.addProject(QStringLiteral("bravo"));

    // 2000 three-byte characters = 6000 bytes. Under a CHARACTER cap of 4096
    // this passes; under a BYTE cap it must be refused.
    const QString multibyte(2000, QChar(0x65E5));
    ASSERT_EQ(multibyte.toUtf8().size(), 6000);

    QString code, err;
    qint64 id = 0;
    EXPECT_FALSE(f.store->sendMessage(a, QStringLiteral("bravo"), multibyte,
                                      QString(), QString::fromLatin1(kT1),
                                      &id, &code, &err));
    EXPECT_EQ(code, QStringLiteral("bad_args"));

    // 1000 of the same characters is 3000 bytes and is accepted.
    const QString ok(1000, QChar(0x65E5));
    ASSERT_EQ(ok.toUtf8().size(), 3000);
    EXPECT_TRUE(f.store->sendMessage(a, QStringLiteral("bravo"), ok, QString(),
                                     QString::fromLatin1(kT1), &id, &code, &err)) << err.toStdString();
}

// ------------------------------------------------- ANTS-5741 broadcast (§ 2.7) --

namespace {

int inboxRows(RoadmapStore &s, qint64 projectId) {
    return rowCount(s, QStringLiteral("SELECT count(*) FROM message WHERE "
                                      "to_project_id = %1").arg(projectId));
}

// Tops `to` up to the cap from `from`, so the next copy there is refused.
void fillInbox(RoadmapStore &s, qint64 from, const QString &to) {
    QString code, err;
    qint64 id = 0;
    const int held = rowCount(s, QStringLiteral(
        "SELECT count(*) FROM message m JOIN project p "
        "ON p.project_id = m.to_project_id WHERE p.export_slug = '%1'").arg(to));
    for (int i = held; i < RoadmapStore::kMailInboxCap; ++i)
        ASSERT_TRUE(s.sendMessage(from, to, QStringLiteral("fill %1").arg(i),
                                  QString(), QString::fromLatin1(kT1), &id,
                                  &code, &err)) << err.toStdString();
}

}  // namespace

// INV-11 — a broadcast reaches every registered project but the sender, and
// only those. `delta` (deregistered) separates the registered list from every
// row in `project`; `alpha` separates the self-skip from none.
TEST(SessionMessage, Inv11BroadcastReachesRegisteredProjectsButTheSender) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));
    const qint64 c = f.addProject(QStringLiteral("charlie"));
    const qint64 d = f.addProject(QStringLiteral("delta"));
    QString code, err;
    RoadmapStore::DeregisterCounts counts;
    ASSERT_TRUE(f.store->deregisterProject(d, QString::fromLatin1(kNew), &counts, &err))
        << err.toStdString();

    QVector<RoadmapStore::BroadcastOutcome> got;
    ASSERT_TRUE(f.store->broadcastMessage(a, QStringLiteral("to all"), QString(),
                                          QString::fromLatin1(kT1), false, false,
                                          &got, &code, &err)) << err.toStdString();
    EXPECT_EQ(inboxRows(*f.store, a), 0) << "the sender received its own broadcast";
    EXPECT_EQ(inboxRows(*f.store, b), 1);
    EXPECT_EQ(inboxRows(*f.store, c), 1);
    EXPECT_EQ(inboxRows(*f.store, d), 0) << "a deregistered project received a copy";
    ASSERT_EQ(got.size(), 2);
    for (const auto &o : got) {
        EXPECT_TRUE(o.code.isEmpty());
        EXPECT_GT(o.messageId, 0);
    }

    ASSERT_TRUE(f.store->broadcastMessage(a, QStringLiteral("to all, me too"), QString(),
                                          QString::fromLatin1(kT1), true, false,
                                          &got, &code, &err)) << err.toStdString();
    EXPECT_EQ(inboxRows(*f.store, a), 1) << "include_self did not reach the sender";
    EXPECT_EQ(inboxRows(*f.store, d), 0);
}

// INV-12 — a full recipient is refused and the rest still receive. charlie's
// row is what separates a per-recipient skip from refusing the whole call.
TEST(SessionMessage, Inv12FullRecipientIsRefusedTheRestReceive) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));
    const qint64 c = f.addProject(QStringLiteral("charlie"));
    fillInbox(*f.store, a, QStringLiteral("bravo"));
    const int bravoBefore = inboxRows(*f.store, b);

    QString code, err;
    QVector<RoadmapStore::BroadcastOutcome> got;
    ASSERT_TRUE(f.store->broadcastMessage(a, QStringLiteral("to all"), QString(),
                                          QString::fromLatin1(kT1), false, false,
                                          &got, &code, &err)) << err.toStdString();
    EXPECT_EQ(inboxRows(*f.store, b), bravoBefore);
    EXPECT_EQ(inboxRows(*f.store, c), 1);
    ASSERT_EQ(got.size(), 2);
    EXPECT_EQ(got[0].toSlug, QStringLiteral("bravo"));
    EXPECT_EQ(got[0].code, QStringLiteral("inbox_full"));
    EXPECT_EQ(got[0].messageId, 0);
    EXPECT_EQ(got[1].toSlug, QStringLiteral("charlie"));
    EXPECT_TRUE(got[1].code.isEmpty());
}

// INV-13 — a broadcast dry run writes nothing and reports the same split. The
// full bravo makes the split checkable rather than an echo of the list.
TEST(SessionMessage, Inv13BroadcastDryRunWritesNothingAndReportsTheSplit) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    f.addProject(QStringLiteral("bravo"));
    f.addProject(QStringLiteral("charlie"));
    fillInbox(*f.store, a, QStringLiteral("bravo"));
    const int before = rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message"));

    QString code, err;
    QVector<RoadmapStore::BroadcastOutcome> got;
    ASSERT_TRUE(f.store->broadcastMessage(a, QStringLiteral("to all"), QString(),
                                          QString::fromLatin1(kT1), false, true,
                                          &got, &code, &err)) << err.toStdString();
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), before)
        << "a dry run wrote a row";
    ASSERT_EQ(got.size(), 2);
    EXPECT_EQ(got[0].toSlug, QStringLiteral("bravo"));
    EXPECT_EQ(got[0].code, QStringLiteral("inbox_full"));
    EXPECT_EQ(got[1].toSlug, QStringLiteral("charlie"));
    EXPECT_TRUE(got[1].code.isEmpty());
    EXPECT_EQ(got[1].messageId, 0) << "a preview carried a message id";
}

// § 2.7 — an oversized from_session refuses the whole broadcast up front, so
// refused[] never carries bad_args.
TEST(SessionMessage, Ants5741BroadcastValidatesSessionBeforeAnyWrite) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    f.addProject(QStringLiteral("bravo"));

    QString code, err;
    QVector<RoadmapStore::BroadcastOutcome> got;
    const QString longSession(RoadmapStore::kMailSessionMaxBytes + 1, QLatin1Char('s'));
    EXPECT_FALSE(f.store->broadcastMessage(a, QStringLiteral("hi"), longSession,
                                           QString::fromLatin1(kT1), false, false,
                                           &got, &code, &err));
    EXPECT_EQ(code, QStringLiteral("bad_args"));
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 0);
}

// ---------------------------------------------------------- INV-7 (source) --
//
// Every argument cmdSessionMessage reads via req.value()/req.contains() is
// declared in the verb's inputSchema.properties, `caller_cwd` excepted as a
// universal dispatch-layer arg (ANTS-2175 INV-2).
//
// Written against the SOURCE rather than the engine, and that is structural
// rather than lazy: every behavioural test above drives RoadmapStore directly,
// so none of them crosses the dispatcher — and the schema is the dispatcher's
// half of the contract. ANTS-4617 shipped `op` and `confirm` documented in the
// description and declared nowhere, and its own tests could not have caught it
// for exactly this reason.
//
// The keys are SCRAPED from the handler rather than hardcoded, so an op added
// later and left undeclared fails without anyone remembering to extend this.
//
// `static` on both helpers: this file compiles into a shared bundle, so a
// file-scope name here can collide at link time with a sibling's.

#include <QFile>
#include <QRegularExpression>
#include <QSet>

#ifndef ANTS_SRC_DIR
#  error "ANTS_SRC_DIR compile definition required"
#endif

namespace {

static QString readSrc(const char *name) {
    return ants_test::slurpQString(QStringLiteral(ANTS_SRC_DIR) + QLatin1Char('/') + QString::fromLatin1(name));
}

// Code lines only. Both region guards below assert the ABSENCE of a token, and
// the prose explaining why that token is forbidden names it — so a
// comment-blind match harvests the explanation and reddens correct code. The
// INV-7 scrape above already skips comment lines per line; a region slice needs
// the same treatment, applied to the slice.
static QString codeOnly(const QString &src) {
    QStringList kept;
    const QStringList lines = src.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString t = line.trimmed();
        if (t.startsWith(QLatin1String("//")))
            continue;
        kept << line;
    }
    return kept.join(QLatin1Char('\n'));
}

// The session_message entry of the tools/list block, bounded by its own
// tools.append(t) so a property declared for a NEIGHBOURING verb cannot be
// mistaken for one of ours.
static QString sessionMessageToolBlock() {
    const QString all = QString::fromStdString(ants_test::slurpClaudeIntegration());
    const int start = all.indexOf(QStringLiteral("t[\"name\"] = \"session_message\";"));
    if (start < 0)
        return QString();
    const int end = all.indexOf(QStringLiteral("tools.append(t);"), start);
    if (end < 0)
        return QString();
    return all.mid(start, end - start);
}

}  // namespace

TEST(SessionMessage, Inv7SchemaDeclaresEveryOp) {
    const QString block = sessionMessageToolBlock();
    ASSERT_FALSE(block.isEmpty()) << "session_message tool block not found";

    for (const char *key : {"op", "to", "body", "from_session", "message_id",
                            "include_acked", "limit", "offset", "include_self",
                            "days"}) {
        EXPECT_TRUE(block.contains(QStringLiteral("props[\"%1\"]")
                                       .arg(QString::fromLatin1(key))))
            << "inputSchema.properties is missing \"" << key << "\"";
    }
    // Without the enum values a client offering completions never surfaces the
    // ops at all — the half of ANTS-4621 that a properties check alone misses.
    for (const char *op : {"send", "inbox", "outbox", "ack", "snooze"}) {
        EXPECT_TRUE(block.contains(QStringLiteral("e.append(QStringLiteral(\"%1\"))")
                                       .arg(QString::fromLatin1(op))))
            << "op enum is missing \"" << op << "\"";
    }
}

TEST(SessionMessage, Inv7HandlerReadsOnlyDeclaredArgs) {
    const QString handler = readSrc("remotecontrol_session_message.cpp");
    ASSERT_FALSE(handler.isEmpty()) << "handler source not readable";
    const QString block = sessionMessageToolBlock();
    ASSERT_FALSE(block.isEmpty()) << "session_message tool block not found";

    // Comment lines are skipped: this file's own header prose names req.value()
    // while explaining the rule, and a comment-blind scrape would harvest it.
    static const QRegularExpression reRead(
        QStringLiteral("req\\.(?:value|contains)\\(QStringLiteral\\(\"([a-z_]+)\"\\)"));

    QSet<QString> keys;
    const QStringList lines = handler.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.trimmed().startsWith(QLatin1String("//")))
            continue;
        auto it = reRead.globalMatch(line);
        while (it.hasNext())
            keys.insert(it.next().captured(1));
    }
    ASSERT_FALSE(keys.isEmpty()) << "scraped no req.value() keys — the scrape "
                                    "itself is broken, which would make this "
                                    "test pass vacuously";

    for (const QString &key : keys) {
        if (key == QStringLiteral("caller_cwd"))
            continue;  // ANTS-2175 INV-2 — a universal dispatch arg.
        EXPECT_TRUE(block.contains(QStringLiteral("props[\"%1\"]").arg(key)))
            << "handler reads \"" << key.toStdString()
            << "\" but inputSchema.properties never declares it — a strict "
               "client refuses the call, and ANTS-2175 reports the argument as "
               "ignored on the call it steered";
    }
}

// INV-10 and INV-4 are covered by INSPECTION, not behaviour, and the reason is
// the same one ANTS-3855 gives for cmdRoadmapMigrate: the handler opens
// RoadmapStore::defaultPath(), which is the developer's REAL machine-global
// store. A test that drove it would write live data — which is how ANTS-3856's
// fixture row got there. So the properties are asserted against the source.

// INV-10 — a dry_run send writes nothing and claims nothing in the past tense.
//
// The strong half is the SECOND assertion: the preview must not reach the
// writer at all. A preview that called sendMessage() and rolled back would
// still satisfy "no row survives" while having taken a write lock on a store
// other sessions share.
TEST(SessionMessage, Inv10DryRunNeitherWritesNorClaimsPastTense) {
    const QString h = readSrc("remotecontrol_session_message.cpp");
    ASSERT_FALSE(h.isEmpty());

    // ANTS-5741 — the single-slug send and the broadcast each have a preview:
    // the broadcast's dry-run branch and sendPreview(). Both are checked.
    const auto checkPreview = [](const QString &branch) {
        EXPECT_TRUE(branch.contains(QStringLiteral("would_send")))
            << "ANTS-4463: a preview carries a would-be field, never message_id";
        EXPECT_FALSE(branch.contains(QStringLiteral("message_id")))
            << "ANTS-4463: a past-tense field on a preview lets a caller read it "
               "as a completed write";
        EXPECT_FALSE(branch.contains(QStringLiteral("sendMessage(")))
            << "the preview must stop SHORT of the writer, not write and roll back";
    };
    const auto upToReturn = [&h](int at) {
        const int end = h.indexOf(QStringLiteral("return QJsonDocument(c.out);"), at);
        return end > at ? codeOnly(h.mid(at, end - at)) : QString();
    };
    const int broadcastAt = h.indexOf(QStringLiteral("if (c.dryRun) {"));
    ASSERT_GE(broadcastAt, 0) << "the broadcast's dry-run branch moved";
    checkPreview(upToReturn(broadcastAt));
    const int previewAt = h.indexOf(QStringLiteral("QJsonDocument sendPreview("));
    ASSERT_GE(previewAt, 0) << "sendPreview moved";
    checkPreview(upToReturn(previewAt));

    // The single-slug send reaches the preview BEFORE the writer.
    const int sendAt = h.indexOf(QStringLiteral("QJsonDocument opSend("));
    ASSERT_GE(sendAt, 0);
    const QString send = codeOnly(h.mid(sendAt));
    const int toPreview = send.indexOf(QStringLiteral("return sendPreview("));
    ASSERT_GE(toPreview, 0);
    EXPECT_LT(toPreview, send.indexOf(QStringLiteral("sendMessage(")));

    // § 2.6 — the prune is a write, so a dry run must not trigger it either.
    // Against an empty inbox a pruning preview is indistinguishable from a
    // clean one, which is why this is asserted here rather than by fixture.
    const QString guard = QString::fromStdString(ants_test::slurpFunctionBody(
        h.toStdString(), "void pruneAfterWrite() const"));
    ASSERT_FALSE(guard.isEmpty());
    const int bail = guard.indexOf(
        QRegularExpression(QStringLiteral("if\\s*\\(dryRun\\)\\s*return;")));
    EXPECT_TRUE(bail >= 0 && bail < guard.indexOf(QStringLiteral("pruneAckedMail(")))
        << "pruneAfterWrite must exclude a dry run — a preview that prunes "
           "destroys aged mail to measure itself";
}

// The single-slug preview checks its arguments with the store's own
// mailArgsError(), so it refuses what the real send refuses. A hand copy in
// the handler checked the body alone and passed an over-cap from_session.
TEST(SessionMessage, DryRunSendSharesTheStoresArgumentCheck) {
    const QString h = codeOnly(readSrc("remotecontrol_session_message.cpp"));
    ASSERT_FALSE(h.isEmpty());
    EXPECT_TRUE(h.contains(QStringLiteral("RoadmapStore::mailArgsError(")))
        << "the preview must call the store's argument check";
    EXPECT_FALSE(h.contains(QStringLiteral("kMailBodyMaxBytes")))
        << "the handler keeps its own copy of the body cap check";

    const QString longSession(RoadmapStore::kMailSessionMaxBytes + 1, QLatin1Char('s'));
    EXPECT_FALSE(RoadmapStore::mailArgsError(QStringLiteral("hi"), longSession).isEmpty());
    EXPECT_FALSE(RoadmapStore::mailArgsError(QString(), QString()).isEmpty());
    EXPECT_TRUE(RoadmapStore::mailArgsError(QStringLiteral("hi"), QString()).isEmpty());
}

// ANTS-5594 — a caller_cwd inside a registered project (its src/, say) finds
// that project's mailbox. The walk is status_bar_mail_chip INV-1's; this pins
// that the handler uses it rather than the exact-root lookup. ANTS-5667 maps
// the folder through repoRootOf first; its behaviour is ProjectRepoRoot's.
TEST(SessionMessage, Ants5594SubdirectoryCallerFindsItsProject) {
    const QString h = codeOnly(readSrc("remotecontrol_session_message.cpp"));
    ASSERT_FALSE(h.isEmpty());
    EXPECT_TRUE(h.contains(QStringLiteral(
        "store.projectIdContaining(ProjectSettings::repoRootOf(cwd)")))
        << "the caller's project must be found by walking up from caller_cwd";
    EXPECT_FALSE(h.contains(QStringLiteral("projectIdForRoot(")))
        << "an exact-root lookup refuses no_project from a subdirectory";
}

// INV-4 — session_orient reports the INBOX, never the outbox, and emits no
// block at all when there is nothing unacked.
TEST(SessionMessage, Inv4OrientReportsTheInboxOnly) {
    const QString st = readSrc("remotecontrol_state.cpp");
    ASSERT_FALSE(st.isEmpty());

    const int at = st.indexOf(QStringLiteral("mail_pending (ANTS-4622"));
    ASSERT_GE(at, 0) << "no mail_pending block in session_orient";
    const QString block = codeOnly(QString::fromStdString(ants_test::slurpFunctionBody(
        st.toStdString(), "QJsonObject RemoteControl::buildMailPendingBlock(")));

    // The summary reader is scoped to the caller's own inbox; nothing in the
    // block reads mail this project SENT.
    EXPECT_TRUE(block.contains(QStringLiteral("mailSummaryFor")))
        << "the block must use the bounded summary, not load message bodies "
           "on a call that runs at every session start";
    // Emitted only when non-zero — a present-and-zero block would churn the
    // orient ETag for the 30 days acked rows linger (ANTS-3631's shape).
    EXPECT_TRUE(block.contains(QStringLiteral("unacked > 0")))
        << "the block must be omitted when nothing is unacked";
    // projectIdForRoot, never registerProject: a READ must not register the
    // caller into a machine-global store.
    EXPECT_TRUE(block.contains(QStringLiteral("projectIdForRoot")));
    EXPECT_FALSE(block.contains(QStringLiteral("registerProject")))
        << "an orientation READ must never register a project";
}

// ANTS-5499 — a send racing another connection's write waits for it instead
// of failing "database is locked". The other connection holds the write lock,
// writes, and commits after the send has started. A send that reads before it
// claims the write lock holds a snapshot that commit makes stale, and SQLite
// refuses that upgrade at once, without honouring busy_timeout.
TEST(SessionMessage, Ants5499SendWaitsOutAConcurrentWriter) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    ASSERT_GT(a, 0);
    ASSERT_GT(f.addProject(QStringLiteral("beta")), 0);
    {
        QSqlQuery q(RoadmapStoreTestAccess::db(*f.store));
        ASSERT_TRUE(q.exec(QStringLiteral("CREATE TABLE race_probe (v INTEGER)")));
    }

    const QString path = f.dir.filePath(QStringLiteral("mail.sqlite"));
    std::promise<void> locked;
    auto lockedFuture = locked.get_future();
    bool began = false, inserted = false;   // read after join()
    std::thread writer([&path, &locked, &began, &inserted] {
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"),
                                                        QStringLiteral("ants5499_writer"));
            db.setDatabaseName(path);
            if (db.open()) {
                QSqlQuery q(db);
                began = q.exec(QStringLiteral("BEGIN IMMEDIATE"));
                inserted = q.exec(QStringLiteral("INSERT INTO race_probe VALUES (1)"));
                locked.set_value();
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                q.exec(QStringLiteral("COMMIT"));
            } else {
                locked.set_value();
            }
            db.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("ants5499_writer"));
    });
    lockedFuture.wait();

    QString code, err;
    qint64 id = 0;
    const bool sent = f.store->sendMessage(a, QStringLiteral("beta"),
                                           QStringLiteral("hello"), QString(),
                                           QString::fromLatin1(kT1), &id, &code, &err);
    writer.join();
    EXPECT_TRUE(began && inserted) << "the other connection never held the write lock";
    EXPECT_TRUE(sent) << code.toStdString() << ": " << err.toStdString();
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 1);
}

// ANTS-6720 — a deduped send writes nothing while an UNACKED message from the
// same sender to the same project carries the identical body, and answers
// with that message's id. Once it is acked, the same body sends again: an old
// fault that recurs after it was read is news.
TEST(SessionMessage, Ants6720DedupeReturnsTheUnackedDuplicate) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("beta"));
    ASSERT_TRUE(a && b);
    const QString t = QString::fromLatin1(kT1);
    const QString count = QStringLiteral("SELECT count(*) FROM message");

    qint64 first = 0;
    QString code, err;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("beta"), QStringLiteral("x"),
                                     QString(), t, &first, &code, &err)) << err.toStdString();

    qint64 id = 0;
    bool dup = false;
    ASSERT_TRUE(f.store->sendMessageDeduped(a, QStringLiteral("beta"), QStringLiteral("x"),
                                            QString(), t, &id, &dup, &code, &err))
        << err.toStdString();
    EXPECT_TRUE(dup);
    EXPECT_EQ(id, first);
    EXPECT_EQ(rowCount(*f.store, count), 1) << "a duplicate wrote a row";

    ASSERT_TRUE(f.store->sendMessageDeduped(a, QStringLiteral("beta"), QStringLiteral("y"),
                                            QString(), t, &id, &dup, &code, &err));
    EXPECT_FALSE(dup) << "a different body is not a duplicate";
    EXPECT_NE(id, first);
    EXPECT_EQ(rowCount(*f.store, count), 2);

    bool already = false;
    ASSERT_TRUE(f.store->ackMessage(b, first, t, &already, &code, &err)) << err.toStdString();
    ASSERT_TRUE(f.store->sendMessageDeduped(a, QStringLiteral("beta"), QStringLiteral("x"),
                                            QString(), t, &id, &dup, &code, &err));
    EXPECT_FALSE(dup) << "an acked message is no longer a duplicate";
    EXPECT_EQ(rowCount(*f.store, count), 3);
}

// The match is per sender: two projects reporting the same text both land.
TEST(SessionMessage, Ants6720DedupeIsPerSender) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 c = f.addProject(QStringLiteral("gamma"));
    ASSERT_TRUE(a && c && f.addProject(QStringLiteral("beta")));
    const QString t = QString::fromLatin1(kT1);
    qint64 id = 0;
    bool dup = false;
    QString code, err;
    ASSERT_TRUE(f.store->sendMessageDeduped(a, QStringLiteral("beta"), QStringLiteral("x"),
                                            QString(), t, &id, &dup, &code, &err));
    ASSERT_TRUE(f.store->sendMessageDeduped(c, QStringLiteral("beta"), QStringLiteral("x"),
                                            QString(), t, &id, &dup, &code, &err));
    EXPECT_FALSE(dup) << "another sender's identical message is not this sender's duplicate";
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 2);
}

// The deduped send keeps every refusal the plain send has.
TEST(SessionMessage, Ants6720DedupeKeepsTheSendRefusals) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    ASSERT_TRUE(a);
    qint64 id = 0;
    bool dup = false;
    QString code, err;
    EXPECT_FALSE(f.store->sendMessageDeduped(a, QStringLiteral("nope"), QStringLiteral("x"),
                                             QString(), QString::fromLatin1(kT1), &id, &dup,
                                             &code, &err));
    EXPECT_EQ(code, QStringLiteral("unknown_project"));
    EXPECT_FALSE(f.store->sendMessageDeduped(a, QStringLiteral("alpha"), QString(), QString(),
                                             QString::fromLatin1(kT1), &id, &dup, &code, &err));
    EXPECT_EQ(code, QStringLiteral("bad_args"));
    ASSERT_TRUE(f.addProject(QStringLiteral("beta")));
    fillInbox(*f.store, a, QStringLiteral("beta"));
    EXPECT_FALSE(f.store->sendMessageDeduped(a, QStringLiteral("beta"), QStringLiteral("new"),
                                             QString(), QString::fromLatin1(kT1), &id, &dup,
                                             &code, &err));
    EXPECT_EQ(code, QStringLiteral("inbox_full"));
}

// The read the dry run uses: 0 when there is no unacked duplicate.
TEST(SessionMessage, Ants6720UnackedDuplicateIsARead) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("beta"));
    ASSERT_TRUE(a && b);
    QString code, err;
    EXPECT_EQ(f.store->unackedDuplicate(a, b, QStringLiteral("x"), &err), qint64(0));
    qint64 id = 0;
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("beta"), QStringLiteral("x"), QString(),
                                     QString::fromLatin1(kT1), &id, &code, &err));
    EXPECT_EQ(f.store->unackedDuplicate(a, b, QStringLiteral("x"), &err), id);
    EXPECT_EQ(f.store->unackedDuplicate(b, b, QStringLiteral("x"), &err), qint64(0));
}

// ANTS-6720 — op:"projects" and `dedupe` are declared, and the dry run finds
// a duplicate with the read, never the writer.
TEST(SessionMessage, Ants6720SchemaAndPreview) {
    const QString block = sessionMessageToolBlock();
    ASSERT_FALSE(block.isEmpty());
    EXPECT_TRUE(block.contains(QStringLiteral("e.append(QStringLiteral(\"projects\"))")));
    EXPECT_TRUE(block.contains(QStringLiteral("props[\"dedupe\"]")));

    const QString h = codeOnly(readSrc("remotecontrol_session_message.cpp"));
    const int previewAt = h.indexOf(QStringLiteral("QJsonDocument sendPreview("));
    ASSERT_GE(previewAt, 0);
    const int end = h.indexOf(QStringLiteral("return QJsonDocument(c.out);"), previewAt);
    const QString preview = h.mid(previewAt, end - previewAt);
    EXPECT_TRUE(preview.contains(QStringLiteral("unackedDuplicate(")));
    EXPECT_FALSE(preview.contains(QStringLiteral("sendMessageDeduped(")));
    EXPECT_TRUE(h.contains(QStringLiteral("GitOrigin::githubRepo(")))
        << "op:\"projects\" reports each project's GitHub owner/name";
}

// ANTS-6720 — the owner/name op:"projects" reports, read from .git/config's
// [remote "origin"] url. Moved from mainwindow_repo.cpp, which still uses it.
TEST(SessionMessage, Ants6720GithubRepoFromOrigin) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto repoWith = [&](const char *name, const QByteArray &config) {
        const QString root = dir.filePath(QString::fromLatin1(name));
        QDir().mkpath(root + QStringLiteral("/.git"));
        QFile f(root + QStringLiteral("/.git/config"));
        EXPECT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(config);
        return root;
    };
    EXPECT_EQ(GitOrigin::githubRepo(repoWith("https",
                  "[core]\n\tbare = false\n[remote \"origin\"]\n"
                  "\turl = https://github.com/milnet01/LottoTracker.git\n")),
              QStringLiteral("milnet01/LottoTracker"));
    EXPECT_EQ(GitOrigin::githubRepo(repoWith("ssh",
                  "[remote \"origin\"]\n\turl = git@github.com:milnet01/ants-terminal\n")),
              QStringLiteral("milnet01/ants-terminal"));
    EXPECT_EQ(GitOrigin::githubRepo(repoWith("upstream-only",
                  "[remote \"upstream\"]\n\turl = https://github.com/x/y.git\n")),
              QString()) << "only origin counts";
    EXPECT_EQ(GitOrigin::githubRepo(repoWith("gitlab",
                  "[remote \"origin\"]\n\turl = https://gitlab.com/x/y.git\n")),
              QString()) << "a non-GitHub origin has no owner/name here";
    EXPECT_EQ(GitOrigin::githubRepo(dir.filePath(QStringLiteral("absent"))), QString());
}

// ANTS-6726 — every GitHub remote, origin first, so a fork whose origin is
// the upstream (rusty-psn) still matches its project.
TEST(SessionMessage, Ants6726GithubReposListsEveryRemote) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto repoWith = [&](const char *name, const QByteArray &config) {
        const QString root = dir.filePath(QString::fromLatin1(name));
        QDir().mkpath(root + QStringLiteral("/.git"));
        QFile f(root + QStringLiteral("/.git/config"));
        EXPECT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(config);
        return root;
    };
    EXPECT_EQ(GitOrigin::githubRepos(repoWith("fork",
                  "[remote \"fork\"]\n\turl = https://github.com/milnet01/rusty-psn.git\n"
                  "[remote \"gitlab\"]\n\turl = https://gitlab.com/x/y.git\n"
                  "[remote \"origin\"]\n\turl = https://github.com/RainbowCookie32/rusty-psn.git\n"
                  "[remote \"mirror\"]\n\turl = git@github.com:milnet01/rusty-psn\n")),
              QStringList({QStringLiteral("RainbowCookie32/rusty-psn"),
                           QStringLiteral("milnet01/rusty-psn")}))
        << "origin first, then the others in file order; non-GitHub and repeats dropped";
    EXPECT_EQ(GitOrigin::githubRepos(repoWith("no-origin",
                  "[remote \"upstream\"]\n\turl = https://github.com/x/y.git\n")),
              QStringList({QStringLiteral("x/y")}));
    EXPECT_TRUE(GitOrigin::githubRepos(dir.filePath(QStringLiteral("absent"))).isEmpty());

    const QString h = codeOnly(readSrc("remotecontrol_session_message.cpp"));
    EXPECT_TRUE(h.contains(QStringLiteral("GitOrigin::githubRepos(")))
        << "op:\"projects\" reports every GitHub remote";
}

// ANTS-5699 — an inbox row carries a subject line, not the body, unless the
// body is one short line or the caller asked for bodies.
TEST(SessionMessage, Ants5699InboxRowCarriesASubjectLine) {
    const QString longBody = QStringLiteral(
        "\nants-terminal: ANTS-1 shipped.\nSecond line with the detail.\nThird.");
    const QJsonObject lean = RemoteControl::mailBodyFields(longBody, false);
    EXPECT_FALSE(lean.contains(QStringLiteral("body")));
    EXPECT_EQ(lean.value(QStringLiteral("subject")).toString(),
              QStringLiteral("ants-terminal: ANTS-1 shipped."));
    EXPECT_EQ(lean.value(QStringLiteral("body_bytes")).toInt(), longBody.toUtf8().size());

    const QJsonObject whole = RemoteControl::mailBodyFields(longBody, true);
    EXPECT_EQ(whole.value(QStringLiteral("body")).toString(), longBody);
    EXPECT_FALSE(whole.contains(QStringLiteral("subject")));

    // One short line IS the message: a second call would fetch nothing new.
    const QJsonObject brief = RemoteControl::mailBodyFields(QStringLiteral("drop both"), false);
    EXPECT_EQ(brief.value(QStringLiteral("body")).toString(), QStringLiteral("drop both"));
    EXPECT_FALSE(brief.contains(QStringLiteral("subject")));

    // A single line past the cap is clipped, and says so with an ellipsis.
    const QString wide(400, QLatin1Char('x'));
    const QJsonObject clipped = RemoteControl::mailBodyFields(wide, false);
    const QString subject = clipped.value(QStringLiteral("subject")).toString();
    EXPECT_EQ(subject.size(), RoadmapStore::kMailPreviewChars + 1);
    EXPECT_TRUE(subject.endsWith(QChar(0x2026)));
    EXPECT_EQ(clipped.value(QStringLiteral("body_bytes")).toInt(), 400);
}

// ANTS-7825 — op:"send" takes a `subject`: it becomes the body's first line,
// which is the line an inbox row shows as its subject.
TEST(SessionMessage, Ants7825SubjectBecomesTheFirstLine) {
    const QString sent = RemoteControl::mailBodyWithSubject(
        QStringLiteral("ANTS-1 shipped"), QStringLiteral("The detail.\nMore."));
    EXPECT_EQ(sent, QStringLiteral("ANTS-1 shipped\n\nThe detail.\nMore."));
    EXPECT_EQ(RemoteControl::mailBodyFields(sent, false)
                  .value(QStringLiteral("subject")).toString(),
              QStringLiteral("ANTS-1 shipped"))
        << "the inbox row shows the subject that was sent";
    EXPECT_EQ(RemoteControl::mailBodyWithSubject(QString(), QStringLiteral("only body")),
              QStringLiteral("only body"));
    EXPECT_EQ(RemoteControl::mailBodyWithSubject(QStringLiteral("only subject"), QString()),
              QStringLiteral("only subject"));

    // The handler composes it on every send path, refuses a subject holding a
    // newline, and the schema declares the argument (Inv7 checks reads too).
    const QString h = codeOnly(readSrc("remotecontrol_session_message.cpp"));
    EXPECT_TRUE(h.contains(QStringLiteral(
        "mailBodyWithSubject(subject, text)")));
    EXPECT_TRUE(sessionMessageToolBlock().contains(QStringLiteral("props[\"subject\"]")));
}

// ANTS-5699 — the handler wiring, by inspection (see INV-10's note): a page
// asks for lean rows, one message by id or include_body asks for whole ones,
// and the schema declares the argument.
TEST(SessionMessage, Ants5699InboxAsksForBodiesOnlyOnRequest) {
    const QString h = codeOnly(readSrc("remotecontrol_session_message.cpp"));
    ASSERT_FALSE(h.isEmpty());
    EXPECT_TRUE(h.contains(QStringLiteral(
        "id != 0 || c.req.value(QStringLiteral(\"include_body\")).toBool(false)")));
    EXPECT_TRUE(h.contains(QStringLiteral("bodies_omitted")));
    EXPECT_TRUE(h.contains(QStringLiteral("bodies_hint")));
    EXPECT_TRUE(sessionMessageToolBlock().contains(QStringLiteral("props[\"include_body\"]")));
}

// ANTS-5700 — one send to a list of projects: each named project gets one
// copy, a repeat is sent once, and an unknown slug is refused by name while
// the rest still receive. A dry run reports the same split and writes nothing.
TEST(SessionMessage, Ants5700SendToAListOfProjects) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));
    const qint64 c = f.addProject(QStringLiteral("charlie"));
    ASSERT_GT(a, 0);
    const QStringList to{QStringLiteral("bravo"), QStringLiteral("never-registered"),
                         QStringLiteral("bravo"), QStringLiteral("charlie")};

    QString code, err;
    QVector<RoadmapStore::BroadcastOutcome> got;
    ASSERT_TRUE(f.store->sendToMany(a, to, QStringLiteral("to some"), QString(),
                                    QString::fromLatin1(kT1), true, &got, &code, &err))
        << err.toStdString();
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message")), 0)
        << "a dry run wrote";
    ASSERT_EQ(got.size(), 3);
    EXPECT_EQ(got[1].code, QStringLiteral("unknown_project"));
    EXPECT_EQ(got[0].messageId, 0);

    ASSERT_TRUE(f.store->sendToMany(a, to, QStringLiteral("to some"), QString(),
                                    QString::fromLatin1(kT1), false, &got, &code, &err))
        << err.toStdString();
    EXPECT_EQ(inboxRows(*f.store, b), 1) << "a repeated slug is sent once";
    EXPECT_EQ(inboxRows(*f.store, c), 1);
    EXPECT_EQ(inboxRows(*f.store, a), 0);
    ASSERT_EQ(got.size(), 3);
    EXPECT_EQ(got[0].toSlug, QStringLiteral("bravo"));
    EXPECT_GT(got[0].messageId, 0);
    EXPECT_EQ(got[1].toSlug, QStringLiteral("never-registered"));
    EXPECT_EQ(got[1].code, QStringLiteral("unknown_project"));
    EXPECT_EQ(got[1].messageId, 0);
    EXPECT_EQ(got[2].toSlug, QStringLiteral("charlie"));
    EXPECT_TRUE(got[2].code.isEmpty());

    // The whole call refuses on a bad body, before any recipient is tried.
    EXPECT_FALSE(f.store->sendToMany(a, to, QString(), QString(),
                                     QString::fromLatin1(kT1), false, &got, &code, &err));
    EXPECT_EQ(code, QStringLiteral("bad_args"));

    // One full inbox refuses that recipient alone; the rest still receive.
    fillInbox(*f.store, a, QStringLiteral("charlie"));
    const int bravoBefore = inboxRows(*f.store, b);
    ASSERT_TRUE(f.store->sendToMany(a, {QStringLiteral("charlie"), QStringLiteral("bravo")},
                                    QStringLiteral("again"), QString(),
                                    QString::fromLatin1(kT1), false, &got, &code, &err))
        << err.toStdString();
    ASSERT_EQ(got.size(), 2);
    EXPECT_EQ(got[0].code, QStringLiteral("inbox_full"));
    EXPECT_GT(got[1].messageId, 0);
    EXPECT_EQ(inboxRows(*f.store, b), bravoBefore + 1);
}

// ANTS-6637 — the unknown_project message names the verb on every path that
// sends it: the send, its dry-run preview and the outbox filter. The verb
// opens RoadmapStore::defaultPath(), so XDG_DATA_HOME points into tmp first.
TEST(SessionMessage, Ants6637UnknownProjectNamesTheVerb) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("xdg")).toUtf8());
    ASSERT_TRUE(RoadmapStore::defaultPath().startsWith(tmp.path()))
        << "the store must be sandboxed: " << RoadmapStore::defaultPath().toStdString();
    ASSERT_TRUE(QDir().mkpath(tmp.filePath(QStringLiteral("alpha"))));
    const QString root = QFileInfo(tmp.filePath(QStringLiteral("alpha"))).canonicalFilePath();
    {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        ASSERT_TRUE(store.registerProject(root, QStringLiteral("alpha"),
                                          QStringLiteral("alpha"), &err).has_value())
            << err.toStdString();
    }
    RemoteControl rc(nullptr);
    const auto call = [&](QJsonObject req) {
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("to")]         = QStringLiteral("never-registered");
        return rc.cmdSessionMessage(req).object();
    };
    const QJsonObject send{{QStringLiteral("op"), QStringLiteral("send")},
                           {QStringLiteral("body"), QStringLiteral("hi")}};
    QJsonObject preview = send;
    preview[QStringLiteral("dry_run")] = true;
    for (const QJsonObject &req :
         {send, preview, QJsonObject{{QStringLiteral("op"), QStringLiteral("outbox")}}}) {
        const QJsonObject r = call(req);
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QStringLiteral("unknown_project"))
            << QJsonDocument(r).toJson().toStdString();
        EXPECT_TRUE(r.value(QStringLiteral("error")).toString()
                        .startsWith(QStringLiteral("session_message: ")))
            << QJsonDocument(r).toJson().toStdString();
    }
}

// ANTS-5700 — the handler routes an array `to` to sendToMany and the schema
// admits an array (by inspection; see INV-10's note).
TEST(SessionMessage, Ants5700HandlerRoutesAnArrayTo) {
    const QString h = codeOnly(readSrc("remotecontrol_session_message.cpp"));
    EXPECT_TRUE(h.contains(QStringLiteral("c.store.sendToMany(")));
    EXPECT_TRUE(h.contains(QStringLiteral("req.value(QStringLiteral(\"to\")).isArray()")));
    const QString block = sessionMessageToolBlock();
    EXPECT_TRUE(block.contains(QStringLiteral("toProp[\"anyOf\"]")));
}

// ANTS-7398 — the three send paths (sendMessage, sendToMany, broadcastMessage)
// share one recipient step: look the slug up, refuse a full inbox, insert.
// Before the merge, sendMessage reported a failed lookup query as
// unknown_project (ANTS-5864) while sendToMany reported io_error. Renaming the
// project table away makes every lookup query fail, so each path must answer
// io_error, never a refusal that reads like a mistyped slug.
TEST(SessionMessage, Ants7398LookupFailureIsIoErrorOnEveryPath) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    ASSERT_GT(f.addProject(QStringLiteral("bravo")), 0);
    QSqlQuery drop(RoadmapStoreTestAccess::db(*f.store));
    ASSERT_TRUE(drop.exec(QStringLiteral("ALTER TABLE project RENAME TO project_gone")));

    QString code, err;
    qint64 id = 0;
    EXPECT_FALSE(f.store->sendMessage(a, QStringLiteral("bravo"), QStringLiteral("hi"),
                                      QString(), QString::fromLatin1(kT1), &id,
                                      &code, &err));
    EXPECT_EQ(code, QStringLiteral("io_error")) << "sendMessage: " << err.toStdString();

    QVector<RoadmapStore::BroadcastOutcome> got;
    code.clear();
    EXPECT_FALSE(f.store->sendToMany(a, {QStringLiteral("bravo")}, QStringLiteral("hi"),
                                     QString(), QString::fromLatin1(kT1), false, &got,
                                     &code, &err));
    EXPECT_EQ(code, QStringLiteral("io_error")) << "sendToMany: " << err.toStdString();

    code.clear();
    EXPECT_FALSE(f.store->broadcastMessage(a, QStringLiteral("hi"), QString(),
                                           QString::fromLatin1(kT1), false, false,
                                           &got, &code, &err));
    EXPECT_EQ(code, QStringLiteral("io_error")) << "broadcastMessage: " << err.toStdString();
}

// ANTS-7398 — a full inbox gets the same refusal through every path, and a
// delivered copy is the same row whichever path wrote it.
TEST(SessionMessage, Ants7398EveryPathRefusesAFullInboxAndStoresTheSameRow) {
    Fixture f;
    ASSERT_TRUE(f.init());
    const qint64 a = f.addProject(QStringLiteral("alpha"));
    const qint64 b = f.addProject(QStringLiteral("bravo"));
    const qint64 c = f.addProject(QStringLiteral("charlie"));
    ASSERT_GT(c, 0);
    fillInbox(*f.store, a, QStringLiteral("bravo"));
    const int before = inboxRows(*f.store, b);

    // One copy to charlie through each path; the stored rows must match.
    QString code, err;
    qint64 id = 0;
    QVector<RoadmapStore::BroadcastOutcome> got;
    const QString sess = QStringLiteral("s1");
    ASSERT_TRUE(f.store->sendMessage(a, QStringLiteral("charlie"), QStringLiteral("same"),
                                     sess, QString::fromLatin1(kT1), &id, &code, &err))
        << err.toStdString();
    ASSERT_TRUE(f.store->sendToMany(a, {QStringLiteral("charlie")}, QStringLiteral("same"),
                                    sess, QString::fromLatin1(kT1), false, &got, &code,
                                    &err)) << err.toStdString();
    ASSERT_TRUE(f.store->broadcastMessage(a, QStringLiteral("same"), sess,
                                          QString::fromLatin1(kT1), false, false, &got,
                                          &code, &err)) << err.toStdString();
    EXPECT_EQ(rowCount(*f.store, QStringLiteral(
                  "SELECT count(DISTINCT from_project_id || '|' || from_session || '|' "
                  "|| created_at || '|' || body || '|' || coalesce(acked_at,'-')) "
                  "FROM message WHERE to_project_id = %1").arg(c)), 1)
        << "the three paths stored different rows";
    EXPECT_EQ(inboxRows(*f.store, c), 3);
    EXPECT_FALSE(f.store->sendMessage(a, QStringLiteral("bravo"), QStringLiteral("x"),
                                      QString(), QString::fromLatin1(kT1), &id, &code,
                                      &err));
    EXPECT_EQ(code, QStringLiteral("inbox_full"));
    ASSERT_TRUE(f.store->sendToMany(a, {QStringLiteral("bravo")}, QStringLiteral("x"),
                                    QString(), QString::fromLatin1(kT1), false, &got,
                                    &code, &err)) << err.toStdString();
    ASSERT_EQ(got.size(), 1);
    EXPECT_EQ(got[0].code, QStringLiteral("inbox_full"));
    EXPECT_EQ(got[0].messageId, 0);
    ASSERT_TRUE(f.store->broadcastMessage(a, QStringLiteral("x"), QString(),
                                          QString::fromLatin1(kT1), false, false, &got,
                                          &code, &err)) << err.toStdString();
    ASSERT_EQ(got.size(), 2);
    EXPECT_EQ(got[0].toSlug, QStringLiteral("bravo"));
    EXPECT_EQ(got[0].code, QStringLiteral("inbox_full"));
    EXPECT_EQ(inboxRows(*f.store, b), before) << "a full inbox took a row";
}

// ANTS-7398 — the cap comparison has one home, so a fix to it reaches every path.
TEST(SessionMessage, Ants7398InboxCapIsCheckedInOnePlace) {
    const QString src = codeOnly(readSrc("roadmapstore.cpp"));
    ASSERT_FALSE(src.isEmpty());
    EXPECT_EQ(src.count(QRegularExpression(
                  QStringLiteral(R"(>=\s*(RoadmapStore::)?kMailInboxCap)"))), 1);
    EXPECT_EQ(src.count(QStringLiteral("insertMessage(")), 2)
        << "insertMessage should have its definition and one caller";
}

// INV-17 (ANTS-5412) — send strips leaked tool-call markup from the subject
// and the body, stores the cleaned text, and names what it removed.
TEST(SessionMessage, Ants5412SendScrubsLeakedToolMarkup) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("xdg")).toUtf8());
    ASSERT_TRUE(RoadmapStore::defaultPath().startsWith(tmp.path()))
        << "the store must be sandboxed";
    const auto mk = [&](const char *leaf) {
        QDir().mkpath(tmp.filePath(QLatin1String(leaf)));
        return QFileInfo(tmp.filePath(QLatin1String(leaf))).canonicalFilePath();
    };
    const QString alpha = mk("alpha"), beta = mk("beta");
    qint64 alphaId = 0;
    {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        alphaId = store.registerProject(alpha, QStringLiteral("alpha"),
                                        QStringLiteral("alpha"), &err).value_or(0);
        ASSERT_GT(alphaId, 0) << err.toStdString();
        ASSERT_TRUE(store.registerProject(beta, QStringLiteral("beta"),
                                          QStringLiteral("beta"), &err).has_value());
    }
    RemoteControl rc(nullptr);
    const QJsonObject sent = rc.cmdSessionMessage(QJsonObject{
        {QStringLiteral("caller_cwd"), beta},
        {QStringLiteral("op"), QStringLiteral("send")},
        {QStringLiteral("to"), QStringLiteral("alpha")},
        {QStringLiteral("subject"), QStringLiteral("Heads up</invoke>")},
        {QStringLiteral("body"), QStringLiteral("The note.\n<parameter name=\"kind\">fix</parameter>")}}).object();
    ASSERT_TRUE(sent.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(sent).toJson().toStdString();
    EXPECT_EQ(sent.value(QStringLiteral("scrubbed_params")).toArray(),
              QJsonArray{QStringLiteral("kind")});
    EXPECT_FALSE(sent.value(QStringLiteral("removed_fragments")).toArray().isEmpty());

    RoadmapStore store(RoadmapStore::defaultPath());
    QString err;
    QVector<RoadmapStore::Message> rows;
    int unacked = 0;
    ASSERT_TRUE(store.open(&err));
    ASSERT_TRUE(store.inboxFor(alphaId, true, 0, 0, &rows, &unacked, &err));
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(rows.at(0).body.toStdString(), "Heads up\n\nThe note.");
}

// --- ANTS-6758 § 2.8 — snooze and lapse -------------------------------------
// Reads use SQLite's clock, so a row is put in the past or the far future.
namespace {
constexpr const char *kPast   = "2001-01-01T00:00:00Z";
constexpr const char *kFuture = "2999-01-01T00:00:00Z";

struct TimedInbox : Fixture {
    qint64 alpha = 0, bravo = 0;
    bool init() {
        if (!Fixture::init()) return false;
        alpha = addProject(QStringLiteral("alpha"));
        bravo = addProject(QStringLiteral("bravo"));
        return alpha > 0 && bravo > 0;
    }
    qint64 send(const char *body, const char *expiresAt = "") {
        QString code, err;
        qint64 id = 0;
        EXPECT_TRUE(store->sendMessage(alpha, QStringLiteral("bravo"), QString::fromLatin1(body),
                                       QString(), QString::fromLatin1(kT1), &id, &code, &err,
                                       nullptr, QString::fromLatin1(expiresAt)))
            << err.toStdString();
        return id;
    }
    void snooze(qint64 id, const char *until) {
        bool already = true;
        QString code, err;
        EXPECT_TRUE(store->snoozeMessage(bravo, id, QString::fromLatin1(until), &already, &code, &err))
            << err.toStdString();
        EXPECT_FALSE(already);
    }
    // The bodies bravo's inbox lists; the count and mailSummaryFor must agree.
    QStringList waiting(bool all = false) {
        QVector<RoadmapStore::Message> rows;
        int unacked = -1, summary = -1;
        QStringList senders, bodies;
        QString err;
        EXPECT_TRUE(store->inboxFor(bravo, all, 0, 0, &rows, &unacked, &err)) << err.toStdString();
        EXPECT_TRUE(store->mailSummaryFor(bravo, &summary, &senders, &err)) << err.toStdString();
        for (const auto &m : rows) bodies.prepend(m.body);
        EXPECT_EQ(unacked, summary);
        EXPECT_EQ(senders.isEmpty(), summary == 0);
        if (!all) {
            EXPECT_EQ(bodies.size(), summary);
        }
        return bodies;
    }
    bool hasTimingTable() {
        return rowCount(*store, QStringLiteral("SELECT count(*) FROM sqlite_master "
                                               "WHERE name = 'message_timing'")) == 1;
    }
};
}  // namespace

TEST(SessionMessage, Ants6758SnoozedMailWaitsOutOfTheWay) {
    TimedInbox f;
    ASSERT_TRUE(f.init());
    const qint64 later = f.send("later");
    f.send("now");
    EXPECT_FALSE(f.hasTimingTable()) << "an ordinary send creates nothing";
    f.snooze(later, kFuture);
    EXPECT_EQ(f.waiting(), QStringList{QStringLiteral("now")});
    EXPECT_EQ(f.waiting(true), (QStringList{QStringLiteral("later"), QStringLiteral("now")}));
    EXPECT_EQ(f.store->snoozedCount(f.bravo), 1);

    // The sender sees it is put off, and it is still unacked to them.
    QVector<RoadmapStore::SentMessage> sent;
    int unacked = 0;
    ASSERT_TRUE(f.store->outboxFor(f.alpha, 0, 0, 0, &sent, &unacked));
    EXPECT_EQ(unacked, 2);
    EXPECT_EQ(sent.last().snoozedUntil, QString::fromLatin1(kFuture));

    // Its time comes, and it is back.
    f.snooze(later, kPast);
    EXPECT_EQ(f.waiting().size(), 2);
    EXPECT_EQ(f.store->snoozedCount(f.bravo), 0);

    bool already = false;
    QString code, err;
    ASSERT_TRUE(f.store->ackMessage(f.bravo, later, QString::fromLatin1(kNew), &already, &code, &err));
    EXPECT_TRUE(f.store->snoozeMessage(f.bravo, later, QString::fromLatin1(kFuture), &already, &code, &err));
    EXPECT_TRUE(already);
    EXPECT_FALSE(f.store->snoozeMessage(f.alpha, later, QString::fromLatin1(kFuture), &already, &code, &err));
    EXPECT_EQ(code, QStringLiteral("not_found")) << "another project's mail";
}

TEST(SessionMessage, Ants6758UnreadMailLapsesOnlyWhenItsSenderSaidSo) {
    TimedInbox f;
    ASSERT_TRUE(f.init());
    f.send("plain");
    f.send("lapsed", kPast);
    f.send("current", kFuture);
    EXPECT_EQ(f.waiting(), (QStringList{QStringLiteral("plain"), QStringLiteral("current")}));
    EXPECT_EQ(f.waiting(true).size(), 3);
    int unacked = 0;
    ASSERT_TRUE(f.store->outboxFor(f.alpha, 0, 0, 0, nullptr, &unacked));
    EXPECT_EQ(unacked, 2) << "nobody is waited on for a lapsed message";

    // A snooze stops a message lapsing: the reader asked to see it again.
    const qint64 kept = f.send("kept", kPast);
    f.snooze(kept, kPast);
    EXPECT_TRUE(f.waiting().contains(QStringLiteral("kept")));

    // Read and acked long after it lapsed: the ack is new, so the row stays.
    const qint64 lateAck = f.send("late ack", kPast);
    bool already = false;
    QString code, err;
    ASSERT_TRUE(f.store->ackMessage(f.bravo, lateAck, QString::fromLatin1(kNew), &already, &code, &err));

    // The prune takes the lapsed one, its timing row with it, and no other.
    EXPECT_EQ(f.store->pruneAckedMail(f.bravo, QString::fromLatin1(kCut)), 1);
    EXPECT_EQ(f.waiting(true), (QStringList{QStringLiteral("plain"), QStringLiteral("current"),
                                            QStringLiteral("kept"), QStringLiteral("late ack")}));
    EXPECT_EQ(rowCount(*f.store, QStringLiteral("SELECT count(*) FROM message_timing")), 3);
}

TEST(SessionMessage, Ants6758CapAndDedupeCountOpenMail) {
    TimedInbox f;
    ASSERT_TRUE(f.init());
    const auto dedupe = [&f] {
        QString code, err;
        qint64 id = 0;
        bool dup = false;
        EXPECT_TRUE(f.store->sendMessageDeduped(f.alpha, QStringLiteral("bravo"), QStringLiteral("same"),
                                                QString(), QString::fromLatin1(kT1), &id, &dup, &code, &err));
        return dup;
    };
    f.send("same", kPast);
    EXPECT_FALSE(dedupe()) << "a lapsed copy does not stand in for a new one";
    EXPECT_TRUE(dedupe());

    for (int i = 1; i < RoadmapStore::kMailInboxCap; ++i) f.snooze(f.send("x"), kFuture);
    QVector<RoadmapStore::BroadcastOutcome> out;
    QString code, err;
    ASSERT_TRUE(f.store->sendToMany(f.alpha, {QStringLiteral("bravo")}, QStringLiteral("y"), QString(),
                                    QString::fromLatin1(kT1), true, &out, &code, &err));
    EXPECT_EQ(out.value(0).code, QStringLiteral("inbox_full")) << "a snooze frees no slot";
}

TEST(SessionMessage, Ants6758TheVerbSnoozesExpiresAndPreviews) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("xdg")).toUtf8());
    ASSERT_TRUE(RoadmapStore::defaultPath().startsWith(tmp.path()));
    QHash<QString, QString> roots;
    {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        for (const QString &slug : {QStringLiteral("alpha"), QStringLiteral("bravo")}) {
            ASSERT_TRUE(QDir().mkpath(tmp.filePath(slug)));
            roots[slug] = QFileInfo(tmp.filePath(slug)).canonicalFilePath();
            ASSERT_TRUE(store.registerProject(roots[slug], slug, slug, &err).has_value());
        }
    }
    RemoteControl rc(nullptr);
    const auto as = [&](const char *who, QJsonObject req) {
        req[QStringLiteral("caller_cwd")] = roots[QString::fromLatin1(who)];
        return rc.cmdSessionMessage(req).object();
    };
    const auto text = [](const QJsonObject &o) { return QJsonDocument(o).toJson().toStdString(); };

    // Every send form carries the end date and says so.
    for (const QJsonValue &to : {QJsonValue("bravo"), QJsonValue("*"), QJsonValue(QJsonArray{"bravo"})}) {
        const QJsonObject r = as("alpha", {{"op", "send"}, {"to", to}, {"body", "hi"}, {"days", 7}});
        EXPECT_TRUE(r.contains("expires_at")) << text(r);
    }
    const QJsonObject inbox = as("bravo", {});
    ASSERT_EQ(inbox.value("unacked_count").toInt(), 3) << text(inbox);
    EXPECT_FALSE(inbox.contains("snoozed_count"));
    for (const QJsonValue v : inbox.value("messages").toArray())
        EXPECT_TRUE(v.toObject().contains("expires_at")) << text(inbox);
    EXPECT_FALSE(as("alpha", {{"op", "send"}, {"to", "bravo"}, {"body", "b"}}).contains("expires_at"));

    // A dry run of either mark writes nothing.
    const QJsonValue id = inbox.value("messages").toArray().first().toObject().value("message_id");
    for (const char *op : {"ack", "snooze"}) {
        const QJsonObject r = as("bravo", {{"op", op}, {"message_id", id}, {"days", 3}, {"dry_run", true}});
        EXPECT_TRUE(r.value(QStringLiteral("would_") + QLatin1String(op)).toBool()) << text(r);
    }
    EXPECT_EQ(as("bravo", {}).value("unacked_count").toInt(), 4);

    // days:0 on mail nobody put aside writes nothing, so it can still lapse.
    EXPECT_FALSE(as("bravo", {{"op", "snooze"}, {"message_id", id}, {"days", 0}}).contains("snoozed_until"));
    EXPECT_FALSE(as("bravo", {{"message_id", id}}).value("messages").toArray().first().toObject()
                     .contains("snoozed_until"));

    EXPECT_TRUE(as("bravo", {{"op", "snooze"}, {"message_id", id}, {"days", 3}}).contains("snoozed_until"));
    QJsonObject after = as("bravo", {});
    EXPECT_EQ(after.value("unacked_count").toInt(), 3) << text(after);
    EXPECT_EQ(after.value("snoozed_count").toInt(), 1);
    as("bravo", {{"op", "snooze"}, {"message_id", id}, {"days", 0}});
    after = as("bravo", {});
    EXPECT_EQ(after.value("unacked_count").toInt(), 4) << text(after);
    EXPECT_FALSE(after.contains("snoozed_count"));

    for (const QJsonObject &bad : {QJsonObject{{"op", "snooze"}, {"message_id", id}},
                                   QJsonObject{{"op", "snooze"}, {"days", 2}},
                                   QJsonObject{{"op", "snooze"}, {"message_id", id}, {"days", 366}},
                                   QJsonObject{{"op", "send"}, {"to", "alpha"}, {"body", "x"}, {"days", 0}}})
        EXPECT_EQ(as("bravo", bad).value("code").toString(), QStringLiteral("bad_args")) << text(bad);

    // A preview refuses what the send would: here, a full inbox.
    {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString code, err;
        ASSERT_TRUE(store.open(&err));
        const auto alpha = store.projectIdForSlug(QStringLiteral("alpha"));
        ASSERT_TRUE(alpha.has_value());
        while (store.sendMessage(*alpha, QStringLiteral("bravo"), QStringLiteral("x"), QString(),
                                 QString::fromLatin1(kT1), nullptr, &code, &err)) {}
        ASSERT_EQ(code, QStringLiteral("inbox_full"));
    }
    EXPECT_EQ(as("alpha", {{"op", "send"}, {"to", "bravo"}, {"body", "x"}, {"dry_run", true}}).value("code").toString(),
              QStringLiteral("inbox_full"));
}

// ANTS-8149 — op:"unread" counts the waiting mail of a list of folders in one
// call, for a caller whose own project is not registered, and marks nothing.
TEST(SessionMessage, Ants8149UnreadCountsAListOfFolders) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("xdg")).toUtf8());
    ASSERT_TRUE(RoadmapStore::defaultPath().startsWith(tmp.path()))
        << "the store must be sandboxed: " << RoadmapStore::defaultPath().toStdString();
    const auto folder = [&](const char *name) {
        const QString path = tmp.filePath(QString::fromLatin1(name));
        EXPECT_TRUE(QDir().mkpath(path));
        return QFileInfo(path).canonicalFilePath();
    };
    const QString alpha = folder("alpha");
    const QString bravo = folder("bravo");
    const QString below = folder("bravo/docs");
    const QString stranger = folder("stranger");
    {
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        ASSERT_TRUE(store.registerProject(alpha, QStringLiteral("alpha"), QStringLiteral("alpha"), &err));
        ASSERT_TRUE(store.registerProject(bravo, QStringLiteral("bravo"), QStringLiteral("bravo"), &err));
    }
    RemoteControl rc(nullptr);
    const auto call = [&](const QString &cwd, QJsonObject req) {
        req[QStringLiteral("caller_cwd")] = cwd;
        return rc.cmdSessionMessage(req).object();
    };
    const auto text = [](const QJsonObject &o) { return QJsonDocument(o).toJson().toStdString(); };
    const auto send = [&](const char *body) {
        const QJsonObject r = call(alpha, {{"op", "send"}, {"to", "bravo"}, {"body", body}});
        EXPECT_TRUE(r.value("ok").toBool()) << text(r);
        return r.value("message_id").toDouble();
    };
    send("first waiting");
    const double newest = send("second waiting");
    const double read = send("newer still, and already read");
    ASSERT_TRUE(call(bravo, {{"op", "ack"}, {"message_id", read}}).value("ok").toBool());

    // Leads to bravo from here, so only the absolute-path rule can refuse it.
    const QString relative = QDir::current().relativeFilePath(bravo);
    const QJsonObject ask{{"op", "unread"}, {"folders", QJsonArray{stranger, below, alpha, relative}}};
    const QJsonObject r = call(stranger, ask);
    ASSERT_TRUE(r.value("ok").toBool()) << text(r);
    const QJsonArray expected{
        QJsonObject{{"folder", stranger}, {"code", "no_project"}},
        QJsonObject{{"folder", below}, {"unacked_count", 2}, {"message_id", newest}, {"from", "alpha"}},
        QJsonObject{{"folder", alpha}, {"unacked_count", 0}},
        QJsonObject{{"folder", relative}, {"code", "no_project"}}};
    EXPECT_EQ(r.value("inboxes").toArray(), expected) << text(r);
    EXPECT_EQ(call(stranger, ask), r) << "asking must mark nothing";

    QJsonArray most, tooMany;
    for (int i = 0; i < 200; ++i) most.append(bravo);
    tooMany = most;
    tooMany.append(bravo);
    EXPECT_EQ(call(stranger, {{"op", "unread"}, {"folders", most}}).value("inboxes").toArray().size(), 200);
    for (const QJsonObject &bad : {QJsonObject{{"op", "unread"}},
                                   QJsonObject{{"op", "unread"}, {"folders", QJsonArray{}}},
                                   QJsonObject{{"op", "unread"}, {"folders", QJsonArray{7}}},
                                   QJsonObject{{"op", "unread"}, {"folders", bravo}},
                                   QJsonObject{{"op", "unread"}, {"folders", tooMany}}})
        EXPECT_EQ(call(stranger, bad).value("code").toString(), QStringLiteral("bad_args")) << text(bad);
}
