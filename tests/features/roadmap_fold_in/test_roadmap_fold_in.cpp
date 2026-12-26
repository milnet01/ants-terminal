// Feature-conformance test for ANTS-1111 RoadmapFoldIn helpers +
// AuditEngine::templateRoadmapFoldInBlock. Extended in ANTS-1372 with
// counter-symlink-escape tests (ANTS-1342 sibling) and caller-cwd
// gate tests (R/G/S series, see docs/specs/ANTS-1372-caller-cwd-gate-mutating-mcp.md § 5).

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QElapsedTimer>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "auditengine.h"
#include "remotecontrolgate.h"
#include "roadmapfoldin.h"

namespace {

// Write `body` to `<dir>/<name>` and return absolute path.
QString writeFile(const QString &dir, const QString &name,
                  const QByteArray &body) {
    const QString p = QDir(dir).filePath(name);
    QFile f(p);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(body);
    return p;
}

QByteArray slurp(const QString &p) {
    QFile f(p);
    EXPECT_TRUE(f.open(QIODevice::ReadOnly));
    return f.readAll();
}

}  // namespace

// ---- INV-5: template emits the documented shape -----------------

TEST(RoadmapFoldIn, Inv5TemplateShape) {
    Finding f;
    f.checkId = "clazy-no-trivial-copyable-in-list";
    f.file = "src/foo.cpp";
    f.line = 42;
    f.message = "Some bug message that should become the theme.";
    QList<Finding> findings = {f};
    QList<int> ids = {1500};
    const QString out = AuditEngine::templateRoadmapFoldInBlock(
        findings, ids, "2026-05-13", "ANTS");
    EXPECT_TRUE(out.startsWith("### 🔍 Audit fold-in (2026-05-13)"));
    EXPECT_TRUE(out.contains("- 📋 [ANTS-1500]"));
    // ANTS-6337 — the id carries the project's own prefix.
    const QString demo = AuditEngine::templateRoadmapFoldInBlock(
        findings, {12}, "2026-05-13", "DEMO");
    EXPECT_TRUE(demo.contains("- 📋 [DEMO-0012]")) << demo.toStdString();
    EXPECT_FALSE(demo.contains("ANTS-"));
    EXPECT_TRUE(out.contains("Kind: fix."));
    EXPECT_TRUE(out.contains("Source: check-code-2026-05-13."));
    EXPECT_TRUE(out.contains("Lanes: foo."));
    EXPECT_TRUE(out.contains("`src/foo.cpp:42`"));
}

// INV-5b (ANTS-6982) — a line break in a message cannot start a line of
// its own.
TEST(RoadmapFoldIn, Inv5bTemplateKeepsMessageOnOneLine) {
    Finding f;
    f.checkId = "rule-x";
    f.file = "src/foo.cpp";
    f.line = 42;
    f.message = "First line\n- injected. Rest.";
    const QString out = AuditEngine::templateRoadmapFoldInBlock(
        {f}, {1501}, "2026-05-13", "ANTS");
    int bullets = 0;
    for (const QString &ln : out.split(QChar('\n')))
        if (ln.startsWith(QStringLiteral("- "))) ++bullets;
    EXPECT_EQ(bullets, 1) << out.toStdString();
    EXPECT_TRUE(out.contains("**First line - injected.**")) << out.toStdString();
}

// INV-5c (ANTS-7414) — a line break or backtick in a finding's path or rule
// cannot end its code span or start a line of its own.
TEST(RoadmapFoldIn, Inv5cTemplateKeepsPathAndRuleOnOneLine) {
    Finding f;
    f.checkId = "rule\n- injected";
    f.file = "src/a`b\n- injected.cpp";
    f.line = 7;
    f.message = "Message.";
    const QString out = AuditEngine::templateRoadmapFoldInBlock(
        {f}, {1502}, "2026-05-13", "ANTS");
    for (const QString &ln : out.split(QChar('\n')))
        EXPECT_FALSE(ln.startsWith(QStringLiteral("- injected"))) << out.toStdString();
    EXPECT_TRUE(out.contains("`src/a'b - injected.cpp:7`")) << out.toStdString();
    EXPECT_TRUE(out.contains("(rule `rule - injected`)")) << out.toStdString();
    EXPECT_EQ(RoadmapFoldIn::mdCodeSpanText(QStringLiteral("a`b\r\nc")),
              QStringLiteral("a'b  c"));
}

TEST(RoadmapFoldIn, TemplateEmptyOnSizeMismatch) {
    Finding f;
    QList<Finding> findings = {f, f};
    QList<int> ids = {1};  // wrong size
    EXPECT_TRUE(AuditEngine::templateRoadmapFoldInBlock(
        findings, ids, "2026-05-13", "ANTS").isEmpty());
    EXPECT_TRUE(AuditEngine::templateRoadmapFoldInBlock(
        {}, {}, "2026-05-13", "ANTS").isEmpty());
}

// ---- INV-6: allocateIds returns N consecutive ints --------------

TEST(RoadmapFoldIn, Inv6AllocateConsecutive) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".roadmap-counter", "100\n");

    auto a = RoadmapFoldIn::allocateIds(tmp.path(), 3);
    ASSERT_EQ(a.size(), 3);
    EXPECT_EQ(a[0], 101);
    EXPECT_EQ(a[1], 102);
    EXPECT_EQ(a[2], 103);

    // Counter file post-write contains the new value.
    EXPECT_EQ(slurp(QDir(tmp.path()).filePath(".roadmap-counter")).trimmed(),
              QByteArray("103"));

    // Second call continues from new value.
    auto b = RoadmapFoldIn::allocateIds(tmp.path(), 2);
    ASSERT_EQ(b.size(), 2);
    EXPECT_EQ(b[0], 104);
    EXPECT_EQ(b[1], 105);
}

