// Feature-conformance test for ANTS-2221 — read_region markdown `section:`
// selector. MD-1..MD-7 drive the pure ReadRegion::extract; MD-8 source-greps
// the handler + schema wiring. See spec.md + ROADMAP ANTS-2221 (DOOM S3).

#include "../../_support/expect.h"
#include "readregion.h"

#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <string>

#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

using ants_test::contains;

QString joinLines(const QJsonObject &env) {
    QString out;
    for (const auto &v : env.value(QStringLiteral("lines")).toArray())
        out += v.toString() + QLatin1Char('\n');
    return out;
}

// One spec-shaped fixture. Line numbers (1-based):
//  1 # Spec Title
//  2 (blank)
//  3 Intro prose.
//  4 (blank)
//  5 ## 4.1 Overview
//  6 Overview body.
//  7 (blank)
//  8 ## 4.2 Emission model
//  9 The emission model body.
// 10 (blank)
// 11 ### 4.2.1 Details
// 12 Detail text.
// 13 (blank)
// 14 ## 5 Examples
// 15 ```bash
// 16 # not a heading — inside a fence
// 17 echo hi
// 18 ```
// 19 Trailing example prose.
// 20 (blank)
// 21 ## 6 Cleanup
// 22 Cleanup body, last section.
const char *kDoc =
    "# Spec Title\n"                  // 1
    "\n"                              // 2
    "Intro prose.\n"                  // 3
    "\n"                              // 4
    "## 4.1 Overview\n"              // 5
    "Overview body.\n"               // 6
    "\n"                              // 7
    "## 4.2 Emission model\n"        // 8
    "The emission model body.\n"     // 9
    "\n"                              // 10
    "### 4.2.1 Details\n"            // 11
    "Detail text.\n"                 // 12
    "\n"                              // 13
    "## 5 Examples\n"                // 14
    "```bash\n"                       // 15
    "# not a heading — inside a fence\n"  // 16
    "echo hi\n"                       // 17
    "```\n"                           // 18
    "Trailing example prose.\n"      // 19
    "\n"                              // 20
    "## 6 Cleanup\n"                 // 21
    "Cleanup body, last section.\n"; // 22

QJsonObject extractSection(const QString &path, const char *section) {
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(kDoc);
    f.close();
    ReadRegion::Options opts;
    opts.section = QString::fromLatin1(section);
    return ReadRegion::extract(path, opts);
}

QString writeDoc(QTemporaryDir &dir, const char *name) {
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    QDir().mkpath(root + "/docs");
    return root + "/docs/" + QLatin1String(name);
}

// ANTS-2234 — write an arbitrary doc body then resolve `section` against it.
QJsonObject extractFrom(const QString &path, const char *doc,
                        const char *section) {
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(doc);
    f.close();
    ReadRegion::Options opts;
    opts.section = QString::fromLatin1(section);
    return ReadRegion::extract(path, opts);
}

}  // namespace

// MD-1 — body by slug: heading line through the line before the next
// same-or-higher heading. Echoes section + section_slug.
TEST(ReadRegionMdSection, BodyBySlug) {
    QTemporaryDir dir;
    const QJsonObject env =
        extractSection(writeDoc(dir, "a.md"), "4-2-emission-model");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 8);
    EXPECT_EQ(env.value("end_line").toInt(), 13);  // before "## 5 Examples"
    EXPECT_EQ(env.value("section").toString().toStdString(), "4-2-emission-model");
    EXPECT_EQ(env.value("section_slug").toString().toStdString(),
              "4-2-emission-model");
    const QString body = joinLines(env);
    EXPECT_TRUE(body.contains(QStringLiteral("The emission model body.")));
    EXPECT_TRUE(body.contains(QStringLiteral("### 4.2.1 Details")));  // MD-3
    EXPECT_FALSE(body.contains(QStringLiteral("## 5 Examples")));
}

