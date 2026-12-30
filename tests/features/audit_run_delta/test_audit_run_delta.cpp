// Feature-conformance test for ANTS-1870 — audit_run since-last-run
// findings delta + carry-forward SARIF merge.
//
// Pure helpers (computeDelta, the parser hoist, the fingerprint identity)
// are exercised directly; the sidecar round-trip + reaper run against a
// QTemporaryDir; the runAudit / envelope wiring is pinned by source-scrape
// (the audit_run_since_last_run pattern). GUI-free.

#include "auditcache.h"
#include "auditdelta.h"
#include "auditfpledger.h"
#include "auditrunner.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <string>
#include "../../_support/testfiles.h"

namespace {

QJsonObject mk(const QString &file, int line, const QString &rule,
               const QString &msg) {
    QJsonObject o;
    o["file"]     = file;
    o["line"]     = line;
    o["rule"]     = rule;
    o["severity"] = QStringLiteral("UNKNOWN");
    o["message"]  = msg;
    o["fp"] = ants::auditfp::computeFingerprint(file, rule, msg);
    o["tool"] = rule;   // ANTS-6540 — these line-based findings key on the tool
    return o;
}

// ANTS-6540 — the tool every finding above comes from, as having run ok.
const QSet<QString> kRanOk{QStringLiteral("cppcheck")};

}  // namespace

// ── INV-1 — full findings vs capped samples ───────────────────────────

TEST(AuditRunDelta, Inv1FullFindingsUncapped) {
    // 25 cppcheck-style located lines; sampleCap = 10.
    QString raw;
    for (int i = 1; i <= 25; ++i)
        raw += QStringLiteral("src/f.cpp:%1: warning: unused var v%1\n")
                   .arg(i);
    const auto c = AuditRunner::internal::parseWithSuppression(
        QStringLiteral("cppcheck"), raw, 10, {});
    EXPECT_EQ(c.sampleCount, 10) << "samples keep the sampleCap preview";
    EXPECT_EQ(c.findingsCount, 25) << "findings collect the full set";
    EXPECT_TRUE(c.allFindingsHaveHexFp) << "every finding carries a 16-hex fp";
    EXPECT_FALSE(c.findingsTruncated) << "25 < kSarifFindingsMax";
}

// ── INV-2 — line-insensitive identity ─────────────────────────────────

TEST(AuditRunDelta, Inv2FingerprintLineInsensitive) {
    // Same finding reported at two different lines (the location prefix in
    // the message differs only in the line number) → equal fp.
    const QString a = ants::auditfp::computeFingerprint(
        QStringLiteral("a.cpp"), QStringLiteral("cppcheck"),
        QStringLiteral("a.cpp:10:5: unused variable x"));
    const QString b = ants::auditfp::computeFingerprint(
        QStringLiteral("a.cpp"), QStringLiteral("cppcheck"),
        QStringLiteral("a.cpp:99:5: unused variable x"));
    EXPECT_EQ(a, b) << "fp must survive a line shift";

    // Consequence in computeDelta: a finding that only moved lines is
    // carried-forward, never added+removed.
    QJsonObject cur  = mk(QStringLiteral("a.cpp"), 10,
                          QStringLiteral("cppcheck"), QStringLiteral("dup msg"));
    QJsonObject prev = mk(QStringLiteral("a.cpp"), 99,
                          QStringLiteral("cppcheck"), QStringLiteral("dup msg"));
    const auto d = AuditDelta::computeDelta(
        QJsonArray{cur}, QJsonArray{prev}, {QStringLiteral("a.cpp")}, kRanOk);
    EXPECT_EQ(d.addedCount, 0);
    EXPECT_EQ(d.removedCount, 0);
    EXPECT_EQ(d.carriedForwardCount, 1);
}

// ── INV-11 (ANTS-5085) — the recorded set is bounded, head kept ────────