TEST(RoadmapFoldIn, AllocateZeroOrNegativeReturnsEmpty) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".roadmap-counter", "1\n");
    EXPECT_TRUE(RoadmapFoldIn::allocateIds(tmp.path(), 0).isEmpty());
    EXPECT_TRUE(RoadmapFoldIn::allocateIds(tmp.path(), -1).isEmpty());
}

// ---- ANTS-3450: corpusHighWater + allocateIds floor ----------------

// Build a project whose highest allocated id lives in each of the three
// committed corpus files, above a deliberately-stale counter. Proves the
// scan reaches all three and that allocateIds floors past the stale counter
// so the untracked cache can never make the batch path reissue a live id.
TEST(RoadmapFoldIn, CorpusHighWaterAcrossSources) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("docs/roadmap")));

    // Live bullet (also the prefix-sniff source), a migrated CHANGELOG id,
    // and an archived id — the archive holds the true high-water (250).
    writeFile(root, "ROADMAP.md",
              "# Roadmap\n\n## To Do\n\n"
              "- [ANTS-0150] **Live item.**\n");
    writeFile(root, "CHANGELOG.md",
              "## [0.7.0] - 2026-07-01\n### Fixed\n- Shipped (ANTS-0200)\n");
    writeFile(root, "docs/roadmap/0.6.md",
              "## 0.6.0 — 2026-06\n- [ANTS-0250] **Archived item.**\n");
    writeFile(root, ".roadmap-counter", "100\n");  // stale-low

    // Sniffed prefix and explicit prefix agree; the max spans all sources.
    EXPECT_EQ(RoadmapFoldIn::corpusHighWater(root), 250);
    EXPECT_EQ(RoadmapFoldIn::corpusHighWater(root, QStringLiteral("ANTS")),
              250);
    // A prefix with no ids present → 0 (no false positives from other ids).
    EXPECT_EQ(RoadmapFoldIn::corpusHighWater(root, QStringLiteral("ZZZ")), 0);
    // Bad root → 0, no crash.
    EXPECT_EQ(RoadmapFoldIn::corpusHighWater(
                  QStringLiteral("/nonexistent/path/xyz")), 0);

    // allocateIds floors past the stale counter to corpus-max, so it never
    // reissues 101..103 (which collide with nothing here, but WOULD collide
    // with the archived 150/200/250 in a real project).
    auto ids = RoadmapFoldIn::allocateIds(root, 3);
    ASSERT_EQ(ids.size(), 3);
    EXPECT_EQ(ids[0], 251);
    EXPECT_EQ(ids[1], 252);
    EXPECT_EQ(ids[2], 253);
    EXPECT_EQ(slurp(QDir(root).filePath(".roadmap-counter")).trimmed(),
              QByteArray("253")) << "counter self-heals up to corpus+N";
}

// ANTS-4631 — the scan counts an id only where a line DECLARES one: a
// top-level list item outside a fenced block. A roadmap that documents its
// own id format writes id-shaped sample text in prose, in an indented
// example and inside a fence, and none of those is an allocated id.
//
// Measured on this project 2026-08-24: a deliberately-absurd `ANTS-9999` in
// ANTS-4629's body pinned file_ahead_of_store true against a store that was
// exactly in sync, and then the allocator — which floors to this value —
// issued 10000 for the very item filing the defect, burning ~5,370 ids.
//
// The three exclusions are one rule, not three: a declaration is a list
// item, so prose and indented continuation lines are out by position, and
// the fence mask removes the one case a bullet-shaped line is still an
// example. Anything MarkdownScan treats as a fence is excluded here too, so
// the two cannot diverge.
TEST(RoadmapFoldIn, CorpusHighWaterCountsOnlyDeclaringLines) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    writeFile(root, "ROADMAP.md",
              "# Roadmap\n\n## To Do\n\n"
              "- [ANTS-0150] **Live item.**\n"
              "  Prose naming ANTS-9999 as a sample id, exactly as a bullet\n"
              "  describing the id format does.\n"
              "\n"
              "    changelog_log {op:\"add\", id:\"ANTS-9998\",\n"
              "                   summary:\"**Bold** (ANTS-9998)\"}\n"
              "\n"
              // ANTS-4747 — a bullet one space past the cap: the marker is
              // there, so only the indent excludes it.
              "    - [ANTS-9996] **A bullet indented four spaces.**\n"
              "\n"
              "  ```\n"
              "  - [ANTS-9997] **A bullet quoted inside a fence.**\n"
              "  ```\n");
    writeFile(root, ".roadmap-counter", "100\n");

    // The sample ids are text; 150 is the only id this file declares.
    EXPECT_EQ(RoadmapFoldIn::corpusHighWater(root, QStringLiteral("ANTS")),
              150)
        << "a documented sample id must not raise the high water";

    // The allocator floors to the same value, so the next id is 151 — the
    // half that made the defect permanent rather than cosmetic.
    const auto ids = RoadmapFoldIn::allocateIds(root, 1);
    ASSERT_EQ(ids.size(), 1);
    EXPECT_EQ(ids[0], 151);
}

// ANTS-4747 — a sub-bullet in an item's body that names an id cites it. One
// that opens with an id, and any bullet outside an item's body, declares it:
// missing a real declaration would hand out an id twice.
TEST(RoadmapFoldIn, Ants4747NestedBulletCitesItsIds) {
    const auto high = [](const char *body) {
        return RoadmapFoldIn::maxDeclaredId(QString::fromUtf8(body), QStringLiteral("ANTS"));
    };
    EXPECT_EQ(high("- 📋 [ANTS-0150] **Item.**\n"
                   "  - a later id, such as ANTS-9999, would pin it\n"
                   "\n"
                   "  * See ANTS-9998.\n"), 150);
    EXPECT_EQ(high("- **Group.**\n  - 📋 [ANTS-0160] **Nested item.**\n"), 160);
    EXPECT_EQ(high("- [ ] Group\n  - [x] **ANTS-0161** Nested task.\n"), 161);
    EXPECT_EQ(high("- **What shipped** (ANTS-0170)\n- **Next** (ANTS-0171)\n"), 171);
    EXPECT_EQ(high("- Item.\n\n## Heading\n\n  - **Shipped** (ANTS-0180)\n"), 180);
    EXPECT_EQ(high("  - **Shipped** (ANTS-0181)\n  - **Shipped** (ANTS-0182)\n"), 182);
}

