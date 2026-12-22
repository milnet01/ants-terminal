// Feature-conformance test for spec.md — locks the regex-based parsers
// and fuzzy matcher in featurecoverage.cpp. Headless: pure text → list,
// no QApplication needed.

#include "featurecoverage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>
#include <functional>


#include <gtest/gtest.h>
using FeatureCoverage::SpecToken;
using FeatureCoverage::ChangelogBullet;

namespace {
int failures = 0;

#define CHECK(cond, msg) do {                                                \
    if (!(cond)) {                                                           \
        std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, msg);   \
        ++failures;                                                          \
    }                                                                        \
} while (0)

void expectTokens(const char *label, const QList<SpecToken> &got,
                  const QStringList &expected) {
    QStringList gotStrs;
    for (const auto &t : got) gotStrs << t.token;
    if (gotStrs == expected) return;
    std::fprintf(stderr, "FAIL %s\n  expected: [%s]\n  actual:   [%s]\n",
                 label,
                 qPrintable(expected.join(", ")),
                 qPrintable(gotStrs.join(", ")));
    ++failures;
}

// ---------------------------------------------------------------------------
// Lane 1 — extraction (invariants 1-6)
// ---------------------------------------------------------------------------

void testExtractEmpty() {
    expectTokens("extract.empty",
                 FeatureCoverage::extractSpecTokens(""), {});
}

void testExtractIdentifierShapes() {
    const QString md = R"(The `RemoteControl::dispatch` routes `"launch"` to
`cmd_launch` via `new-tab` and `helper.func`.)";
    const QList<SpecToken> got = FeatureCoverage::extractSpecTokens(md);
    // `"launch"` is NOT expected — quotes disqualify it. The other four
    // should appear in encounter order.
    expectTokens("extract.shapes", got, {
        "RemoteControl::dispatch",
        "cmd_launch",
        "new-tab",
        "helper.func",
    });
}

void testExtractShortTokensDropped() {
    const QString md = "Short: `id`, `ok`, `\\n`, `X`, `ab` all dropped; "
                       "but `valid` kept.";
    expectTokens("extract.shortDropped",
                 FeatureCoverage::extractSpecTokens(md), {"valid"});
}

void testExtractStopwordsDropped() {
    const QString md = "Code like `nullptr`, `QString`, `class`, `void` "
                       "is dropped; `MyClass` is kept.";
    expectTokens("extract.stopwords",
                 FeatureCoverage::extractSpecTokens(md), {"MyClass"});
}

void testExtractDedup() {
    const QString md = "First line mentions `someFunc`.\n"
                       "Second line has prose.\n"
                       "Third line mentions `someFunc` again.\n";
    const QList<SpecToken> got = FeatureCoverage::extractSpecTokens(md);
    CHECK(got.size() == 1, "extract.dedup size");
    if (got.size() == 1) {
        CHECK(got[0].token == "someFunc", "extract.dedup token");
        // First-occurrence wins: line 1 in 1-based counting.
        CHECK(got[0].line == 1, "extract.dedup line is first occurrence");
    }
}

void testExtractLineNumbering() {
    const QString md = "line1\nline2\nHere `myToken` appears.\n";
    const QList<SpecToken> got = FeatureCoverage::extractSpecTokens(md);
    CHECK(got.size() == 1, "extract.lineNumbering size");
    if (got.size() == 1) {
        CHECK(got[0].line == 3, "extract.lineNumbering 1-based line 3");
    }
}

// INV-6a (ANTS-2122) — a file:line citation is reduced to its file; key:value
// pairs, ids, id placeholders and test-family shorthand are not names.
void testExtractNonNames() {
    const QString md = "See `aidialog.cpp:115-137`, `flipped_count:1`, `ANTS-NN`,\n"
                       "`Inv3b`, `Ants5118Inv1`, `Foo::bar` and `Inv2_FullName`.\n"
                       // ANTS-5687 — an item id and an invariant reference.
                       "Also `ANTS-4146`, `ANTS-1237-INV-N` and `ANTS-1224-INV-1..3`.\n";
    expectTokens("extract.nonNames",
                 FeatureCoverage::extractSpecTokens(md),
                 {"aidialog.cpp", "Foo::bar", "Inv2_FullName"});
}

