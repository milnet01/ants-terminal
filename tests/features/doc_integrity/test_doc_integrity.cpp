// ANTS-3601 — DocIntegrity engine conformance test. Headless: builds fixture
// doc trees in a temp dir and drives DocIntegrity::check directly (Qt6::Core
// only, no widgets). See spec.md for the invariant map.

#include "docintegrity.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <string>

#include <gtest/gtest.h>

using DocIntegrity::Finding;
using DocIntegrity::Kind;

namespace {

bool writeFile(const QString &path, const QString &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(content.toUtf8());
    return true;
}

int countKind(const QList<Finding> &fs, Kind k) {
    int n = 0;
    for (const Finding &f : fs)
        if (f.kind == k) ++n;
    return n;
}

// Does any finding of kind `k` mention `needle` in its message?
bool hasMention(const QList<Finding> &fs, Kind k, const QString &needle) {
    for (const Finding &f : fs)
        if (f.kind == k && f.message.contains(needle)) return true;
    return false;
}

// Canonical root path for a temp dir (resolves /tmp symlinks etc.).
QString canon(const QTemporaryDir &d) {
    return QFileInfo(d.path()).canonicalFilePath();
}

// Failure detail: a red line should say what the run actually saw, not only
// which predicate failed (ANTS-5055).
std::string render(const QList<Finding> &fs) {
    if (fs.isEmpty()) return "(no findings)";
    QStringList out;
    for (const Finding &f : fs)
        out << QStringLiteral("kind=%1 %2:%3 %4")
                   .arg(int(f.kind)).arg(f.file, QString::number(f.line), f.message);
    return out.join(QStringLiteral(" | ")).toStdString();
}

// ANTS-5055 — a doc with an early link to a heading that appears only after
// a small byte offset. Real bug: ROADMAP.md exceeds maxDocBytes and its own
// links to later headings come back as false dead_anchor findings. A small
// maxDocBytes (an Options field, not a fixture size) stands in for the real
// 2 MiB budget so the fixture stays a few hundred bytes.
QString writeOversizeFixture(const QString &root) {
    QString body = QStringLiteral("# Title\n\n");
    body += QStringLiteral("See [Section B](#section-b) below.\n\n");
    body += QString(100, QLatin1Char('x')) + QStringLiteral("\n");  // padding past the cut
    body += QStringLiteral("## Section B\n\ncontent\n");
    const QString rel = QStringLiteral("docs/oversize.md");
    writeFile(root + "/" + rel, body);
    return rel;
}

}  // namespace

// ---- gfmSlug case table (INV-13) -------------------------------------------
TEST(DocIntegritySlug, GithubSluggerCases) {
    using DocIntegrity::gfmSlug;
    // Live mcp-feedback-files.md anchors:
    EXPECT_EQ(gfmSlug("Contributor don'ts"), QStringLiteral("contributor-donts"));
    EXPECT_EQ(gfmSlug("Maintainer compaction (v2 \xE2\x80\x94 `compact_resolved`) "
                      "\xE2\x80\x94 ANTS-3443"),
              QStringLiteral("maintainer-compaction-v2--compact_resolved--ants-3443"));
    // Emoji → leading dash (constructed, pinned to github-slugger):
    EXPECT_EQ(gfmSlug(QString::fromUtf8("\xF0\x9F\x93\x8B Roadmap")),
              QStringLiteral("-roadmap"));
    // Trailing ATX hashes are stripped by extractHeadings, not gfmSlug; here we
    // confirm underscores are kept and case is lowered.
    EXPECT_EQ(gfmSlug("compact_resolved"), QStringLiteral("compact_resolved"));
    // Duplicate suffix (2nd identical base → -1).
    QHash<QString, int> seen;
    EXPECT_EQ(gfmSlug("Setup", seen), QStringLiteral("setup"));
    EXPECT_EQ(gfmSlug("Setup", seen), QStringLiteral("setup-1"));
}

// INV-1 — in-doc dead anchor. INV-3 (fence) — a fenced heading/anchor is inert.
TEST(DocIntegrity, DeadAnchorAndFence) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# Real Heading\n"
                          "See [x](#missing) and [y](#real-heading).\n"
                          "\n"
                          "```\n"
                          "# Fake\n"
                          "[z](#real)\n"       // fenced link — inert
                          "```\n"
                          "Also [w](#fake) below.\n"));  // #fake heading is fenced → dead
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::DeadAnchor), 2);       // #missing, #fake
    EXPECT_TRUE(hasMention(fs, Kind::DeadAnchor, "missing"));
    EXPECT_TRUE(hasMention(fs, Kind::DeadAnchor, "fake"));
    EXPECT_FALSE(hasMention(fs, Kind::DeadAnchor, "real"));  // #real-heading valid; #real fenced
}

// INV-2 — duplicate-disambiguated slug resolves; the next suffix does not.
TEST(DocIntegrity, DuplicateHeadingSlugs) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "## Setup\n## Setup\n"
                          "[a](#setup-1)\n"));  // 2nd occurrence → valid
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}), Kind::DeadAnchor), 0);

    ASSERT_TRUE(writeFile(root + "/docs/b.md",
                          "## Setup\n## Setup\n"
                          "[a](#setup-2)\n"));  // no third Setup → dead
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/b.md"}), Kind::DeadAnchor), 1);
}

// ANTS-6275 — headings follow MarkdownScan::atxHeading: an indented heading
// still owns its anchor, a four-space indent is code, and a closing '#' run is
// not part of the text.
TEST(DocIntegrity, Ants6275HeadingsFollowTheSharedAtxRule) {
    const QStringList lines{QStringLiteral("  ## Indented ##"),
                            QStringLiteral("    ## Code block"),
                            QStringLiteral("#\tTabbed")};
    const auto hs = DocIntegrity::headings(lines, QVector<bool>(lines.size(), false));
    ASSERT_EQ(hs.size(), 2);
    EXPECT_EQ(hs[0].level, 2);
    EXPECT_EQ(hs[0].text, QStringLiteral("Indented"));
    EXPECT_EQ(hs[0].slug, QStringLiteral("indented"));
    EXPECT_EQ(hs[1].text, QStringLiteral("Tabbed"));
}

// INV-4 — broken vs existing relative link (any extension). INV-5 — external
// and pure-anchor links are never broken.
TEST(DocIntegrity, BrokenLinks) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/src/real.cpp", "int x;\n"));
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n"
                          "[a](./gone.md)\n"
                          "[b](../src/real.cpp)\n"
                          "[c](https://example.com/x)\n"
                          "[d](#h)\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 1);
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, "gone.md"));
}

// ANTS-7171 — a CommonMark link title is not part of the target path.
TEST(DocIntegrity, Ants7171LinkTitleIsNotPartOfTheTarget) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/x.md", "# X\n"));
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "[a](x.md \"Title\")\n"
                          "[b](x.md 'Title')\n"
                          "[c](gone.md \"Title\")\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 1);
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, "gone.md"));
}

