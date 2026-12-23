// ANTS-3533 — feature-conformance test for the changelog_query MCP tool.
// Behavioural on the pure ChangelogQuery::parse parser (the net-new logic);
// source-scrape for the handler registration + allowlist wiring.

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"
#include "changelogquery.h"
#include "changeloglog.h"
#include "claudeintegration.h"
#include "mcpprojection.h"
#include "mcpspill.h"
#include "paginationengine.h"
#include "remotecontrol.h"
#include "roadmapstore.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QScopeGuard>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include <string>

ANTS_TEST_SCOPE();

using ChangelogQuery::Entry;
using ChangelogQuery::ParseResult;

namespace {

const QString kPrefix = QStringLiteral("ANTS");

// Find the first entry whose text contains `needle`.
const Entry *findEntry(const ParseResult &r, const char *needle) {
    for (const Entry &e : r.entries)
        if (e.text.contains(QLatin1String(needle))) return &e;
    return nullptr;
}

// Find the first entry whose ids hold `id`.
const Entry *findEntryWithId(const ParseResult &r, const char *id) {
    for (const Entry &e : r.entries)
        if (e.ids.contains(QLatin1String(id))) return &e;
    return nullptr;
}

}  // namespace

// ANTS-4404 — CommonMark fence rules, adopted from MarkdownScan. Each case
// feeds a line the OLD hand-rolled predicate read as a fence opener but
// CommonMark does not, and asserts the entry AFTER it still parses. Under the
// old rule the bogus fence never closed, so every remaining entry vanished.
//
// Behavioural, not a scrape: ChangelogQuery::parse is pure, so the swallowing
// is directly observable.
TEST(ChangelogQueryParse, Ants4404BacktickInInfoStringIsNotAFence) {
    // ```` ```json ```` is how a document quotes fence syntax. CommonMark
    // § 4.5 forbids a backtick in a BACKTICK fence's info string precisely so
    // this stays a paragraph. This is the exact shape that hid a quarter of
    // the roadmap in ANTS-4403.
    const QString md = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Before the trap.** (ANTS-4001)\n"
        "  ```` ```json ```` is how you quote a fence.\n\n"
        "- **After the trap.** (ANTS-4002)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    EXPECT_NE(findEntry(r, "After the trap"), nullptr)
        << "ANTS-4404: a multi-backtick inline span opened a fence that never "
        << "closed, so every entry after it was swallowed.";
}

TEST(ChangelogQueryParse, Ants4404TabIndentDoesNotOpenAFence) {
    // CommonMark's fence indent is space-only; a tab never opens one
    // (ANTS-3598). The old predicate skipped tabs as indent.
    const QString md = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Before the tab.** (ANTS-4003)\n"
        "\t```\n\n"
        "- **After the tab.** (ANTS-4004)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    EXPECT_NE(findEntry(r, "After the tab"), nullptr)
        << "ANTS-4404: a tab-indented ``` opened a fence. CommonMark's indent "
        << "is space-only.";
}

TEST(ChangelogQueryParse, Ants4404IndentPastThreeSpacesDoesNotOpenAFence) {
    // Four spaces is indented code, not a fence opener. The old predicate
    // accepted any indent.
    const QString md = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Before the indent.** (ANTS-4005)\n"
        "    ```\n\n"
        "- **After the indent.** (ANTS-4006)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    EXPECT_NE(findEntry(r, "After the indent"), nullptr)
        << "ANTS-4404: a 4-space-indented ``` opened a fence. The allowance "
        << "is three spaces.";
}

// A genuine fence must still work — the fix must not stop fences opening.
TEST(ChangelogQueryParse, Ants4404GenuineFenceStillHidesItsContents) {
    const QString md = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Has a code block.** (ANTS-4007)\n"
        "  ```\n"
        "  - **Not an entry, it is sample text.** (ANTS-9999)\n"
        "  ```\n\n"
        "- **After the block.** (ANTS-4008)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    EXPECT_EQ(findEntry(r, "Not an entry"), nullptr)
        << "ANTS-4404: a real fence must still hide its contents — the fix "
        << "must not stop fences opening at all.";
    EXPECT_NE(findEntry(r, "After the block"), nullptr)
        << "ANTS-4404: a real fence must still close.";
}

// ANTS-4987 — a closing fence carries no info string, so a ```json line inside
// an open block is sample text. The parser kept this rule locally until
// MarkdownScan::fenceCloses implemented it; this pins it across the switch.
TEST(ChangelogQueryParse, Ants4987InfoStringLineDoesNotCloseAFence) {
    const QString md = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Has a code block.** (ANTS-4011)\n"
        "  ```\n"
        "  ```json\n"
        "  - **Not an entry, it is sample text.** (ANTS-9998)\n"
        "  ```\n\n"
        "- **After the block.** (ANTS-4012)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    EXPECT_EQ(findEntry(r, "Not an entry"), nullptr)
        << "ANTS-4987: a ```json line closed the block, so its sample text "
        << "was parsed as an entry.";
    EXPECT_NE(findEntry(r, "After the block"), nullptr)
        << "ANTS-4987: the bare closer must still end the block.";
}

// INV-2 — headings, categories, bullets, dates parsed; version_index rollup.
TEST(ChangelogQueryParse, BasicStructureAndCounts) {
    // fromUtf8 so the em-dash bytes decode to U+2014 (a QStringLiteral
    // would mis-decode them to three Latin-1 chars).
    const QString md = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **New thing.** (ANTS-1000)\n"
        "  A layman line.\n\n"
        "### Fixed\n\n"
        "- **A fix.** (ANTS-1001)\n\n"
        "## [0.7.99] \xE2\x80\x94 2026-07-17\n\n"
        "### Fixed\n\n"
        "- **An older fix.** (ANTS-0999)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);

    ASSERT_EQ(r.versions.size(), 2);
    EXPECT_EQ(r.versions[0].version, QStringLiteral("Unreleased"));
    EXPECT_TRUE(r.versions[0].unreleased);
    EXPECT_EQ(r.versions[0].date, QString());
    EXPECT_EQ(r.versions[0].entry_count, 2);
    // canonical order: Added before Fixed; zero-count omitted.
    ASSERT_EQ(r.versions[0].categories.size(), 2);
    EXPECT_EQ(r.versions[0].categories[0].first, QStringLiteral("Added"));
    EXPECT_EQ(r.versions[0].categories[1].first, QStringLiteral("Fixed"));

    // Dated version: em-dash separator stripped, ISO date captured.
    EXPECT_EQ(r.versions[1].version, QStringLiteral("0.7.99"));
    EXPECT_FALSE(r.versions[1].unreleased);
    EXPECT_EQ(r.versions[1].date, QStringLiteral("2026-07-17"));

    ASSERT_EQ(r.entries.size(), 3);
    const Entry *added = findEntry(r, "New thing");
    ASSERT_NE(added, nullptr);
    EXPECT_EQ(added->category, QStringLiteral("Added"));
    EXPECT_EQ(added->version, QStringLiteral("Unreleased"));
    EXPECT_TRUE(added->body.contains(QLatin1String("A layman line")));
    ASSERT_EQ(added->ids.size(), 1);
    EXPECT_EQ(added->ids[0], QStringLiteral("ANTS-1000"));
}