// ---------------------------------------------------------------------------
// Lane 1 — drift (invariants 7-8)
// ---------------------------------------------------------------------------

void testDriftPredicateFilter() {
    const QString md = "Refers to `foo_func` and `bar_func`.\n";
    auto predicate = [](const QString &t) { return t == "foo_func"; };
    const QList<SpecToken> drift =
        FeatureCoverage::findDriftTokens(md, predicate);
    CHECK(drift.size() == 1, "drift.predicate size");
    if (drift.size() == 1) {
        CHECK(drift[0].token == "bar_func", "drift.predicate token");
    }
}

void testDriftAllFound() {
    const QString md = "All exist: `alpha_one`, `beta_two`, `gamma_three`.\n";
    auto predicate = [](const QString &) { return true; };
    const QList<SpecToken> drift =
        FeatureCoverage::findDriftTokens(md, predicate);
    CHECK(drift.isEmpty(), "drift.allFound empty");
}

// ---------------------------------------------------------------------------
// Lane 2 — CHANGELOG extraction (invariants 9-13)
// ---------------------------------------------------------------------------

void testChangelogNoHeader() {
    const QString md = "Just prose. No `## ` headers.\n- Not a bullet here.\n";
    const QList<ChangelogBullet> b =
        FeatureCoverage::extractTopVersionBullets(md);
    CHECK(b.isEmpty(), "changelog.noHeader empty");
}

void testChangelogTopSectionOnly() {
    const QString md = R"(# Changelog

## [0.7.0] - 2026-04-21

### Added

- First release-note bullet.

## [0.6.0] - 2026-04-01

### Added

- Old bullet should NOT appear.
)";
    const QList<ChangelogBullet> b =
        FeatureCoverage::extractTopVersionBullets(md);
    CHECK(b.size() == 1, "changelog.topOnly size");
    if (b.size() == 1) {
        CHECK(b[0].text == "First release-note bullet.",
              "changelog.topOnly text");
    }
}

void testChangelogSectionTagging() {
    const QString md = R"(## [Unreleased]

### Added

- Added bullet.

### Fixed

- Fixed bullet.
)";
    const QList<ChangelogBullet> b =
        FeatureCoverage::extractTopVersionBullets(md);
    CHECK(b.size() == 2, "changelog.tagging size");
    if (b.size() == 2) {
        CHECK(b[0].section == "Added", "changelog.tagging [0] section");
        CHECK(b[1].section == "Fixed", "changelog.tagging [1] section");
    }
}

// INV-11 — a bullet above the first `### ` heading has no section.
void testChangelogBulletBeforeAnySection() {
    const QList<ChangelogBullet> b = FeatureCoverage::extractTopVersionBullets(
        "## [1.0.0]\n\n- Loose bullet.\n\n### Added\n\n- Added bullet.\n");
    CHECK(b.size() == 2, "changelog.noSection size");
    if (b.size() == 2) {
        CHECK(b[0].section.isEmpty(), "changelog.noSection [0] (INV-11)");
    }
}

