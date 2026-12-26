// Feature-conformance test for tests/features/audit_dismiss/spec.md.
//
// ANTS-1713 — `audit_dismiss` MCP verb: the write side of the
// fingerprint-keyed learned-FP ledger. Drives RemoteControl directly with a
// null MainWindow (the seam mcp_roadmap_log_atomicity established).

#include "auditcache.h"
#include "auditengine.h"
#include "auditfpledger.h"
#include "auditrunner.h"
#include "remotecontrol.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

namespace {

// A cppcheck-shaped finding: the line-based parser keys its check id on the
// tool name, which is what `rule` must be for these detectors.
const char *kRaw =
    "src/foo.cpp:42:7: warning: bogus thing here [uselessAssignment]\n";
const char *kRule = "cppcheck";
const char *kFile = "src/foo.cpp";
const char *kMessage =
    "src/foo.cpp:42:7: warning: bogus thing here [uselessAssignment]";

QJsonObject dismissReq(const QString &root) {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = root;
    o[QStringLiteral("rule")]       = QString::fromLatin1(kRule);
    o[QStringLiteral("file")]       = QString::fromLatin1(kFile);
    o[QStringLiteral("message")]    = QString::fromLatin1(kMessage);
    o[QStringLiteral("reason")]     = QStringLiteral("fixture, not a real bug");
    return o;
}

QString ledgerPath(const QString &root) {
    return root + QStringLiteral("/.audit_cache/learned-fp.jsonl");
}

QJsonObject byMessage(const char *file, const char *message) {
    QJsonObject o;
    o[QStringLiteral("file")]    = QString::fromLatin1(file);
    o[QStringLiteral("message")] = QString::fromLatin1(message);
    return o;
}

// Rows on disk, which loadEntries folds by fingerprint and so cannot count.
int dataRowCount(const QString &root) {
    QFile f(ledgerPath(root));
    if (!f.open(QIODevice::ReadOnly)) return 0;
    int rows = 0;
    for (const QByteArray &line : f.readAll().split('\n'))
        if (line.startsWith('{')) ++rows;
    return rows;
}

}  // namespace

// INV-1 — file+message form: the server computes the fingerprint and appends.
TEST(AuditDismiss, Inv1ComputesFingerprintFromFileAndMessage) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    const QJsonObject resp = rc.cmdAuditDismiss(dismissReq(tmp.path())).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("computed")).toBool())
        << "INV-1: server-side hash must be reported as computed";

    const QString fp = resp.value(QStringLiteral("fingerprint")).toString();
    EXPECT_EQ(fp, ants::auditfp::computeFingerprint(kFile, kRule, kMessage))
        << "INV-1: must be the same hash the engine looks up";
    EXPECT_TRUE(QFile::exists(ledgerPath(tmp.path())))
        << "INV-1: entry lands in .audit_cache/learned-fp.jsonl";

    const QList<ants::auditfp::Entry> loaded =
        ants::auditfp::loadEntries(tmp.path());
    ASSERT_EQ(loaded.size(), 1);
    EXPECT_EQ(loaded.first().fingerprint, fp);
    EXPECT_EQ(loaded.first().rule, QString::fromLatin1(kRule));
    EXPECT_FALSE(loaded.first().timestamp.isEmpty());
}

// INV-2 — explicit fingerprint accepted; a malformed one refuses.
TEST(AuditDismiss, Inv2ExplicitFingerprint) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")]  = tmp.path();
    req[QStringLiteral("rule")]        = QString::fromLatin1(kRule);
    req[QStringLiteral("fingerprint")] = QStringLiteral("00112233445566aa");
    const QJsonObject ok = rc.cmdAuditDismiss(req).object();
    EXPECT_TRUE(ok.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(ok.value(QStringLiteral("computed")).toBool())
        << "INV-2: a caller-supplied hash is not 'computed'";
    EXPECT_EQ(ok.value(QStringLiteral("fingerprint")).toString(),
              QStringLiteral("00112233445566aa"));

    for (const QString &bad : {QStringLiteral("NOTHEX"),
                               QStringLiteral("00112233445566AA"),
                               QStringLiteral("0011223344")}) {
        req[QStringLiteral("fingerprint")] = bad;
        const QJsonObject r = rc.cmdAuditDismiss(req).object();
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool());
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"))
            << "INV-2: malformed fingerprint \"" << bad.toStdString()
            << "\" must refuse rather than write an unmatchable entry";
    }
}

// INV-3 — required inputs enforced.
TEST(AuditDismiss, Inv3RequiredInputs) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    QJsonObject noRule = dismissReq(tmp.path());
    noRule[QStringLiteral("rule")] = QStringLiteral("   ");
    EXPECT_EQ(rc.cmdAuditDismiss(noRule).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args")) << "INV-3: blank rule refuses";

    QJsonObject noIdent;
    noIdent[QStringLiteral("caller_cwd")] = tmp.path();
    noIdent[QStringLiteral("rule")]       = QString::fromLatin1(kRule);
    EXPECT_EQ(rc.cmdAuditDismiss(noIdent).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"))
        << "INV-3: neither fingerprint nor file+message refuses";

    QJsonObject badRoot = dismissReq(tmp.path());
    badRoot[QStringLiteral("caller_cwd")] =
        tmp.path() + QStringLiteral("/no/such/dir");
    EXPECT_EQ(rc.cmdAuditDismiss(badRoot).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("no_project"))
        << "INV-3: unresolvable caller_cwd refuses no_project";
}

// INV-4 — dry_run validates and reports but writes nothing.
TEST(AuditDismiss, Inv4DryRunWritesNothing) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    QJsonObject req = dismissReq(tmp.path());
    req[QStringLiteral("dry_run")] = true;
    const QJsonObject resp = rc.cmdAuditDismiss(req).object();
    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(resp.value(QStringLiteral("dry_run")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("fingerprint")).toString(),
              ants::auditfp::computeFingerprint(kFile, kRule, kMessage))
        << "INV-4: dry_run still reports the real hash";
    EXPECT_FALSE(QFile::exists(ledgerPath(tmp.path())))
        << "INV-4: dry_run must not create the ledger";
}

