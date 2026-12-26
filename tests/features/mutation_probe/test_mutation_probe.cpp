// ANTS-4398 — mutation_probe. Engine conformance + wiring.
//
// The verb exists because several projects' CLAUDE.md files mandate mutating
// an invariant before believing it is held, and nothing served that loop —
// so every session hand-rolled ~40 lines of bash. One reporting project wrote
// it three times in a single session; this project six times in one evening.

#include "mutationprobe.h"
#include "testrunners.h"   // ANTS-7402 — the shared runner readers

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QString>
#include <csignal>
#include <string>
#include "../../_support/testfiles.h"

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

namespace {
MutationProbe::Mutation mk(const char *l, const char *o, const char *n) {
    MutationProbe::Mutation m;
    m.label   = QString::fromUtf8(l);
    m.oldText = QString::fromUtf8(o);
    m.newText = QString::fromUtf8(n);
    return m;
}
}  // namespace

// INV-1 — the three INERT shapes, which is what the verb is for.
//
// From the outside an inert mutation and a surviving mutant are
// indistinguishable, and the wrong reading is "my test is weak" when the
// truth is "my patch never applied". One session hit three in a row: a
// comment-only edit, a `[... for x in []]` no-op, and a half-applied two-part
// sed. Each initially read as "the suite holds this" and each was false.
TEST(MutationProbe, Inv1InertShapes) {
    const QString src = QStringLiteral("int limit = 3;\nreturn limit;\n");

    // (a) `old` is absent — the commonest, and the dangerous one: the test run
    //     that follows would be against UNMUTATED code, so it passes.
    const auto absent = MutationProbe::applyOne(src, mk("a", "nosuchtext", "x"));
    EXPECT_FALSE(absent.ok);
    EXPECT_EQ(absent.inert, MutationProbe::Inert::OldTextAbsent);
    EXPECT_EQ(absent.occurrences, 0);

    // (b) the replacement is the original — bytes identical.
    const auto same = MutationProbe::applyOne(src, mk("b", "limit", "limit"));
    EXPECT_FALSE(same.ok);
    EXPECT_EQ(same.inert, MutationProbe::Inert::Unchanged);

    // (c) an empty `old` would match at every position and splice `new`
    //     between every character. Refused as its own reason rather than as a
    //     generic bad_args, so one malformed entry cannot lose the batch.
    const auto empty = MutationProbe::applyOne(src, mk("c", "", "x"));
    EXPECT_FALSE(empty.ok);
    EXPECT_EQ(empty.inert, MutationProbe::Inert::OldTextEmpty);

    // Control — a real mutation applies, and reports how many it hit so a
    // caller can see it caught more than expected.
    const auto real = MutationProbe::applyOne(src, mk("d", "limit", "cap"));
    ASSERT_TRUE(real.ok);
    EXPECT_EQ(real.inert, MutationProbe::Inert::No);
    EXPECT_EQ(real.occurrences, 2);
    EXPECT_EQ(real.patched, QStringLiteral("int cap = 3;\nreturn cap;\n"));
}

// INV-2 — counts are parsed from the three runners in use, and an
// unrecognised output leaves them at -1.
//
// -1 is NOT 0, and the difference is load-bearing: a run whose output could
// not be parsed has not told the caller that nothing passed, and reporting 0
// would be a confident wrong answer of exactly the kind this verb prevents.
TEST(MutationProbe, Inv2CountParsing) {
    const auto py = MutationProbe::parseCounts(
        QStringLiteral("=== 3 failed, 5 passed in 1.23s ==="));
    EXPECT_EQ(py.passed, 5);
    EXPECT_EQ(py.failed, 3);

    // pytest names only the non-zero buckets, so an absent half IS zero here.
    const auto pyClean = MutationProbe::parseCounts(
        QStringLiteral("=== 12 passed in 0.4s ==="));
    EXPECT_EQ(pyClean.passed, 12);
    EXPECT_EQ(pyClean.failed, 0);

    const auto ct = MutationProbe::parseCounts(
        QStringLiteral("97% tests passed, 2 tests failed out of 42"));
    EXPECT_EQ(ct.failed, 2);
    EXPECT_EQ(ct.passed, 40);

    const auto gt = MutationProbe::parseCounts(
        QStringLiteral("[  PASSED  ] 5 tests.\n[  FAILED  ] 2 tests"));
    EXPECT_EQ(gt.passed, 5);
    EXPECT_EQ(gt.failed, 2);

    // ANTS-5475 — vitest and jest print a file-count line before the test
    // counts. Reading the first "N passed" took the FILE count on a green run
    // (1) and the test count on a red one (10), so the two could not be
    // compared.
    const auto vitestGreen = MutationProbe::parseCounts(QStringLiteral(
        " Test Files  1 passed (1)\n      Tests  11 passed (11)\n   Duration  1.2s"));
    EXPECT_EQ(vitestGreen.passed, 11);
    EXPECT_EQ(vitestGreen.failed, 0);
    const auto vitestRed = MutationProbe::parseCounts(QStringLiteral(
        " Test Files  1 failed (1)\n      Tests  1 failed | 10 passed (11)"));
    EXPECT_EQ(vitestRed.passed, 10);
    EXPECT_EQ(vitestRed.failed, 1);
    const auto jest = MutationProbe::parseCounts(QStringLiteral(
        "Test Suites: 1 failed, 1 total\nTests:       2 failed, 9 passed, 11 total"));
    EXPECT_EQ(jest.passed, 9);
    EXPECT_EQ(jest.failed, 2);

    const auto unknown = MutationProbe::parseCounts(
        QStringLiteral("Segmentation fault (core dumped)"));
    EXPECT_EQ(unknown.passed, -1)
        << "unparsed output must stay -1 — reporting 0 would claim nothing "
           "passed, which the output does not say";
    EXPECT_EQ(unknown.failed, -1);
}

// INV-3 — the guarantees a shell loop cannot make are actually wired.
TEST(MutationProbe, Inv3GuaranteesWired) {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string mw = ants_test::slurpMainWindow();
    const std::string ci =
        ants_test::slurpClaudeIntegration();

    // Registered, and on the rc delegate — ANTS-2132 dispatches every
    // rc-delegate verb off the GUI thread, so a batch of full test runs
    // (seconds-to-minutes) does not block the window.
    EXPECT_NE(mw.find("registerToolProvider(\"mutation_probe\""),
              std::string::npos);
    // No closing paren: ANTS-5096 names the Bulk lane as a second argument.
    EXPECT_NE(mw.find("rcDelegate(rc, &RemoteControl::cmdMutationProbe"),
              std::string::npos)
        << "a batch of full test runs must not run on the GUI thread";
    EXPECT_NE(ci.find("\"mutation_probe\""), std::string::npos);

    // The restore is verified, not assumed — a leaked mutated file in a repo
    // the session then commits is the dangerous failure.
    EXPECT_NE(rc.find("restored_clean"), std::string::npos);
    // An inert mutation must skip the run entirely rather than run and
    // disclaim: a green result against unmutated code is the false reading.
    EXPECT_NE(rc.find("\"inert\""), std::string::npos);
    EXPECT_NE(rc.find("baseline_not_green"), std::string::npos)
        << "a red baseline makes every result meaningless — a mutant dying "
           "proves nothing when the suite was already failing";

    // test_command is argv, never a shell string, so no argument needs
    // quoting. It still runs whatever program argv[0] names.
    EXPECT_EQ(rc.find("QProcess::startCommand"), std::string::npos)
        << "no shell-string execution on this path";
    EXPECT_NE(rc.find("ARGV ARRAY"), std::string::npos)
        << "the refusal must say so, since a shell string is the natural "
           "thing a caller reaches for";

    // ANTS-4521 — the per-mutation `expect_occurrences` is declared in the
    // schema. The behavioural tests below prove the check; this proves a
    // caller can DISCOVER it, which for an opt-in guard is the whole value.
    EXPECT_NE(ci.find("expect_occurrences"), std::string::npos)
        << "an opt-in guard nobody is told about is not a guard";
}

// ANTS-4401 — `require_green_baseline` must be gated on EVIDENCE of green,
// not on the absence of red.
//
// Hit live on 2026-08-15 proving ANTS-3849's test red: the flag was set, the
// runner's output was in a format parseCounts does not recognise, the reply
// carried baseline_passed:-1 / baseline_failed:-1, and the batch ran anyway.
// The mutant was genuinely killed that time, which is luck rather than
// design — the gate whose whole job is to refuse an unproven baseline had
// stood down in precisely the case where the verb does not know.
TEST(MutationProbe, Ants4401BaselineGateNeedsEvidenceOfGreen) {
    using V = MutationProbe::BaselineVerdict;
    const auto judge = [](bool timedOut, int exit, int passed, int failed) {
        MutationProbe::Counts c;
        c.passed = passed;
        c.failed = failed;
        return MutationProbe::judgeBaseline(timedOut, exit, c);
    };

    // The two states this row was filed for. Both exit 0 and fail nothing,
    // and both used to satisfy the gate.
    EXPECT_EQ(judge(false, 0, -1, -1), V::Unreadable)
        << "an unparsable summary is not a green baseline — -1 was chosen "
           "over 0 precisely because the run did not say nothing passed";
    EXPECT_EQ(judge(false, 0, 0, 0), V::Empty)
        << "a run that executed nothing cannot be green; a gtest binary "
           "under a filter matching no test exits 0";

    // A HALF-parsed run is unreadable too. parseCounts fills the absent half
    // with 0 only when it recognised the format, so a lone -1 reaching here
    // means the format was not recognised at all.
    EXPECT_EQ(judge(false, 0, 5, -1), V::Unreadable);
    EXPECT_EQ(judge(false, 0, -1, 0), V::Unreadable);

    // The pre-existing red arms are unchanged — this widens the gate, it does
    // not move it.
    EXPECT_EQ(judge(true,  0, 10, 0), V::NotGreen) << "timed out";
    EXPECT_EQ(judge(false, 1, 10, 0), V::NotGreen) << "non-zero exit";
    // A non-zero exit wins over the counts, and a non-zero failure count wins
    // over a zero exit: the loudest evidence of red decides either way.
    EXPECT_EQ(judge(false, 1, -1, -1), V::NotGreen);
    EXPECT_EQ(judge(false, 0, 10, 2), V::NotGreen)
        << "a runner that reports failures and exits 0 is still red";

    // And the one state that IS green: it ran, something passed, nothing
    // failed. Without this arm every assertion above is satisfied by a
    // function that returns NotGreen unconditionally.
    EXPECT_EQ(judge(false, 0, 42, 0), V::Green);
    EXPECT_EQ(judge(false, 0, 1, 0), V::Green);
}

// The refusal must reach the wire, and must name which of the two silences it
// hit — the remedies differ (fix the runner's output vs fix the filter).
TEST(MutationProbe, Ants4401RefusalIsWiredAndDistinguishesTheTwoCauses) {
    const std::string rc = ants_test::slurpRemoteControl();
    EXPECT_NE(rc.find("baseline_unreadable"), std::string::npos)
        << "the new refusal code must be emitted by the verb";
    EXPECT_NE(rc.find("baseline_empty"), std::string::npos)
        << "the empty arm has its own code (ANTS-6820)";
    EXPECT_NE(rc.find("could not be parsed for pass/fail counts"),
              std::string::npos)
        << "the unparsable arm must say the counts could not be read";
    EXPECT_NE(rc.find("ran no tests"), std::string::npos)
        << "the empty arm must say nothing executed — pointing a caller at "
           "their runner's output format would be the wrong repair";
}

