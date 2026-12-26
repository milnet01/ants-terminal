// ANTS-3662 — spec_lint VERB conformance test (INV-4, INV-7). Behavioural rows
// drive the pure helpers and the handler on RemoteControl(nullptr); wiring rows
// source-scrape the registration sites (the rc_get_text_byte_cap pattern).

#include "remotecontrol.h"
#include "speclint.h"
#include "specparse.h"   // ANTS-6972 — the header check is held to headerField

#include <string>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#if !defined(ANTS_MAINWINDOW_SOURCES) || !defined(ANTS_RC_SOURCES) || \
    !defined(ANTS_CLAUDEINTEGRATION_SOURCES) || !defined(SRC_SPECLINT_CPP_PATH)
#error "spec_lint_verb test needs the test_claude source-path compile defs"
#endif
#if !defined(ANTS_SOURCE_DIR)
#error "spec_lint_verb test needs ANTS_SOURCE_DIR for the live gathering check"
#endif

namespace {

}  // namespace

// INV-4 — command_test_no_expectation is a CANDIDATE: never auto-fixable, and
// the verb runs no subprocess. The scrape is the half a behavioural test cannot
// hold: "this engine never executes a clause" is a claim about code that does
// not exist, and only a source scan can assert an absence.
TEST(SpecLintVerb, Inv4CommandClauseIsACandidate) {
    const QString doc = QStringLiteral(
        "# ANTS-1 — clauses\n"
        "\n"
        "## 3. Invariants\n"
        "\n"
        "- **INV-1** — a. *Test:* `grep -c foo src/`\n"
        "- **INV-2** — b. *Test:* `grep -c foo src/` → 3\n"
        "- **INV-3** — c. *Test:* `tests/features/spec_lint/` covers it\n"
        "- **INV-4** — d. *Test:* run `ctest -R spec_lint`.\n"
        "- **INV-5** — e. *Test:* `tests/features/spec_lint/`\n"
        "- **INV-6** — f. *Test:* `grep -c foo src/`\n"
        "  *Breaks when:* foo is renamed.\n");
    const SpecLint::Result r = SpecLint::check(doc, QStringLiteral("c.md"), {});

    int candidates = 0;
    for (const auto &f : r.findings) {
        if (f.kind != QLatin1String("command_test_no_expectation")) continue;
        ++candidates;
        EXPECT_FALSE(f.autoFixable) << "a candidate is never auto-fixable";
        EXPECT_TRUE(f.message.contains(QStringLiteral("candidate")));
    }
    // INV-1 and INV-4 fire: a bare command, and a command whose only trailing
    // text is punctuation. INV-6 fires too (ANTS-5758): its *Breaks when:*
    // line is not the command's result. Three do not, and each is excluded by a DIFFERENT
    // half of the heuristic — which is the point of carrying all three:
    //   INV-2  `→ 3` is an expectation (the trailing-alphanumeric rule).
    //   INV-3  trailing prose, so the expectation rule excludes it whatever the
    //          vocabulary says — it does NOT test the vocabulary.
    //   INV-5  a BARE path span with nothing after it. Only the fixed
    //          vocabulary keeps this quiet; a shape test ("contains a slash")
    //          fires here. Without this clause the vocabulary is untested.
    EXPECT_EQ(candidates, 3);

    // The wire form: ANTS-3664 INV-1 OMITS auto_fixable when false, so the
    // assertion is that the key is ABSENT — a test written against
    // `auto_fixable:false` fails on a conforming serialiser.
    DocFinding::Finding f;
    f.verb = QStringLiteral("spec_lint");
    f.kind = QStringLiteral("command_test_no_expectation");
    f.file = QStringLiteral("c.md");
    f.line = 5;
    const QJsonObject wire = DocFinding::toJson(f);
    EXPECT_FALSE(wire.contains(QStringLiteral("auto_fixable")));

    // No subprocess, ever. /write-spec Step 3 owns running a clause, at write
    // time, where a failure is free.
    //
    // COMMENTS ARE STRIPPED FIRST. speclint.cpp cites `QProcess` as an example
    // of a code span that is NOT a command — a comment explaining this very
    // rule — and a raw scrape reads that as the violation. Renaming the example
    // would leave the trap armed for the next comment; the scan is over code.
    const std::string eng =
        ants_test::stripComments(ants_test::slurpFile(SRC_SPECLINT_CPP_PATH));
    ASSERT_FALSE(eng.empty());
    for (const char *banned : {"QProcess", "std::system", "popen", "execve"})
        EXPECT_EQ(eng.find(banned), std::string::npos)
            << "speclint.cpp must never execute a test clause: " << banned;
}

// INV-7 — the verb-contract minimum: caller_cwd Required; a root-escaping
// `path` refuses bad_path; a run with nothing to scan is ok:true with empty
// findings. A non-existent `path` refuses before that (ANTS-5554 test below).
TEST(SpecLintVerb, Inv7RefusalMinimums) {
    // (1) caller_cwd Required — at the call site AND in the static table
    // registerToolProvider asserts against.
    const QString mw = QString::fromStdString(ants_test::slurpMainWindow());
    ASSERT_FALSE(mw.isEmpty());
    const int reg = mw.indexOf(QStringLiteral("registerToolProvider(\"spec_lint\""));
    ASSERT_GE(reg, 0);
    // ANTS-3681 — the registration entry, bounded by the next one.
    EXPECT_TRUE(QString::fromStdString(ants_test::regionBetween(
                    mw.toStdString(), "registerToolProvider(\"spec_lint\"",
                    "registerToolProvider("))
                    .contains(QStringLiteral("CallerCwdContract::Required")));

    const QString ci = QString::fromStdString(ants_test::slurpClaudeIntegration());
    ASSERT_FALSE(ci.isEmpty());
    const QString contracts = QString::fromStdString(ants_test::slurpFunctionBody(
        ci.toStdString(), "ClaudeIntegration::callerCwdContractFor("));
    const int cc = contracts.indexOf(QStringLiteral("toolName == QStringLiteral(\"spec_lint\")"));
    ASSERT_GE(cc, 0);
    EXPECT_TRUE(contracts.mid(cc, 100).contains(QStringLiteral("C::Required")));
    EXPECT_TRUE(ci.contains(QStringLiteral("specLint[\"name\"] = \"spec_lint\"")));

    // (2) a supplied path is validated BEFORE any enumeration → bad_path.
    const QString rc = QString::fromStdString(ants_test::slurpRemoteControl());
    ASSERT_FALSE(rc.isEmpty());
    const QString handler = QString::fromStdString(ants_test::slurpFunctionBody(
        rc.toStdString(), "RemoteControl::cmdSpecLint"));     // ANTS-3681
    ASSERT_FALSE(handler.isEmpty()) << "cmdSpecLint body not found";
    // The validation is docVerbRefusal's, shared by the doc verbs.
    EXPECT_TRUE(handler.contains(QStringLiteral("docVerbRefusal(")));
    const QString opening = QString::fromStdString(ants_test::slurpFunctionBody(
        rc.toStdString(), "static QJsonDocument docVerbRefusal("));
    EXPECT_TRUE(opening.contains(QStringLiteral("validatePath(")));
    EXPECT_TRUE(opening.contains(QStringLiteral("check.err")));
    const int refusalAt = handler.indexOf(QStringLiteral("docVerbRefusal("));
    const int walkAt = handler.indexOf(QStringLiteral("docIntegrityEnumerate("));
    EXPECT_TRUE(refusalAt >= 0 && walkAt > refusalAt)
        << "the refusal must come before the enumeration";
    QTemporaryDir escapeRoot;
    ASSERT_TRUE(escapeRoot.isValid());
    RemoteControl rcVerb(nullptr);
    const QJsonObject escaped = rcVerb.cmdSpecLint(
        {{QStringLiteral("caller_cwd"), QFileInfo(escapeRoot.path()).canonicalFilePath()},
         {QStringLiteral("path"), QStringLiteral("../outside.md")}}).object();
    EXPECT_EQ(escaped.value(QStringLiteral("code")).toString().toStdString(), "bad_path");

    // (3) nothing to scan → ok:true with EMPTY findings, not a refusal.
    const QJsonObject empty =
        RemoteControl::specLintBuildResponse({.surfaces = {0, false}});
    EXPECT_TRUE(empty.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(empty.value(QStringLiteral("findings")).toArray().isEmpty());
    EXPECT_TRUE(empty.value(QStringLiteral("checked_docs")).toArray().isEmpty());

    // sections_checked is ALWAYS present, never omitted when false — it is the
    // one field distinguishing "every required section is there" from "nobody
    // checked", and false is this verb's shipping default.
    EXPECT_TRUE(empty.contains(QStringLiteral("sections_checked")));
    EXPECT_FALSE(empty.value(QStringLiteral("sections_checked")).toBool());
    EXPECT_TRUE(empty.contains(QStringLiteral("line_count")));
    // truncated is omitted when false (§ 2.1's envelope).
    EXPECT_FALSE(empty.contains(QStringLiteral("truncated")));
}

// ANTS-4127 INV-3..5, INV-7, INV-10 at the WIRE, plus the gathering step. The
// engine lane proves the classification; this lane proves it survives
// serialisation and that the verb actually gathers what the engine is handed —
// an engine that resolves perfectly against sets nobody fills reports a clean
// corpus forever.
TEST(SpecLintVerb, Ants4127SurfaceFieldsReachTheWire) {
    // (1) both envelope fields are ALWAYS emitted. `surfaces_checked` is the one
    // § 2.3 calls "always emitted and never inferred", and this is the only
    // layer where that is observable — a verb lane that never asserts it leaves
    // the claim untested.
    const QJsonObject empty =
        RemoteControl::specLintBuildResponse({.surfaces = {0, false}});
    ASSERT_TRUE(empty.contains(QStringLiteral("surfaces_checked")));
    EXPECT_FALSE(empty.value(QStringLiteral("surfaces_checked")).toBool());
    ASSERT_TRUE(empty.contains(QStringLiteral("surfaces_resolved")));
    EXPECT_EQ(empty.value(QStringLiteral("surfaces_resolved")).toInt(), 0);

    // The falsifying pair: checked TRUE with the counter at ZERO. An envelope
    // built by inferring the flag from the count cannot produce this row.
    const QJsonObject checked =
        RemoteControl::specLintBuildResponse({.surfaces = {0, true}});
    EXPECT_TRUE(checked.value(QStringLiteral("surfaces_checked")).toBool());
    EXPECT_EQ(checked.value(QStringLiteral("surfaces_resolved")).toInt(), 0);

    // (2) the three kinds, with their per-kind detail, through DocFinding's
    // serialiser — including `spec_status: null`, which must be a PRESENT key
    // holding null rather than an omitted one (§ 2.3).
    const QString doc = QStringLiteral(
        "# ANTS-1 — a spec\n"
        "\n"
        "## 3. Invariants\n"
        "\n"
        "- **INV-1** — a rule. *Test:* `tests/features/absent_one/` covers it.\n");
    SpecLint::Options opts;
    opts.existingTestDirs = {QStringLiteral("present_one")};
    const SpecLint::Result r = SpecLint::check(doc, QStringLiteral("s.md"), opts);
    ASSERT_EQ(r.findings.size(), 1);
    const QJsonObject wire = DocFinding::toJson(r.findings.first());
    EXPECT_EQ(wire.value(QStringLiteral("kind")).toString(),
              QStringLiteral("test_surface_unresolved"));
    EXPECT_EQ(wire.value(QStringLiteral("invariant")).toString(),
              QStringLiteral("INV-1"));
    EXPECT_EQ(wire.value(QStringLiteral("surface")).toString(),
              QStringLiteral("tests/features/absent_one"));
    ASSERT_TRUE(wire.contains(QStringLiteral("spec_status")));
    EXPECT_TRUE(wire.value(QStringLiteral("spec_status")).isNull());
    // The six base fields are the contract ANTS-3663 sorts on and `extra` must
    // never redefine one.
    EXPECT_EQ(wire.value(QStringLiteral("verb")).toString(),
              QStringLiteral("spec_lint"));
    EXPECT_EQ(wire.value(QStringLiteral("file")).toString(), QStringLiteral("s.md"));

    // (3) the gathering step is wired into the handler, once per run and before
    // the document walk — the shape specLintRequiredSections already uses.
    // The WHOLE body, not a fixed byte window: this handler is ~130 lines and
    // the accumulation sits at the end of the document loop, so a `mid(h, N)`
    // window silently stops testing as the body grows (the ANTS-1348 trap
    // `slurpFunctionBody` exists for).
    const std::string rcSrc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rcSrc.empty());
    const QString handler = QString::fromStdString(
        ants_test::slurpFunctionBody(rcSrc, "RemoteControl::cmdSpecLint"));
    ASSERT_FALSE(handler.isEmpty());
    // The gathering lives in specLintProjectOptions, which spec_lint and
    // doc_lint share; the handler calls it once, outside the document loop.
    EXPECT_TRUE(handler.contains(QStringLiteral("opts = specLintProjectOptions(")));
    const QString gather = QString::fromStdString(ants_test::slurpFunctionBody(
        rcSrc, "SpecLint::Options specLintProjectOptions("));
    EXPECT_TRUE(gather.contains(QStringLiteral("opts.existingTestDirs =")));
    EXPECT_TRUE(gather.contains(QStringLiteral("opts.wiredTestDirs    =")));
    EXPECT_TRUE(handler.contains(QStringLiteral("surfacesResolved += r.surfacesResolved")))
        << "a walk's total is the SUM over documents (§ 2.3)";

    // (4) and what it gathers against the LIVE tree is non-empty and a subset —
    // the two properties the engine's skip contract rests on. An empty scan is
    // not a failure to the engine, it is a silent skip, so nothing else would
    // notice this project's own `tests/features/` moving.
    QDir features(QString::fromUtf8(ANTS_SOURCE_DIR "/tests/features"));
    ASSERT_TRUE(features.exists());
    const QStringList dirs =
        features.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    const QSet<QString> existing(dirs.begin(), dirs.end());
    EXPECT_GT(existing.size(), 100) << "an empty scan skips the check silently";

    QFile cml(QString::fromUtf8(ANTS_SOURCE_DIR "/CMakeLists.txt"));
    ASSERT_TRUE(cml.open(QIODevice::ReadOnly));
    const QSet<QString> wired =
        SpecLint::wiredTestDirs(QString::fromUtf8(cml.readAll()), existing);
    EXPECT_FALSE(wired.isEmpty());
    EXPECT_TRUE(wired.contains(QStringLiteral("spec_lint")))
        << "this very test's directory must be in a bundle, or it is not running";
    EXPECT_TRUE(wired.contains(QStringLiteral("hook_pack")))
        << "a shell test registered with add_test is wired too (ANTS-6312)";
}