// INV-5b (ANTS-3623) — a link inside an INLINE code span is prose about a
// link, not a link. Fenced blocks were already skipped; inline spans were
// not, and that was the dominant false-positive source: 21 of 22
// broken_link findings over this project's own doc tree were back-ticked
// examples, 12 of them in doc_integrity's own spec, which must contain
// `[text](target)` samples to describe what the checker does.
TEST(DocIntegrity, InlineCodeSpansNotHarvested) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n"
                          "Prose about `[text](gone-a.md)` as an example.\n"
                          "Double ticks ``[t](gone-b.md)`` too.\n"
                          "A placeholder `[text](url)` and `[x](int idx)`.\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 0)
        << "back-ticked example links must not be harvested";
}

// INV-5c (ANTS-3623) — masking must not swallow a REAL link whose *text* is
// code. `[`a/b.md`](a/b.md)` is the house style for citing a file, and the
// brackets and target sit outside the span, so it must still be checked.
// This is the case that makes "delete the span" wrong and "blank it" right.
TEST(DocIntegrity, RealLinkWithCodeTextStillChecked) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/here.md", "# ok\n"));
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n"
                          "See [`here.md`](here.md) and [`gone.md`](gone.md).\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 1)
        << "a real link with code-formatted text must still be checked";
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, "gone.md"));
}

// INV-5d (ANTS-3635a) — a code span may cross a newline (CommonMark § 6.1),
// so the tail of a multi-line span is still prose about a link. This is the
// live docs/specs/ANTS-1150-ui-chrome-state-persistence-phase.md:197-198 shape: one span wrapping a C++ lambda
// whose second line reads `[this](int idx)`.
TEST(DocIntegrity, MultiLineInlineCodeSpanNotHarvested) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n"
                          "The handler is `[this](gone-a.md)\n"
                          "and [more](gone-b.md)` — one span, two lines.\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 0)
        << "the tail of a multi-line code span must not be harvested";
}

// INV-5e (ANTS-3635a) — the converse guard on INV-5d. An UNMATCHED backtick
// run is literal text per CommonMark, so it must mask nothing; and the
// forward search for a closing run stops at a blank line, since an inline
// span cannot cross a paragraph break. Without both, one stray backtick
// would silently stop the checker on every line below it.
TEST(DocIntegrity, UnmatchedBacktickDoesNotSwallowLinks) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n"
                          "A stray ` backtick with no partner.\n"
                          "Then [x](gone-a.md) below it.\n"
                          "\n"
                          "New paragraph, opens ` here and never closes.\n"
                          "So [y](gone-b.md) is still checked.\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 2)
        << "an unmatched backtick must leave following links harvestable";
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, "gone-a.md"));
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, "gone-b.md"));
}

// INV-6 — a root-escaping link (relative escape AND absolute target) is
// skipped, never probed, never treated as an in-root file.
TEST(DocIntegrity, RootEscapeSkipped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n"
                          "[x](../../outside.md)\n"
                          "[y](/etc/passwd)\n"
                          "[z](/docs/foo.md)\n"
                          "[miss](nope.md)\n"));   // control: links after are read
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 1);
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, "nope.md"));
    EXPECT_EQ(countKind(fs, Kind::DeadAnchor), 0);
}

// INV-7 — missing H2 section flags TocGap; a covered TOC yields none.
TEST(DocIntegrity, TocCoverage) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    // TOC missing the "Beta" section.
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "## Contents\n"
                          "\n"
                          "- [Alpha](#alpha)\n"
                          "\n"
                          "## Alpha\ntext\n"
                          "## Beta\ntext\n"));
    auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::TocGap), 1);
    EXPECT_TRUE(hasMention(fs, Kind::TocGap, "Beta"));

    // Add the Beta entry → covered.
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "## Contents\n"
                          "\n"
                          "- [Alpha](#alpha)\n"
                          "- [Beta](#beta)\n"
                          "\n"
                          "## Alpha\ntext\n"
                          "## Beta\ntext\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}), Kind::TocGap), 0);
}

// ANTS-3836 — a WRAPPED TOC entry does not end the Contents run. Before the
// fix, detectToc() broke at the first line that was not itself a list item, so
// an entry continued onto a second line truncated the TOC there and every
// section below was reported missing from a Contents list that named it.
//
// The continuation here begins "2.4 delta ·" — the real shape from
// docs/specs/ANTS-1870-audit-run-precise-since-last.md, and one no ordered-list pattern matches, since
// `2.4` is not `2.` followed by a space.
TEST(DocIntegrity, WrappedTocEntryDoesNotEndTheRun) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "## Contents\n"
                          "\n"
                          "1. [Alpha](#1-alpha)\n"
                          "2. [Beta](#2-beta) — 2.1 one · 2.2 two · 2.3 three ·\n"
                          "   2.4 delta · 2.5 echo\n"
                          "3. [Gamma](#3-gamma)\n"
                          "4. [Delta](#4-delta)\n"
                          "\n"
                          "## 1. Alpha\ntext\n"
                          "## 2. Beta\ntext\n"
                          "## 3. Gamma\ntext\n"
                          "## 4. Delta\ntext\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::TocGap), 0)
        << "entries 3 and 4 sit BELOW a wrapped entry and are listed in the "
           "Contents; neither is a gap";

    // The check still works through a wrap: drop Delta's entry, keep the wrap.
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "## Contents\n"
                          "\n"
                          "1. [Alpha](#1-alpha)\n"
                          "2. [Beta](#2-beta) — 2.1 one · 2.2 two · 2.3 three ·\n"
                          "   2.4 delta · 2.5 echo\n"
                          "3. [Gamma](#3-gamma)\n"
                          "\n"
                          "## 1. Alpha\ntext\n"
                          "## 2. Beta\ntext\n"
                          "## 3. Gamma\ntext\n"
                          "## 4. Delta\ntext\n"));
    const auto fs2 = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs2, Kind::TocGap), 1)
        << "a genuinely absent entry must still be reported past a wrap";
    EXPECT_TRUE(hasMention(fs2, Kind::TocGap, "Delta"));
}

// INV-8 — a duplicate TOC entry (same slug twice) is a TocGap.
TEST(DocIntegrity, DuplicateTocEntry) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "## Contents\n"
                          "\n"
                          "- [Alpha](#alpha)\n"
                          "- [Alpha again](#alpha)\n"
                          "\n"
                          "## Alpha\ntext\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_TRUE(hasMention(fs, Kind::TocGap, "duplicate"));
}

// INV-9 — a doc with no TOC region never produces a TocGap.
TEST(DocIntegrity, NoTocNoGap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md", "## Alpha\n## Beta\ntext\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}), Kind::TocGap), 0);
}