// ANTS-7265 — a fence opened in an item's body closes where that item ends,
// as the roadmap reader treats it (RoadmapIndex::bulletScopedFenceMask). Under
// the document-wide fence rule, one unclosed fence hid every later line, so a
// higher id filed after it was not counted and the floor dropped below it.
TEST(RoadmapFoldIn, Ants7265UnclosedFenceEndsWithItsItem) {
    const QString text = QStringLiteral(
        "# Roadmap\n\n## To Do\n\n"
        "- [ANTS-0150] **An item whose body opens a fence and never closes it.**\n"
        "  ```\n"
        "  sample text\n"
        "\n"
        "- [ANTS-0160] **A later item.**\n");
    EXPECT_EQ(RoadmapFoldIn::maxDeclaredId(text, QStringLiteral("ANTS")), 160)
        << "an item filed after another item's unclosed fence must still count";

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), "ROADMAP.md", text.toUtf8());
    writeFile(tmp.path(), ".roadmap-counter", "100\n");
    const auto ids = RoadmapFoldIn::allocateIds(tmp.path(), 1);
    ASSERT_EQ(ids.size(), 1);
    EXPECT_EQ(ids[0], 161) << "the allocator must not reissue ANTS-0160";
}

// ANTS-1618 — empty (or freshly-created) `.roadmap-counter` is a valid
// initial state. Pre-1618 the allocate failed with `id_counter_failed`
// and a misleading "stale .lock sibling" hint; post-1618 the engine
// auto-initialises and returns IDs starting at 1.
TEST(RoadmapFoldIn, Ants1618EmptyCounterAutoInitsToZero) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // No .roadmap-counter present — lockExclusive creates an empty
    // file; allocateIds should now treat empty == current=0.
    const auto ids = RoadmapFoldIn::allocateIds(tmp.path(), 3);
    ASSERT_EQ(ids.size(), 3);
    EXPECT_EQ(ids[0], 1);
    EXPECT_EQ(ids[1], 2);
    EXPECT_EQ(ids[2], 3);
    // And the file now holds the new high-water mark.
    EXPECT_EQ(slurp(QDir(tmp.path()).filePath(".roadmap-counter")).trimmed(),
              QByteArray("3"));
}

// ANTS-1618 — 0-byte (vs absent) counter: same auto-init behaviour.
TEST(RoadmapFoldIn, Ants1618ZeroByteCounterAutoInits) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".roadmap-counter", QByteArray());  // 0 bytes
    const auto ids = RoadmapFoldIn::allocateIds(tmp.path(), 2);
    ASSERT_EQ(ids.size(), 2);
    EXPECT_EQ(ids[0], 1);
    EXPECT_EQ(ids[1], 2);
}

// ANTS-1618 — corrupt content (non-integer) still fails, but
// inspectCounter() reports CounterState::Corrupt so the caller can
// emit a state-specific message instead of the legacy "stale .lock
// sibling" hint.
TEST(RoadmapFoldIn, Ants1618InspectReportsCorruptOnNonIntegerCounter) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".roadmap-counter", "not-a-number\n");
    EXPECT_TRUE(RoadmapFoldIn::allocateIds(tmp.path(), 1).isEmpty());
    const auto ins = RoadmapFoldIn::inspectCounter(tmp.path());
    EXPECT_EQ(ins.state, RoadmapFoldIn::CounterState::Corrupt);
    EXPECT_TRUE(ins.preview.contains(QStringLiteral("not-a-number")));
}

// ANTS-1618 — inspectCounter reports Ok with parsed value on a healthy
// counter (used by callers as a positive readiness check).
TEST(RoadmapFoldIn, Ants1618InspectReportsOkOnHealthyCounter) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".roadmap-counter", "42\n");
    const auto ins = RoadmapFoldIn::inspectCounter(tmp.path());
    EXPECT_EQ(ins.state, RoadmapFoldIn::CounterState::Ok);
    EXPECT_EQ(ins.value, 42);
}

// ANTS-1618 — inspectCounter reports EmptyOrAbsent when the file is
// absent or empty (both are valid initial states for allocateIds).
TEST(RoadmapFoldIn, Ants1618InspectReportsEmptyOnAbsentCounter) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const auto ins = RoadmapFoldIn::inspectCounter(tmp.path());
    EXPECT_EQ(ins.state, RoadmapFoldIn::CounterState::EmptyOrAbsent);
}

// ANTS-7026 — ids the floor leaves no room for are named as such, even with
// no counter file at all; with no `n` the counter's own state stands.
TEST(RoadmapFoldIn, Ants7026InspectNamesIdsPastIntMax) {
    ants_test::XdgGuard guard;   // the store floor must not read the real store
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString proj = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(QDir().mkpath(proj));
    writeFile(proj, "ROADMAP.md", "- \xF0\x9F\x93\x8B [DEMO-2147483647] **Last.**\n");
    writeFile(proj, ".roadmap-counter", "2147483647\n");
    EXPECT_TRUE(RoadmapFoldIn::allocateIds(proj, 1).isEmpty());
    EXPECT_EQ(RoadmapFoldIn::inspectCounter(proj, 1).state,
              RoadmapFoldIn::CounterState::IdsExhausted);
    EXPECT_NE(RoadmapFoldIn::inspectCounter(proj).state,
              RoadmapFoldIn::CounterState::IdsExhausted);
}