// ANTS-6312 — § 2.6's check (2) counts every way a feature test reaches ctest:
// a bundle's C++ source, or a shell or Python script run by add_test.
TEST(SpecLintVerb, Ants6312ScriptTestsCountAsWired) {
    const QSet<QString> existing{
        QStringLiteral("cpp_one"), QStringLiteral("sh_one"), QStringLiteral("py_one"),
        QStringLiteral("doc_only"), QStringLiteral("not_named"),
        QStringLiteral("backup_only")};
    const QString cmake = QStringLiteral(
        "    tests/features/cpp_one/test_cpp_one.cpp\n"
        "    COMMAND bash \"${SRC}/tests/features/sh_one/test_hooks.sh\")\n"
        "    COMMAND python3 ${SRC}/tests/features/py_one/test_py_one.py\n"
        "# see tests/features/doc_only/spec.md\n"
        "# old tests/features/backup_only/test_x.shell\n"
        "    tests/features/no_such_dir/test_gone.sh\n");
    const QSet<QString> want{QStringLiteral("cpp_one"), QStringLiteral("sh_one"),
                             QStringLiteral("py_one")};
    EXPECT_EQ(SpecLint::wiredTestDirs(cmake, existing), want);
}

// ANTS-6652 — a test source named only in a `#` comment is not wired:
// commenting it out is how a test is unwired. A `#` inside a quoted argument
// does not start a comment.
TEST(SpecLintVerb, Ants6652CommentedOutTestIsNotWired) {
    const QSet<QString> existing{QStringLiteral("live"), QStringLiteral("gone"),
                                 QStringLiteral("trailing"),
                                 QStringLiteral("quoted")};
    const QString cmake = QStringLiteral(
        "    tests/features/live/test_live.cpp\n"
        "#    tests/features/gone/test_gone.cpp\n"
        "    src/x.cpp  # was tests/features/trailing/test_trailing.cpp\n"
        "    COMMAND bash \"a#b/tests/features/quoted/test_quoted.sh\")\n");
    const QSet<QString> want{QStringLiteral("live"), QStringLiteral("quoted")};
    EXPECT_EQ(SpecLint::wiredTestDirs(cmake, existing), want);
}

// ANTS-7032 — the scan reads the file as CMake does, not line by line: a
// `#[[ ]]` bracket comment (any `=` level) spans lines and unwires what it
// holds, and a quoted argument spans lines, so a `#` on its second line is
// text and a `#` after its close on a later line starts a comment.
TEST(SpecLintVerb, Ants7032BracketCommentsAndMultiLineQuotesAreRead) {
    const QSet<QString> existing{
        QStringLiteral("bracket"), QStringLiteral("level"), QStringLiteral("after"),
        QStringLiteral("inquote"), QStringLiteral("aftertext")};
    const QString cmake = QStringLiteral(
        "#[[ unwired for now\n"
        "    tests/features/bracket/test_bracket.cpp\n"
        "]]\n"
        "#[==[ a ]] does not close this\n"
        "    tests/features/level/test_level.cpp\n"
        "]==] tests/features/after/test_after.cpp\n"
        "    COMMAND bash -c \"first\n"
        "#x tests/features/inquote/test_inquote.sh\"\n"
        "    COMMAND bash -c \"a\n"
        "b\" # tests/features/aftertext/test_aftertext.cpp\n");
    const QSet<QString> want{QStringLiteral("after"), QStringLiteral("inquote")};
    EXPECT_EQ(SpecLint::wiredTestDirs(cmake, existing), want);
}

// ANTS-4390 — the global standards repo must be able to check its own specs.
// `~/.claude` has NO `docs/standards/` because it IS the standards set, so
// every candidate path missed and `sections_checked` came back false on the
// one repository that owns the canonical block. The `standards/` entries are
// not a guess at a second convention; they are that repo's real layout.
//
// ANTS-4373 — and the shape around the skip is its own defect: `ok:true` with
// an empty findings[] is the envelope a genuinely clean run produces, so an
// unrun check reads as a pass. It launders downstream, because
// review-contract Phase 1d hands the mechanical results to cold lanes as
// settled facts they are forbidden to question.
TEST(SpecLintVerb, Ants4390And4373StandardResolutionAndSkipReporting) {
    const std::string rc = ants_test::slurpRemoteControl();

    // ANTS-4390 — both layouts are candidates.
    // Presence only. Which of the two comes first is ANTS-4895's assertion
    // below; this one said "must stay first" while testing nothing of the
    // sort, so it passed against either order.
    EXPECT_TRUE(rc.find("\"docs/standards/spec-format.md\"") != std::string::npos)
        << "the docs/standards layout must remain a candidate";
    EXPECT_TRUE(rc.find("\"standards/spec-format.md\"") != std::string::npos)
        << "the global standards repo's own layout must resolve too — it has "
           "no docs/ prefix because it IS the standards set";

    // ANTS-4373 — an array is read where a `false` is not, and the caller is
    // told which path was consulted rather than re-deriving the cause. Other
    // verbs emit `skipped` too, so look in spec_lint's own reply builder.
    const std::string reply = ants_test::stripComments(ants_test::slurpFunctionBody(
        rc, "QJsonObject RemoteControl::specLintBuildResponse("));
    EXPECT_TRUE(reply.find("\"sections_source\"") != std::string::npos)
        << "say WHICH standard was consulted, or null when none was";
    EXPECT_TRUE(reply.find("\"skipped\"") != std::string::npos)
        << "a skipped check must be reported as a read field, not inferred "
           "from a boolean nobody branches on";
    EXPECT_TRUE(reply.find("\"skipped_hint\"") != std::string::npos)
        << "a boolean says a check did not run; it does not say what to fix";
}

// ANTS-4895 — a project's OWN spec standard is tried before the mirrored
// global one, because a project that ships its own is checked against that.
// `spec-format.md` § 3 states exactly that intent, and the original order
// defeated it for any project carrying a verbatim mirror of the global
// standard beside its own: the mirror carries a `required-sections` block,
// resolution stops at the first block found, and the project's own list is
// never read.
//
// Measured on Ants Terminal before the reorder: `sections_source` came back
// `docs/standards/spec-format.md` and a whole-corpus run returned 3814
// findings, most of them `missing_section` demanding the global's twelve
// numbered sections from specs written to this project's five.
//
// The assertion is ORDER, not presence. The sibling test above asserted
// presence while its message said "must stay first", so it would have passed
// against either order — which is why the defect survived.
TEST(SpecLintVerb, Ants4895ProjectStandardResolvesBeforeTheMirror) {
    const std::string rc = ants_test::slurpRemoteControl();

    const size_t fn = rc.find("specLintStandardCandidates");
    ASSERT_NE(fn, std::string::npos)
        << "the candidate list must still be a named function to scope this "
           "assertion to; a bare inline list would make the order untestable";

    const size_t own    = rc.find("\"docs/standards/specs.md\"", fn);
    const size_t mirror = rc.find("\"docs/standards/spec-format.md\"", fn);
    ASSERT_NE(own, std::string::npos)
        << "the project's own standard must be a candidate";
    ASSERT_NE(mirror, std::string::npos)
        << "the mirrored global standard must remain a candidate, for a "
           "project that ships no standard of its own";

    EXPECT_LT(own, mirror)
        << "docs/standards/specs.md must be tried BEFORE "
           "docs/standards/spec-format.md: resolution returns at the first "
           "file carrying a required-sections block, so with the mirror first "
           "a project's own standard is never consulted";

    const size_t ownBare    = rc.find("\"standards/specs.md\"", fn);
    const size_t mirrorBare = rc.find("\"standards/spec-format.md\"", fn);
    ASSERT_NE(ownBare, std::string::npos);
    ASSERT_NE(mirrorBare, std::string::npos);
    EXPECT_LT(ownBare, mirrorBare)
        << "the un-prefixed pair — how a repository that IS a standards set "
           "checks its own specs — takes the same precedence, or one layout "
           "answers the question differently from the other";
}