// INV-9b (ANTS-3634) — a TOC region whose items carry no `#anchor` link at all
// yields no slugs to match against, so check 3 must stand down rather than
// report every section missing. Real shape: docs/specs/ANTS-2023-soft-warn-cat-head-tail.md, whose TOC
// lists plain-text `- §1 Problem` items — it produced 8 false TocGaps.
TEST(DocIntegrity, LinklessTocNotReportedAsGaps) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "## Contents\n"
                          "\n"
                          "- §1 Problem\n"
                          "- §2 Surface\n"
                          "\n"
                          "## 1. Problem\ntext\n"
                          "## 2. Surface\ntext\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}), Kind::TocGap), 0);

    // A TOC that DOES use anchors keeps full coverage — the stand-down is
    // scoped to the zero-entry case, not "any linkless item" (§ 2.5 already
    // skips an individual linkless bullet without ending the run).
    ASSERT_TRUE(writeFile(root + "/docs/b.md",
                          "## Contents\n"
                          "\n"
                          "- Sections\n"            // linkless parent bullet
                          "- [Alpha](#alpha)\n"
                          "\n"
                          "## Alpha\ntext\n"
                          "## Beta\ntext\n"));
    const auto fs = DocIntegrity::check(root, {"docs/b.md"});
    EXPECT_EQ(countKind(fs, Kind::TocGap), 1);
    EXPECT_TRUE(hasMention(fs, Kind::TocGap, "Beta"));
}

// INV-12 — pure: two runs identical, no files written.
TEST(DocIntegrity, PureNoState) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md", "# H\n[x](#missing)\n"));
    const auto listing = [&] {
        QStringList out;
        QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) out << it.next();
        out.sort();
        return out;
    };
    const QStringList before = listing();
    const auto a = DocIntegrity::check(root, {"docs/a.md"});
    const auto b = DocIntegrity::check(root, {"docs/a.md"});
    ASSERT_EQ(a.size(), b.size());
    ASSERT_FALSE(a.isEmpty());
    for (int i = 0; i < a.size(); ++i) {
        EXPECT_EQ(a.at(i).kind, b.at(i).kind);
        EXPECT_EQ(a.at(i).file, b.at(i).file);
        EXPECT_EQ(a.at(i).line, b.at(i).line);
        EXPECT_EQ(a.at(i).message, b.at(i).message);
    }
    EXPECT_EQ(before, listing());  // no cache/output file created anywhere
}

// INV-14 — no more than maxDocsPerRun docs are read.
TEST(DocIntegrity, DocsCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    QStringList rel;
    for (int i = 0; i < 7; ++i) {
        const QString p = QStringLiteral("docs/d%1.md").arg(i);
        ASSERT_TRUE(writeFile(root + "/" + p, "# H\n"));
        rel << p;
    }
    DocIntegrity::Options opts;
    opts.maxDocsPerRun = 3;
    QStringList checked;
    DocIntegrity::check(root, rel, opts, &checked);
    EXPECT_EQ(checked.size(), 3);
}

// INV-15 — a relDocs entry naming no openable file is silently excluded.
TEST(DocIntegrity, MissingDocSkipped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/real.md", "# H\n"));
    QStringList checked;
    DocIntegrity::check(root, {"docs/real.md", "docs/typo.md"}, {}, &checked);
    ASSERT_EQ(checked.size(), 1);
    EXPECT_EQ(checked.first(), QStringLiteral("docs/real.md"));
}

// INV-17 — cross-doc anchor resolution opens only in-scope docs; an
// out-of-scope existing target gets no anchor check, a missing one is broken.
TEST(DocIntegrity, CrossDocReadBound) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    // out.md exists but is NOT in relDocs; its #foo anchor is bogus but must
    // NOT be flagged (its body is never opened for anchor checking).
    ASSERT_TRUE(writeFile(root + "/docs/out.md", "# Something Else\n"));
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n"
                          "[a](out.md#foo)\n"     // out.md exists, out of scope
                          "[b](gone.md#x)\n"));    // missing → broken
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});  // out.md NOT in scope
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 1);
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, "gone.md"));
    EXPECT_EQ(countKind(fs, Kind::DeadAnchor), 0);  // out.md#foo not anchor-checked

    // With out.md IN scope, its bogus anchor now flags.
    const auto fs2 = DocIntegrity::check(root, {"docs/a.md", "docs/out.md"});
    EXPECT_EQ(countKind(fs2, Kind::DeadAnchor), 1);
}

// ANTS-7810 — with resolveOutOfScopeAnchors, an existing Markdown target
// outside relDocs is read for its headings, so a dead anchor into it is
// reported. Its read counts against maxDocsPerRun, and a non-Markdown target
// is never read.
TEST(DocIntegrity, Ants7810OutOfScopeAnchorChecked) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/out.md", "# Something Else\n"));
    ASSERT_TRUE(writeFile(root + "/docs/out2.md", "# Other\n"));
    ASSERT_TRUE(writeFile(root + "/docs/notes.txt", "plain\n"));
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n"
                          "[c](notes.txt#x)\n"             // not Markdown, never read
                          "[a](out.md#foo)\n"              // dead
                          "[b](out.md#something-else)\n"   // resolves
                          "[d](out2.md#bar)\n"));          // dead
    DocIntegrity::Options opts;
    opts.resolveOutOfScopeAnchors = true;
    const auto fs = DocIntegrity::check(root, {"docs/a.md"}, opts);
    EXPECT_EQ(countKind(fs, Kind::DeadAnchor), 2);
    EXPECT_TRUE(hasMention(fs, Kind::DeadAnchor, "out.md"));
    EXPECT_TRUE(hasMention(fs, Kind::DeadAnchor, "out2.md"));

    // a.md plus one read fill a cap of 2: out.md is read, out2.md is not, and
    // notes.txt, never read, takes none of the budget.
    opts.maxDocsPerRun = 2;
    const auto capped = DocIntegrity::check(root, {"docs/a.md"}, opts);
    EXPECT_EQ(countKind(capped, Kind::DeadAnchor), 1);
    EXPECT_TRUE(hasMention(capped, Kind::DeadAnchor, "out.md"));

    opts.maxDocsPerRun = 1;   // a.md fills the cap, so nothing else is read
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}, opts), Kind::DeadAnchor), 0);
}

// Per-doc caps — headings and links past them are not collected.
TEST(DocIntegrity, PerDocCaps) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# H\n## Two\n[a](#two)\n[b](#missing)\n"));
    const auto deadAnchors = [&](const DocIntegrity::Options &opts) {
        return countKind(DocIntegrity::check(root, {"docs/a.md"}, opts), Kind::DeadAnchor);
    };
    EXPECT_EQ(deadAnchors({}), 1);                 // only #missing

    DocIntegrity::Options links;
    links.maxLinksPerDoc = 1;                      // #missing is never read
    EXPECT_EQ(deadAnchors(links), 0);

    DocIntegrity::Options headings;
    headings.maxHeadingsPerDoc = 1;                // "Two" is never read
    EXPECT_EQ(deadAnchors(headings), 2);
}

// ---- ANTS-5055 — oversize documents are skipped, not truncated-and-checked -