// ---------------------------------------------------------------------------
// ANTS-4521 — `expect_occurrences`: state how many sites the mutation meant.
//
// The verb refuses an inert mutation, and its reasoning is right: a mutation
// that changed nothing runs a test that passes against unmutated code. A
// mutation that changes MORE than the caller believes has the same shape and
// was not guarded.
//
// A LocalWebServerManager session meant to clear `high_contrast` on ONE
// palette; the literal occurs twice, both were cleared, and the result came
// back occurrences:2 outcome:killed. Nothing wrong followed because it died —
// and the dangerous direction is subtler than survival. With N sites mutated,
// the mutant can be killed by a test covering a site the caller never meant to
// touch while the site they DID mean to probe stays uncovered. The verdict
// reads `killed`, the label says what the caller intended, and the uncovered
// site is invisible. A false GREEN in a verb whose whole purpose is refusing
// false greens. `occurrences` was already reported, so the information existed
// — it just arrived as one integer among ten rather than as a check against
// intent. And the label is what gets quoted in a commit message as evidence.
//
// These drive the live verb rather than the engine, because the whole claim is
// about what the VERB does with the count applyOne already returns: refuse
// before the test runs, and therefore before a verdict exists to be misread.

#include "remotecontrol.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {

// Two sites for one literal — the reporter's shape exactly.
const char *kTwoSiteSource =
    "palette_a = {\n"
    "    'high_contrast': True,\n"
    "}\n"
    "palette_b = {\n"
    "    'high_contrast': True,\n"
    "}\n";

QString seedProject(const QTemporaryDir &tmp) {
    const QString p = QDir(tmp.path()).filePath(QStringLiteral("palettes.py"));
    QFile f(p);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(kTwoSiteSource);
    f.close();
    return p;
}

// `touch <sentinel>` as the test command: it exits 0 (so a run that DOES
// happen reads as `survived`) and leaves a file behind, which is what makes
// "no test was run" provable rather than inferred from a missing field.
QJsonObject probe(const QTemporaryDir &tmp, const QString &sentinel,
                  const QJsonObject &mutation) {
    const QString touch = QStandardPaths::findExecutable(QStringLiteral("touch"));
    EXPECT_FALSE(touch.isEmpty());
    QJsonArray argv; argv.append(touch); argv.append(sentinel);
    QJsonArray muts;  muts.append(mutation);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
    req[QStringLiteral("test_command")] = argv;
    req[QStringLiteral("mutations")]    = muts;
    return rc.cmdMutationProbe(req).object();
}

QJsonObject onlyResult(const QJsonObject &env) {
    const QJsonArray rs = env.value(QStringLiteral("results")).toArray();
    EXPECT_EQ(rs.size(), 1);
    return rs.isEmpty() ? QJsonObject() : rs.at(0).toObject();
}

QJsonObject mutation(int expect) {
    QJsonObject m;
    m[QStringLiteral("label")] = QStringLiteral("clear high_contrast on palette_a");
    m[QStringLiteral("old")]   = QStringLiteral("'high_contrast': True");
    m[QStringLiteral("new")]   = QStringLiteral("'high_contrast': False");
    if (expect > 0) m[QStringLiteral("expect_occurrences")] = expect;
    return m;
}

}  // namespace

// EO-1 — the reported call: one site intended, two found. The mutation is
// refused with its own outcome, both numbers are reported, and NO test ran.
TEST(MutationProbe, Ants4521OccurrenceMismatchRefusesBeforeAnyTestRuns) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString src = seedProject(tmp);
    const QString sentinel = QDir(tmp.path()).filePath(QStringLiteral("ran"));

    const QJsonObject env = probe(tmp, sentinel, mutation(1));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << "one bad mutation must not lose the batch — it is per-mutation, "
           "like inert: " << env.value(QStringLiteral("error")).toString().toStdString();

    const QJsonObject r = onlyResult(env);
    EXPECT_EQ(r.value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("occurrence_mismatch"));
    EXPECT_FALSE(r.value(QStringLiteral("applied")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("occurrences")).toInt(), 2);
    EXPECT_EQ(r.value(QStringLiteral("expected_occurrences")).toInt(), 1);
    EXPECT_FALSE(r.contains(QStringLiteral("exit_code")))
        << "no verdict may exist for a mutation that was refused";

    EXPECT_FALSE(QFileInfo::exists(sentinel))
        << "the refusal must land BEFORE the test runs — that is the point of "
           "refusing rather than warning";

    // The file is untouched, so the batch is safe to re-issue.
    QFile f(src);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), QByteArray(kTwoSiteSource));
    EXPECT_TRUE(env.value(QStringLiteral("restored_clean")).toBool());
}

// An inert mutation runs no test.
TEST(MutationProbe, Inv1InertMutationRunsNoTest) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString src = seedProject(tmp);
    const QString sentinel = QDir(tmp.path()).filePath(QStringLiteral("ran"));

    QJsonObject absent = mutation(0);
    absent[QStringLiteral("old")] = QStringLiteral("no such text in the file");
    const QJsonObject env = probe(tmp, sentinel, absent);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(onlyResult(env).value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("inert"));
    EXPECT_FALSE(QFileInfo::exists(sentinel)) << "an inert mutation ran the test";

    QFile f(src);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), QByteArray(kTwoSiteSource));
}

// EO-2 — an expectation that MATCHES changes nothing: the mutation applies and
// the test runs exactly as it would without the field.
TEST(MutationProbe, Ants4521MatchingExpectationRunsNormally) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QString sentinel = QDir(tmp.path()).filePath(QStringLiteral("ran"));

    const QJsonObject r = onlyResult(probe(tmp, sentinel, mutation(2)));
    EXPECT_TRUE(r.value(QStringLiteral("applied")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("occurrences")).toInt(), 2);
    EXPECT_EQ(r.value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("survived"));   // `touch` exits 0
    EXPECT_TRUE(QFileInfo::exists(sentinel));
}

// EO-3 — ABSENT is byte-identical to today. A multi-site mutation with no
// stated expectation is legitimate ("the constant 3" usually means all of
// them), which is why the field must NOT default to 1.
TEST(MutationProbe, Ants4521AbsentExpectationIsUnchangedBehaviour) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QString sentinel = QDir(tmp.path()).filePath(QStringLiteral("ran"));

    const QJsonObject r = onlyResult(probe(tmp, sentinel, mutation(0)));
    EXPECT_TRUE(r.value(QStringLiteral("applied")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("occurrences")).toInt(), 2);
    EXPECT_FALSE(r.contains(QStringLiteral("expected_occurrences")));
    EXPECT_EQ(r.value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("survived"));
    EXPECT_TRUE(QFileInfo::exists(sentinel));
}

// ---------------------------------------------------------------------------
// ANTS-4736 — the batch must stop before the transport stops waiting.
//
// Observed: a 5-mutation batch returned `transport: timed out`, and the file
// went on being mutated between the caller's NEXT commands — a suite that
// failed one test, then passed that test alone, then passed twice. The probe
// still held the file after it had reported failure to the caller.
//
// This is the leaked mutant `restored_clean` exists to report, reached by the
// one route where the caller cannot receive that field. A session reacting to
// the unexplained red by editing is editing a file it does not control.