// ANTS-4393 — `surfaces_checked` has a DIFFERENT cause from
// `sections_checked`, and nothing documented turns it on.
//
// ANTS-4390's bullet recorded the shared-cause hypothesis as unverified. A
// reporting project measured it: adding the in-project format standard flips
// sections_checked to TRUE and leaves surfaces_checked FALSE. Same run, same
// corpus, one input added, one flag moved. Their spec carries nine
// invariants, every one with a *Test:* clause in the documented form, and
// surfaces_resolved stayed 0.
//
// That retires a guess a later session would reasonably have acted on —
// fixing sections_checked and expecting the other to follow. And it leaves a
// sharper asymmetry: there is a documented input for one silent check and
// NONE for the other, so `ok:true, findings:[]` says nothing about test
// surfaces on every project, permanently.
TEST(SpecLintVerb, Ants4393BothSkippedChecksAreNamed) {
    const std::string rc = ants_test::slurpRemoteControl();

    // ANTS-4666 re-fixture. This asserted that skipped[] names
    // `invariant_no_test`, and that was wrong: that finding fires for any
    // INV-N with an empty *Test:* clause and is gated on NOTHING, so the
    // envelope could carry its findings and name it as skipped in one breath.
    // The gated checks are the three surface-resolution kinds. The invariant
    // ANTS-4373 was reaching for — name every gated check that did not run —
    // is unchanged; only the names were wrong.
    EXPECT_NE(rc.find("\"test_surface_absent\""), std::string::npos)
        << "the skip list must name the checks that are actually gated";
    EXPECT_NE(rc.find("\"test_surface_unresolved\""), std::string::npos);
    EXPECT_NE(rc.find("\"test_surface_unwired\""), std::string::npos);
    EXPECT_NE(rc.find("surfaces_skipped_hint"), std::string::npos)
        << "…and say what would turn them on, because the flag otherwise "
           "reads as a capability a caller cannot act on";

    // ANTS-4679 re-fixture. This required the hint to say "NO documented
    // input" turns the check on. That was false: surfacesChecked is
    // !existingTestDirs.isEmpty(), filled by scanning <root>/tests/features/,
    // and this very project comes back surfaces_checked:true because it has
    // one. A false cause stated for a true skip is the class ANTS-4373 exists
    // to close, so the hint must name the real input instead.
    // The hint's assignment, up to the next sibling hint block. Anchored on
    // the assignment, not the bare key: the key's first occurrence is a
    // comment above the sibling surfaces_unresolved_hint.
    const std::string body = ants_test::regionBetween(
        rc, "o[QStringLiteral(\"surfaces_skipped_hint\")]",
        "if (!run.testCoverageChecked)");
    ASSERT_FALSE(body.empty());
    EXPECT_NE(body.find("tests/features/<name>/"), std::string::npos)
        << "the hint must name the input that turns the check on";
    EXPECT_EQ(body.find("NO documented input"), std::string::npos)
        << "the old wording claimed no input exists, and one does";
}

// ANTS-4666 — the general invariant behind the rename, asserted rather than
// argued: a check cannot be BOTH reported as skipped and be the source of a
// finding in the same envelope. One run returned findings[] of kind
// invariant_no_test, counts{invariant_no_test:1}, and skipped:["invariant_no
// _test"] together, which leaves a caller to either publish a false disclosure
// or redo by hand the work the verb had just done.
//
// write-spec Step 4 is the consumer that makes it bite: it requires disclosing
// any check that did not run AND performing that check itself.
TEST(SpecLintVerb, Ants4666SkippedAndCountsAreDisjoint) {
    DocFinding::Finding f;
    f.verb    = QStringLiteral("spec_lint");
    f.kind    = QStringLiteral("invariant_no_test");
    f.file    = QStringLiteral("docs/specs/X.md");
    f.line    = 12;
    f.message = QStringLiteral("INV-1 carries no test-surface clause");

    // Surfaces gated OFF, yet the invariant_no_test check has still produced a
    // finding — which is the exact envelope that was reported.
    const QJsonObject o = RemoteControl::specLintBuildResponse(
        {.findings = {f},
         .sectionsChecked = true,
         .checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, false},
         .sectionsSource = QStringLiteral("docs/standards/specs.md")});

    const QJsonObject counts = o.value(QStringLiteral("counts")).toObject();
    ASSERT_EQ(counts.value(QStringLiteral("invariant_no_test")).toInt(), 1)
        << "the check ran and produced a finding";

    for (const QJsonValue &v : o.value(QStringLiteral("skipped")).toArray()) {
        const QString k = v.toString();
        EXPECT_FALSE(counts.contains(k))
            << "a check reported as skipped must not also appear in counts: "
            << k.toStdString();
    }
}

// ANTS-4676 — a skipped[] entry and the field explaining it shared no token:
// `invariant_no_test` is explained by `surfaces_skipped_hint`, and
// `missing_section` by the generically-named `skipped_hint`. A reporting
// project read the pair as two skips, matched the hint to the wrong entry, and
// filed the hinted skip as unexplained — then hand-checked what the envelope
// had already answered. The PAIRING was never broken; its labelling was, and
// tools/list taught the wrong model by promising one hint for the array.
TEST(SpecLintVerb, Ants4676EachHintNamesItsSkippedEntry) {
    // The reporter's exact envelope: surfaces skipped, sections checked.
    // ANTS-4623 — coverage parity CHECKED here, deliberately: this row is
    // about the surface pair, and a third skipped check would change the
    // scenario rather than extend it. The new pair gets its own row below.
    const QJsonObject o = RemoteControl::specLintBuildResponse(
        {.sectionsChecked = true,
         .testCoverageChecked = true,
         .checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, false},
         .sectionsSource = QStringLiteral("~global/standards/spec-format.md")});
    QStringList skipped;
    for (const QJsonValue &v :
         o.value(QStringLiteral("skipped")).toArray())
        skipped << v.toString();
    // ANTS-4666 re-fixture: the gated checks are the surface-resolution kinds.
    EXPECT_EQ(skipped, (QStringList{QStringLiteral("test_surface_absent"),
                                    QStringLiteral("test_surface_unresolved"),
                                    QStringLiteral("test_surface_unwired")}))
        << "sections_checked:true means only the surface checks skipped";
    EXPECT_FALSE(skipped.contains(QStringLiteral("invariant_no_test")))
        << "ANTS-4666: that check is gated on nothing and always runs, so "
           "naming it here contradicts its own findings in the same envelope";
    const QString sh =
        o.value(QStringLiteral("surfaces_skipped_hint")).toString();
    for (const QString &k : skipped)
        EXPECT_TRUE(sh.contains(k))
            << "the hint must name every skipped[] entry it explains, or a "
               "caller cannot tell which entry it belongs to: "
            << sh.toStdString();
    EXPECT_FALSE(o.contains(QStringLiteral("skipped_hint")))
        << "skipped_hint explains missing_section, which did NOT skip here — "
           "its absence is correct and is what the reporter read as a gap";

    // ANTS-4623 — the same rule for the parity pair: its hint must name both
    // entries it explains. A third hint in one envelope is exactly the
    // condition that produced the mis-pairing this test exists for.
    const QJsonObject cov = RemoteControl::specLintBuildResponse(
        {.sectionsChecked = true,
         .checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, true},
         .sectionsSource = QStringLiteral("~global/standards/spec-format.md")});
    QStringList covSkipped;
    for (const QJsonValue &v : cov.value(QStringLiteral("skipped")).toArray())
        covSkipped << v.toString();
    EXPECT_EQ(covSkipped,
              (QStringList{QStringLiteral("test_coverage_gap"),
                           QStringLiteral("test_coverage_unverifiable")}))
        << "only the parity pair skipped in this envelope";
    const QString ch =
        cov.value(QStringLiteral("test_coverage_skipped_hint")).toString();
    for (const QString &k : covSkipped)
        EXPECT_TRUE(ch.contains(k))
            << "the parity hint must name every entry it explains: "
            << ch.toStdString();
    EXPECT_FALSE(cov.contains(QStringLiteral("surfaces_skipped_hint")))
        << "surfaces were checked here, so its hint must be absent";

    // …and the sections hint names its own entry on BOTH of its arms.
    const QJsonObject none = RemoteControl::specLintBuildResponse({.surfaces = {0, false}});
    EXPECT_TRUE(none.value(QStringLiteral("skipped_hint")).toString()
                    .contains(QStringLiteral("missing_section")))
        << "the empty-walk arm must name its entry too";
    const QJsonObject some = RemoteControl::specLintBuildResponse(
        {.checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, false}});
    EXPECT_TRUE(some.value(QStringLiteral("skipped_hint")).toString()
                    .contains(QStringLiteral("missing_section")));
}

// ANTS-4080 — the global tier. `~/.claude/standards/spec-format.md` became the
// authoritative spec-format standard on 2026-08-08 with projects carrying
// deltas, so a project with no local copy is linted against NOTHING and the
// skip reads as a clean structural result one layer downstream.
//
// This is not the `_shared` fallback ANTS-3662 § 2.1 rejects. That one always
// exists, so the skip arm could never fire; this one resolves through
// `expandGlobalConfigSentinel`, whose `QDir::homePath()` follows `$HOME` — so
// `none` stays a reachable outcome and the skip arm stays testable.
//
// The hint rows are BEHAVIOURAL (the pure builder is a public static); the
// resolution rows are a source scrape, because the resolver is a file-static
// the handler needs a live MainWindow to reach.
TEST(SpecLintVerb, Ants4080GlobalTierAndTheTwoSkipCauses) {
    const std::string rc = ants_test::slurpRemoteControl();

    EXPECT_NE(rc.find("expandGlobalConfigSentinel(QStringLiteral(\"~global\"))"),
              std::string::npos)
        << "the global tier must re-root through the SAME sentinel ANTS-3719 "
           "gave doc_integrity, not widen this verb's bad_path contract";
    EXPECT_NE(rc.find("QStringLiteral(\"~global/\")"), std::string::npos)
        << "sections_source must distinguish a global hit from a project one; "
           "ANTS-4373 made that field the path, so the path is prefixed";

    // An EMPTY walk checked no document, so no check of any kind ran and the
    // format standard is irrelevant. Naming it there states a false cause for
    // a true skip — the class ANTS-4373 exists to close, reintroduced by the
    // hint that predates this row.
    const QJsonObject none = RemoteControl::specLintBuildResponse({.surfaces = {0, false}});
    ASSERT_TRUE(none.contains(QStringLiteral("skipped_hint")));
    const QString h = none.value(QStringLiteral("skipped_hint")).toString();
    EXPECT_TRUE(h.contains(QStringLiteral("no document was checked")))
        << h.toStdString();
    EXPECT_FALSE(h.contains(QStringLiteral("required-sections")))
        << "an empty walk says nothing about the standard: " << h.toStdString();

    // A walk that DID read a document and still skipped names the paths that
    // were actually consulted — and there are now six, not four.
    const QJsonObject some = RemoteControl::specLintBuildResponse(
        {.checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, false}});
    const QString h2 = some.value(QStringLiteral("skipped_hint")).toString();
    EXPECT_TRUE(h2.contains(QStringLiteral("docs/standards/spec-format.md")))
        << h2.toStdString();
    EXPECT_TRUE(h2.contains(QStringLiteral("~/.claude/")))
        << "the hint must name the global tier it now consults: "
        << h2.toStdString();
}