// INV-23 (ANTS-5055, docs/specs/ANTS-3601-deterministic-doc-integrity-check.md) — a document over maxDocBytes is
// not opened or parsed at all, so it contributes no finding — including no
// DeadAnchor for its own earlier link to a heading that sits past the cut.
// Before this fix, DocIntegrity::check read only the first maxDocBytes bytes
// and still ran every checker over that partial read, so the heading past the
// cut was never extracted and the earlier link resolved against an
// incomplete slug set — a false dead_anchor. ROADMAP.md hits this for real:
// it regularly exceeds maxDocBytes and its own links to later sections come
// back as false positives.
TEST(DocIntegrity, Ants5055OversizeDocNoDeadAnchorForLateHeading) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    const QString rel = writeOversizeFixture(root);

    DocIntegrity::Options opts;
    opts.maxDocBytes = 60;  // cuts inside the padding, well before "Section B"
    ASSERT_GT(QFileInfo(root + "/" + rel).size(), opts.maxDocBytes)
        << "fixture must genuinely exceed the budget or this test proves nothing";

    const auto fs = DocIntegrity::check(root, {rel}, opts);
    EXPECT_EQ(countKind(fs, Kind::DeadAnchor), 0)
        << "an oversize document must not be parsed at all: " << render(fs);
}

// INV-24 (ANTS-5055) — an oversize document is excluded from checkedDocs — it
// was never read, so it is not "checked". Mirrors doc_lint's too_large skip
// (doclint.cpp: a file over the byte cap is never opened, and never appended
// to Result::checkedDocs) rather than silently truncating it and still
// listing it as checked.
TEST(DocIntegrity, Ants5055OversizeDocExcludedFromCheckedDocs) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    const QString rel = writeOversizeFixture(root);

    DocIntegrity::Options opts;
    opts.maxDocBytes = 60;
    ASSERT_GT(QFileInfo(root + "/" + rel).size(), opts.maxDocBytes);

    QStringList checked;
    DocIntegrity::check(root, {rel}, opts, &checked);
    EXPECT_FALSE(checked.contains(rel))
        << "an oversize document must not be listed as checked; checkedDocs="
        << checked.join(", ").toStdString();
}

// INV-25 (ANTS-5055) — guard: a document AT OR UNDER maxDocBytes is
// unaffected by the size gate. A genuine dead anchor in such a document is
// still reported, and the document is still listed as checked — the fix
// changes behaviour only for documents that exceed the budget.
TEST(DocIntegrity, Ants5055UnderLimitDeadAnchorStillReported) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    const QString body = QStringLiteral("# Title\n\n[a](#really-missing)\n");
    ASSERT_TRUE(writeFile(root + "/docs/small.md", body));

    DocIntegrity::Options opts;
    opts.maxDocBytes = 1024;  // comfortably over this doc's actual size
    ASSERT_LE(QFileInfo(root + "/docs/small.md").size(), opts.maxDocBytes);

    QStringList checked;
    const auto fs = DocIntegrity::check(root, {"docs/small.md"}, opts, &checked);
    EXPECT_EQ(countKind(fs, Kind::DeadAnchor), 1)
        << "a genuinely dead anchor in an under-limit doc must still be "
           "reported: " << render(fs);
    EXPECT_TRUE(checked.contains(QStringLiteral("docs/small.md")))
        << "an under-limit doc must still be listed as checked";
}

// ---- ANTS-3700 — heading_sequence ------------------------------------------

// INV-16 — the reported shape: a sibling lower than its predecessor is an
// out-of-order finding, and the number that "went missing" ahead of it is NOT
// separately reported as a gap, because it turns up later under the same
// parent. This is the spec-format.md case that survived three cold-eyes loops.
TEST(DocIntegrity, HeadingSequenceSwappedSiblings) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# Doc\n\n"
                          "### 5.6 Sixth\n\n"
                          "### 5.8 Eighth\n\n"
                          "### 5.7 Seventh\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::HeadingSequence), 1)
        << "a swapped pair is ONE defect; reporting the hole at 5.8 as well "
           "would double-count it";
    EXPECT_TRUE(hasMention(fs, Kind::HeadingSequence,
                           QStringLiteral("5.7 is out of order")));
}

// INV-17b — a genuine hole (no sibling ever fills it) IS a gap, named.
TEST(DocIntegrity, HeadingSequenceRealGap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# Doc\n\n"
                          "## 1. One\n\n"
                          "## 2. Two\n\n"
                          "## 5. Five\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::HeadingSequence), 1);
    EXPECT_TRUE(hasMention(fs, Kind::HeadingSequence, QStringLiteral("skips 3, 4")))
        << "the gap must name the missing numbers, not just its own";
}

// INV-18 — a repeated number is a duplicate, distinct from a gap.
TEST(DocIntegrity, HeadingSequenceDuplicate) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# Doc\n\n"
                          "## 1. One\n\n"
                          "## 2. Two\n\n"
                          "## 2. Two again\n"));
    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_EQ(countKind(fs, Kind::HeadingSequence), 1);
    EXPECT_TRUE(hasMention(fs, Kind::HeadingSequence,
                           QStringLiteral("duplicate section number 2")));
}

// INV-19 — the quiet cases. Nested numbering is grouped by numeric parent, so
// interleaved depths are clean; prose headings, an H1 title, a group that
// simply starts above 1, and fenced examples are all untouched.
TEST(DocIntegrity, HeadingSequenceQuietCases) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# 9. Title numbered oddly\n\n"
                          "## 1. One\n\n"
                          "### 1.1 First child\n\n"
                          "### 1.2 Second child\n\n"
                          "## 2. Two\n\n"
                          "### 2.1 Child\n\n"
                          "## Prose heading\n\n"
                          "## 3. Three\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}),
                        Kind::HeadingSequence), 0);

    // A doc whose sections start at 2 is an excerpt, not a defect.
    ASSERT_TRUE(writeFile(root + "/docs/b.md",
                          "# Doc\n\n## 2. Two\n\n## 3. Three\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/b.md"}),
                        Kind::HeadingSequence), 0);

    // Fenced headings are inert (fence-awareness is shared with checks 1-3).
    ASSERT_TRUE(writeFile(root + "/docs/c.md",
                          "# Doc\n\n## 1. One\n\n```\n## 9. Fenced\n```\n\n"
                          "## 2. Two\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/c.md"}),
                        Kind::HeadingSequence), 0);
}

// ANTS-7908 — a release heading ("## 0.7.59 — released …") names a version,
// not an outline position. A roadmap gives a section only to releases that
// filed items, so 0.7.57 then 0.7.59 is not a gap. A three-part outline
// number followed by a title word is still checked.
TEST(DocIntegrity, HeadingSequenceSkipsReleaseHeadings) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# Roadmap\n\n"
                          "## 0.7.57 — released 2026-04-30\n\n"
                          "## 0.7.59 — released 2026-04-30\n\n"
                          "### 0.6.13 – minor\n\n"
                          "### 0.6.15 (problem version)\n\n"
                          "## 0.7.62\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}),
                        Kind::HeadingSequence), 0)
        << "a skipped release number is not a missing section";

    ASSERT_TRUE(writeFile(root + "/docs/b.md",
                          "# Doc\n\n"
                          "#### 3.5.1 First\n\n"
                          "#### 3.5.3 Third\n"));
    const auto fs = DocIntegrity::check(root, {"docs/b.md"});
    EXPECT_EQ(countKind(fs, Kind::HeadingSequence), 1);
    EXPECT_TRUE(hasMention(fs, Kind::HeadingSequence, QStringLiteral("skips 3.5.2")))
        << "an outline gap under a three-part number is still a gap";
}