void testChangelogSkipUnreleased() {
    // ANTS-2007 — skipUnreleased anchors on the first RELEASED version so the
    // coverage check doesn't flag in-progress (unreleased) items.
    const QString md = R"(## [Unreleased]

### Added

- WIP bullet that should be skipped.

## [0.2] - 2026-06-05

### Added

- Released bullet.
)";
    const QList<ChangelogBullet> def =
        FeatureCoverage::extractTopVersionBullets(md);
    CHECK(def.size() == 1, "changelog.skipUnreleased default size");
    if (def.size() == 1)
        CHECK(def[0].text == "WIP bullet that should be skipped.",
              "changelog.skipUnreleased default text");

    const QList<ChangelogBullet> rel =
        FeatureCoverage::extractTopVersionBullets(md, /*skipUnreleased=*/true);
    CHECK(rel.size() == 1, "changelog.skipUnreleased skipped size");
    if (rel.size() == 1)
        CHECK(rel[0].text == "Released bullet.",
              "changelog.skipUnreleased skipped text");

    // Unreleased-only changelog under skip → no bullets (nothing released).
    const QString onlyUnreleased = "## [Unreleased]\n\n### Added\n\n- X.\n";
    const QList<ChangelogBullet> none =
        FeatureCoverage::extractTopVersionBullets(onlyUnreleased,
                                                  /*skipUnreleased=*/true);
    CHECK(none.isEmpty(), "changelog.skipUnreleased only-unreleased empty");
}

void testChangelogLeadingDashStripped() {
    const QString md = "## [0.1]\n\n### Added\n\n- Foo bar.\n";
    const QList<ChangelogBullet> b =
        FeatureCoverage::extractTopVersionBullets(md);
    CHECK(b.size() == 1, "changelog.dashStripped size");
    if (b.size() == 1) {
        CHECK(b[0].text == "Foo bar.", "changelog.dashStripped text");
    }
}

void testChangelogLineNumbering() {
    // Line 1: "## [0.1]"
    // Line 2: ""
    // Line 3: "### Added"
    // Line 4: ""
    // Line 5: "- Bullet."
    const QString md = "## [0.1]\n\n### Added\n\n- Bullet.\n";
    const QList<ChangelogBullet> b =
        FeatureCoverage::extractTopVersionBullets(md);
    CHECK(b.size() == 1, "changelog.lineNumber size");
    if (b.size() == 1) {
        CHECK(b[0].line == 5, "changelog.lineNumber line==5");
    }
}

// ---------------------------------------------------------------------------
// Lane 2 — fuzzy match (invariants 14-17)
// ---------------------------------------------------------------------------

void testMatchBacktickTokenWins() {
    const QString bullet = "Remote-control — `launch` command. Seventh and "
                           "final command in the protocol surface.";
    const QStringList titles = {
        "Remote-control `launch` — convenience wrapper for new-tab",
        "Something totally unrelated about OSC sequences",
    };
    CHECK(FeatureCoverage::bulletMatchesAnyTitle(bullet, titles),
          "match.backtickWins");
}

void testMatchSignificantWordFallback() {
    // Bullet with NO backticks — fuzzy-word fallback. Significant words
    // in the bullet: "main-thread", "stall", "detector", "debug".
    // Title also has "main-thread" + "stall" — 2+ overlap.
    const QString bullet = "Main-thread stall detector (Debug Mode → Perf "
                           "category). A 200ms threshold flags hitches.";
    const QStringList titles = {
        "Main-thread stall probe for the Perf category",
    };
    CHECK(FeatureCoverage::bulletMatchesAnyTitle(bullet, titles),
          "match.significantWords");
}

void testMatchNoMatch() {
    const QString bullet = "Totally unrelated feature `zzz_alpha_widget`.";
    const QStringList titles = {
        "Remote-control `launch` — convenience wrapper",
        "OSC 133 Last Completed Command Actions",
    };
    CHECK(!FeatureCoverage::bulletMatchesAnyTitle(bullet, titles),
          "match.noMatch");
}

void testMatchEmptyTitleList() {
    CHECK(!FeatureCoverage::bulletMatchesAnyTitle("Whatever `foo`.", {}),
          "match.emptyTitles");
}

// ---------------------------------------------------------------------------
// On-disk runners (invariants 18-22)
// ---------------------------------------------------------------------------

bool writeFile(const QString &path, const QString &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(content.toUtf8());
    return true;
}