// ANTS-4926 — a `~global/` sections_source says the global standard answered.
// It does NOT say the project adopted none. `spec-format.md` forbids a project
// from keeping a copy — read it in place, write deltas to
// `docs/standards/spec-format-overrides.md` — so a CONFORMING project lands on
// the same prefix as one that never adopted anything. A caller that reads the
// prefix as "no standard" drops section findings that are real, and the
// affected population is every conforming project.
//
// Route 1 of the item: report WHY the project's own standard did not answer.
// The marker is the overrides file the standard itself names, so this needs no
// new convention. Resolution is UNCHANGED — the marker is reported, never read.
TEST(SpecLintVerb, Ants4926SectionsSourceReasonSeparatesAdoptionFromAbsence) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    const QString viaGlobal = QStringLiteral("~global/standards/spec-format.md");
    const auto put = [&root](const QString &rel) {
        QDir(root).mkpath(QFileInfo(rel).path());
        QFile f(QDir(root).filePath(rel));
        EXPECT_TRUE(f.open(QIODevice::WriteOnly)) << rel.toStdString();
        f.write("# a standard carrying no required-sections block\n");
    };

    // Nothing local at all. This is the arm that admits the caller cannot tell
    // adoption from absence — and saying so is the whole fix.
    EXPECT_EQ(RemoteControl::specLintSectionsSourceReason(root, viaGlobal),
              QStringLiteral("no_local_standard"));

    // A project standard that declares no block: distinct, and actionable. The
    // findings came from the global list, not from the standard this project
    // ships — the ANTS-4895 hazard pointing the other way.
    put(QStringLiteral("docs/standards/specs.md"));
    EXPECT_EQ(RemoteControl::specLintSectionsSourceReason(root, viaGlobal),
              QStringLiteral("local_standard_no_block"));

    // The marker wins over it. Writing deltas IS adopting.
    put(QStringLiteral("docs/standards/spec-format-overrides.md"));
    EXPECT_EQ(RemoteControl::specLintSectionsSourceReason(root, viaGlobal),
              QStringLiteral("adoption_marker"));

    // A project-local hit is decided by the source alone; no disk state can
    // change it.
    EXPECT_EQ(RemoteControl::specLintSectionsSourceReason(
                  root, QStringLiteral("docs/standards/specs.md")),
              QStringLiteral("project_standard"));

    // The envelope carries it, with a hint on the arms a caller can misread.
    // The marker arm is the one the item is about: those findings are REAL.
    const QJsonObject adopted = RemoteControl::specLintBuildResponse(
        {.sectionsChecked = true,
         .checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, false},
         .sectionsSource = viaGlobal,
         .maxFindings = 500,
         .sectionsSourceReason = QStringLiteral("adoption_marker")});
    EXPECT_EQ(adopted.value(QStringLiteral("sections_source_reason")).toString(),
              QStringLiteral("adoption_marker"));
    EXPECT_TRUE(adopted.value(QStringLiteral("sections_source_hint")).toString()
                    .contains(QStringLiteral("spec-format-overrides.md")))
        << "the hint must name the marker it read, or a caller cannot check it";

    // A project hit needs no hint: the path already answers the question.
    const QJsonObject own = RemoteControl::specLintBuildResponse(
        {.sectionsChecked = true,
         .checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, false},
         .sectionsSource = QStringLiteral("docs/standards/specs.md"),
         .maxFindings = 500,
         .sectionsSourceReason = QStringLiteral("project_standard")});
    EXPECT_EQ(own.value(QStringLiteral("sections_source_reason")).toString(),
              QStringLiteral("project_standard"));
    EXPECT_FALSE(own.contains(QStringLiteral("sections_source_hint")));

    // An unsupplied reason invents nothing.
    const QJsonObject bare = RemoteControl::specLintBuildResponse(
        {.sectionsChecked = true,
         .checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, false},
         .sectionsSource = viaGlobal});
    EXPECT_FALSE(bare.contains(QStringLiteral("sections_source_reason")));
    EXPECT_FALSE(bare.contains(QStringLiteral("sections_source_hint")));
}

// ANTS-5273 — a spec with invariants, on a project where the surface check ran
// and resolved none, is not a clean result, and the reply says so. Pressless's
// shape: one tests/features/ directory, and specs citing a flat tests/test_x.py.
TEST(SpecLintVerb, Ants5273NothingResolvedIsSaidOutLoud) {
    const auto run = [](const QString &clause, bool withFeaturesDir) {
        QTemporaryDir tmp;
        QDir root(tmp.path());
        root.mkpath(QStringLiteral("docs/specs"));
        if (withFeaturesDir)
            root.mkpath(QStringLiteral("tests/features/packaging"));
        QFile f(root.filePath(QStringLiteral("docs/specs/X-1.md")));
        if (!f.open(QIODevice::WriteOnly))
            return QJsonObject();
        f.write(QStringLiteral("# X-1 — t\n\n**Status:** Draft\n\n## Invariants\n\n"
                               "- **INV-1** — a thing holds. *Test:* %1.\n")
                    .arg(clause).toUtf8());
        f.close();
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("path")]       = QStringLiteral("docs/specs/X-1.md");
        return rc.cmdSpecLint(req).object();
    };
    const QString hintKey = QStringLiteral("surfaces_unresolved_hint");

    const QJsonObject flat = run(QStringLiteral("`tests/test_undo.py`"), true);
    ASSERT_TRUE(flat.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(flat.value(QStringLiteral("invariants_found")).toInt(), 1);
    EXPECT_TRUE(flat.value(QStringLiteral("surfaces_checked")).toBool());
    EXPECT_EQ(flat.value(QStringLiteral("surfaces_resolved")).toInt(), 0);
    const QString hint = flat.value(hintKey).toString();
    EXPECT_TRUE(hint.contains(QStringLiteral("tests/features/<name>/"))) << hint.toStdString();
    EXPECT_TRUE(hint.contains(QStringLiteral("not a pass"))) << hint.toStdString();

    // A resolved surface is the arm that separates this from "always say it".
    const QJsonObject resolved =
        run(QStringLiteral("`tests/features/packaging/`"), true);
    EXPECT_EQ(resolved.value(QStringLiteral("surfaces_resolved")).toInt(), 1);
    EXPECT_FALSE(resolved.contains(hintKey));

    // A skipped check already has surfaces_skipped_hint; two would disagree.
    const QJsonObject skipped = run(QStringLiteral("`tests/test_undo.py`"), false);
    EXPECT_FALSE(skipped.value(QStringLiteral("surfaces_checked")).toBool());
    EXPECT_FALSE(skipped.contains(hintKey));
}

// ANTS-5264 — these hints fire on every call on a project whose layout never
// matches, so their size is paid repeatedly. Short, and still carrying what
// stops `findings:[]` being read as a pass.
TEST(SpecLintVerb, Ants5264RepeatedHintsStayShortAndKeepTheirWarning) {
    const QString viaGlobal = QStringLiteral("~global/standards/spec-format.md");
    const QJsonObject surfaces = RemoteControl::specLintBuildResponse(
        {.sectionsChecked = true,
         .checkedDocs = {QStringLiteral("docs/specs/X.md")},
         .surfaces = {0, false},
         .sectionsSource = viaGlobal});
    const QByteArray sh =
        surfaces.value(QStringLiteral("surfaces_skipped_hint")).toString().toUtf8();
    EXPECT_LE(sh.size(), 300) << sh.constData();
    EXPECT_TRUE(sh.contains("SILENT")) << sh.constData();
    EXPECT_TRUE(sh.contains("not a pass")) << sh.constData();

    for (const char *reason :
         {"adoption_marker", "local_standard_no_block", "no_local_standard"}) {
        const QJsonObject o = RemoteControl::specLintBuildResponse(
            {.sectionsChecked = true,
             .checkedDocs = {QStringLiteral("docs/specs/X.md")},
             .surfaces = {0, false},
             .sectionsSource = viaGlobal,
             .maxFindings = 500,
             .sectionsSourceReason = QString::fromLatin1(reason)});
        const QByteArray hint =
            o.value(QStringLiteral("sections_source_hint")).toString().toUtf8();
        EXPECT_FALSE(hint.isEmpty()) << reason;
        EXPECT_LE(hint.size(), 200) << reason << ": " << hint.constData();
    }
}

// ---------------------------------------------------------------------------
// ANTS-4737 — the cap must trim what is EMITTED and nothing else.
//
// Measured at three caps over one unchanged corpus: uncapped reported 81,
// max_findings:40 reported 39, max_findings:5 reported 5. `truncated` was set,
// so the run was not silent — but a caller reading `counts` to ask "how much is
// there" got a number that was a function of its own argument. It bit a real
// measurement: the reporter was sizing the effect of adopting a spec-format
// standard, a capped call reported 39 where the truth was 81, and the fix
// looked twice as effective as it was. Two runs taken at different caps cannot
// be compared at all.
//
// workspace_search's `count_only` already documents `count` as the TRUE total,
// uncapped by max_results. Two verbs disagreeing about what a count means is
// the defect underneath this one.
TEST(SpecLintVerb, Ants4737CountsAreUncappedAndOnlyFindingsAreTrimmed) {
    const auto mk = [](int line) {
        DocFinding::Finding f;
        f.verb    = QStringLiteral("spec_lint");
        f.kind    = QStringLiteral("invariant_no_test");
        f.file    = QStringLiteral("docs/specs/X.md");
        f.line    = line;
        f.message = QStringLiteral("INV carries no test-surface clause");
        return f;
    };
    QList<DocFinding::Finding> all;
    for (int i = 1; i <= 10; ++i) all.push_back(mk(i));

    const auto build = [&](int cap) {
        return RemoteControl::specLintBuildResponse(
            {.findings = all,
             .sectionsChecked = true,
             .checkedDocs = {QStringLiteral("docs/specs/X.md")},
             .surfaces = {0, false},
             .sectionsSource = QStringLiteral("docs/standards/specs.md"),
             .maxFindings = cap});
    };

    const QJsonObject capped = build(3);
    EXPECT_EQ(capped.value(QStringLiteral("findings")).toArray().size(), 3)
        << "the cap bounds the payload, which is what it is for";
    EXPECT_EQ(capped.value(QStringLiteral("findings_total")).toInt(), 10)
        << "the total the reporter probed for, and could not find";
    EXPECT_EQ(capped.value(QStringLiteral("counts")).toObject()
                  .value(QStringLiteral("invariant_no_test")).toInt(), 10)
        << "the cap must not choose the count — this is the whole defect";
    EXPECT_TRUE(capped.value(QStringLiteral("truncated")).toBool())
        << "a trimmed payload must still say it was trimmed";

    // The same corpus at a different cap must report the SAME counts, which is
    // the property that makes a before/after comparison meaningful.
    const QJsonObject tighter = build(1);
    EXPECT_EQ(tighter.value(QStringLiteral("findings")).toArray().size(), 1);
    EXPECT_EQ(tighter.value(QStringLiteral("counts")).toObject(),
              capped.value(QStringLiteral("counts")).toObject())
        << "two runs over one unchanged corpus at two caps must agree";
    EXPECT_EQ(tighter.value(QStringLiteral("findings_total")).toInt(), 10);

    // An uncapped run is unchanged: nothing trimmed, and `truncated` absent
    // rather than set. Without this arm every assertion above is satisfied by
    // an implementation that marks every run truncated.
    const QJsonObject full = build(50);
    EXPECT_EQ(full.value(QStringLiteral("findings")).toArray().size(), 10);
    EXPECT_FALSE(full.value(QStringLiteral("truncated")).toBool());
    EXPECT_EQ(full.value(QStringLiteral("findings_total")).toInt(), 10);
}