// The estimate is the slowest run OBSERVED, never `timeout_sec`. That argument
// is a worst-case cap almost never reached — predicting from it would refuse a
// batch that finishes in a fifth of the budget, which is the common case.
TEST(MutationProbe, Ants4736DeadlineIsMeasuredNotPredicted) {
    using MutationProbe::budgetExhausted;

    // The reporter's own numbers: a 17 s suite, 60 s budget. Runs are taken
    // until one more would not fit — three of them, reply at ~51 s, inside the
    // budget. Predicting from timeout_sec (default 300) would have refused the
    // batch outright at zero runs.
    EXPECT_FALSE(budgetExhausted(17'000, 17'000, 60));
    EXPECT_FALSE(budgetExhausted(34'000, 17'000, 60));
    EXPECT_TRUE(budgetExhausted(51'000, 17'000, 60))
        << "a fourth 17 s run would land at 68 s, past the 60 s budget";

    // Exactly fitting is not exhausted — the run lands ON the boundary, and
    // refusing it would cost a legitimate run on every batch that tiles evenly.
    EXPECT_FALSE(budgetExhausted(40'000, 20'000, 60));
    EXPECT_TRUE(budgetExhausted(40'001, 20'000, 60));

    // Nothing measured yet ⟹ never stop. The gate needs one completed run to
    // estimate from, so the first is always taken and a batch of ONE behaves
    // exactly as it did before this change.
    EXPECT_FALSE(budgetExhausted(999'999, 0, 60));

    // 0 disables it, for a client whose tool timeout is longer.
    EXPECT_FALSE(budgetExhausted(999'999, 999'999, 0));

    // Without this arm every assertion above is satisfied by a function that
    // returns false unconditionally.
    EXPECT_TRUE(budgetExhausted(1'000, 60'000, 60));
}

// ANTS-7432 — mutation_probe's code is the verb and the MutationBatch phases
// above it, in file order, so a scrape for what the verb does reads both.
static std::string mutationProbeCode() {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string helpers = ants_test::regionBetween(
        rc, "struct MutationBatch {", "QJsonDocument RemoteControl::cmdMutationProbe(");
    const std::string verb =
        ants_test::slurpFunctionBody(rc, "QJsonDocument RemoteControl::cmdMutationProbe(");
    return helpers.empty() || verb.empty() ? std::string() : helpers + verb;
}

// The deadline must live in the loop that WRITES, not merely in the schema. A
// budget declared and not spent is the defect wearing a fix's clothes.
TEST(MutationProbe, Ants4736DeadlineIsWiredIntoTheMutationLoop) {
    const std::string body = mutationProbeCode();
    ASSERT_FALSE(body.empty()) << "mutation_probe's code not found";

    EXPECT_NE(body.find("budgetExhausted"), std::string::npos)
        << "the deadline must be consulted inside the loop that mutates";
    EXPECT_NE(body.find("transport_budget_sec"), std::string::npos);

    // A skipped mutation gets its OWN row. Dropping it from `results` would
    // let a caller zipping labels against verdicts mis-pair silently, and a
    // skip must never be readable as evidence about the suite.
    EXPECT_NE(body.find("\"not_run\""), std::string::npos);
    EXPECT_NE(body.find("budget_exhausted"), std::string::npos);

    // Discoverable, or it cannot be raised deliberately.
    const std::string ci = ants_test::slurpClaudeIntegration();
    EXPECT_NE(ci.find("transport_budget_sec"), std::string::npos);
}

// ANTS-5804 — the 60 s default matched the read timeout of a bridge that
// ANTS-5308 retired, and the text told callers to raise a variable nothing
// reads. The default now comes from kDefaultTransportBudgetSec.
TEST(MutationProbe, Ants5804BudgetDefaultIsNotTheRetiredBridgeTimeout) {
    const std::string body = mutationProbeCode();
    ASSERT_FALSE(body.empty()) << "mutation_probe's code not found";
    EXPECT_NE(body.find("kDefaultTransportBudgetSec"), std::string::npos)
        << "the transport_budget_sec default must be the named constant";
    EXPECT_EQ(body.find("ANTS_MCP_READ_TIMEOUT_S"), std::string::npos)
        << "budget_hint must not name the retired bridge variable";

    const std::string ci = ants_test::slurpClaudeIntegration();
    EXPECT_EQ(ci.find("ANTS_MCP_READ_TIMEOUT_S"), std::string::npos)
        << "the schema text must not name the retired bridge variable";
    EXPECT_GT(MutationProbe::kDefaultTransportBudgetSec, 60);
    EXPECT_LE(MutationProbe::kDefaultTransportBudgetSec, 1800)
        << "the default must sit inside the verb's own clamp";
}

// ANTS-4830 — a transport timeout is the client giving up, and its error names
// no path. Two callers read it as a leaked mutant: one hand-repaired a file the
// probe was about to restore, one nearly committed it. Only the description can
// reach the caller then, so it must say the outcome is unknown, name the file
// at risk, and say to re-read rather than repair.
TEST(MutationProbe, Ants4830DescriptionSaysATimeoutIsUnknown) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    const auto start = ci.find("mp[\"name\"] = \"mutation_probe\"");
    ASSERT_NE(start, std::string::npos) << "mutation_probe descriptor not found";
    const auto end = ci.find("mp[\"selection_hint\"]", start);
    ASSERT_NE(end, std::string::npos);
    const std::string text = ci.substr(start, end - start);

    EXPECT_NE(text.find("transport timeout leaves the outcome UNKNOWN"),
              std::string::npos) << "the short description must say it";
    EXPECT_NE(text.find("ANTS-4830"), std::string::npos)
        << "the detail must explain who restores the file";
    EXPECT_NE(text.find("never hand-repair"), std::string::npos);
}

// ANTS-4996 — ctest prints no "tests failed" clause when nothing failed, and
// the parser required it, so a green run read as unknown and
// require_green_baseline refused every green ctest batch (ANTS-5119).
TEST(MutationProbe, Ants4996GreenCtestSummaryParses) {
    const auto green = MutationProbe::parseCounts(
        QStringLiteral("100% tests passed out of 7"));
    EXPECT_EQ(green.passed, 7);
    EXPECT_EQ(green.failed, 0);
    const auto red = MutationProbe::parseCounts(
        QStringLiteral("97% tests passed, 2 tests failed out of 42"));
    EXPECT_EQ(red.passed, 40);
    EXPECT_EQ(red.failed, 2);
}

// ANTS-4852 — a pytest run that collected nothing (exit 4 usage error, exit 5
// no tests) with no counts is a call that never ran, not a red suite. It was
// refused as baseline_not_green, which told the caller to fix a suite that
// had not been measured.
TEST(MutationProbe, Ants4852CollectionFailureIsDidNotRun) {
    using V = MutationProbe::BaselineVerdict;
    const auto judge = [](bool timedOut, int exit, int passed, int failed) {
        MutationProbe::Counts c;
        c.passed = passed;
        c.failed = failed;
        return MutationProbe::judgeBaseline(timedOut, exit, c);
    };
    EXPECT_EQ(judge(false, 4, -1, -1), V::DidNotRun) << "pytest usage error";
    EXPECT_EQ(judge(false, 5, -1, -1), V::DidNotRun) << "pytest collected nothing";
    EXPECT_EQ(judge(false, 4, 3, 1), V::NotGreen)
        << "a runner that printed real counts is judged on them";
    EXPECT_EQ(judge(false, 1, -1, -1), V::NotGreen)
        << "an ordinary non-zero exit stays red (ANTS-4401)";
    EXPECT_EQ(judge(true, 4, -1, -1), V::NotGreen)
        << "a timeout is not a collection failure";

    const std::string rc = ants_test::slurpRemoteControl();
    EXPECT_NE(rc.find("baseline_did_not_run"), std::string::npos)
        << "the verb must emit the new refusal";
}

// ANTS-7181 — the refusal ANTS-4852 added has its row in the error-code
// taxonomy, as its siblings baseline_not_green and baseline_unreadable do.
TEST(MutationProbe, Ants7181DidNotRunIsDocumented) {
    const std::string doc = ants_test::slurpFile(MCP_ERROR_CODES_DOC_PATH);
    ASSERT_FALSE(doc.empty());
    EXPECT_NE(doc.find("| `baseline_did_not_run` |"), std::string::npos)
        << "mcp-error-codes.md has no row for baseline_did_not_run";
}

// RC-33 (audit 2026-09-26) — an edit made to the file WHILE a test runs is not
// overwritten by the restore. `cp` stands in for the person editing: it
// replaces the mutant with bytes that are neither the mutant nor the baseline.
// The edit must survive, the envelope must say so, and the second mutation —
// built from the now-stale baseline — must not be written.
TEST(MutationProbe, ConcurrentEditIsNotClobberedByTheRestore) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString src = seedProject(tmp);
    const QByteArray edited("palette_a = {'edited': 'by someone else'}\n");
    const QString editedPath = QDir(tmp.path()).filePath(QStringLiteral("edited.py"));
    {
        QFile e(editedPath);
        ASSERT_TRUE(e.open(QIODevice::WriteOnly));
        e.write(edited);
    }
    const QString cp = QStandardPaths::findExecutable(QStringLiteral("cp"));
    ASSERT_FALSE(cp.isEmpty());
    QJsonArray argv; argv.append(cp); argv.append(editedPath); argv.append(src);
    QJsonArray muts; muts.append(mutation(0)); muts.append(mutation(0));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
    req[QStringLiteral("test_command")] = argv;
    req[QStringLiteral("mutations")]    = muts;
    const QJsonObject env = rc.cmdMutationProbe(req).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();

    QFile f(src);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), edited) << "the restore overwrote a concurrent edit";
    EXPECT_FALSE(env.value(QStringLiteral("restored_clean")).toBool());
    EXPECT_TRUE(env.value(QStringLiteral("concurrent_edit")).toBool());
    const QJsonArray rs = env.value(QStringLiteral("results")).toArray();
    ASSERT_EQ(rs.size(), 2);
    EXPECT_EQ(rs.at(1).toObject().value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("not_run"));
}

// ANTS-5360 — a mutant that breaks the file's syntax is not a caught bug.
// Pressless saw pytest fail at collection (exit 2, no counts) come back
// `killed`. With no readable counts no test is known to have run, so the
// verdict is `broken`. Readable counts keep `killed`; exit 0 keeps `survived`.
TEST(MutationProbe, Ants5360UnreadableNonZeroExitIsBroken) {
    using V = MutationProbe::MutantVerdict;
    const auto judge = [](int exit, int passed, int failed) {
        MutationProbe::Counts c;
        c.passed = passed;
        c.failed = failed;
        return MutationProbe::judgeMutant(exit, c);
    };
    EXPECT_EQ(judge(2, -1, -1), V::Broken) << "pytest collection error";
    EXPECT_EQ(judge(1, -1, -1), V::Broken) << "any non-zero exit with no counts";
    EXPECT_EQ(judge(1, 4, 1), V::Killed) << "a failing test is a kill";
    EXPECT_EQ(judge(0, 5, 0), V::Survived);
    EXPECT_EQ(judge(0, -1, -1), V::Survived)
        << "exit 0 is unchanged by this fix";
}

// ANTS-6655 — readable counts are not enough: a test must have failed.
// pytest's "5 passed, 1 error in 0.10s" (a collection error in the mutated
// module) exits 1, parses as passed=5 failed=0, and was scored `killed`.
TEST(MutationProbe, Ants6655NoFailedTestIsBroken) {
    using V = MutationProbe::MutantVerdict;
    const auto c = MutationProbe::parseCounts(
        QStringLiteral("5 passed, 1 error in 0.10s\n"));
    ASSERT_EQ(c.passed, 5);
    ASSERT_EQ(c.failed, 0);
    EXPECT_EQ(MutationProbe::judgeMutant(1, c), V::Broken);
}

// ANTS-7402 — pytest, jest and vitest summaries are read by TestRunners, so
// mutation_probe and the test-result verbs count one summary the same way.
// The one difference is ANTS-6655's: a pytest error is no failed test here.
TEST(MutationProbe, Ants7402CountsMatchTestRunners) {
    const char *const same[] = {
        // xpassed is a pass and xfailed a skip, as TestRunners maps them.
        "=== 3 passed, 1 xfailed, 1 xpassed in 0.20s ===\n",
        // A captured log line ahead of the summary is not the count.
        "test_log.py::test_a 7 passed upstream\n"
        "=== 1 failed, 2 passed in 0.10s ===\n",
        "Test Suites: 1 failed, 1 total\n"
        "Tests:       1 failed, 1 todo, 2 passed, 4 total\n",
        " Test Files  1 failed (1)\n"
        "      Tests  1 failed | 2 passed | 1 skipped (4)\n",
    };
    for (const char *s : same) {
        const QString out = QString::fromUtf8(s);
        const auto runner = TestRunners::sniff(out);
        ASSERT_TRUE(runner.has_value()) << s;
        const auto tr = TestRunners::parse(*runner, out);
        const auto mp = MutationProbe::parseCounts(out);
        EXPECT_EQ(mp.passed, tr.passed) << s;
        EXPECT_EQ(mp.failed, tr.failed) << s;
        EXPECT_EQ(mp.skipped, tr.skipped) << s;
    }

    const QString errs = QStringLiteral("1 passed, 2 errors in 0.10s\n");
    const auto tr = TestRunners::parse(TestRunners::Runner::Pytest, errs);
    const auto mp = MutationProbe::parseCounts(errs);
    EXPECT_EQ(tr.failed, 2) << "TestRunners counts an error as a failure";
    EXPECT_EQ(mp.passed, 1);
    EXPECT_EQ(mp.failed, 0) << "ANTS-6655: an error is not a test failing";

    // ANTS-4852 — a run naming no test stays unread, so exit 5 is did-not-run.
    const auto none = MutationProbe::parseCounts(QStringLiteral("no tests ran in 0.01s\n"));
    EXPECT_EQ(none.passed, -1);
    EXPECT_EQ(none.failed, -1);
    EXPECT_EQ(MutationProbe::judgeBaseline(false, 5, none),
              MutationProbe::BaselineVerdict::DidNotRun);
}

// ANTS-6655 — occurrences counts the sites replace() rewrites. QString::count
// counts overlapping matches, so "aa" in "aaa" read 2 sites and patched 1.
TEST(MutationProbe, Ants6655OccurrencesAreNonOverlapping) {
    const auto r = MutationProbe::applyOne(QStringLiteral("aaa"), mk("o", "aa", "b"));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.patched, QStringLiteral("ba"));
    EXPECT_EQ(r.occurrences, 1);
}

TEST(MutationProbe, Ants5360CollectionErrorReportsBrokenEndToEnd) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QString sh = QStandardPaths::findExecutable(QStringLiteral("sh"));
    ASSERT_FALSE(sh.isEmpty());
    QJsonArray argv;
    argv.append(sh);
    argv.append(QStringLiteral("-c"));
    argv.append(QStringLiteral(
        "echo 'ERROR collecting test_palettes.py'; "
        "echo 'SyntaxError: invalid syntax'; exit 2"));
    QJsonArray muts; muts.append(mutation(0));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
    req[QStringLiteral("test_command")] = argv;
    req[QStringLiteral("mutations")]    = muts;
    const QJsonObject env = rc.cmdMutationProbe(req).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    const QJsonArray rs = env.value(QStringLiteral("results")).toArray();
    ASSERT_EQ(rs.size(), 1);
    const QJsonObject r = rs.at(0).toObject();
    EXPECT_EQ(r.value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("broken"));
    EXPECT_EQ(r.value(QStringLiteral("exit_code")).toInt(), 2);
    EXPECT_FALSE(r.value(QStringLiteral("summary")).toString().isEmpty())
        << "a broken mutant must say why it is not a kill";
    EXPECT_TRUE(env.value(QStringLiteral("restored_clean")).toBool());
}