// INV-18 / INV-19 — a spec citing its own sibling test file is not drift,
// but a symbol that exists nowhere still is. Models the ANTS-4098 report:
// a Python corpus where no build manifest names the test files, so a cited
// test filename appears in no file's *contents* anywhere in the tree.
void testSpecDriftCitedFilenameResolves() {
    QTemporaryDir tmp;
    CHECK(tmp.isValid(), "specDrift.tmpdir");
    if (!tmp.isValid()) return;
    const QString root = tmp.path();

    // A src/ tree must exist or the lane self-disables and returns "".
    writeFile(root + "/src/app.py", "def render():\n    return 1\n");
    writeFile(root + "/tests/features/dashboard/test_min_size.py",
              "def test_min_size():\n    assert True\n");
    writeFile(root + "/tests/features/dashboard/spec.md",
              "# Dashboard\n\nCovered by `test_min_size.py`.\n"
              "Renamed away: `ghost_symbol_xyz`.\n");

    const QString out = FeatureCoverage::runSpecDriftCheck(root);
    CHECK(!out.contains(QStringLiteral("test_min_size.py")),
          "specDrift.citedFilenameNotDrift (INV-18)");
    CHECK(out.contains(QStringLiteral("ghost_symbol_xyz")),
          "specDrift.missingSymbolStillDrift (INV-19)");
}

// INV-23 (ANTS-2122) — a token matches as a whole word only. `onStart`
// sits inside `SessionStart` and nowhere else, so it is drift; `render`,
// `app.py` (a path) and the `::` tail of `Widget::render` resolve.
void testSpecDriftWholeWord() {
    QTemporaryDir tmp;
    CHECK(tmp.isValid(), "specDriftWord.tmpdir");
    if (!tmp.isValid()) return;
    const QString root = tmp.path();
    writeFile(root + "/src/app.py",
              "def render():\n    SessionStart = 1\n");
    writeFile(root + "/tests/features/word/spec.md",
              "# Word\n\n`onStart`, `render`, `app.py`, `Widget::render`.\n");

    const QString out = FeatureCoverage::runSpecDriftCheck(root);
    CHECK(out.contains(QStringLiteral("`onStart`")),
          "specDriftWord.insideLongerNameIsDrift (INV-23)");
    CHECK(!out.contains(QStringLiteral("`render`")),
          "specDriftWord.wholeWordResolves (INV-23)");
    CHECK(!out.contains(QStringLiteral("`app.py`")),
          "specDriftWord.pathResolves (INV-23)");
    CHECK(!out.contains(QStringLiteral("Widget::render")),
          "specDriftWord.scopedTailResolves (INV-23)");
}

// INV-20 — trailing parenthesised id only; that is where changelog_log
// writes it.
void testChangelogEntryIdExtraction() {
    CHECK(FeatureCoverage::extractChangelogEntryId(
              "**Overspend nudges land before payday** (FIBR-0042)")
              == QStringLiteral("FIBR-0042"),
          "entryId.trailing (INV-20)");
    CHECK(FeatureCoverage::extractChangelogEntryId(
              "**Overspend nudges land before payday**").isEmpty(),
          "entryId.absent (INV-20)");
    CHECK(FeatureCoverage::extractChangelogEntryId(
              "Mentions (FIBR-0042) mid-sentence and then keeps going.")
              .isEmpty(),
          "entryId.midSentenceIgnored (INV-20)");
}