// INV-3 — mixed parenthetical + unparenthesised non-id token: extract the
// real id only. This is the live CHANGELOG.md:6878 case.
TEST(ChangelogQueryParse, MixedParentheticalExcludesNonIds) {
    const QString md = QStringLiteral(
        "## [Unreleased]\n\n"
        "### Fixed\n\n"
        "- **UTF-8 C1 byte strip in filterControlChars (ANTS-1335,\n"
        "  lane-2 M2 deferral).** The rc/MCP byte filter did a thing.\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    ASSERT_EQ(r.entries.size(), 1);
    // Only ANTS-1335 — NOT UTF-8 / lane-2 / M2.
    ASSERT_EQ(r.entries[0].ids.size(), 1);
    EXPECT_EQ(r.entries[0].ids[0], QStringLiteral("ANTS-1335"));
}

// INV-2 / INV-3 — a heading with no separator or a hyphen, a tab-indented
// continuation, and one id cited twice.
TEST(ChangelogQueryParse, Inv2SeparatorsTabContinuationAndRepeatedIds) {
    const ParseResult r = ChangelogQuery::parse(QStringLiteral(
        "## [0.2.0] 2026-01-02\n\n### Added\n\n"
        "- **Bare heading.** (ANTS-1, ANTS-1)\n"
        "\tTab line.\n\n"
        "## [0.1.0] - 2026-01-01\n\n### Fixed\n\n"
        "- **Hyphen heading.** (ANTS-2)\n"), kPrefix);
    ASSERT_EQ(r.entries.size(), 2);
    EXPECT_EQ(r.entries[0].version, QStringLiteral("0.2.0"));
    EXPECT_EQ(r.entries[0].date, QStringLiteral("2026-01-02"));
    EXPECT_EQ(r.entries[0].body, QStringLiteral("Tab line."));
    EXPECT_EQ(r.entries[0].ids, QStringList{QStringLiteral("ANTS-1")});
    EXPECT_EQ(r.entries[1].date, QStringLiteral("2026-01-01"));
}

// INV-3 — a parenthesised id-shaped non-id (SHA-256) with prefix ≠ P → no id.
TEST(ChangelogQueryParse, ShaLikeTokensNotExtracted) {
    const QString md = QStringLiteral(
        "## [Unreleased]\n\n"
        "### Security\n\n"
        "- **Hash upgrade to SHA-256 (base-64) and UTF-16.** no real id here.\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    ASSERT_EQ(r.entries.size(), 1);
    EXPECT_TRUE(r.entries[0].ids.isEmpty());
}

// INV-3 — multiple + mid-bold id placements.
TEST(ChangelogQueryParse, MultipleAndMidBoldIds) {
    const QString md = QStringLiteral(
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Two ids here.** (ANTS-3375, ANTS-3493)\n\n"
        "- **Mid-bold id (ANTS-2169).** and more.\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    ASSERT_EQ(r.entries.size(), 2);
    ASSERT_EQ(r.entries[0].ids.size(), 2);
    EXPECT_EQ(r.entries[0].ids[0], QStringLiteral("ANTS-3375"));
    EXPECT_EQ(r.entries[0].ids[1], QStringLiteral("ANTS-3493"));
    ASSERT_EQ(r.entries[1].ids.size(), 1);
    EXPECT_EQ(r.entries[1].ids[0], QStringLiteral("ANTS-2169"));
}

// INV-2 — `unreleased` is driven by the version TOKEN, not the date text.
TEST(ChangelogQueryParse, UnreleasedFlagFromTokenNotDate) {
    const QString md = QString::fromUtf8(
        "## [0.7.100] \xE2\x80\x94 unreleased (Patron RC preview)\n\n"
        "### Added\n\n"
        "- **A thing.** (ANTS-3572)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    ASSERT_EQ(r.versions.size(), 1);
    EXPECT_EQ(r.versions[0].version, QStringLiteral("0.7.100"));
    EXPECT_FALSE(r.versions[0].unreleased);
    EXPECT_EQ(r.versions[0].date, QStringLiteral("unreleased (Patron RC preview)"));
}

// INV-2 — a fenced block suppresses structure; a column-0 `## [` inside an
// unterminated fence is a hard reset that starts a new version.
TEST(ChangelogQueryParse, FenceSuppressionAndHardReset) {
    const QString md = QString::fromUtf8(
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Has a code block.** (ANTS-2000)\n"
        "  ```\n"
        "  ## [9.9.9] not a version\n"
        "  - not a bullet\n"
        "  ```\n"
        "  trailing body.\n\n"
        "## [0.1.0] \xE2\x80\x94 2026-01-01\n\n"
        "### Fixed\n\n"
        "- **Real old fix.** (ANTS-0001)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    // The fenced fake heading/bullet must NOT create a version/entry.
    ASSERT_EQ(r.versions.size(), 2);
    EXPECT_EQ(r.versions[0].version, QStringLiteral("Unreleased"));
    EXPECT_EQ(r.versions[1].version, QStringLiteral("0.1.0"));
    ASSERT_EQ(r.entries.size(), 2);  // not 3 — the fenced "- not a bullet" is body
}

// §3 — non-canonical `### ` resets category; its bullet is skipped.
TEST(ChangelogQueryParse, NonCanonicalCategoryResets) {
    const QString md = QStringLiteral(
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Real added.** (ANTS-3000)\n\n"
        "### Notes\n\n"
        "- **Not a real entry.** (ANTS-3001)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    ASSERT_EQ(r.entries.size(), 1);
    EXPECT_EQ(r.entries[0].ids[0], QStringLiteral("ANTS-3000"));
}

// ANTS-7811 — a category word, whitespace and a dash, then a suffix
// (`### Fixed — cppcheck audit cycle`), files its bullets under that
// category, so version_index counts them. It is a flat block, not a topic: the
// heading makes no entry of its own. A word that only starts with a category,
// or a name that is no category, still resets. lint still reports each heading
// as unknown_category, because the format has no suffixed category.
TEST(ChangelogQueryParse, Ants7811SuffixedCategoryHeadingCountsItsBullets) {
    const QString md = QString::fromUtf8(
        "## [0.1.0] - 2026-04-13\n\n"
        "### Fixed \xE2\x80\x94 cppcheck audit cycle\n\n"
        "- **One.** (ANTS-3000)\n"
        "- **Two.** (ANTS-3001)\n\n"
        "### security - audit cycle\n\n"
        "- **Three.** (ANTS-3002)\n\n"
        "### Fixedness \xE2\x80\x94 not a category\n\n"
        "- **Skipped.** (ANTS-3003)\n\n"
        "### Editor launcher \xE2\x80\x94 CLI\n\n"
        "- **Skipped too.** (ANTS-3004)\n\n"
        "### Added \xE2\x80\x93 tools\n\n"
        "- **Four.** (ANTS-3005)\n\n"
        "### Fixed \xE2\x80\x94x\n\n"
        "- **No space after the dash: skipped.** (ANTS-3006)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    ASSERT_EQ(r.entries.size(), 4);
    EXPECT_EQ(r.entries[0].ids, QStringList{QStringLiteral("ANTS-3000")});
    EXPECT_EQ(r.entries[0].category, QStringLiteral("Fixed"));
    EXPECT_EQ(r.entries[1].category, QStringLiteral("Fixed"));
    EXPECT_EQ(r.entries[2].ids, QStringList{QStringLiteral("ANTS-3002")});
    EXPECT_EQ(r.entries[2].category, QStringLiteral("Security"));
    EXPECT_EQ(r.entries[3].ids, QStringList{QStringLiteral("ANTS-3005")});  // en dash
    EXPECT_EQ(r.entries[3].category, QStringLiteral("Added"));
    ASSERT_EQ(r.versions.size(), 1);
    EXPECT_EQ(r.versions[0].entry_count, 4);
    const QVector<QPair<QString, int>> want = {{QStringLiteral("Added"), 1},
                                               {QStringLiteral("Fixed"), 2},
                                               {QStringLiteral("Security"), 1}};
    EXPECT_EQ(r.versions[0].categories, want);
    // Fixedness, Editor launcher, and the heading with no space after its dash.
    EXPECT_EQ(r.versions[0].uncategorised_count, 3);

    int unknown = 0;
    for (const DocFinding::Finding &f : ChangelogQuery::lint(md, QStringLiteral("CHANGELOG.md")))
        unknown += f.kind == QLatin1String("unknown_category");
    EXPECT_EQ(unknown, 6);
}

// INV-10 (ANTS-5071) — a dated topic heading `### <date> <Category> — <headline>`
// sets the category named by the word after the date, so its bullets are
// entries. Before this, the whole heading text was read as the category and
// every bullet under a dated topic was dropped with ok:true.
TEST(ChangelogQueryParse, Inv10DatedTopicHeadingSetsItsCategory) {
    const QString md = QString::fromUtf8(
        "## [Unreleased]\n\n"
        "### 2026-09-13 Fixed \xE2\x80\x94 A topic\n\n"
        "- **Dated bullet.** (ANTS-5001)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    const Entry *bullet = findEntryWithId(r, "ANTS-5001");
    ASSERT_NE(bullet, nullptr)
        << "INV-10: a bullet under a dated topic heading must be an entry.";
    EXPECT_EQ(bullet->category, QStringLiteral("Fixed"));
    ASSERT_EQ(r.versions.size(), 1);
    ASSERT_EQ(r.versions[0].categories.size(), 1);
    EXPECT_EQ(r.versions[0].categories[0].first, QStringLiteral("Fixed"));
    // The bullet and the topic heading's own entry (INV-11).
    EXPECT_EQ(r.versions[0].categories[0].second, 2);
}

// INV-11 (ANTS-5145) — a dated topic heading that sets a category is an entry
// of its own: text is its headline and body its prose, so an id cited only
// there is indexed. Before this, such an id was reported missing.
TEST(ChangelogQueryParse, Inv11DatedTopicHeadingIsAnEntry) {
    const QString md = QString::fromUtf8(
        "## [Unreleased]\n\n"
        "### 2026-09-13 Fixed \xE2\x80\x94 Topic (ANTS-9001)\n\n"
        "Prose citing ANTS-9002.\n\n"
        "- **Bullet.** (ANTS-9003)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    ASSERT_EQ(r.entries.size(), 2)
        << "INV-11: the topic heading and the bullet under it are two entries.";
    EXPECT_EQ(r.entries[0].text, QStringLiteral("Topic (ANTS-9001)"));
    EXPECT_EQ(r.entries[0].category, QStringLiteral("Fixed"));
    EXPECT_EQ(r.entries[0].body, QStringLiteral("Prose citing ANTS-9002."));
    EXPECT_EQ(r.entries[0].ids,
              QStringList({QStringLiteral("ANTS-9001"), QStringLiteral("ANTS-9002")}));
    EXPECT_EQ(r.entries[1].ids, QStringList({QStringLiteral("ANTS-9003")}));
    ASSERT_EQ(r.versions.size(), 1);
    ASSERT_EQ(r.versions[0].categories.size(), 1);
    EXPECT_EQ(r.versions[0].categories[0].second, 2);
}

// INV-11 negatives — a heading whose date does not parse sets no category, so
// it makes no entry and its bullet is skipped; a heading with neither a
// headline nor prose makes no entry (§ 3), leaving only its bullet.
TEST(ChangelogQueryParse, Inv11BadDateOrEmptyTopicMakesNoEntry) {
    const QString badDate = QString::fromUtf8(
        "## [Unreleased]\n\n"
        "### 2026-13-45 Fixed \xE2\x80\x94 Topic (ANTS-9001)\n\n"
        "Prose citing ANTS-9002.\n\n"
        "- **Bullet.** (ANTS-9003)\n");
    EXPECT_TRUE(ChangelogQuery::parse(badDate, kPrefix).entries.isEmpty())
        << "INV-11: a dated heading with an unparseable date makes no entry.";

    const QString bare = QString::fromUtf8(
        "## [Unreleased]\n\n"
        "### 2026-09-13 Fixed\n\n"
        "- **Bullet.** (ANTS-9004)\n");
    const ParseResult r = ChangelogQuery::parse(bare, kPrefix);
    ASSERT_EQ(r.entries.size(), 1)
        << "INV-11: a heading with neither a headline nor prose makes no entry.";
    EXPECT_EQ(r.entries[0].ids, QStringList({QStringLiteral("ANTS-9004")}));
}

// INV-10 negatives — an unparseable date, or a word that is not a canonical
// category, resets the category. Each follows an `### Added` bullet, so a
// parser that left the previous category in place would yield extra entries.
TEST(ChangelogQueryParse, Inv10BadDateOrCategoryResets) {
    const QString md = QString::fromUtf8(
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **First added.** (ANTS-5002)\n\n"
        "### 2026-13-45 Fixed \xE2\x80\x94 A topic\n\n"
        "- **Under a bad date.** (ANTS-5003)\n\n"
        "### Added\n\n"
        "- **Second added.** (ANTS-5004)\n\n"
        "### 2026-09-13 Notes \xE2\x80\x94 A topic\n\n"
        "- **Under a non-category.** (ANTS-5005)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    EXPECT_EQ(findEntry(r, "Under a bad date"), nullptr);
    EXPECT_EQ(findEntry(r, "Under a non-category"), nullptr);
    ASSERT_EQ(r.entries.size(), 2);
    EXPECT_EQ(r.entries[0].ids[0], QStringLiteral("ANTS-5002"));
    EXPECT_EQ(r.entries[1].ids[0], QStringLiteral("ANTS-5004"));
}

// §3 degenerate — a bullet before any version heading is skipped; empty input.
TEST(ChangelogQueryParse, DegenerateInputs) {
    const ParseResult empty = ChangelogQuery::parse(QString(), kPrefix);
    EXPECT_TRUE(empty.entries.isEmpty());
    EXPECT_TRUE(empty.versions.isEmpty());

    const QString md = QStringLiteral(
        "# Changelog\n\n"
        "- **Orphan bullet before any version.** (ANTS-4000)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    EXPECT_TRUE(r.entries.isEmpty());
}

// ANTS-5146 (INV-8) — a present `id` or `ids` of the wrong JSON type refuses
// bad_args. It used to be read as absent, so the call fell through to the
// full unfiltered list: the ANTS-3541 failure.
TEST(ChangelogQueryHandler, Ants5146WrongTypeIdOrIdsRefuses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QFile f(tmp.path() + QStringLiteral("/CHANGELOG.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# Changelog\n\n## [Unreleased]\n\n### Added\n\n"
            "- **A thing.** (ANTS-1)\n");
    f.close();

    RemoteControl rc(nullptr);
    auto call = [&](const QString &key, const QJsonValue &value) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[key] = value;
        return rc.cmdChangelogQuery(req).object();
    };
    const QJsonObject cases[] = {
        call(QStringLiteral("ids"), 42),
        call(QStringLiteral("ids"), QJsonObject{}),
        call(QStringLiteral("id"), 7),
        call(QStringLiteral("id"), true),
    };
    for (const QJsonObject &resp : cases) {
        EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"));
    }
}

// ANTS-5147 (§ 2.4, INV-5) — an id lookup overrides pagination: every entry
// citing the id comes back whatever `offset` or `limit` says. It used to be
// paged like a list, so `offset:10` returned an empty page with found:true.
TEST(ChangelogQueryHandler, Ants5147IdLookupIgnoresPagination) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QFile f(tmp.path() + QStringLiteral("/CHANGELOG.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# Changelog\n\n## [Unreleased]\n\n### Added\n\n"
            "- **One.** (ANTS-7)\n\n- **Two.** (ANTS-7)\n\n"
            "## [0.1.0] - 2026-01-01\n\n### Fixed\n\n- **Three.** (ANTS-7)\n");
    f.close();

    RemoteControl rc(nullptr);
    auto call = [&](const QString &key, int value) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("id")] = QStringLiteral("ANTS-7");
        req[key] = value;
        return rc.cmdChangelogQuery(req).object();
    };
    const QJsonObject cases[] = {
        call(QStringLiteral("limit"), 1),
        call(QStringLiteral("offset"), 10),
    };
    for (const QJsonObject &resp : cases) {
        EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
        EXPECT_EQ(resp.value(QStringLiteral("entries")).toArray().size(), 3)
            << "an id lookup was paged";
        EXPECT_EQ(resp.value(QStringLiteral("total")).toInt(), 3);
        EXPECT_FALSE(resp.value(QStringLiteral("truncated")).toBool());
    }
}

// ANTS-5651 (§ 2.2, § 7 item 2) — an explicit `limit` caps the row count and
// the page is still cut to the soft cap, through the shared PaginationEngine.
// Before ANTS-5651 a `limit:500` page came back whole and offloaded.
TEST(ChangelogQueryHandler, Ants5651ExplicitLimitPageCutToSoftCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QFile f(tmp.path() + QStringLiteral("/CHANGELOG.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    QByteArray md = "# Changelog\n\n## [Unreleased]\n\n### Added\n\n";
    const QByteArray pad(150, 'x');
    for (int i = 0; i < 300; ++i)
        md += "- **Entry " + QByteArray::number(i) + " " + pad + ".**\n\n";
    f.write(md);
    f.close();

    // Offload is process-wide: put it back for the rest of the bundle.
    const auto restore = qScopeGuard(
        [on = mcp::offloadDefault(), threshold = mcp::offloadThresholdBytes(),
         head = mcp::offloadHeadBytes()] {
            mcp::setOffloadConfig(on, threshold, head);
        });
    mcp::setOffloadConfig(true, 16384, 2048);
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("limit")] = 500;
    const QJsonObject resp = rc.cmdChangelogQuery(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    const QJsonArray entries = resp.value(QStringLiteral("entries")).toArray();
    EXPECT_GE(entries.size(), 1);
    EXPECT_LT(entries.size(), 300);
    EXPECT_EQ(resp.value(QStringLiteral("count")).toInt(), entries.size());
    EXPECT_TRUE(resp.value(QStringLiteral("truncated")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("next_offset")).toInt(),
              resp.value(QStringLiteral("offset")).toInt() + entries.size());
    EXPECT_FALSE(resp.contains(QStringLiteral("downshifted")));
    EXPECT_LE(QJsonDocument(entries).toJson(QJsonDocument::Compact).size(),
              PaginationEngine::softCapBytes()
                  - PaginationEngine::kEnvelopeOverheadBytes);
}

// ---- Wiring source-scrape (INV-1 / INV-6 / INV-9) ----

TEST(ChangelogQueryWiring, RegisteredAndAllowlisted) {
    const std::string mw = ants_test::slurpMainWindow();
    ASSERT_FALSE(mw.empty());
    const std::string mwsq = ants_test::squashWhitespace(mw);
    // Registered verbatim-forward under CallerCwdContract::Required.
    EXPECT_NE(mwsq.find("registerToolProvider(\"changelog_query\""), std::string::npos);
    EXPECT_NE(mwsq.find("rcDelegate(rc, &RemoteControl::cmdChangelogQuery)"),
              std::string::npos);

    // Handler exists.
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    EXPECT_NE(rc.find("RemoteControl::cmdChangelogQuery"), std::string::npos);

    // The opt-in allowlists, asserted by CALLING the predicates rather than by
    // scraping a table body — a body scrape pins where the list lives instead
    // of what it says. `fields=` is no longer among them: ANTS-4524 made it
    // universal, so there is nothing here for this verb to opt into.
    EXPECT_TRUE(mcp::isDefaultCompactTool(QStringLiteral("changelog_query")));

    // A bad path here must not hide the checks below.
    const std::string proj = ants_test::slurpFile(SRC_MCPPROJECTION_CPP_PATH);
    EXPECT_FALSE(proj.empty());
    const std::string offloadBody =
        ants_test::slurpFunctionBody(proj, "isOffloadEligible");
    EXPECT_NE(offloadBody.find("changelog_query"), std::string::npos);

    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(ci.empty());
    const std::string etagBody =
        ants_test::slurpFunctionBody(ci, "ClaudeIntegration::isEtagSupportedTool");
    EXPECT_NE(etagBody.find("changelog_query"), std::string::npos);
    EXPECT_EQ(ClaudeIntegration::callerCwdContractFor(
                  QStringLiteral("changelog_query")),
              ClaudeIntegration::CallerCwdContract::Required);
}

// The category list is public (hoisted for the bad_category echo).
TEST(ChangelogQueryWiring, CanonicalCategoriesPublic) {
    const QStringList &cats = ChangelogLog::canonicalCategories();
    EXPECT_EQ(cats.size(), 6);
    EXPECT_EQ(cats.first(), QStringLiteral("Added"));
    EXPECT_TRUE(cats.contains(QStringLiteral("Security")));
}

// ANTS-4754 — the bad_mode refusal names the accepted modes and, before this,
// nothing else. A caller wanting one version's entries reaches for
// mode:"unreleased", reads a list that does not contain it, and concludes the
// verb cannot filter by version — when `version` has done exactly that since
// ANTS-3533. Measured: that reasoning produced a roadmap item proposing a filter
// the verb already had, so the missing piece was the signpost, not the feature.
//
// Source-scraped: the refusal is built in the handler, which needs a live
// RemoteControl.
TEST(ChangelogQueryParse, Ants4754BadModeNamesTheVersionArgument) {
    expect_reset();
    const std::string src = ants_test::slurpRemoteControl();
    ASSERT_FALSE(src.empty());
    expect(src.find("narrowing to ONE version block is the `version` argument")
               != std::string::npos,
           "4754/hint-names-the-argument", QString());
    // It must sit on THIS verb's bad_mode branch — a hint on some other refusal
    // would not reach the caller who guessed a mode. Anchored on the message
    // text rather than on `kModes`, which several verbs declare: the scrape
    // concatenates every RemoteControl TU, so a shared token finds the wrong one.
    const std::size_t branch = src.find("changelog_query: unknown mode");
    expect(branch != std::string::npos, "4754/bad_mode-branch-present", QString());
    if (branch != std::string::npos) {
        const std::size_t hint = src.find("env[QStringLiteral(\"hint\")]", branch);
        expect(hint != std::string::npos && hint - branch < 800,
               "4754/hint-on-the-bad_mode-branch", QString());
    }
    // And it must name a value that actually works, not a shape.
    expect(src.find("version:\\\"Unreleased\\\"") != std::string::npos,
           "4754/hint-gives-a-usable-value", QString());
    ASSERT_EQ(0, expect_finish());
}

// ---- ANTS-5543: the read-only format check --------------------------------

namespace {

// Every shape the check files, once each, beside every shape it must leave
// alone: preamble prose, a continuation line, a released section's one Theme
// line, a dated topic's prose body, and a note in a section with no category.
// The HTML comment, the fenced block and the link reference definition sit
// inside FLAT category blocks, where each would be prose_in_category if its
// exemption were lost — placed anywhere else, their exemptions go untested.
const char kLintFixture[] =
    "# Changelog\n"
    "\n"
    "Intro prose in the preamble is fine.\n"
    "\n"
    "## [Unreleased]\n"
    "\n"
    "Stray prose before any category.\n"
    "- A bullet under no category.\n"
    "\n"
    "### Fixed\n"
    "\n"
    "- **A fix.** (ANTS-1)\n"
    "  continuation line.\n"
    "<!-- a comment inside a category block -->\n"
    "Flush-left stray prose.\n"
    "\n"
    "### Added\n"
    "\n"
    "- **An addition.**\n"
    "\n"
    "### Miscellany\n"
    "\n"
    "- **Something.**\n"
    "\n"
    "## [1.0.0] - 2026-01-01\n"
    "\n"
    "**Theme:** one line is allowed.\n"
    "- An old bullet under no category.\n"
    "\n"
    "### 2026-01-01 Added — A dated topic\n"
    "\n"
    "Prose under a dated topic is its body.\n"
    "\n"
    "\n"
    "## [0.1.0] - 2025-01-01\n"
    "\n"
    "(Nothing shipped here: a note in a section with no category.)\n"
    "\n"
    "## [0.0.1] - 2024-01-01\n"
    "\n"
    "### Added\n"
    "\n"
    "- **First.**\n"
    "\n"
    "```\n"
    "fenced text inside a category block\n"
    "```\n"
    "\n"
    "[1.0.0]: https://example.invalid/1.0.0\n";

int lineOf(const QString &needle) {
    return QString::fromUtf8(kLintFixture).split(QLatin1Char('\n')).indexOf(needle) + 1;
}

QStringList lintShape(const QList<DocFinding::Finding> &fs) {
    QStringList out;
    for (const DocFinding::Finding &f : fs)
        out << QStringLiteral("%1:%2").arg(f.line).arg(f.kind);
    return out;
}

}  // namespace

TEST(ChangelogQueryLint, Ants5543EachShapeIsOneFinding) {
    const auto fs = ChangelogQuery::lint(QString::fromUtf8(kLintFixture),
                                         QStringLiteral("CHANGELOG.md"));
    const QStringList want = {
        QStringLiteral("%1:prose_before_category").arg(lineOf(QStringLiteral("Stray prose before any category."))),
        QStringLiteral("%1:bullet_outside_category").arg(lineOf(QStringLiteral("- A bullet under no category."))),
        QStringLiteral("%1:prose_in_category").arg(lineOf(QStringLiteral("Flush-left stray prose."))),
        QStringLiteral("%1:category_out_of_order").arg(lineOf(QStringLiteral("### Added"))),
        QStringLiteral("%1:unknown_category").arg(lineOf(QStringLiteral("### Miscellany"))),
        QStringLiteral("%1:bullet_outside_category").arg(lineOf(QStringLiteral("- An old bullet under no category."))),
    };
    EXPECT_EQ(want, lintShape(fs)) << lintShape(fs).join(QLatin1Char(' ')).toStdString();
    for (const DocFinding::Finding &f : fs) {
        EXPECT_EQ(QStringLiteral("changelog_query"), f.verb);
        EXPECT_EQ(QStringLiteral("CHANGELOG.md"), f.file);
        EXPECT_FALSE(f.autoFixable);
        EXPECT_FALSE(f.message.isEmpty());
        // ANTS-7811 — the verb's kinds filter knows every kind lint emits.
        EXPECT_TRUE(ChangelogQuery::lintKinds().contains(f.kind)) << f.kind.toStdString();
    }
}

TEST(ChangelogQueryLint, Ants5543VersionNarrowsBothWays) {
    const QString md = QString::fromUtf8(kLintFixture);
    const auto unreleased = ChangelogQuery::lint(md, QStringLiteral("CHANGELOG.md"),
                                                 QStringLiteral("unreleased"));
    const auto old = ChangelogQuery::lint(md, QStringLiteral("CHANGELOG.md"),
                                          QStringLiteral("1.0.0"));
    EXPECT_EQ(5, unreleased.size()) << lintShape(unreleased).join(QLatin1Char(' ')).toStdString();
    ASSERT_EQ(1, old.size()) << lintShape(old).join(QLatin1Char(' ')).toStdString();
    EXPECT_EQ(lineOf(QStringLiteral("- An old bullet under no category.")), old.at(0).line);
}

// The verb mode: read-only, and `findings` is a top-level array whether or not
// anything was found — `ants-mcpd --call --exit-code` keys on that key, and a
// clean file must be a present empty list, not an absent one.
TEST(ChangelogQueryHandler, Ants5543LintModeIsReadOnly) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/CHANGELOG.md");
    const QByteArray bytes(kLintFixture);
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(bytes);
    }
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdChangelogQuery(QJsonObject{
        {QStringLiteral("caller_cwd"), tmp.path()},
        {QStringLiteral("mode"), QStringLiteral("lint")}}).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << r.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(6, r.value(QStringLiteral("findings")).toArray().size());
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::ReadOnly));
        EXPECT_EQ(bytes, f.readAll()) << "lint must never write";
    }

    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("# Changelog\n\n## [Unreleased]\n\n### Added\n\n- **A thing.**\n");
    }
    const QJsonObject clean = rc.cmdChangelogQuery(QJsonObject{
        {QStringLiteral("caller_cwd"), tmp.path()},
        {QStringLiteral("mode"), QStringLiteral("lint")}}).object();
    ASSERT_TRUE(clean.value(QStringLiteral("findings")).isArray())
        << "a clean file still carries findings:[]";
    EXPECT_TRUE(clean.value(QStringLiteral("findings")).toArray().isEmpty());
}

// ANTS-7306 — release lint's `since` takes a release tag as well as a date.
// The tag names a version section, whose date starts the window. A tag with
// no section refuses, as an unparseable date does.
TEST(ChangelogQueryHandler, Ants7306ReleaseSinceAcceptsATag) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/CHANGELOG.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Changelog\n\n## [Unreleased]\n\n## [1.2.0] - 2026-03-04\n\n"
                "### Added\n\n- **A thing.**\n");
    }
    RemoteControl rc(nullptr);
    const auto lint = [&](const char *since) {
        return rc.cmdChangelogQuery(QJsonObject{
            {QStringLiteral("caller_cwd"), tmp.path()},
            {QStringLiteral("mode"), QStringLiteral("lint")},
            {QStringLiteral("release"), true},
            {QStringLiteral("since"), QString::fromLatin1(since)}}).object();
    };
    for (const char *tag : {"v1.2.0", "1.2.0", "2026-03-04"}) {
        const QJsonObject r = lint(tag);
        EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool())
            << tag << ": " << r.value(QStringLiteral("error")).toString().toStdString();
    }
    const QJsonObject missing = lint("v9.9.9");
    EXPECT_EQ(QStringLiteral("bad_args"), missing.value(QStringLiteral("code")).toString());
    EXPECT_TRUE(missing.value(QStringLiteral("error")).toString().contains(QStringLiteral("9.9.9")))
        << missing.value(QStringLiteral("error")).toString().toStdString();
}

// ANTS-7811 — lint's `kinds` keeps only the findings of the kinds it
// names; `counts` still covers the whole run, so a caller sees what it left
// out. A kind lint never emits, or a non-array, refuses bad_args: a typo must
// not read as a clean pass.
TEST(ChangelogQueryHandler, Ants7811LintKindsFilter) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/CHANGELOG.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kLintFixture);
    }
    RemoteControl rc(nullptr);
    const auto lint = [&](const QJsonValue &kinds) {
        QJsonObject req{{QStringLiteral("caller_cwd"), tmp.path()},
                        {QStringLiteral("mode"), QStringLiteral("lint")}};
        if (!kinds.isUndefined()) req[QStringLiteral("kinds")] = kinds;
        return rc.cmdChangelogQuery(req).object();
    };
    const QJsonObject all = lint(QJsonValue(QJsonValue::Undefined));
    const QJsonObject some = lint(QJsonArray{QStringLiteral("unknown_category"),
                                             QStringLiteral("category_out_of_order")});
    ASSERT_TRUE(some.value(QStringLiteral("ok")).toBool())
        << some.value(QStringLiteral("error")).toString().toStdString();
    QStringList kinds;
    for (const QJsonValue &f : some.value(QStringLiteral("findings")).toArray())
        kinds << f.toObject().value(QStringLiteral("kind")).toString();
    kinds.sort();
    EXPECT_EQ(kinds, (QStringList{QStringLiteral("category_out_of_order"),
                                  QStringLiteral("unknown_category")}));
    EXPECT_EQ(6, all.value(QStringLiteral("findings")).toArray().size());
    EXPECT_EQ(all.value(QStringLiteral("counts")), some.value(QStringLiteral("counts")));
    // Null and an empty array are no filter.
    EXPECT_EQ(6, lint(QJsonValue(QJsonValue::Null)).value(QStringLiteral("findings")).toArray().size());
    EXPECT_EQ(6, lint(QJsonArray{}).value(QStringLiteral("findings")).toArray().size());

    // A release kind is a kind lint emits, so it filters to nothing here.
    const QJsonObject rel = lint(QJsonArray{QStringLiteral("shipped_not_cited")});
    EXPECT_TRUE(rel.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(rel.value(QStringLiteral("findings")).toArray().isEmpty());

    const QJsonObject typo = lint(QJsonArray{QStringLiteral("unknown_categry")});
    EXPECT_EQ(QStringLiteral("bad_args"), typo.value(QStringLiteral("code")).toString());
    EXPECT_TRUE(typo.value(QStringLiteral("error")).toString().contains(QStringLiteral("unknown_categry")))
        << typo.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(QStringLiteral("bad_args"),
              lint(QStringLiteral("unknown_category")).value(QStringLiteral("code")).toString());
}