// ANTS-5512 — `build_command`. A compiled suite tests its last build, so without
// a rebuild every mutant "survives" against the old binary.
namespace {

QJsonArray shArgv(const QString &script) {
    const QString sh = QStandardPaths::findExecutable(QStringLiteral("sh"));
    EXPECT_FALSE(sh.isEmpty());
    return QJsonArray{sh, QStringLiteral("-c"), script};
}

// "Building" copies the source to built.py and logs the build. The test reads
// only built.py, as a compiled test reads only its binary.
const char *kCopyBuild = "cp palettes.py built.py; echo build >> builds.log";
const char *kBuiltTest =
    "if grep -q False built.py; then echo '1 failed'; exit 1; fi; echo '1 passed'";

QJsonObject probeBuilt(const QTemporaryDir &tmp, const QJsonValue &build,
                       const QString &test, const QJsonArray &muts,
                       int budgetSec = 60) {
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]    = tmp.path();
    req[QStringLiteral("path")]          = QStringLiteral("palettes.py");
    req[QStringLiteral("build_command")] = build;
    req[QStringLiteral("test_command")]  = shArgv(test);
    req[QStringLiteral("mutations")]     = muts;
    req[QStringLiteral("transport_budget_sec")] = budgetSec;
    return rc.cmdMutationProbe(req).object();
}

QByteArray readProjectFile(const QTemporaryDir &tmp, const char *name) {
    return ants_test::slurpBytes(QDir(tmp.path()).filePath(QString::fromLatin1(name)));
}

}  // namespace

// The mutant is built before its test runs, and the restored source is built
// after the batch, so no mutated binary outlives the probe.
TEST(MutationProbe, Ants5512BuildsEachMutantAndRebuildsTheBaseline) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QJsonObject env = probeBuilt(
        tmp, shArgv(QString::fromLatin1(kCopyBuild)),
        QString::fromLatin1(kBuiltTest), QJsonArray{mutation(0)});
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(onlyResult(env).value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("killed"));
    EXPECT_TRUE(env.value(QStringLiteral("rebuilt_clean")).toBool());
    EXPECT_EQ(readProjectFile(tmp, "built.py"), QByteArray(kTwoSiteSource));
    // One build of the baseline, one of the mutant, one of the restored file.
    EXPECT_EQ(readProjectFile(tmp, "builds.log").count('\n'), 3);
}

// A mutant that does not compile measured nothing, so it is `broken` and its
// test never runs. The build's own words say why.
TEST(MutationProbe, Ants5512MutantThatDoesNotBuildIsBroken) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QJsonObject env = probeBuilt(
        tmp,
        shArgv(QStringLiteral(
            "if grep -q False palettes.py; then echo 'compile error'; exit 7; fi")),
        QStringLiteral("touch test_ran"), QJsonArray{mutation(0)});
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    const QJsonObject r = onlyResult(env);
    EXPECT_EQ(r.value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("broken"));
    EXPECT_EQ(r.value(QStringLiteral("exit_code")).toInt(), 7);
    EXPECT_TRUE(r.value(QStringLiteral("build_output_tail")).toString()
                    .contains(QStringLiteral("compile error")));
    EXPECT_FALSE(QFile::exists(QDir(tmp.path()).filePath(QStringLiteral("test_ran"))));
    EXPECT_TRUE(env.value(QStringLiteral("restored_clean")).toBool());
    EXPECT_TRUE(env.value(QStringLiteral("rebuilt_clean")).toBool());
}

// A baseline that does not build refuses the batch: every mutant would read as
// `broken` for a reason that has nothing to do with it.
TEST(MutationProbe, Ants5512BaselineThatDoesNotBuildRefusesTheBatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QJsonObject env = probeBuilt(
        tmp, shArgv(QStringLiteral("echo 'compile error'; exit 3")),
        QStringLiteral("touch test_ran"), QJsonArray{mutation(0)});
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("code")).toString().toStdString(),
              std::string("baseline_build_failed"));
    EXPECT_EQ(env.value(QStringLiteral("baseline_exit_code")).toInt(), 3);
    EXPECT_TRUE(env.value(QStringLiteral("build_output_tail")).toString()
                    .contains(QStringLiteral("compile error")));
    EXPECT_FALSE(QFile::exists(QDir(tmp.path()).filePath(QStringLiteral("test_ran"))));
    EXPECT_EQ(readProjectFile(tmp, "palettes.py"), QByteArray(kTwoSiteSource));
}

// A shell string read as "no build" would test the stale binary without saying
// so, which is the defect this argument exists to remove.
TEST(MutationProbe, Ants5512ShellStringBuildCommandIsRefused) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QJsonObject env = probeBuilt(
        tmp, QStringLiteral("make"), QStringLiteral("touch test_ran"),
        QJsonArray{mutation(0)});
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("code")).toString().toStdString(),
              std::string("bad_args"));
    EXPECT_FALSE(QFile::exists(QDir(tmp.path()).filePath(QStringLiteral("test_ran"))));
}

// The deadline's estimate covers the build, the slow half of a compiled mutant.
// A budget second lasts 200 ms here. Each build sleeps one: the baseline's and
// the first mutant's use two of the three, and the estimate of one no longer
// fits. Counting only the test would estimate almost nothing, and the second
// mutant would run.
TEST(MutationProbe, Ants5512DeadlineCountsTheBuild) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    RemoteControl::s_probeBudgetSecondMsForTest = 200;
    const auto restore = qScopeGuard(
        [] { RemoteControl::s_probeBudgetSecondMsForTest = 1000; });
    const QJsonObject env = probeBuilt(
        tmp, shArgv(QStringLiteral("sleep 0.2")), QStringLiteral("echo '1 passed'"),
        QJsonArray{mutation(0), mutation(0)}, 3);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    const QJsonArray rs = env.value(QStringLiteral("results")).toArray();
    ASSERT_EQ(rs.size(), 2);
    EXPECT_EQ(rs.at(0).toObject().value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("survived"));
    EXPECT_EQ(rs.at(1).toObject().value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("not_run"));
}

// A file the probe did not restore is not built.
TEST(MutationProbe, Ants5512UnrestoredFileIsNotRebuilt) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    // The test command edits the source under the probe.
    const QJsonObject env = probeBuilt(
        tmp, shArgv(QString::fromLatin1(kCopyBuild)),
        QStringLiteral("echo '# edited by hand' > palettes.py"),
        QJsonArray{mutation(0)});
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_FALSE(env.value(QStringLiteral("restored_clean")).toBool());
    EXPECT_FALSE(env.value(QStringLiteral("rebuilt_clean")).toBool(true));
    // The baseline's build and the mutant's, and no third.
    EXPECT_EQ(readProjectFile(tmp, "builds.log").count('\n'), 2);
}

// ANTS-5096 — the crash-recovery journal. ants-mcpd runs one process per
// session, so a session that ends mid-probe kills it with a mutant on disk.
#include "mutationjournal.h"
#include "processgroup.h"
#include "../../_support/xdg_guard.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QProcess>
#include <unistd.h>

namespace {

void spit(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(bytes);
}

// The pid of a process that has exited, so its journal reads as orphaned.
qint64 deadPid() {
    QProcess p;
    p.start(QStandardPaths::findExecutable(QStringLiteral("true")), {});
    EXPECT_TRUE(p.waitForStarted(5000));
    const qint64 pid = p.processId();
    EXPECT_TRUE(p.waitForFinished(5000));
    return pid;
}

// Rewrite every journal in `dir` as if its writer had died.
void orphanJournals(const QString &dir) {
    const qint64 pid = deadPid();
    for (const QString &n : QDir(dir).entryList({QStringLiteral("*.json")}, QDir::Files)) {
        const QString p = QDir(dir).filePath(n);
        QJsonObject o = QJsonDocument::fromJson(ants_test::slurpBytes(p)).object();
        o[QStringLiteral("pid")] = pid;
        spit(p, QJsonDocument(o).toJson(QJsonDocument::Compact));
    }
}

int journalCount(const QString &dir) {
    return int(QDir(dir).entryList({QStringLiteral("*.json")}, QDir::Files).size());
}

}  // namespace

// A dead writer's journal over a file still holding its mutant: restored, and
// the journal goes. The journal is private, since it copies a source file.
TEST(MutationProbe, Ants5096JournalRestoresALeftoverMutant) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.filePath(QStringLiteral("journal"));
    const QString src = tmp.filePath(QStringLiteral("a.py"));
    spit(src, "mutant\n");
    ASSERT_TRUE(MutationJournal::write(dir, src, "original\n", "mutant\n"));
    ASSERT_EQ(journalCount(dir), 1);
    const QString j = QDir(dir).filePath(
        QDir(dir).entryList({QStringLiteral("*.json")}, QDir::Files).first());
    EXPECT_EQ(QFileInfo(j).permissions() & (QFileDevice::ReadGroup | QFileDevice::ReadOther),
              QFileDevice::Permissions());
    orphanJournals(dir);

    const auto rec = MutationJournal::recover(dir);
    ASSERT_EQ(rec.size(), 1);
    EXPECT_EQ(rec.first().outcome.toStdString(), "restored");
    EXPECT_EQ(ants_test::slurpBytes(src), QByteArray("original\n"));
    EXPECT_EQ(journalCount(dir), 0);
}

// The file changed since the mutant was written: it is someone's edit, so it
// is left alone and reported.
TEST(MutationProbe, Ants5096JournalLeavesAnEditedFile) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.filePath(QStringLiteral("journal"));
    const QString src = tmp.filePath(QStringLiteral("a.py"));
    ASSERT_TRUE(MutationJournal::write(dir, src, "original\n", "mutant\n"));
    spit(src, "edited by hand\n");
    orphanJournals(dir);

    const auto rec = MutationJournal::recover(dir);
    ASSERT_EQ(rec.size(), 1);
    EXPECT_EQ(rec.first().outcome.toStdString(), "left_edited");
    EXPECT_EQ(ants_test::slurpBytes(src), QByteArray("edited by hand\n"));
}

// ANTS-6486 — a file that exists but cannot be opened is not a missing file:
// the journal, the only copy of the original, is kept.
TEST(MutationProbe, Ants6486UnreadableFileKeepsTheJournal) {
    if (::geteuid() == 0)
        GTEST_SKIP() << "root reads a mode-000 file";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.filePath(QStringLiteral("journal"));
    const QString src = tmp.filePath(QStringLiteral("a.py"));
    spit(src, "mutant\n");
    ASSERT_TRUE(MutationJournal::write(dir, src, "original\n", "mutant\n"));
    orphanJournals(dir);
    ASSERT_TRUE(QFile::setPermissions(src, QFileDevice::Permissions()));

    const auto rec = MutationJournal::recover(dir);
    QFile::setPermissions(src, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    ASSERT_EQ(rec.size(), 1);
    EXPECT_EQ(rec.first().outcome.toStdString(), "restore_failed");
    EXPECT_EQ(journalCount(dir), 1) << "the journal was deleted";
}

// A live writer is a probe still running: its mutant is what its tests are
// running against, so recovery must not touch it.
TEST(MutationProbe, Ants5096JournalSkipsALiveWriter) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.filePath(QStringLiteral("journal"));
    const QString src = tmp.filePath(QStringLiteral("a.py"));
    spit(src, "mutant\n");
    ASSERT_TRUE(MutationJournal::write(dir, src, "original\n", "mutant\n"));

    bool held = false;
    auto claim = MutationJournal::claim(dir, src, &held);
    ASSERT_TRUE(claim);
    EXPECT_FALSE(MutationJournal::claim(dir, src, &held));
    EXPECT_TRUE(held);
    EXPECT_TRUE(MutationJournal::recover(dir).isEmpty());
    EXPECT_EQ(ants_test::slurpBytes(src), QByteArray("mutant\n"));
    EXPECT_EQ(journalCount(dir), 1);

    // ANTS-8095 — once unclaimed, this process's own journal is a restore that
    // failed, and is settled.
    claim.reset();
    const auto rec = MutationJournal::recover(dir);
    ASSERT_EQ(rec.size(), 1);
    EXPECT_EQ(rec.first().outcome.toStdString(), "restored");
    EXPECT_EQ(ants_test::slurpBytes(src), QByteArray("original\n"));
}