TEST(AuditRunDelta, Inv11RecordedFindingsCapped) {
    QJsonArray merged;
    for (int i = 0; i < 5; ++i)
        merged.append(mk(QStringLiteral("a.cpp"), i + 1, QStringLiteral("cppcheck"),
                         QStringLiteral("m%1").arg(i)));
    const QJsonValue first = merged.at(0);
    const QJsonValue third = merged.at(2);

    AuditDelta::CutFiles cut;
    AuditDelta::capRecordedFindings(merged, 3, QString(), cut);
    EXPECT_EQ(cut, (AuditDelta::CutFiles{{QStringLiteral("cppcheck"), {QStringLiteral("a.cpp")}}}));
    ASSERT_EQ(merged.size(), 3);
    EXPECT_EQ(merged.at(0), first);   // current-first head survives
    EXPECT_EQ(merged.at(2), third);

    QJsonArray small{mk(QStringLiteral("a.cpp"), 1, QStringLiteral("cppcheck"),
                        QStringLiteral("only"))};
    cut.clear();
    AuditDelta::capRecordedFindings(small, 3, QString(), cut);
    EXPECT_EQ(small.size(), 1);
    EXPECT_TRUE(cut.isEmpty());
}

// ── INV-12 (ANTS-5228) — a capped set still gives a delta ──────────────

TEST(AuditRunDelta, Inv12OnlyTheFilesACapCutAreLeftOut) {
    const QString tool = QStringLiteral("cppcheck");
    const QString a = QStringLiteral("a.cpp"), b = QStringLiteral("b.cpp"),
                  c = QStringLiteral("c.cpp");
    const auto one = [&](const QString &file, const char *msg) {
        return mk(file, 1, tool, QString::fromLatin1(msg));
    };
    // The prior set lost findings in b.cpp and c.cpp; a.cpp and b.cpp are
    // re-scanned, and this run lost one in b.cpp.
    const AuditDelta::DeltaResult d = AuditDelta::computeDelta(
        QJsonArray{one(a, "new"), one(b, "new or shed")},
        QJsonArray{one(a, "fixed"), one(b, "fixed or shed"), one(c, "old")}, {a, b}, kRanOk,
        QString(), {}, {{tool, {b}}}, {{tool, {b, c}}});
    ASSERT_EQ(d.addedCount, 1);
    EXPECT_EQ(AuditDelta::fileOf(d.added.at(0), QString()), a);
    ASSERT_EQ(d.removedCount, 1);
    EXPECT_EQ(AuditDelta::fileOf(d.removed.at(0), QString()), a);
    EXPECT_EQ(d.notComparedCount, 1) << "b.cpp";
    EXPECT_EQ(d.cut, (AuditDelta::CutFiles{{tool, {b, c}}}));

    // Re-scanned whole, b.cpp is no longer cut: the next run compares it.
    const AuditDelta::DeltaResult whole = AuditDelta::computeDelta(
        QJsonArray{one(b, "x")}, QJsonArray{}, {b}, kRanOk, QString(), {}, {},
        {{tool, {b, c}}});
    EXPECT_EQ(whole.cut, (AuditDelta::CutFiles{{tool, {c}}}));
    EXPECT_EQ(whole.addedCount, 0);
    EXPECT_EQ(whole.notComparedCount, 1);

    // One path, however a run was given it.
    EXPECT_EQ(AuditDelta::fileOf(one(QStringLiteral("./src/x.py"), "m"), QString()),
              QStringLiteral("src/x.py"));

    // Another tool's findings there are not in doubt.
    EXPECT_EQ(AuditDelta::computeDelta(QJsonArray{one(b, "x")}, QJsonArray{}, {b}, kRanOk,
                                       QString(), {}, {}, {{QStringLiteral("clazy"), {b}}})
                  .addedCount, 1);
}