// ---- INV-8: insertBlock places block after named heading --------

TEST(RoadmapFoldIn, Inv8InsertAfterHeading) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    const QByteArray rm =
        "# Test ROADMAP\n"
        "\n"
        "## 0.7.88 — audit fold (target: 2026-05)\n"
        "\n"
        "### Existing subsection\n"
        "- existing bullet\n"
        "\n"
        "## 0.7.87 — shipped\n";
    writeFile(tmp.path(), "ROADMAP.md", rm);

    const QString block =
        "### 🔍 Audit fold-in (2026-05-13)\n"
        "\n"
        "- 📋 [ANTS-9999] **Test bullet.**\n";
    EXPECT_TRUE(RoadmapFoldIn::insertBlock(
        tmp.path(),
        QStringLiteral("## 0.7.88 — audit fold (target: 2026-05)"),
        block));

    const QByteArray after = slurp(QDir(tmp.path()).filePath("ROADMAP.md"));
    // Block must appear AFTER the target heading and BEFORE the next
    // section.
    const int hPos = after.indexOf("## 0.7.88 — audit fold");
    const int bPos = after.indexOf("### 🔍 Audit fold-in (2026-05-13)");
    const int nextPos = after.indexOf("## 0.7.87 — shipped");
    ASSERT_GT(hPos, -1);
    // Straight after the heading line, past one blank at most.
    const int below = after.indexOf('\n', hPos) + 1;
    EXPECT_TRUE(bPos == below || (bPos == below + 1 && after.at(below) == '\n'))
        << "the block is not on the line after the heading:\n"
        << after.toStdString();
    ASSERT_GT(bPos, hPos);
    ASSERT_GT(nextPos, bPos);
}

TEST(RoadmapFoldIn, Inv8InsertHeadingNotFoundReturnsFalse) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    const QByteArray rm = "# Test\n## existing\n";
    writeFile(tmp.path(), "ROADMAP.md", rm);

    const QByteArray before = slurp(QDir(tmp.path()).filePath("ROADMAP.md"));
    EXPECT_FALSE(RoadmapFoldIn::insertBlock(
        tmp.path(),
        QStringLiteral("## non-existent heading"),
        QStringLiteral("### foo\n")));
    const QByteArray after = slurp(QDir(tmp.path()).filePath("ROADMAP.md"));
    EXPECT_EQ(before, after);  // unchanged
}

TEST(RoadmapFoldIn, InsertBlockTrimsTrailingNewlineFromHeading) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    const QByteArray rm = "## 0.7.88 — t (target: 2026-05)\n";
    writeFile(tmp.path(), "ROADMAP.md", rm);

    EXPECT_TRUE(RoadmapFoldIn::insertBlock(
        tmp.path(),
        QStringLiteral("## 0.7.88 — t (target: 2026-05)\n"),  // trailing \n
        QStringLiteral("### foo\n")));
}

// ---- INV-8b: findActiveReleaseHeading picks § 3.5.4's active release ----

// ANTS-6353 — a dated fold-in block, a finished block with a stray open
// item, and a block holding only 💭 are all passed over; 0.10.0 ranks above
// 0.9.0 though it comes first in the file.
TEST(RoadmapFoldIn, Inv8bFindPicksLowestOpenRelease) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray rm =
        "# Roadmap\n"
        "\n"
        "## Review pass (target: 2026-05-21)\n"
        "\n"
        "- 📋 [ANTS-0001] **Fold-in item.**\n"
        "\n"
        "## 0.7.87 — MCP pack — released 2026-05-13\n"
        "\n"
        "- 📋 [ANTS-0002] **Stray open item.**\n"
        "\n"
        "## 0.7.88 — older pack — shipped 2026-05-20\n"
        "\n"
        "- 📋 [ANTS-0003] **Another stray.**\n"
        "\n"
        "## 0.8.0 — ideas only (target: 2026-08)\n"
        "\n"
        "- 💭 [ANTS-0004] **An idea.**\n"
        "\n"
        "## 0.10.0 — later (target: 2026-12)\n"
        "\n"
        "- 📋 [ANTS-0005] **Later work.**\n"
        "\n"
        "## 0.9.0 — next (target: 2026-10)\n"
        "\n"
        "### Theme\n"
        "\n"
        "- 📋 [ANTS-0006] **Next work.**\n";
    writeFile(tmp.path(), "ROADMAP.md", rm);

    EXPECT_EQ(RoadmapFoldIn::findActiveReleaseHeading(tmp.path()),
              QStringLiteral("## 0.9.0 — next (target: 2026-10)"));
}

// No block holds work yet — a fresh release: the lowest unfinished block
// still receives the fold-in.
TEST(RoadmapFoldIn, Inv8bFindTakesEmptyReleaseWhenNoneHasWork) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray rm =
        "# Roadmap\n"
        "\n"
        "## 0.7.99 — done — released 2026-10-01\n"
        "\n"
        "- ✅ [ANTS-0001] **Done.**\n"
        "\n"
        "## 0.9.0 — after (target: 2026-12)\n"
        "\n"
        "## 0.8.0 — next (target: 2026-11)\n"
        "\n"
        "Theme prose, no items yet.\n";
    writeFile(tmp.path(), "ROADMAP.md", rm);

    EXPECT_EQ(RoadmapFoldIn::findActiveReleaseHeading(tmp.path()),
              QStringLiteral("## 0.8.0 — next (target: 2026-11)"));
}

