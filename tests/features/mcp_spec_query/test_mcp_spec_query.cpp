// Source-grep harness for ANTS-1309 — locks the wiring contract for
// the `spec_query` MCP tool. See spec.md.
//
// Exit 0 = all 8 invariants hold.

#include "../../_support/expect.h"

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

// ANTS-4468 — this file is otherwise a source-scrape suite, but the bundle
// (test_claude) links RemoteControl, so the mode contract is tested by CALLING
// the verb. A scrape would only prove the refusal string is present in the
// source; the defect being closed is about which branch actually runs.
#include "remotecontrol.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef SRC_SPECPARSE_CPP_PATH
#error "SRC_SPECPARSE_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

std::string extractFunctionBody(const std::string &src,
                                const std::string &declarationStart) {
    const auto pos = src.find(declarationStart);
    if (pos == std::string::npos) return {};
    auto end = src.find("\nQJsonDocument RemoteControl::cmd",
                        pos + declarationStart.size());
    if (end == std::string::npos) end = src.size();
    return src.substr(pos, end - pos);
}

}  // namespace

TEST(McpSpecQuery, WiringContract) {
    expect_reset();

    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string mwCpp = ants_test::slurpMainWindow();

    // INV-1 — declaration on RemoteControl.
    expect(contains(rcHdr, "cmdSpecQuery(const QJsonObject &req)"),
           "INV-1",
           "cmdSpecQuery decl missing from src/remotecontrol.h");

    // INV-2 — definition + ANTS-1309 anchor in remotecontrol.cpp.
    const std::string body =
        extractFunctionBody(rcCpp,
            "QJsonDocument RemoteControl::cmdSpecQuery(");
    expect(!body.empty(),
           "INV-2a",
           "cmdSpecQuery body missing from the remotecontrol TUs");
    // The anchor lives in the section banner above the function;
    // grep over the whole file rather than just the body.
    expect(contains(rcCpp, "ANTS-1309"),
           "INV-2b",
           "cmdSpecQuery section must carry an ANTS-1309 anchor "
           "(comment-pin to the roadmap entry)");

    // INV-3 — id validation. `bad_id` refusal code present.
    expect(contains(body, "bad_id"),
           "INV-3",
           "cmdSpecQuery must refuse malformed ids with code:bad_id");

    // INV-4 — not_found refusal for missing spec file.
    expect(contains(body, "not_found"),
           "INV-4",
           "cmdSpecQuery must refuse missing files with code:not_found");

    // INV-5 — returns parsed invariants via the shared helper.
    expect(contains(body, "parseSpecBody"),
           "INV-5",
           "cmdSpecQuery must delegate parsing to parseSpecBody helper");

    // INV-5b — ANTS-3569: parseSpecBody surfaces a possible_untabled_invariants
    // hint (count of INV-N tokens present in prose but absent from the
    // structured table/bullet list) so a caller knows invariants_count may
    // under-report inline-declared invariants (e.g. `**Invariant (INV-N):**`).
    //
    // ANTS-3665 hoisted parseSpecBody out of remotecontrol.cpp's anonymous
    // namespace into src/specparse.cpp (ants_core_lib), so spec_lint can link
    // it. The scrape follows the code rather than being relaxed — asserting
    // against the file the function actually lives in is what keeps this a
    // contract instead of a formality.
    const std::string specParseCpp =
        ants_test::slurpFile(SRC_SPECPARSE_CPP_PATH);
    expect(contains(specParseCpp, "possible_untabled_invariants"),
           "INV-5b",
           "parseSpecBody must emit possible_untabled_invariants (ANTS-3569)");

    // INV-5c — ANTS-3665: the hoist itself. parseSpecBody must NOT be back in
    // remotecontrol.cpp's anonymous namespace, or ANTS-3662's spec_lint engine
    // (in ants_core_lib) silently loses its parser again and the corpus grows a
    // second one. The call site keeps the name, so this checks for the
    // definition, not the mention.
    expect(!contains(rcCpp, "QJsonObject parseSpecBody(const QString"),
           "INV-5c",
           "parseSpecBody must stay hoisted in src/specparse.cpp (ANTS-3665)");

    // INV-5d — ANTS-3665: the bullet branch emits test_surface. specs.md § 6
    // promises it from both invariant forms; for years only the GFM table
    // branch delivered, so nearly every spec in this corpus parsed without one.
    expect(contains(specParseCpp, "\\*Test:\\*"),
           "INV-5d",
           "parseSpecBody must extract the bullet-form *Test:* clause "
           "(ANTS-3665)");

    // INV-6 — mainwindow registration.
    expect(contains(mwCpp, "registerToolProvider(\"spec_query\""),
           "INV-6a",
           "MainWindow must register \"spec_query\" via "
           "registerToolProvider");
    expect(contains(mwCpp, "cmdSpecQuery"),
           "INV-6b",
           "MainWindow registration must delegate to "
           "m_remoteControl->cmdSpecQuery");

    // INV-6 — rcDelegate is what answers kRcUnavailable with no RemoteControl.
    expect(ants_test::regionBetween(mwCpp, "registerToolProvider(\"spec_query\"", ";")
               .find("rcDelegate(rc, &RemoteControl::cmdSpecQuery)")
               != std::string::npos,
           "INV-6c",
           "spec_query must register through rcDelegate (the null-RemoteControl "
           "fallback)");

    // INV-7 — tools/list schema entry.
    expect(contains(ciCpp, "t[\"name\"] = \"spec_query\""),
           "INV-7a",
           "tools/list block must register a \"spec_query\" entry");
    // Scope to the actual spec_query registration block — from its
    // `t["name"]` line to the closing `tools.append(t);` — rather than a
    // fixed byte window (the window broke when ANTS-1906 / ANTS-3360 grew
    // the description). caller_cwd is the ONLY unconditionally-required
    // arg: ANTS-1906 made `id` optional (pass `path` instead), and
    // ANTS-3360 made *both* id and path optional (list mode), so the
    // schema must NOT mark `id` required.
    {
        // A missing anchor fails here and leaves the later rows running.
        const std::string block = ants_test::regionBetween(
            ciCpp, "t[\"name\"] = \"spec_query\"", "tools.append(t);");
        expect(!block.empty(), "INV-7-block", "spec_query block not found");
        if (!block.empty()) {
            expect(ants_test::mcpRequiresArg(block, "caller_cwd"),
                   "INV-7b",
                   "spec_query schema must mark \"caller_cwd\" as required");
            expect(!ants_test::mcpRequiresArg(block, "id"),
                   "INV-7c",
                   "spec_query schema must NOT mark \"id\" as required "
                   "(ANTS-1906 optional id, ANTS-3360 list mode)");
        }
    }

    // INV-8 — Required contract.
    {
        const std::string fn = ants_test::regionBetween(
            ciCpp, "callerCwdContractFor(const QString &toolName)", "\n}\n");
        const auto branch = fn.find("\"spec_query\"");
        const std::string line = branch == std::string::npos
            ? std::string()
            : fn.substr(branch, fn.find('\n', branch) - branch);
        expect(line.find("C::Required;") != std::string::npos,
               "INV-8",
               "spec_query must be classified C::Required");
    }

    // INV-9 — ANTS-3360 list mode: cmdSpecQuery delegates the no-id/no-path
    // case to the specListEnvelope helper (spec discovery).
    expect(contains(body, "specListEnvelope"),
           "INV-9a",
           "cmdSpecQuery must delegate list mode to specListEnvelope");
    expect(contains(rcCpp, "ANTS-3360"),
           "INV-9b",
           "list-mode code must carry an ANTS-3360 anchor");

    // INV-10 — ANTS-3356 generalised id routing: any <PREFIX>-NNNN id
    // resolves via resolveSpecRelForId (exact `<id>.md`, then `<id>-*.md`).
    expect(contains(body, "resolveSpecRelForId"),
           "INV-10a",
           "cmdSpecQuery must resolve the spec file via resolveSpecRelForId");
    expect(contains(rcCpp, "ANTS-3356"),
           "INV-10b",
           "generalised id routing must carry an ANTS-3356 anchor");

    // INV-11 — ANTS-3436: isValidSpecId accepts the numeric `NN` / `NN-topic`
    // ids that list mode (specListEnvelope) emits as the file stem, so the
    // read surface accepts the identifiers it hands out (a project named
    // `17-emission-model.md` no longer gets bad_id on `id=17-emission-model`).
    // The numeric-led arm keeps the `[A-Za-z0-9_-]` char class (no `/`/`.`),
    // so routing to `docs/specs/<id>.md` cannot traverse out.
    expect(contains(rcCpp, "[0-9]+(?:-[A-Za-z0-9_-]+)*"),
           "INV-11a",
           "isValidSpecId must include the numeric NN-topic arm (ANTS-3436)");
    expect(contains(rcCpp, "ANTS-3436"),
           "INV-11b",
           "numeric-id arm must carry an ANTS-3436 anchor");

    // The INVs above are counted by expect(); enforce them here so a
    // regression actually fails the test (previously omitted — the
    // source-grep INVs were toothless).
    EXPECT_EQ(0, expect_failures());
}