// INV-5 — end-to-end: after the dismissal, the headless parse path (the one
// runAudit uses) actually drops the finding.
TEST(AuditDismiss, Inv5DismissalSuppressesInHeadlessParse) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    const auto before = ants::auditfp::Ledger::load(tmp.path());
    const AuditRunner::internal::ParsedCounts pre =
        AuditRunner::internal::parseWithSuppression(kRule, kRaw, 10, before);
    ASSERT_EQ(pre.rawCount, 1) << "fixture must parse as one finding";
    ASSERT_EQ(pre.afterFilterCount, 1) << "control: not suppressed yet";

    ASSERT_TRUE(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                    .value(QStringLiteral("ok")).toBool());

    const auto after = ants::auditfp::Ledger::load(tmp.path());
    const AuditRunner::internal::ParsedCounts post =
        AuditRunner::internal::parseWithSuppression(kRule, kRaw, 10, after);
    EXPECT_EQ(post.rawCount, 1)
        << "INV-5: rawCount keeps the tool's true raw total";
    EXPECT_EQ(post.afterFilterCount, 0)
        << "INV-5: the dismissed finding must actually drop";
    EXPECT_EQ(post.sampleCount, 0) << "INV-5: and must not be sampled";
}

// INV-6 — re-dismissing the same finding is a no-op, not an error.
TEST(AuditDismiss, Inv6ReDismissIsIdempotent) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    ASSERT_TRUE(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                    .value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                    .value(QStringLiteral("ok")).toBool())
        << "INV-6: a repeat dismissal must not be an error";
    EXPECT_EQ(ants::auditfp::loadEntries(tmp.path()).size(), 1)
        << "INV-6: and must not duplicate the entry";
}

// INV-6 — the repeat says what happened, so a dropped reason is not silent.
TEST(AuditDismiss, Inv6RepeatReportsTheStoredReason) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    const QJsonObject first = rc.cmdAuditDismiss(dismissReq(tmp.path())).object();
    EXPECT_EQ(first.value(QStringLiteral("outcome")).toString(),
              QStringLiteral("recorded"));
    EXPECT_FALSE(first.value(QStringLiteral("hint")).toString()
                     .contains(QStringLiteral("replace_reason")));

    QJsonObject again = dismissReq(tmp.path());
    const QJsonObject same = rc.cmdAuditDismiss(again).object();
    EXPECT_EQ(same.value(QStringLiteral("outcome")).toString(),
              QStringLiteral("already_recorded"));
    EXPECT_FALSE(same.contains(QStringLiteral("hint")))
        << "INV-6: the same reason again has nothing to warn about";

    again[QStringLiteral("reason")] = QStringLiteral("a different reason");
    const QJsonObject differs = rc.cmdAuditDismiss(again).object();
    EXPECT_EQ(differs.value(QStringLiteral("outcome")).toString(),
              QStringLiteral("already_recorded"));
    EXPECT_EQ(differs.value(QStringLiteral("reason")).toString(),
              QStringLiteral("fixture, not a real bug"))
        << "INV-6: reports the reason the ledger holds, not the caller's";
    EXPECT_TRUE(differs.value(QStringLiteral("hint")).toString()
                    .contains(QStringLiteral("replace_reason")));
}

// INV-7 — many findings in one call, with the call's values as fallbacks.
TEST(AuditDismiss, Inv7EntriesRecordMany) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("rule")]       = QStringLiteral("vulture");
    req[QStringLiteral("reason")]     = QStringLiteral("route handler");
    req[QStringLiteral("entries")]    = QJsonArray{
        byMessage("app.py", "unused function 'index'"),
        byMessage("app.py", "unused function 'login'"),
        QJsonObject{{QStringLiteral("fingerprint"),
                     QStringLiteral("00112233445566aa")},
                    {QStringLiteral("rule"), QStringLiteral("typos")},
                    {QStringLiteral("reason"), QStringLiteral("own word")}},
    };

    const QJsonObject resp = rc.cmdAuditDismiss(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("applied_count")).toInt(), 3);
    EXPECT_EQ(resp.value(QStringLiteral("skipped_count")).toInt(), 0);

    const QJsonArray applied = resp.value(QStringLiteral("applied")).toArray();
    ASSERT_EQ(applied.size(), 3);
    EXPECT_EQ(applied.at(1).toObject().value(QStringLiteral("index")).toInt(), 1);
    EXPECT_EQ(applied.at(1).toObject().value(QStringLiteral("fingerprint")).toString(),
              ants::auditfp::computeFingerprint(
                  "app.py", "vulture", "unused function 'login'"))
        << "INV-7: the call's rule goes into the hash";

    const QList<ants::auditfp::Entry> loaded =
        ants::auditfp::loadEntries(tmp.path());
    ASSERT_EQ(loaded.size(), 3);
    EXPECT_EQ(loaded.at(0).reason, QStringLiteral("route handler"));
    EXPECT_EQ(loaded.at(2).rule, QStringLiteral("typos"))
        << "INV-7: an entry's own rule beats the call's";
    EXPECT_EQ(loaded.at(2).reason, QStringLiteral("own word"));
}

// INV-7 — the same finding twice in one batch is one row.
TEST(AuditDismiss, Inv7RepeatInsideABatchIsOneRow) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("rule")]       = QStringLiteral("vulture");
    req[QStringLiteral("entries")]    = QJsonArray{
        byMessage("app.py", "unused function 'index'"),
        byMessage("app.py", "unused function 'index'"),
    };
    const QJsonArray applied =
        rc.cmdAuditDismiss(req).object().value(QStringLiteral("applied")).toArray();
    ASSERT_EQ(applied.size(), 2);
    EXPECT_EQ(applied.at(1).toObject().value(QStringLiteral("outcome")).toString(),
              QStringLiteral("already_recorded"));
    EXPECT_EQ(dataRowCount(tmp.path()), 1);
}