// An item waiting on an open item is not workable; once the blocker is
// closed, it is.
TEST(RoadmapFoldIn, Inv8bFindSkipsBlockedItems) {
    const auto roadmap = [](const char *blockerStatus) {
        return QByteArray(
            "# Roadmap\n"
            "\n"
            "## 0.8.0 — blocked\n"
            "\n"
            "- 📋 [ANTS-0001] **Waits.**\n"
            "  Blocked-by: ANTS-0009.\n"
            "\n"
            "## 0.9.0 — next\n"
            "\n"
            "- 📋 [ANTS-0002] **Free.**\n"
            "\n"
            "## Elsewhere\n"
            "\n"
            "- ") + blockerStatus + " [ANTS-0009] **The blocker.**\n";
    };
    QTemporaryDir open, closed;
    ASSERT_TRUE(open.isValid() && closed.isValid());
    writeFile(open.path(), "ROADMAP.md", roadmap("📋"));
    writeFile(closed.path(), "ROADMAP.md", roadmap("✅"));

    EXPECT_EQ(RoadmapFoldIn::findActiveReleaseHeading(open.path()),
              QStringLiteral("## 0.9.0 — next"));
    EXPECT_EQ(RoadmapFoldIn::findActiveReleaseHeading(closed.path()),
              QStringLiteral("## 0.8.0 — blocked"));
}

// No version block: the lowest-numbered `## P<NN>` with work, compared as
// integers; an `FP<NN>` fold-in block is never selected.
TEST(RoadmapFoldIn, Inv8bFindFallsBackToPhase) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray rm =
        "# Roadmap\n"
        "\n"
        "## FP01 — fold-in\n"
        "\n"
        "- 📋 [ANTS-0001] **Fold-in.**\n"
        "\n"
        "## P08 — later\n"
        "\n"
        "- 📋 [ANTS-0002] **Later.**\n"
        "\n"
        "## P07.5 — between\n"
        "\n"
        "- 🚧 [ANTS-0003] **Now.**\n";
    writeFile(tmp.path(), "ROADMAP.md", rm);

    EXPECT_EQ(RoadmapFoldIn::findActiveReleaseHeading(tmp.path()),
              QStringLiteral("## P07.5 — between"));
}

// Only finished blocks: nothing qualifies, so nothing is returned — a
// finished block is closed to new findings (§ 3.7).
TEST(RoadmapFoldIn, Inv8bFindEmptyWhenOnlyFinishedBlocks) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray rm =
        "# Roadmap\n"
        "\n"
        "## 0.7.87 — MCP pack — shipped 2026-05-13\n"
        "\n"
        "- ✅ [ANTS-0001] **Done.**\n"
        "\n"
        "## 0.7.86 — older — released 2026-05-10\n"
        "\n"
        "- 📋 [ANTS-0002] **Stray.**\n"
        "\n"
        "## 0.5.x and 0.6.x — archived\n"
        "\n"
        "- 📋 [ANTS-0003] **Archived stray.**\n";
    writeFile(tmp.path(), "ROADMAP.md", rm);

    EXPECT_TRUE(RoadmapFoldIn::findActiveReleaseHeading(tmp.path()).isEmpty());
}

TEST(RoadmapFoldIn, Inv8bFindEmptyForNoMatches) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray rm =
        "# Roadmap\n"
        "\n"
        "## Distribution-adoption overview\n"
        "\n"
        "## Per-store publication playbook\n";
    writeFile(tmp.path(), "ROADMAP.md", rm);

    EXPECT_TRUE(RoadmapFoldIn::findActiveReleaseHeading(tmp.path()).isEmpty());
}

TEST(RoadmapFoldIn, FindActiveReleaseHeadingMissingFile) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    EXPECT_TRUE(RoadmapFoldIn::findActiveReleaseHeading(tmp.path()).isEmpty());
}

// ===========================================================================
// ANTS-1342 / ANTS-1372 § 5.1 — R1-R3 counter-symlink-escape regression
// ===========================================================================

// R1: a .roadmap-counter symlink that resolves outside the project root
// must refuse allocation. Prevents two projects sharing a symlinked
// counter from racing on the same ID space.
TEST(RoadmapFoldIn, R1CounterSymlinkEscapeRefused) {
    QTemporaryDir a, b;
    ASSERT_TRUE(a.isValid());
    ASSERT_TRUE(b.isValid());
    writeFile(a.path(), ".roadmap-counter", "0\n");
    writeFile(b.path(), ".roadmap-counter", "0\n");

    // Replace A/.roadmap-counter with a symlink to B/.roadmap-counter.
    const QString aCounter = QDir(a.path()).filePath(".roadmap-counter");
    ASSERT_TRUE(QFile::remove(aCounter));
    const QString bCounter = QDir(b.path()).filePath(".roadmap-counter");
    ASSERT_TRUE(QFile::link(bCounter, aCounter));

    // Allocation against A MUST refuse — the canonical counter is in B.
    auto ids = RoadmapFoldIn::allocateIds(a.path(), 3);
    EXPECT_TRUE(ids.isEmpty())
        << "expected refusal when counter symlinks outside project root";

    // B's counter must be untouched.
    EXPECT_EQ(slurp(bCounter).trimmed(), QByteArray("0"));
}

// R2: well-formed call against a normal project still allocates.
// Regression for "the new guard didn't break the happy path."
TEST(RoadmapFoldIn, R2HappyPathStillAllocates) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writeFile(tmp.path(), ".roadmap-counter", "0\n");

    auto ids = RoadmapFoldIn::allocateIds(tmp.path(), 2);
    ASSERT_EQ(ids.size(), 2);
    EXPECT_EQ(ids[0], 1);
    EXPECT_EQ(ids[1], 2);
}

// R3: legitimate first-allocation path (counter doesn't exist yet) —
// the ANTS-1342 symlink-escape guard must NOT falsely refuse.
// Pre-ANTS-1618 this returned {} because the empty-file read failed
// toInt(); post-ANTS-1618 the engine auto-initialises empty/absent
// to current=0 and returns [1]. The point of the test (guard does
// not block legitimate paths) is unchanged — only the success shape
// changed from "empty list" to "list with one ID".
TEST(RoadmapFoldIn, R3FirstAllocationStillFallsThroughExistingPath) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // No .roadmap-counter, no symlinks. Guard MUST allow (parent dir
    // canonicalises to the project root), and the auto-init path
    // succeeds with [1] (ANTS-1618).
    auto ids = RoadmapFoldIn::allocateIds(tmp.path(), 1);
    ASSERT_EQ(ids.size(), 1);
    EXPECT_EQ(ids[0], 1);
}