// ANTS-4352 — mode:"gate_drift": which gated specs have been EDITED since
// their last review loop.
//
// A spec was stamped Reviewed on one date; two days later a different roadmap
// item rewrote one of its sections while closing a defect elsewhere — a
// legitimate commit nobody read cold. The stamp stayed for six days. The
// eventual re-gate found 20 verified defects across three loops, two of which
// would have shipped a contrast regression into the only appearance mode
// low-vision users have.
//
// The failure is silent AND self-concealing: the document asserts it was
// reviewed, that assertion is what the next session trusts, and the
// invalidating edit sits in another item's commit where nobody looks.
TEST(McpSpecQuery, Ants4352GateDriftMode) {
    const std::string rcCpp = ants_test::slurpRemoteControl();

    EXPECT_NE(rcCpp.find("gate_drift"), std::string::npos)
        << "the mode must be reachable from cmdSpecQuery";
    EXPECT_NE(rcCpp.find("commits_since"), std::string::npos)
        << "commits_since is what makes the answer ACTIONABLE rather than "
           "merely alarming — it is what distinguishes the gate's own fix "
           "pass from an authoring edit by another item";
    for (const char *k : {"\"stale\"", "\"current\"", "\"ungated\""})
        EXPECT_NE(rcCpp.find(k), std::string::npos)
            << "three buckets, not two: \"never gated\" is a different answer "
               "from \"gated and current\" and a caller needs to tell them "
               "apart — " << k;

    // The same-day rule, and it is not cosmetic. `git log --after=YYYY-MM-DD`
    // means "after midnight of that day", so it INCLUDES the day's own
    // commits — which is when the gate's OWN fix pass lands. Global rule 14
    // is explicit that a document whose only changes came from that pass is
    // still gated: the run that made those edits WAS the review.
    //
    // Measured against this repo's 243 specs: the naive form reported 52
    // stale, of which 16 (31%) were same-day gate commits. Reporting those as
    // drift would make the common case a false positive.
    EXPECT_NE(rcCpp.find("same_day"), std::string::npos)
        << "each commit must be flagged when it lands on the loop date";
    EXPECT_NE(rcCpp.find("same_day_commits_only"), std::string::npos)
        << "…and a spec whose ONLY commits since the loop are same-day is "
           "CURRENT, not stale";

    // An unanswerable check is not a pass (ANTS-4374): if git cannot answer,
    // the spec must not be silently reported as current.
    EXPECT_NE(rcCpp.find("git_error"), std::string::npos)
        << "a spec whose git history could not be read must say so rather "
           "than land in `current`";
}


