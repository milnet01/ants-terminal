// Feature-conformance test for the apply_edits MCP tool (ANTS-2022).
// Behavioural invariants exercise the pure ApplyEdits::applyToContent
// helper; wiring invariants source-scrape the registration sites.
// See spec.md + docs/specs/ANTS-2022-apply-edits-mcp-tool-n.md.

#include "../../_support/expect.h"
#include "applyedits.h"
#include "remotecontrol.h"

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include "../../_support/testfiles.h"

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

ANTS_TEST_SCOPE();

// W1 — wiring across the registration sites.
TEST(McpApplyEdits, WiringContract) {
    expect_reset();
    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string mwCpp = ants_test::slurpMainWindow();
    // Scoped to this verb: other verbs validate paths and write atomically too.
    const std::string handler =
        ants_test::slurpFunctionBody(rcCpp, "RemoteControl::cmdApplyEdits");
    const std::string contract =
        ants_test::slurpFunctionBody(ciCpp, "ClaudeIntegration::callerCwdContractFor");
    const std::string::size_type row = contract.find("\"apply_edits\"");

    expect(ants_test::contains(rcHdr, "cmdApplyEdits(const QJsonObject &req)"), "W1 decl",
           "remotecontrol.h missing cmdApplyEdits declaration");
    expect(ants_test::contains(handler, "ApplyEdits::applyToContent"),
           "W1 impl", "remotecontrol.cpp cmdApplyEdits must call ApplyEdits::applyToContent");
    expect(ants_test::contains(handler, "validatePath"),
           "W1 pathvalidation", "cmdApplyEdits must validate each path arg");
    expect(ants_test::contains(handler, "QSaveFile") && ants_test::contains(handler, "fsyncParentDir"),
           "W1 atomic", "cmdApplyEdits must write atomically (QSaveFile + fsyncParentDir)");
    expect(ants_test::contains(ciCpp, "\"apply_edits\""), "W1 schema",
           "claudeintegration.cpp missing apply_edits registration");
    expect(row != std::string::npos && ants_test::contains(contract.substr(row, 100), "C::Required"),
           "W1 Required", "apply_edits must be callerCwdContractFor → Required");
    expect(ants_test::contains(ciCpp, "\"edits\""), "W1 prop edits",
           "apply_edits schema missing the edits property");
    expect(ants_test::contains(ants_test::regionBetween(mwCpp, "registerToolProvider(\"apply_edits\"",
                                        "registerToolProvider("),
               "cmdApplyEdits"), "W1 dispatch",
           "mainwindow.cpp must register apply_edits → cmdApplyEdits");
    EXPECT_EQ(0, expect_failures());
}

// B1 — unique / absent / duplicate `old` (INV-1).
TEST(McpApplyEdits, UniqueAbsentDuplicate) {
    // Unique → applied.
    auto u = ApplyEdits::applyToContent("alpha beta gamma", "beta", "BETA", false);
    EXPECT_TRUE(u.applied);
    EXPECT_EQ(u.replacements, 1);
    EXPECT_EQ(u.newContents, "alpha BETA gamma");

    // Absent → not_found.
    auto a = ApplyEdits::applyToContent("alpha beta", "zeta", "Z", false);
    EXPECT_FALSE(a.applied);
    EXPECT_EQ(a.skipReason, "not_found");

    // Duplicate without replace_all → ambiguous.
    auto d = ApplyEdits::applyToContent("x x x", "x", "y", false);
    EXPECT_FALSE(d.applied);
    EXPECT_EQ(d.skipReason, "ambiguous");
}

// ANTS-4418 — a `not_found` caused by whitespace-only drift names the line.
// The reported case verbatim: `old` was copied from a workspace_search result
// and differed from the file only in the run-length of interior spaces, because
// the file aligns a trailing-comment column. `not_found` alone is equally
// consistent with "the text is gone", "wrong file" and "you are one space out",
// and this is the verb where the third is most likely — while its siblings
// (read_region section-mode, roadmap_log bullet locators) already return
// `candidates` on a miss.
TEST(McpApplyEdits, Ants4418WhitespaceNearMissNamesTheLine) {
    const QString file =
        QStringLiteral("#!/bin/sh\n"
                       "python3 tools/verify_watch.py     # INV-32: check\n"
                       "echo done\n");
    // Three interior spaces where the file has five.
    const auto r = ApplyEdits::applyToContent(
        file,
        QStringLiteral("python3 tools/verify_watch.py   # INV-32: check"),
        QStringLiteral("python3 tools/verify_watch.py   # INV-33: check"),
        false);
    EXPECT_FALSE(r.applied);
    EXPECT_EQ(r.skipReason, "not_found");
    EXPECT_EQ(r.nearMissLine, 2)
        << "the whitespace-only near miss must be located, 1-based, so the "
           "start_line/end_line form is usable as the immediate retry";
    EXPECT_EQ(r.nearMissKind, "whitespace");
    EXPECT_EQ(r.nearMissText,
              QStringLiteral("python3 tools/verify_watch.py     # INV-32: check"))
        << "the reported text must be the FILE's bytes, so a caller can retry "
           "with it verbatim rather than guessing the spacing again";
}

// ANTS-4418 — the near miss is reported only when it is UNIQUE, and only for a
// whitespace difference. Two candidates cannot tell the caller which to retry,
// so naming one arbitrarily is worse than naming none; and a genuinely absent
// string must not acquire a spurious "did you mean" line.
TEST(McpApplyEdits, Ants4418NearMissOnlyWhenUniqueAndWhitespace) {
    // Two lines normalise to the same thing → no near miss.
    const auto ambiguous = ApplyEdits::applyToContent(
        QStringLiteral("a  b\na    b\n"), QStringLiteral("a b"),
        QStringLiteral("c"), false);
    EXPECT_EQ(ambiguous.skipReason, "not_found");
    EXPECT_EQ(ambiguous.nearMissLine, -1)
        << "two whitespace-equal candidates must report none";

    // Genuinely absent → no near miss.
    const auto absent = ApplyEdits::applyToContent(
        QStringLiteral("alpha\nbeta\n"), QStringLiteral("gamma"),
        QStringLiteral("g"), false);
    EXPECT_EQ(absent.skipReason, "not_found");
    EXPECT_EQ(absent.nearMissLine, -1)
        << "an absent string must not acquire a spurious near miss";

    // A difference that is NOT whitespace must not be reported as one.
    const auto typo = ApplyEdits::applyToContent(
        QStringLiteral("value = 42\n"), QStringLiteral("value = 43"),
        QStringLiteral("value = 44"), false);
    EXPECT_EQ(typo.nearMissLine, -1)
        << "a value difference is not a whitespace near miss; claiming it is "
           "would send the caller to re-copy text that is genuinely different";

    // ANTS-4723 SUPERSEDES this block's original assertion. ANTS-4418 scoped
    // the near miss to a single-line `old` and this case asserted that limit,
    // on the grounds that multi-line alignment was "a different piece of
    // work". WrapMatch is that work, and it was already written for two other
    // verbs — so the multi-line miss now reports, and the caller is told WHERE
    // rather than being left unable to tell a wrap mismatch from an absence.
    // Still a near miss, not an application: reporting is unconditional,
    // applying takes match_wrapped.
    const auto multi = ApplyEdits::applyToContent(
        QStringLiteral("one  two\nthree\n"),
        QStringLiteral("one two\nthree"), QStringLiteral("x"), false);
    EXPECT_EQ(multi.skipReason, "not_found");
    EXPECT_FALSE(multi.applied)
        << "reporting a wrapped near miss must not apply it";
    EXPECT_EQ(multi.nearMissLine, 1);
    EXPECT_EQ(multi.nearMissKind, "wrapped")
        << "a wrap mismatch must be distinguishable from a spacing one — "
           "they take different retries";

    // The uniqueness guard survives the widening: two wrapped candidates
    // cannot say which to retry, so neither is named. BOTH candidates are
    // spaced differently from the needle on purpose: give either one the
    // needle's exact spacing and the verbatim pass takes it, the wrapped pass
    // never runs, and this assertion passes without testing anything.
    const auto multiAmbiguous = ApplyEdits::applyToContent(
        QStringLiteral("one  two\nthree\nzz\none   two\nthree\n"),
        QStringLiteral("one two\nthree"), QStringLiteral("x"), false);
    EXPECT_EQ(multiAmbiguous.nearMissLine, -1)
        << "two wrapped candidates must report none, as two whitespace "
           "candidates already do";
}