// MD-2 — body by heading text resolves the same range (idempotent slug).
TEST(ReadRegionMdSection, BodyByHeadingText) {
    QTemporaryDir dir;
    const QJsonObject env =
        extractSection(writeDoc(dir, "b.md"), "4.2 Emission model");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 8);
    EXPECT_EQ(env.value("end_line").toInt(), 13);
    EXPECT_EQ(env.value("section_slug").toString().toStdString(),
              "4-2-emission-model");
}

// MD-3 — a nested ### subsection resolves to its own (smaller) range, ending
// at the next same-or-higher heading (the following ##).
TEST(ReadRegionMdSection, SubheadingRange) {
    QTemporaryDir dir;
    const QJsonObject env =
        extractSection(writeDoc(dir, "c.md"), "4-2-1-details");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 11);
    EXPECT_EQ(env.value("end_line").toInt(), 13);
}

// MD-4 — the last section runs to EOF.
TEST(ReadRegionMdSection, LastSectionToEof) {
    QTemporaryDir dir;
    const QJsonObject env = extractSection(writeDoc(dir, "d.md"), "6-cleanup");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 21);
    EXPECT_EQ(env.value("end_line").toInt(), 22);
    EXPECT_TRUE(joinLines(env).contains(QStringLiteral("last section")));
}

// MD-5 — a '#' inside a fenced code block is not a heading boundary; the
// Examples section spans the fence and the trailing prose.
TEST(ReadRegionMdSection, FenceAware) {
    QTemporaryDir dir;
    const QJsonObject env = extractSection(writeDoc(dir, "e.md"), "5-examples");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 14);
    EXPECT_EQ(env.value("end_line").toInt(), 20);  // before "## 6 Cleanup"
    const QString body = joinLines(env);
    EXPECT_TRUE(body.contains(QStringLiteral("# not a heading")));
    EXPECT_TRUE(body.contains(QStringLiteral("Trailing example prose.")));
    EXPECT_FALSE(body.contains(QStringLiteral("## 6 Cleanup")));
}

// A `~~~` fence hides a heading as a backtick one does.
TEST(ReadRegionMdSection, TildeFenceAware) {
    QTemporaryDir dir;
    const char *doc =
        "# Spec\n"
        "## One\n"
        "~~~\n"
        "## not a heading\n"
        "~~~\n"
        "After the fence.\n"
        "## Two\n";
    const QJsonObject env = extractFrom(writeDoc(dir, "t.md"), doc, "one");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 2);
    EXPECT_EQ(env.value("end_line").toInt(), 6);
}

// MD-6 — unknown slug refuses with section_not_found.
TEST(ReadRegionMdSection, NotFound) {
    QTemporaryDir dir;
    const QJsonObject env = extractSection(writeDoc(dir, "f.md"), "nope-nope");
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "section_not_found");
}

// MD-7 — selector exclusivity: section + line range, and section + symbol,
// both refuse with bad_args.
TEST(ReadRegionMdSection, SelectorExclusivity) {
    QTemporaryDir dir;
    const QString path = writeDoc(dir, "g.md");
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kDoc);
        f.close();
    }
    {
        ReadRegion::Options opts;
        opts.section  = QStringLiteral("4-2-emission-model");
        opts.hasLine  = true;
        opts.startLine = 1;
        opts.endLine   = 2;
        const QJsonObject env = ReadRegion::extract(path, opts);
        EXPECT_FALSE(env.value("ok").toBool());
        EXPECT_EQ(env.value("code").toString().toStdString(), "bad_args");
    }
    {
        ReadRegion::Options opts;
        opts.section = QStringLiteral("4-2-emission-model");
        opts.symbol  = QStringLiteral("Foo");
        const QJsonObject env = ReadRegion::extract(path, opts);
        EXPECT_FALSE(env.value("ok").toBool());
        EXPECT_EQ(env.value("code").toString().toStdString(), "bad_args");
    }
}