// INV-8 — a bad entry costs only itself; nothing applied is a refusal.
TEST(AuditDismiss, Inv8BadEntryLandsInSkipped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("rule")]       = QStringLiteral("vulture");
    req[QStringLiteral("entries")]    = QJsonArray{
        QJsonObject{{QStringLiteral("fingerprint"), QStringLiteral("NOTHEX")}},
        byMessage("app.py", "unused function 'index'"),
    };
    const QJsonObject mixed = rc.cmdAuditDismiss(req).object();
    EXPECT_TRUE(mixed.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(mixed.value(QStringLiteral("applied_count")).toInt(), 1);
    const QJsonArray skipped = mixed.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1);
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("index")).toInt(), 0);
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));
    EXPECT_EQ(dataRowCount(tmp.path()), 1);

    QTemporaryDir tmp2;
    ASSERT_TRUE(tmp2.isValid());
    req[QStringLiteral("caller_cwd")] = tmp2.path();
    req[QStringLiteral("entries")]    = QJsonArray{
        QJsonObject{{QStringLiteral("fingerprint"), QStringLiteral("NOTHEX")}},
    };
    const QJsonObject allBad = rc.cmdAuditDismiss(req).object();
    EXPECT_FALSE(allBad.value(QStringLiteral("ok")).toBool())
        << "INV-8: nothing applied must not read as success";
    EXPECT_EQ(allBad.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));
    EXPECT_EQ(allBad.value(QStringLiteral("skipped_count")).toInt(), 1);
    EXPECT_FALSE(QFile::exists(ledgerPath(tmp2.path())));
}

// INV-9 — one identity cannot apply to a whole batch, and entries must be real.
TEST(AuditDismiss, Inv9BatchRefusesASharedIdentityAndEmptyEntries) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    QJsonObject shared = dismissReq(tmp.path());
    shared[QStringLiteral("entries")] =
        QJsonArray{byMessage("app.py", "unused function 'index'")};
    EXPECT_EQ(rc.cmdAuditDismiss(shared).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));

    // A lone top-level `fingerprint` is a shared identity too.
    QJsonObject byPrint;
    byPrint[QStringLiteral("caller_cwd")] = tmp.path();
    byPrint[QStringLiteral("rule")]       = QStringLiteral("vulture");
    byPrint[QStringLiteral("fingerprint")] = ants::auditfp::computeFingerprint(
        QStringLiteral("app.py"), QStringLiteral("vulture"), QStringLiteral("other"));
    byPrint[QStringLiteral("entries")] =
        QJsonArray{byMessage("app.py", "unused function 'index'")};
    EXPECT_EQ(rc.cmdAuditDismiss(byPrint).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args")) << "INV-9: fingerprint beside entries";

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("rule")]       = QStringLiteral("vulture");
    req[QStringLiteral("entries")]    = QJsonArray{};
    EXPECT_EQ(rc.cmdAuditDismiss(req).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args")) << "INV-9: empty entries";
    req[QStringLiteral("entries")] = QStringLiteral("not an array");
    EXPECT_EQ(rc.cmdAuditDismiss(req).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args")) << "INV-9: non-array entries";
    EXPECT_FALSE(QFile::exists(ledgerPath(tmp.path())));

    // ANTS-6637 — over 200 entries refuses before anything is written.
    QJsonArray many;
    for (int i = 0; i < 201; ++i)
        many.append(QJsonObject{{QStringLiteral("file"), QStringLiteral("app.py")},
                                {QStringLiteral("message"),
                                 QStringLiteral("unused function 'f%1'").arg(i)}});
    req[QStringLiteral("entries")] = many;
    EXPECT_EQ(rc.cmdAuditDismiss(req).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args")) << "INV-9: 201 entries";
    EXPECT_FALSE(QFile::exists(ledgerPath(tmp.path())));
}

// INV-10 — a wrong reason can be corrected through the verb.
TEST(AuditDismiss, Inv10ReplaceReason) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                    .value(QStringLiteral("ok")).toBool());

    QJsonObject replace = dismissReq(tmp.path());
    replace[QStringLiteral("reason")]         = QStringLiteral("the right reason");
    replace[QStringLiteral("replace_reason")] = true;
    const QJsonObject resp = rc.cmdAuditDismiss(replace).object();
    EXPECT_EQ(resp.value(QStringLiteral("outcome")).toString(),
              QStringLiteral("reason_replaced"));
    EXPECT_EQ(resp.value(QStringLiteral("reason")).toString(),
              QStringLiteral("the right reason"));

    const QList<ants::auditfp::Entry> loaded =
        ants::auditfp::loadEntries(tmp.path());
    ASSERT_EQ(loaded.size(), 1) << "INV-10: still one finding";
    EXPECT_EQ(loaded.first().reason, QStringLiteral("the right reason"));
    EXPECT_EQ(dataRowCount(tmp.path()), 2) << "INV-10: the old row stays on disk";

    EXPECT_EQ(rc.cmdAuditDismiss(replace).object()
                  .value(QStringLiteral("outcome")).toString(),
              QStringLiteral("already_recorded"));
    EXPECT_EQ(dataRowCount(tmp.path()), 2)
        << "INV-10: the same reason again writes nothing";

    QJsonObject noReason = replace;
    noReason.remove(QStringLiteral("reason"));
    EXPECT_EQ(rc.cmdAuditDismiss(noReason).object()
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"))
        << "INV-10: replacing needs a reason to replace with";
}

// INV-10 — the correction keeps the stored rule, and records a new finding.
TEST(AuditDismiss, Inv10ReplaceKeepsRuleAndRecordsAnUnknownFinding) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = tmp.path();
    req[QStringLiteral("rule")]           = QStringLiteral("first_rule");
    req[QStringLiteral("fingerprint")]    = QStringLiteral("00112233445566aa");
    req[QStringLiteral("reason")]         = QStringLiteral("first");
    req[QStringLiteral("replace_reason")] = true;
    EXPECT_EQ(rc.cmdAuditDismiss(req).object()
                  .value(QStringLiteral("outcome")).toString(),
              QStringLiteral("recorded"));

    req[QStringLiteral("rule")]   = QStringLiteral("other_rule");
    req[QStringLiteral("reason")] = QStringLiteral("second");
    ASSERT_EQ(rc.cmdAuditDismiss(req).object()
                  .value(QStringLiteral("outcome")).toString(),
              QStringLiteral("reason_replaced"));
    const QList<ants::auditfp::Entry> loaded =
        ants::auditfp::loadEntries(tmp.path());
    ASSERT_EQ(loaded.size(), 1);
    EXPECT_EQ(loaded.first().rule, QStringLiteral("first_rule"));
    EXPECT_EQ(loaded.first().reason, QStringLiteral("second"));
}