// The builder is only correct if the WALK hands it the caller's cap. Without
// this, removing that argument leaves every run uncapped — max_findings stops
// bounding the payload it exists to bound, and the behavioural test above
// cannot see it because it calls the builder directly.
TEST(SpecLintVerb, Ants4737WalkHandsTheCallerCapToTheBuilder) {
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(),
        "QJsonDocument RemoteControl::cmdSpecLint");
    ASSERT_FALSE(body.empty()) << "cmdSpecLint body not found";
    // The named field is the contract: the caller's cap arrives as the
    // builder's maxFindings, wherever the field sits in the call.
    EXPECT_NE(body.find(".maxFindings = callerCap"), std::string::npos)
        << "max_findings must reach specLintBuildResponse, or nothing trims";
}

// ===========================================================================
// ANTS-5537 — diff scope, verb half (ANTS-3662 § 2.4; INV-9, INV-10, INV-15).
// End to end through RemoteControl::cmdSpecLint against a QTemporaryDir, with
// real git repositories. The engine half (INV-11 to INV-14) is in
// spec_lint/test_spec_lint.cpp.
// ===========================================================================
namespace {

const QString kSpecRel = QStringLiteral("docs/specs/ANTS-1.md");

bool writeText(const QString &path, const QString &text) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray b = text.toUtf8();
    const bool ok = f.write(b) == b.size();
    f.close();
    return ok;
}

// Resolved once, before any test shims PATH, so fixture setup always runs the
// real git.
QString realGit() {
    static const QString g = QStandardPaths::findExecutable(QStringLiteral("git"));
    return g;
}

bool gitRun(const QString &dir, const QStringList &args, QString *out = nullptr) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(realGit(),
            QStringList{QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                        QStringLiteral("-c"), QStringLiteral("user.name=t"),
                        QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false")}
                << args);
    if (!p.waitForFinished(20000)) return false;
    if (out) *out = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

QString canon(const QString &p) { return QFileInfo(p).canonicalFilePath(); }

// Restores PATH on every exit path, including a failed ASSERT.
struct PathGuard {
    QByteArray old = qgetenv("PATH");
    ants_test::XdgGuard env;
    void set(const QString &p) { env.setEnv("PATH", p.toUtf8()); }
    void prepend(const QString &dir) { set(dir + QLatin1Char(':') + QString::fromUtf8(old)); }
};

// An executable `git` in `dir` with the given shell body.
bool writeShim(const QString &dir, const QString &body) {
    const QString path = dir + QStringLiteral("/git");
    if (!writeText(path, QStringLiteral("#!/bin/sh\n") + body)) return false;
    return QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                           QFileDevice::ExeOwner);
}

QJsonObject callLint(const QString &root, QJsonObject req = {}) {
    req[QStringLiteral("caller_cwd")] = root;
    RemoteControl rc(nullptr);
    return rc.cmdSpecLint(req).object();
}

QString dump(const QJsonObject &o) {
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void expectRefusal(const QJsonObject &r, const char *code, const char *arm) {
    EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool())
        << arm << ": expected a refusal, got " << dump(r).toStdString();
    EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QString::fromUtf8(code))
        << arm << ": wrong code in " << dump(r).toStdString();
}

QJsonArray findingsOfKind(const QJsonObject &r, const char *kind) {
    QJsonArray out;
    for (const auto &v : r.value(QStringLiteral("findings")).toArray())
        if (v.toObject().value(QStringLiteral("kind")).toString() ==
            QString::fromUtf8(kind))
            out.append(v);
    return out;
}

// Two invariants, neither with a test clause.
QString twoUntested(const QString &inv2Body = QStringLiteral("second rule.")) {
    return QStringLiteral("# ANTS-1 — a spec\n"
                          "\n"
                          "## 3. Invariants\n"
                          "\n"
                          "- **INV-1** — first rule.\n"
                          "- **INV-2** — ") + inv2Body + QStringLiteral("\n");
}

// A committed repository holding `kSpecRel`.
bool makeRepo(const QString &root, const QString &specText, bool commit = true) {
    return gitRun(root, {QStringLiteral("init"), QStringLiteral("-q")}) &&
           writeText(root + QLatin1Char('/') + kSpecRel, specText) &&
           gitRun(root, {QStringLiteral("add"), QStringLiteral("-A")}) &&
           (!commit || gitRun(root, {QStringLiteral("commit"), QStringLiteral("-q"),
                                     QStringLiteral("-m"), QStringLiteral("x")}));
}

}  // namespace

// Why this exists: `since` / `staged` are new arguments, and an implementation
// that probes git on every call, or adds the new keys empty, changes every
// existing caller's envelope (ANTS-5537).
//
// INV-9 — a call with neither since nor staged runs no git and emits no key
// § 2.4 adds. The marker is what catches a git probe whose failure the verb
// ignores.
TEST(SpecLintVerb, Ants5537UnscopedRunsNoGit) {
    QTemporaryDir tmp, shim;
    ASSERT_TRUE(tmp.isValid() && shim.isValid());
    const QString root = canon(tmp.path());
    const QString shimDir = canon(shim.path());
    const QString marker = shimDir + QStringLiteral("/git-ran.marker");

    // A standard with a required-sections block, so `missing_section` fires;
    // INV-1 and INV-3, so `invariant_id_gap` fires. Both are the kinds § 2.4
    // gives an extra key when scoped, so an unscoped run must omit it.
    ASSERT_TRUE(writeText(
        root + QStringLiteral("/docs/standards/spec-format.md"),
        QStringLiteral("# Spec format\n\n<!-- required-sections -->\n```\n"
                       "## 1. Problem\n## 3. Invariants\n## 9. Missing\n```\n")));
    ASSERT_TRUE(writeText(
        root + QLatin1Char('/') + kSpecRel,
        QStringLiteral("# ANTS-1 — a spec\n\n## 1. Problem\n\ntext\n\n"
                       "## 3. Invariants\n\n"
                       "- **INV-1** — a. *Test:* x → y.\n"
                       "- **INV-3** — c. *Test:* x → y.\n")));
    ASSERT_TRUE(writeShim(shimDir,
                          QStringLiteral("echo ran >> '%1'\nexit 0\n").arg(marker)));

    PathGuard path;
    path.prepend(shimDir);
    const QJsonObject r = callLint(root);

    EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r).toStdString();
    for (const char *key : {"counts_in_diff", "counts_out_of_diff", "base_commit",
                            "stamped", "since", "staged"})
        EXPECT_FALSE(r.contains(QString::fromUtf8(key)))
            << "an unscoped envelope must not carry `" << key << "`";

    const QJsonArray gaps = findingsOfKind(r, "invariant_id_gap");
    const QJsonArray missing = findingsOfKind(r, "missing_section");
    EXPECT_GE(gaps.size(), 1) << "fixture must produce an id gap: " << dump(r).toStdString();
    EXPECT_GE(missing.size(), 1)
        << "fixture must produce a missing_section: " << dump(r).toStdString();
    for (const auto &v : r.value(QStringLiteral("findings")).toArray())
        EXPECT_FALSE(v.toObject().contains(QStringLiteral("in_diff")))
            << "no in_diff on an unscoped finding: " << dump(v.toObject()).toStdString();
    for (const auto &v : gaps)
        EXPECT_FALSE(v.toObject().contains(QStringLiteral("invariant")))
            << "no `invariant` key on an unscoped id gap";
    for (const auto &v : missing)
        EXPECT_FALSE(v.toObject().contains(QStringLiteral("section")))
            << "no `section` key on an unscoped missing_section";

    EXPECT_FALSE(QFile::exists(marker))
        << "an unscoped call must not start git at all (marker was written)";
}

// Why this exists: an empty diff puts every finding out of scope, so a git
// failure read as "no changes" reports a broken run as a clean one
// (ANTS-5537).
//
// INV-10 — each § 2.4 refusal fires on its case, and a git failure is never
// read as an empty diff.
TEST(SpecLintVerb, Ants5537RefusalsNeverFallBack) {
    QTemporaryDir repoTmp, plainTmp, noCommitTmp, shim, emptyDir, failShim;
    ASSERT_TRUE(repoTmp.isValid() && plainTmp.isValid() && noCommitTmp.isValid() &&
                shim.isValid() && emptyDir.isValid() && failShim.isValid());
    const QString repo    = canon(repoTmp.path());
    const QString plain   = canon(plainTmp.path());
    const QString noCommit = canon(noCommitTmp.path());
    ASSERT_TRUE(makeRepo(repo, twoUntested()));
    ASSERT_TRUE(writeText(plain + QLatin1Char('/') + kSpecRel, twoUntested()));
    ASSERT_TRUE(makeRepo(noCommit, twoUntested(), /*commit=*/false));

    const auto since = [](const QString &ref) {
        QJsonObject q;
        q[QStringLiteral("since")] = ref;
        return q;
    };

    // since in a non-repository root → not_a_git_repo.
    expectRefusal(callLint(plain, since(QStringLiteral("HEAD"))), "not_a_git_repo",
                  "since:HEAD in a non-repository");

    // A ref git cannot resolve → bad_args.
    expectRefusal(callLint(repo, since(QStringLiteral("no-such-ref"))), "bad_args",
                  "since:no-such-ref");

    // An option-shaped since is refused before git runs at all.
    {
        const QString marker = canon(shim.path()) + QStringLiteral("/git-ran.marker");
        ASSERT_TRUE(writeShim(canon(shim.path()),
                              QStringLiteral("echo ran >> '%1'\nexit 0\n").arg(marker)));
        PathGuard path;
        path.prepend(canon(shim.path()));
        expectRefusal(callLint(repo, since(QStringLiteral("--output=x"))), "bad_args",
                      "since:--output=x");
        EXPECT_FALSE(QFile::exists(marker))
            << "an invalid since must never reach git (marker was written)";
    }

    // Both modes → bad_mode_combo.
    {
        QJsonObject q = since(QStringLiteral("HEAD"));
        q[QStringLiteral("staged")] = true;
        expectRefusal(callLint(repo, q), "bad_mode_combo", "since with staged:true");
    }

    // staged:false is the same as absent → not refused.
    {
        QJsonObject q = since(QStringLiteral("HEAD"));
        q[QStringLiteral("staged")] = false;
        const QJsonObject r = callLint(repo, q);
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool())
            << "since with staged:false must not be refused: " << dump(r).toStdString();
        EXPECT_FALSE(r.contains(QStringLiteral("staged")))
            << "staged:false is not echoed";
    }

    // git cannot start → git_failed, never ok:true.
    {
        PathGuard path;
        path.set(canon(emptyDir.path()));
        expectRefusal(callLint(repo, since(QStringLiteral("HEAD"))), "git_failed",
                      "since:HEAD with no git on PATH");
    }

    // git passes both rev-parse probes and fails on diff → git_failed. This is
    // the arm an all-out-of-diff fallback hides in.
    {
        ASSERT_TRUE(writeShim(canon(failShim.path()),
            QStringLiteral(
                "case \"$*\" in\n"
                "  *is-inside-work-tree*) echo true; exit 0;;\n"
                "  *rev-parse*) echo 0123456789abcdef0123456789abcdef01234567; exit 0;;\n"
                "  *diff*) echo boom >&2; exit 129;;\n"
                "  *) exit 0;;\n"
                "esac\n")));
        PathGuard path;
        path.prepend(canon(failShim.path()));
        expectRefusal(callLint(repo, since(QStringLiteral("HEAD"))), "git_failed",
                      "since:HEAD, diff exits non-zero");
    }

    // staged in a repository with no commit and one staged spec → ok, no base
    // commit, every finding in the diff.
    {
        QJsonObject q;
        q[QStringLiteral("staged")] = true;
        const QJsonObject r = callLint(noCommit, q);
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r).toStdString();
        ASSERT_TRUE(r.contains(QStringLiteral("base_commit")))
            << "staged run must report base_commit: " << dump(r).toStdString();
        EXPECT_TRUE(r.value(QStringLiteral("base_commit")).isNull())
            << "no commit yet, so base_commit is null: " << dump(r).toStdString();
        const QJsonArray fs = r.value(QStringLiteral("findings")).toArray();
        EXPECT_GE(fs.size(), 1) << dump(r).toStdString();
        for (const auto &v : fs) {
            EXPECT_TRUE(v.toObject().value(QStringLiteral("in_diff")).toBool())
                << "every finding of a staged new file is in_diff: "
                << dump(v.toObject()).toStdString();
        }
    }
}