// MD-9 (ANTS-2234) — a short title resolves a heading carrying a trailing
// parenthetical, when it uniquely prefixes one heading. The echoed
// section_slug is the RESOLVED heading slug, not the input.
TEST(ReadRegionMdSection, ShortTitlePrefixResolvesParenthetical) {
    QTemporaryDir dir;
    const char *doc =
        "# Build Spec\n"
        "## 7. Build order (cheapest-first; independently verifiable)\n"
        "Body for build order.\n"
        "## 8. Cleanup\n"
        "Cleanup body.\n";
    const QJsonObject env =
        extractFrom(writeDoc(dir, "h.md"), doc, "7. Build order");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 2);
    EXPECT_EQ(env.value("end_line").toInt(), 3);  // before "## 8. Cleanup"
    EXPECT_EQ(env.value("section_slug").toString().toStdString(),
              "7-build-order-cheapest-first-independently-verifiable");
    EXPECT_TRUE(joinLines(env).contains(QStringLiteral("Body for build order.")));
}

// MD-10 (ANTS-2234) — a short title that prefixes ≥2 headings refuses with
// section_ambiguous + the candidate slugs, rather than guessing.
TEST(ReadRegionMdSection, AmbiguousPrefixRefuses) {
    QTemporaryDir dir;
    const char *doc =
        "# Amb Spec\n"
        "## 3. Setup (local)\n"
        "Local setup.\n"
        "## 3. Setup (remote)\n"
        "Remote setup.\n";
    const QJsonObject env =
        extractFrom(writeDoc(dir, "i.md"), doc, "3. Setup");
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "section_ambiguous");
    const QJsonArray cands = env.value("candidates").toArray();
    EXPECT_EQ(cands.size(), 2);
}

// MD-11 (ANTS-2234) — an exact slug still wins even when it ALSO prefixes a
// longer heading; the prefix fallback only fires when no exact match exists.
TEST(ReadRegionMdSection, ExactMatchWinsOverPrefix) {
    QTemporaryDir dir;
    const char *doc =
        "# Spec\n"
        "## 3. Setup\n"
        "Bare setup body.\n"
        "## 3. Setup (extended)\n"
        "Extended setup body.\n";
    const QJsonObject env =
        extractFrom(writeDoc(dir, "j.md"), doc, "3. Setup");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 2);
    EXPECT_EQ(env.value("section_slug").toString().toStdString(), "3-setup");
    EXPECT_TRUE(joinLines(env).contains(QStringLiteral("Bare setup body.")));
}

// MD-12 (ANTS-2234) — the full parenthetical heading text still resolves
// exactly (back-compat: prefix logic must not regress the exact path).
TEST(ReadRegionMdSection, FullParentheticalTextStillResolves) {
    QTemporaryDir dir;
    const char *doc =
        "# Build Spec\n"
        "## 7. Build order (cheapest-first; independently verifiable)\n"
        "Body for build order.\n";
    const QJsonObject env = extractFrom(
        writeDoc(dir, "k.md"), doc,
        "7. Build order (cheapest-first; independently verifiable)");
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 2);
    EXPECT_EQ(env.value("section_slug").toString().toStdString(),
              "7-build-order-cheapest-first-independently-verifiable");
}

// MD-13 (ANTS-5345) — a title without its section number resolves a numbered
// heading, the trailing parenthetical included.
TEST(ReadRegionMdSection, TitleResolvesPastLeadingSectionNumber) {
    QTemporaryDir dir;
    const char *doc =
        "# Spec\n"
        "## 4. Design\n"
        "### 4.8 As built (2026-09-10)\n"
        "As-built body.\n"
        "## 5. Tests\n";
    const QJsonObject env = extractFrom(writeDoc(dir, "l.md"), doc, "As built");
    ASSERT_TRUE(env.value("ok").toBool()) << env.value("code").toString().toStdString();
    EXPECT_EQ(env.value("start_line").toInt(), 3);
    EXPECT_EQ(env.value("end_line").toInt(), 4);
    EXPECT_EQ(env.value("section_slug").toString().toStdString(), "4-8-as-built-2026-09-10");
}

// MD-14 (ANTS-5345) — a title that matches two numbered headings once their
// numbers are stripped refuses section_ambiguous, as MD-10 does.
TEST(ReadRegionMdSection, StrippedNumberAmbiguityRefuses) {
    QTemporaryDir dir;
    const char *doc =
        "# Spec\n"
        "## 3. Setup\n"
        "One.\n"
        "## 7. Setup\n"
        "Two.\n";
    const QJsonObject env = extractFrom(writeDoc(dir, "m.md"), doc, "Setup");
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "section_ambiguous");
    EXPECT_EQ(env.value("candidates").toArray().size(), 2);
}