// ANTS-4468 — `mode` is DECLARED, and an unrecognised value is REFUSED.
//
// Two halves of one defect, reported by OneUp. The handler honoured
// mode:"gate_drift" while the inputSchema declared only id/path/caller_cwd,
// so the generic ANTS-2175 arg checker — which diffs a call's keys against
// the declared properties — correctly flagged `mode` as ignored. The envelope
// then asserted both that the argument was applied and that it was discarded,
// with the gate_drift payload proving the first.
//
// The reporter's own severity argument is why the fix is to DECLARE the
// property rather than to suppress the advisory: ignored_args is a
// correctness signal, and one that fires on honoured arguments trains callers
// to disregard it — costing the next session the one signal that would catch
// a genuine typo. Which is the second half: with `mode` now a known key, the
// name-diff checker says nothing about `mode:"gate-drift"`, and that value
// used to fall through to the LIST branch and return ok:true with a spec list.
// A list returned in answer to a drift question is a confident wrong answer,
// so it refuses.
// ANTS-4810 — spec_query accepts the topic-suffixed id invariant_check hands
// out. write-code's Phase 0 is exactly this two-call sequence — invariant_check
// for the specs governing an edit, then spec_query to read one — and on any
// project whose specs are named <ID>-<topic>.md the second call refused the
// first call's output with bad_id. The read surface must accept the
// identifiers this server hands out, which is the rule ANTS-3436 applied to
// the numeric arm.
TEST(McpSpecQuery, Ants4810TopicSuffixedIdResolves) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QDir().mkpath(root + QStringLiteral("/docs/specs"));

    QFile f(root + QStringLiteral("/docs/specs/LOTTO-0014-http-surface.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("# LOTTO-0014 \xE2\x80\x94 HTTP surface\n\n"
            "Status: accepted\n\n"
            "## Invariants\n\n"
            "- **INV-1** \xE2\x80\x94 the server binds loopback only.\n");
    f.close();

    RemoteControl rc(nullptr);
    auto byId = [&](const QString &id) {
        QJsonObject r;
        r[QStringLiteral("caller_cwd")] = root;
        r[QStringLiteral("id")]         = id;
        return rc.cmdSpecQuery(r).object();
    };

    // The id invariant_check returns: the file stem, suffix and all.
    const QJsonObject suffixed =
        byId(QStringLiteral("LOTTO-0014-http-surface"));
    EXPECT_TRUE(suffixed.value(QStringLiteral("ok")).toBool())
        << "spec_query refused an id this server hands out: "
        << QJsonDocument(suffixed).toJson().toStdString();
    EXPECT_NE(suffixed.value(QStringLiteral("path")).toString()
                  .indexOf(QStringLiteral("LOTTO-0014-http-surface.md")), -1);

    // The bare prefix keeps working through the <id>-*.md glob, so widening
    // the id grammar took nothing away.
    const QJsonObject bare = byId(QStringLiteral("LOTTO-0014"));
    EXPECT_TRUE(bare.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(bare).toJson().toStdString();

    // And the grammar is still a grammar: a path-shaped id is not an id, or
    // routing to docs/specs/<id>.md could leave the specs dir.
    const QJsonObject traversal = byId(QStringLiteral("LOTTO-0014-../../etc"));
    EXPECT_FALSE(traversal.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(traversal.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_id"));
}

TEST(McpSpecQuery, Ants4468ModeIsDeclaredAndUnknownModeRefuses) {
    // The schema half is declared in ClaudeIntegration's tools/list builder,
    // which this bundle does not link, so it is not asserted here. Worth
    // recording why declaring it mattered beyond the advisory: spec_query's
    // schema sets additionalProperties:false, so an undeclared `mode` was not
    // merely reported as ignored — a strict MCP client was entitled to reject
    // the call outright. What IS asserted here is the branch that runs.
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QDir().mkpath(root + QStringLiteral("/docs/specs"));

    RemoteControl rc(nullptr);
    auto call = [&](const QString &mode) {
        QJsonObject r;
        r[QStringLiteral("caller_cwd")] = root;
        if (!mode.isEmpty()) r[QStringLiteral("mode")] = mode;
        return rc.cmdSpecQuery(r).object();
    };

    // Half 2 — a typo refuses instead of silently listing.
    const QJsonObject typo = call(QStringLiteral("gate-drift"));
    EXPECT_FALSE(typo.value(QStringLiteral("ok")).toBool())
        << "ANTS-4468: a misspelled mode used to fall through to the list "
           "branch and answer a drift question with a spec list";
    EXPECT_EQ(typo.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));
    EXPECT_NE(typo.value(QStringLiteral("error")).toString()
                  .indexOf(QStringLiteral("gate_drift")), -1)
        << "the refusal must name what WAS accepted, so the caller "
           "self-corrects in one round trip rather than guessing";

    // Both declared values still work, so the refusal is not over-broad.
    const QJsonObject drift = call(QStringLiteral("gate_drift"));
    EXPECT_TRUE(drift.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(drift.value(QStringLiteral("mode")).toString(),
              QStringLiteral("gate_drift"));

    const QJsonObject listed = call(QStringLiteral("list"));
    EXPECT_TRUE(listed.value(QStringLiteral("ok")).toBool())
        << "\"list\" is the explicit spelling of what omitting id AND path "
           "already selects — declaring it in the enum must not make it a "
           "value the handler rejects";
    EXPECT_EQ(listed.value(QStringLiteral("mode")).toString(),
              QStringLiteral("list"));

    // Omitting mode entirely is unchanged.
    const QJsonObject bare = call(QString());
    EXPECT_TRUE(bare.value(QStringLiteral("ok")).toBool());
}

// ANTS-7275 — gate_drift reads the spec list, which stops at 500 specs. The
// specs past it are in no bucket, so the reply says it is partial.
TEST(McpSpecQuery, GateDriftReportsSpecsPastTheListCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString specs = tmp.path() + QStringLiteral("/docs/specs");
    ASSERT_TRUE(QDir().mkpath(specs));
    for (int i = 0; i < 501; ++i) {
        QFile f(specs + QStringLiteral("/ANTS-%1-s.md").arg(9000 + i));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# A spec\n\n**Status:** spec draft (2026-09-28).\n");
    }
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("mode")]       = QStringLiteral("gate_drift");
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdSpecQuery(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_TRUE(out.value(QStringLiteral("truncated")).toBool());
    EXPECT_EQ(out.value(QStringLiteral("specs_dropped")).toInt(), 1);
}

// ANTS-5096 — gate_drift runs one git per spec, so the walk has an overall
// deadline: past it the remaining specs are listed as unchecked and the reply
// says it is partial. And an unreadable spec is reported, not dropped, so the
// buckets account for every spec the list holds.
TEST(McpSpecQuery, Ants5096GateDriftIsBoundedAndCountsEverySpec) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString specs = tmp.path() + QStringLiteral("/docs/specs");
    ASSERT_TRUE(QDir().mkpath(specs));
    for (const char *n : {"/ANTS-9001-a.md", "/ANTS-9002-b.md"}) {
        QFile f(specs + QString::fromLatin1(n));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# ANTS-9001 — a spec\n\n**Status:** spec draft (2026-09-28).\n");
    }
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("mode")]       = QStringLiteral("gate_drift");

    // Budget spent before the first spec: every spec is unchecked.
    {
        RemoteControl rc(nullptr);
        rc.setGateDriftBudgetOverride(0);
        const QJsonObject out = rc.cmdSpecQuery(req).object();
        ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(out).toJson().toStdString();
        EXPECT_TRUE(out.value(QStringLiteral("truncated")).toBool());
        EXPECT_EQ(out.value(QStringLiteral("unchecked")).toArray().size(), 2);
    }

    // An unreadable spec lands in a bucket instead of vanishing.
    const QString locked = specs + QStringLiteral("/ANTS-9002-b.md");
    ASSERT_TRUE(QFile::setPermissions(locked, QFileDevice::Permissions()));
    QFile probe(locked);
    if (probe.open(QIODevice::ReadOnly))
        GTEST_SKIP() << "running as a user who can read a mode-000 file";
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdSpecQuery(req).object();
    QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool());
    const QJsonObject counts = out.value(QStringLiteral("counts")).toObject();
    EXPECT_EQ(counts.value(QStringLiteral("stale")).toInt() +
              counts.value(QStringLiteral("current")).toInt() +
              counts.value(QStringLiteral("ungated")).toInt(), 2)
        << QJsonDocument(out).toJson().toStdString();
    bool sawReadError = false;
    for (const QJsonValue &v : out.value(QStringLiteral("ungated")).toArray())
        if (v.toObject().value(QStringLiteral("read_error")).toBool()) sawReadError = true;
    EXPECT_TRUE(sawReadError) << QJsonDocument(out).toJson().toStdString();
}