// INV-11 — dry_run predicts both new forms and leaves the bytes alone.
TEST(AuditDismiss, Inv11DryRunCoversBatchAndReplace) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                    .value(QStringLiteral("ok")).toBool());
    QFile ledger(ledgerPath(tmp.path()));
    ASSERT_TRUE(ledger.open(QIODevice::ReadOnly));
    const QByteArray before = ledger.readAll();
    ledger.close();

    QJsonObject replaceOne;
    replaceOne[QStringLiteral("file")]           = QString::fromLatin1(kFile);
    replaceOne[QStringLiteral("message")]        = QString::fromLatin1(kMessage);
    replaceOne[QStringLiteral("reason")]         = QStringLiteral("corrected");
    replaceOne[QStringLiteral("replace_reason")] = true;

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("rule")]       = QString::fromLatin1(kRule);
    req[QStringLiteral("dry_run")]    = true;
    req[QStringLiteral("entries")]    = QJsonArray{
        replaceOne, byMessage("app.py", "unused function 'index'")};

    const QJsonObject resp = rc.cmdAuditDismiss(req).object();
    EXPECT_TRUE(resp.value(QStringLiteral("dry_run")).toBool());
    const QJsonArray applied = resp.value(QStringLiteral("applied")).toArray();
    ASSERT_EQ(applied.size(), 2);
    EXPECT_EQ(applied.at(0).toObject().value(QStringLiteral("outcome")).toString(),
              QStringLiteral("reason_replaced"));
    EXPECT_EQ(applied.at(1).toObject().value(QStringLiteral("outcome")).toString(),
              QStringLiteral("recorded"));

    ASSERT_TRUE(ledger.open(QIODevice::ReadOnly));
    EXPECT_EQ(ledger.readAll(), before) << "INV-11: dry_run wrote to the ledger";
}

// INV-12 — op:"revoke" lifts the suppression audit_run applies, keeps the old
// row on disk, and a later dismissal takes hold again.
TEST(AuditDismiss, Inv12RevokeLiftsTheSuppression) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const auto shown = [&tmp] {
        return AuditRunner::internal::parseWithSuppression(
                   kRule, kRaw, 10,
                   ants::auditfp::Ledger::load(tmp.path()))
            .afterFilterCount;
    };
    ASSERT_TRUE(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                    .value(QStringLiteral("ok")).toBool());
    ASSERT_EQ(shown(), 0) << "control: suppressed";

    QJsonObject revoke = dismissReq(tmp.path());
    revoke[QStringLiteral("op")]     = QStringLiteral("revoke");
    revoke[QStringLiteral("reason")] = QStringLiteral("it is a real defect");
    revoke[QStringLiteral("dry_run")] = true;
    EXPECT_EQ(rc.cmdAuditDismiss(revoke).object()
                  .value(QStringLiteral("outcome")).toString(),
              QStringLiteral("revoked"));
    EXPECT_EQ(shown(), 0) << "INV-12: dry_run lifts nothing";

    revoke.remove(QStringLiteral("dry_run"));
    const QJsonObject resp = rc.cmdAuditDismiss(revoke).object();
    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("outcome")).toString(),
              QStringLiteral("revoked"));
    EXPECT_EQ(resp.value(QStringLiteral("reason")).toString(),
              QStringLiteral("it is a real defect"));
    EXPECT_EQ(shown(), 1) << "INV-12: the finding is reported again";
    EXPECT_EQ(dataRowCount(tmp.path()), 2) << "INV-12: the dismissal stays on disk";

    EXPECT_EQ(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                  .value(QStringLiteral("outcome")).toString(),
              QStringLiteral("recorded"));
    EXPECT_EQ(shown(), 0) << "INV-12: a new dismissal holds again";
}