// ANTS-4857 — prose re-typed with ASCII punctuation (`--` for an em dash,
// straight quotes for curly ones, `...` for an ellipsis) names the line, as a
// spacing miss does. Same uniqueness guard, single-line only, never applied.
TEST(McpApplyEdits, Ants4857PunctuationNearMissNamesTheLine) {
    const QString file = QStringLiteral(
        "# Title\n"
        "The verb refuses — it doesn’t guess…\n"
        "“Quoted” – end\n");

    const auto dash = ApplyEdits::applyToContent(
        file, QStringLiteral("The verb refuses -- it doesn't guess..."),
        QStringLiteral("x"), false);
    EXPECT_FALSE(dash.applied) << "a punctuation near miss is reported, never applied";
    EXPECT_EQ(dash.skipReason, "not_found");
    EXPECT_EQ(dash.nearMissLine, 2);
    EXPECT_EQ(dash.nearMissKind, "punctuation");
    EXPECT_EQ(dash.nearMissText,
              QStringLiteral("The verb refuses — it doesn’t guess…"));

    // A single hyphen for an en dash, straight double quotes for curly ones.
    const auto quotes = ApplyEdits::applyToContent(
        file, QStringLiteral("\"Quoted\" - end"), QStringLiteral("x"), false);
    EXPECT_EQ(quotes.nearMissLine, 3);
    EXPECT_EQ(quotes.nearMissKind, "punctuation");

    // Punctuation and spacing drift together still fold to one candidate.
    const auto both = ApplyEdits::applyToContent(
        file, QStringLiteral("\"Quoted\"  -  end"), QStringLiteral("x"), false);
    EXPECT_EQ(both.nearMissLine, 3);

    // Uniqueness: two lines folding to the same text report none.
    const auto twice = ApplyEdits::applyToContent(
        QStringLiteral("a — b\na – b\n"), QStringLiteral("a -- b"),
        QStringLiteral("x"), false);
    EXPECT_EQ(twice.nearMissLine, -1)
        << "two punctuation-equal candidates must report none";

    // A spacing-only miss keeps its own kind: the fold is a second pass.
    const auto ws = ApplyEdits::applyToContent(
        QStringLiteral("a  — b\n"), QStringLiteral("a — b"),
        QStringLiteral("x"), false);
    EXPECT_EQ(ws.nearMissKind, "whitespace");

    // A word difference is not folded away.
    const auto word = ApplyEdits::applyToContent(
        file, QStringLiteral("The verb accepts -- it doesn't guess..."),
        QStringLiteral("x"), false);
    EXPECT_EQ(word.nearMissLine, -1);
}

// ANTS-4723 — match_wrapped applies an `old` whose line breaks fall elsewhere
// than the file's. Opt-in, fallback-only, uniqueness enforced.
TEST(McpApplyEdits, Ants4723MatchWrappedOptIn) {
    const QString file = QStringLiteral("one  two\nthree\n");
    const QString wrapped = QStringLiteral("one two\nthree");

    // Default OFF — the pre-ANTS-4723 behaviour is byte-identical.
    const auto off = ApplyEdits::applyToContent(file, wrapped,
                                                QStringLiteral("x"), false);
    EXPECT_FALSE(off.applied);
    EXPECT_EQ(off.skipReason, "not_found");
    EXPECT_FALSE(off.wrappedMatch);

    // Opt in — the same call now lands, and says that it took the loose rule.
    const auto on = ApplyEdits::applyToContent(file, wrapped,
                                               QStringLiteral("x"), false, true);
    EXPECT_TRUE(on.applied);
    EXPECT_TRUE(on.wrappedMatch)
        << "a re-flowed span must never be silent";
    EXPECT_EQ(on.replacements, 1);
    EXPECT_EQ(on.newContents, "x\n");

    // FALLBACK ONLY: where an exact match exists the flag changes nothing, so
    // enabling it cannot alter a call that already succeeds.
    const auto exact = ApplyEdits::applyToContent(
        QStringLiteral("keep\nalpha\n"), QStringLiteral("alpha"),
        QStringLiteral("beta"), false, true);
    EXPECT_TRUE(exact.applied);
    EXPECT_FALSE(exact.wrappedMatch);
    EXPECT_EQ(exact.newContents, "keep\nbeta\n");

    // Uniqueness is enforced on the loose pass too — two wrapped hits are
    // ambiguous, not a licence to take the first. Neither candidate carries
    // the needle's exact spacing: an exact hit would be applied by the
    // verbatim pass and this case would pass while proving nothing.
    const auto ambiguous = ApplyEdits::applyToContent(
        QStringLiteral("one  two\nthree\nzz\none   two\nthree\n"),
        wrapped, QStringLiteral("x"), false, true);
    EXPECT_FALSE(ambiguous.applied);
    EXPECT_EQ(ambiguous.skipReason, "ambiguous");

    // A genuine absence stays absent under the flag.
    const auto absent = ApplyEdits::applyToContent(
        file, QStringLiteral("nowhere\nhere"), QStringLiteral("x"), false, true);
    EXPECT_FALSE(absent.applied);
    EXPECT_EQ(absent.skipReason, "not_found");
}

// B2 — replace_all (INV-2).
TEST(McpApplyEdits, ReplaceAll) {
    auto r = ApplyEdits::applyToContent("a.a.a", "a", "b", true);
    EXPECT_TRUE(r.applied);
    EXPECT_EQ(r.replacements, 3);
    EXPECT_EQ(r.newContents, "b.b.b");

    // replace_all with 0 occurrences still skips not_found (no silent no-op).
    auto z = ApplyEdits::applyToContent("nothing", "q", "Q", true);
    EXPECT_FALSE(z.applied);
    EXPECT_EQ(z.skipReason, "not_found");
}

// B3 — trailing newline preserved by whole-content substring replace (INV-8).
TEST(McpApplyEdits, TrailingNewline) {
    // File ending in a newline keeps exactly one.
    auto withNl = ApplyEdits::applyToContent("foo\nbar\n", "bar", "baz", false);
    ASSERT_TRUE(withNl.applied);
    EXPECT_EQ(withNl.newContents, "foo\nbaz\n");
    EXPECT_TRUE(withNl.newContents.endsWith('\n'));

    // File with no final newline keeps none.
    auto noNl = ApplyEdits::applyToContent("foo\nbar", "bar", "baz", false);
    ASSERT_TRUE(noNl.applied);
    EXPECT_EQ(noNl.newContents, "foo\nbaz");
    EXPECT_FALSE(noNl.newContents.endsWith('\n'));
}

// ---- ANTS-3711 — line-range selector ---------------------------------------