// ANTS-4878 — a MIRROR region is its own numbering scope. Seen on
// docs/standards/documentation.md, whose delta half numbers its sections and
// whose mirrored copy then starts at 1 again: read as one run that is an
// out-of-order section plus a duplicate for every number the copy reuses, and
// neither half can be edited to settle it — the copy must equal its owner byte
// for byte, and renumbering the delta half distorts a document to suit a copy.
TEST(DocIntegrity, HeadingSequenceMirrorRegionIsItsOwnScope) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);

    // Both halves correctly numbered, each starting at 1.
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# Doc\n\n"
                          "## 1. Delta one\n\n"
                          "## 2. Delta two\n\n"
                          "<!-- MIRROR BEGIN ~/.claude/standards/a.md -->\n\n"
                          "## 1. Owner one\n\n"
                          "## 2. Owner two\n\n"
                          "<!-- MIRROR END -->\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}),
                        Kind::HeadingSequence), 0)
        << "the copy's numbering is its own; sequencing it against the delta "
           "half is what produced the false duplicates";

    // The scope must not buy quiet by blinding the check: a real defect
    // INSIDE the mirrored half is still reported.
    ASSERT_TRUE(writeFile(root + "/docs/b.md",
                          "# Doc\n\n"
                          "## 1. Delta one\n\n"
                          "<!-- MIRROR BEGIN ~/.claude/standards/b.md -->\n\n"
                          "## 1. Owner one\n\n"
                          "## 2. Owner two\n\n"
                          "## 2. Owner two again\n\n"
                          "<!-- MIRROR END -->\n"));
    const auto fs = DocIntegrity::check(root, {"docs/b.md"});
    EXPECT_EQ(countKind(fs, Kind::HeadingSequence), 1);
    EXPECT_TRUE(hasMention(fs, Kind::HeadingSequence,
                           QStringLiteral("duplicate section number 2")));

    // And a hole in the document's OWN text is still reported with a mirrored
    // region present below it.
    ASSERT_TRUE(writeFile(root + "/docs/c.md",
                          "# Doc\n\n"
                          "## 1. Delta one\n\n"
                          "## 5. Delta five\n\n"
                          "<!-- MIRROR BEGIN ~/.claude/standards/c.md -->\n\n"
                          "## 1. Owner one\n\n"
                          "<!-- MIRROR END -->\n"));
    EXPECT_TRUE(hasMention(DocIntegrity::check(root, {"docs/c.md"}),
                           Kind::HeadingSequence,
                           QStringLiteral("skips 2, 3, 4")));
}

// ANTS-6634 — a CRLF document reads as its LF twin. Lines were split on `\n`
// with the `\r` kept, so the end-anchored MIRROR markers never matched and a
// heading's closing `##` was never stripped from its slug.
TEST(DocIntegrity, CrlfDocumentReadsAsItsLfTwin) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);

    ASSERT_TRUE(writeFile(root + "/docs/m.md",
                          "# Doc\r\n\r\n"
                          "## 1. Delta one\r\n\r\n"
                          "<!-- MIRROR BEGIN ~/.claude/standards/m.md -->\r\n\r\n"
                          "## 1. Owner one\r\n\r\n"
                          "<!-- MIRROR END -->\r\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/m.md"}),
                        Kind::HeadingSequence), 0)
        << "the CRLF mirror markers were not recognised";

    ASSERT_TRUE(writeFile(root + "/docs/h.md",
                          "# Doc\r\n\r\n"
                          "## Setup ##\r\n\r\n"
                          "See [setup](#setup).\r\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/h.md"}),
                        Kind::DeadAnchor), 0)
        << "the closing ## stayed in the CRLF heading's slug";
}

// ---- ANTS-3719 — ungranted_tool --------------------------------------------
//
// Requested by the claude_config session. A Claude Code skill declares its
// tools in `allowed-tools:` frontmatter and names the MCP verbs it needs in its
// body; when the two drift the skill cannot be executed as written. Measured
// over the live ~/.claude corpus when this shipped: 18 skills carry
// allowed-tools, zero drift — so these fixtures are the whole test surface and
// the check ships as a regression guard, which is what the reporter asked for
// (the defect recurred once already, reintroduced by a commit that added a
// dependency without touching the frontmatter).

// INV-23b — a verb the body calls and the frontmatter never granted is reported
// once, naming the verb.
TEST(DocIntegrity, UngrantedToolReported) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/s.md",
                          "---\n"
                          "name: demo\n"
                          "allowed-tools: [Read, mcp__ants__doc_integrity]\n"
                          "---\n\n"
                          "# Demo\n\n"
                          "Run `mcp__ants__doc_integrity` first, then\n"
                          "`mcp__ants__doc_citations` over the same set.\n"));
    const auto fs = DocIntegrity::check(root, {"docs/s.md"});
    EXPECT_EQ(countKind(fs, Kind::UngrantedTool), 1)
        << "the granted verb must not be reported alongside the ungranted one";
    EXPECT_TRUE(hasMention(fs, Kind::UngrantedTool,
                           QStringLiteral("mcp__ants__doc_citations")));
}

// INV-24b — one finding per verb, at its first mention, however often the body
// repeats it. A skill naming its main verb a dozen times must not produce a
// dozen findings, or the check becomes the noise class it exists to avoid.
TEST(DocIntegrity, UngrantedToolDeduplicatesPerVerb) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/s.md",
                          "---\n"
                          "allowed-tools: [Read]\n"
                          "---\n\n"
                          "Call `mcp__ants__spec_query` here.\n"
                          "Then `mcp__ants__spec_query` again.\n"
                          "And once more: `mcp__ants__spec_query`.\n"));
    const auto fs = DocIntegrity::check(root, {"docs/s.md"});
    ASSERT_EQ(countKind(fs, Kind::UngrantedTool), 1);
    for (const Finding &f : fs) {
        if (f.kind == Kind::UngrantedTool) {
            EXPECT_EQ(f.line, 5) << "reported at the FIRST mention";
        }
    }
}