// INV-12 — a fingerprint alone is enough to revoke, since the ledger holds the
// rule. Revoking what nothing dismissed writes nothing and says so.
TEST(AuditDismiss, Inv12RevokeByFingerprintAndInABatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    ASSERT_TRUE(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                    .value(QStringLiteral("ok")).toBool());

    const QJsonObject held{{QStringLiteral("fingerprint"),
        ants::auditfp::computeFingerprint(kFile, kRule, kMessage)}};
    const QJsonObject unknown{{QStringLiteral("fingerprint"),
                               QStringLiteral("00112233445566aa")}};
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("revoke");
    req[QStringLiteral("entries")]    = QJsonArray{held, unknown, held};
    const QJsonObject resp = rc.cmdAuditDismiss(req).object();
    EXPECT_TRUE(resp.value(QStringLiteral("changed")).toBool());
    const QJsonArray applied = resp.value(QStringLiteral("applied")).toArray();
    ASSERT_EQ(applied.size(), 3) << resp.value(QStringLiteral("error"))
                                        .toString().toStdString();
    const auto field = [&applied](int i, const char *key) {
        return applied.at(i).toObject().value(QLatin1String(key)).toString();
    };
    EXPECT_EQ(field(0, "outcome"), QStringLiteral("revoked"));
    EXPECT_EQ(field(0, "rule"), QString::fromLatin1(kRule));
    EXPECT_EQ(field(1, "outcome"), QStringLiteral("not_recorded"));
    EXPECT_FALSE(field(1, "hint").isEmpty());
    EXPECT_EQ(field(2, "outcome"), QStringLiteral("not_recorded"))
        << "the first entry already revoked it";
    EXPECT_TRUE(ants::auditfp::loadEntries(tmp.path()).isEmpty());
    EXPECT_EQ(dataRowCount(tmp.path()), 2);

    req[QStringLiteral("entries")] = QJsonArray{unknown};
    const QJsonObject idle = rc.cmdAuditDismiss(req).object();
    EXPECT_TRUE(idle.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(idle.value(QStringLiteral("changed")).toBool(true));
    EXPECT_EQ(dataRowCount(tmp.path()), 2);
}

// INV-12 — a finding suppressed in the Audit dialog has a second record the
// verb does not touch, so a revoke says the dialog still hides it.
TEST(AuditDismiss, Inv12RevokeWarnsOfTheDialogsOwnRecord) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const QString suppress = tmp.path() + QStringLiteral("/.audit_suppress");
    const auto writeSuppress = [&suppress](const QByteArray &body) {
        QFile f(suppress);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body);
    };
    const auto reviveAndRevoke = [&](bool batch) {
        EXPECT_TRUE(rc.cmdAuditDismiss(dismissReq(tmp.path())).object()
                        .value(QStringLiteral("ok")).toBool());
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("op")]         = QStringLiteral("revoke");
        const QString fp =
            ants::auditfp::computeFingerprint(kFile, kRule, kMessage);
        if (batch)
            req[QStringLiteral("entries")] =
                QJsonArray{QJsonObject{{QStringLiteral("fingerprint"), fp}}};
        else
            req[QStringLiteral("fingerprint")] = fp;
        return rc.cmdAuditDismiss(req).object()
            .value(QStringLiteral("hint")).toString().toStdString();
    };

    EXPECT_EQ(reviveAndRevoke(false), "") << "no .audit_suppress";
    writeSuppress("");
    EXPECT_EQ(reviveAndRevoke(false), "") << "an empty one hides nothing";
    const QByteArray body = "{\"key\":\"0123456789abcdef01234567\"}\n";
    writeSuppress(body);
    EXPECT_NE(reviveAndRevoke(false).find(".audit_suppress"), std::string::npos);
    EXPECT_NE(reviveAndRevoke(true).find(".audit_suppress"), std::string::npos);
    QFile f(suppress);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), body) << "INV-12: the verb leaves the file alone";
}

// INV-14 — a ledger that cannot be read is not an empty one.
TEST(AuditDismiss, Inv14RevokeRefusesAnUnreadableLedger) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    QJsonObject req = dismissReq(tmp.path());
    req[QStringLiteral("op")] = QStringLiteral("revoke");
    EXPECT_EQ(rc.cmdAuditDismiss(req).object()
                  .value(QStringLiteral("outcome")).toString().toStdString(),
              "not_recorded") << "control: no ledger at all";

    // A directory in its place fails to open for any user, root included.
    ASSERT_TRUE(QDir().mkpath(ledgerPath(tmp.path())));
    EXPECT_EQ(rc.cmdAuditDismiss(req).object()
                  .value(QStringLiteral("code")).toString().toStdString(),
              "read_failed");
}

// INV-13 — an unknown op, and replace_reason on a revoke, refuse unwritten.
TEST(AuditDismiss, Inv13RevokeRefusals) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const auto code = [&rc](const QJsonObject &req) {
        return rc.cmdAuditDismiss(req).object()
            .value(QStringLiteral("code")).toString();
    };

    QJsonObject typo = dismissReq(tmp.path());
    typo[QStringLiteral("op")] = QStringLiteral("no_such_op");
    EXPECT_EQ(code(typo), QStringLiteral("bad_mode"));
    for (const QJsonValue &op : {QJsonValue(5), QJsonValue(true), QJsonValue()}) {
        typo[QStringLiteral("op")] = op;
        EXPECT_EQ(code(typo).toStdString(), "bad_mode")
            << "INV-13: an op that is not a string is not the default";
    }

    QJsonObject replace = dismissReq(tmp.path());
    replace[QStringLiteral("op")]             = QStringLiteral("revoke");
    replace[QStringLiteral("replace_reason")] = true;
    EXPECT_EQ(code(replace), QStringLiteral("bad_op_combo"));

    QJsonObject inEntry = byMessage("app.py", "unused function 'index'");
    inEntry[QStringLiteral("op")] = QStringLiteral("revoke");
    QJsonObject batch;
    batch[QStringLiteral("caller_cwd")] = tmp.path();
    batch[QStringLiteral("rule")]       = QStringLiteral("vulture");
    batch[QStringLiteral("entries")]    = QJsonArray{inEntry};
    EXPECT_EQ(code(batch), QStringLiteral("bad_args"))
        << "INV-13: op belongs to the call, so an entry's own is not ignored";
    EXPECT_FALSE(QFile::exists(ledgerPath(tmp.path())));
}

// ANTS-7435 (F351) — spec_log, audit_falsepos_log and audit_dismiss take their
// project root from one helper, not three hand-written canonicalisations.
TEST(AuditDismiss, Ants7435CallerRootIsOneHelper) {
    const std::string src = ants_test::slurpRemoteControl();
    ASSERT_FALSE(src.empty());
    const std::string helper = ants_test::slurpFunctionBody(src, "static QString fbCallerRoot");
    ASSERT_FALSE(helper.empty());
    EXPECT_NE(helper.find("canonicalFilePath()"), std::string::npos);
    for (const char *verb : {"RemoteControl::cmdSpecLog",
                             "RemoteControl::cmdAuditFalseposLog",
                             "RemoteControl::cmdAuditDismiss"}) {
        const std::string body = ants_test::slurpFunctionBody(src, verb);
        ASSERT_FALSE(body.empty()) << verb;
        EXPECT_NE(body.find("fbCallerRoot(req)"), std::string::npos) << verb;
        EXPECT_EQ(body.find("callerRaw"), std::string::npos) << verb;
        EXPECT_EQ(body.find("canonicalFilePath"), std::string::npos) << verb;
    }
}