namespace {

const char *kDoc =
    "alpha\n"
    "beta\n"
    "gamma\n"
    "delta\n"
    "epsilon\n";

QString seedDoc(const QTemporaryDir &dir, const char *body = kDoc) {
    QString p = dir.path() + QStringLiteral("/doc.txt");
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(body);
    return p;
}

// One range edit over doc.txt, with whatever fields the caller supplies.
QJsonObject runEdit(const QString &root, const QJsonObject &edit) {
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    QJsonArray edits; edits.append(edit);
    req[QStringLiteral("edits")] = edits;
    return rc.cmdApplyEdits(req).object();
}

QJsonObject rangeEdit(int from, int to, const QString &first,
                      const QString &last, const QString &repl) {
    QJsonObject e;
    e[QStringLiteral("path")]              = QStringLiteral("doc.txt");
    e[QStringLiteral("start_line")]        = from;
    e[QStringLiteral("end_line")]          = to;
    e[QStringLiteral("expect_first_line")] = first;
    e[QStringLiteral("expect_last_line")]  = last;
    e[QStringLiteral("new")]               = repl;
    return e;
}

}  // namespace

// INV-9 — a guarded range replaces exactly those lines, and a trailing newline
// survives (the whole-content property INV-8 pins for the `old` path).
TEST(McpApplyEdits, Ants3711RangeReplacesAndKeepsTrailingNewline) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());

    const QJsonObject env = runEdit(
        dir.path(), rangeEdit(2, 4, QStringLiteral("beta"),
                              QStringLiteral("delta"),
                              QStringLiteral("BETA\nDELTA")));
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("edits_applied").toInt(), 1);
    EXPECT_EQ(env.value("edits_skipped").toInt(), 0);
    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("alpha\nBETA\nDELTA\nepsilon\n"));
}

// INV-10 — an empty `new` DELETES the range. A blank line left behind would be
// a silently wrong answer to "delete these 76 lines", the motivating case.
TEST(McpApplyEdits, Ants3711EmptyNewDeletesTheRange) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());

    const QJsonObject env = runEdit(
        dir.path(), rangeEdit(2, 4, QStringLiteral("beta"),
                              QStringLiteral("delta"), QString()));
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("edits_applied").toInt(), 1);
    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("alpha\nepsilon\n"));
}

// INV-11 — the staleness guard. A number that no longer names the line the
// caller thinks it does must refuse LOUDLY and leave the file untouched; this
// is the entire difference between this and the Bash line splice it replaces.
TEST(McpApplyEdits, Ants3711StaleRangeRefusesAndLeavesFileIntact) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());
    const QString before = ants_test::slurpQString(p);

    // Right shape, wrong coordinates — the range has drifted by one.
    const QJsonObject env = runEdit(
        dir.path(), rangeEdit(3, 5, QStringLiteral("beta"),
                              QStringLiteral("delta"),
                              QStringLiteral("X")));
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("edits_applied").toInt(), 0);
    ASSERT_EQ(env.value("skipped").toArray().size(), 1);
    EXPECT_EQ(env.value("skipped").toArray().at(0).toObject()
                  .value("reason").toString(),
              QStringLiteral("range_mismatch"));
    EXPECT_EQ(ants_test::slurpQString(p), before) << "a refused range must not write";

    // Past EOF is a distinct reason — out of bounds, not a mismatch.
    const QJsonObject oob = runEdit(
        dir.path(), rangeEdit(5, 99, QStringLiteral("epsilon"),
                              QStringLiteral("nope"), QStringLiteral("X")));
    ASSERT_EQ(oob.value("skipped").toArray().size(), 1);
    EXPECT_EQ(oob.value("skipped").toArray().at(0).toObject()
                  .value("reason").toString(),
              QStringLiteral("range_out_of_bounds"));
    EXPECT_EQ(ants_test::slurpQString(p), before);

    // ANTS-6628 — the empty text after the final '\n' is not a line 6: a
    // range naming it is out of bounds, and the file keeps its newline.
    const QJsonObject phantom = runEdit(
        dir.path(), rangeEdit(6, 6, QString(), QString(), QString()));
    ASSERT_EQ(phantom.value("skipped").toArray().size(), 1);
    EXPECT_EQ(phantom.value("skipped").toArray().at(0).toObject()
                  .value("reason").toString(),
              QStringLiteral("range_out_of_bounds"));
    EXPECT_EQ(ants_test::slurpQString(p), before);
}

// INV-12 — the selectors are mutually exclusive, and a range without its
// guards is refused up front rather than applied unguarded. `bad_args` (a
// whole-call refusal), not a per-edit skip: the request is malformed, not the
// file surprising.
TEST(McpApplyEdits, Ants3711SelectorArgumentRules) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    ASSERT_FALSE(seedDoc(dir).isEmpty());

    // Both selectors.
    QJsonObject both = rangeEdit(1, 2, QStringLiteral("alpha"),
                                 QStringLiteral("beta"), QStringLiteral("X"));
    both[QStringLiteral("old")] = QStringLiteral("alpha");
    const QJsonObject e1 = runEdit(dir.path(), both);
    EXPECT_FALSE(e1.value("ok").toBool());
    EXPECT_EQ(e1.value("code").toString(), QStringLiteral("bad_args"));

    // Neither selector.
    QJsonObject none;
    none[QStringLiteral("path")] = QStringLiteral("doc.txt");
    none[QStringLiteral("new")]  = QStringLiteral("X");
    const QJsonObject e2 = runEdit(dir.path(), none);
    EXPECT_FALSE(e2.value("ok").toBool());
    EXPECT_EQ(e2.value("code").toString(), QStringLiteral("bad_args"));

    // A range missing its guards — the shape that would corrupt on stale
    // coordinates, so it never reaches the file.
    QJsonObject bare;
    bare[QStringLiteral("path")]       = QStringLiteral("doc.txt");
    bare[QStringLiteral("start_line")] = 2;
    bare[QStringLiteral("end_line")]   = 3;
    bare[QStringLiteral("new")]        = QStringLiteral("X");
    const QJsonObject e3 = runEdit(dir.path(), bare);
    EXPECT_FALSE(e3.value("ok").toBool());
    EXPECT_EQ(e3.value("code").toString(), QStringLiteral("bad_args"));
    EXPECT_TRUE(e3.value("error").toString().contains("expect_first_line"));

    // Half a range.
    QJsonObject half;
    half[QStringLiteral("path")]       = QStringLiteral("doc.txt");
    half[QStringLiteral("start_line")] = 2;
    half[QStringLiteral("new")]        = QStringLiteral("X");
    const QJsonObject e4 = runEdit(dir.path(), half);
    EXPECT_FALSE(e4.value("ok").toBool());
    EXPECT_EQ(e4.value("code").toString(), QStringLiteral("bad_args"));
}

// INV-13 — range and `old` edits compose in array order against the SAME
// working content, so an earlier edit that changes the line count shifts a
// later range onto different text. The guard is what makes that visible: this
// is a range_mismatch skip, not a silent write to the wrong lines.
TEST(McpApplyEdits, Ants3711EarlierEditShiftsLaterRangeAndTheGuardCatchesIt) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = dir.path();
    QJsonArray edits;
    // Edit 0 removes a line, so every line below moves up by one.
    QJsonObject drop;
    drop[QStringLiteral("path")] = QStringLiteral("doc.txt");
    drop[QStringLiteral("old")]  = QStringLiteral("beta\n");
    drop[QStringLiteral("new")]  = QString();
    edits.append(drop);
    // Edit 1 names coordinates measured against the ORIGINAL file.
    edits.append(rangeEdit(4, 4, QStringLiteral("delta"),
                           QStringLiteral("delta"), QStringLiteral("DELTA")));
    req[QStringLiteral("edits")] = edits;

    const QJsonObject env = rc.cmdApplyEdits(req).object();
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("edits_applied").toInt(), 1);   // the deletion only
    ASSERT_EQ(env.value("skipped").toArray().size(), 1);
    EXPECT_EQ(env.value("skipped").toArray().at(0).toObject()
                  .value("reason").toString(),
              QStringLiteral("range_mismatch"));
    // Line 4 after the deletion is "epsilon", not "delta" — and it survives.
    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("alpha\ngamma\ndelta\nepsilon\n"));
}