// INV-25b — the quiet cases, each of which would make this check unusable if it
// fired: a doc with no frontmatter at all (almost every doc in a docs tree), a
// skill that declares no allowed-tools key (nothing to contradict), a verb
// mentioned only inside a fence, and a verb named in a DIFFERENT frontmatter
// key — `description:` must not silently grant what allowed-tools omits.
TEST(DocIntegrity, UngrantedToolQuietCases) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);

    // (a) no frontmatter — an ordinary doc that happens to name a verb.
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# Notes\n\nUse `mcp__ants__git_state` for status.\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/a.md"}),
                        Kind::UngrantedTool), 0);

    // (b) frontmatter without an allowed-tools key — declares nothing.
    ASSERT_TRUE(writeFile(root + "/docs/b.md",
                          "---\nname: x\n---\n\n`mcp__ants__git_state`\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/b.md"}),
                        Kind::UngrantedTool), 0);

    // (c) the only mention is inside a fence — an example, not a mandate.
    ASSERT_TRUE(writeFile(root + "/docs/c.md",
                          "---\nallowed-tools: [Read]\n---\n\n"
                          "```\nmcp__ants__git_state\n```\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/c.md"}),
                        Kind::UngrantedTool), 0);

    // (d) granted in a block list, not an inline array.
    ASSERT_TRUE(writeFile(root + "/docs/d.md",
                          "---\nallowed-tools:\n  - Read\n"
                          "  - mcp__ants__git_state\n---\n\n"
                          "`mcp__ants__git_state`\n"));
    EXPECT_EQ(countKind(DocIntegrity::check(root, {"docs/d.md"}),
                        Kind::UngrantedTool), 0);
}

// INV-26 — a verb named in `description:` is NOT granted. The granted set is
// read from allowed-tools' own value, so a skill whose description advertises a
// verb it never granted is still caught. This is the case a whole-frontmatter
// scan would silently pass.
TEST(DocIntegrity, UngrantedToolDescriptionDoesNotGrant) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/s.md",
                          "---\n"
                          "allowed-tools: [Read]\n"
                          "description: wraps mcp__ants__git_state for you\n"
                          "---\n\n"
                          "Call `mcp__ants__git_state`.\n"));
    const auto fs = DocIntegrity::check(root, {"docs/s.md"});
    EXPECT_EQ(countKind(fs, Kind::UngrantedTool), 1)
        << "description: must not act as a grant";
}

// ANTS-4641 — a numbering gap the document itself accounts for.
//
// `skills/review-tests/references/dimensions.md` numbers its dimensions 1, 4,
// 5-9, 11, 12, 14 and carries a `## Retired dimensions` section listing 2, 3,
// 10 and 13 with a reason each, stating outright that the numbers are NOT
// reused — because a reader meeting dimension 11 in an old report must still
// be able to look it up. Three of that tree's fourteen findings were those
// gaps, permanently, on a correct file — and the obvious remedy, renumbering,
// is the one action the document forbids.
//
// Suppressing it silently would be the other failure, so the numbers are
// REPORTED: a justified gap has to be distinguishable from an unchecked one.
TEST(DocIntegrity, Ants4641RetiredNumbersAccountForTheirOwnGap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);

    // The real file's shape: the retired numbers are LIST ITEMS under a
    // Retired heading, which is a far narrower signal than sweeping the
    // section's prose for integers — that prose says "2026-08-12" and
    // "question 2" and would poison a looser rule.
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# Dimensions\n"
                          "\n"
                          "### 1. Accuracy\n"
                          "### 4. Never run\n"
                          "### 5. Flakiness\n"
                          "\n"
                          "## Retired dimensions\n"
                          "\n"
                          "Retired 2026-08-12. **The numbers are not reused.**\n"
                          "\n"
                          "- **2. Assertion quality.** Diagnosability, not validity.\n"
                          "- **3. Coverage gaps.** A different question entirely.\n"));
    // Same gap, no accounting — must still be a finding, or the rule has
    // simply turned the check off.
    ASSERT_TRUE(writeFile(root + "/docs/b.md",
                          "# Dimensions\n"
                          "\n"
                          "### 1. Accuracy\n"
                          "### 4. Never run\n"
                          "### 5. Flakiness\n"));

    DocIntegrity::Suppressed sup;
    const auto fs = DocIntegrity::check(root, {"docs/a.md"}, {}, nullptr, &sup);
    EXPECT_EQ(countKind(fs, Kind::HeadingSequence), 0)
        << "ANTS-4641: the document names 2 and 3 as retired, so the gap is "
           "accounted for — and renumbering to close it is the one action the "
           "document forbids";
    EXPECT_EQ(sup.headingNumbers.value(QStringLiteral("docs/a.md")),
              (QList<int>{2, 3}))
        << "ANTS-4641: the suppression is reported, so a justified gap is "
           "distinguishable from an unchecked one";

    DocIntegrity::Suppressed sup2;
    const auto fs2 = DocIntegrity::check(root, {"docs/b.md"}, {}, nullptr, &sup2);
    EXPECT_EQ(countKind(fs2, Kind::HeadingSequence), 1)
        << "ANTS-4641: an unaccounted gap is still a finding";
    EXPECT_TRUE(sup2.headingNumbers.isEmpty())
        << "ANTS-4641: …and nothing was suppressed for it";
}

// ANTS-4642 — a link dragged along by a verbatim quotation.
//
// A dated review record quotes two standards word for word, and those
// standards link to their siblings. The links were correct in `standards/` and
// cannot resolve from the record's `docs/` — but rewriting them would falsify
// the quotation, which is the whole point of the record. Every remedy either
// breaks the quotation or leaves the finding standing.
//
// The quotation WRAPS, which is what makes a line-scoped rule useless here:
// in the real file `*"Release tagging is\n[releases.md](releases.md) §4."*`
// opens on one line and closes on the next.
TEST(DocIntegrity, Ants4642LinkInsideAQuotationIsNotABrokenLink) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/rec.md",
                          "# Record\n"
                          "\n"
                          "The standard states *\"Push them explicitly rather "
                          "than relying on a\n"
                          "bulk push\"*, then hands off: *\"Release tagging is\n"
                          "[releases.md](releases.md) \xC2\xA7 4.\"*\n"
                          "\n"
                          "This record's own link is [gone](nowhere.md).\n"));

    DocIntegrity::Suppressed sup;
    const auto fs = DocIntegrity::check(root, {"docs/rec.md"}, {}, nullptr, &sup);
    EXPECT_FALSE(hasMention(fs, Kind::BrokenLink, QStringLiteral("releases.md")))
        << "ANTS-4642: the link is inside a verbatim quotation of another "
           "document — rewriting it would falsify the quotation, so there is "
           "nothing to fix at this end";
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, QStringLiteral("nowhere.md")))
        << "ANTS-4642: the record's OWN broken link is still a finding — the "
           "rule must not turn the check off";
    EXPECT_EQ(sup.quotedLinks, 1)
        << "ANTS-4642: the suppression is counted, not silent";
}