// INV-15 (ANTS-7923) — without `message`, the finding comes from the last
// audit_run: by rule, tool or bracketed id, and by line where several differ.
TEST(AuditDismiss, Inv15FindsTheMessageInTheLastRun) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const auto finding = [](int line, const char *message) {
        const QString text = QString::fromLatin1(message);
        return QJsonObject{{"file", kFile}, {"line", line}, {"rule", kRule}, {"tool", kRule},
                           {"message", text},
                           {"fp", ants::auditfp::computeFingerprint(kFile, kRule, text)}};
    };
    const char *leak = "src/foo.cpp:90:1: error: Memory leak: p [memleak]";
    QJsonObject prior;
    AuditCache::recordRun(tmp.path(), {{"iso_timestamp", "2026-01-01T00:00:00Z"}, {"commit", "abc1234"}}, &prior,
                          QJsonArray{finding(42, kMessage), finding(90, leak)});

    const auto dismiss = [&](const char *rule, int line) {
        QJsonObject r{{"caller_cwd", tmp.path()}, {"rule", rule}, {"dry_run", true},
                      {"file", tmp.path() + QLatin1Char('/') + QLatin1String(kFile)}};
        if (line) r["line"] = line;
        return rc.cmdAuditDismiss(r).object();
    };
    const QString leakFp = ants::auditfp::computeFingerprint(kFile, kRule, leak);
    for (const QJsonObject &hit : {dismiss("memleak", 0), dismiss("cppcheck", 90)}) {
        EXPECT_EQ(hit.value("fingerprint").toString(), leakFp) << hit.value("error").toString().toStdString();
        EXPECT_EQ(hit.value("message").toString(), QString::fromLatin1(leak));
        EXPECT_EQ(hit.value("rule").toString(), QString::fromLatin1(kRule)) << "the rule the engine filters on";
    }
    const QString several = dismiss("cppcheck", 0).value("error").toString();
    EXPECT_TRUE(several.contains("line 42") && several.contains("line 90")) << several.toStdString();
    EXPECT_EQ(dismiss("memleak", 42).value("code").toString(), "bad_args");
    EXPECT_EQ(dismiss("nullPointer", 0).value("code").toString(), "bad_args");
}

// INV-18 — a dismissal lapses when the code it was made on changes, survives an
// edit elsewhere, and with `line` covers that place alone.
TEST(AuditDismiss, Inv18LapsesWhenTheFlaggedCodeChanges) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const auto writeSource = [&tmp](const QByteArray &body) {
        ASSERT_TRUE(QDir(tmp.path()).mkpath(QStringLiteral("src")));
        QFile f(tmp.path() + QStringLiteral("/src/foo.cpp"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body);
    };
    // How many of the findings reported at `lines` audit_run would show.
    const auto shown = [&tmp](const QList<int> &lines) {
        QString raw;
        for (int line : lines)
            raw += QStringLiteral("src/foo.cpp:%1:7: warning: bogus thing here "
                                  "[uselessAssignment]\n").arg(line);
        return AuditRunner::internal::parseWithSuppression(
                   kRule, raw, 10, ants::auditfp::Ledger::load(tmp.path()))
            .afterFilterCount;
    };
    const auto dismiss = [&](int line) {
        QJsonObject req = dismissReq(tmp.path());
        if (line) req[QStringLiteral("line")] = line;
        return rc.cmdAuditDismiss(req).object();
    };

    writeSource("a\nint x = 1;\nb\nc\nint y = 2;\nd\n");
    const QJsonObject first = dismiss(2);
    EXPECT_TRUE(first.value(QStringLiteral("lapses_on_change")).toBool());
    EXPECT_EQ(shown({2}), 0);
    EXPECT_EQ(shown({5}), 1) << "the other place was not dismissed";
    EXPECT_EQ(dismiss(2).value(QStringLiteral("outcome")).toString(),
              QStringLiteral("already_recorded"));

    // A second place joins the first, and a line added above moves both.
    EXPECT_EQ(dismiss(5).value(QStringLiteral("outcome")).toString(),
              QStringLiteral("recorded"));
    writeSource("new\na\n    int x = 1;\nb\nc\nint y = 2;\nd\n");
    EXPECT_EQ(shown({3, 6}), 0) << "moved and re-indented, not changed";

    writeSource("new\na\nint x = 9;\nb\nc\nint y = 2;\nd\n");
    EXPECT_EQ(shown({3}), 1) << "the flagged line changed";
    EXPECT_EQ(shown({6}), 0) << "this one did not";

    // A repeat with no line, and no run to say where it was reported, does not
    // make the dismissal permanent.
    const QJsonObject repeat = dismiss(0);
    EXPECT_EQ(repeat.value(QStringLiteral("outcome")).toString(),
              QStringLiteral("already_recorded"));
    EXPECT_TRUE(repeat.value(QStringLiteral("lapses_on_change")).toBool());
    EXPECT_FALSE(repeat.value(QStringLiteral("hint")).toString().isEmpty());
    EXPECT_EQ(shown({3}), 1);

    // A first dismissal like that holds everywhere, and says so.
    ASSERT_TRUE(QFile::remove(ledgerPath(tmp.path())));
    const QJsonObject everywhere = dismiss(0);
    EXPECT_FALSE(everywhere.value(QStringLiteral("lapses_on_change")).toBool(true));
    EXPECT_FALSE(everywhere.value(QStringLiteral("hint")).toString().isEmpty());
    EXPECT_EQ(shown({3, 6}), 0);
}