// ANTS-4427 — the skip above names its cause. An earlier edit in the same call
// moved the lines; the server applied that edit and knows by how much. So the
// row carries the shift, the edit that made it, and where the range sits now.
// The shift is claimed only when the expected lines are found at the new place.
TEST(McpApplyEdits, Ants4427RangeMismatchNamesTheEarlierEditThatShiftedIt) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = dir.path();
    QJsonArray edits;
    QJsonObject drop;
    drop[QStringLiteral("path")] = QStringLiteral("doc.txt");
    drop[QStringLiteral("old")]  = QStringLiteral("beta\n");
    drop[QStringLiteral("new")]  = QString();
    edits.append(drop);
    edits.append(rangeEdit(4, 4, QStringLiteral("delta"),
                           QStringLiteral("delta"), QStringLiteral("DELTA")));
    // A range whose text is gone altogether gets no shift claim.
    edits.append(rangeEdit(4, 4, QStringLiteral("nothing-like-this"),
                           QStringLiteral("nothing-like-this"),
                           QStringLiteral("X")));
    req[QStringLiteral("edits")] = edits;

    const QJsonObject env = rc.cmdApplyEdits(req).object();
    ASSERT_TRUE(env.value("ok").toBool());
    const QJsonArray sk = env.value("skipped").toArray();
    ASSERT_EQ(sk.size(), 2);
    const QJsonObject s = sk.at(0).toObject();
    EXPECT_EQ(s.value("index").toInt(), 1);
    EXPECT_EQ(s.value("reason").toString(), QStringLiteral("range_mismatch"));
    ASSERT_TRUE(s.value("shifted_by").isDouble());
    EXPECT_EQ(s.value("shifted_by").toInt(), -1);
    EXPECT_EQ(s.value("shifted_by_edits").toArray(), QJsonArray{QJsonValue(0)});
    EXPECT_EQ(s.value("current_start_line").toInt(), 3);
    EXPECT_EQ(s.value("current_end_line").toInt(), 3);
    EXPECT_TRUE(s.value("hint").toString().contains(QStringLiteral("edit 0")))
        << s.value("hint").toString().toStdString();

    const QJsonObject gone = sk.at(1).toObject();
    EXPECT_EQ(gone.value("reason").toString(), QStringLiteral("range_mismatch"));
    EXPECT_FALSE(gone.contains(QStringLiteral("shifted_by")));
    // Diagnosis only: nothing beyond the deletion is written.
    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("alpha\ngamma\ndelta\nepsilon\n"));
}

// ANTS-4473 — an `ambiguous` skip names WHERE the occurrences are. Filed off a
// WORKED WELL report whose contrast was the finding: `roadmap_log
// op:amend_body` refuses an over-broad match with a hint naming the cause AND
// the retry, and the reporting session recovered in one more call with no
// re-read. In the same session `apply_edits` returned `ambiguous` for a
// two-occurrence `old` — correct, and silent about where, so recovery needed a
// full file read.
TEST(McpApplyEdits, Ants4473AmbiguousNamesTheOccurrenceLines) {
    const QString contents =
        QStringLiteral("alpha\n")     // 1
        + QStringLiteral("target\n")  // 2
        + QStringLiteral("beta\n")    // 3
        + QStringLiteral("target\n")  // 4
        + QStringLiteral("gamma\n");  // 5

    const auto oc = ApplyEdits::applyToContent(contents,
                                               QStringLiteral("target"),
                                               QStringLiteral("X"), false);
    EXPECT_FALSE(oc.applied);
    EXPECT_EQ(oc.skipReason, "ambiguous");
    EXPECT_EQ(oc.matchCount, 2);
    ASSERT_EQ(oc.matchLines.size(), 2);
    EXPECT_EQ(oc.matchLines.at(0), 2) << "1-based, matching read_region";
    EXPECT_EQ(oc.matchLines.at(1), 4);
    ASSERT_EQ(oc.matchTexts.size(), 2);
    EXPECT_EQ(oc.matchTexts.at(0), QStringLiteral("target"))
        << "the physical line verbatim, so it can be pasted back as `old`";
    EXPECT_EQ(oc.matchTexts.at(1), QStringLiteral("target"));
}

// The line reported is the one the match STARTS on: a multi-line `old` has no
// single line, and its first is the one a caller retries from.
TEST(McpApplyEdits, Ants4473MultiLineOldReportsItsStartLine) {
    const QString contents =
        QStringLiteral("head\n")      // 1
        + QStringLiteral("a\nb\n")    // 2-3
        + QStringLiteral("mid\n")     // 4
        + QStringLiteral("a\nb\n");   // 5-6

    const auto oc = ApplyEdits::applyToContent(contents,
                                               QStringLiteral("a\nb"),
                                               QStringLiteral("Z"), false);
    EXPECT_EQ(oc.skipReason, "ambiguous");
    EXPECT_EQ(oc.matchCount, 2);
    ASSERT_EQ(oc.matchLines.size(), 2);
    EXPECT_EQ(oc.matchLines.at(0), 2);
    EXPECT_EQ(oc.matchLines.at(1), 5);
}

// A cap with no flag reads as completeness, which is the defect this verb's
// siblings were fixed for. `matchCount` must stay the TRUE total while the list
// is capped, so a caller can always tell the two apart.
TEST(McpApplyEdits, Ants4473MatchCountIsTrueTotalWhenTheListIsCapped) {
    QString contents;
    for (int i = 0; i < 25; ++i) contents += QStringLiteral("dup\n");

    const auto oc = ApplyEdits::applyToContent(contents,
                                               QStringLiteral("dup"),
                                               QStringLiteral("X"), false);
    EXPECT_EQ(oc.skipReason, "ambiguous");
    EXPECT_EQ(oc.matchCount, 25) << "the total must not be the capped size";
    // ASSERT, not EXPECT: the .at() calls below index this vector, so a
    // non-fatal check here lets a regression that empties it run straight off
    // the end. Caught by a SEGV in the red run of this very item — the crash
    // replaced the clear assertion failure the red run existed to produce, and
    // a test that dumps core instead of failing is worse than no test.
    ASSERT_EQ(oc.matchLines.size(), 10) << "capped at 10";
    EXPECT_EQ(oc.matchLines.at(0), 1);
    EXPECT_EQ(oc.matchLines.at(9), 10);
}

// The occurrence walk advances by one character, which is what QString::count
// does — so the total it reports is the same one the uniqueness test counted.
// Were the two to diverge, the skip would report a count that disagrees with
// the very condition that produced it.
TEST(McpApplyEdits, Ants4473OverlappingOccurrencesCountLikeQStringCount) {
    const QString contents = QStringLiteral("aaa\n");
    const auto oc = ApplyEdits::applyToContent(contents,
                                               QStringLiteral("aa"),
                                               QStringLiteral("X"), false);
    EXPECT_EQ(oc.skipReason, "ambiguous");
    EXPECT_EQ(oc.matchCount, contents.count(QStringLiteral("aa")))
        << "matchCount must equal the count that decided `ambiguous`";
}