// Why this exists: a scoped run that drops out-of-diff findings without
// accounting for them is a different check that has not been run, and one that
// reads the working tree under `staged` reports lines that are not the ones
// being committed (ANTS-5537).
//
// INV-15 — a scoped envelope holds in-diff findings only and accounts for the
// rest; under staged the index copy is the one checked.
TEST(SpecLintVerb, Ants5537ScopedEnvelope) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp.path());
    const QString specPath = root + QLatin1Char('/') + kSpecRel;
    ASSERT_TRUE(makeRepo(root, twoUntested()));
    QString head;
    ASSERT_TRUE(gitRun(root, {QStringLiteral("rev-parse"), QStringLiteral("HEAD")}, &head));
    ASSERT_EQ(head.size(), 40);

    const auto sumOf = [](const QJsonObject &o) {
        int n = 0;
        for (auto it = o.begin(); it != o.end(); ++it) n += it.value().toInt();
        return n;
    };

    // --- since:HEAD after rewording INV-2's body (spec line 6) -------------
    ASSERT_TRUE(writeText(specPath, twoUntested(QStringLiteral("second rule, reworded."))));
    {
        QJsonObject q;
        q[QStringLiteral("since")] = QStringLiteral("HEAD");
        const QJsonObject r = callLint(root, q);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r).toStdString();

        const QJsonArray noTest = findingsOfKind(r, "invariant_no_test");
        ASSERT_EQ(noTest.size(), 1) << dump(r).toStdString();
        EXPECT_EQ(noTest.at(0).toObject().value(QStringLiteral("line")).toInt(), 6)
            << "the one in-diff finding is INV-2's";
        EXPECT_TRUE(noTest.at(0).toObject().value(QStringLiteral("in_diff")).toBool());

        const QJsonObject counts = r.value(QStringLiteral("counts")).toObject();
        const QJsonObject in     = r.value(QStringLiteral("counts_in_diff")).toObject();
        const QJsonObject out    = r.value(QStringLiteral("counts_out_of_diff")).toObject();
        EXPECT_EQ(counts.value(QStringLiteral("invariant_no_test")).toInt(), 2)
            << "counts is the full scan, as today";
        EXPECT_EQ(in.value(QStringLiteral("invariant_no_test")).toInt(), 1);
        EXPECT_EQ(out.value(QStringLiteral("invariant_no_test")).toInt(), 1);
        QSet<QString> kinds;
        for (const QString &k : counts.keys()) kinds.insert(k);
        for (const QString &k : in.keys()) kinds.insert(k);
        for (const QString &k : out.keys()) kinds.insert(k);
        for (const QString &k : std::as_const(kinds))
            EXPECT_EQ(in.value(k).toInt() + out.value(k).toInt(), counts.value(k).toInt())
                << "in + out must equal counts for kind " << k.toStdString();
        EXPECT_EQ(r.value(QStringLiteral("findings_total")).toInt(), sumOf(in))
            << "findings_total is the sum of counts_in_diff";
        EXPECT_EQ(r.value(QStringLiteral("findings")).toArray().size(), sumOf(in))
            << "findings[] holds in-diff findings only";
        EXPECT_EQ(r.value(QStringLiteral("since")).toString(), QStringLiteral("HEAD"));
        EXPECT_EQ(r.value(QStringLiteral("base_commit")).toString(), head);
        const QJsonObject stamped = r.value(QStringLiteral("stamped")).toObject();
        ASSERT_TRUE(stamped.contains(kSpecRel)) << "stamped names every checked doc: "
                                                << dump(r).toStdString();
        EXPECT_FALSE(stamped.value(kSpecRel).toBool());
    }

    // --- staged:true: stage the edit, then add an UNSTAGED blank line above
    // INV-1 on disk. The index copy is what will be committed.
    ASSERT_TRUE(gitRun(root, {QStringLiteral("add"), kSpecRel}));
    ASSERT_TRUE(writeText(specPath,
        QStringLiteral("# ANTS-1 — a spec\n"
                       "\n"
                       "## 3. Invariants\n"
                       "\n"
                       "\n"   // the unstaged blank line: INV-1 is now line 6 on disk
                       "- **INV-1** — first rule.\n"
                       "- **INV-2** — second rule, reworded.\n")));
    {
        QJsonObject q;
        q[QStringLiteral("staged")] = true;
        const QJsonObject r = callLint(root, q);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r).toStdString();

        const QJsonArray noTest = findingsOfKind(r, "invariant_no_test");
        ASSERT_EQ(noTest.size(), 1) << dump(r).toStdString();
        EXPECT_EQ(noTest.at(0).toObject().value(QStringLiteral("line")).toInt(), 6)
            << "INV-2's line in the INDEX copy (6), not on disk (7)";
        EXPECT_EQ(r.value(QStringLiteral("line_count")).toObject()
                      .value(kSpecRel).toInt(), 6)
            << "line_count is the index copy's";
        EXPECT_TRUE(r.value(QStringLiteral("staged")).toBool());
        EXPECT_FALSE(r.contains(QStringLiteral("since")));
        EXPECT_EQ(r.value(QStringLiteral("base_commit")).toString(), head)
            << "under staged, base_commit is HEAD";
    }
}

// Why this exists: git names diff paths, and `:<path>`, from the repository
// top, while the walk names documents from the project root. Every other
// fixture here makes the two the same directory, so dropping `--relative`
// survived the ANTS-5537 mutation run: a project in a subdirectory would have
// matched no document and reported every finding out of the diff, which reads
// as a clean edit.
//
// INV-15 — the scoped run holds in-diff findings, with the project root one
// directory below the repository top, under both `since` and `staged`.
TEST(SpecLintVerb, Ants5537ProjectRootBelowRepoTop) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString top = canon(tmp.path());
    const QString root = top + QStringLiteral("/sub");
    const QString specPath = root + QLatin1Char('/') + kSpecRel;
    ASSERT_TRUE(gitRun(top, {QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(writeText(specPath, twoUntested()));
    ASSERT_TRUE(gitRun(top, {QStringLiteral("add"), QStringLiteral("-A")}));
    ASSERT_TRUE(gitRun(top, {QStringLiteral("commit"), QStringLiteral("-q"),
                             QStringLiteral("-m"), QStringLiteral("x")}));
    ASSERT_TRUE(writeText(specPath, twoUntested(QStringLiteral("second rule, reworded."))));

    const auto expectInv2Only = [](const QJsonObject &r, const char *arm) {
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << arm << ": " << dump(r).toStdString();
        EXPECT_EQ(r.value(QStringLiteral("checked_docs")).toArray().size(), 1)
            << arm << ": the walk must find the spec under the project root";
        const QJsonArray noTest = findingsOfKind(r, "invariant_no_test");
        ASSERT_EQ(noTest.size(), 1) << arm << ": " << dump(r).toStdString();
        EXPECT_EQ(noTest.at(0).toObject().value(QStringLiteral("line")).toInt(), 6)
            << arm << ": the in-diff finding is INV-2's";
    };

    QJsonObject q;
    q[QStringLiteral("since")] = QStringLiteral("HEAD");
    expectInv2Only(callLint(root, q), "since:HEAD");

    ASSERT_TRUE(gitRun(top, {QStringLiteral("add"), QStringLiteral("-A")}));
    QJsonObject s;
    s[QStringLiteral("staged")] = true;
    expectInv2Only(callLint(root, s), "staged:true");
}

// ANTS-6650 — the scoped run reads git's a/ and b/ headers. A repository with
// diff.mnemonicPrefix=true prints c/ and w/ in their place unless the verb
// asks for a/ and b/, and the spec then matched no document: its edit read as
// out of the diff.
TEST(SpecLintVerb, Ants6650ScopedRunIgnoresUserDiffPrefixes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp.path());
    ASSERT_TRUE(makeRepo(root, twoUntested()));
    ASSERT_TRUE(gitRun(root, {QStringLiteral("config"), QStringLiteral("diff.mnemonicPrefix"),
                              QStringLiteral("true")}));
    ASSERT_TRUE(writeText(root + QLatin1Char('/') + kSpecRel,
                          twoUntested(QStringLiteral("second rule, reworded."))));

    QJsonObject q;
    q[QStringLiteral("since")] = QStringLiteral("HEAD");
    const QJsonObject r = callLint(root, q);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r).toStdString();
    const QJsonArray noTest = findingsOfKind(r, "invariant_no_test");
    ASSERT_EQ(noTest.size(), 1) << "the edit to INV-2 was not seen as in the diff: "
                                << dump(r).toStdString();
    EXPECT_EQ(noTest.at(0).toObject().value(QStringLiteral("line")).toInt(), 6);
}

// ANTS-4890 — the verb reads `spec_test_clause_coverage` from the project's
// .ants/project.json on every call, so INV-2, whose *Test:* clause names its
// test, is reported only until the project opts in.
TEST(SpecLintVerb, Ants4890ProjectSwitchReachesTheEngine) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp.path());
    ASSERT_TRUE(writeText(
        root + QLatin1Char('/') + kSpecRel,
        QStringLiteral("# ANTS-1 — a spec\n\n## 3. Invariants\n\n"
                       "- **INV-1** — a. *Test:* x → y.\n"
                       "- **INV-2** — b. *Test:* x → z.\n\n"
                       "## 6. Tests\n\nINV-1 is covered by the fixture.\n")));

    const QJsonObject before = callLint(root);
    EXPECT_EQ(findingsOfKind(before, "test_coverage_gap").size(), 1)
        << "the default compares the Tests section's id list: "
        << dump(before).toStdString();

    ASSERT_TRUE(writeText(root + QStringLiteral("/.ants/project.json"),
                          QStringLiteral("{\"spec_test_clause_coverage\":true}")));
    const QJsonObject after = callLint(root);
    EXPECT_EQ(findingsOfKind(after, "test_coverage_gap").size(), 0)
        << "the switch was not read: " << dump(after).toStdString();
}

// ANTS-5511 — the header block. Each finding is checked against a document that
// is otherwise conforming, so a kind firing elsewhere fails the exact-set test.
namespace {

const char *kCleanHeader =
    "# ANTS-1 — header\n"
    "\n"
    "**Status:** accepted (2026-10-30).\n"
    "**Kind:** implement.\n"
    "**Source:** ROADMAP ANTS-1 (user-request-2026-10-30).\n"
    "\n"
    "**Layman:** One plain sentence.\n"
    "\n"
    "## 3. Invariants\n"
    "\n"
    "- **INV-1** — a. *Test:* `tests/features/spec_lint/`\n";

QStringList headerKinds(const QString &doc, const QString &file = QStringLiteral("ANTS-1-x.md")) {
    QStringList kinds;
    SpecLint::Options opts;
    opts.laymanRequired = true;
    for (const auto &f : SpecLint::check(doc, file, opts).findings)
        if (f.kind.startsWith(QLatin1String("header_")) ||
            f.kind == QLatin1String("filename_id_mismatch") ||
            f.kind == QLatin1String("duplicate_invariant"))
            kinds.append(f.kind);
    return kinds;
}

QString withLine(const char *from, const char *to) {
    QString doc = QString::fromUtf8(kCleanHeader);
    const QString needle = QString::fromUtf8(from);
    EXPECT_TRUE(doc.contains(needle)) << from;
    return doc.replace(needle, QString::fromUtf8(to));
}

}  // namespace