// ANTS-6975 — a crash mid-write() leaves <sha>.json.tmp behind. Recovery
// deletes one a minute old, keeps a fresh one (a write in progress), and never
// touches a name write() could not have made or a symlink.
TEST(MutationProbe, Ants6975RecoverDeletesOnlyItsOwnStaleTemp) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dir = tmp.filePath(QStringLiteral("journal"));
    const auto journalFor = [&](const char *path) {
        return QDir(dir).filePath(
            QString::fromLatin1(QCryptographicHash::hash(QByteArray(path),
                                                         QCryptographicHash::Sha256)
                                    .toHex()) +
            QStringLiteral(".json"));
    };
    // The name this test builds is the one write() makes.
    ASSERT_TRUE(MutationJournal::write(dir, QStringLiteral("/src/live.py"), "o\n", "m\n"));
    const auto claim = MutationJournal::claim(dir, QStringLiteral("/src/live.py"), nullptr);
    ASSERT_TRUE(claim);
    ASSERT_TRUE(QFileInfo::exists(journalFor("/src/live.py")));

    const QString stale   = journalFor("/src/a.py") + QStringLiteral(".tmp");
    const QString fresh   = journalFor("/src/b.py") + QStringLiteral(".tmp");
    const QString foreign = QDir(dir).filePath(QStringLiteral("notes.json.tmp"));
    const QString link    = journalFor("/src/c.py") + QStringLiteral(".tmp");
    const QDateTime old = QDateTime::currentDateTime().addSecs(-120);
    for (const QString &p : {stale, fresh, foreign}) {
        spit(p, "{\"path\":\"/src/a.py\"");   // torn mid-write
        if (p == fresh) continue;
        QFile f(p);
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        ASSERT_TRUE(f.setFileTime(old, QFileDevice::FileModificationTime));
    }
    ASSERT_TRUE(QFile::link(foreign, link));

    EXPECT_TRUE(MutationJournal::recover(dir).isEmpty());   // the live journal is skipped
    EXPECT_FALSE(QFileInfo::exists(stale)) << "a crash's temp file was left behind";
    EXPECT_TRUE(QFileInfo::exists(fresh)) << "a write in progress lost its temp file";
    EXPECT_TRUE(QFileInfo::exists(foreign)) << "a file write() never makes was deleted";
    EXPECT_TRUE(QFileInfo(link).isSymLink()) << "a symlink was deleted";
    EXPECT_EQ(journalCount(dir), 1);
}

// End to end: a mutant a killed probe left in THIS file is put back before the
// next probe reads its baseline, the reply says so, and a clean run leaves no
// journal behind.
TEST(MutationProbe, Ants5096ProbeRecoversBeforeReadingItsBaseline) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    const QString dir = MutationJournal::defaultDir();
    ASSERT_TRUE(dir.startsWith(tmp.path())) << "journal dir escaped the sandbox: "
                                            << dir.toStdString();

    const QString src = seedProject(tmp);
    const QString canonical = QFileInfo(src).canonicalFilePath();
    const QByteArray original(kTwoSiteSource);
    const QByteArray leftover = original + "# leftover mutant\n";
    spit(src, leftover);
    ASSERT_TRUE(MutationJournal::write(dir, canonical, original, leftover));
    orphanJournals(dir);

    const QJsonObject env = probe(tmp, tmp.filePath(QStringLiteral("ran")), mutation(0));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    const QJsonArray rec = env.value(QStringLiteral("recovered")).toArray();
    ASSERT_EQ(rec.size(), 1) << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(rec.at(0).toObject().value(QStringLiteral("outcome")).toString().toStdString(),
              "restored");
    EXPECT_TRUE(env.value(QStringLiteral("restored_clean")).toBool());
    EXPECT_EQ(ants_test::slurpBytes(src), original) << "the probe restored to the leftover mutant";
    EXPECT_EQ(journalCount(dir), 0) << "a clean run left its journal behind";
}

// No mutant goes on disk without a journal to undo it.
TEST(MutationProbe, Ants5096NoJournalNoMutant) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    // A regular file where the data directory should be: unwritable even as
    // root.
    const QString data = tmp.filePath(QStringLiteral("data"));
    spit(data, "not a directory\n");
    g.setEnv("XDG_DATA_HOME", data.toUtf8());
    ASSERT_TRUE(MutationJournal::defaultDir().startsWith(data));

    const QString src = seedProject(tmp);
    const QString sentinel = QDir(tmp.path()).filePath(QStringLiteral("ran"));
    const QJsonObject env = probe(tmp, sentinel, mutation(0));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(onlyResult(env).value(QStringLiteral("outcome")).toString().toStdString(),
              std::string("write_failed"));
    EXPECT_FALSE(QFileInfo::exists(sentinel)) << "a test ran against no mutant";
    EXPECT_EQ(ants_test::slurpBytes(src), QByteArray(kTwoSiteSource));
}

// ANTS-6210 — ctest with a filter that selects nothing is an empty run, not an
// unreadable one, and the refusal shows the command holding the filter.
TEST(MutationProbe, Ants6210EmptyCtestFilterIsAnEmptyRun) {
    const auto c = MutationProbe::parseCounts(QStringLiteral(
        "Test project /tmp/build\nNo tests were found!!!\n"));
    EXPECT_EQ(c.passed, 0);
    EXPECT_EQ(c.failed, 0);
    EXPECT_EQ(MutationProbe::judgeBaseline(false, 0, c), MutationProbe::BaselineVerdict::Empty);
    EXPECT_NE(ants_test::slurpRemoteControl().find("baseline_command"), std::string::npos);
}

// ANTS-4974 — a killed mutant says what killed it, and which tests failed.
// Each fixture is real runner output captured 2026-11-03, trimmed to the lines
// the reader uses: pytest 9.1, the vendored googletest, and ctest wrapping both.
namespace {

const char *kPytestAssertion =
    "test_assert.py .F                                                        [100%]\n"
    "\n"
    "=================================== FAILURES ===================================\n"
    "____________________________________ test_a ____________________________________\n"
    "\n"
    ">   def test_a(): assert f(1) == 3\n"
    "E   assert 2 == 3\n"
    "E    +  where 2 = f(1)\n"
    "\n"
    "test_assert.py:2: AssertionError\n"
    "=========================== short test summary info ============================\n"
    "FAILED test_assert.py::test_a - assert 2 == 3\n"
    "1 failed, 1 passed in 0.05s\n";

// The mutant deleted the line defining `y`: every failure is a NameError.
const char *kPytestNameError =
    "=================================== FAILURES ===================================\n"
    "____________________________________ test_a ____________________________________\n"
    ">       return y + 1\n"
    "E       NameError: name 'y' is not defined\n"
    "\n"
    "mod_err.py:2: NameError\n"
    "____________________________________ test_b ____________________________________\n"
    ">       return y + 1\n"
    "E       NameError: name 'y' is not defined\n"
    "\n"
    "mod_err.py:2: NameError\n"
    "=========================== short test summary info ============================\n"
    "FAILED test_err.py::test_a - NameError: name 'y' is not defined\n"
    "FAILED test_err.py::test_b - NameError: name 'y' is not defined\n"
    "2 failed, 1 passed in 0.05s\n";

const char *kGtestAssertionAndThrow =
    "[ RUN      ] S.Pass\n"
    "[       OK ] S.Pass (0 ms)\n"
    "[ RUN      ] S.Assert\n"
    "/mnt/Games/tmp/ants4974/gt/t.cpp:5: Failure\n"
    "Expected equality of these values:\n"
    "  2\n"
    "  3\n"
    "\n"
    "[  FAILED  ] S.Assert (0 ms)\n"
    "[ RUN      ] S.Throws\n"
    "unknown file: Failure\n"
    "C++ exception with description \"boom\" thrown in the test body.\n"
    "\n"
    "[  FAILED  ] S.Throws (0 ms)\n"
    "[ RUN      ] S.Later\n"
    "[       OK ] S.Later (0 ms)\n"
    "[----------] 3 tests from S (0 ms total)\n"
    "\n"
    "[==========] 3 tests from 1 test suite ran. (0 ms total)\n"
    "[  PASSED  ] 1 test.\n"
    "[  FAILED  ] 2 tests, listed below:\n"
    "[  FAILED  ] S.Assert\n"
    "[  FAILED  ] S.Throws\n"
    "\n"
    " 2 FAILED TESTS\n";

// Without --output-on-failure: only status lines, so "(Failed)" names no
// cause while the segfault does.
const char *kCtestBare =
    "1/3 Test #1: unit_t ...........................***Failed    0.00 sec\n"
    "2/3 Test #2: unit_crash .......................***Exception: SegFault  0.24 sec\n"
    "3/3 Test #3: ok ...............................   Passed    0.00 sec\n"
    "\n"
    "33% tests passed, 2 tests failed out of 3\n";

// With --output-on-failure: the wrapped pytest run's own output is readable.
const char *kCtestWrappedPytest =
    "1/2 Test #1: py_err ...........................***Failed    0.50 sec\n"
    "E       NameError: name 'y' is not defined\n"
    "FAILED test_err.py::test_a - NameError: name 'y' is not defined\n"
    "2 failed, 1 passed in 0.05s\n"
    "\n"
    "2/2 Test #2: ok ...............................   Passed    0.00 sec\n"
    "\n"
    "50% tests passed, 1 tests failed out of 2\n";

MutationProbe::KillReport kill(const char *out) {
    return MutationProbe::readKill(QString::fromUtf8(out));
}

}  // namespace

TEST(MutationProbe, Ants4974KilledByNamesTheCause) {
    const auto a = kill(kPytestAssertion);
    EXPECT_EQ(MutationProbe::killedBy(a).toStdString(), "assertion");
    EXPECT_EQ(a.failedTests, QStringList{QStringLiteral("test_assert.py::test_a")});

    const auto e = kill(kPytestNameError);
    EXPECT_EQ(MutationProbe::killedBy(e).toStdString(), "error");
    EXPECT_EQ(e.failedTests, (QStringList{QStringLiteral("test_err.py::test_a"),
                                          QStringLiteral("test_err.py::test_b")}));

    const auto g = kill(kGtestAssertionAndThrow);
    EXPECT_EQ(MutationProbe::killedBy(g).toStdString(), "mixed");
    EXPECT_EQ(g.failedTests,
              (QStringList{QStringLiteral("S.Assert"), QStringLiteral("S.Throws")}))
        << "the closing list must not add names twice, nor '2' as a name";
    EXPECT_EQ(g.assertion, 1);
    EXPECT_EQ(g.error, 1);

    const auto c = kill(kCtestBare);
    EXPECT_EQ(MutationProbe::killedBy(c).toStdString(), "mixed");
    EXPECT_EQ(c.unknown, 1) << "a bare (Failed) names no cause";
    EXPECT_EQ(c.error, 1) << "a segfault is a crash";

    const auto w = kill(kCtestWrappedPytest);
    EXPECT_EQ(MutationProbe::killedBy(w).toStdString(), "error");
    EXPECT_EQ(w.failedTests, QStringList{QStringLiteral("py_err")});

    EXPECT_EQ(MutationProbe::killedBy(kill("")).toStdString(), "unknown");
}