// INV-21 / INV-22 — an id-keyed project: bullet prose deliberately shares
// no significant word and no backtick token with the spec's H1 title, so
// the only available join key is the ticket id. Models ANTS-4099.
void testChangelogCoverageByEntryId() {
    QTemporaryDir tmp;
    CHECK(tmp.isValid(), "changelogCoverage.tmpdir");
    if (!tmp.isValid()) return;
    const QString root = tmp.path();

    writeFile(root + "/CHANGELOG.md",
              "# Changelog\n\n"
              "## [1.2.0] - 2026-08-01\n"
              "### Added\n"
              "- **Overspend nudges land before payday** (FIBR-0042)\n"
              "- **Receipts export as one bundle** (FIBR-9999)\n"
              "- **Alert threshold evaluation is quicker**\n"
              "- **Dark mode for the settings page**\n");
    writeFile(root + "/tests/features/spending_alerts/spec.md",
              "# Alert threshold evaluation pipeline\n\n"
              "Locks the behaviour shipped as FIBR-0042.\n");

    const QString out = FeatureCoverage::runChangelogCoverageCheck(root);
    CHECK(!out.contains(QStringLiteral("FIBR-0042")),
          "changelogCoverage.idCovered (INV-21)");
    CHECK(out.contains(QStringLiteral("FIBR-9999")),
          "changelogCoverage.idUncoveredStillReported (INV-22)");
    // Without an id the title words still decide.
    CHECK(!out.contains(QStringLiteral("quicker")),
          "changelogCoverage.noIdMatchedByTitle (INV-22)");
    CHECK(out.contains(QStringLiteral("Dark mode")),
          "changelogCoverage.noIdUnmatchedReported (INV-22)");
}

} // namespace


// ---------------------------------------------------------------------------
// ANTS-5067 — the indexed predicate must agree with the unindexed one
// ---------------------------------------------------------------------------
//
// buildSourceIndex/existsInSource(index, …) exist only to answer
// existsInSource(blob, …) faster. Their whole licence is that the verdict is
// IDENTICAL, not merely usually the same: a divergence does not crash, it
// silently adds or removes a drift finding, which is the one failure nobody
// reading the audit output could detect.
//
// So assert equivalence directly, over inputs chosen to hit every branch the
// index takes — a whole identifier run, a proper substring of one (which the
// run-set cannot answer and the run-concatenation must), a path-shaped token,
// a token spanning characters in neither class (which must fall through to the
// full blob), the `::` and `.` tail fallbacks, and absent tokens of each shape.
static void testIndexedLookupMatchesUnindexed() {
    const QString blob = QStringLiteral(
        "class RemoteControl { void dispatch(); };\n"
        "#include \"featurecoverage.h\"\n"
        "docs/specs/ANTS-3600-audit-lane-contract-doc-literal.md\n"
        "int alpha_beta = 3;  // trailing comment here\n"
        "lua54-devel x-checker-data\n"
        "some words with spaces between them\n");

    const FeatureCoverage::SourceIndex index = FeatureCoverage::buildSourceIndex(blob);

    const QStringList probes = {
        // Present, whole identifier run — answered by the run set.
        QStringLiteral("RemoteControl"), QStringLiteral("dispatch"),
        QStringLiteral("alpha_beta"),
        // Present, proper substring of a run — the run set misses, the
        // run-concatenation must find it.
        QStringLiteral("Control"), QStringLiteral("emoteCont"),
        QStringLiteral("beta"), QStringLiteral("lpha"),
        // Present, path-shaped (crosses '.', ':', '/', '-').
        QStringLiteral("featurecoverage.h"), QStringLiteral("docs/specs"),
        QStringLiteral("docs/specs/ANTS-3600-audit-lane-contract-doc-literal.md"), QStringLiteral("lua54-devel"),
        QStringLiteral("x-checker-data"),
        // Present, but outside both character classes — must reach the blob.
        QStringLiteral("words with spaces"), QStringLiteral("comment here"),
        QStringLiteral("{ void dispatch"),
        // The `::` tail fallback: compound absent, tail present.
        QStringLiteral("RemoteControl::dispatch"),
        QStringLiteral("Nowhere::dispatch"),
        // …and a tail too short to qualify (<3), which must NOT resolve.
        QStringLiteral("Nowhere::ab"),
        // The `.` tail fallback: identifier-shaped tail of 4+ alpha chars.
        QStringLiteral("module.dispatch"),
        // …and one whose tail is a file extension, which must NOT resolve via
        // the tail rule (guards the `*.cpp` → `cpp` false pass).
        QStringLiteral("nosuchfile.cpp"),
        // Absent, of each shape.
        QStringLiteral("NoSuchSymbolAnywhere"), QStringLiteral("zzz/not/a/path.md"),
        QStringLiteral("absent with spaces"), QStringLiteral("Zq"),
        // Degenerate.
        QStringLiteral(""), QStringLiteral("a"),
    };

    for (const QString &tok : probes) {
        const bool unindexed = FeatureCoverage::existsInSource(blob, tok);
        const bool indexed   = FeatureCoverage::existsInSource(index, tok);
        if (unindexed != indexed) {
            std::fprintf(stderr,
                         "FAIL indexed lookup disagrees for `%s`: "
                         "unindexed=%d indexed=%d\n",
                         qPrintable(tok), int(unindexed), int(indexed));
            ++failures;
        }
    }

    // An index built from an empty blob answers false rather than crashing —
    // contractDocDriftIn returns early on an empty blob, but buildSourceIndex
    // is public and must not depend on that.
    const FeatureCoverage::SourceIndex empty = FeatureCoverage::buildSourceIndex(QString());
    CHECK(!FeatureCoverage::existsInSource(empty, QStringLiteral("anything")),
          "empty index must resolve nothing");
    CHECK(FeatureCoverage::existsInSource(empty, QStringLiteral("anything"))
              == FeatureCoverage::existsInSource(QString(), QStringLiteral("anything")),
          "empty index must agree with an empty blob");
}