// INV-18 — a run saves the code of each finding it reports, for the verb.
TEST(AuditDismiss, Inv18ARunSavesTheCodeOfEachFinding) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QFile f(tmp.path() + QStringLiteral("/a.c"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("one\ntwo\nthree\n");
    f.close();
    const ants::auditfp::Ledger ledger(tmp.path());
    const auto saved = [&ledger](const QString &tool, const QString &raw) {
        return AuditRunner::internal::parseWithSuppression(tool, raw, 10, ledger).contexts;
    };
    const QString code = ledger.contextAt(QStringLiteral("a.c"), 2);
    ASSERT_FALSE(code.isEmpty());
    EXPECT_EQ(saved(kRule, QStringLiteral("a.c:2:1: warning: x\na.c:9:1: warning: y\n")),
              (QStringList{code, QString()}));
    EXPECT_EQ(saved(QStringLiteral("shellcheck"),
                    QStringLiteral(R"([{"file":"a.c","line":2,"code":1,"level":"error","message":"x"}])")),
              QStringList{code});
}

// INV-18 — with no `line`, the last run says which places and what their code was.
TEST(AuditDismiss, Inv18TakesTheCodeFromTheLastRun) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const QString fp = ants::auditfp::computeFingerprint(kFile, kRule, kMessage);
    const auto finding = [&fp](int line, const QString &context) {
        QJsonObject f{{"file", kFile}, {"line", line}, {"rule", kRule}, {"tool", kRule},
                      {"message", kMessage}, {"fp", fp}};
        if (!context.isEmpty()) f["ctx"] = context;
        return f;
    };
    const QString a(16, QLatin1Char('a')), b(16, QLatin1Char('b'));
    const auto dismissAfter = [&](const QJsonArray &run, int line) {
        QJsonObject prior;
        AuditCache::recordRun(tmp.path(), {{"iso_timestamp", "2026-01-01T00:00:00Z"},
                                           {"commit", "abc1234"}}, &prior, run);
        QFile::remove(ledgerPath(tmp.path()));
        QJsonObject req{{"caller_cwd", tmp.path()}, {"rule", kRule}, {"fingerprint", fp}};
        if (line) req["line"] = line;
        EXPECT_TRUE(rc.cmdAuditDismiss(req).object().value("ok").toBool());
        const auto entries = ants::auditfp::loadEntries(tmp.path());
        return entries.isEmpty() ? QStringList{QStringLiteral("none")} : entries.first().contexts;
    };
    EXPECT_EQ(dismissAfter({finding(2, a), finding(5, b)}, 0), (QStringList{a, b}));
    EXPECT_EQ(dismissAfter({finding(2, a), finding(5, b)}, 5), QStringList{b});
    EXPECT_EQ(dismissAfter({finding(2, a), finding(5, {})}, 0), QStringList{})
        << "a place whose code is unknown would otherwise stay reported";
}

namespace {

QString allowlistPath(const QString &root) {
    return root + QStringLiteral("/.audit_allowlist.json");
}

QByteArray bytesOf(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

QJsonObject classReq(const QString &root) {
    return {{QStringLiteral("caller_cwd"), root},
            {QStringLiteral("rule"), QStringLiteral("vulture")},
            {QStringLiteral("path_glob"), QStringLiteral("src/**")},
            {QStringLiteral("line_regex"), QStringLiteral("unused function")},
            {QStringLiteral("reason"), QStringLiteral("Flask calls these")}};
}

}  // namespace

// INV-16 — path_glob + line_regex hide a class of findings, in one entry of
// .audit_allowlist.json that audit_run's own filter then applies.
TEST(AuditDismiss, Inv16AClassOfFindings) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const QString path = allowlistPath(tmp.path());

    QJsonObject dry = classReq(tmp.path());
    dry[QStringLiteral("dry_run")] = true;
    const QJsonObject would = rc.cmdAuditDismiss(dry).object();
    EXPECT_TRUE(would.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(would.value(QStringLiteral("outcome")).toString(), QStringLiteral("recorded"));
    EXPECT_FALSE(QFile::exists(path)) << "a dry run writes nothing";

    // Entries already there stay, and so does a field this verb does not know.
    QFile seed(path);
    ASSERT_TRUE(seed.open(QIODevice::WriteOnly));
    seed.write(R"({"note":"ours","version":1,"allowlist":[{"rule":"typos","path_glob":"*","line_regex":"teh"}]})");
    seed.close();
    const QJsonObject done = rc.cmdAuditDismiss(classReq(tmp.path())).object();
    ASSERT_TRUE(done.value(QStringLiteral("ok")).toBool())
        << done.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(done.contains(QStringLiteral("hint"))) << "no audit_run to compare with";
    EXPECT_EQ(done.value(QStringLiteral("path")).toString(), path);
    EXPECT_TRUE(bytesOf(path).contains("\"note\": \"ours\""));
    EXPECT_FALSE(QFile::exists(ledgerPath(tmp.path()))) << "no fingerprint row";

    const auto list = AuditEngine::loadAllowlist(path);
    ASSERT_EQ(list.size(), 2);
    const auto hidden = [&](const char *rule, const char *file, const char *message) {
        return AuditEngine::allowlisted(list, QLatin1String(rule), QLatin1String(file),
                                        QLatin1String(message));
    };
    EXPECT_TRUE(hidden("vulture", "src/web/app.py", "unused function 'index'"));
    EXPECT_FALSE(hidden("vulture", "tests/app.py", "unused function 'index'"));
    EXPECT_FALSE(hidden("vulture", "src/web/app.py", "unused import 'os'"));

    // Again: already there, whatever its reason.
    const QByteArray before = bytesOf(path);
    QJsonObject again = classReq(tmp.path());
    again[QStringLiteral("reason")] = QStringLiteral("other words");
    EXPECT_EQ(rc.cmdAuditDismiss(again).object().value(QStringLiteral("outcome")).toString(),
              QStringLiteral("already_recorded"));
    EXPECT_EQ(bytesOf(path), before);
}

// INV-16 — the reply counts what the entry covers in the last audit_run, so a
// glob that matches nothing shows at once.
TEST(AuditDismiss, Inv16SaysWhatTheClassCovers) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const auto finding = [](const char *file, const char *message) {
        return QJsonObject{{"file", file}, {"line", 1}, {"rule", "vulture"},
                           {"tool", "vulture"}, {"message", message}, {"fp", message}};
    };
    QJsonObject prior;
    AuditCache::recordRun(tmp.path(), {{"iso_timestamp", "2026-01-01T00:00:00Z"}, {"commit", "abc1234"}}, &prior,
                          QJsonArray{finding("src/a.py", "unused function 'x'"),
                                     finding("src/b/c.py", "unused function 'y'"),
                                     finding("src/a.py", "unused import 'os'"),
                                     finding("tests/a.py", "unused function 'z'")});
    QJsonObject req = classReq(tmp.path());
    req["dry_run"] = true;
    QJsonObject reply = rc.cmdAuditDismiss(req).object();
    EXPECT_EQ(reply.value("covers_last_run").toInt(), 2);
    EXPECT_FALSE(reply.contains("hint"));
    EXPECT_FALSE(reply.contains("cut_short"));
    req["path_glob"] = QStringLiteral("lib/**");
    reply = rc.cmdAuditDismiss(req).object();
    EXPECT_EQ(reply.value("covers_last_run").toInt(-1), 0);
    EXPECT_TRUE(reply.value("hint").toString().contains("path_glob"));