// ANTS-7043 — a test whose program is missing never ran its checks.
TEST(MutationProbe, Ants7043CtestNotRunIsAnError) {
    const auto n = kill(
        "Test project /p/build\n"
        "    Start 1: gone\n"
        "Could not find executable /p/build/gone\n"
        "Unable to find executable: /p/build/gone\n"
        "1/1 Test #1: gone .............................***Not Run   0.00 sec\n"
        "\n"
        "0% tests passed, 1 tests failed out of 1\n"
        "\n"
        "The following tests FAILED:\n"
        "\t  1 - gone (Not Run)\n"
        "Errors while running CTest\n");
    EXPECT_EQ(n.failedTests, QStringList{QStringLiteral("gone")});
    EXPECT_EQ(MutationProbe::killedBy(n).toStdString(), "error");
    // A disabled test is not a failure, so it names no cause.
    EXPECT_EQ(MutationProbe::classifyFailure(QStringLiteral(
                  "1/1 Test #1: off ....***Not Run (Disabled)   0.00 sec")),
              MutationProbe::FailureKind::Unknown);
}

// pytest's other failure shapes, from the same capture.
TEST(MutationProbe, Ants4974PythonMessageShapes) {
    using K = MutationProbe::FailureKind;
    const auto k = [](const char *s) { return MutationProbe::classifyFailure(QString::fromUtf8(s)); };
    EXPECT_EQ(k("FAILED t.py::test_raises - Failed: DID NOT RAISE ValueError"), K::Assertion);
    EXPECT_EQ(k("FAILED t.py::test_fail - Failed: explicit"), K::Assertion);
    EXPECT_EQ(k("FAILED t.py::T::test_eq - AssertionError: 2 != 3"), K::Assertion);
    EXPECT_EQ(k("FAILED t.py::test_key - KeyError: 'k'"), K::Error);
    EXPECT_EQ(k("ERROR t.py::test_fixture - RuntimeError: fixture boom"), K::Error);
    EXPECT_EQ(k("FAILED t.py::test_slow - Failed: Timeout >1.0s"), K::Error);
    // A long id drops the summary message; the section's E line still says.
    EXPECT_EQ(k("E   AssertionError: assert 'a_very_long_' == 'x'"), K::Assertion);
    // A captured log line shaped like a summary line is not one.
    EXPECT_EQ(k("ERROR db - connection refused\nE   assert 1 == 2"), K::Assertion);
    EXPECT_EQ(k("something unrelated"), K::Unknown);
}

TEST(MutationProbe, Ants4974KilledResultCarriesTheCauseEndToEnd) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    QJsonArray muts; muts.append(mutation(0));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
    req[QStringLiteral("test_command")] = shArgv(QStringLiteral(
        "echo 'FAILED test_p.py::test_a - NameError: name y is not defined'; "
        "echo '1 failed, 3 passed in 0.10s'; exit 1"));
    req[QStringLiteral("mutations")]    = muts;
    const QJsonObject env = rc.cmdMutationProbe(req).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    const QJsonObject r = env.value(QStringLiteral("results")).toArray().at(0).toObject();
    EXPECT_EQ(r.value(QStringLiteral("outcome")).toString().toStdString(), "killed");
    EXPECT_EQ(r.value(QStringLiteral("killed_by")).toString().toStdString(), "error");
    EXPECT_EQ(r.value(QStringLiteral("failed_tests")).toArray(),
              QJsonArray{QStringLiteral("test_p.py::test_a")});
    EXPECT_EQ(r.value(QStringLiteral("killed_by_counts")).toObject()
                  .value(QStringLiteral("error")).toInt(), 1);
    EXPECT_TRUE(r.value(QStringLiteral("summary")).toString().contains(QLatin1String("not valid code")))
        << QJsonDocument(r).toJson().toStdString();
}

// ANTS-4975 — a mutation may name its own file. A fix spanning two files is
// probed in one batch, and each file is restored to its own baseline.
namespace {

const char *kTwinSource = "limit = 3\n";

QJsonObject twoFileProbe(const QTemporaryDir &tmp, const QJsonArray &muts) {
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
    req[QStringLiteral("test_command")] = shArgv(QStringLiteral(
        "if grep -q False palettes.py || grep -q 'limit = 4' twin.py; "
        "then echo '1 failed, 1 passed in 0.01s'; exit 1; fi; "
        "echo '2 passed in 0.01s'"));
    req[QStringLiteral("mutations")]    = muts;
    return rc.cmdMutationProbe(req).object();
}

QJsonObject twinMutation(const QString &path) {
    QJsonObject m;
    m[QStringLiteral("label")] = QStringLiteral("raise the twin's limit");
    m[QStringLiteral("old")]   = QStringLiteral("limit = 3");
    m[QStringLiteral("new")]   = QStringLiteral("limit = 4");
    m[QStringLiteral("path")]  = path;
    return m;
}

void seedTwin(const QTemporaryDir &tmp) {
    QFile f(QDir(tmp.path()).filePath(QStringLiteral("twin.py")));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(kTwinSource);
}

}  // namespace

TEST(MutationProbe, Ants4975OneBatchProbesTwoFiles) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    seedTwin(tmp);
    const QJsonObject env = twoFileProbe(
        tmp, QJsonArray{mutation(0), twinMutation(QStringLiteral("twin.py"))});
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    const QJsonArray rs = env.value(QStringLiteral("results")).toArray();
    ASSERT_EQ(rs.size(), 2);
    EXPECT_EQ(rs.at(0).toObject().value(QStringLiteral("path")).toString().toStdString(),
              "palettes.py");
    EXPECT_EQ(rs.at(1).toObject().value(QStringLiteral("path")).toString().toStdString(),
              "twin.py");
    for (const auto &v : rs)
        EXPECT_EQ(v.toObject().value(QStringLiteral("outcome")).toString().toStdString(),
                  "killed")
            << "each mutant must reach the test with its own file changed";
    EXPECT_EQ(env.value(QStringLiteral("paths")).toArray().size(), 2);
    EXPECT_TRUE(env.value(QStringLiteral("restored_clean")).toBool());
    EXPECT_EQ(readProjectFile(tmp, "palettes.py"), QByteArray(kTwoSiteSource));
    EXPECT_EQ(readProjectFile(tmp, "twin.py"), QByteArray(kTwinSource));
}

// A bad path anywhere refuses the batch before any file is written.
TEST(MutationProbe, Ants4975BadMutationPathRefusesTheBatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const auto code = [&](const QJsonValue &path) {
        QJsonObject bad = twinMutation(QString());
        bad[QStringLiteral("path")] = path;
        const QJsonObject env = twoFileProbe(tmp, QJsonArray{mutation(0), bad});
        EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
        EXPECT_FALSE(env.contains(QStringLiteral("results")));
        return env.value(QStringLiteral("code")).toString().toStdString();
    };
    EXPECT_EQ(code(QStringLiteral("missing.py")), "not_found");
    EXPECT_EQ(code(QStringLiteral("")), "bad_args");
    EXPECT_EQ(code(7), "bad_args");
    // A real file outside the root: without the escape check it would be read
    // and probed, not refused as missing.
    QTemporaryDir outside;
    ASSERT_TRUE(outside.isValid());
    seedTwin(outside);
    const QString escaping = QDir(tmp.path()).relativeFilePath(
        QDir(outside.path()).filePath(QStringLiteral("twin.py")));
    ASSERT_TRUE(escaping.startsWith(QStringLiteral("../"))) << escaping.toStdString();
    EXPECT_EQ(code(escaping), "bad_path") << "an escaping path refuses";
    EXPECT_EQ(readProjectFile(outside, "twin.py"), QByteArray(kTwinSource));
    EXPECT_EQ(readProjectFile(tmp, "palettes.py"), QByteArray(kTwoSiteSource))
        << "the default-path mutation ran although the batch was refused";
}

// ANTS-4950 — Catch2 v3's console summary. The green and empty shapes are
// the strings Catch2's own tests assert (tests/CMakeLists.txt, v3.8.1); the
// table rows are its SelfTest baselines (console.std / console.swa4).
TEST(MutationProbe, Ants4950Catch2SummaryParses) {
    const auto parse = [](const char *s) {
        return MutationProbe::parseCounts(QString::fromUtf8(s));
    };
    auto c = parse("Randomness seeded to: 1\n"
                   "==================================================\n"
                   "All tests passed (5 assertions in 1 test case)\n");
    EXPECT_EQ(c.passed, 1);
    EXPECT_EQ(c.failed, 0);
    EXPECT_EQ(MutationProbe::judgeBaseline(false, 0, c),
              MutationProbe::BaselineVerdict::Green)
        << "a green Catch2 run must satisfy require_green_baseline";
    c = parse("All tests passed (1 assertion in 1 test case)\n");
    EXPECT_EQ(c.passed, 1) << "the singular forms";

    c = parse("===============================================================================\n"
              "test cases:  419 |  327 passed |  71 failed | 7 skipped | 14 failed as expected\n"
              "assertions: 2252 | 2087 passed | 130 failed | 35 failed as expected\n");
    EXPECT_EQ(c.failed, 71) << "\"failed as expected\" is not a failure";
    EXPECT_EQ(c.passed, 341) << "327 passed + 14 failed as expected, skipped left out";
    c = parse("test cases:  33 | 27 passed | 3 failed | 3 failed as expected\n"
              "assertions: 102 | 94 passed | 4 failed | 4 failed as expected\n");
    EXPECT_EQ(c.failed, 3) << "the test-case row, not the assertion row";
    EXPECT_EQ(c.passed, 30);

    c = parse("Filters: \"zzz\"\nNo test cases matched '\"zzz\"'\n"
              "===============================================================================\n"
              "No tests ran\n");
    EXPECT_EQ(c.passed, 0);
    EXPECT_EQ(c.failed, 0);
    EXPECT_EQ(MutationProbe::judgeBaseline(false, 0, c),
              MutationProbe::BaselineVerdict::Empty);
}

// ANTS-6359 / ANTS-4835 — `allow_exit_code_baseline`. A suite whose only signal
// is its exit code (a bash script, a bare binary) prints no summary this verb
// reads, so `require_green_baseline` refused it as `baseline_unreadable`. The
// opt-in lets that one verdict pass on exit 0 and says so in the reply; every
// other refusal, and the default, are unchanged.
namespace {

QJsonObject probeBaseline(const QTemporaryDir &tmp, const QString &test,
                          const QJsonValue &allowExitCode) {
    QJsonArray muts;
    muts.append(mutation(0));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
    req[QStringLiteral("test_command")] = shArgv(test);
    req[QStringLiteral("mutations")]    = muts;
    req[QStringLiteral("require_green_baseline")] = true;
    if (!allowExitCode.isUndefined())
        req[QStringLiteral("allow_exit_code_baseline")] = allowExitCode;
    return rc.cmdMutationProbe(req).object();
}

std::string codeOf(const QJsonObject &env) {
    return env.value(QStringLiteral("code")).toString().toStdString();
}

}  // namespace