static int runMain() {
    // Reset counter so `--gtest_repeat` and re-entry from a single
    // binary don't accumulate failures across runs (the variable is
    // file-scope, not function-local, by intent — many helpers read it).
    failures = 0;
    testExtractEmpty();
    testExtractIdentifierShapes();
    testExtractShortTokensDropped();
    testExtractStopwordsDropped();
    testExtractDedup();
    testExtractLineNumbering();
    testExtractNonNames();

    testDriftPredicateFilter();
    testDriftAllFound();

    testChangelogNoHeader();
    testChangelogTopSectionOnly();
    testChangelogSectionTagging();
    testChangelogBulletBeforeAnySection();
    testChangelogSkipUnreleased();
    testChangelogLeadingDashStripped();
    testChangelogLineNumbering();

    testMatchBacktickTokenWins();
    testMatchSignificantWordFallback();
    testMatchNoMatch();
    testMatchEmptyTitleList();

    testSpecDriftCitedFilenameResolves();
    testSpecDriftWholeWord();
    testIndexedLookupMatchesUnindexed();
    testChangelogEntryIdExtraction();
    testChangelogCoverageByEntryId();

    if (failures > 0) {
        std::fprintf(stderr, "\n%d test(s) failed.\n", failures);
        return 1;
    }
    std::fprintf(stderr, "All feature-coverage tests passed.\n");
    return 0;
}

TEST(FeatureCoverage, Main) {
    ASSERT_EQ(0, runMain());
}

// ANTS-5100 — the source blob is bounded. Every matching file was read whole
// with no limit, so one vendored minified bundle or a large JSON fixture went
// into memory in full. A file over maxFileBytes is skipped, and the blob stops
// at maxBlobBytes and says so.
TEST(FeatureCoverage, Ants5100SourceBlobIsBounded) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(writeFile(root + "/src/small.cpp", "int SmallToken = 1;\n"));
    ASSERT_TRUE(writeFile(root + "/data/huge.json",
                          QString(3 * 1024 * 1024, QLatin1Char('x')) +
                              QStringLiteral("HugeToken")));

    FeatureCoverage::BlobOptions o;
    const QString blob = FeatureCoverage::buildProjectSourceBlob(root, o);
    EXPECT_TRUE(blob.contains(QStringLiteral("SmallToken")));
    EXPECT_FALSE(blob.contains(QStringLiteral("HugeToken")))
        << "a file over the per-file cap must not be read into the blob";

    bool cut = false;
    FeatureCoverage::BlobOptions tight;
    tight.maxBlobBytes = 8;
    tight.truncatedOut = &cut;
    const QString small = FeatureCoverage::buildProjectSourceBlob(root, tight);
    EXPECT_TRUE(cut) << "a blob that hits its total cap must say so";
    EXPECT_LE(small.toUtf8().size(), 64);
}