TEST(AuditRunDelta, Inv11RunnerCapsBeforeRecording) {
    // recordedFindings caps the set; runAudit then hands it to
    // writeArtifacts, which records.
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    const std::string writer =
        ants_test::slurpFunctionBody(src, "void writeArtifacts(");
    EXPECT_NE(writer.find("AuditCache::recordRun("),
              std::string::npos) << "recordRun call not found";
    const std::string capper =
        ants_test::slurpFunctionBody(src, "RecordedFindings recordedFindings(");
    EXPECT_NE(capper.find("capRecordedFindings(recorded.mergedForRecord"),
              std::string::npos) << "the recorded sidecar is written uncapped";
    const std::string run =
        ants_test::slurpFunctionBody(src, "RunResult runAudit(const RunRequest");
    const auto cap = run.find("recordedFindings(");
    const auto record = run.find("writeArtifacts(");
    ASSERT_NE(record, std::string::npos) << "writeArtifacts call not found";
    ASSERT_NE(cap, std::string::npos) << "runAudit does not cap the recorded set";
    EXPECT_LT(cap, record);
}

// ── INV-3 — partition + degenerate inputs ─────────────────────────────

TEST(AuditRunDelta, Inv3Partition) {
    const QString A = QStringLiteral("a.cpp");   // changed
    const QString B = QStringLiteral("b.cpp");   // untouched
    const QJsonObject fixed     = mk(A, 1, QStringLiteral("cppcheck"), QStringLiteral("fixed"));
    const QJsonObject unchanged = mk(A, 2, QStringLiteral("cppcheck"), QStringLiteral("unchanged"));
    const QJsonObject added     = mk(A, 3, QStringLiteral("cppcheck"), QStringLiteral("new"));
    const QJsonObject b1        = mk(B, 1, QStringLiteral("cppcheck"), QStringLiteral("b-one"));
    const QJsonObject b2        = mk(B, 2, QStringLiteral("cppcheck"), QStringLiteral("b-two"));

    const QJsonArray current{added, unchanged};
    const QJsonArray prior{fixed, unchanged, b1, b2};
    const auto d = AuditDelta::computeDelta(current, prior, {A}, kRanOk);
    EXPECT_EQ(d.addedCount, 1);              // new
    EXPECT_EQ(d.removedCount, 1);            // fixed
    EXPECT_EQ(d.carriedForwardCount, 3);     // unchanged + b1 + b2
    EXPECT_EQ(d.merged.size(), 4);           // current(2) ∪ untouched(2)

    // Degenerate: empty current → every priorOnChanged removed.
    const auto e1 = AuditDelta::computeDelta({}, QJsonArray{fixed}, {A}, kRanOk);
    EXPECT_EQ(e1.removedCount, 1);
    EXPECT_EQ(e1.addedCount, 0);
    // Degenerate: empty prior → every current added.
    const auto e2 = AuditDelta::computeDelta(QJsonArray{added}, {}, {A}, kRanOk);
    EXPECT_EQ(e2.addedCount, 1);
    EXPECT_EQ(e2.removedCount, 0);
    // Degenerate: both empty → all arrays empty.
    const auto e3 = AuditDelta::computeDelta({}, {}, {A}, kRanOk);
    EXPECT_EQ(e3.addedCount, 0);
    EXPECT_EQ(e3.removedCount, 0);
    EXPECT_EQ(e3.carriedForwardCount, 0);
    EXPECT_EQ(e3.merged.size(), 0);

    // ANTS-5085 — a tool scanning changed a.cpp reports a finding in its
    // untouched header b.h that the prior run also had: not added, not
    // merged twice, carried forward once.
    const QString H = QStringLiteral("b.h");
    const QJsonObject hdr = mk(H, 7, QStringLiteral("cppcheck"), QStringLiteral("header"));
    const auto h = AuditDelta::computeDelta(QJsonArray{hdr}, QJsonArray{hdr}, {A}, kRanOk);
    EXPECT_EQ(h.addedCount, 0);
    EXPECT_EQ(h.removedCount, 0);
    EXPECT_EQ(h.carriedForwardCount, 1);
    EXPECT_EQ(h.merged.size(), 1);
}