// The new fields stay empty on every other outcome, so a caller cannot read a
// stale list from a previous concern. INV-1's reason values are unchanged.
TEST(McpApplyEdits, Ants4473FieldsAreEmptyOnAppliedAndNotFound) {
    const auto ok = ApplyEdits::applyToContent(QStringLiteral("one two\n"),
                                               QStringLiteral("one"),
                                               QStringLiteral("1"), false);
    EXPECT_TRUE(ok.applied);
    EXPECT_EQ(ok.matchCount, 0);
    EXPECT_TRUE(ok.matchLines.isEmpty());

    const auto nf = ApplyEdits::applyToContent(QStringLiteral("one two\n"),
                                               QStringLiteral("zeta"),
                                               QStringLiteral("Z"), false);
    EXPECT_EQ(nf.skipReason, "not_found");
    EXPECT_EQ(nf.matchCount, 0);
    EXPECT_TRUE(nf.matchLines.isEmpty());

    // replace_all turns the same duplicate into a normal apply, not a skip.
    const auto ra = ApplyEdits::applyToContent(QStringLiteral("x x x"),
                                               QStringLiteral("x"),
                                               QStringLiteral("y"), true);
    EXPECT_TRUE(ra.applied);
    EXPECT_EQ(ra.replacements, 3);
    EXPECT_TRUE(ra.matchLines.isEmpty());
}

// ANTS-4834 — a dry run must not report in the PAST TENSE. This is the exact
// defect ANTS-4463 fixed on roadmap_log, still live here: the preview
// envelope differed from the real write only by carrying `dry_run:true`, so
// `files_written:1` came back from a call that wrote no file and
// `edits_applied` named edits that were not applied.
//
// Reported from LocalWebServerManager, which measured both verbs minutes
// apart in one session. The cost is not the wrong number — it is that a
// caller who learned roadmap_log's shape (branch on `files_written`, which
// that verb deliberately REMOVED for this reason) reads the preview as done
// and skips the real call. Two sibling verbs disagreeing about the
// convention is worse than either convention alone.
//
// The real-write half is the control: it must keep every past-tense key, so
// the fix cannot be "drop them everywhere".
TEST(McpApplyEdits, Ants4834DryRunReportsInTheFutureTense) {
    expect_reset();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/note.txt");
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("alpha beta gamma\n");
        f.close();
    }
    const auto fileText = [&]{
        QFile f(path);
        return f.open(QIODevice::ReadOnly | QIODevice::Text)
                   ? QString::fromUtf8(f.readAll()) : QString();
    };

    QJsonObject edit;
    edit["path"] = QStringLiteral("note.txt");
    edit["old"]  = QStringLiteral("beta");
    edit["new"]  = QStringLiteral("BETA");

    QJsonObject req;
    req["caller_cwd"] = tmp.path();
    req["edits"]      = QJsonArray{ edit };

    RemoteControl rc(nullptr);

    // --- the preview -------------------------------------------------
    QJsonObject preview = req;
    preview["dry_run"] = true;
    const QJsonObject dry = rc.cmdApplyEdits(preview).object();
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool());
    expect(dry.value(QStringLiteral("dry_run")).toBool(),
           "ANTS-4834: the preview still says it is one");

    expect(!dry.contains(QStringLiteral("files_written")),
           "ANTS-4834: `files_written` must be ABSENT on a call that wrote "
           "nothing — it is the key a caller branches on");
    expect(!dry.contains(QStringLiteral("edits_applied")),
           "ANTS-4834: `edits_applied` must be absent on a preview");
    expect(!dry.contains(QStringLiteral("applied")),
           "ANTS-4834: `applied` must be absent on a preview");

    expect(dry.value(QStringLiteral("would_apply_count")).toInt() == 1,
           "ANTS-4834: the preview counts what it WOULD apply");
    const QJsonArray wouldWrite =
        dry.value(QStringLiteral("would_write")).toArray();
    expect(wouldWrite.size() == 1 &&
               wouldWrite.at(0).toString() == QStringLiteral("note.txt"),
           "ANTS-4834: `would_write` names the paths the real call would touch");
    // The diagnostics a preview is RUN for are untouched.
    expect(dry.contains(QStringLiteral("skipped")),
           "ANTS-4834: skipped[] is why a preview is worth running");
    expect(dry.value(QStringLiteral("edits_total")).toInt() == 1,
           "ANTS-4834: edits_total describes the request, not an action");

    expect(fileText() == QStringLiteral("alpha beta gamma\n"),
           "ANTS-4834 precondition: the preview really did write nothing");

    // --- the control: a real write still reports in the past tense ----
    const QJsonObject wet = rc.cmdApplyEdits(req).object();
    ASSERT_TRUE(wet.value(QStringLiteral("ok")).toBool());
    expect(!wet.contains(QStringLiteral("dry_run")),
           "control: the real call is not a preview");
    expect(wet.value(QStringLiteral("files_written")).toInt() == 1,
           "control: a real write still reports files_written");
    expect(wet.value(QStringLiteral("edits_applied")).toInt() == 1,
           "control: a real write still reports edits_applied");
    expect(wet.value(QStringLiteral("applied")).toArray().size() == 1,
           "control: a real write still reports applied[]");
    expect(!wet.contains(QStringLiteral("would_write")),
           "control: the future-tense keys belong to the preview alone");
    expect(fileText() == QStringLiteral("alpha BETA gamma\n"),
           "control: the real call actually edited the file");
    EXPECT_EQ(0, expect_finish());
}

// ANTS-4936 — the SIBLING verb's spelling, and a batch-level path.
//
// ANTS-4089 already accepted old_string/new_string, the native Edit tool's
// keys. The spelling still refused was old_text/new_text, which is what
// roadmap_log op:"amend_body" calls the same pair — so a session that had used
// amend_body an hour earlier guessed CONSISTENTLY and was refused. Three
// spellings of one idea, two of them inside this MCP.
TEST(McpApplyEdits, Ants4936OldTextNewTextAreAcceptedAliases) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());

    QJsonObject e;
    e[QStringLiteral("path")]     = QStringLiteral("doc.txt");
    e[QStringLiteral("old_text")] = QStringLiteral("gamma");
    e[QStringLiteral("new_text")] = QStringLiteral("GAMMA");

    const QJsonObject env = runEdit(dir.path(), e);
    ASSERT_TRUE(env.value("ok").toBool())
        << "ANTS-4936: old_text/new_text must apply, not refuse: "
        << QJsonDocument(env).toJson(QJsonDocument::Compact).constData();
    EXPECT_EQ(env.value("edits_applied").toInt(), 1);
    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("alpha\nbeta\nGAMMA\ndelta\nepsilon\n"));
}

// ANTS-6365 — two spellings of `old` or `new` in one edit refuse
// bad_op_combo and leave the file untouched. Before, `old`/`new` won and the
// alias was dropped, which hid the caller's mistake.
TEST(McpApplyEdits, Ants6365TwoSpellingsRefuseAndLeaveTheFile) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());

    QJsonObject e;
    e[QStringLiteral("path")]     = QStringLiteral("doc.txt");
    e[QStringLiteral("old")]      = QStringLiteral("beta");
    e[QStringLiteral("new")]      = QStringLiteral("BETA");
    e[QStringLiteral("old_text")] = QStringLiteral("gamma");
    e[QStringLiteral("new_text")] = QStringLiteral("WRONG");

    const QJsonObject env = runEdit(dir.path(), e);
    EXPECT_FALSE(env.value("ok").toBool(true));
    EXPECT_EQ(env.value("code").toString(), QStringLiteral("bad_op_combo"));
    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("alpha\nbeta\ngamma\ndelta\nepsilon\n"))
        << "ANTS-6365: a refused edit must not touch the file";
}