// MD-15 (ANTS-6802) — a bare section number picks the heading whose leading
// number equals it, not every subsection that starts with it.
TEST(ReadRegionMdSection, BareSectionNumberPicksExactNumber) {
    QTemporaryDir dir;
    const char *doc =
        "# Spec\n"
        "## 4. Design\n"
        "Design body.\n"
        "### 4.1 Layout\n"
        "### 4.2 Colours\n"
        "## 5. Tests\n"
        "### 4.1 Layout\n";
    const QString path = writeDoc(dir, "n.md");
    QJsonObject env = extractFrom(path, doc, "4");
    ASSERT_TRUE(env.value("ok").toBool()) << env.value("code").toString().toStdString();
    EXPECT_EQ(env.value("start_line").toInt(), 2);
    EXPECT_EQ(env.value("end_line").toInt(), 5);
    EXPECT_EQ(env.value("section_slug").toString().toStdString(), "4-design");
    env = extractFrom(path, doc, "4.2");
    ASSERT_TRUE(env.value("ok").toBool()) << env.value("code").toString().toStdString();
    EXPECT_EQ(env.value("start_line").toInt(), 5);
    // The same number on two headings is still refused.
    env = extractFrom(path, doc, "4.1");
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "section_ambiguous");
    EXPECT_EQ(env.value("candidates").toArray().size(), 2);
}

// MD-8 — handler + schema wiring (the handler needs a live MainWindow).
TEST(ReadRegionMdSection, WiringContract) {
    expect_reset();
    const std::string rc =
        ants_test::slurpRemoteControl();
    const std::string ci =
        ants_test::slurpClaudeIntegration();
    expect(contains(rc, "opts.section") &&
           contains(rc, "QStringLiteral(\"section\")"),
           "MD-8a", "cmdReadRegion does not read the section arg");
    expect(contains(ci, "props[\"section\"]"),
           "MD-8b",
           "read_region inputSchema does not declare the section property");
    EXPECT_EQ(0, expect_failures())
        << expect_failures() << " ANTS-2221 wiring invariant(s) failed";
}

// MD-9 (ANTS-3674) — a heading after an inline span that DEMONSTRATES a fence
// still resolves. CommonMark forbids a backtick in a backtick fence's info
// string, so ```` ```cpp ```` on one line is an inline code span, not an
// opener. The hand-rolled tracker this replaced read it as an opener and went
// blind to every later heading, refusing `section_not_found` on any document
// that teaches fenced code — docs/specs/ANTS-3661-doc-symbols-resolve-identifiers-doc.md, live, before the fix.
TEST(ReadRegionMdSection, InlineFenceExampleDoesNotBlindTheScan) {
    QTemporaryDir dir;
    const char *doc =
        "# Spec\n"
        "## 1. Problem\n"
        "Harvest spans (fence-aware, so a\n"
        "```` ```cpp ```` sample is skipped), then keep the span.\n"
        "\n"
        "```\n"
        "a real fenced block\n"
        "```\n"
        "\n"
        "## 5. Out of scope\n"
        "Body for out of scope.\n";
    const QJsonObject env =
        extractFrom(writeDoc(dir, "m.md"), doc, "5. Out of scope");
    ASSERT_TRUE(env.value("ok").toBool())
        << "section_not_found after an inline fence example: "
        << env.value("code").toString().toStdString();
    EXPECT_EQ(env.value("start_line").toInt(), 10);
}

// No row here for the CommonMark closer-LENGTH rule (a 3-backtick line must
// not close a 4-backtick fence). Writing one revealed that
// `MarkdownScan::fenceMask` closes on the fence CHARACTER alone —
// `c == openFence`, no length comparison — so the rule is unimplemented in the
// shared primitive that every markdown consumer in the tree now calls, not in
// this caller. Asserting it here would either fail against correct-for-this-
// layer code or, if written to the current behaviour, freeze the gap. Filed as
// ANTS-3678 against MarkdownScan, where the fix belongs and where one change
// serves all six consumers.