// ANTS-7002 (close-findings-2026-11-06 row 1404) — gate_drift finds the loop
// log by its `## ` heading and reads the record the section points at. It
// used to take the first "loop log" anywhere in the body, so a Status line
// saying "Loop log at end" made the dates after it count as review dates,
// and a log kept in ../reviews/<id>-loop-log.md was never read.
TEST(McpSpecQuery, Ants7002GateDriftReadsTheLoopLogHeadingAndItsRecord) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString base = QFileInfo(tmp.path()).canonicalFilePath();
    const QString root = base + QStringLiteral("/proj");
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/specs")));
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/reviews")));
    auto write = [](const QString &path, const QByteArray &text) {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate)) << path.toStdString();
        f.write(text);
    };
    const QString specs   = root + QStringLiteral("/docs/specs/");
    const QString reviews = root + QStringLiteral("/docs/reviews/");

    // A Status line mentions the loop log; the rows live in a linked record.
    write(specs + QStringLiteral("ANTS-9101-a.md"),
          "# ANTS-9101 \xE2\x80\x94 a\n\n"
          "**Status:** accepted (2026-09-01). Loop log at end (\xC2\xA7 5).\n\n"
          "## 1. Goal\n\nText.\n\n"
          "## 5. Cold-eyes loop log\n\n"
          "Rows live in [`../reviews/ANTS-9101-a-loop-log.md`]"
          "(../reviews/ANTS-9101-a-loop-log.md).\n");
    write(reviews + QStringLiteral("ANTS-9101-a-loop-log.md"),
          "# ANTS-9101 \xE2\x80\x94 loop log\n\n## Cold-eyes loop log\n\n"
          "| Loop | Date | Outcome |\n|---|---|---|\n| 1 | 2026-10-05 | clean |\n");
    // Prose names a loop log, but there is no loop-log heading.
    write(specs + QStringLiteral("ANTS-9102-b.md"),
          "# ANTS-9102 \xE2\x80\x94 b\n\n"
          "**Status:** draft (2026-09-02). A loop log is kept once reviewed.\n\n"
          "## 1. Goal\n\nText.\n");
    // The section titled "review log", rows inline.
    write(specs + QStringLiteral("ANTS-9103-c.md"),
          "# ANTS-9103 \xE2\x80\x94 c\n\n**Status:** accepted.\n\n"
          "## 9. Cold-eyes review log\n\n| 1 | 2026-10-07 | clean |\n");
    // The record named in a code span rather than a link.
    write(specs + QStringLiteral("ANTS-9105-e.md"),
          "# ANTS-9105 \xE2\x80\x94 e\n\n**Status:** accepted.\n\n"
          "## 13. Cold-eyes loop log\n\n"
          "Rows live in `../reviews/ANTS-9105-e-loop-log.md`.\n");
    write(reviews + QStringLiteral("ANTS-9105-e-loop-log.md"),
          "## Cold-eyes loop log\n\n| 1 | 2026-10-11 | clean |\n");
    // A pointer that leaves the project is not read.
    write(specs + QStringLiteral("ANTS-9104-d.md"),
          "# ANTS-9104 \xE2\x80\x94 d\n\n**Status:** accepted.\n\n"
          "## Cold-eyes loop log\n\n"
          "Rows live in [x](../../../outside-loop-log.md).\n");
    write(base + QStringLiteral("/outside-loop-log.md"),
          "## Cold-eyes loop log\n\n| 1 | 2026-10-09 | clean |\n");

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("mode")]       = QStringLiteral("gate_drift");
    const QJsonObject out = rc.cmdSpecQuery(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();

    // Without a git repo a dated spec lands in `ungated` with git_error, so
    // look in every bucket; the loop date is set before git runs.
    auto loopDate = [&](const QString &name) -> QString {
        for (const char *bucket : {"stale", "current", "ungated", "undated"})
            for (const QJsonValue &v : out.value(QLatin1String(bucket)).toArray()) {
                const QJsonObject row = v.toObject();
                if (row.value(QStringLiteral("path")).toString().endsWith(name))
                    return row.value(QStringLiteral("last_loop_date")).toString();
            }
        return QStringLiteral("<missing row>");
    };
    const std::string dump = QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(loopDate(QStringLiteral("ANTS-9101-a.md")), QStringLiteral("2026-10-05"))
        << "the record the loop-log section links to holds the review dates; "
           "the Status line's date is not one\n" << dump;
    EXPECT_EQ(loopDate(QStringLiteral("ANTS-9102-b.md")), QString())
        << "a loop log named in prose, with no heading, is never gated\n" << dump;
    EXPECT_EQ(loopDate(QStringLiteral("ANTS-9103-c.md")), QStringLiteral("2026-10-07"))
        << dump;
    EXPECT_EQ(loopDate(QStringLiteral("ANTS-9105-e.md")), QStringLiteral("2026-10-11"))
        << dump;
    EXPECT_EQ(loopDate(QStringLiteral("ANTS-9104-d.md")), QString())
        << "a loop-log pointer outside the project must not be read\n" << dump;
}