// ANTS-6276 — a stray closing mark `”` opens no quotation. Any of the three
// marks used to toggle, so the stray `”` opened a span the next `“` closed,
// and a link of this document's own between them went unchecked as "quoted".
// doc_citations never paired it that way; both now share one finder.
TEST(DocIntegrity, Ants6276StrayClosingCurlyQuoteOpensNoQuotation) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# T\n"
                          "\n"
                          "\xE2\x80\x9CShort\xE2\x80\x9D and a stray \xE2\x80\x9D "
                          "then [gone](missing.md) sits in prose long enough "
                          "\xE2\x80\x9Chere\xE2\x80\x9D.\n"));

    DocIntegrity::Suppressed sup;
    const auto fs = DocIntegrity::check(root, {"docs/a.md"}, {}, nullptr, &sup);
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, QStringLiteral("missing.md")))
        << render(fs);
    EXPECT_EQ(sup.quotedLinks, 0);
}

// ANTS-4643 — a `~/`-prefixed link target.
//
// Eight findings on one tree were `[SKILL.md](~/.claude/skills/…/SKILL.md)`
// inside scaffolding templates. The file exists at that absolute path; the
// checker resolved `~/…` relative to the document and said it was missing,
// which sends a session looking for a file that is present.
//
// The decision: `~/` names a location OUTSIDE the project, exactly as a
// leading `/` does, and this resolver's contract is relative targets under the
// root. So it is skipped like any absolute target — no finding, no probe, and
// no message that could be wrong.
TEST(DocIntegrity, Ants4643TildeTargetIsOutOfScopeNotMissing) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/a.md",
                          "# T\n"
                          "\n"
                          "Read [SKILL.md](~/.claude/skills/app-workflow/SKILL.md).\n"
                          "Absolute already skips: [x](/etc/hosts).\n"
                          "Relative still checked: [gone](nope.md).\n"));

    const auto fs = DocIntegrity::check(root, {"docs/a.md"});
    EXPECT_FALSE(hasMention(fs, Kind::BrokenLink, QStringLiteral("~/")))
        << "ANTS-4643: a `~/` target is out of the project, like a leading "
           "slash — reporting it MISSING sends a session hunting a file that "
           "is there";
    EXPECT_EQ(countKind(fs, Kind::BrokenLink), 1)
        << "ANTS-4643: exactly the genuinely relative miss survives";
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, QStringLiteral("nope.md")))
        << "ANTS-4643: …and it is the relative one";
}

// ---- ANTS-5295 — list_count ------------------------------------------------
//
// Requested by the claude_config session: the lean workflow forbids counts that
// go stale, and nothing caught "Four of these:" over five bullets. Every quiet
// case below is a false positive the calibration run (2026-10-21) found in a
// real document on this machine, so each one guards a rule in
// detectOverCountedLists.

namespace {
QList<Finding> listCountRun(const QString &body) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        ADD_FAILURE() << "no temporary directory";
        return {};
    }
    const QString root = canon(tmp);
    if (!writeFile(root + "/docs/l.md", body))
        ADD_FAILURE() << "the fixture was not written";
    QList<Finding> out;
    for (const Finding &f : DocIntegrity::check(root, {"docs/l.md"}))
        if (f.kind == Kind::ListCount) out << f;
    return out;
}
}  // namespace

// The lead-in opens with its number; the list grew past it.
TEST(DocIntegrity, Ants5295LongerListIsReported) {
    const auto fs = listCountRun("# T\n\n"
                                 "Three things to get right:\n\n"
                                 "- one\n- two\n- three\n- four\n");
    ASSERT_EQ(fs.size(), 1) << render(fs);
    EXPECT_EQ(fs.first().line, 3) << "reported at the lead-in";
    EXPECT_TRUE(fs.first().message.contains(QStringLiteral("counts 3"))) << render(fs);
    EXPECT_TRUE(fs.first().message.contains(QStringLiteral("4 items"))) << render(fs);
}

// The two closing shapes: "<N> of these:" and "<determiner> <N>:".
TEST(DocIntegrity, Ants5295ClosingNumberIsReported) {
    EXPECT_EQ(listCountRun("Pick four of these:\n\n- a\n- b\n- c\n- d\n- e\n").size(), 1);
    EXPECT_EQ(listCountRun("Then do these three:\n\n1. a\n2. b\n3. c\n4. d\n").size(), 1);
}

// The number sits on the first line of a wrapped lead-in.
TEST(DocIntegrity, Ants5295WrappedLeadInIsRead) {
    const auto fs = listCountRun("Two smaller defects in the\nsame data:\n\n"
                                 "- a\n- b\n- c\n");
    ASSERT_EQ(fs.size(), 1) << render(fs);
    EXPECT_EQ(fs.first().line, 2) << "reported at the line holding the colon";
}

// Siblings only: nested items, continuation lines, fenced bodies and blank
// lines between items do not change the count.
TEST(DocIntegrity, Ants5295CountsSiblingsOnly) {
    EXPECT_TRUE(listCountRun("Two options:\n\n"
                             "- **A.** first\n  continued here\n"
                             "  - nested one\n  - nested two\n\n"
                             "  ```\n  - fenced, not an item\n  ```\n\n"
                             "- **B.** second\nlazy continuation\n")
                    .isEmpty());
    // A paragraph after a blank ends the list; the next list is not this one's.
    EXPECT_TRUE(listCountRun("Two options:\n\n- a\n- b\n\nProse.\n\n- c\n").isEmpty());
    // A change of marker kind starts a new list.
    EXPECT_TRUE(listCountRun("Two options:\n\n- a\n- b\n1. c\n").isEmpty());
}

TEST(DocIntegrity, Ants5295QuietCases) {
    const auto quiet = [](const char *body) {
        const auto fs = listCountRun(QString::fromUtf8(body));
        return fs.isEmpty() ? std::string() : render(fs);
    };
    // A list SHORTER than its count is grouping ("Path A", "Paths B and C").
    EXPECT_EQ(quiet("Three paths:\n\n- Path A\n- Paths B and C\n"), "");
    // An exact count.
    EXPECT_EQ(quiet("Two options:\n\n- a\n- b\n"), "");
    // A label, not a count.
    EXPECT_EQ(quiet("Phase 2:\n\n- a\n- b\n- c\n"), "");
    // A qualifier makes the number a bound, not a count.
    EXPECT_EQ(quiet("Do at least two of these:\n\n- a\n- b\n- c\n"), "");
    // The number counts something mid-sentence, not the list.
    EXPECT_EQ(quiet("Each repair cost three edits:\n\n- a\n- b\n- c\n- d\n"), "");
    // Two numbers: which one counts the list is a guess.
    EXPECT_EQ(quiet("Two of the three cases:\n\n- a\n- b\n- c\n- d\n"), "");
    // The number is in an earlier sentence.
    EXPECT_EQ(quiet("All four lanes ran. New ones:\n\n- a\n- b\n- c\n- d\n- e\n"), "");
    // Over ten words: the number counts the sentence's subject.
    EXPECT_EQ(quiet("Two mechanisms already exist and are the shape to build on:\n\n"
                    "- a\n- b\n- c\n"), "");
    // "plus" announces an item the number leaves out.
    EXPECT_EQ(quiet("The four standards plus the roadmap:\n\n"
                    "- a\n- b\n- c\n- d\n- e\n"), "");
    // A lead-in inside a fence is an example.
    EXPECT_EQ(quiet("```\nTwo options:\n\n- a\n- b\n- c\n```\n"), "");
    // A colon with no list beneath it.
    EXPECT_EQ(quiet("Two options:\n\nProse follows.\n"), "");
}