// ANTS-7811 — version_index names how many bullets it filed under no
// category, and leaves the key out of a version that has none.
TEST(ChangelogQueryHandler, Ants7811VersionIndexReportsUncategorised) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/CHANGELOG.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Changelog\n\n## [1.0.0] - 2026-01-01\n\n### Added\n\n- **A.**\n\n"
                "### Notes\n\n- **B.**\n\n## [0.9.0] - 2025-01-01\n\n### Added\n\n- **C.**\n");
    }
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdChangelogQuery(QJsonObject{
        {QStringLiteral("caller_cwd"), tmp.path()},
        {QStringLiteral("mode"), QStringLiteral("version_index")}}).object();
    const QJsonArray vs = r.value(QStringLiteral("versions")).toArray();
    ASSERT_EQ(2, vs.size()) << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(1, vs.at(0).toObject().value(QStringLiteral("entry_count")).toInt());
    EXPECT_EQ(1, vs.at(0).toObject().value(QStringLiteral("uncategorised_count")).toInt());
    EXPECT_FALSE(vs.at(1).toObject().contains(QStringLiteral("uncategorised_count")));
}

// ANTS-6637 — a CHANGELOG.md that exists but cannot be read refuses, rather
// than linting as an empty file: the push gate keys on findings:[].
TEST(ChangelogQueryHandler, Ants6637UnreadableFileRefusesLint) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/CHANGELOG.md");
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kLintFixture);
    }
    ASSERT_TRUE(QFile::setPermissions(path, QFileDevice::Permissions()));
    {
        QFile probe(path);
        if (probe.open(QIODevice::ReadOnly)) {
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            GTEST_SKIP() << "a mode-000 file is still readable here (running as root?)";
        }
    }
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdChangelogQuery(QJsonObject{
        {QStringLiteral("caller_cwd"), tmp.path()},
        {QStringLiteral("mode"), QStringLiteral("lint")}}).object();
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
              QStringLiteral("changelog_read_failed"))
        << QJsonDocument(r).toJson().toStdString();
}