// ─────────────────────────────────────────────────────────────────────
// ANTS-4350 — a section_not_found refusal carries `candidates`, the same
// field and shape section_ambiguous already emits, so a caller handles
// both branches with one code path.
//
// Reported FIVE times independently (OneUp, DOOM ×2, LocalWebServerManager,
// claude_config), and the reports settled the ranking between them: DOOM's
// second repro had the WORDS right and the number invented, which a
// leading-number heuristic cannot resolve, so word overlap is primary and
// the numeric prefix is the tiebreak.
// ─────────────────────────────────────────────────────────────────────
namespace {

const char *kCandDoc =
    "# Doc\n"
    "\n"
    "## 5. Data & resources\n"
    "Body.\n"
    "\n"
    "### GPU profiler slots\n"
    "Nested body.\n"
    "\n"
    "## 6. Performance\n"
    "Body.\n";

QStringList candidatesOf(const QJsonObject &env) {
    QStringList out;
    for (const auto v : env.value("candidates").toArray()) out << v.toString();
    return out;
}

}  // namespace

// The words are right and the number is invented — DOOM's second repro.
// A shared-leading-token heuristic returns nothing here; word overlap
// returns the answer outright, which is why it is primary.
TEST(ReadRegionMdSection, NotFoundOffersWordOverlapCandidates) {
    QTemporaryDir dir;
    const QJsonObject env =
        extractFrom(writeDoc(dir, "c.md"), kCandDoc, "5. GPU profiler slots");
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "section_not_found");

    const QStringList cands = candidatesOf(env);
    ASSERT_FALSE(cands.isEmpty()) << "the refusal must carry candidates";
    EXPECT_EQ(cands.first().toStdString(), "gpu-profiler-slots")
        << "word overlap must outrank the numeric prefix — the real heading "
           "is a ### child with no number of its own";
}

// The number is right and the words are wrong — DOOM's first repro and
// LocalWebServerManager's. The numeric prefix is what resolves it.
TEST(ReadRegionMdSection, NotFoundFallsBackToNumericPrefix) {
    QTemporaryDir dir;
    const QJsonObject env = extractFrom(writeDoc(dir, "c.md"), kCandDoc,
                                        "5. Targets, shaders and barriers");
    EXPECT_FALSE(env.value("ok").toBool());
    const QStringList cands = candidatesOf(env);
    ASSERT_FALSE(cands.isEmpty());
    // Asserting the numeric-prefix PROPERTY, not a hand-guessed slug: how a
    // heading's `&` and `.` render is MarkdownScan's business, not this
    // test's, and pinning it here would fail on a punctuation change that
    // broke nothing.
    EXPECT_TRUE(cands.first().startsWith(QStringLiteral("5")))
        << "no word overlaps, so the shared leading number decides; got "
        << cands.first().toStdString();
}

// A query sharing nothing still gets the heading list rather than a dead
// end — LocalWebServerManager's point that for a standards file the list is
// short, so an unranked fallback still turns a refusal into an answer.
TEST(ReadRegionMdSection, NotFoundStillListsHeadingsWhenNothingScores) {
    QTemporaryDir dir;
    const QJsonObject env =
        extractFrom(writeDoc(dir, "c.md"), kCandDoc, "zzz-unrelated-xyz");
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_FALSE(candidatesOf(env).isEmpty())
        << "an unranked heading list beats nothing at all";
}

// ---------------------------------------------------------------------------
// ANTS-4520 — a heading inside a blockquote is a heading.
//
// `> ## Foo` refused `section_not_found` and the ANTS-4350 candidate list
// omitted it, so a caller could not tell a missing heading from an
// unsupported shape and doubted their spelling. Not exotic: a OneUp plan
// document uses blockquoted headings as its standing convention for run-state
// blocks — one `> ## You are here` above a stack of `> ## Previously` — and
// its session handoff says to read the *You are here* block FIRST. So the one
// section a new session is told to read was the one section mode could not
// address.
//
// It degraded in the worst direction too: the fallback is workspace_search for
// the literal text then read_region with a LINE RANGE — three calls instead of
// one, and a line range is exactly the stale-anchor problem section mode
// exists to remove. On a file that grows a new block at the top every session,
// a range cached from one session is wrong by the next.