TEST(MutationProbe, Ants6359ExitCodeBaselineIsOptIn) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QString unreadableGreen = QStringLiteral("echo all good; exit 0");

    // Default: still refused.
    EXPECT_EQ(codeOf(probeBaseline(tmp, unreadableGreen,
                                   QJsonValue(QJsonValue::Undefined))),
              "baseline_unreadable");

    // Opted in: the batch runs, and the reply names the weaker evidence.
    const QJsonObject env = probeBaseline(tmp, unreadableGreen, true);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("baseline_gate")).toString().toStdString(),
              "exit_code_only");
    EXPECT_EQ(env.value(QStringLiteral("baseline_exit_code")).toInt(-1), 0);
    EXPECT_TRUE(env.value(QStringLiteral("restored_clean")).toBool());
}

TEST(MutationProbe, Ants6359ExitCodeOptInRescuesOnlyUnreadable) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    EXPECT_EQ(codeOf(probeBaseline(tmp, QStringLiteral("echo broken; exit 1"), true)),
              "baseline_not_green") << "a red exit is never rescued";
    EXPECT_EQ(codeOf(probeBaseline(tmp, QStringLiteral("echo '0 passed'; exit 0"), true)),
              "baseline_empty") << "a parsed run of nothing is not unreadable";

    const QJsonObject green =
        probeBaseline(tmp, QStringLiteral("echo '1 passed'; exit 0"), true);
    ASSERT_TRUE(green.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(green.contains(QStringLiteral("baseline_gate")))
        << "readable counts need no downgrade";
}

TEST(MutationProbe, Ants6359MalformedOrOrphanedFlagRefuses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    EXPECT_EQ(codeOf(probeBaseline(tmp, QStringLiteral("exit 0"),
                                   QStringLiteral("yes"))),
              "bad_args") << "a non-boolean must not read as false";

    // Without require_green_baseline the flag would do nothing; say so.
    QJsonArray muts;
    muts.append(mutation(0));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
    req[QStringLiteral("test_command")] = shArgv(QStringLiteral("exit 0"));
    req[QStringLiteral("mutations")]    = muts;
    req[QStringLiteral("allow_exit_code_baseline")] = true;
    EXPECT_EQ(codeOf(rc.cmdMutationProbe(req).object()), "bad_args");
}

// ANTS-6820 — a baseline that parsed and ran nothing refused under the same
// code as one whose output could not be read, so a caller dispatching on
// `code` could not tell "fix the filter" from "fix the runner's output".
TEST(MutationProbe, Ants6820EmptyBaselineHasItsOwnCode) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QJsonValue noOptIn(QJsonValue::Undefined);

    const QJsonObject empty =
        probeBaseline(tmp, QStringLiteral("echo '0 passed'; exit 0"), noOptIn);
    EXPECT_EQ(codeOf(empty), "baseline_empty")
        << QJsonDocument(empty).toJson().toStdString();
    EXPECT_EQ(empty.value(QStringLiteral("baseline_passed")).toInt(-1), 0);
    EXPECT_EQ(empty.value(QStringLiteral("baseline_failed")).toInt(-1), 0);
    EXPECT_TRUE(empty.value(QStringLiteral("error")).toString()
                    .contains(QLatin1String("test_command")))
        << "the refusal must point at the filter in test_command";

    const QJsonObject unreadable =
        probeBaseline(tmp, QStringLiteral("echo all good; exit 0"), noOptIn);
    EXPECT_EQ(codeOf(unreadable), "baseline_unreadable")
        << "output that does not parse keeps its code";
    EXPECT_EQ(unreadable.value(QStringLiteral("baseline_passed")).toInt(0), -1);
}

// ANTS-4768 — a baseline whose only tests were SKIPPED executed nothing. pytest
// prints "1 skipped in 0.01s", which named neither passed nor failed, so it
// parsed as unreadable and allow_exit_code_baseline let it through. Reading
// the skips makes it 0/0, which no opt-in rescues.
TEST(MutationProbe, Ants4768SkipsAreReadFromEachRunner) {
    using MutationProbe::parseCounts;
    const auto py = parseCounts(QStringLiteral(
        "============ 1 skipped in 0.01s ============\n"));
    EXPECT_EQ(py.passed, 0) << "pytest skipped-only";
    EXPECT_EQ(py.failed, 0);
    EXPECT_EQ(py.skipped, 1);
    EXPECT_EQ(MutationProbe::judgeBaseline(false, 0, py),
              MutationProbe::BaselineVerdict::Empty);

    const auto pyMixed = parseCounts(QStringLiteral("5 passed, 2 skipped in 0.3s"));
    EXPECT_EQ(pyMixed.passed, 5);
    EXPECT_EQ(pyMixed.skipped, 2);

    const auto gt = parseCounts(QStringLiteral(
        "[==========] 1 test from 1 test suite ran. (0 ms total)\n"
        "[  PASSED  ] 0 tests.\n"
        "[  SKIPPED ] 1 test, listed below:\n"));
    EXPECT_EQ(gt.passed, 0) << "gtest skipped-only";
    EXPECT_EQ(gt.skipped, 1);

    const auto jest = parseCounts(QStringLiteral(
        "Test Suites: 1 skipped, 0 of 1 total\n"
        "Tests:       3 skipped, 3 total\n"));
    EXPECT_EQ(jest.passed, 0) << "jest skipped-only";
    EXPECT_EQ(jest.failed, 0);
    EXPECT_EQ(jest.skipped, 3);

    EXPECT_EQ(parseCounts(QStringLiteral("we skipped 3 steps\n")).passed, -1)
        << "a stray \"skipped\" outside a pytest summary line is not a count";
}

TEST(MutationProbe, Ants4768SkippedOnlyBaselineRefusesEvenWithExitCodeOptIn) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QString skippedOnly =
        QStringLiteral("echo '=== 1 skipped in 0.01s ==='; exit 0");
    for (const QJsonValue &optIn : {QJsonValue(QJsonValue::Undefined), QJsonValue(true)}) {
        const QJsonObject env = probeBaseline(tmp, skippedOnly, optIn);
        EXPECT_EQ(codeOf(env), "baseline_empty")
            << QJsonDocument(env).toJson().toStdString();
        EXPECT_EQ(env.value(QStringLiteral("baseline_skipped")).toInt(), 1);
        EXPECT_TRUE(env.value(QStringLiteral("error")).toString()
                        .contains(QLatin1String("skipped")))
            << "the refusal must name the skips";
    }
}

// ANTS-4768 — `env` is merged over the inherited environment for every
// command the probe runs.
TEST(MutationProbe, Ants4768EnvReachesTheTestCommand) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    const QString needsVar = QStringLiteral(
        "if [ \"$ANTS4768_ARCHIVE\" = here ] && [ -n \"$PATH\" ]; "
        "then echo '1 passed'; else echo '1 failed'; exit 1; fi");
    QJsonArray muts;
    muts.append(mutation(0));
    const auto probe = [&](const QJsonValue &envArg) {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")]   = tmp.path();
        req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
        req[QStringLiteral("test_command")] = shArgv(needsVar);
        req[QStringLiteral("mutations")]    = muts;
        req[QStringLiteral("require_green_baseline")] = true;
        if (!envArg.isUndefined()) req[QStringLiteral("env")] = envArg;
        return rc.cmdMutationProbe(req).object();
    };
    EXPECT_EQ(codeOf(probe(QJsonValue(QJsonValue::Undefined))), "baseline_not_green");
    const QJsonObject ok =
        probe(QJsonObject{{QStringLiteral("ANTS4768_ARCHIVE"), QStringLiteral("here")}});
    EXPECT_TRUE(ok.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(ok).toJson().toStdString();
    EXPECT_TRUE(ok.value(QStringLiteral("restored_clean")).toBool());
}

TEST(MutationProbe, Ants4768MalformedEnvRefuses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    seedProject(tmp);
    QJsonArray muts;
    muts.append(mutation(0));
    const QList<QJsonValue> bad{
        QJsonValue(QStringLiteral("A=b")),
        QJsonObject{{QStringLiteral("A"), 1}},
        QJsonObject{{QStringLiteral(""), QStringLiteral("x")}},
        QJsonObject{{QStringLiteral("A=B"), QStringLiteral("x")}},
    };
    for (const QJsonValue &v : bad) {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")]   = tmp.path();
        req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
        req[QStringLiteral("test_command")] = shArgv(QStringLiteral("echo '1 passed'"));
        req[QStringLiteral("mutations")]    = muts;
        req[QStringLiteral("env")]          = v;
        EXPECT_EQ(codeOf(rc.cmdMutationProbe(req).object()), "bad_args")
            << QJsonDocument(QJsonArray{v}).toJson().toStdString();
    }
}

// INV-9 (ANTS-6497) — each run's output is read while the child runs, so
// QProcess never holds more than one read of it.
TEST(MutationProbe, Ants6497OutputIsDrainedWhileTheChildRuns) {
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(),
        "MutationBatch::RunOut MutationBatch::runCommand(");
    ASSERT_FALSE(body.empty()) << "MutationBatch::runCommand not found";
    EXPECT_NE(body.find("ProcessDrain::run("), std::string::npos)
        << "runCommand does not drain the child's output as it runs";
    EXPECT_EQ(body.find("readAllStandardOutput()"), std::string::npos)
        << "runCommand still reads the whole output after the child exits";
}

// ANTS-6642 — a target that is not a regular file refuses bad_path before it
// is opened: opening a FIFO blocks the MCP worker until a writer appears. The
// call runs in a child, so pre-fix code fails at the deadline.
#include "../../_support/bounded_child.h"
#include <sys/stat.h>

TEST(MutationProbe, Ants6642FifoTargetRefusesWithoutOpening) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString fifo = QDir(tmp.path()).filePath(QStringLiteral("pipe.py"));
    ASSERT_EQ(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
    QJsonArray muts;
    muts.append(mutation(0));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("pipe.py");
    req[QStringLiteral("test_command")] = shArgv(QStringLiteral("echo '1 passed'"));
    req[QStringLiteral("mutations")]    = muts;
    const int code = ants_test::runInChildWithin(10000, [&] {
        return codeOf(rc.cmdMutationProbe(req).object()) == "bad_path" ? 0 : 1;
    });
    EXPECT_EQ(code, 0) << "-1: mutation_probe blocked opening a FIFO; "
                          "1: it did not refuse bad_path";
}

namespace {

// A probe of palettes.py whose test command is `sh -c script`, sandboxed by
// the caller's XDG_DATA_HOME.
QJsonObject shProbe(const QTemporaryDir &tmp, const QString &script,
                    const QJsonObject &extra = {}) {
    RemoteControl rc(nullptr);
    QJsonObject req = extra;
    req[QStringLiteral("caller_cwd")]   = tmp.path();
    req[QStringLiteral("path")]         = QStringLiteral("palettes.py");
    req[QStringLiteral("test_command")] = shArgv(script);
    req[QStringLiteral("mutations")]    = QJsonArray{mutation(0)};
    return rc.cmdMutationProbe(req).object();
}

}  // namespace