// A top-level `path` supplies the target for every edit that omits one. It used
// to be accepted, dropped into ignored_args, and THEN refused for the missing
// per-edit key — a refusal about the very argument the caller had supplied.
TEST(McpApplyEdits, Ants4936TopLevelPathSuppliesTheTarget) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = dir.path();
    req[QStringLiteral("path")]       = QStringLiteral("doc.txt");
    QJsonObject e1;
    e1[QStringLiteral("old")] = QStringLiteral("alpha");
    e1[QStringLiteral("new")] = QStringLiteral("ALPHA");
    QJsonObject e2;
    e2[QStringLiteral("old")] = QStringLiteral("epsilon");
    e2[QStringLiteral("new")] = QStringLiteral("EPSILON");
    QJsonArray edits; edits.append(e1); edits.append(e2);
    req[QStringLiteral("edits")] = edits;

    const QJsonObject env = rc.cmdApplyEdits(req).object();
    ASSERT_TRUE(env.value("ok").toBool())
        << "ANTS-4936: a batch-level path must supply the target: "
        << QJsonDocument(env).toJson(QJsonDocument::Compact).constData();
    EXPECT_EQ(env.value("edits_applied").toInt(), 2);
    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("ALPHA\nbeta\ngamma\ndelta\nEPSILON\n"));
}

// A per-edit path still wins over the batch-level one, so the default can never
// silently redirect an edit that named its own file.
TEST(McpApplyEdits, Ants4936PerEditPathWinsOverTheBatchDefault) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir); ASSERT_FALSE(p.isEmpty());
    const QString other = dir.path() + QStringLiteral("/other.txt");
    { QFile f(other); ASSERT_TRUE(f.open(QIODevice::WriteOnly)); f.write("zeta\n"); }

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = dir.path();
    req[QStringLiteral("path")]       = QStringLiteral("doc.txt");
    QJsonObject e;
    e[QStringLiteral("path")] = QStringLiteral("other.txt");
    e[QStringLiteral("old")]  = QStringLiteral("zeta");
    e[QStringLiteral("new")]  = QStringLiteral("ZETA");
    QJsonArray edits; edits.append(e);
    req[QStringLiteral("edits")] = edits;

    const QJsonObject env = rc.cmdApplyEdits(req).object();
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(ants_test::slurpQString(other), QStringLiteral("ZETA\n"));
    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("alpha\nbeta\ngamma\ndelta\nepsilon\n"))
        << "ANTS-4936: the batch default must not touch a file the edit "
           "named away from";
}

// An edit that resolves to NO path at all is still refused — the fallback adds
// a default, it does not remove the requirement.
TEST(McpApplyEdits, Ants4936NoPathAnywhereStillRefuses) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    ASSERT_FALSE(seedDoc(dir).isEmpty());

    QJsonObject e;
    e[QStringLiteral("old")] = QStringLiteral("beta");
    e[QStringLiteral("new")] = QStringLiteral("BETA");

    const QJsonObject env = runEdit(dir.path(), e);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), QStringLiteral("bad_args"));
}

// ANTS-4838 — per-edit replacement counts, and an optional count guard.
// replace_all is the one edit mode with no uniqueness guard, so how many
// occurrences it hit IS the check that the pattern was scoped as intended.
// The reply summed counts per file, so two edits to one file hid each count.
TEST(McpApplyEdits, Ants4838PerEditCountsAndExpectCount) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/note.txt");
    const auto writeText = [&](const QByteArray &body) {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write(body);
    };
    const auto fileText = [&] {
        QFile f(path);
        return f.open(QIODevice::ReadOnly | QIODevice::Text)
                   ? QString::fromUtf8(f.readAll()) : QString();
    };
    const auto edit = [](const char *oldS, const char *newS) {
        QJsonObject e;
        e["path"] = QStringLiteral("note.txt");
        e["old"] = QString::fromUtf8(oldS);
        e["new"] = QString::fromUtf8(newS);
        e["replace_all"] = true;
        return e;
    };
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = tmp.path();

    // Two edits to one file: the reply names each edit's own count.
    writeText("a a a b b\n");
    req["edits"] = QJsonArray{edit("a", "A"), edit("b", "B")};
    const QJsonObject both = rc.cmdApplyEdits(req).object();
    ASSERT_TRUE(both.value(QStringLiteral("ok")).toBool());
    const QJsonArray counts =
        both.value(QStringLiteral("edit_replacements")).toArray();
    ASSERT_EQ(counts.size(), 2) << "one entry per applied edit";
    EXPECT_EQ(counts.at(0).toObject().value("index").toInt(), 0);
    EXPECT_EQ(counts.at(0).toObject().value("replacements").toInt(), 3);
    EXPECT_EQ(counts.at(1).toObject().value("index").toInt(), 1);
    EXPECT_EQ(counts.at(1).toObject().value("replacements").toInt(), 2);

    // A dry run reports the same counts.
    writeText("a a a b b\n");
    req["dry_run"] = true;
    EXPECT_EQ(rc.cmdApplyEdits(req).object()
                  .value(QStringLiteral("edit_replacements")).toArray(), counts);
    req.remove("dry_run");

    // A count mismatch skips the edit and leaves the file untouched.
    writeText("x x x\n");
    QJsonObject guarded = edit("x", "Y");
    guarded["expect_count"] = 2;
    req["edits"] = QJsonArray{guarded};
    const QJsonObject miss = rc.cmdApplyEdits(req).object();
    ASSERT_TRUE(miss.value(QStringLiteral("ok")).toBool());
    const QJsonArray skipped = miss.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1) << "the mismatched edit must be skipped";
    EXPECT_EQ(skipped.at(0).toObject().value("reason").toString(),
              QStringLiteral("count_mismatch"));
    EXPECT_EQ(skipped.at(0).toObject().value("match_count").toInt(), 3);
    EXPECT_EQ(fileText(), QStringLiteral("x x x\n"));

    // A matching count applies.
    guarded["expect_count"] = 3;
    req["edits"] = QJsonArray{guarded};
    const QJsonObject hit = rc.cmdApplyEdits(req).object();
    EXPECT_EQ(hit.value(QStringLiteral("edits_applied")).toInt(), 1);
    EXPECT_EQ(fileText(), QStringLiteral("Y Y Y\n"));

    // expect_count on a line range is refused, not ignored.
    QJsonObject range;
    range["path"] = QStringLiteral("note.txt");
    range["start_line"] = 1;
    range["end_line"] = 1;
    range["expect_first_line"] = QStringLiteral("Y Y Y");
    range["expect_last_line"] = QStringLiteral("Y Y Y");
    range["new"] = QStringLiteral("Z");
    range["expect_count"] = 1;
    req["edits"] = QJsonArray{range};
    const QJsonObject bad = rc.cmdApplyEdits(req).object();
    EXPECT_FALSE(bad.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));
}