TEST(SpecLintVerb, Ants5511CleanHeaderHasNoFindings) {
    EXPECT_EQ(headerKinds(QString::fromUtf8(kCleanHeader)), QStringList{});
}

TEST(SpecLintVerb, Ants5511StatusVocabulary) {
    const QStringList unknown{QStringLiteral("header_status_unknown")};
    for (const char *ok : {"spec draft (2026-10-30).", "accepted, cold-eyes loops 1 + 2 folded (2026-10-30).",
                           "implemented (2026-10-30).", "shipped 0.7.1 (2026-10-30).",
                           "**Implemented** (2026-10-30).", "superseded (2026-10-30).",
                           "**considered / shelved (2026-10-30)", "v1 (2026-10-30).",
                           "not started", "in progress", "done (2026-10-30)."}) {
        const QString line = QStringLiteral("**Status:** ") + QString::fromUtf8(ok) + QLatin1Char('\n');
        EXPECT_EQ(headerKinds(withLine("**Status:** accepted (2026-10-30).\n", line.toUtf8().constData())),
                  QStringList{}) << ok;
    }
    for (const char *bad : {"in flight (2026-10-30).", "implementing", "spec, ship-ready.",
                            "draft", "accepted2", "\xF0\x9F\x93\x8B planned"}) {
        const QString line = QStringLiteral("**Status:** ") + QString::fromUtf8(bad) + QLatin1Char('\n');
        EXPECT_EQ(headerKinds(withLine("**Status:** accepted (2026-10-30).\n", line.toUtf8().constData())),
                  unknown) << bad;
    }
}

TEST(SpecLintVerb, Ants5511KindTaxonomy) {
    EXPECT_EQ(headerKinds(withLine("**Kind:** implement.", "**Kind:** Review-Fix")), QStringList{});
    EXPECT_EQ(headerKinds(withLine("**Kind:** implement.", "**Kind:** process.")),
              QStringList{QStringLiteral("header_kind_unknown")});
}

// ANTS-6652 — trailing punctuation is not part of the kind, as it is not part
// of the Status word: only a full stop used to be dropped.
TEST(SpecLintVerb, Ants6652KindDropsTrailingPunctuation) {
    for (const char *ok : {"**Kind:** feature,", "**Kind:** feature;",
                           "**Kind:** review-fix:", "**Kind:** fix."})
        EXPECT_EQ(headerKinds(withLine("**Kind:** implement.", ok)), QStringList{}) << ok;
    EXPECT_EQ(headerKinds(withLine("**Kind:** implement.", "**Kind:** process,")),
              QStringList{QStringLiteral("header_kind_unknown")});
}

// A value may wrap onto the next line, as the parser reads it; only a field with
// nothing under it is empty.
TEST(SpecLintVerb, Ants5511EmptyField) {
    EXPECT_EQ(headerKinds(withLine("**Source:** ROADMAP ANTS-1 (user-request-2026-10-30).",
                                   "**Source:**")),
              QStringList{QStringLiteral("header_field_empty")});
    EXPECT_EQ(headerKinds(withLine("**Source:** ROADMAP ANTS-1 (user-request-2026-10-30).",
                                   "**Source:**\nROADMAP ANTS-1.")),
              QStringList{});
}

// ANTS-6972 — a wrapped value that starts `**bold**` or `#tag` is a value, as
// SpecParse::headerField reads it; a `**Field:**` marker or a heading is not.
TEST(SpecLintVerb, Ants6972WrappedValueReadsAsTheParserReadsIt) {
    const char *from = "**Source:** ROADMAP ANTS-1 (user-request-2026-10-30).";
    for (const char *wrapped : {"**Source:**\n**ROADMAP** ANTS-1.",
                                "**Source:**\n#ANTS-1 request."}) {
        const QString doc = withLine(from, wrapped);
        const QStringList lines = doc.split(QLatin1Char('\n'));
        EXPECT_FALSE(SpecParse::headerField(lines, QStringLiteral("Source"))
                         .value.isEmpty())
            << "fixture premise: the parser reads a value: " << wrapped;
        EXPECT_EQ(headerKinds(doc), QStringList{}) << wrapped;
    }
    for (const char *empty : {"**Source:**\n**Owner:** someone.",
                              "**Source:**\n# a heading"})
        EXPECT_EQ(headerKinds(withLine(from, empty)),
                  QStringList{QStringLiteral("header_field_empty")}) << empty;
}

// ANTS-7114 — a wrapped value line starting `#tag` keeps the field open, as
// SpecParse::endsFieldValue reads it, so a Layman line after it is absorbed.
TEST(SpecLintVerb, Ants7114HashTagLineKeepsTheFieldOpen) {
    EXPECT_EQ(headerKinds(withLine("(user-request-2026-10-30).\n\n**Layman:**",
                                   "(user-request-2026-10-30),\n#ANTS-1 request.\nLayman:")),
              QStringList{QStringLiteral("header_layman_absorbed")});
}

// A plain `Layman:` line counts too: the standards name the sentence, not one
// markup for it. A field in a fenced example says nothing about the document.
TEST(SpecLintVerb, Ants5511LaymanLine) {
    EXPECT_EQ(headerKinds(withLine("**Layman:** One plain sentence.", "Layman: One plain sentence.")),
              QStringList{});
    EXPECT_EQ(headerKinds(withLine("**Layman:** One plain sentence.\n", "")),
              QStringList{QStringLiteral("header_layman_missing")});
    EXPECT_EQ(headerKinds(withLine("**Layman:** One plain sentence.\n",
                                   "```\n**Layman:** an example.\n**Kind:** nonsense\n```\n")),
              QStringList{QStringLiteral("header_layman_missing")});
}

// ANTS-6316 — a prose Layman line with no blank line above it is read as part of
// the header field it follows (spec-format.md § 5.6). The line is named, and it
// still counts as present. A field value that only mentions the word is not one.
TEST(SpecLintVerb, Ants6316LaymanLineAbsorbedIntoAField) {
    const QString absorbed = withLine("(user-request-2026-10-30).\n\n**Layman:**",
                                      "(user-request-2026-10-30).\nLayman:");
    EXPECT_EQ(headerKinds(absorbed), QStringList{QStringLiteral("header_layman_absorbed")});
    SpecLint::Options opts;
    opts.laymanRequired = true;
    for (const auto &f : SpecLint::check(absorbed, QStringLiteral("ANTS-1-x.md"), opts).findings)
        if (f.kind == QLatin1String("header_layman_absorbed")) { EXPECT_EQ(f.line, 6); }

    // Under a wrapped value the line is still inside the field.
    EXPECT_EQ(headerKinds(withLine("(user-request-2026-10-30).\n\n**Layman:**",
                                   "(user-request-2026-10-30),\nsecond line.\nLayman:")),
              QStringList{QStringLiteral("header_layman_absorbed")});
    EXPECT_EQ(headerKinds(withLine("(user-request-2026-10-30).\n",
                                   "(user-request-2026-10-30),\nwritten for a layman reader.\n")),
              QStringList{});
    EXPECT_EQ(headerKinds(withLine("**Layman:** One plain sentence.", "Layman: One plain sentence.")),
              QStringList{});
}

// The engine asks for a Layman line only where the check is on.
TEST(SpecLintVerb, Ants5511LaymanCheckOffByDefault) {
    for (const QString &doc : {withLine("**Layman:** One plain sentence.\n", ""),
                               withLine("(user-request-2026-10-30).\n\n**Layman:**",
                                        "(user-request-2026-10-30).\nLayman:")}) {
        for (const auto &f : SpecLint::check(doc, QStringLiteral("ANTS-1-x.md"), {}).findings)
            EXPECT_FALSE(f.kind.startsWith(QLatin1String("header_layman")))
                << f.kind.toStdString();
    }
}

TEST(SpecLintVerb, Ants5511FilenameId) {
    const QString doc = QString::fromUtf8(kCleanHeader);
    EXPECT_EQ(headerKinds(doc, QStringLiteral("docs/specs/ANTS-1.md")), QStringList{});
    EXPECT_EQ(headerKinds(doc, QStringLiteral("docs/specs/ANTS-1-topic.md")), QStringList{});
    EXPECT_EQ(headerKinds(doc, QStringLiteral("docs/specs/ANTS-12.md")),
              QStringList{QStringLiteral("filename_id_mismatch")});
    // A file named for no id has nothing to disagree with.
    EXPECT_EQ(headerKinds(doc, QStringLiteral("docs/specs/design.md")), QStringList{});
}

TEST(SpecLintVerb, Ants5511DuplicateInvariant) {
    const QString doc = QString::fromUtf8(kCleanHeader) +
        QStringLiteral("- **INV-1** — again. *Test:* `tests/features/spec_lint/`\n");
    const SpecLint::Result r = SpecLint::check(doc, QStringLiteral("ANTS-1.md"), {});
    int dupes = 0;
    for (const auto &f : r.findings) {
        if (f.kind != QLatin1String("duplicate_invariant")) continue;
        ++dupes;
        EXPECT_EQ(f.line, 12);
    }
    EXPECT_EQ(dupes, 1);
}

// A scoped run reports a header finding when its line was touched, and a missing
// Layman only on a new or stamped document, since no line of an old one caused it.
TEST(SpecLintVerb, Ants5511ScopedRun) {
    const QString doc = withLine("**Kind:** implement.", "**Kind:** process.");
    SpecLint::Options opts;
    opts.laymanRequired = true;
    opts.diff.active = true;
    SpecLint::Result r = SpecLint::check(doc, QStringLiteral("ANTS-1.md"), opts);
    auto inDiffOf = [&r](const char *kind) {
        for (const auto &f : r.findings)
            if (f.kind == QLatin1String(kind))
                return f.extra.value(QStringLiteral("in_diff")).toBool();
        ADD_FAILURE() << kind << " not reported";
        return false;
    };
    EXPECT_FALSE(inDiffOf("header_kind_unknown"));
    opts.diff.touched.insert(4);
    r = SpecLint::check(doc, QStringLiteral("ANTS-1.md"), opts);
    EXPECT_TRUE(inDiffOf("header_kind_unknown"));

    const QString noLayman = withLine("**Layman:** One plain sentence.\n", "");
    r = SpecLint::check(noLayman, QStringLiteral("ANTS-1.md"), opts);
    EXPECT_FALSE(inDiffOf("header_layman_missing"));
    opts.diff.fileNew = true;
    r = SpecLint::check(noLayman, QStringLiteral("ANTS-1.md"), opts);
    EXPECT_TRUE(inDiffOf("header_layman_missing"));
}