// The reporter's shape. 1-based lines in the comment column.
static const char *kQuotedDoc =
    "> ## You are here\n"        // 1
    "> Run state for the session.\n"  // 2
    ">\n"                        // 3
    "> ### A nested note\n"      // 4
    "> Nested body.\n"           // 5
    ">\n"                        // 6
    "> ## Previously\n"          // 7
    "> The older block.\n"       // 8
    "\n"                         // 9
    "## Plain section\n"         // 10
    "Plain body.\n";             // 11

// B1 — the block a session is told to read first resolves by name.
TEST(ReadRegionMdSection, Ants4520BlockquotedHeadingResolves) {
    QTemporaryDir dir;
    const QJsonObject env =
        extractFrom(writeDoc(dir, "plan.md"), kQuotedDoc, "you-are-here");
    ASSERT_TRUE(env.value("ok").toBool())
        << "a `> ## ` heading must be addressable: "
        << env.value("error").toString().toStdString();
    EXPECT_EQ(env.value("start_line").toInt(), 1);
    EXPECT_EQ(env.value("section_slug").toString().toStdString(),
              "you-are-here");
    const QString body = joinLines(env);
    EXPECT_TRUE(body.contains(QStringLiteral("Run state for the session.")));
    EXPECT_TRUE(body.contains(QStringLiteral("Nested body.")))
        << "a DEEPER quoted heading is nested, not a terminator";
    EXPECT_FALSE(body.contains(QStringLiteral("The older block.")))
        << "the next same-level quoted heading ends the section";
}

// B2 — the depth rule, in the direction that actually bites: a quoted section
// must not swallow the plain section after it. Terminating only on
// same-or-higher level at the SAME quote depth would run `> ## Previously` to
// EOF and hand back the whole rest of the file.
TEST(ReadRegionMdSection, Ants4520QuotedSectionDoesNotSwallowPlainOne) {
    QTemporaryDir dir;
    const QString path = writeDoc(dir, "plan.md");

    const QJsonObject prev = extractFrom(path, kQuotedDoc, "previously");
    ASSERT_TRUE(prev.value("ok").toBool());
    EXPECT_EQ(prev.value("start_line").toInt(), 7);
    EXPECT_EQ(prev.value("end_line").toInt(), 9)
        << "a shallower-quoted heading always terminates";
    EXPECT_FALSE(joinLines(prev).contains(QStringLiteral("Plain body.")));

    // …and the unquoted heading is unaffected by the quoted ones above it.
    const QJsonObject plain = extractFrom(path, kQuotedDoc, "plain-section");
    ASSERT_TRUE(plain.value("ok").toBool());
    EXPECT_EQ(plain.value("start_line").toInt(), 10);
    EXPECT_EQ(plain.value("end_line").toInt(), 11);
}

// B3 — the fence rule still wins. `>` prefix stripping must not become a way
// to smuggle a heading out of a code block: ANTS-3674 is the defect where a
// document that TEACHES markdown lost every heading after its first fence.
TEST(ReadRegionMdSection, Ants4520FencedQuotedHeadingIsStillNotAHeading) {
    QTemporaryDir dir;
    static const char *kDocWithFence =
        "# Title\n"
        "\n"
        "```markdown\n"
        "> ## Only an example\n"
        "```\n"
        "\n"
        "## Real section\n"
        "Real body.\n";
    const QJsonObject env =
        extractFrom(writeDoc(dir, "teach.md"), kDocWithFence, "only-an-example");
    EXPECT_FALSE(env.value("ok").toBool())
        << "a quoted heading inside a fence is sample text, not syntax";
}