// ANTS-5623 — in a git project the blob honours .gitignore: it reads the
// files git lists (tracked, plus untracked ones not ignored), so an ignored
// generated tree outside AuditEngine::excludedDirNames() is not read and its
// paths do not enter the manifest. Outside git the walk is unchanged.
TEST(FeatureCoverage, Ants5623SourceBlobHonoursGitignore) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        GTEST_SKIP() << "git not installed";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(writeFile(root + "/.gitignore", "gen/\n"));
    ASSERT_TRUE(writeFile(root + "/src/kept.cpp", "int KeptToken = 1;\n"));
    ASSERT_TRUE(writeFile(root + "/src/fresh.cpp", "int FreshToken = 1;\n"));
    ASSERT_TRUE(writeFile(root + "/gen/out.cpp", "int IgnoredToken = 1;\n"));
    auto git = [&](const QStringList &args) {
        QProcess p;
        p.setWorkingDirectory(root);
        p.start(QStringLiteral("git"), args);
        return p.waitForFinished(10000) && p.exitCode() == 0;
    };
    // A nested repo (not a submodule): git lists it as one "libs/inner/" entry.
    ASSERT_TRUE(writeFile(root + "/libs/inner/nested.cpp", "int NestedToken = 1;\n"));
    ASSERT_TRUE(git({QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(git({QStringLiteral("-C"), QStringLiteral("libs/inner"),
                     QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(git({QStringLiteral("add"), QStringLiteral("src/kept.cpp")}));

    FeatureCoverage::BlobOptions o;
    o.appendPathManifest = true;
    const QString blob = FeatureCoverage::buildProjectSourceBlob(root, o);
    EXPECT_TRUE(blob.contains(QStringLiteral("KeptToken")));
    EXPECT_TRUE(blob.contains(QStringLiteral("FreshToken")))
        << "an untracked file git does not ignore is still read";
    EXPECT_FALSE(blob.contains(QStringLiteral("IgnoredToken")))
        << "a file under a .gitignore'd directory must not be read";
    EXPECT_FALSE(blob.contains(QStringLiteral("gen/out.cpp")))
        << "nor listed in the path manifest";
    EXPECT_TRUE(blob.contains(QStringLiteral("NestedToken")))
        << "a nested repo's files are walked as before, not dropped";
}

// ANTS-6389 — the `.`-tail fallback is for `module.func` shorthand. A file
// name whose extension happens to appear in the source (`config.json` beside a
// `parse_json` symbol) is not present, nor is a path.
TEST(FeatureCoverage, Ants6389FileExtensionTailDoesNotMatch) {
    const QString blob = QStringLiteral("void parse_json() {}\nint read_yaml;\n");
    const auto index = FeatureCoverage::buildSourceIndex(blob);
    for (const QString &tok : {QStringLiteral("config.json"),
                               QStringLiteral("docs/settings.yaml"),
                               QStringLiteral("data/config.json")}) {
        EXPECT_FALSE(FeatureCoverage::existsInSource(blob, tok)) << tok.toStdString();
        EXPECT_FALSE(FeatureCoverage::existsInSource(index, tok)) << tok.toStdString();
    }
    // The shorthand it exists for still resolves.
    EXPECT_TRUE(FeatureCoverage::existsInSource(blob, QStringLiteral("codec.parse_json")));
    EXPECT_TRUE(FeatureCoverage::existsInSource(index, QStringLiteral("codec.parse_json")));
}

// ANTS-6523 — every whole-file read in the drift and coverage checks stops at
// BlobOptions' per-file bound, so an id past it in a feature file is unseen.
TEST(FeatureCoverage, Ants6523FeatureFilesAreReadToTheBound) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(writeFile(root + "/CHANGELOG.md",
                          "# Changelog\n\n## [1.2.0] - 2026-08-01\n### Added\n"
                          "- **Receipts export as one bundle** (FIBR-7777)\n"));
    ASSERT_TRUE(writeFile(root + "/tests/features/receipts/spec.md",
                          "# Bundle writer\n\nNo id here.\n"));
    const qint64 bound = FeatureCoverage::BlobOptions{}.maxFileBytes;
    ASSERT_TRUE(writeFile(root + "/tests/features/receipts/fixture.bin",
                          QString(int(bound) + 1024 * 1024, QLatin1Char('x'))
                              + QStringLiteral(" FIBR-7777\n")));
    const QString out = FeatureCoverage::runChangelogCoverageCheck(root);
    EXPECT_TRUE(out.contains(QStringLiteral("FIBR-7777")))
        << "an id past the per-file bound counted as covered, so the file was read whole";
}

// ANTS-6652 — a file skipped for its size sets truncatedOut, as the total
// bound does, and a drift lane with findings then says its index is
// incomplete: a name held only in the skipped file reads as drift.
TEST(FeatureCoverage, Ants6652BoundedBlobIsReportedByTheDriftLanes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(writeFile(root + "/src/app.py", "def render():\n    return 1\n"));
    ASSERT_TRUE(writeFile(root + "/tests/features/word/spec.md",
                          "# Word\n\nRenamed away: `ghost_symbol_xyz`.\n"));
    ASSERT_TRUE(writeFile(root + "/docs/standards/s.md",
                          "# S\n\nRenamed away: `ghost_literal_abc`.\n"));
    const QString note = QStringLiteral(".:1: the source index is incomplete");

    EXPECT_FALSE(FeatureCoverage::runSpecDriftCheck(root).contains(note))
        << "an unbounded blob adds no line";
    EXPECT_FALSE(FeatureCoverage::runContractDocDriftStandardsCheck(root).contains(note));

    const qint64 bound = FeatureCoverage::BlobOptions{}.maxFileBytes;
    ASSERT_TRUE(writeFile(root + "/data/huge.json",
                          QString(int(bound) + 1024, QLatin1Char('x'))));
    bool cut = false;
    FeatureCoverage::BlobOptions o;
    o.truncatedOut = &cut;
    FeatureCoverage::buildProjectSourceBlob(root, o);
    EXPECT_TRUE(cut) << "a file skipped for its size must say so";

    const QString spec = FeatureCoverage::runSpecDriftCheck(root);
    EXPECT_TRUE(spec.startsWith(note)) << spec.toStdString();
    EXPECT_TRUE(spec.contains(QStringLiteral("ghost_symbol_xyz")));
    const QString docs = FeatureCoverage::runContractDocDriftStandardsCheck(root);
    EXPECT_TRUE(docs.startsWith(note)) << docs.toStdString();
    EXPECT_TRUE(docs.contains(QStringLiteral("ghost_literal_abc")));
}

// ANTS-7281 — a spec's title is its first heading past a leading blank line
// or HTML comment, so the CHANGELOG entry it covers is not reported.
TEST(FeatureCoverage, Ants7281TitleSkipsLeadingBlankAndComment) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(writeFile(root + "/CHANGELOG.md",
                          "# Changelog\n\n## [1.2.0] - 2026-08-01\n### Added\n"
                          "- **Receipts export as one bundle**\n"
                          "- **Overspend nudges land before payday**\n"));
    ASSERT_TRUE(writeFile(root + "/tests/features/a/spec.md",
                          "\n# Receipts export as one bundle\n"));
    ASSERT_TRUE(writeFile(root + "/tests/features/b/spec.md",
                          "<!-- generated -->\n# Overspend nudges land before payday\n"));
    ASSERT_TRUE(writeFile(root + "/tests/features/c/spec.md", "# Unrelated widget\n"));
    const QString out = FeatureCoverage::runChangelogCoverageCheck(root);
    EXPECT_FALSE(out.contains(QStringLiteral("Receipts export"))) << out.toStdString();
    EXPECT_FALSE(out.contains(QStringLiteral("Overspend nudges"))) << out.toStdString();
}