// Both verbs turn the Layman check on; the engine's default is off.
TEST(SpecLintVerb, Ants5511LaymanReachesTheVerb) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp.path());
    ASSERT_TRUE(writeText(root + QLatin1Char('/') + kSpecRel,
                          QStringLiteral("# ANTS-1 — a spec\n\n## 3. Invariants\n")));
    const QJsonObject r = callLint(root);
    EXPECT_EQ(findingsOfKind(r, "header_layman_missing").size(), 1)
        << dump(r).toStdString();

    // doc_lint is not exercised above; it shares spec_lint's options builder.
    const std::string rc = ants_test::slurpRemoteControl();
    EXPECT_NE(ants_test::slurpFunctionBody(rc, "RemoteControl::cmdDocLint(")
                  .find("opts.spec = specLintProjectOptions("),
              std::string::npos)
        << "doc_lint builds its own options";
    EXPECT_NE(ants_test::slurpFunctionBody(rc, "SpecLint::Options specLintProjectOptions(")
                  .find("opts.laymanRequired = true;"),
              std::string::npos)
        << "the shared spec-lint options leave the Layman check off";
}

// ANTS-5554 — a mistyped path must never read as a clean run: every document
// checker that takes a path refuses one naming nothing, and still checks one
// that exists. doc_lint's staged form is exempt: a staged-only path is absent
// from disk by design.
TEST(SpecLintVerb, Ants5554MissingPathRefusesNotFound) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(QDir(tmp.path()).mkpath(QStringLiteral("docs")));
    ASSERT_TRUE(writeText(tmp.path() + QStringLiteral("/docs/real.md"),
                          QStringLiteral("# Real\n\nText.\n")));
    const QString missing = QStringLiteral("docs/no-such-file.md");
    const QString real = QStringLiteral("docs/real.md");
    const auto args = [&](const QString &path) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("path")] = path;
        return req;
    };
    RemoteControl rc(nullptr);
    const struct {
        const char *verb;
        QJsonDocument (RemoteControl::*call)(const QJsonObject &);
    } verbs[] = {
        {"spec_lint", &RemoteControl::cmdSpecLint},
        {"doc_lint", &RemoteControl::cmdDocLint},
        {"doc_integrity", &RemoteControl::cmdDocIntegrity},
        {"doc_symbols", &RemoteControl::cmdDocSymbols},
        {"doc_dedup", &RemoteControl::cmdDocDedup},
    };
    for (const auto &v : verbs) {
        expectRefusal((rc.*v.call)(args(missing)).object(), "not_found", v.verb);
        const QJsonObject ok = (rc.*v.call)(args(real)).object();
        EXPECT_TRUE(ok.value(QStringLiteral("ok")).toBool()) << v.verb << ": " << dump(ok).toStdString();
    }

    expectRefusal(rc.cmdDocCitations(args(missing)).object(), "not_found", "doc_citations");
    EXPECT_TRUE(rc.cmdDocCitations(args(real)).object().value(QStringLiteral("ok")).toBool());

    // One missing entry in doc_integrity's list refuses too, and names it.
    QJsonObject many;
    many[QStringLiteral("caller_cwd")] = tmp.path();
    many[QStringLiteral("paths")] = QJsonArray{real, missing};
    const QJsonObject listed = rc.cmdDocIntegrity(many).object();
    expectRefusal(listed, "not_found", "doc_integrity paths");
    EXPECT_TRUE(listed.value(QStringLiteral("error")).toString().contains(missing));

    QJsonObject stagedReq = args(missing);
    stagedReq[QStringLiteral("staged")] = true;
    EXPECT_NE(rc.cmdDocLint(stagedReq).object().value(QStringLiteral("code")).toString(),
              QStringLiteral("not_found"));
}

// ANTS-7816 — doc_lint's skipped[] and check_errors[] are present when empty:
// the handler's reply, before the dispatcher's fields and compaction.
TEST(SpecLintVerb, Ants7816DocLintListsEmptySkippedAndCheckErrors) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(QDir(tmp.path()).mkpath(QStringLiteral("docs")));
    ASSERT_TRUE(writeText(tmp.path() + QStringLiteral("/docs/real.md"),
                          QStringLiteral("# Real\n\nText.\n")));
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("path")] = QStringLiteral("docs/real.md");
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdDocLint(req).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r).toStdString();
    for (const char *key : {"skipped", "check_errors"}) {
        const QJsonValue v = r.value(QLatin1String(key));
        EXPECT_TRUE(v.isArray()) << key << ": " << dump(r).toStdString();
        EXPECT_TRUE(v.toArray().isEmpty()) << key << ": " << dump(r).toStdString();
    }
}

// ANTS-7071 — a scoped run hands the builder its in-diff findings and the
// rest separately. `counts` covers the whole scan, so a before/after
// comparison is not shrunk by the scope, and the two split keys add up to it.
TEST(SpecLintVerb, Ants7071ScopedCountsCoverTheWholeScan) {
    const auto finding = [](const char *kind, const char *file) {
        DocFinding::Finding f;
        f.verb    = QStringLiteral("spec_lint");
        f.kind    = QString::fromLatin1(kind);
        f.file    = QString::fromLatin1(file);
        f.message = QStringLiteral("m");
        return f;
    };
    const QJsonObject o = RemoteControl::specLintBuildResponse(
        {.findings = {finding("invariant_no_test", "docs/specs/A.md")},
         .surfaces = {0, false},
         .outOfDiff = QList<DocFinding::Finding>{
             finding("invariant_no_test", "docs/specs/B.md"),
             finding("missing_section", "docs/specs/B.md")}});

    EXPECT_EQ(o.value(QStringLiteral("findings")).toArray().size(), 1)
        << "findings[] emits the in-diff findings only";
    const QJsonObject all = o.value(QStringLiteral("counts")).toObject();
    EXPECT_EQ(all.value(QStringLiteral("invariant_no_test")).toInt(), 2);
    EXPECT_EQ(all.value(QStringLiteral("missing_section")).toInt(), 1);
    const QJsonObject in = o.value(QStringLiteral("counts_in_diff")).toObject();
    EXPECT_EQ(in.value(QStringLiteral("invariant_no_test")).toInt(), 1);
    EXPECT_FALSE(in.contains(QStringLiteral("missing_section")));
    const QJsonObject out =
        o.value(QStringLiteral("counts_out_of_diff")).toObject();
    EXPECT_EQ(out.value(QStringLiteral("invariant_no_test")).toInt(), 1);
    EXPECT_EQ(out.value(QStringLiteral("missing_section")).toInt(), 1);

    const QJsonObject unscoped = RemoteControl::specLintBuildResponse(
        {.findings = {finding("invariant_no_test", "docs/specs/A.md")},
         .surfaces = {0, false}});
    EXPECT_FALSE(unscoped.contains(QStringLiteral("counts_in_diff")))
        << "an unscoped run emits no split";
    EXPECT_FALSE(unscoped.contains(QStringLiteral("counts_out_of_diff")));
}

// ANTS-7921 — specs older than the format flood a run with missing_section, and
// the mark that exempts one was named only in the tool text.
TEST(SpecLintVerb, Ants7921ManyOldSpecsNameTheMark) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp.path());
    ASSERT_TRUE(writeText(
        root + QStringLiteral("/docs/standards/spec-format.md"),
        QStringLiteral("# Spec format\n\n<!-- required-sections -->\n```\n"
                       "## 1. Problem\n## 2. Surface\n```\n")));
    const auto writeOld = [&](int n, const QString &mark = {}) {
        return writeText(root + QStringLiteral("/docs/specs/OLD-%1.md").arg(n),
                         QStringLiteral("# OLD — a spec\n\n%1Prose.\n").arg(mark));
    };
    const QString mark = QStringLiteral("<!-- spec-lint: no-required-sections -->");
    for (int n = 1; n <= 4; ++n) ASSERT_TRUE(writeOld(n));
    EXPECT_FALSE(callLint(root).contains(QStringLiteral("missing_section_hint")));

    ASSERT_TRUE(writeOld(5));
    const QJsonObject r = callLint(root);
    EXPECT_TRUE(r.value(QStringLiteral("missing_section_hint")).toString().contains(mark))
        << dump(r).toStdString();

    // The mark works: a marked spec stops counting.
    ASSERT_TRUE(writeOld(5, mark + QStringLiteral("\n\n")));
    EXPECT_FALSE(callLint(root).contains(QStringLiteral("missing_section_hint")));
}

// ANTS-5017 — a spec whose own folder holds a test_* file is that test's
// contract, so its invariants need no *Test:* clause. The reply names the file.
TEST(SpecLintVerb, Ants5017TestBesideTheSpecIsItsSurface) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp.path());
    const QString spec = QStringLiteral(
        "# A feature\n\n## Invariants\n\n- **INV-1** — a.\n- **INV-2** — b.\n");
    ASSERT_TRUE(writeText(root + QStringLiteral("/tests/features/with_test/spec.md"), spec));
    ASSERT_TRUE(writeText(root + QStringLiteral("/tests/features/with_test/test_with_test.cpp"),
                          QStringLiteral("int x;\n")));
    ASSERT_TRUE(writeText(root + QStringLiteral("/tests/features/bare/spec.md"), spec));

    const QJsonObject r = callLint(root, {{QStringLiteral("path"),
                                           QStringLiteral("tests/features")}});
    const auto found = findingsOfKind(r, "invariant_no_test");
    EXPECT_EQ(found.size(), 2) << dump(r).toStdString();
    EXPECT_EQ(dump(r).count(QStringLiteral("tests/features/with_test/test_with_test.cpp")), 1)
        << dump(r).toStdString();
    EXPECT_EQ(r.value(QStringLiteral("sibling_tests")).toObject(),
              (QJsonObject{{QStringLiteral("tests/features/with_test/spec.md"),
                            QStringLiteral("tests/features/with_test/test_with_test.cpp")}}));

    // doc_lint runs the same check with the same rule.
    ASSERT_TRUE(writeText(root + QStringLiteral("/docs/specs/pair/spec.md"), spec));
    ASSERT_TRUE(writeText(root + QStringLiteral("/docs/specs/pair/test_pair.py"),
                          QStringLiteral("x = 1\n")));
    RemoteControl rc(nullptr);
    const QJsonObject d = rc.cmdDocLint(
        {{QStringLiteral("caller_cwd"), root},
         {QStringLiteral("path"), QStringLiteral("docs/specs/pair/spec.md")},
         {QStringLiteral("checks"), QJsonArray{QStringLiteral("spec_lint")}}}).object();
    EXPECT_TRUE(findingsOfKind(d, "invariant_no_test").isEmpty()) << dump(d).toStdString();
}

// ANTS-5017 — only a test SOURCE beside a spec stands in for its test clauses:
// a document or data file named test_* hides nothing.
TEST(SpecLintVerb, Ants5017OnlyASourceFileIsASiblingTest) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp.path());
    ASSERT_TRUE(writeText(root + QStringLiteral("/docs/specs/spec.md"),
                          QStringLiteral("# A\n\n## Invariants\n\n- **INV-1** — a.\n")));
    for (const char *name : {"test_plan.md", "TEST_STRATEGY.md", "test_data.json", "Test_x.cpp"})
        ASSERT_TRUE(writeText(root + QStringLiteral("/docs/specs/") + QLatin1String(name),
                              QStringLiteral("x\n")));
    const auto run = [&] {
        return callLint(root, {{QStringLiteral("path"), QStringLiteral("docs/specs/spec.md")}});
    };
    const QJsonObject r = run();
    EXPECT_EQ(findingsOfKind(r, "invariant_no_test").size(), 1) << dump(r).toStdString();
    EXPECT_FALSE(r.contains(QStringLiteral("sibling_tests")));
    ASSERT_TRUE(writeText(root + QStringLiteral("/docs/specs/test_x.py"), QStringLiteral("x = 1\n")));
    EXPECT_TRUE(findingsOfKind(run(), "invariant_no_test").isEmpty());
}