// ── ANTS-6540 — a tool that did not run re-checked nothing ─────────────

TEST(AuditRunDelta, Ants6540FindingOfAToolThatDidNotRunIsKept) {
    const QString A = QStringLiteral("a.cpp");   // changed
    // gitleaks is skipped under narrowing (not_file_scoped); an old sidecar
    // finding carries no tool at all.
    const QJsonObject leak = mk(A, 4, QStringLiteral("gitleaks"), QStringLiteral("key"));
    QJsonObject untagged = mk(A, 5, QStringLiteral("cppcheck"), QStringLiteral("old"));
    untagged.remove(QStringLiteral("tool"));

    const auto d = AuditDelta::computeDelta({}, QJsonArray{leak, untagged}, {A}, kRanOk);
    EXPECT_EQ(d.removedCount, 0) << "a finding nobody re-checked was counted as fixed";
    EXPECT_EQ(d.carriedForwardCount, 2);
    EXPECT_EQ(d.merged.size(), 2) << "the recorded baseline dropped it";
}

// ANTS-6622 — ruff reports an absolute `filename`; `changedFiles` is
// project-relative. A fixed finding on a changed file must count as removed.
TEST(AuditRunDelta, Ants6622AbsoluteFindingPathMatchesChangedFile) {
    const QString root = QStringLiteral("/proj");
    const QJsonObject fixed = mk(root + QStringLiteral("/a.py"), 1,
                                 QStringLiteral("cppcheck"), QStringLiteral("gone"));
    const auto d = AuditDelta::computeDelta({}, QJsonArray{fixed},
                                            {QStringLiteral("a.py")}, kRanOk, root);
    EXPECT_EQ(d.removedCount, 1) << "an absolute path never matched a changed file";
    EXPECT_EQ(d.carriedForwardCount, 0);
}

// ANTS-6622 — a JSON tool past kSarifFindingsMax (10 000): the raw count was
// capped but the suppressed count was not, so raw − suppressed came out low.
TEST(AuditRunDelta, Ants6622AfterFilterCountPastTheFindingsCap) {
    const int total = 10005;
    QJsonArray arr;
    ants::auditfp::Ledger learned;
    for (int i = 0; i < total; ++i) {
        const QString msg = QStringLiteral("leak %1").arg(i);
        QJsonObject e;
        e["path"] = QStringLiteral("a.py");
        e["message"] = msg;
        e["check_id"] = QStringLiteral("r1");
        arr.append(e);
        if (i < 10)
            learned.add(ants::auditfp::computeFingerprint(
                QStringLiteral("a.py"), QStringLiteral("r1"), msg));
    }
    const QString raw = QString::fromUtf8(
        QJsonDocument(arr).toJson(QJsonDocument::Compact));
    const auto c = AuditRunner::internal::parseWithSuppression(
        QStringLiteral("semgrep"), raw, 10, learned);
    EXPECT_EQ(c.rawCount, total);
    EXPECT_EQ(c.afterFilterCount, total - 10)
        << "raw capped at 10000 minus an uncapped suppressed count";
}