// ---- ANTS-5402 — table_columns ---------------------------------------------
//
// Requested by the claude_config session (their CFG-0024): a table row whose
// cell count differs from its header renders with a cell lost or spilled. Cells
// are counted as GitHub counts them, so a `|` inside a code span splits too.

namespace {
QList<Finding> tableRun(const QString &body) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        ADD_FAILURE() << "no temporary directory";
        return {};
    }
    const QString root = canon(tmp);
    if (!writeFile(root + "/docs/t.md", body))
        ADD_FAILURE() << "the fixture was not written";
    QList<Finding> out;
    for (const Finding &f : DocIntegrity::check(root, {"docs/t.md"}))
        if (f.kind == Kind::TableColumns) out << f;
    return out;
}
}  // namespace

TEST(DocIntegrity, Ants5402RowWithAnExtraCellIsReported) {
    const auto fs = tableRun("# T\n\n"
                             "| Flag | Meaning |\n"
                             "|------|---------|\n"
                             "| `-a` | all |\n"
                             "| `a|b` | either |\n"
                             "| `-q` | quiet |\n");
    ASSERT_EQ(fs.size(), 1) << render(fs);
    EXPECT_EQ(fs.first().line, 6) << "a pipe in a code span splits the cell on GitHub";
    EXPECT_TRUE(fs.first().message.contains(QStringLiteral("3 cells"))) << render(fs);
    EXPECT_TRUE(fs.first().message.contains(QStringLiteral("header has 2"))) << render(fs);
}

TEST(DocIntegrity, Ants5402ShortRowAndBadDelimiterAreReported) {
    const auto shortRow = tableRun("| a | b | c |\n|---|---|---|\n| 1 | 2 |\n");
    ASSERT_EQ(shortRow.size(), 1) << render(shortRow);
    EXPECT_EQ(shortRow.first().line, 3);
    // A delimiter row that disagrees with its header makes GitHub drop the
    // table to plain text.
    const auto delim = tableRun("| a | b | c |\n|---|---|\n| 1 | 2 | 3 |\n");
    ASSERT_EQ(delim.size(), 1) << render(delim);
    EXPECT_EQ(delim.first().line, 2);
}

// ANTS-7112 — GitHub escapes only \| in a row, so a \\| is a backslash and
// an escaped pipe: one cell, as MarkdownScan::tableCells reads it.
TEST(DocIntegrity, Ants7112DoubleBackslashPipeDoesNotSplit) {
    EXPECT_TRUE(tableRun("| a | b |\n|---|---|\n| x \\\\| y | z |\n").isEmpty());
    const auto fs = tableRun("| a | b |\n|---|---|\n| x \\\\| y |\n");
    ASSERT_EQ(fs.size(), 1) << render(fs);
    EXPECT_TRUE(fs.first().message.contains(QStringLiteral("1 cell"))) << render(fs);
}

TEST(DocIntegrity, Ants5402QuietCases) {
    // An escaped pipe stays in its cell.
    EXPECT_TRUE(tableRun("| a | b |\n|---|---|\n| x \\| y | z |\n").isEmpty());
    // Outer pipes are optional.
    EXPECT_TRUE(tableRun("a | b\n--- | :---:\n1 | 2\n").isEmpty());
    // A fenced example is not a table.
    EXPECT_TRUE(tableRun("```\n| a | b |\n|---|---|\n| 1 | 2 | 3 |\n```\n").isEmpty());
    EXPECT_TRUE(tableRun("```\n| a | b | c |\n|---|---|\n```\n").isEmpty());
    // A blank line ends the table; a later pipe line is not its row.
    EXPECT_TRUE(tableRun("| a | b |\n|---|---|\n| 1 | 2 |\n\nx | y | z\n").isEmpty());
    // Pipes with no delimiter row beneath are not a table.
    EXPECT_TRUE(tableRun("a | b | c\nplain text\n").isEmpty());
}

// ANTS-7812 — an empty link target is a broken link: a README badge
// [![x](img)]() (whose outer link the [text](target) pattern never reached)
// and a plain [text](). A link to a real anchor in the same document is clean.
TEST(DocIntegrity, Ants7812EmptyLinkTargetIsBroken) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/t.md",
                          "# T\n"
                          "\n"
                          "[![Status](https://img.shields.io/badge/status-stable-green)]()\n"
                          "see [here]( ) and [there](#t)\n"
                          "[![ok](https://img.shields.io/x)](#t) and `[![c](i)]()` in code\n"
                          "a [gone](gone.md) then [empty]() on one line\n"));
    QStringList got;
    for (const Finding &f : DocIntegrity::check(root, {"docs/t.md"}))
        if (f.kind == Kind::BrokenLink) got << QStringLiteral("%1 %2").arg(f.line).arg(f.message);
    ASSERT_EQ(got.size(), 4) << got.join(QLatin1String(" | ")).toStdString();
    EXPECT_TRUE(got.at(0).startsWith(QStringLiteral("3 link target is empty")));
    EXPECT_TRUE(got.at(1).startsWith(QStringLiteral("4 link target is empty")));
    // Column order within a line: the missing file, then the empty target.
    EXPECT_TRUE(got.at(2).startsWith(QStringLiteral("6 link target `gone.md`")))
        << got.join(QLatin1String(" | ")).toStdString();
    EXPECT_TRUE(got.at(3).startsWith(QStringLiteral("6 link target is empty")));
}

// ANTS-7172 — a table row is a block of its own, as doc_citations has it: a
// quotation never pairs one row's mark with the next row's. The prose control
// shows the same two marks do make a quotation when they share a paragraph.
TEST(DocIntegrity, Ants7172QuotationDoesNotCrossTableRows) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(writeFile(root + "/docs/table.md",
                          "# T\n"
                          "\n"
                          "| a | \"opens here and runs on past the cell |\n"
                          "| b | [gone](missing.md) and closes\" |\n"));
    ASSERT_TRUE(writeFile(root + "/docs/prose.md",
                          "# T\n"
                          "\n"
                          "\"opens here and runs on past the line\n"
                          "[gone](missing.md) and closes\" here.\n"));

    DocIntegrity::Suppressed sup;
    const auto fs = DocIntegrity::check(root, {"docs/table.md"}, {}, nullptr, &sup);
    EXPECT_TRUE(hasMention(fs, Kind::BrokenLink, QStringLiteral("missing.md")))
        << "a link between two table rows' quote marks was taken as quoted: "
        << render(fs);
    EXPECT_EQ(sup.quotedLinks, 0);

    DocIntegrity::Suppressed proseSup;
    DocIntegrity::check(root, {"docs/prose.md"}, {}, nullptr, &proseSup);
    EXPECT_EQ(proseSup.quotedLinks, 1)
        << "control: in one paragraph the marks do pair, or the test proves nothing";
}