// ANTS-4856 — a batch where one edit missed and another applied is flagged,
// because its files are neither the old text nor the new and ok:true alone
// reads as success. A preview says so in the future tense; a batch that
// applied everything carries no flag.
TEST(McpApplyEdits, Ants4856PartialBatchIsFlagged) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto oldEdit = [](const char *o, const char *n) {
        QJsonObject e;
        e[QStringLiteral("path")] = QStringLiteral("doc.txt");
        e[QStringLiteral("old")]  = QString::fromUtf8(o);
        e[QStringLiteral("new")]  = QString::fromUtf8(n);
        return e;
    };
    const auto run = [&](const QJsonArray &edits, bool dry) {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = dir.path();
        req[QStringLiteral("edits")]      = edits;
        if (dry) req[QStringLiteral("dry_run")] = true;
        return rc.cmdApplyEdits(req).object();
    };
    QJsonArray mixed;
    mixed.append(oldEdit("no such line", "x"));
    mixed.append(oldEdit("beta", "BETA"));

    {
        ASSERT_FALSE(seedDoc(dir).isEmpty());
        const QJsonObject r = run(mixed, false);
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
        EXPECT_EQ(r.value(QStringLiteral("edits_applied")).toInt(), 1);
        EXPECT_EQ(r.value(QStringLiteral("edits_skipped")).toInt(), 1);
        EXPECT_TRUE(r.value(QStringLiteral("partial")).toBool())
            << "a mixed batch must say it applied only part of itself";
    }
    {
        ASSERT_FALSE(seedDoc(dir).isEmpty());
        const QJsonObject r = run(mixed, true);
        EXPECT_TRUE(r.value(QStringLiteral("would_be_partial")).toBool());
        EXPECT_FALSE(r.contains(QStringLiteral("partial")))
            << "a preview applied nothing, so it must not claim a partial write";
    }
    {
        ASSERT_FALSE(seedDoc(dir).isEmpty());
        QJsonArray whole;
        whole.append(oldEdit("beta", "BETA"));
        whole.append(oldEdit("gamma", "GAMMA"));
        const QJsonObject r = run(whole, false);
        EXPECT_EQ(r.value(QStringLiteral("edits_skipped")).toInt(), 0);
        EXPECT_FALSE(r.contains(QStringLiteral("partial")));
    }
    // Nothing applied is not "partial", in a real run or a preview.
    for (const bool dry : {false, true}) {
        ASSERT_FALSE(seedDoc(dir).isEmpty());
        QJsonArray none;
        none.append(oldEdit("no such line", "x"));
        none.append(oldEdit("nor this one", "y"));
        const QJsonObject r = run(none, dry);
        EXPECT_EQ(r.value(QStringLiteral("edits_skipped")).toInt(), 2);
        EXPECT_FALSE(r.contains(QStringLiteral("partial")));
        EXPECT_FALSE(r.contains(QStringLiteral("would_be_partial")));
    }
}

// ANTS-5103 — replace_all reports the replacements it MADE. QString::count
// counts overlapping occurrences (`aa` in `aaa` is 2) while replace() makes
// non-overlapping ones (1), so the reply over-reported.
TEST(McpApplyEdits, Ants5103ReplaceAllCountsWhatItReplaced) {
    const auto r = ApplyEdits::applyToContent("aaa", "aa", "b", /*replaceAll=*/true);
    ASSERT_TRUE(r.applied);
    EXPECT_EQ(r.newContents, QStringLiteral("ba"));
    EXPECT_EQ(r.replacements, 1) << "one replacement was made";
}

// ANTS-5414 — `edits` is capped at 100, as file_outline caps `paths`. Past
// the cap the whole call refuses bad_args and writes nothing; at the cap it
// runs.
TEST(McpApplyEdits, Ants5414EditsPastTheCapRefuseAndWriteNothing) {
    for (const int n : {100, 101}) {
        QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
        const QString p = seedDoc(dir);
        QJsonArray edits;
        for (int i = 0; i < n; ++i) {
            QJsonObject e;
            e[QStringLiteral("path")] = p;
            e[QStringLiteral("old")]  = i == 0 ? QStringLiteral("alpha")
                                               : QStringLiteral("absent");
            e[QStringLiteral("new")]  = QStringLiteral("ALPHA");
            edits.append(e);
        }
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = dir.path();
        req[QStringLiteral("edits")]      = edits;
        const QJsonObject env = rc.cmdApplyEdits(req).object();
        if (n > 100) {
            EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
            EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
                      QStringLiteral("bad_args"));
            EXPECT_TRUE(env.value(QStringLiteral("error")).toString()
                            .contains(QStringLiteral("100")))
                << "the refusal names the cap";
            EXPECT_EQ(ants_test::slurpQString(p), QString::fromUtf8(kDoc))
                << "a refused batch writes nothing";
        } else {
            EXPECT_NE(env.value(QStringLiteral("code")).toString(),
                      QStringLiteral("bad_args"))
                << "100 edits is inside the cap";
            EXPECT_TRUE(ants_test::slurpQString(p).startsWith(QStringLiteral("ALPHA")));
        }
    }
}

// ANTS-5155 — all_or_nothing:true resolves every edit before writing any
// file, and a batch where one edit would miss refuses as a whole. The edit
// that matches is in a DIFFERENT file listed FIRST, so a mode that writes
// file by file would already have written it when the miss is found.
namespace {

QJsonObject ants5155Edit(const char *path, const char *o, const char *n) {
    QJsonObject e;
    e[QStringLiteral("path")] = QString::fromUtf8(path);
    e[QStringLiteral("old")]  = QString::fromUtf8(o);
    e[QStringLiteral("new")]  = QString::fromUtf8(n);
    return e;
}

QJsonObject ants5155Run(const QTemporaryDir &dir, const QJsonArray &edits,
                        const QJsonValue &allOrNothing, bool dry = false) {
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]     = dir.path();
    req[QStringLiteral("edits")]          = edits;
    req[QStringLiteral("all_or_nothing")] = allOrNothing;
    if (dry) req[QStringLiteral("dry_run")] = true;
    return rc.cmdApplyEdits(req).object();
}

bool ants5155Seed(const QTemporaryDir &dir) {
    QFile f(dir.path() + QStringLiteral("/first.txt"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write("one\ntwo\n");
    f.close();
    return !seedDoc(dir).isEmpty();
}

}  // namespace

TEST(McpApplyEdits, Ants5155AllOrNothingRefusesAndWritesNothing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(ants5155Seed(dir));
    QJsonArray edits;
    edits.append(ants5155Edit("first.txt", "one", "ONE"));
    edits.append(ants5155Edit("doc.txt", "no such line", "x"));
    const QJsonObject r = ants5155Run(dir, edits, true);
    EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool(true));
    EXPECT_EQ(r.value(QStringLiteral("code")).toString().toStdString(),
              "all_or_nothing_refused") << QJsonDocument(r).toJson().toStdString();
    const QJsonArray skipped = r.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1);
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("index")).toInt(), 1);
    EXPECT_EQ(r.value(QStringLiteral("would_apply_count")).toInt(), 1);
    EXPECT_EQ(ants_test::slurpQString(dir.path() + QStringLiteral("/first.txt")),
              QStringLiteral("one\ntwo\n")) << "nothing may be written";
    EXPECT_EQ(ants_test::slurpQString(dir.path() + QStringLiteral("/doc.txt")),
              QString::fromUtf8(kDoc));
}

TEST(McpApplyEdits, Ants5155AllOrNothingWritesAWholeBatch) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(ants5155Seed(dir));
    QJsonArray edits;
    edits.append(ants5155Edit("first.txt", "one", "ONE"));
    edits.append(ants5155Edit("doc.txt", "beta", "BETA"));
    const QJsonObject r = ants5155Run(dir, edits, true);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(r.value(QStringLiteral("files_written")).toInt(), 2);
    EXPECT_EQ(r.value(QStringLiteral("edits_applied")).toInt(), 2);
    EXPECT_EQ(ants_test::slurpQString(dir.path() + QStringLiteral("/first.txt")),
              QStringLiteral("ONE\ntwo\n"));
    EXPECT_TRUE(ants_test::slurpQString(dir.path() + QStringLiteral("/doc.txt"))
                    .contains(QLatin1String("BETA")));
}

TEST(McpApplyEdits, Ants5155DryRunPreviewsTheRefusal) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(ants5155Seed(dir));
    QJsonArray edits;
    edits.append(ants5155Edit("first.txt", "one", "ONE"));
    edits.append(ants5155Edit("doc.txt", "no such line", "x"));
    const QJsonObject r = ants5155Run(dir, edits, true, /*dry=*/true);
    EXPECT_EQ(r.value(QStringLiteral("code")).toString().toStdString(),
              "all_or_nothing_refused");
    EXPECT_TRUE(r.value(QStringLiteral("dry_run")).toBool());
    EXPECT_EQ(ants_test::slurpQString(dir.path() + QStringLiteral("/first.txt")),
              QStringLiteral("one\ntwo\n"));
}