// Same guard applied to insertBlock — refuse if ROADMAP.md is a symlink
// outside the project root.
TEST(RoadmapFoldIn, RoadmapSymlinkEscapeRefused) {
    QTemporaryDir a, b;
    ASSERT_TRUE(a.isValid());
    ASSERT_TRUE(b.isValid());
    const QByteArray rm = "## 0.7.99 — t (target: 2026-05)\n";
    writeFile(b.path(), "ROADMAP.md", rm);
    const QString aRm = QDir(a.path()).filePath("ROADMAP.md");
    const QString bRm = QDir(b.path()).filePath("ROADMAP.md");
    ASSERT_TRUE(QFile::link(bRm, aRm));

    EXPECT_FALSE(RoadmapFoldIn::insertBlock(
        a.path(),
        QStringLiteral("## 0.7.99 — t (target: 2026-05)"),
        QStringLiteral("### foo\n")));
    // B's ROADMAP.md must be untouched.
    EXPECT_EQ(slurp(bRm), rm);
}

// INV-8c (ANTS-6648) — insertBlock writes the file the project's
// .ants/project.json `roadmap` override names, as roadmap_log does. It wrote
// a hard-coded ROADMAP.md, so a project keeping its roadmap elsewhere refused.
TEST(RoadmapFoldIn, Ants6648InsertHonoursTheRoadmapOverride) {
    ants_test::XdgGuard guard;   // the store lookup must not reach the real store
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString proj = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/docs")));
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/.ants")));
    writeFile(proj, ".ants/project.json", "{\"roadmap\": \"docs/plan.md\"}\n");
    writeFile(proj, "docs/plan.md", "## 0.7.99 — t (target: 2026-05)\n");

    EXPECT_TRUE(RoadmapFoldIn::insertBlock(
        proj, QStringLiteral("## 0.7.99 — t (target: 2026-05)"),
        QStringLiteral("### foo\n")));
    EXPECT_TRUE(slurp(QDir(proj).filePath("docs/plan.md")).contains("### foo"))
        << "the block did not land in the override's file";
    EXPECT_FALSE(QFileInfo::exists(QDir(proj).filePath("ROADMAP.md")));
}

// ===========================================================================
// ANTS-1372 § 5.2 — G1-G5 caller-cwd gate verdict tests
// ===========================================================================

// G1: missing caller_cwd → cwd_missing.
TEST(CallerCwdGate, G1MissingArgRefused) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString focused = QFileInfo(tmp.path()).canonicalFilePath();
    QJsonObject req;  // no caller_cwd
    const auto g = RcGate::checkCallerCwd(focused, req, "test_verb");
    EXPECT_FALSE(g.ok);
    EXPECT_EQ(g.errorCode, "cwd_missing");
    EXPECT_TRUE(g.error.contains("caller_cwd"));
}

// G2: mismatch → cwd_mismatch.
TEST(CallerCwdGate, G2MismatchRefused) {
    QTemporaryDir a, b;
    ASSERT_TRUE(a.isValid());
    ASSERT_TRUE(b.isValid());
    QJsonObject req;
    req["caller_cwd"] = QFileInfo(b.path()).canonicalFilePath();
    const auto g = RcGate::checkCallerCwd(
        QFileInfo(a.path()).canonicalFilePath(), req, "test_verb");
    EXPECT_FALSE(g.ok);
    EXPECT_EQ(g.errorCode, "cwd_mismatch");
}

// G3: canonical match → ok=true.
TEST(CallerCwdGate, G3CanonicalMatchOk) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString focused = QFileInfo(tmp.path()).canonicalFilePath();
    QJsonObject req;
    req["caller_cwd"] = focused;
    const auto g = RcGate::checkCallerCwd(focused, req, "test_verb");
    EXPECT_TRUE(g.ok);
    EXPECT_EQ(g.caller, focused);
    EXPECT_EQ(g.focused, focused);
    EXPECT_TRUE(g.errorCode.isEmpty());
}

// G4: non-existent caller_cwd → cwd_bad.
TEST(CallerCwdGate, G4NonexistentCallerRefused) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QJsonObject req;
    req["caller_cwd"] = QStringLiteral("/tmp/ants-1372-doesnotexist-xyzzy");
    const auto g = RcGate::checkCallerCwd(
        QFileInfo(tmp.path()).canonicalFilePath(), req, "test_verb");
    EXPECT_FALSE(g.ok);
    EXPECT_EQ(g.errorCode, "cwd_bad");
}

// G5: empty focused tab → no_project.
TEST(CallerCwdGate, G5EmptyFocusedRefused) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QJsonObject req;
    req["caller_cwd"] = QFileInfo(tmp.path()).canonicalFilePath();
    const auto g = RcGate::checkCallerCwd("", req, "test_verb");
    EXPECT_FALSE(g.ok);
    EXPECT_EQ(g.errorCode, "no_project");
}

// Envelope shape check — INV-3 + ANTS-1295 key order.
TEST(CallerCwdGate, EnvelopeKeyOrderMatchesAnts1295) {
    RcGate::CallerCwdGate g;
    g.ok = false;
    g.errorCode = "cwd_mismatch";
    g.error = "test message";
    const QJsonObject env = RcGate::gateErrorEnvelope(g);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("error").toString(), "test message");
    EXPECT_EQ(env.value("code").toString(), "cwd_mismatch");
}

// ===========================================================================
// ANTS-1372 § 5.3 — S1-S5 source-grep tests
// ===========================================================================