// ANTS-4770 — MD-16. A test contract numbers its rules in bold, not by heading.
TEST(ReadRegionMdSection, Ants4770BoldedNameResolvesWhenNoHeadingDoes) {
    QTemporaryDir dir;
    static const char *kContract =
        "# Contract\n"                            // 1
        "\n"                                      // 2
        "- **INV-1** — the first.\n"              // 3
        "  More of it.\n"                         // 4
        "  - nested item\n"                       // 5
        "\n"                                      // 6
        "  A second paragraph.\n"                 // 7
        "- plain item\n"                          // 8
        "- **INV-10 — a title.** Ten.\n"          // 9
        "\n"                                      // 10
        "Prose after the list.\n"                 // 11
        "\n"                                      // 12
        "**RULE-1 — the listing.** Text.\n"       // 13
        "\n"                                      // 14
        "- its own list\n"                        // 15
        "\n"                                      // 16
        "**RULE-2.** Next.\n"                     // 17
        "\n"                                      // 18
        "```\n"                                  // 19
        "- **INV-7** sample\n"                    // 20
        "```\n"                                  // 21
        "## Setup notes\n"                        // 22
        "- **Setup** — an item.\n"                // 23
        "- **TWICE** — one.\n"                    // 24
        "- **TWICE** — two.\n";                   // 25
    const QString path = writeDoc(dir, "spec.md");
    const auto lines = [&](const char *want) {
        const QJsonObject env = extractFrom(path, kContract, want);
        return env.value("ok").toBool()
            ? std::to_string(env.value("start_line").toInt()) + "-"
                + std::to_string(env.value("end_line").toInt())
            : env.value("code").toString().toStdString();
    };
    EXPECT_EQ(lines("INV-1"), "3-7") << "not INV-10, and with its nested lines";
    EXPECT_EQ(lines("INV-10"), "9-9");
    EXPECT_EQ(lines("RULE-1"), "13-15");
    EXPECT_EQ(lines("rule-2"), "17-21");
    EXPECT_EQ(lines("Setup"), "22-25") << "a heading wins";
    EXPECT_EQ(lines("INV-7"), "section_not_found") << "a fenced example";
    EXPECT_EQ(lines("TWICE"), "section_ambiguous");
    EXPECT_TRUE(extractFrom(path, kContract, "TWICE").value("error").toString()
                    .contains("lines 24, 25"));
}

// MD-16 — a name opens its item or paragraph, may wrap, and an item ends where
// Markdown ends it.
TEST(ReadRegionMdSection, Ants4770NamesThatWrapOrOnlyMentionARule) {
    QTemporaryDir dir;
    static const char *kContract =
        "- **INV-1** — a.\n"                      // 1
        "- **INV-2** — unlike\n"                  // 2
        "  **INV-1** it is late, and\n"           // 3
        "**INV-1** opens no paragraph here.\n"    // 4
        "- **INV-3 — the command registers a\n"   // 5
        "  trap.** It runs.\n"                    // 6
        "- **INV-4** — last.\n"                   // 7
        "\n"                                      // 8
        "```\n"                                  // 9
        "code\n"                                  // 10
        "```\n"                                  // 11
        "Prose.\n"                                // 12
        "\n"                                      // 13
        "**RULE-1.** The reader must\n"           // 14
        "**never** block.\n"                      // 15
        "\n"                                      // 16
        "**RULE-2 — a title\n"                    // 17
        "over two lines.** Text.\n";              // 18
    const QString path = writeDoc(dir, "spec.md");
    const auto lines = [&](const char *want) {
        const QJsonObject env = extractFrom(path, kContract, want);
        return env.value("ok").toBool()
            ? std::to_string(env.value("start_line").toInt()) + "-"
                + std::to_string(env.value("end_line").toInt())
            : env.value("code").toString().toStdString();
    };
    EXPECT_EQ(lines("INV-1"), "1-1");
    EXPECT_EQ(lines("INV-2"), "2-4");
    EXPECT_EQ(lines("INV-3"), "5-6");
    EXPECT_EQ(lines("inv-3-the-command-registers-a-trap"), "5-6");
    EXPECT_EQ(lines("INV-4"), "7-7");
    EXPECT_EQ(lines("RULE-1"), "14-15");
    EXPECT_EQ(lines("RULE-2"), "17-18");
}