// ANTS-8095 — a journal another process wrote and still holds, or one whose
// restore fails, stops the probe before it writes anything.
TEST(MutationProbe, Ants8095LeftoverJournalRefusesTheProbe) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    const QString dir = MutationJournal::defaultDir();
    const QString src = seedProject(tmp);
    const QString canonical = QFileInfo(src).canonicalFilePath();
    const QByteArray mutant("mutant\n");
    spit(src, mutant);
    ASSERT_TRUE(MutationJournal::write(dir, canonical, kTwoSiteSource, mutant));
    QProcess child;
    child.start(QStandardPaths::findExecutable(QStringLiteral("sleep")),
                {QStringLiteral("60")});
    ASSERT_TRUE(child.waitForStarted());
    const QString j = QDir(dir).filePath(
        QDir(dir).entryList({QStringLiteral("*.json")}, QDir::Files).first());
    QJsonObject o = QJsonDocument::fromJson(ants_test::slurpBytes(j)).object();
    o[QStringLiteral("pid")] = child.processId();
    const QByteArray held = QJsonDocument(o).toJson(QJsonDocument::Compact);
    spit(j, held);

    const QJsonObject env = shProbe(tmp, QStringLiteral("true"));
    child.kill();
    child.waitForFinished();
    EXPECT_EQ(codeOf(env).rfind("file_busy", 0), 0u)
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(ants_test::slurpBytes(src), mutant);
    EXPECT_EQ(ants_test::slurpBytes(j), held);
}

// ANTS-8095 — an edit saved while the baseline ran survives.
TEST(MutationProbe, Ants8095EditAfterBaselineIsNotWrittenOver) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    const QString src = seedProject(tmp);
    const QJsonObject env = shProbe(
        tmp, QStringLiteral("echo '# edit' >> palettes.py"),
        {{QStringLiteral("require_green_baseline"), true},
         {QStringLiteral("allow_exit_code_baseline"), true}});
    EXPECT_TRUE(env.value(QStringLiteral("concurrent_edit")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(ants_test::slurpBytes(src), QByteArray(kTwoSiteSource) + "# edit\n");
}

// ANTS-8095 — cached bytecode of the target does not outlive a write.
TEST(MutationProbe, Ants8095PythonBytecodeIsDropped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    seedProject(tmp);
    ASSERT_TRUE(QDir(tmp.path()).mkdir(QStringLiteral("__pycache__")));
    const QString own = tmp.filePath(QStringLiteral("__pycache__/palettes.cpython-313.pyc"));
    const QString other = tmp.filePath(QStringLiteral("__pycache__/other.cpython-313.pyc"));
    spit(own, "x");
    spit(other, "x");
    const QJsonObject env = shProbe(tmp, QStringLiteral("true"));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_FALSE(QFileInfo::exists(own));
    EXPECT_TRUE(QFileInfo::exists(other));
}

// ANTS-8095 — a timeout kills what the command started, not only the command.
TEST(MutationProbe, Ants8095TimeoutKillsTheWholeGroup) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    seedProject(tmp);
    const QJsonObject env = shProbe(
        tmp, QStringLiteral("sleep 60 & echo $! > pid; wait"),
        {{QStringLiteral("timeout_sec"), 5}});
    EXPECT_EQ(onlyResult(env).value(QStringLiteral("outcome")).toString().toStdString(),
              "timed_out");
    const qint64 pid = ants_test::slurpBytes(tmp.filePath(QStringLiteral("pid"))).trimmed().toLongLong();
    ASSERT_GT(pid, 0);
    EXPECT_FALSE(ProcessGroup::pidAlive(pid));
}

// ANTS-8095 — a file that is not UTF-8 is refused, unchanged.
TEST(MutationProbe, Ants8095NonUtf8TargetIsRefused) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    const QString src = seedProject(tmp);
    const QByteArray latin1 = QByteArray("# caf\xE9\n") + kTwoSiteSource;
    spit(src, latin1);
    const QJsonObject env = shProbe(tmp, QStringLiteral("true"));
    EXPECT_EQ(codeOf(env).rfind("not_utf8", 0), 0u)
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(ants_test::slurpBytes(src), latin1);
}

// ANTS-8095 — every cargo result line counts, and an empty exit-0 run is not
// a surviving mutant.
TEST(MutationProbe, Ants8095CargoSumsAndAnEmptyRunIsBroken) {
    const auto c = MutationProbe::parseCounts(QStringLiteral(
        "test result: ok. 5 passed; 0 failed; 0 ignored; 0 measured\n"
        "test result: FAILED. 2 passed; 1 failed; 0 ignored; 0 measured\n"));
    EXPECT_EQ(c.passed, 7);
    EXPECT_EQ(c.failed, 1);
    MutationProbe::Counts none;
    none.passed = 0;
    none.failed = 0;
    EXPECT_EQ(MutationProbe::judgeMutant(0, none), MutationProbe::MutantVerdict::Broken);
}

// ANTS-8095 — a mutant that cannot be restored keeps its journal, and the
// probe refuses instead of taking that mutant as the baseline.
TEST(MutationProbe, Ants8095UnrestorableLeftoverRefusesTheProbe) {
    if (::geteuid() == 0)
        GTEST_SKIP() << "root writes into a read-only folder";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    const QString dir = MutationJournal::defaultDir();
    const QString src = seedProject(tmp);
    const QByteArray mutant("mutant\n");
    spit(src, mutant);
    ASSERT_TRUE(MutationJournal::write(dir, QFileInfo(src).canonicalFilePath(),
                                       kTwoSiteSource, mutant));
    orphanJournals(dir);
    const QString j = QDir(dir).filePath(
        QDir(dir).entryList({QStringLiteral("*.json")}, QDir::Files).first());
    const QByteArray before = ants_test::slurpBytes(j);
    // The journal's folder sits under tmp/data, so only new files in tmp fail.
    ASSERT_TRUE(QFile::setPermissions(
        tmp.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner));

    const QJsonObject env = shProbe(tmp, QStringLiteral("true"));
    QFile::setPermissions(tmp.path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                          | QFileDevice::ExeOwner);
    EXPECT_EQ(codeOf(env).rfind("write_failed", 0), 0u)
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(ants_test::slurpBytes(src), mutant);
    EXPECT_EQ(ants_test::slurpBytes(j), before);
}

// ANTS-8097 — a missing or non-text `new` reads as empty, which would delete
// the match and call the deletion a mutant.
TEST(MutationProbe, Ants8097MissingOrMistypedNewRefuses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    const QString src = seedProject(tmp);
    QJsonObject missing = mutation(0);
    missing.remove(QStringLiteral("new"));
    QJsonObject number = mutation(0);
    number[QStringLiteral("new")] = 0;
    const QString ran = tmp.filePath(QStringLiteral("ran"));
    for (const QJsonObject &m : {missing, number}) {
        const QJsonObject env = probe(tmp, ran, m);
        EXPECT_EQ(codeOf(env).rfind("bad_args", 0), 0u)
            << QJsonDocument(env).toJson().toStdString();
        EXPECT_FALSE(QFile::exists(ran));
        EXPECT_EQ(ants_test::slurpBytes(src), QByteArray(kTwoSiteSource));
    }
    // An empty string is a deletion the caller asked for.
    QJsonObject empty = mutation(0);
    empty[QStringLiteral("new")] = QString();
    EXPECT_EQ(onlyResult(probe(tmp, ran, empty)).value("outcome").toString().toStdString(),
              "survived");
}

// ANTS-8097 — the file is held in memory several times over, so it has the
// read verbs' ceiling.
TEST(MutationProbe, Ants8097OversizedTargetRefuses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    const QString src = seedProject(tmp);
    QFile f(src);
    ASSERT_TRUE(f.open(QIODevice::Append));
    f.write(QByteArray(RemoteControl::kReadToolMaxBytesCeiling, '#'));
    f.close();
    const QString ran = tmp.filePath(QStringLiteral("ran"));
    const QJsonObject env = probe(tmp, ran, mutation(0));
    EXPECT_EQ(codeOf(env).rfind("too_large", 0), 0u)
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_FALSE(QFile::exists(ran));
}

// ANTS-8097 — a command killed by a signal says so. The signal's bare number
// reads as an exit code of the command's own.
TEST(MutationProbe, Ants8097CrashedCommandIsNamed) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    seedProject(tmp);
    const QJsonObject r = onlyResult(shProbe(tmp, QStringLiteral("kill -SEGV $$")));
    EXPECT_EQ(r.value(QStringLiteral("exit_code")).toInt(), 128 + SIGSEGV);
    EXPECT_TRUE(r.value(QStringLiteral("crashed")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("outcome")).toString().toStdString(), "broken");

    const QJsonObject plain = onlyResult(shProbe(tmp, QStringLiteral("exit 11")));
    EXPECT_EQ(plain.value(QStringLiteral("exit_code")).toInt(), 11);
    EXPECT_FALSE(plain.contains(QStringLiteral("crashed")));
}

// ANTS-8097 — a file that cannot be read back is left alone and its journal
// kept: it may hold someone's edit. A deleted file is written again.
TEST(MutationProbe, Ants8097UnreadableFileIsNotOverwritten) {
    if (::geteuid() == 0)
        GTEST_SKIP() << "root reads a mode-000 file";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    const QString src = seedProject(tmp);
    const QJsonObject env = shProbe(
        tmp, QStringLiteral("echo edited > palettes.py; chmod 000 palettes.py"));
    QFile::setPermissions(src, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    EXPECT_FALSE(env.value(QStringLiteral("restored_clean")).toBool(true));
    EXPECT_EQ(ants_test::slurpBytes(src), QByteArray("edited\n"));
    EXPECT_EQ(journalCount(MutationJournal::defaultDir()), 1);

    QTemporaryDir gone;
    ASSERT_TRUE(gone.isValid());
    const QString other = seedProject(gone);
    const QJsonObject env2 = shProbe(gone, QStringLiteral("rm palettes.py"));
    EXPECT_TRUE(env2.value(QStringLiteral("restored_clean")).toBool());
    EXPECT_EQ(ants_test::slurpBytes(other), QByteArray(kTwoSiteSource));
}

// ANTS-8097 — the restored source is built once more after the batch, so that
// build must fit too. Each build takes 1 s: after the baseline's and the first
// mutant's, a second mutant ends at 3 s and the final build at 4 s, against a
// budget of 3.5 s.
TEST(MutationProbe, Ants8097DeadlineKeepsTimeForTheFinalBuild) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard g;
    g.setTestMode(false);
    g.setEnv("XDG_DATA_HOME", tmp.filePath(QStringLiteral("data")).toUtf8());
    seedProject(tmp);
    RemoteControl::s_probeBudgetSecondMsForTest = 500;
    const auto restore = qScopeGuard(
        [] { RemoteControl::s_probeBudgetSecondMsForTest = 1000; });
    const QJsonObject env = probeBuilt(
        tmp, shArgv(QStringLiteral("sleep 1")), QStringLiteral("echo '1 passed'"),
        QJsonArray{mutation(0), mutation(0)}, 7);
    const QJsonArray rs = env.value(QStringLiteral("results")).toArray();
    ASSERT_EQ(rs.size(), 2) << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(rs.at(1).toObject().value(QStringLiteral("outcome")).toString().toStdString(),
              "not_run");
    EXPECT_GE(env.value(QStringLiteral("final_build_ms_kept")).toInt(), 1000);
    EXPECT_TRUE(env.value(QStringLiteral("rebuilt_clean")).toBool());
}