// ANTS-6540 — the runner's half: findings name their tool, from the JSON and
// the line-based parsers alike, and only tools that finished ok count as run.
TEST(AuditRunDelta, Ants6540RunnerTagsFindingsAndCountsOnlyOkTools) {
    const auto line = AuditRunner::internal::parseWithSuppression(
        QStringLiteral("cppcheck"),
        QStringLiteral("src/f.cpp:3: warning: unused var v\n"), 10, {});
    EXPECT_TRUE(line.allFindingsNameTheirTool) << "line-based findings";
    const auto json = AuditRunner::internal::parseWithSuppression(
        QStringLiteral("semgrep"),
        QStringLiteral(R"([{"path":"a.py","message":"leak","check_id":"r1","line":3}])"),
        10, {});
    ASSERT_EQ(json.findingsCount, 1);
    EXPECT_TRUE(json.allFindingsNameTheirTool) << "JSON findings";

    QHash<QString, AuditRunner::ToolResult> byTool;
    for (const auto &[name, status] :
         {std::pair{"cppcheck", "ok"}, {"semgrep", "timed_out"}, {"trivy", "crashed"}})
        byTool[QString::fromLatin1(name)].status = QString::fromLatin1(status);
    EXPECT_EQ(AuditRunner::internal::toolsRanOk(byTool),
              QSet<QString>{QStringLiteral("cppcheck")});
}

// ── INV-4 — sidecar round-trip ────────────────────────────────────────

TEST(AuditRunDelta, Inv4SidecarRoundTrip) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString proj = tmp.path();

    QJsonObject lastRun;
    lastRun["iso_timestamp"] = QStringLiteral("2026-06-17T18:30:00Z");
    lastRun["commit"]        = QStringLiteral("abc1234");
    lastRun["scope"]         = QStringLiteral("since-last-run");
    lastRun["sarif"]         = QStringLiteral("audit-2026-06-17T18-30-00Z-abc1234.sarif");

    const QJsonArray merged{
        mk(QStringLiteral("x.cpp"), 42, QStringLiteral("cppcheck"),
           QStringLiteral("leak"))};
    QJsonObject prior;
    const AuditDelta::CutFiles cut{{QStringLiteral("cppcheck"), {QStringLiteral("y.cpp")}}};
    const auto rec = AuditCache::recordRun(proj, lastRun, &prior, merged, cut);
    ASSERT_TRUE(rec.ok);

    // Manifest carries the sidecar basename.
    const QString basename =
        AuditCache::loadManifest(proj).lastRun.value(
            QStringLiteral("findings_file")).toString();
    ASSERT_FALSE(basename.isEmpty());
    EXPECT_TRUE(basename.startsWith(QStringLiteral("findings-")));
    EXPECT_FALSE(basename.contains(QLatin1Char(':')))
        << "basename iso is hyphen-form";

    // ANTS-5228 — what was cut is kept when nothing else is left to record.
    QJsonObject later = lastRun;
    later["iso_timestamp"] = QStringLiteral("2026-06-17T18:31:00Z");
    ASSERT_TRUE(AuditCache::recordRun(proj, later, &prior, {}, cut).ok);
    EXPECT_EQ(AuditCache::readFindingsSidecar(proj, AuditCache::loadManifest(proj).lastRun.value(
                  QStringLiteral("findings_file")).toString()).cutFiles, cut);

    // Round-trip the findings.
    const QJsonArray back = AuditCache::loadFindingsSidecar(proj, basename);
    ASSERT_EQ(back.size(), 1);
    EXPECT_EQ(back.at(0).toObject().value(QStringLiteral("fp")).toString(),
              merged.at(0).toObject().value(QStringLiteral("fp")).toString());

    // The body iso_timestamp keeps colons; truncated mirrors last_run.
    const auto load = AuditCache::readFindingsSidecar(proj, basename);
    EXPECT_TRUE(load.present);
    EXPECT_TRUE(load.valid);
    EXPECT_FALSE(load.truncated);
    EXPECT_EQ(load.cutFiles, cut);   // ANTS-5228
    QFile body(proj + QStringLiteral("/.audit_cache/") + basename);
    ASSERT_TRUE(body.open(QIODevice::ReadOnly));
    EXPECT_EQ(QJsonDocument::fromJson(body.readAll()).object()
                  .value(QStringLiteral("iso_timestamp")).toString(),
              QStringLiteral("2026-06-17T18:30:00Z"));

    // A version:2 sidecar loads empty (forward-compat).
    const QString v2path = proj + QStringLiteral("/.audit_cache/findings-v2.json");
    QFile f(v2path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 2},
        {QStringLiteral("findings"), QJsonArray{merged.at(0)}}})
            .toJson(QJsonDocument::Compact));
    f.close();
    EXPECT_TRUE(AuditCache::loadFindingsSidecar(
        proj, QStringLiteral("findings-v2.json")).isEmpty());
}