// ANTS-7130 — a spec whose loop log has rows but no dates was reviewed; it
// lands in `undated`, not `ungated`, which reads as never reviewed. An empty
// loop-log heading records nothing and stays ungated.
TEST(McpSpecQuery, Ants7130UndatedLoopLogIsNotUngated) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString specs = tmp.path() + QStringLiteral("/docs/specs/");
    ASSERT_TRUE(QDir().mkpath(specs));
    auto write = [](const QString &path, const QByteArray &text) {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate)) << path.toStdString();
        f.write(text);
    };
    write(specs + QStringLiteral("ANTS-9201-a.md"),
          "# ANTS-9201 \xE2\x80\x94 a\n\n**Status:** accepted.\n\n"
          "## Cold-eyes loop log\n\n| Loop | Outcome |\n|---|---|\n| 1 | clean |\n");
    write(specs + QStringLiteral("ANTS-9202-b.md"),
          "# ANTS-9202 \xE2\x80\x94 b\n\n**Status:** accepted.\n\n## 1. Goal\n\nText.\n");
    write(specs + QStringLiteral("ANTS-9203-c.md"),
          "# ANTS-9203 \xE2\x80\x94 c\n\n**Status:** accepted.\n\n## Cold-eyes loop log\n\n");

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("mode")]       = QStringLiteral("gate_drift");
    const QJsonObject out = rc.cmdSpecQuery(req).object();
    const std::string dump = QJsonDocument(out).toJson().toStdString();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << dump;
    auto paths = [&](const char *bucket) {
        QStringList p;
        for (const QJsonValue &v : out.value(QLatin1String(bucket)).toArray())
            p << QFileInfo(v.toObject().value(QStringLiteral("path")).toString()).fileName();
        p.sort();
        return p;
    };
    EXPECT_EQ(paths("undated"), QStringList{QStringLiteral("ANTS-9201-a.md")}) << dump;
    EXPECT_EQ(paths("ungated"),
              (QStringList{QStringLiteral("ANTS-9202-b.md"), QStringLiteral("ANTS-9203-c.md")}))
        << dump;
    EXPECT_EQ(out.value(QStringLiteral("counts")).toObject()
                  .value(QStringLiteral("undated")).toInt(), 1) << dump;
}