    // The run keeps long messages cut short, so a match on the end is unknown,
    // not absent.
    AuditCache::recordRun(tmp.path(), {{"iso_timestamp", "2026-01-02T00:00:00Z"}, {"commit", "abc1235"}}, &prior,
                          QJsonArray{QJsonObject{{"file", "src/a.py"}, {"line", 1}, {"rule", "vulture"},
                              {"tool", "vulture"}, {"fp", "f1"},
                              {"message", AuditRunner::internal::capMessage(
                                   QString(400, QLatin1Char('x')) + QStringLiteral(" [tail]"))}}});
    req["path_glob"] = QStringLiteral("src/**");
    req["line_regex"] = QStringLiteral("\\[tail\\]");
    reply = rc.cmdAuditDismiss(req).object();
    EXPECT_EQ(reply.value("covers_last_run").toInt(-1), 0);
    EXPECT_EQ(reply.value("cut_short").toInt(), 1);
    EXPECT_FALSE(reply.value("hint").toString().contains("spelled"));

    // An entry already there has nothing to misspell: the last run hid its findings.
    req.remove("dry_run");
    req["path_glob"] = QStringLiteral("lib/**");
    EXPECT_TRUE(rc.cmdAuditDismiss(req).object().contains("hint"));
    reply = rc.cmdAuditDismiss(req).object();
    EXPECT_EQ(reply.value("outcome").toString(), "already_recorded");
    EXPECT_FALSE(reply.contains("hint"));
}

// INV-17 — what the class form refuses, leaving the file as it was.
TEST(AuditDismiss, Inv17ClassFormRefusals) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    RemoteControl rc(nullptr);
    const QString path = allowlistPath(tmp.path());
    const auto code = [&](const char *key, const QJsonValue &value) {
        QJsonObject req = classReq(tmp.path());
        if (value.isUndefined()) req.remove(QLatin1String(key));
        else req[QLatin1String(key)] = value;
        return rc.cmdAuditDismiss(req).object().value(QStringLiteral("code")).toString().toStdString();
    };
    const QJsonValue gone(QJsonValue::Undefined);
    for (const char *needed : {"rule", "path_glob", "line_regex", "reason"})
        EXPECT_EQ(code(needed, gone), "bad_args") << needed;
    EXPECT_EQ(code("reason", QStringLiteral("  ")), "bad_args");
    EXPECT_EQ(code("line_regex", QStringLiteral("unused (")), "bad_args");
    EXPECT_EQ(code("line_regex", QStringLiteral("(a+)+$")), "bad_args");
    EXPECT_EQ(code("file", QStringLiteral("src/a.py")), "bad_args");
    EXPECT_EQ(code("fingerprint", QStringLiteral("00112233445566aa")), "bad_args");
    EXPECT_EQ(code("entries", QJsonArray{QJsonObject{}}), "bad_args");
    EXPECT_EQ(code("op", QStringLiteral("revoke")), "bad_op_combo");
    EXPECT_FALSE(QFile::exists(path));
    EXPECT_FALSE(QFile::exists(ledgerPath(tmp.path())));

    QFile broken(path);
    ASSERT_TRUE(broken.open(QIODevice::WriteOnly));
    broken.write("{ not json");
    broken.close();
    EXPECT_EQ(code("rule", QStringLiteral("vulture")), "read_failed");
    EXPECT_EQ(bytesOf(path), QByteArray("{ not json"));
}

// INV-17 — the project's own file only: a link that leaves the project, or one
// to a device, is refused and its target left alone.
TEST(AuditDismiss, Inv17RefusesALinkOutOfTheProject) {
    QTemporaryDir tmp, other;
    ASSERT_TRUE(tmp.isValid() && other.isValid());
    RemoteControl rc(nullptr);
    const QString path = allowlistPath(tmp.path());
    const QString target = other.path() + QStringLiteral("/settings.json");
    QFile f(target);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("{\"mine\":1}");
    f.close();
    const auto code = [&] {
        return rc.cmdAuditDismiss(classReq(tmp.path())).object().value("code").toString().toStdString();
    };
    ASSERT_TRUE(QFile::link(target, path));
    EXPECT_EQ(code(), "read_failed");
    EXPECT_EQ(bytesOf(target), QByteArray("{\"mine\":1}"));
    // Dangling: following it would create the target.
    ASSERT_TRUE(QFile::remove(path));
    ASSERT_TRUE(QFile::link(other.path() + QStringLiteral("/none.json"), path));
    EXPECT_EQ(code(), "read_failed");
    EXPECT_FALSE(QFile::exists(other.path() + QStringLiteral("/none.json")));

    QByteArray bytes;
    EXPECT_FALSE(AuditEngine::readAuditStateFile(QStringLiteral("/dev/null"), &bytes))
        << "a device has no size to cap";
    // A link inside the project still works.
    ASSERT_TRUE(QFile::remove(path));
    QFile inside(tmp.path() + QStringLiteral("/shared.json"));
    ASSERT_TRUE(inside.open(QIODevice::WriteOnly));
    inside.write("{}");
    inside.close();
    ASSERT_TRUE(QFile::link(inside.fileName(), path));
    EXPECT_EQ(code(), "");
    EXPECT_EQ(AuditEngine::loadAllowlist(path).size(), 1);
}