// RC-39 (audit 2026-09-26) — a manifest naming a sidecar OUTSIDE the cache
// dir, absolute or by `..`, is not read: the reaper's containment, for reads.
TEST(AuditRunDelta, SidecarOutsideTheCacheIsNotRead) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString proj = tmp.path();
    const QJsonArray merged{
        mk(QStringLiteral("x.cpp"), 1, QStringLiteral("cppcheck"),
           QStringLiteral("m"))};
    QJsonObject lastRun;
    lastRun["iso_timestamp"] = QStringLiteral("2026-06-17T18:30:00Z");
    lastRun["commit"]        = QStringLiteral("abc1234");
    QJsonObject prior;
    ASSERT_TRUE(AuditCache::recordRun(proj, lastRun, &prior, merged).ok);

    const QString outside = proj + QStringLiteral("/outside.json");
    QFile f(outside);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
        {QStringLiteral("findings"), QJsonArray{merged.at(0)}}})
            .toJson(QJsonDocument::Compact));
    f.close();

    EXPECT_FALSE(AuditCache::readFindingsSidecar(proj, outside).valid)
        << "an absolute path outside the cache was read";
    EXPECT_FALSE(AuditCache::readFindingsSidecar(
        proj, QStringLiteral("../outside.json")).valid)
        << "a ../ path out of the cache was read";
}

// ── INV-5 — reaper deletes dropped findings sidecars ──────────────────

TEST(AuditRunDelta, Inv5ReaperDeletesSidecars) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString proj = tmp.path();
    const QJsonArray merged{
        mk(QStringLiteral("x.cpp"), 1, QStringLiteral("cppcheck"),
           QStringLiteral("m"))};

    QString firstBasename;
    // 12 runs (distinct sha → distinct sidecar) — after migration the
    // oldest ages out of the 10-deep history and is reaped.
    for (int i = 1; i <= 12; ++i) {
        QJsonObject lastRun;
        lastRun["iso_timestamp"] = QStringLiteral("2026-06-17T18:30:00Z");
        lastRun["commit"]        = QStringLiteral("sha%1").arg(i, 3, 10, QChar('0'));
        lastRun["scope"]         = QStringLiteral("auto");
        lastRun["sarif"] = QStringLiteral("audit-iso-%1.sarif").arg(i);
        QJsonObject prior;
        const auto rec = AuditCache::recordRun(proj, lastRun, &prior, merged);
        ASSERT_TRUE(rec.ok);
        if (i == 1)
            firstBasename = AuditCache::loadManifest(proj).lastRun.value(
                QStringLiteral("findings_file")).toString();
    }
    ASSERT_FALSE(firstBasename.isEmpty());
    const QString firstAbs =
        proj + QStringLiteral("/.audit_cache/") + firstBasename;
    EXPECT_FALSE(QFile::exists(firstAbs))
        << "run 1's sidecar must be reaped after it ages out";

    // A non-history sentinel (GUI-style) is never touched by the reaper.
    const QString sentinel =
        proj + QStringLiteral("/.audit_cache/gui-manual.json");
    QFile s(sentinel);
    ASSERT_TRUE(s.open(QIODevice::WriteOnly));
    s.write("{}");
    s.close();
    QJsonObject lastRun;
    lastRun["iso_timestamp"] = QStringLiteral("2026-06-17T18:30:00Z");
    lastRun["commit"]        = QStringLiteral("sha999");
    lastRun["scope"]         = QStringLiteral("auto");
    lastRun["sarif"]         = QStringLiteral("audit-iso-99.sarif");
    QJsonObject prior;
    AuditCache::recordRun(proj, lastRun, &prior, merged);
    EXPECT_TRUE(QFile::exists(sentinel))
        << "reaper must never delete a file it did not name";
}