namespace {

// The file without its comments, so a comment naming a thing cannot stand in
// for the code.
QByteArray slurpAbsolute(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QByteArray::fromStdString(
        ants_test::stripComments(f.readAll().toStdString()));
}

int countOccurrences(const QByteArray &hay, const QByteArray &needle) {
    int n = 0;
    int pos = 0;
    while ((pos = hay.indexOf(needle, pos)) != -1) { ++n; pos += needle.size(); }
    return n;
}

} // namespace

// S1: the RemoteControl TUs must call RcGate::checkCallerCwd at ≥ 3 sites
// (one per remaining gated verb: verify_changes, session_memory,
// workflow_state). ANTS-5485 removed plan_template and the two debt_sweep
// writers, taking the count from 6 to 3.
TEST(Ants1372SourceGrep, S1CheckCallerCwdCallSitesPresent) {
    const QByteArray src = QByteArray::fromStdString(
        ants_test::stripComments(ants_test::slurpRemoteControl()));
    ASSERT_FALSE(src.isEmpty()) << "could not read the remotecontrol TUs";
    const int n = countOccurrences(src, "RcGate::checkCallerCwd");
    EXPECT_GE(n, 3) << "expected ≥3 gate call sites (one per remaining "
                       "gated verb); got " << n;
}

// S2: the helper module emits the cwd_mismatch literal.
TEST(Ants1372SourceGrep, S2CwdMismatchCodeEmitted) {
    // ANTS-3833 — a sibling-file anchor, not a read of remotecontrol itself.
    const QString gate = QStringLiteral(ANTS_RC_SRC_DIR)
        + QStringLiteral("/remotecontrolgate.cpp");
    const QByteArray src = slurpAbsolute(gate);
    ASSERT_FALSE(src.isEmpty()) << "could not read " << gate.toStdString();
    EXPECT_TRUE(src.contains("cwd_mismatch"))
        << "gate cpp must emit \"cwd_mismatch\" string literal";
}

// S3: counterStaysInProject is referenced ≥ 2 times in roadmapfoldin.cpp
// (definition + use).
TEST(Ants1372SourceGrep, S3CounterStaysInProject) {
    const QByteArray src = slurpAbsolute(
        QStringLiteral(SRC_ROADMAPFOLDIN_CPP_PATH));
    ASSERT_FALSE(src.isEmpty()) << "could not read roadmapfoldin.cpp";
    const int n = countOccurrences(src, "counterStaysInProject");
    EXPECT_GE(n, 2)
        << "expected ≥2 references (definition + call); got " << n;
}

// S4: roadmapStaysInProject is referenced ≥ 2 times in roadmapfoldin.cpp.
TEST(Ants1372SourceGrep, S4RoadmapStaysInProject) {
    const QByteArray src = slurpAbsolute(
        QStringLiteral(SRC_ROADMAPFOLDIN_CPP_PATH));
    ASSERT_FALSE(src.isEmpty());
    const int n = countOccurrences(src, "roadmapStaysInProject");
    EXPECT_GE(n, 2)
        << "expected ≥2 references (definition + call); got " << n;
}

// ANTS-7458: insertThroughStore's file-path parameter is named livePath;
// the old name "liveRoadmap" read as roadmap content.
TEST(Ants1372SourceGrep, LivePathParamNotNamedLiveRoadmap) {
    const QByteArray src = slurpAbsolute(
        QStringLiteral(SRC_ROADMAPFOLDIN_CPP_PATH));
    ASSERT_FALSE(src.isEmpty());
    EXPECT_EQ(countOccurrences(src, "liveRoadmap,"), 0);
    EXPECT_GE(countOccurrences(src, "livePath,"), 3);
}

// S5: the audit-log line for cwd_mismatch refusals is wired. Look in
// remotecontrolgate.cpp via the sibling-file convention (same dir as
// remotecontrol.cpp).
TEST(Ants1372SourceGrep, S5AuditLogLineWired) {
    // ANTS-3833 — src/ directly, rather than via remotecontrol.cpp's dirname.
    const QString gate = QStringLiteral(ANTS_RC_SRC_DIR)
        + QStringLiteral("/remotecontrolgate.cpp");
    const QByteArray src = slurpAbsolute(gate);
    ASSERT_FALSE(src.isEmpty()) << "could not read " << gate.toStdString();
    // The warning sits in the check itself, on its mismatch path.
    const std::string body = ants_test::slurpFunctionBody(src.toStdString(),
                                                          "checkCallerCwd(");
    const std::size_t mismatch = body.find("QStringLiteral(\"cwd_mismatch\")");
    ASSERT_NE(mismatch, std::string::npos) << "checkCallerCwd's mismatch path not found";
    EXPECT_NE(body.find("qWarning(\"[ANTS-1372]", mismatch), std::string::npos)
        << "a cwd_mismatch refusal is not logged";
}

// ===========================================================================
// ANTS-5087 — a systemically failing flock does not spend the contention budget
// ===========================================================================