// ANTS-6989 — the other modes refuse the same way: an unreadable file never
// reads as one with no entries.
TEST(ChangelogQueryHandler, Ants6989UnreadableFileRefusesEveryMode) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.path() + QStringLiteral("/CHANGELOG.md");
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kLintFixture);
    }
    ASSERT_TRUE(QFile::setPermissions(path, QFileDevice::Permissions()));
    {
        QFile probe(path);
        if (probe.open(QIODevice::ReadOnly)) {
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            GTEST_SKIP() << "a mode-000 file is still readable here (running as root?)";
        }
    }
    for (const char *mode : {"entries", "version_index", "headline_only"}) {
        RemoteControl rc(nullptr);
        const QJsonObject r = rc.cmdChangelogQuery(QJsonObject{
            {QStringLiteral("caller_cwd"), tmp.path()},
            {QStringLiteral("mode"), QString::fromLatin1(mode)}}).object();
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool())
            << mode << ": " << QJsonDocument(r).toJson().toStdString();
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                  QStringLiteral("changelog_read_failed"))
            << mode << ": " << QJsonDocument(r).toJson().toStdString();
    }
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

// ANTS-5507 — the release checks. Pure: the store's and git's answers arrive
// as ReleaseFacts, so each kind is driven by one fact.
namespace {

const char kReleaseFixture[] =
    "# Changelog\n"
    "\n"
    "## [Unreleased]\n"
    "\n"
    "### Added\n"
    "\n"
    "- **Shipped and cited.** (ANTS-1)\n"
    "- **Still planned.** (ANTS-2)\n"
    "- **Not in the roadmap.** (ANTS-9)\n"
    "  wrapped onto a second line that cites ANTS-4.\n"
    "\n"
    "## [1.0.0] - 2026-01-01\n"
    "\n"
    "### Fixed\n"
    "\n"
    "- **Old work.** (ANTS-3)\n"
    "\n"
    "An example outside any bullet:\n"
    "```\n"
    "- (ANTS-5) inside a fence is not a citation\n"
    "```\n";

ChangelogQuery::ReleaseFacts releaseFacts() {
    ChangelogQuery::ReleaseFacts f;
    f.statusById = {{QStringLiteral("ANTS-1"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-2"), QStringLiteral("planned")},
                    {QStringLiteral("ANTS-3"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-4"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-5"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-6"), QStringLiteral("shipped")}};
    f.shippedSince = {QStringLiteral("ANTS-1"), QStringLiteral("ANTS-4"),
                      QStringLiteral("ANTS-5"), QStringLiteral("ANTS-6")};
    f.decided   = {QStringLiteral("ANTS-6")};
    f.latestTag = QStringLiteral("1.1.0");
    return f;
}

int releaseLineOf(const QString &needle) {
    return QString::fromUtf8(kReleaseFixture).split(QLatin1Char('\n')).indexOf(needle) + 1;
}

}  // namespace

TEST(ChangelogQueryLint, Ants5507ReleaseChecksEachKind) {
    const auto fs = ChangelogQuery::releaseLint(
        QString::fromUtf8(kReleaseFixture), QStringLiteral("ANTS"),
        QStringLiteral("CHANGELOG.md"), QString(), releaseFacts());
    const QStringList want = {
        QStringLiteral("%1:cited_not_shipped").arg(releaseLineOf(QStringLiteral("- **Still planned.** (ANTS-2)"))),
        QStringLiteral("%1:cited_not_shipped").arg(releaseLineOf(QStringLiteral("- **Not in the roadmap.** (ANTS-9)"))),
        // ANTS-5 only in a fence: uncited. ANTS-4 on a continuation line is
        // cited (ANTS-6282). ANTS-6 carries a recorded decision; ANTS-1 is cited.
        QStringLiteral("0:shipped_not_cited"),
        QStringLiteral("%1:tag_without_section").arg(releaseLineOf(QStringLiteral("## [Unreleased]"))),
    };
    EXPECT_EQ(want, lintShape(fs)) << lintShape(fs).join(QLatin1Char(' ')).toStdString();
    EXPECT_TRUE(fs.at(2).message.startsWith(QStringLiteral("ANTS-5 ")));
    EXPECT_TRUE(fs.at(1).message.contains(QStringLiteral("not in the roadmap")));
    for (const DocFinding::Finding &f : fs)  // ANTS-7811 — and every release kind
        EXPECT_TRUE(ChangelogQuery::lintKinds().contains(f.kind)) << f.kind.toStdString();
}

// ANTS-6284 — the store renderer wraps a body at about 70 columns, so the
// decision can break across lines with the next line indented.
TEST(ChangelogQueryLint, Ants6284DecisionWrappedAcrossLinesIsRecorded) {
    EXPECT_TRUE(ChangelogQuery::recordsNoEntryDecision(QStringLiteral(
        "Release note (chore): no CHANGELOG entry.")));
    EXPECT_TRUE(ChangelogQuery::recordsNoEntryDecision(QStringLiteral(
        "text. Release note (chore): no CHANGELOG\n  entry, internal only.")));
    EXPECT_TRUE(ChangelogQuery::recordsNoEntryDecision(QStringLiteral(
        "text. Release\n  note (chore): no\n  CHANGELOG entry.")));
    EXPECT_FALSE(ChangelogQuery::recordsNoEntryDecision(QStringLiteral(
        "No CHANGELOG entry: this item is the release itself.")))
        << "the decision is the Release note (…) form, not the phrase alone";
}

TEST(ChangelogQueryLint, Ants5507VersionPicksTheCitedSectionAndATaggedSectionIsClean) {
    ChangelogQuery::ReleaseFacts f = releaseFacts();
    f.statusById.insert(QStringLiteral("ANTS-3"), QStringLiteral("in-progress"));
    f.shippedSince.clear();
    f.latestTag = QStringLiteral("1.0.0");
    const auto fs = ChangelogQuery::releaseLint(
        QString::fromUtf8(kReleaseFixture), QStringLiteral("ANTS"),
        QStringLiteral("CHANGELOG.md"), QStringLiteral("1.0.0"), f);
    ASSERT_EQ(1, fs.size()) << lintShape(fs).join(QLatin1Char(' ')).toStdString();
    EXPECT_EQ(QStringLiteral("cited_not_shipped"), fs.at(0).kind);
    EXPECT_EQ(releaseLineOf(QStringLiteral("- **Old work.** (ANTS-3)")), fs.at(0).line);
}

// ANTS-7874 — a named window checks every section dated inside it, not only
// [Unreleased].
TEST(ChangelogQueryLint, Ants7874SinceWidensTheCitedCheck) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n## [1.2.0] - 2026-03-04\n\n"
        "### Added\n\n- **In the window.** (ANTS-3)\n\n## [1.1.0] - 2026-01-02\n\n"
        "### Added\n\n- **Before it.** (ANTS-4)\n");
    ChangelogQuery::ReleaseFacts f;
    f.statusById.insert(QStringLiteral("ANTS-3"), QStringLiteral("in-progress"));
    f.statusById.insert(QStringLiteral("ANTS-4"), QStringLiteral("in-progress"));
    const auto run = [&](const QString &version) {
        return ChangelogQuery::releaseLint(md, QStringLiteral("ANTS"),
            QStringLiteral("CHANGELOG.md"), version, f);
    };
    EXPECT_EQ(0, run(QString()).size()) << "no window: [Unreleased] only";
    f.citedSince = QDate(2026, 3, 4);
    const auto fs = run(QString());
    ASSERT_EQ(1, fs.size()) << lintShape(fs).join(QLatin1Char(' ')).toStdString();
    EXPECT_TRUE(fs.at(0).message.startsWith(QStringLiteral("ANTS-3 ")));
    EXPECT_EQ(0, run(QStringLiteral("Unreleased")).size()) << "a named version wins";
}

// ANTS-6831 — an id straight after "part of" names the open epic a bullet
// belongs to, not a claim that it shipped (cut-release 0f). A plain citation
// of the same id elsewhere in the section is still a claim.
TEST(ChangelogQueryLint, Ants6831PartOfIdIsNotAShippingClaim) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Added\n\n"
        "- **Piece one.** (part of ANTS-7)\n"
        "- **Piece two.** (Part Of `ANTS-7`)\n"
        "- **Piece three.** (part of [ANTS-7](ROADMAP.md))\n"
        "- **Piece four.** (ANTS-1, part of ANTS-8)\n"
        "- **Epic itself.** (ANTS-8)\n"
        "- **Both on one line.** Ships ANTS-9 (part of ANTS-9)\n");
    ChangelogQuery::ReleaseFacts f;
    f.statusById = {{QStringLiteral("ANTS-1"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-7"), QStringLiteral("in-progress")},
                    {QStringLiteral("ANTS-8"), QStringLiteral("in-progress")},
                    {QStringLiteral("ANTS-9"), QStringLiteral("in-progress")}};
    const auto fs = ChangelogQuery::releaseLint(md, QStringLiteral("ANTS"),
        QStringLiteral("CHANGELOG.md"), QString(), f);
    const QStringList lines = md.split(QLatin1Char('\n'));
    const int epicLine = lines.indexOf(QStringLiteral("- **Epic itself.** (ANTS-8)")) + 1;
    const int bothLine = lines.indexOf(
        QStringLiteral("- **Both on one line.** Ships ANTS-9 (part of ANTS-9)")) + 1;
    QStringList got;
    for (const auto &x : fs)
        if (x.kind == QLatin1String("cited_not_shipped"))
            got << QStringLiteral("%1:%2").arg(x.line).arg(x.message.section(QLatin1Char(' '), 0, 0));
    const QStringList want = {QStringLiteral("%1:ANTS-8").arg(epicLine),
                              QStringLiteral("%1:ANTS-9").arg(bothLine)};
    EXPECT_EQ(want, got) << got.join(QLatin1Char(' ')).toStdString();
}

// ANTS-6624 — a fence left open in one section ends at the next `## [`, as
// parse() reads it, so a later section's citation still counts.
TEST(ChangelogQueryLint, Ants6624UnterminatedFenceEndsAtTheNextSection) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Added\n\n"
        "- **New work.** (ANTS-1)\n\n"
        "## [1.0.0] - 2026-01-01\n\n### Fixed\n\n"
        "- **Old work.** (ANTS-2)\n\n"
        "```\nan example never closed\n\n"
        "## [0.9.0] - 2025-12-01\n\n### Fixed\n\n"
        "- **Older work.** (ANTS-3)\n");
    ChangelogQuery::ReleaseFacts f;
    f.statusById = {{QStringLiteral("ANTS-1"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-2"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-3"), QStringLiteral("shipped")}};
    f.shippedSince = {QStringLiteral("ANTS-1"), QStringLiteral("ANTS-3")};
    const auto fs = ChangelogQuery::releaseLint(md, QStringLiteral("ANTS"),
        QStringLiteral("CHANGELOG.md"), QString(), f);
    EXPECT_TRUE(fs.isEmpty()) << lintShape(fs).join(QLatin1Char(' ')).toStdString();
}

// ANTS-6933 — parse() files a dated topic's flush-left prose as its entry's
// body, so the release check counts the ids there too. Prose after a bullet
// still ends that bullet and cites nothing, as parse() reads it.
TEST(ChangelogQueryLint, Ants6933DatedTopicProseCites) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n"
        "### 2026-11-25 Added — A new feature\n\n"
        "Prose that ships ANTS-1.\n\n"
        "More prose that names ANTS-2.\n\n"
        "- **A bullet.** (ANTS-3)\n"
        "Stray prose after the bullet names ANTS-4.\n\n"
        "### Fixed\n\n"
        "Prose in a flat category names ANTS-5.\n");
    ChangelogQuery::ReleaseFacts f;
    f.statusById = {{QStringLiteral("ANTS-1"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-2"), QStringLiteral("planned")},
                    {QStringLiteral("ANTS-3"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-4"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-5"), QStringLiteral("shipped")}};
    f.shippedSince = {QStringLiteral("ANTS-1"), QStringLiteral("ANTS-3"),
                      QStringLiteral("ANTS-4"), QStringLiteral("ANTS-5")};
    const auto fs = ChangelogQuery::releaseLint(md, QStringLiteral("ANTS"),
        QStringLiteral("CHANGELOG.md"), QString(), f);
    const int proseLine = md.split(QLatin1Char('\n')).indexOf(
        QStringLiteral("More prose that names ANTS-2.")) + 1;
    QStringList got;
    for (const auto &x : fs)
        got << QStringLiteral("%1:%2:%3").arg(x.line).arg(
                   x.kind, x.message.section(QLatin1Char(' '), 0, 0));
    const QStringList want = {QStringLiteral("%1:cited_not_shipped:ANTS-2").arg(proseLine),
                              QStringLiteral("0:shipped_not_cited:ANTS-4"),
                              QStringLiteral("0:shipped_not_cited:ANTS-5")};
    EXPECT_EQ(want, got) << got.join(QLatin1Char(' ')).toStdString();

    // Entries mode reads the same ids: the topic carries ANTS-1 and ANTS-2.
    const auto parsed = ChangelogQuery::parse(md, QStringLiteral("ANTS"));
    ASSERT_FALSE(parsed.entries.isEmpty());
    EXPECT_TRUE(parsed.entries.first().ids.contains(QStringLiteral("ANTS-1")));
    EXPECT_TRUE(parsed.entries.first().ids.contains(QStringLiteral("ANTS-2")));
}

// ANTS-7104 — parse() ends an entry at a bare ### line and keeps an open
// entry's fenced lines as its body, so the release check reads both the same.
TEST(ChangelogQueryLint, Ants7104BareHeadingAndFencedBodyReadAsEntriesMode) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n"
        "### 2026-11-25 Added — A topic\n\n"
        "Prose that ships ANTS-1.\n"
        "###\n"
        "Prose after a bare heading names ANTS-2.\n\n"
        "### Fixed\n\n"
        "- **A bullet.** (ANTS-3)\n\n"
        "  ```\n"
        "  an example that names ANTS-4\n"
        "  ```\n");
    ChangelogQuery::ReleaseFacts f;
    f.statusById = {{QStringLiteral("ANTS-1"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-2"), QStringLiteral("planned")},
                    {QStringLiteral("ANTS-3"), QStringLiteral("shipped")},
                    {QStringLiteral("ANTS-4"), QStringLiteral("shipped")}};
    f.shippedSince = {QStringLiteral("ANTS-1"), QStringLiteral("ANTS-3"),
                      QStringLiteral("ANTS-4")};
    const auto fs = ChangelogQuery::releaseLint(md, QStringLiteral("ANTS"),
        QStringLiteral("CHANGELOG.md"), QString(), f);
    EXPECT_TRUE(fs.isEmpty()) << lintShape(fs).join(QLatin1Char(' ')).toStdString();

    // Entries mode: no entry carries ANTS-2, and the bullet carries ANTS-4.
    QStringList ids;
    for (const auto &e : ChangelogQuery::parse(md, QStringLiteral("ANTS")).entries)
        ids << e.ids;
    EXPECT_FALSE(ids.contains(QStringLiteral("ANTS-2")));
    EXPECT_TRUE(ids.contains(QStringLiteral("ANTS-4")));
}

// ANTS-6649 row 1335 — a deregistered project has no roadmap (ANTS-5366
// § 2.3), so the release checks skip it as unregistered rather than checking
// the CHANGELOG against the items deregistering deleted.
TEST(ChangelogQueryHandler, Ants6649DeregisteredProjectSkipsReleaseChecks) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString root = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(QDir().mkpath(root));
    {
        QFile f(root + QStringLiteral("/CHANGELOG.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kReleaseFixture);
    }
    {
        ASSERT_TRUE(QDir().mkpath(QFileInfo(RoadmapStore::defaultPath()).path()));
        RoadmapStore store(RoadmapStore::defaultPath());
        QString err;
        ASSERT_TRUE(store.open(&err)) << err.toStdString();
        const auto pk = store.registerProject(QFileInfo(root).canonicalFilePath(),
                                              QStringLiteral("proj"),
                                              QStringLiteral("proj"), &err);
        ASSERT_TRUE(pk) << err.toStdString();
        RoadmapStore::DeregisterCounts counts;
        ASSERT_TRUE(store.deregisterProject(*pk, QStringLiteral("2026-06-01T00:00:00Z"),
                                            &counts, &err)) << err.toStdString();
    }
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdChangelogQuery(QJsonObject{
        {QStringLiteral("caller_cwd"), root},
        {QStringLiteral("mode"), QStringLiteral("lint")},
        {QStringLiteral("release"), true}}).object();
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << r.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(r.contains(QStringLiteral("release")))
        << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(r.value(QStringLiteral("release_skipped")).toString(),
              QStringLiteral("this project is not registered in the roadmap store"));
}

// A malformed window refuses before the store is touched.
TEST(ChangelogQueryHandler, Ants5507ReleaseSinceMustBeADate) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    {
        QFile f(tmp.path() + QStringLiteral("/CHANGELOG.md"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kReleaseFixture);
    }
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdChangelogQuery(QJsonObject{
        {QStringLiteral("caller_cwd"), tmp.path()},
        {QStringLiteral("mode"), QStringLiteral("lint")},
        {QStringLiteral("release"), true},
        {QStringLiteral("since"), QStringLiteral("last week")}}).object();
    EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(QStringLiteral("bad_args"), r.value(QStringLiteral("code")).toString());
}

// ANTS-6588 — the reader files a heading's bullets as the writer does: a
// category name in any case is its canonical category (ANTS-6145 made the
// writer fold case), and an entry bullet is `-`, `*` or `+` at column 0.
TEST(ChangelogQueryParse, Ants6588ReaderMatchesTheWriter) {
    const QString md = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### fixed\n\n"
        "- **Lower-case heading.** (ANTS-7001)\n"
        "* **Star bullet.** (ANTS-7002)\n\n"
        "### 2026-11-25 added — Dated topic in lower case\n\n"
        "- **Under the topic.** (ANTS-7003)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);

    const Entry *lower = findEntryWithId(r, "ANTS-7001");
    ASSERT_NE(lower, nullptr) << "a bullet under `### fixed` was dropped";
    EXPECT_EQ(lower->category, QStringLiteral("Fixed"));
    EXPECT_EQ(findEntry(r, "fixed"), nullptr)
        << "`### fixed` is a category heading, not a dated topic entry";

    const Entry *star = findEntryWithId(r, "ANTS-7002");
    ASSERT_NE(star, nullptr) << "a `* ` bullet at column 0 was not an entry";
    EXPECT_EQ(star->category, QStringLiteral("Fixed"));
    EXPECT_TRUE(star->text.startsWith(QLatin1String("**Star bullet.**")));

    const Entry *topic = findEntry(r, "Dated topic in lower case");
    ASSERT_NE(topic, nullptr) << "a dated topic with a lower-case category made no entry";
    EXPECT_EQ(topic->category, QStringLiteral("Added"));
    const Entry *under = findEntryWithId(r, "ANTS-7003");
    ASSERT_NE(under, nullptr);
    EXPECT_EQ(under->category, QStringLiteral("Added"));

    const auto fs = ChangelogQuery::lint(md, QStringLiteral("CHANGELOG.md"));
    EXPECT_TRUE(lintShape(fs).filter(QStringLiteral("unknown_category")).isEmpty())
        << lintShape(fs).join(QLatin1Char(' ')).toStdString();
}

// ANTS-6029 — a day closed with op:release dated:true is its own section.
TEST(ChangelogQueryParse, Ants6029DatedHeadingStartsASection) {
    const QString md = QStringLiteral(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "## 2026-12-01\n\n"
        "### Added\n\n"
        "- **Closed that day.** (ANTS-4001)\n");
    const ParseResult r = ChangelogQuery::parse(md, kPrefix);
    const Entry *e = findEntry(r, "Closed that day");
    ASSERT_NE(e, nullptr);
    EXPECT_FALSE(e->unreleased);
    EXPECT_EQ(e->version, QStringLiteral("2026-12-01"));
    EXPECT_EQ(e->date, QStringLiteral("2026-12-01"));
    const auto cited = ChangelogQuery::citationsByVersion(md, kPrefix);
    EXPECT_TRUE(cited.value(QStringLiteral("Unreleased")).isEmpty());
    EXPECT_EQ(cited.value(QStringLiteral("2026-12-01")),
              QStringList{QStringLiteral("ANTS-4001")});
}

// ANTS-5738 — did a claim ship by a release? The words may be in any order and
// form; the answer covers that release and the older ones, never a newer one.
const char *const kClaimFixture =
    "# Changelog\n\n"
    "## [Unreleased]\n\n### Added\n\n"
    "- **Tabs can be pinned to the left edge.** (ANTS-9)\n\n"
    "## [1.2.0] — 2026-12-01\n\n### Added\n\n"
    "- **A closed tab comes back with its last screen.** (ANTS-8)\n"
    "  Reopen it from the Tabs menu.\n"
    "  Up to ten are kept.\n\n"
    "## [1.1.0] — 2026-11-01\n\n### Fixed\n\n"
    "- **Images scroll with the text.** (ANTS-7)\n";

TEST(ChangelogQueryClaim, Ants5738MatchesByWordsAndQuotesTheLines) {
    const ParseResult r = ChangelogQuery::parse(QString::fromUtf8(kClaimFixture), kPrefix);
    const ChangelogQuery::ClaimResult c = ChangelogQuery::checkClaim(
        r, QStringLiteral("1.2.0"),
        QStringLiteral("Reopening the closed tabs from a menu"));
    EXPECT_EQ(c.words, (QStringList{QStringLiteral("reopening"), QStringLiteral("closed"),
                                    QStringLiteral("tabs"), QStringLiteral("menu")}));
    ASSERT_EQ(c.matches.size(), 1);
    EXPECT_EQ(c.matches.at(0).entry.ids, QStringList{QStringLiteral("ANTS-8")});
    EXPECT_TRUE(c.matches.at(0).missing.isEmpty());
    EXPECT_EQ(c.matches.at(0).lines,
              QStringList{QStringLiteral("Reopen it from the Tabs menu.")});
    // Three words of five is not near enough.
    EXPECT_TRUE(ChangelogQuery::checkClaim(r, QStringLiteral("1.2.0"),
                    QStringLiteral("closed tabs menu split panes")).matches.isEmpty());
}

TEST(ChangelogQueryClaim, Ants5738AReleaseHoldsItsOwnAndOlderSectionsOnly) {
    const ParseResult r = ChangelogQuery::parse(QString::fromUtf8(kClaimFixture), kPrefix);
    const auto count = [&r](const char *version, const char *claim) {
        return ChangelogQuery::checkClaim(r, QLatin1String(version),
                                          QLatin1String(claim)).matches.size();
    };
    EXPECT_EQ(count("1.1.0", "images scroll"), 1);
    EXPECT_EQ(count("1.2.0", "images scroll"), 1) << "shipped before, still there";
    EXPECT_EQ(count("1.1.0", "closed tab last screen"), 0) << "shipped later";
    EXPECT_EQ(count("", "tabs pinned"), 0) << "no version is the newest release";
    EXPECT_EQ(count("Unreleased", "tabs pinned"), 1);
}

TEST(ChangelogQueryHandler, Ants5738ClaimModeTakesATag) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QFile f(tmp.path() + QStringLiteral("/CHANGELOG.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(kClaimFixture);
    f.close();
    RemoteControl rc(nullptr);
    const auto claim = [&](const QString &query, const QString &version) {
        return rc.cmdChangelogQuery(QJsonObject{
            {QStringLiteral("caller_cwd"), tmp.path()},
            {QStringLiteral("mode"), QStringLiteral("claim")},
            {QStringLiteral("version"), version},
            {QStringLiteral("query"), query}}).object();
    };
    const QJsonObject yes = claim(QStringLiteral("images scroll quickly"),
                                  QStringLiteral("v1.2.0"));
    EXPECT_TRUE(yes.value(QStringLiteral("found")).toBool());
    EXPECT_EQ(yes.value(QStringLiteral("version")).toString(), QStringLiteral("1.2.0"));
    const QJsonObject match = yes.value(QStringLiteral("matches")).toArray().at(0).toObject();
    EXPECT_EQ(match.value(QStringLiteral("version")).toString(), QStringLiteral("1.1.0"));
    EXPECT_EQ(match.value(QStringLiteral("missing_words")).toArray(),
              QJsonArray{QStringLiteral("quickly")});

    const QJsonObject no = claim(QStringLiteral("split panes"), QStringLiteral("1.2.0"));
    EXPECT_TRUE(no.value(QStringLiteral("ok")).toBool()) << "no match is an answer";
    EXPECT_FALSE(no.value(QStringLiteral("found")).toBool());

    const QJsonObject empty = claim(QStringLiteral("the"), QStringLiteral("1.2.0"));
    EXPECT_EQ(empty.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_EQ(claim(QStringLiteral("images scroll"), QStringLiteral("v9.0.0"))
                  .value(QStringLiteral("code")).toString(), QStringLiteral("bad_version"));
}

// ANTS-8018 — an uncited shipped item is left out where an entry with no id
// describes it, and named in `described`. An entry citing another id, one from
// before the window, or a two-word headline does not count.
TEST(ChangelogQueryLint, Ants8018DescribedItemsAreNotUncited) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Added\n\n"
        "- **A closed tab comes back with its last screen.**\n"
        "- **Pictures scroll with the text.** (ANTS-1)\n\n"
        "## [1.0.0] - 2026-01-01\n\n### Fixed\n\n"
        "- **Search finds wrapped words again.**\n");
    ChangelogQuery::ReleaseFacts f;
    f.since = QDate(2026, 2, 1);
    f.statusById = {{QStringLiteral("ANTS-1"), QStringLiteral("shipped")}};
    for (const auto &[id, headline] : {
             std::pair("ANTS-2", "Closed tabs come back with their last screen"),
             std::pair("ANTS-3", "Pictures scroll with text"),
             std::pair("ANTS-4", "Search finds wrapped words"),
             std::pair("ANTS-5", "Closed tab")}) {
        f.shippedSince << QLatin1String(id);
        f.headlineById.insert(QLatin1String(id), QLatin1String(headline));
    }
    QStringList described;
    const auto fs = ChangelogQuery::releaseLint(md, kPrefix, QStringLiteral("CHANGELOG.md"),
                                                QString(), f, &described);
    EXPECT_EQ(described, QStringList{QStringLiteral("ANTS-2")});
    ASSERT_EQ(fs.size(), 3) << lintShape(fs).join(QLatin1Char(' ')).toStdString();

    // ANTS-8012 — the same three as one finding naming the ids.
    const auto folded = ChangelogQuery::foldReleaseIds(fs, kPrefix);
    ASSERT_EQ(folded.size(), 1);
    EXPECT_EQ(folded.at(0).kind, QStringLiteral("shipped_not_cited"));
    EXPECT_EQ(folded.at(0).message, QStringLiteral("3: ANTS-3, ANTS-4, ANTS-5"));
}

// ANTS-8012 — each id kind folds apart, and another kind keeps its row.
TEST(ChangelogQueryLint, Ants8012FoldKeepsKindsApart) {
    const auto fs = ChangelogQuery::releaseLint(
        QString::fromUtf8(kReleaseFixture), kPrefix, QStringLiteral("CHANGELOG.md"),
        QString(), releaseFacts());
    const auto folded = ChangelogQuery::foldReleaseIds(fs, kPrefix);
    ASSERT_EQ(folded.size(), 3) << lintShape(folded).join(QLatin1Char(' ')).toStdString();
    EXPECT_EQ(folded.at(0).message, QStringLiteral("2: ANTS-2, ANTS-9"));
    EXPECT_EQ(folded.at(1).message, QStringLiteral("1: ANTS-5"));
    EXPECT_EQ(folded.at(2).kind, QStringLiteral("tag_without_section"));
}