// ── INV-9 — computeDelta is pure (source-scrape) ──────────────────────

TEST(AuditRunDelta, Inv9DeltaModulePure) {
    const std::string src = ants_test::slurpFile(SRC_AUDITDELTA_CPP_PATH);
    ASSERT_FALSE(src.empty());
    EXPECT_FALSE(ants_test::contains(src, "QProcess")) << "delta must not spawn a process";
    EXPECT_FALSE(ants_test::contains(src, "runGit"))   << "delta must not call git";
    EXPECT_FALSE(ants_test::contains(src, "QFile"))    << "delta must not touch the filesystem";
}

// ── INV-6/7/8 — runAudit delta wiring (source-scrape) ─────────────────

TEST(AuditRunDelta, Inv678RunAuditWiring) {
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(src.empty());
    // INV-6 carry-forward SARIF: merged set + tagged carried-forward run.
    EXPECT_TRUE(ants_test::contains(src, "computeDelta"));
    EXPECT_TRUE(ants_test::contains(src, "carried_forward"));
    EXPECT_TRUE(ants_test::contains(src, "carried-forward"));
    // INV-7 chain integrity: the whole-tree merged set is recorded.
    EXPECT_TRUE(ants_test::contains(src, "mergedForRecord"));
    EXPECT_TRUE(ants_test::contains(src, "readFindingsSidecar"));
    // INV-8 honest fallback: the three reasons, data-dependency ordered.
    EXPECT_TRUE(ants_test::contains(src, "no_prior_findings"));
    EXPECT_TRUE(ants_test::contains(src, "prior_findings_unreadable"));
    EXPECT_TRUE(ants_test::contains(src, "findings_truncated"));
    const std::string record = ants_test::stripComments(
        ants_test::slurpFunctionBody(src, "RecordedFindings recordedFindings(const"));
    ASSERT_FALSE(record.empty());
    const auto none = record.find("\"no_prior_findings\"");
    const auto unreadable = record.find("\"prior_findings_unreadable\"");
    const auto truncated = record.find("\"findings_truncated\"");
    ASSERT_NE(none, std::string::npos);
    ASSERT_NE(unreadable, std::string::npos);
    ASSERT_NE(truncated, std::string::npos);
    EXPECT_LT(none, unreadable);
    EXPECT_LT(unreadable, truncated);
}

// ── INV-10 — envelope mutual exclusion (source-scrape) ────────────────

TEST(AuditRunDelta, Inv10EnvelopeFields) {
    // ANTS-6221 — the reply's fields come from AuditRunner::doneEnvelope.
    AuditRunner::RunResult r;
    r.delta = QJsonObject{{QStringLiteral("added_count"), 1}};
    r.findingsTruncated = true;
    const QJsonObject withDelta = AuditRunner::doneEnvelope(r);
    EXPECT_EQ(withDelta.value(QStringLiteral("delta")).toObject(), r.delta);
    EXPECT_TRUE(withDelta.value(QStringLiteral("findings_truncated")).toBool());
    EXPECT_FALSE(withDelta.contains(QStringLiteral("delta_unavailable_reason")));

    AuditRunner::RunResult u;
    u.deltaUnavailableReason = QStringLiteral("no_prior_findings");
    const QJsonObject without = AuditRunner::doneEnvelope(u);
    EXPECT_EQ(without.value(QStringLiteral("delta_unavailable_reason")).toString(),
              u.deltaUnavailableReason);
    EXPECT_FALSE(without.contains(QStringLiteral("delta")));
    EXPECT_FALSE(without.contains(QStringLiteral("findings_truncated")));
}