// Structural, because a systemic flock errno has no seam. Producing ENOLCK /
// ENOSYS needs a filesystem whose mount cannot support flock; the code path
// under test is reached only there, and nothing in a temp dir can stand in for
// it. So this asserts the mechanism rather than its effect, and says so.
//
// What it protects: allocateIds and insertBlock each take this lock
// (ANTS-1742), and AuditDialog / ReviewDialogBase call allocateIds on the GUI
// thread. Spending 100 × 50 ms per acquisition before the rename fallback is
// even tried froze the window twice per fold-in on such a filesystem.
TEST(Ants5087SourceGrep, SystemicFlockBailsOutBeforeTheContentionBudget) {
    const std::string body = ants_test::squashWhitespace(
        ants_test::slurpFunctionBody(
            ants_test::stripComments(
                ants_test::slurpFile(std::string(SRC_ROADMAPFOLDIN_CPP_PATH))),
            "int lockExclusive("));
    ASSERT_FALSE(body.empty()) << "lockExclusive's body did not scrape";

    // The guard, whole: a systemic count that has reached its cap AND no
    // contention errno seen. Both halves matter — the second is what keeps a
    // real lock wait on its full budget, so it is asserted as one needle
    // rather than two.
    EXPECT_NE(body.find("!everContention && systemicAttempts >= kSystemicAttempts"),
              std::string::npos)
        << "the early exit must be gated on the failures being systemic AND "
           "no contention having been seen";
    EXPECT_NE(body.find("break"), std::string::npos)
        << "reaching the cap must leave the retry loop, not fall through it";

    // The cap is a named constant, so the two budgets are legible side by side
    // rather than being two bare literals in one loop.
    const std::string src = ants_test::stripComments(
        ants_test::slurpFile(std::string(SRC_ROADMAPFOLDIN_CPP_PATH)));
    EXPECT_NE(src.find("constexpr int kSystemicAttempts"), std::string::npos)
        << "kSystemicAttempts must be declared, not inlined as a literal";
}

// INV-9 (ANTS-5102) — a GUI-thread fold-in waits about 1 s for the counter
// lock, not 5 s, and says the failure was another writer (`busy`), so the
// dialog can say "roadmap busy, try again". Released, the same call succeeds
// with busy false. The bound is loose on purpose: it separates ~1 s from the
// 5 s Standard wait without timing a busy CI runner to the millisecond.
TEST(RoadmapFoldIn, Inv9InteractiveWaitIsShortAndSaysBusy) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString root = QFileInfo(d.path()).canonicalFilePath();
    writeFile(root, QStringLiteral("ROADMAP.md"),
              QByteArrayLiteral("# R\n\n## 0.1.0 (target: 2026-10)\n"));
    const QString counter = RoadmapFoldIn::counterFilePath(root);
    ASSERT_FALSE(counter.isEmpty());
    {
        QFile c(counter);
        ASSERT_TRUE(c.open(QIODevice::WriteOnly));
        c.write("5\n");
    }
    const int holder = ::open(counter.toUtf8().constData(), O_RDWR);
    ASSERT_GE(holder, 0);
    ASSERT_EQ(::flock(holder, LOCK_EX | LOCK_NB), 0);

    bool busy = false;
    QElapsedTimer t;
    t.start();
    const QList<int> ids = RoadmapFoldIn::allocateIds(
        root, 1, RoadmapFoldIn::LockWait::Interactive, &busy);
    const qint64 allocMs = t.elapsed();
    EXPECT_TRUE(ids.isEmpty());
    EXPECT_TRUE(busy) << "a held lock is reported as busy";
    EXPECT_LT(allocMs, 3000) << "Interactive waited " << allocMs << " ms";

    busy = false;
    t.restart();
    EXPECT_FALSE(RoadmapFoldIn::insertBlock(
        root, QStringLiteral("## 0.1.0 (target: 2026-10)"),
        QStringLiteral("### block\n"), RoadmapFoldIn::LockWait::Interactive,
        &busy));
    EXPECT_TRUE(busy);
    EXPECT_LT(t.elapsed(), 3000);

    ::flock(holder, LOCK_UN);
    ::close(holder);
    busy = true;
    const QList<int> after = RoadmapFoldIn::allocateIds(
        root, 1, RoadmapFoldIn::LockWait::Interactive, &busy);
    EXPECT_EQ(after.size(), 1);
    EXPECT_FALSE(busy) << "success clears busy";
}

// ===========================================================================
// ANTS-6482 — the stale rename-lock steal never removes a fresh lock
// ===========================================================================

namespace {

bool writeLockFile(const QString &path, const QByteArray &body, int ageSeconds) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (f.write(body) != body.size() || !f.flush()) return false;
    const QDateTime when = QDateTime::currentDateTime().addSecs(-ageSeconds);
    return f.setFileTime(when, QFileDevice::FileModificationTime);
}

// Another process judged the same lock stale, removed it and took a new one
// between this process's age check and its rename.
void replaceWithFreshLock(const QString &lockPath) {
    QFile::remove(lockPath);
    writeLockFile(lockPath, "fresh", 0);
}

QStringList siblingsOf(const QString &lockPath) {
    const QFileInfo fi(lockPath);
    return fi.absoluteDir().entryList({fi.fileName() + QStringLiteral("*")},
                                      QDir::Files | QDir::Hidden);
}

}  // namespace

TEST(Ants6482StaleLockSteal, AnAbandonedLockIsRemoved) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString lock = tmp.filePath(QStringLiteral(".roadmap-counter.lock"));
    ASSERT_TRUE(writeLockFile(lock, "old", 600));
    EXPECT_TRUE(RoadmapFoldIn::testing::stealStaleRenameLock(lock));
    EXPECT_TRUE(siblingsOf(lock).isEmpty()) << siblingsOf(lock).join(' ').toStdString();
}

TEST(Ants6482StaleLockSteal, AFreshLockTakenMidStealIsKept) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString lock = tmp.filePath(QStringLiteral(".roadmap-counter.lock"));
    ASSERT_TRUE(writeLockFile(lock, "old", 600));
    RoadmapFoldIn::testing::beforeStaleLockRename = &replaceWithFreshLock;
    const bool stolen = RoadmapFoldIn::testing::stealStaleRenameLock(lock);
    RoadmapFoldIn::testing::beforeStaleLockRename = nullptr;
    EXPECT_FALSE(stolen) << "a lock taken after the age check was stolen";
    QFile f(lock);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << "the other process's fresh lock is gone";
    EXPECT_EQ(f.readAll(), QByteArray("fresh"));
    EXPECT_EQ(siblingsOf(lock), QStringList{QStringLiteral(".roadmap-counter.lock")});
}