TEST(McpApplyEdits, Ants5155NonBooleanFlagRefuses) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(ants5155Seed(dir));
    QJsonArray edits;
    edits.append(ants5155Edit("first.txt", "one", "ONE"));
    const QJsonObject r = ants5155Run(dir, edits, QStringLiteral("yes"));
    EXPECT_EQ(r.value(QStringLiteral("code")).toString().toStdString(), "bad_args");
    EXPECT_EQ(ants_test::slurpQString(dir.path() + QStringLiteral("/first.txt")),
              QStringLiteral("one\ntwo\n"));
}

// ANTS-6467 — an edit made to a file between apply_edits' read and its
// write survives: the file is skipped with `concurrent_edit`, not overwritten.
TEST(McpApplyEdits, Ants6467ConcurrentEditIsNotOverwritten) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir);
    ASSERT_FALSE(p.isEmpty());
    ApplyEdits::setBeforeWriteHookForTest([&p](const QString &) {
        QFile f(p);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("another session\n");
    });
    QJsonObject e;
    e[QStringLiteral("path")] = QStringLiteral("doc.txt");
    e[QStringLiteral("old")]  = QStringLiteral("beta");
    e[QStringLiteral("new")]  = QStringLiteral("BETA");
    const QJsonObject env = runEdit(dir.path(), e);
    ApplyEdits::setBeforeWriteHookForTest({});

    EXPECT_EQ(ants_test::slurpQString(p), QStringLiteral("another session\n"))
        << "the other session's edit was overwritten";
    EXPECT_EQ(env.value("edits_applied").toInt(), 0);
    ASSERT_EQ(env.value("skipped").toArray().size(), 1);
    EXPECT_EQ(env.value("skipped").toArray().at(0).toObject()
                  .value("reason").toString().toStdString(),
              "concurrent_edit");
}

// ANTS-6534 — a file that is not valid UTF-8 (here Latin-1 "café") is never
// rewritten: decoding it replaced each bad byte with U+FFFD, so one edit
// corrupted every other non-UTF-8 byte and the reply still said ok.
TEST(McpApplyEdits, Ants6534NonUtf8FileIsSkippedAndLeftIntact) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir, "caf\xe9\nbeta\n");
    ASSERT_FALSE(p.isEmpty());
    QJsonObject e;
    e[QStringLiteral("path")] = QStringLiteral("doc.txt");
    e[QStringLiteral("old")]  = QStringLiteral("beta");
    e[QStringLiteral("new")]  = QStringLiteral("BETA");
    const QJsonObject env = runEdit(dir.path(), e);

    QFile f(p);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), QByteArray("caf\xe9\nbeta\n"));
    EXPECT_EQ(env.value("edits_applied").toInt(), 0);
    ASSERT_EQ(env.value("skipped").toArray().size(), 1);
    EXPECT_EQ(env.value("skipped").toArray().at(0).toObject()
                  .value("reason").toString().toStdString(),
              "not_utf8");
}

// ANTS-6534 — the strict decode must not drop a leading UTF-8 BOM: the old
// lossy decode kept it, and the write put it back.
TEST(McpApplyEdits, Ants6534LeadingBomSurvivesAnEdit) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir, "\xEF\xBB\xBF" "alpha\nbeta\n");
    ASSERT_FALSE(p.isEmpty());
    QJsonObject e;
    e[QStringLiteral("path")] = QStringLiteral("doc.txt");
    e[QStringLiteral("old")]  = QStringLiteral("beta");
    e[QStringLiteral("new")]  = QStringLiteral("BETA");
    const QJsonObject env = runEdit(dir.path(), e);

    EXPECT_EQ(env.value("edits_applied").toInt(), 1);
    QFile f(p);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), QByteArray("\xEF\xBB\xBF" "alpha\nBETA\n"));
}

// ANTS-6642 — a path that is not a regular file is skipped before it is
// opened: opening a FIFO blocks the MCP worker until a writer appears. The
// call runs in a child, so pre-fix code fails at the deadline.
#include "../../_support/bounded_child.h"
#include <sys/stat.h>

TEST(McpApplyEdits, Ants6642FifoIsSkippedWithoutOpening) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString fifo = dir.path() + QStringLiteral("/pipe.txt");
    ASSERT_EQ(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
    QJsonObject e;
    e[QStringLiteral("path")] = QStringLiteral("pipe.txt");
    e[QStringLiteral("old")]  = QStringLiteral("beta");
    e[QStringLiteral("new")]  = QStringLiteral("BETA");
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = dir.path();
    req[QStringLiteral("edits")]      = QJsonArray{e};
    RemoteControl rc(nullptr);
    const int code = ants_test::runInChildWithin(10000, [&] {
        const QJsonArray sk =
            rc.cmdApplyEdits(req).object().value(QStringLiteral("skipped")).toArray();
        return sk.size() == 1
                && sk.at(0).toObject().value(QStringLiteral("reason")).toString()
                       == QStringLiteral("not_regular_file")
            ? 0 : 1;
    });
    EXPECT_EQ(code, 0) << "-1: apply_edits blocked opening a FIFO; "
                          "1: the edit was not skipped not_regular_file";
}

// ANTS-8096 — a non-string `new` would delete the match, and a non-boolean
// `dry_run` would write; both refuse with the file untouched.
TEST(McpApplyEdits, Ants8096MistypedNewOrDryRunRefuses) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = seedDoc(dir, "alpha\nbeta\n");
    ASSERT_FALSE(p.isEmpty());
    QJsonObject e;
    e[QStringLiteral("path")] = QStringLiteral("doc.txt");
    e[QStringLiteral("old")]  = QStringLiteral("beta");
    e[QStringLiteral("new")]  = 42;
    EXPECT_EQ(runEdit(dir.path(), e).value("code").toString().toStdString(), "bad_args");

    e[QStringLiteral("new")] = QStringLiteral("BETA");
    RemoteControl rc(nullptr);
    const QJsonObject env = rc.cmdApplyEdits(
        {{QStringLiteral("caller_cwd"), dir.path()},
         {QStringLiteral("edits"), QJsonArray{e}},
         {QStringLiteral("dry_run"), QStringLiteral("true")}}).object();
    EXPECT_EQ(env.value("code").toString().toStdString(), "bad_args");

    QFile f(p);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), QByteArray("alpha\nbeta\n"));
}

// ANTS-8097 — a span match_wrapped declines (here, a list item) is not
// answered with "re-send with match_wrapped:true", which the caller just did.
TEST(McpApplyEdits, Ants8097WrappedHintDoesNotRepeatTheFlag) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_FALSE(seedDoc(dir, "one two\n- three four\n").isEmpty());
    const QJsonObject e{{QStringLiteral("path"), QStringLiteral("doc.txt")},
                        {QStringLiteral("old"), QStringLiteral("one\ntwo - three")},
                        {QStringLiteral("new"), QStringLiteral("x")}};
    const auto hintOf = [&](bool flag) {
        RemoteControl rc(nullptr);
        const QJsonObject env = rc.cmdApplyEdits(
            {{QStringLiteral("caller_cwd"), dir.path()},
             {QStringLiteral("edits"), QJsonArray{e}},
             {QStringLiteral("match_wrapped"), flag}}).object();
        return env.value("skipped").toArray().at(0).toObject()
            .value("hint").toString();
    };
    const QString resend = QStringLiteral("Re-send with match_wrapped:true");
    EXPECT_TRUE(hintOf(false).contains(resend)) << hintOf(false).toStdString();
    EXPECT_FALSE(hintOf(true).isEmpty());
    EXPECT_FALSE(hintOf(true).contains(resend)) << hintOf(true).toStdString();
}
