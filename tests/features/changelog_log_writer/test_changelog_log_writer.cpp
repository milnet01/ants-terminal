// ANTS-1548 — feature-conformance test for the changelog_log MCP tool.
// Behavioural on the pure ChangelogLog helpers + the cmdChangelogLog
// handler (m_main-independent, driven against a temp project);
// source-scrape for the contract/descriptor surface.

#include "../../_support/expect.h"
#include "changeloglog.h"
#include "changelogquery.h"
#include "fileturn.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include <algorithm>
#include <string>

#include <sys/file.h>
#include <unistd.h>

ANTS_TEST_SCOPE();

namespace {

const char *kChangelog =
    "# Changelog\n\n"
    "## [Unreleased]\n\n"
    "### Added\n\n"
    "- **Existing added entry.** (ANTS-0001)\n\n"
    "### Fixed\n\n"
    "- **Existing fix.** (ANTS-0002)\n\n"
    "## [0.1.0] - 2026-01-01\n\n"
    "- old.\n";

// ANTS-2125 — a CHANGELOG whose `## [Unreleased]` section interleaves
// non-heading prose (a `---` rule + a flush-left paragraph) between the
// `### Added` block and the later `### Fixed` heading — the stray-footer
// shape DOOM Ants hit. The `---` sits on line 9 (1-based).
const char *kMalformedChangelog =
    "# Changelog\n\n"            // 1, 2
    "## [Unreleased]\n\n"        // 3, 4
    "### Added\n\n"              // 5, 6
    "- **Existing added entry.** (ANTS-0001)\n\n"  // 7, 8
    "---\n"                      // 9  <- first interleaved prose line
    "This project is licensed under the GPL.\n\n"  // 10, 11
    "### Fixed\n\n"             // 12, 13
    "- **Existing fix.** (ANTS-0002)\n\n"          // 14, 15
    "## [0.1.0] - 2026-01-01\n\n"
    "- old.\n";

// ANTS-3416 — a FEATURE-GROUPED `## [Unreleased]`: its direct `### `
// children are dated topic headings (MAME Curator house style) with
// `**Bold**` category runs (`**Fixed**` / inline `**Security:**`) beneath
// — NOT flat Keep-a-Changelog category words. `### ` is not the category
// slot here, so a flat-category insert would mis-order; the writer refuses.
// The first dated topic heading sits on line 5 (1-based). The `\xE2\x80\x94`
// is an em-dash.
const char *kFeatureGroupedChangelog =
    "# Changelog\n\n"                                          // 1, 2
    "## [Unreleased]\n\n"                                      // 3, 4
    "### MAME-0042 \xE2\x80\x94 curator dedup (2026-07-02)\n\n" // 5, 6
    "Intro paragraph about the topic.\n\n"                     // 7, 8
    "**Fixed**\n\n"                                            // 9, 10
    "- Something got fixed.\n\n"                               // 11, 12
    "**Security:** a note.\n\n"                                // 13, 14
    "## [0.1.0] - 2026-01-01\n\n"
    "- old.\n";

// ANTS-4946 — a DATED section whose topics carry plain prose and no bold run:
// MAME Curator's shape on 2026-10-21. Every `### ` heading is a dated topic,
// so it is feature-grouped although no `**Bold**` line exists. The first
// dated topic is line 5 (1-based).
const char *kDatedProseOnlyChangelog =
    "# Changelog\n\n"                                             // 1, 2
    "## [Unreleased]\n\n"                                         // 3, 4
    "### 2026-10-19 Added \xE2\x80\x94 A support link (M-1133)\n\n"  // 5, 6
    "Settings now links to a sponsor page.\n\n"                   // 7, 8
    "### 2026-09-28 Changed \xE2\x80\x94 Restores can be undone\n\n"  // 9, 10
    "A restore saves what it replaces first.\n\n"                 // 11, 12
    "## [0.1.0] - 2026-01-01\n\n"
    "- old.\n";

// ANTS-4563 — a MIXED `## [Unreleased]`: dated topics on top, a legacy flat
// Keep-a-Changelog tail below. Vestige's reported shape, and the one that fell
// between the two guards — `firstFeatureGroupedTopicLine` returns -1 the moment
// it sees `### Added`, so the flat insert ran and appended into the TAIL. The
// first dated topic is line 5, the first flat heading line 9 (1-based).
const char *kMixedChangelog =
    "# Changelog\n\n"                                          // 1, 2
    "## [Unreleased]\n\n"                                      // 3, 4
    "### 2026-09-01 Fixed \xE2\x80\x94 A dated topic. (P-1)\n\n"  // 5, 6
    "Prose under the dated topic.\n\n"                         // 7, 8
    "### Added\n\n"                                            // 9, 10
    "- **Legacy added entry.** (P-0001)\n\n"                   // 11, 12
    "### Fixed\n\n"                                            // 13, 14
    "- **Legacy fix, down in the tail.** (P-0002)\n\n"         // 15, 16
    "## [0.1.0] - 2026-01-01\n\n"
    "- old.\n";

// ants-v1 roadmap with one bullet carrying a Layman + Kind line.
QByteArray roadmapBody() {
    return QByteArray(
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xE2\x9C\x85 [ANTS-0042] **Did the thing.**\n"
        "  Body paragraph with detail.\n"
        "  **Layman:** It now does the thing for you.\n"
        "  Kind: feature.\n"
        "  Source: test.\n");
}

bool writeFile(const QString &path, const QByteArray &body) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

std::string readFileStd(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll().toStdString();
}

QString clPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral("CHANGELOG.md"));
}
QString rmPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral("ROADMAP.md"));
}

bool contains(const std::string &h, const std::string &n) {
    return h.find(n) != std::string::npos;
}

}  // namespace

// INV-1 — kind → category mapping.
TEST(changelog_log_writer, Inv1KindToCategory) {
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("enhancement")),
              QStringLiteral("Added"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("doc-fix")),
              QStringLiteral("Fixed"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("audit-fix")),
              QStringLiteral("Fixed"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("feature")),
              QStringLiteral("Added"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("implement")),
              QStringLiteral("Added"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("fix")),
              QStringLiteral("Fixed"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("review-fix")),
              QStringLiteral("Fixed"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("security")),
              QStringLiteral("Security"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("refactor")),
              QStringLiteral("Changed"));
    EXPECT_EQ(ChangelogLog::kindToCategory(QStringLiteral("perf")),
              QStringLiteral("Changed"));
}

// ANTS-5108 — a newline in the summary or id stays on the bullet line, so it
// cannot start a heading of its own. The subsection headline goes through the
// same fold (source check; its writer's result shape is covered elsewhere).
TEST(changelog_log_writer, Ants5108NewlinesFoldIntoOneLine) {
    EXPECT_EQ(ChangelogLog::formatBullet(QStringLiteral("Fixed it.\n### Fake heading"),
                                         QString(), QStringLiteral("ANTS-9\n## [9.9.9]")),
              QStringLiteral("- **Fixed it. ### Fake heading** (ANTS-9 ## [9.9.9])"));
    const std::string src = ants_test::slurpFile(
        (QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
         + QStringLiteral("/../../../src/changeloglog.cpp")).toStdString());
    EXPECT_NE(src.find(".arg(oneLine(date), category, oneLine(headline))"), std::string::npos)
        << "the dated subsection heading does not fold its headline";
}

// INV-12 (ANTS-6800) — the style is read from the block, else the section,
// else it is the default; the default style renders as formatBullet() does.
TEST(changelog_log_writer, Ants6800BulletStyleIsReadFromTheFile) {
    using CL = ChangelogLog::BulletStyle;
    const CL none = ChangelogLog::unreleasedBulletStyle(
        QStringLiteral("# C\n\n## [Unreleased]\n\n## [1.0.0]\n\n- old.\n"),
        QStringLiteral("Added"));
    EXPECT_TRUE(none.bold);
    EXPECT_TRUE(none.blankAfter);
    EXPECT_EQ(none.wrap, 0);

    const CL bold = ChangelogLog::unreleasedBulletStyle(
        QStringLiteral("## [Unreleased]\n\n### Fixed\n\n- **A.** (X-1)\n\n- **B.** (X-2)\n"),
        QStringLiteral("Fixed"));
    EXPECT_TRUE(bold.bold);
    EXPECT_TRUE(bold.blankAfter);
    EXPECT_EQ(ChangelogLog::formatBullet(QStringLiteral("Hi."), QStringLiteral("b"),
                                         QStringLiteral("X-3"), bold),
              ChangelogLog::formatBullet(QStringLiteral("Hi."), QStringLiteral("b"),
                                         QStringLiteral("X-3")));

    // No Added bullets yet: the section's Fixed bullets set the style.
    const CL plain = ChangelogLog::unreleasedBulletStyle(
        QStringLiteral("## [Unreleased]\n\n### Added\n\n### Fixed\n\n"
                       "- Repairs a thing. (X-1)\n- Repairs another. (X-2)\n"),
        QStringLiteral("Added"));
    EXPECT_FALSE(plain.bold);
    EXPECT_FALSE(plain.blankAfter);
    EXPECT_FALSE(plain.idBeforePeriod);
    EXPECT_EQ(plain.wrap, 0);
    EXPECT_EQ(ChangelogLog::formatBullet(QStringLiteral("New thing."), QString(),
                                         QStringLiteral("X-3"), plain),
              QStringLiteral("- New thing. (X-3)"));
}

// INV-2 — bullet formatting.
TEST(changelog_log_writer, Inv2FormatBullet) {
    EXPECT_EQ(ChangelogLog::formatBullet(QStringLiteral("Hi."),
                                         QString(), QString()),
              QStringLiteral("- **Hi.**"));
    EXPECT_EQ(ChangelogLog::formatBullet(QStringLiteral("Hi."),
                                         QString(), QStringLiteral("ANTS-9")),
              QStringLiteral("- **Hi.** (ANTS-9)"));
    EXPECT_EQ(ChangelogLog::formatBullet(QStringLiteral("Hi."),
                                         QStringLiteral("line one"),
                                         QStringLiteral("ANTS-9")),
              QStringLiteral("- **Hi.** (ANTS-9)\n  line one"));
}

// INV-3 — insert at top of an existing category.
TEST(changelog_log_writer, Inv3InsertExistingCategory) {
    const auto r = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kChangelog), QStringLiteral("Added"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    const std::string md = r.markdown.toStdString();
    // New bullet must precede the existing one within Added.
    const auto pNew = md.find("New one.");
    const auto pOld = md.find("Existing added entry.");
    ASSERT_NE(pNew, std::string::npos);
    ASSERT_NE(pOld, std::string::npos);
    EXPECT_LT(pNew, pOld) << "new entry must be most-recent-first";
    EXPECT_FALSE(r.created_category);
}

// INV-4 — create a missing category in canonical order.
TEST(changelog_log_writer, Inv4CreateCategoryInOrder) {
    const auto r = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kChangelog), QStringLiteral("Changed"),
        QStringLiteral("- **A change.**"));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.created_category);
    const std::string md = r.markdown.toStdString();
    // Changed (order 1) sits after Added (0) and before Fixed (4).
    const auto pAdded   = md.find("### Added");
    const auto pChanged = md.find("### Changed");
    const auto pFixed   = md.find("### Fixed");
    ASSERT_NE(pChanged, std::string::npos);
    EXPECT_LT(pAdded, pChanged);
    EXPECT_LT(pChanged, pFixed);
}

// INV-5 — refusals on the pure helper.
TEST(changelog_log_writer, Inv5Refusals) {
    auto noUnrel = ChangelogLog::insertUnreleasedEntry(
        QStringLiteral("# Changelog\n\nno unreleased here\n"),
        QStringLiteral("Added"), QStringLiteral("- **x.**"));
    EXPECT_FALSE(noUnrel.ok);
    EXPECT_EQ(noUnrel.code, QStringLiteral("not_unreleased"));

    auto badCat = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kChangelog), QStringLiteral("Frobnicated"),
        QStringLiteral("- **x.**"));
    EXPECT_FALSE(badCat.ok);
    EXPECT_EQ(badCat.code, QStringLiteral("bad_category"));
}

// INV-6 — op:"add" end to end.
TEST(changelog_log_writer, Inv6AddEndToEnd) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add");
    req[QStringLiteral("summary")]    = QStringLiteral("Brand new feature.");
    req[QStringLiteral("kind")]       = QStringLiteral("feature");
    req[QStringLiteral("id")]         = QStringLiteral("ANTS-1234");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("category")).toString(),
              QStringLiteral("Added"));
    const std::string md = readFileStd(clPath(tmp.path()));
    EXPECT_TRUE(contains(md, "- **Brand new feature.** (ANTS-1234)"));
    // Under Added, above the existing Added entry.
    EXPECT_LT(md.find("Brand new feature."),
              md.find("Existing added entry."));
}

// ANTS-4629 — a summary that already carries the verb's own rendering is
// refused rather than double-wrapped. op:"add" wraps in ** and appends the id
// unconditionally, so a pre-rendered summary produced an empty-strong followed
// by literal asterisks: a bullet that does not read as a heading, written with
// ok:true and a plausible byte count. Seven shipped that way in one project.
//
// Both halves are asserted. The refusal prevents it; the `bullet` echo on the
// REAL write path (not just dry_run) is what makes any future case visible at
// the call site instead of five days later.
TEST(changelog_log_writer, Ants4629RefusesAPreRenderedSummary) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    // ADD_FAILURE, not ASSERT_TRUE: this lambda returns a value, and the
    // ASSERT_* macros expand to `return;`.
    const auto add = [&](const QString &summary, const QString &id) {
        if (!writeFile(clPath(tmp.path()), QByteArray(kChangelog)))
            ADD_FAILURE() << "fixture write failed";
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("op")]         = QStringLiteral("add");
        req[QStringLiteral("category")]   = QStringLiteral("Fixed");
        req[QStringLiteral("summary")]    = summary;
        if (!id.isEmpty()) req[QStringLiteral("id")] = id;
        return rc.cmdChangelogLog(req).object();
    };

    // Already bold.
    {
        const QJsonObject r = add(QStringLiteral("**Already bold.**"), QString());
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool());
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_summary"));
        EXPECT_FALSE(contains(readFileStd(clPath(tmp.path())), "Already bold."))
            << "a refused add must write nothing";
    }

    // Already carries its id.
    {
        const QJsonObject r = add(QStringLiteral("Plain summary. (ANTS-1234)"),
                                  QStringLiteral("ANTS-1234"));
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool());
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_summary"));
    }

    // A clean summary still lands — and the envelope now says what it wrote.
    {
        const QJsonObject r = add(QStringLiteral("A clean summary."),
                                  QStringLiteral("ANTS-1234"));
        ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
            << r.value(QStringLiteral("error")).toString().toStdString();
        EXPECT_EQ(r.value(QStringLiteral("bullet")).toString(),
                  QStringLiteral("- **A clean summary.** (ANTS-1234)"))
            << "ANTS-4629: the write path must echo the rendered bullet, not "
               "only the dry-run path";
    }
}

// ANTS-4629 — op:"add_batch" shares the guard, and one bad entry is a per-entry
// skip rather than a refusal of the batch. That shape matters: the seven live
// malformed entries went in as a batch, so a whole-batch refusal would have
// been the wrong lesson.
TEST(changelog_log_writer, Ants4629BatchSkipsOnlyTheBadEntry) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add_batch");
    QJsonArray entries;
    {
        QJsonObject good;
        good[QStringLiteral("summary")]  = QStringLiteral("Good entry.");
        good[QStringLiteral("category")] = QStringLiteral("Fixed");
        entries.append(good);
        QJsonObject bad;
        bad[QStringLiteral("summary")]  = QStringLiteral("**Bad entry.**");
        bad[QStringLiteral("category")] = QStringLiteral("Fixed");
        entries.append(bad);
    }
    req[QStringLiteral("entries")] = entries;
    const QJsonObject r = rc.cmdChangelogLog(req).object();

    EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("applied_count")).toInt(), 1);
    const QJsonArray skipped = r.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1);
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_summary"));

    const std::string md = readFileStd(clPath(tmp.path()));
    EXPECT_TRUE(contains(md, "Good entry."));
    EXPECT_FALSE(contains(md, "Bad entry."));
}

// INV-7 — op:"add_from_roadmap" reuses headline + Layman.
TEST(changelog_log_writer, Inv7AddFromRoadmap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapBody()));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add_from_roadmap");
    req[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("category")).toString(),
              QStringLiteral("Added"))  // kind: feature
        << "category derived from the bullet's Kind:";
    const std::string md = readFileStd(clPath(tmp.path()));
    EXPECT_TRUE(contains(md, "- **Did the thing.** (ANTS-0042)"))
        << "headline reused as the summary";
    EXPECT_TRUE(contains(md, "It now does the thing for you."))
        << "Layman line reused as the body";

    // Missing id refuses id_not_in_roadmap.
    QJsonObject bad;
    bad[QStringLiteral("caller_cwd")] = tmp.path();
    bad[QStringLiteral("op")]         = QStringLiteral("add_from_roadmap");
    bad[QStringLiteral("id")]         = QStringLiteral("ANTS-9999");
    const QJsonObject badResp = rc.cmdChangelogLog(bad).object();
    EXPECT_FALSE(badResp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(badResp.value(QStringLiteral("code")).toString(),
              QStringLiteral("id_not_in_roadmap"));
}

// INV-6 refusals — missing fields + no changelog.
TEST(changelog_log_writer, HandlerRefusals) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    RemoteControl rc(nullptr);
    // No caller_cwd.
    {
        QJsonObject req;
        req[QStringLiteral("summary")] = QStringLiteral("x.");
        const auto resp = rc.cmdChangelogLog(req).object();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("caller_cwd_required"));
    }
    // caller_cwd but no CHANGELOG.md in the dir.
    {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("summary")]    = QStringLiteral("x.");
        req[QStringLiteral("kind")]       = QStringLiteral("fix");
        const auto resp = rc.cmdChangelogLog(req).object();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("no_changelog"));
    }
    // add with no summary.
    {
        ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("kind")]       = QStringLiteral("fix");
        const auto resp = rc.cmdChangelogLog(req).object();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("missing_field"));
    }
}

// ANTS-2040 — a project with a YAML changelog (and no CHANGELOG.md)
// must refuse with format_mismatch (not no_changelog), carrying the
// discovered path + an Edit fallback hint. project_layout already
// discovers data/changelog.yaml, so a bare no_changelog would mislead
// a caller whose reader saw the file.
TEST(changelog_log_writer, Ants2040YamlChangelogFormatMismatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(QDir(tmp.path()).mkpath(QStringLiteral("data")));
    const QString yamlPath =
        QDir(tmp.path()).filePath(QStringLiteral("data/changelog.yaml"));
    ASSERT_TRUE(writeFile(yamlPath,
        QByteArray("- version: 1.0.0\n  date: 2026-01-01\n  body: x\n")));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("summary")]    = QStringLiteral("x.");
    req[QStringLiteral("kind")]       = QStringLiteral("fix");
    const auto resp = rc.cmdChangelogLog(req).object();

    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("format_mismatch"))
        << "ANTS-2040: a discovered YAML changelog must refuse with "
           "format_mismatch, not no_changelog";
    EXPECT_EQ(resp.value(QStringLiteral("format")).toString(),
              QStringLiteral("yaml"));
    EXPECT_EQ(resp.value(QStringLiteral("path")).toString(), yamlPath)
        << "ANTS-2040: the refusal names the discovered YAML path";
    EXPECT_FALSE(resp.value(QStringLiteral("hint")).toString().isEmpty())
        << "ANTS-2040: the refusal carries an Edit-fallback hint";
}

// ANTS-2040 — when BOTH a CHANGELOG.md and a YAML changelog exist, the
// Markdown writer still wins (no regression to the format_mismatch
// path for projects that have a real Keep-a-Changelog file).
TEST(changelog_log_writer, Ants2040MarkdownWinsOverYaml) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
    ASSERT_TRUE(QDir(tmp.path()).mkpath(QStringLiteral("data")));
    ASSERT_TRUE(writeFile(
        QDir(tmp.path()).filePath(QStringLiteral("data/changelog.yaml")),
        QByteArray("- version: 1.0.0\n")));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("summary")]    = QStringLiteral("Did a thing.");
    req[QStringLiteral("kind")]       = QStringLiteral("fix");
    const auto resp = rc.cmdChangelogLog(req).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << "ANTS-2040: a present CHANGELOG.md must still take the "
           "Markdown write path even when a YAML changelog co-exists";
}

// INV-7 (ANTS-1868) — a wrapped multi-line ROADMAP headline is
// collapsed to a single line before it becomes the bold CHANGELOG
// summary, so the rendered bullet stays a well-formed Markdown list
// item.
TEST(changelog_log_writer, Inv7AddFromRoadmapCollapsesMultiLineHeadline) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
    // ants-v1 with the headline wrapped across two source lines (the
    // ROADMAP shape that triggered ANTS-1868 in the wild).
    const QByteArray rm =
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xE2\x9C\x85 [ANTS-0099] **First line of the headline\n"
        "  that wraps onto the second.**\n"
        "  Body paragraph.\n"
        "  **Layman:** plain words for users.\n"
        "  Kind: feature.\n";
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), rm));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add_from_roadmap");
    req[QStringLiteral("id")]         = QStringLiteral("ANTS-0099");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const std::string md = readFileStd(clPath(tmp.path()));
    // The bold summary is one continuous line; the wrap+indent has
    // been folded to a single space.
    EXPECT_TRUE(contains(md,
        "- **First line of the headline that wraps onto the "
        "second.** (ANTS-0099)"))
        << "expected one-line summary; got:\n" << md;
    // Defensive: ensure NO hard newline survived inside the bold span.
    const auto bulletPos = md.find("- **First line of the headline");
    ASSERT_NE(bulletPos, std::string::npos);
    const auto closeStar = md.find("**", bulletPos + 4);
    ASSERT_NE(closeStar, std::string::npos);
    const std::string boldSpan = md.substr(bulletPos, closeStar - bulletPos);
    EXPECT_EQ(boldSpan.find('\n'), std::string::npos)
        << "wrapped headline leaked a newline into the bold summary";
}

// ANTS-2125 — the pure helper flags a malformed Unreleased section
// (non-heading prose between `### ` category blocks) without altering
// the insert, and leaves a clean section unflagged.
TEST(changelog_log_writer, Ants2125MalformedSectionAdvisoryHelper) {
    const auto bad = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kMalformedChangelog), QStringLiteral("Added"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    ASSERT_TRUE(bad.ok) << bad.error.toStdString();
    EXPECT_TRUE(bad.malformed_section)
        << "interleaved `---`/footer prose must be flagged";
    EXPECT_EQ(bad.malformed_line, 9)
        << "first offending line is the `---` rule";
    // The insert still landed (non-blocking advisory).
    EXPECT_TRUE(contains(bad.markdown.toStdString(), "New one."));

    const auto clean = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kChangelog), QStringLiteral("Added"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    ASSERT_TRUE(clean.ok) << clean.error.toStdString();
    EXPECT_FALSE(clean.malformed_section)
        << "a well-formed section must not be flagged";
    EXPECT_EQ(clean.malformed_line, -1);
}

// ANTS-4103 — two shapes the advisory used to call malformed and should not.
// Both arrived attached to a SUCCESSFUL write, so they read as "the write
// worked but your file is broken" and invited a restructuring edit to a file
// that needed none.
TEST(changelog_log_writer, Ants4103AdvisoryFalsePositives) {
    // (a) A trailing HTML comment. It does not render, so it is not prose a
    // reader ever sees wedged between blocks.
    const char *withComment =
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **Existing added entry.** (ANTS-0001)\n\n"
        "<!-- maintained by changelog_log;\n"
        "     do not hand-edit above this line -->\n\n"
        "## [0.1.0] - 2026-01-01\n\n"
        "- old.\n";
    const auto cmt = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(withComment), QStringLiteral("Added"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    ASSERT_TRUE(cmt.ok) << cmt.error.toStdString();
    EXPECT_FALSE(cmt.malformed_section)
        << "a multi-line HTML comment is not interleaved prose";

    // (b) Prose between a `### ` heading and that block's FIRST bullet — the
    // heading's own description. This is the general form of the shape the
    // verb's own op:add_subsection writes (dated topic heading, blank,
    // flush-left body prose, blank, then bullets); that exact layout reaches
    // the scanner through op:normalize, since a purely feature-grouped
    // section refuses a flat add earlier (ANTS-3416, asserted separately).
    const char *withIntro =
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "Three defects reported by other sessions, all in one verb.\n\n"
        "- **First fix.** (ANTS-1)\n\n"
        "## [0.1.0] - 2026-01-01\n\n"
        "- old.\n";
    const auto intro = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(withIntro), QStringLiteral("Added"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    ASSERT_TRUE(intro.ok) << intro.error.toStdString();
    EXPECT_FALSE(intro.malformed_section)
        << "the scanner must not flag add_subsection's own canonical output";

    // …and the stray-footer shape ANTS-2125 exists for still trips, because
    // it arrives AFTER the block's bullets. Same fixture, one line moved.
    const char *strayAfterBullet =
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **First fix.** (ANTS-1)\n\n"
        "This project is licensed under the GPL.\n\n"
        "## [0.1.0] - 2026-01-01\n\n"
        "- old.\n";
    const auto stray = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(strayAfterBullet), QStringLiteral("Added"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    ASSERT_TRUE(stray.ok) << stray.error.toStdString();
    EXPECT_TRUE(stray.malformed_section)
        << "prose after a block's bullets is still the stray-footer shape";
    EXPECT_EQ(stray.malformed_line, 9);
}

// ANTS-7056 — a dated topic's body is prose by design, so text after its
// bullets is not flagged; a flat block after the topic is still checked.
TEST(changelog_log_writer, Ants7056DatedTopicProseIsNotFlagged) {
    const auto insert = [](const char *afterFlatBullet) {
        const QByteArray md = QByteArray(
            "# Changelog\n\n"                          // 1, 2
            "## [Unreleased]\n\n"                      // 3, 4
            "### Added\n\n"                            // 5, 6
            "- **An entry.** (ANTS-1)\n\n"             // 7, 8
            "### 2026-09-01 Fixed \xE2\x80\x94 A topic. (ANTS-2)\n\n"
            "- A detail.\n\n"
            "A closing paragraph of the topic.\n\n"
            "### Fixed\n\n"
            "- **A fix.** (ANTS-3)\n\n") + afterFlatBullet +
            "## [0.1.0] - 2026-01-01\n\n- old.\n";
        return ChangelogLog::insertUnreleasedEntry(
            QString::fromUtf8(md), QStringLiteral("Added"),
            QStringLiteral("- **New one.** (ANTS-9)"));
    };
    const auto topic = insert("");
    ASSERT_TRUE(topic.ok) << topic.error.toStdString();
    EXPECT_FALSE(topic.malformed_section)
        << "a dated topic's prose is not interleaved prose, line " << topic.malformed_line;

    const auto stray = insert("Stray text.\n\n");
    ASSERT_TRUE(stray.ok) << stray.error.toStdString();
    EXPECT_TRUE(stray.malformed_section)
        << "a dated topic above a flat block must not switch the check off";
}

// ANTS-2125 — the handler surfaces the advisory string on a successful
// write into a malformed section, and omits it for a clean one.
TEST(changelog_log_writer, Ants2125MalformedSectionAdvisoryHandler) {
    auto runAdd = [](const char *changelog) -> QJsonObject {
        QTemporaryDir tmp;
        EXPECT_TRUE(tmp.isValid());
        writeFile(clPath(tmp.path()), QByteArray(changelog));
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("op")]         = QStringLiteral("add");
        req[QStringLiteral("summary")]    = QStringLiteral("Fresh entry.");
        req[QStringLiteral("kind")]       = QStringLiteral("feature");
        return rc.cmdChangelogLog(req).object();
    };

    const QJsonObject badResp = runAdd(kMalformedChangelog);
    ASSERT_TRUE(badResp.value(QStringLiteral("ok")).toBool())
        << "advisory is non-blocking — the write still succeeds";
    EXPECT_FALSE(badResp.value(QStringLiteral("advisory")).toString().isEmpty())
        << "a malformed Unreleased section must surface an advisory";

    const QJsonObject cleanResp = runAdd(kChangelog);
    ASSERT_TRUE(cleanResp.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(cleanResp.contains(QStringLiteral("advisory")))
        << "a clean section must not carry an advisory";
}

// ANTS-3416 — a feature-grouped `## [Unreleased]` (dated `### ` topics +
// `**Bold**` category runs) is REFUSED at the pure helper with
// `feature_grouped_section`, while a flat category layout (clean OR the
// ANTS-2125 messy shape, both carrying canonical `### ` headings) is not.
TEST(changelog_log_writer, Ants3416FeatureGroupedRefusalHelper) {
    const auto grouped = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kFeatureGroupedChangelog), QStringLiteral("Fixed"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    EXPECT_FALSE(grouped.ok) << "a feature-grouped section must be refused";
    EXPECT_EQ(grouped.code, QStringLiteral("feature_grouped_section"));
    EXPECT_TRUE(contains(grouped.error.toStdString(), "line 5"))
        << "the refusal names the first dated-topic heading line";
    EXPECT_TRUE(grouped.markdown.isEmpty())
        << "a refusal must not produce a rewritten body";

    const auto flat = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kChangelog), QStringLiteral("Fixed"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    EXPECT_TRUE(flat.ok) << flat.error.toStdString();

    // A flat-but-messy section (canonical `### ` headings + stray prose)
    // stays the ANTS-2125 non-blocking advisory, NOT a refusal.
    const auto malformed = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kMalformedChangelog), QStringLiteral("Added"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    EXPECT_TRUE(malformed.ok)
        << "a flat category layout must never be mistaken for feature-grouped";
    EXPECT_TRUE(malformed.malformed_section);
}

// ANTS-4946 — a section of dated topics with no bold run is feature-grouped
// too. Before the fix the detector wanted a bold run, so the flat writer
// created `### Fixed` at the section END, below every dated topic.
TEST(changelog_log_writer, Ants4946DatedSectionWithoutBoldRunIsRefused) {
    const auto dated = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kDatedProseOnlyChangelog), QStringLiteral("Fixed"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    EXPECT_FALSE(dated.ok) << "a dated section must be refused, bold run or not";
    EXPECT_EQ(dated.code, QStringLiteral("feature_grouped_section"));
    EXPECT_TRUE(contains(dated.error.toStdString(), "line 5"))
        << "the refusal names the first dated-topic heading line";
    EXPECT_TRUE(dated.markdown.isEmpty());

    // A non-canonical, UNDATED heading with prose and no bold run is not
    // evidence of a dated layout, so it still takes the flat insert.
    const auto undated = ChangelogLog::insertUnreleasedEntry(
        QStringLiteral("# Changelog\n\n## [Unreleased]\n\n### Notes\n\n"
                       "Some prose.\n\n## [0.1.0] - 2026-01-01\n\n- old.\n"),
        QStringLiteral("Fixed"), QStringLiteral("- **New one.** (ANTS-9)"));
    EXPECT_TRUE(undated.ok) << undated.error.toStdString();
}

// ANTS-4563 — one shape test, and the MIXED section that fell between two.
//
// `firstFeatureGroupedTopicLine` is a PRESENCE test: one canonical `### `
// heading anywhere declassifies the whole section, so op:add's
// `feature_grouped_section` refusal never fired on a dated-led section with a
// legacy flat tail. The flat insert then found a category heading IN that tail
// and appended there — measured on Vestige at ~10,900 lines below the newest
// entry, reported ok:true. The subsection guard (ANTS-4562) is an ORDER test
// and tolerates the same section. One shape, two classifiers, opposite answers.
TEST(changelog_log_writer, Ants4563ClassifyUnreleasedReadsOrderNotPresence) {
    const auto mixed =
        ChangelogLog::classifyUnreleased(QString::fromUtf8(kMixedChangelog));
    EXPECT_TRUE(mixed.unreleasedFound);
    EXPECT_EQ(mixed.datedTopicLine, 5);
    EXPECT_EQ(mixed.flatCategoryLine, 9);
    EXPECT_EQ(mixed.datedCount, 1);
    EXPECT_EQ(mixed.flatCount, 2);
    EXPECT_TRUE(mixed.mixed);
    EXPECT_TRUE(mixed.datedLeads)
        << "a dated topic ABOVE the first flat heading is dated-led: the top "
           "insert lands among its own kind and never touches the tail";

    // A flat section: no dated topic, so nothing leads and nothing is mixed.
    const auto flat =
        ChangelogLog::classifyUnreleased(QString::fromUtf8(kChangelog));
    EXPECT_TRUE(flat.unreleasedFound);
    EXPECT_EQ(flat.datedTopicLine, -1);
    EXPECT_GT(flat.flatCategoryLine, 0);
    EXPECT_FALSE(flat.datedLeads);
    EXPECT_FALSE(flat.mixed);

    // No `## [Unreleased]` at all is its own answer, not a flat section.
    const auto none = ChangelogLog::classifyUnreleased(
        QStringLiteral("# Changelog\n\n## [0.1.0] - 2026-01-01\n"));
    EXPECT_FALSE(none.unreleasedFound);
    EXPECT_FALSE(none.datedLeads);
}

// The flat insert must REFUSE a dated-led section rather than bury the entry in
// its tail. Refused in the engine so no direct caller can bury one; op:"add"
// and op:"add_batch" both route a mixed section to the top instead.
TEST(changelog_log_writer, Ants4563FlatInsertRefusesAMixedSection) {
    const auto mixed = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kMixedChangelog), QStringLiteral("Fixed"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    EXPECT_FALSE(mixed.ok)
        << "the flat insert would land at line " << mixed.line
        << ", inside the legacy tail";
    EXPECT_EQ(mixed.code, QStringLiteral("mixed_section"));
    EXPECT_TRUE(mixed.markdown.isEmpty())
        << "a refusal must not produce a rewritten body";
    EXPECT_TRUE(contains(mixed.error.toStdString(), "add_subsection"))
        << "the refusal must name the route that works: "
        << mixed.error.toStdString();

    // A purely flat section is untouched by the new guard.
    const auto flat = ChangelogLog::insertUnreleasedEntry(
        QString::fromUtf8(kChangelog), QStringLiteral("Fixed"),
        QStringLiteral("- **New one.** (ANTS-9)"));
    EXPECT_TRUE(flat.ok) << flat.error.toStdString();
}

// And op:"add" still WRITES on a mixed section — routed to the dated-topic form
// at the TOP, which is what the user decided (2026-09-07). Refusing outright
// was rejected: the previous remedy text pointed callers at op:add in the first
// place, and that loop is what buried the entries.
TEST(changelog_log_writer, Ants4563AddRoutesAMixedSectionToTheTop) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kMixedChangelog)));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add");
    req[QStringLiteral("summary")]    = QStringLiteral("Routed entry.");
    req[QStringLiteral("category")]   = QStringLiteral("Fixed");
    req[QStringLiteral("id")]         = QStringLiteral("ANTS-4563");
    const QJsonObject out =
        rc.cmdChangelogLog(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson(QJsonDocument::Compact).toStdString();
    EXPECT_TRUE(out.value(QStringLiteral("routed_to_subsection")).toBool())
        << "a routed write must SAY it changed shape, or the caller cannot "
           "tell it from a flat insert";

    const std::string md = readFileStd(clPath(tmp.path()));
    const size_t entry  = md.find("Routed entry.");
    const size_t dated  = md.find("### 2026-09-01 Fixed");
    const size_t flatly = md.find("### Added");
    ASSERT_NE(entry, std::string::npos) << md;
    ASSERT_NE(flatly, std::string::npos);
    EXPECT_LT(entry, dated)
        << "the entry must land above the newest dated topic, not in the tail";
    EXPECT_LT(entry, flatly)
        << "the entry must land above the legacy flat tail";

    // The section stays dated-led, so the next add_subsection is still allowed.
    // A flat heading written at the top would have flipped that and disabled
    // the other write path for good — the ANTS-4356 failure, mirrored.
    const auto after = ChangelogLog::classifyUnreleased(
        QString::fromUtf8(md.c_str()));
    EXPECT_TRUE(after.datedLeads)
        << "the routed write must not put a flat heading above the topics";
}

// ANTS-5098 — op:"add_batch" routes a mixed section exactly as op:"add" does,
// rather than skipping every entry as mixed_section. The batch still reads in
// input order, and each routed entry says it changed shape.
TEST(changelog_log_writer, Ants5098AddBatchRoutesAMixedSectionToTheTop) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kMixedChangelog)));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add_batch");
    QJsonArray entries;
    {
        QJsonObject first;
        first[QStringLiteral("summary")]  = QStringLiteral("First routed.");
        first[QStringLiteral("category")] = QStringLiteral("Fixed");
        first[QStringLiteral("id")]       = QStringLiteral("ANTS-9001");
        entries.append(first);
        QJsonObject second;
        second[QStringLiteral("summary")]  = QStringLiteral("Second routed.");
        second[QStringLiteral("category")] = QStringLiteral("Added");
        second[QStringLiteral("body")]     = QStringLiteral("Its prose.");
        entries.append(second);
    }
    req[QStringLiteral("entries")] = entries;
    const QJsonObject out = rc.cmdChangelogLog(req).object();
    const std::string env =
        QJsonDocument(out).toJson(QJsonDocument::Compact).toStdString();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool()) << env;
    EXPECT_EQ(out.value(QStringLiteral("applied_count")).toInt(), 2) << env;
    EXPECT_TRUE(out.value(QStringLiteral("skipped")).toArray().isEmpty())
        << "a mixed section must route, not skip: " << env;

    const QJsonArray applied = out.value(QStringLiteral("applied")).toArray();
    ASSERT_EQ(applied.size(), 2) << env;
    for (const auto &v : applied) {
        const QJsonValue routed =
            v.toObject().value(QStringLiteral("routed_to_subsection"));
        EXPECT_TRUE(routed.isBool()) << env;
        EXPECT_TRUE(routed.toBool()) << env;
    }

    const std::string md = readFileStd(clPath(tmp.path()));
    const size_t first  = md.find("First routed. (ANTS-9001)");
    const size_t second = md.find("Second routed.");
    const size_t dated  = md.find("### 2026-09-01 Fixed");
    const size_t flatly = md.find("### Added");
    ASSERT_NE(first, std::string::npos) << md;
    ASSERT_NE(second, std::string::npos) << md;
    ASSERT_NE(dated, std::string::npos) << md;
    ASSERT_NE(flatly, std::string::npos) << md;
    EXPECT_LT(first, second) << "the batch must read in input order\n" << md;
    EXPECT_LT(second, dated)
        << "both entries must land above the newest dated topic\n" << md;
    EXPECT_LT(second, flatly) << md;
    EXPECT_TRUE(contains(md, "Its prose.")) << md;

    const auto after = ChangelogLog::classifyUnreleased(
        QString::fromUtf8(md.c_str()));
    EXPECT_TRUE(after.datedLeads)
        << "the routed batch must not put a flat heading above the topics";
}

// ANTS-3416 — the handler propagates the refusal and leaves CHANGELOG.md
// byte-for-byte untouched (the write is skipped on !res.ok).
TEST(changelog_log_writer, Ants3416FeatureGroupedRefusalHandler) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()),
                          QByteArray(kFeatureGroupedChangelog)));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add");
    req[QStringLiteral("summary")]    = QStringLiteral("Fresh entry.");
    req[QStringLiteral("kind")]       = QStringLiteral("fix");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("feature_grouped_section"));
    EXPECT_EQ(readFileStd(clPath(tmp.path())),
              std::string(kFeatureGroupedChangelog))
        << "a refused write must not touch the file";
}

// ANTS-2127 — op:add_from_roadmap must reuse the UNTRUNCATED headline
// (BulletRecord.headlineFull), not the 120-char display cap, so a long
// roadmap headline does not leak a `…` ellipsis into the rendered
// CHANGELOG bold summary.
TEST(changelog_log_writer, Ants2127LongHeadlineNotTruncated) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
    // A headline well over the 120-char display cap (ANTS-1811).
    const QByteArray rm =
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xE2\x9C\x85 [ANTS-0150] **changelog_log surfaces a malformed "
        "section advisory when the active Unreleased section interleaves "
        "non-heading prose between its category blocks and would compound "
        "it.**\n"
        "  **Layman:** plain words for users.\n"
        "  Kind: enhancement.\n";
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), rm));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add_from_roadmap");
    req[QStringLiteral("id")]         = QStringLiteral("ANTS-0150");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const std::string md = readFileStd(clPath(tmp.path()));
    // The full sentence (its tail) survives; no ellipsis leaked.
    EXPECT_TRUE(contains(md, "would compound it.** (ANTS-0150)"))
        << "untruncated headline must render in full; got:\n" << md;
    EXPECT_FALSE(contains(md, "\xE2\x80\xA6"))  // U+2026 horizontal ellipsis
        << "the 120-char display cap leaked a `…` into the CHANGELOG";
}

// ANTS-3723 — `bytes_written` is the ADDED-bytes delta, not the whole file,
// and `file_bytes` carries the size. Same convention as roadmap_log
// (ANTS-3702): identical field names must not mean opposite things across
// two sibling verbs, because the reason a caller trusts either number is
// that the pair agree.
TEST(changelog_log_writer, Ants3723BytesWrittenIsDeltaNotWholeFile) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
    const qint64 before = QFileInfo(clPath(tmp.path())).size();

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add");
    req[QStringLiteral("category")]   = QStringLiteral("Fixed");
    req[QStringLiteral("summary")]    = QStringLiteral("A short new entry.");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const qint64 after = QFileInfo(clPath(tmp.path())).size();
    const qint64 written =
        static_cast<qint64>(resp.value(QStringLiteral("bytes_written")).toDouble());
    const qint64 fileBytes =
        static_cast<qint64>(resp.value(QStringLiteral("file_bytes")).toDouble());
    EXPECT_EQ(written, after - before)
        << "bytes_written must be what this op ADDED";
    EXPECT_EQ(fileBytes, after);
    EXPECT_LT(written, before)
        << "a short entry reported as the whole file is the ANTS-3723 defect";
}

// INV-8 — contract + descriptor surface (source-scrape).
TEST(changelog_log_writer, Inv8ContractAndDescriptor) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const std::string mw = ants_test::slurpMainWindow();
    expect(contains(ci,
        "if (toolName == QStringLiteral(\"changelog_log\"))      return C::Required;"),
        "INV-8: changelog_log classified Required in callerCwdContractFor");
    expect(contains(ci, "t[\"name\"] = \"changelog_log\";"),
        "INV-8: descriptor registered in tools/list");
    // The op-enum line itself: the name alone appears in many other places.
    expect(contains(ci, "clOpEnum.append(\"add_from_roadmap\")"),
        "INV-8: descriptor documents the add_from_roadmap op");
    expect(contains(mw, "registerToolProvider(\"changelog_log\""),
        "INV-8: dispatch registered with explicit contract");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-4360 — an explicit `summary` overrides the roadmap headline.
//
// A 📋 bullet names the DEFECT, because that is what a planned bullet is for.
// Copied verbatim under `### Fixed` it reads as if the bug is still present —
// present tense, no "fixed" / "no longer" — and `Kind: fix` bullets are the
// common case for this op, so that was the majority path. It failed quietly:
// the verb reported ok and the category routing was correct, so nothing
// prompted a re-read, and callers hand-edited the rendered line straight
// after the write — the exact round-trip this op exists to remove.
//
// `body` could already be overridden; `summary` was documented as ignored,
// which is what forced the hand-edit.
TEST(changelog_log_writer, Ants4360SummaryOverridesTheRoadmapHeadline) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapBody()));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("add_from_roadmap");
    req[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
    req[QStringLiteral("summary")]    =
        QStringLiteral("The thing is done now.");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const std::string md = readFileStd(clPath(tmp.path()));
    EXPECT_TRUE(contains(md, "- **The thing is done now.** (ANTS-0042)"))
        << "the caller's summary must win — otherwise every Fixed entry needs "
           "a hand-edit immediately after the write";
    EXPECT_FALSE(contains(md, "- **Did the thing.** (ANTS-0042)"))
        << "the roadmap headline must NOT also be written";

    // What the caller has no reason to restate still comes from the roadmap:
    // the category (derived from Kind:) and the id.
    EXPECT_EQ(resp.value(QStringLiteral("category")).toString(),
              QStringLiteral("Added"))
        << "category still inherited from the bullet's Kind:";
    // And the Layman line is still reused when no `body` is given — the
    // override is per field, not all-or-nothing.
    EXPECT_TRUE(contains(md, "It now does the thing for you."));
}

// ANTS-5098 — the summary override takes op:"add"'s ANTS-4629 guard. Without
// it a pre-rendered override was wrapped a second time and reported ok:true.
TEST(changelog_log_writer, Ants5098SummaryOverrideRefusesAPreRenderedSummary) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
    ASSERT_TRUE(writeFile(rmPath(tmp.path()), roadmapBody()));
    const std::string before = readFileStd(clPath(tmp.path()));

    const auto fromRoadmap = [&](const QString &summary) {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("op")]         = QStringLiteral("add_from_roadmap");
        req[QStringLiteral("id")]         = QStringLiteral("ANTS-0042");
        req[QStringLiteral("summary")]    = summary;
        return rc.cmdChangelogLog(req).object();
    };

    for (const QString &bad : {QStringLiteral("**Already bold.**"),
                               QStringLiteral("Done now. (ANTS-0042)")}) {
        const QJsonObject r = fromRoadmap(bad);
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool())
            << bad.toStdString() << " was accepted";
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_summary"))
            << bad.toStdString();
        EXPECT_EQ(readFileStd(clPath(tmp.path())), before)
            << "a refused override must write nothing: " << bad.toStdString();
    }
}

// ANTS-4363 — op:"release" closes [Unreleased] into a version block.
//
// The verb covered every way of putting an entry IN and no way of closing, so
// the one edit every release makes was done by hand on a file the verb
// otherwise owns. It lands at the highest-stakes moment: a project whose
// release workflow greps `^## \[<version>\]` to extract release notes
// publishes an EMPTY body when a hand-typed heading is a character out.
TEST(changelog_log_writer, Ants4363CloseUnreleasedIntoAVersionBlock) {
    const QString before = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **A thing.** (PROJ-1)\n\n"
        "## [0.1.0] - 2026-01-01\n\n"
        "- old.\n");

    const auto r = ChangelogLog::closeUnreleased(
        before, QStringLiteral("0.2.0"), QStringLiteral("2026-08-14"));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    const std::string md = r.markdown.toStdString();

    EXPECT_EQ(r.heading, QStringLiteral("## [0.2.0] - 2026-08-14"));
    EXPECT_TRUE(contains(md, "## [0.2.0] - 2026-08-14"));
    EXPECT_TRUE(contains(md, "## [Unreleased]"))
        << "a fresh empty Unreleased must be opened, or the next entry has "
           "nowhere to go";
    EXPECT_LT(md.find("## [Unreleased]"), md.find("## [0.2.0]"))
        << "newest-first: the fresh section sits ABOVE the closed one";
    EXPECT_LT(md.find("## [0.2.0]"), md.find("## [0.1.0]"));
    // The entry travelled with the version, not with [Unreleased].
    EXPECT_LT(md.find("## [0.2.0]"), md.find("- **A thing.** (PROJ-1)"));

    // The closed body comes back, because a caller wants release notes now.
    EXPECT_TRUE(r.released_body.contains(QStringLiteral("- **A thing.**")));
    EXPECT_FALSE(r.released_body.startsWith(QLatin1Char('\n')))
        << "bracketing blanks are trimmed — this gets pasted verbatim";

    // Re-cutting the same version refuses: two `## [0.2.0]` blocks would leave
    // a notes-extraction grep unable to choose.
    const auto again = ChangelogLog::closeUnreleased(
        r.markdown, QStringLiteral("0.2.0"), QStringLiteral("2026-08-15"));
    EXPECT_FALSE(again.ok);
    EXPECT_EQ(again.code, QStringLiteral("version_exists"));

    // And cutting the now-empty section refuses too — a version block with no
    // entries is worse than no release.
    const auto empty = ChangelogLog::closeUnreleased(
        r.markdown, QStringLiteral("0.3.0"), QStringLiteral("2026-08-15"));
    EXPECT_FALSE(empty.ok);
    EXPECT_EQ(empty.code, QStringLiteral("nothing_to_release"));

    // A version carrying its own brackets refuses rather than producing
    // `## [[0.4.0]]`, which the grep would miss.
    const auto bracketed = ChangelogLog::closeUnreleased(
        before, QStringLiteral("[0.4.0]"), QStringLiteral("2026-08-15"));
    EXPECT_FALSE(bracketed.ok);
    EXPECT_EQ(bracketed.code, QStringLiteral("bad_args"));
}

// ANTS-5484 — a versionless project closes [Unreleased] under `## <date>`
// (changelog-format.md § 4.1). A second close the same day merges into that
// day's section category by category, new bullets first, rather than
// refusing — decided by the user 2026-09-27.
TEST(changelog_log_writer, Ants5484DatedCloseAndSameDayMerge) {
    const QString before = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Fixed\n\n"
        "- **First fix.** (PROJ-1)\n\n"
        "## 2026-09-20\n\n"
        "### Added\n\n"
        "- older.\n");

    const auto r = ChangelogLog::closeUnreleasedDated(
        before, QStringLiteral("2026-09-27"));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.heading, QStringLiteral("## 2026-09-27"));
    EXPECT_FALSE(r.merged);
    std::string md = r.markdown.toStdString();
    EXPECT_LT(md.find("## [Unreleased]"), md.find("## 2026-09-27"));
    EXPECT_LT(md.find("## 2026-09-27"), md.find("- **First fix.**"));
    EXPECT_LT(md.find("- **First fix.**"), md.find("## 2026-09-20"));
    EXPECT_TRUE(r.released_body.contains(QStringLiteral("First fix")));

    // Same day again: new entries in an existing and a missing category.
    QString second = r.markdown;
    second.replace(QStringLiteral("## [Unreleased]\n"),
                   QStringLiteral("## [Unreleased]\n\n"
                                  "### Fixed\n\n"
                                  "- **Second fix.** (PROJ-3)\n\n"
                                  "### Added\n\n"
                                  "- **New thing.** (PROJ-2)\n"));
    const auto m = ChangelogLog::closeUnreleasedDated(
        second, QStringLiteral("2026-09-27"));
    ASSERT_TRUE(m.ok) << m.error.toStdString();
    EXPECT_TRUE(m.merged);
    md = m.markdown.toStdString();
    const auto day = md.find("## 2026-09-27");
    ASSERT_NE(day, std::string::npos);
    EXPECT_EQ(md.find("## 2026-09-27", day + 1), std::string::npos)
        << "a merge must not write a second heading for the day";
    const auto unrel = md.find("## [Unreleased]");
    EXPECT_LT(unrel, day);
    EXPECT_EQ(md.find("### ", unrel), md.find("### ", day))
        << "the merged entries left [Unreleased] empty";
    // § 4.2 order inside the day: Added before Fixed; new bullets first.
    EXPECT_LT(md.find("### Added", day), md.find("### Fixed", day));
    EXPECT_LT(md.find("- **New thing.**"), md.find("### Fixed", day));
    EXPECT_LT(md.find("- **Second fix.**"), md.find("- **First fix.**"));
    EXPECT_LT(md.find("- **First fix.**"), md.find("## 2026-09-20"));
    EXPECT_EQ(md.find("### Added", day), md.rfind("### Added", md.find("## 2026-09-20")))
        << "one Added block for the day";

    // Refusals: a malformed date, an empty section, prose outside a category.
    EXPECT_EQ(ChangelogLog::closeUnreleasedDated(before, QStringLiteral("27/09/2026")).code,
              QStringLiteral("bad_args"));
    EXPECT_EQ(ChangelogLog::closeUnreleasedDated(m.markdown, QStringLiteral("2026-09-27")).code,
              QStringLiteral("nothing_to_release"));
    QString prose = r.markdown;
    prose.replace(QStringLiteral("## [Unreleased]\n"),
                  QStringLiteral("## [Unreleased]\n\nLoose prose.\n"));
    EXPECT_EQ(ChangelogLog::closeUnreleasedDated(prose, QStringLiteral("2026-09-27")).code,
              QStringLiteral("merge_unsupported"));
}

// ANTS-6145 (L36-F6) — a heading's category is matched case-insensitively
// wherever the writer orders or merges by it, as the target match already is.
TEST(changelog_log_writer, Ants6145LowerCaseCategoryHeadingIsOrderedAndMerged) {
    const QString lower = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### fixed\n\n"
        "- **A fix.** (PROJ-1)\n\n"
        "## 2026-09-20\n\n"
        "### Fixed\n\n"
        "- older.\n");

    // Insert: a missing Changed goes above `### fixed`, not below it.
    const auto ins = ChangelogLog::insertUnreleasedEntry(
        lower, QStringLiteral("Changed"), QStringLiteral("- **A change.**"));
    ASSERT_TRUE(ins.ok) << ins.error.toStdString();
    const std::string im = ins.markdown.toStdString();
    EXPECT_LT(im.find("### Changed"), im.find("### fixed"));

    // Same-day merge: `### fixed` joins the day's `### Fixed`.
    const auto m = ChangelogLog::closeUnreleasedDated(
        lower, QStringLiteral("2026-09-20"));
    ASSERT_TRUE(m.ok) << m.code.toStdString() << ": " << m.error.toStdString();
    EXPECT_TRUE(m.merged);
    const std::string mm = m.markdown.toStdString();
    const auto day = mm.find("## 2026-09-20");
    EXPECT_EQ(mm.find("### ", day), mm.rfind("### Fixed"))
        << "one Fixed block for the day";
    EXPECT_LT(mm.find("- **A fix.**"), mm.find("- older."));

    // Dated merge into a day holding a lower-case heading: Added goes above it.
    const QString dayLower = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **New.** (PROJ-2)\n\n"
        "## 2026-09-20\n\n"
        "### fixed\n\n"
        "- older.\n");
    const auto d = ChangelogLog::closeUnreleasedDated(
        dayLower, QStringLiteral("2026-09-20"));
    ASSERT_TRUE(d.ok) << d.error.toStdString();
    const std::string dm = d.markdown.toStdString();
    EXPECT_LT(dm.find("### Added", dm.find("## 2026-09-20")), dm.find("### fixed"));
}

// ANTS-5484 — the verb takes `dated:true`, echoes `merged`, and refuses a
// version alongside it rather than choosing one of the two.
TEST(changelog_log_writer, Ants5484DatedReleaseThroughTheVerb) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("release");
    req[QStringLiteral("dated")]      = true;
    req[QStringLiteral("date")]       = QStringLiteral("2026-09-27");
    req[QStringLiteral("version")]    = QStringLiteral("1.0.0");
    QJsonObject resp = rc.cmdChangelogLog(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));

    req.remove(QStringLiteral("version"));
    resp = rc.cmdChangelogLog(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("heading")).toString(),
              QStringLiteral("## 2026-09-27"));
    EXPECT_FALSE(resp.value(QStringLiteral("merged")).toBool(true));
    EXPECT_FALSE(resp.contains(QStringLiteral("version")));
    EXPECT_TRUE(contains(readFileStd(clPath(tmp.path())), "\n## 2026-09-27\n"));
}


// ANTS-4475 — changelog_log accepts roadmap_log's spelling of the same act.
//
// The mirror of the alias on the roadmap side. These two verbs are siblings
// that append an entry to a Markdown record, and they named the op
// differently: `add` here, `append` there. Each already took a batch variant
// under the other's stem (add_batch / append_batch), which is precisely what
// makes the cross-spelling the one a caller reaches for.
//
// The alias runs before the op validation, so the canonical name is what every
// downstream branch and every refusal message sees — the alias is a way in,
// not a second vocabulary.
// ANTS-4561 — op:"release" echoes the closed section so a caller has its
// release notes without re-reading the file. On the projects that most need
// this verb that section is enormous: a big `[Unreleased]` is the SYMPTOM of a
// project that has been skipping the promotion step, and one measured at
// ~11,100 lines returned 621,306 characters on a single line — over the
// tool-result ceiling, so the one changelog edit every release makes could not
// be performed by the verb that owns it. dry_run was no escape: it renders the
// same body.
//
// Capped by default rather than behind a flag, because the callers who hit
// this are exactly the ones who do not know to ask — and ANNOUNCED, so a
// clipped body can never be mistaken for the whole section.
TEST(changelog_log_writer, Ants4561ReleasedBodyIsCappedAndSaysSo) {
    auto runRelease = [](int entries, int maxBodyBytes) -> QJsonObject {
        QByteArray cl = "# Changelog\n\n## [Unreleased]\n\n### Added\n\n";
        for (int i = 0; i < entries; ++i)
            cl += QByteArray("- **Entry number ") + QByteArray::number(i) +
                  ", carrying enough prose to make the section large.**\n";
        cl += "\n";
        QTemporaryDir tmp;
        EXPECT_TRUE(tmp.isValid());
        writeFile(clPath(tmp.path()), cl);
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("op")]         = QStringLiteral("release");
        req[QStringLiteral("version")]    = QStringLiteral("1.2.3");
        if (maxBodyBytes >= 0)
            req[QStringLiteral("max_body_bytes")] = maxBodyBytes;
        return rc.cmdChangelogLog(req).object();
    };

    // A section far over the default cap.
    const QJsonObject big = runRelease(400, -1);
    ASSERT_TRUE(big.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(big).toJson().toStdString();
    EXPECT_TRUE(big.value(QStringLiteral("released_body_truncated")).toBool())
        << "an oversized body must be capped, not returned whole";
    const QString body = big.value(QStringLiteral("released_body")).toString();
    EXPECT_LT(body.toUtf8().size(), 20000)
        << "the cap must actually bind";
    EXPECT_TRUE(body.contains(QStringLiteral("read_region")))
        << "a truncated body must name how to read the whole section: "
        << body.right(300).toStdString();
    EXPECT_GT(big.value(QStringLiteral("released_body_bytes")).toInt(),
              body.toUtf8().size())
        << "the caller must be told the true size it did not receive";

    // A normal release is untouched and says nothing.
    const QJsonObject small = runRelease(3, -1);
    ASSERT_TRUE(small.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(small.contains(QStringLiteral("released_body_truncated")))
        << "an ordinary section must be byte-identical to before";
    EXPECT_TRUE(small.value(QStringLiteral("released_body")).toString()
                    .contains(QStringLiteral("Entry number 1")));

    // The off switch: 0 means no cap.
    const QJsonObject uncapped = runRelease(400, 0);
    ASSERT_TRUE(uncapped.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(uncapped.contains(QStringLiteral("released_body_truncated")))
        << "max_body_bytes:0 is the documented opt-out";

    // ANTS-7075 — a size moved into the allowed range is reported; one used
    // as given is not.
    const QString key = QStringLiteral("max_body_bytes_effective");
    EXPECT_EQ(runRelease(3, 10).value(key).toInt(), 2000);
    EXPECT_EQ(runRelease(3, 5000000).value(key).toInt(), 1048576);
    for (const int given : {-1, 0, 2000, 5000})
        EXPECT_FALSE(runRelease(3, given).contains(key)) << given;
}

TEST(changelog_log_writer, Ants4475OpAliasAcceptsTheSiblingSpelling) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("append");
    req[QStringLiteral("summary")]    = QStringLiteral("Filed under append.");
    req[QStringLiteral("kind")]       = QStringLiteral("feature");
    req[QStringLiteral("id")]         = QStringLiteral("ANTS-4475");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << "ANTS-4475: `append` is roadmap_log's spelling of this same act "
           "and must not be refused; got code="
        << resp.value(QStringLiteral("code")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("category")).toString(),
              QStringLiteral("Added"));

    const std::string md = readFileStd(clPath(tmp.path()));
    EXPECT_TRUE(contains(md, "- **Filed under append.** (ANTS-4475)"))
        << "the alias must reach the same writer, not merely pass validation";

    // A genuinely unknown op is still refused, so the alias widened the door
    // by exactly two names rather than removing the lock.
    QJsonObject bogus = req;
    bogus[QStringLiteral("op")] = QStringLiteral("appendish");
    const QJsonObject refused = rc.cmdChangelogLog(bogus).object();
    EXPECT_FALSE(refused.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(refused.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode"));   // ANTS-6771
    EXPECT_NE(refused.value(QStringLiteral("error")).toString()
                  .indexOf(QStringLiteral("\"add\"")), -1)
        << "the refusal keeps naming the CANONICAL form, so a caller learns "
           "`add` rather than the alias it happened to try";
}

// ANTS-4833 — op:"release" must report the DATE it stamped.
//
// The heading date is what a release-notes grep keys on, and it is the one
// field of the release path a caller cannot predict: omitted, it defaults to
// the server's today. So the dry run previewed everything except the value
// worth previewing, and a caller asking for it got `date` back in
// fields_unmatched. Reported from Games_Hub, confirmed there by the verb's
// own reporting rather than inferred.
//
// Pinned on the resolver because that is where the default is applied; the
// verb copies the field into its envelope on both the dry run and the write.
TEST(changelog_log_writer, Ants4833ReleaseReportsTheDateItStamped) {
    const QString before = QString::fromUtf8(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **A thing.** (PROJ-1)\n");

    // Supplied date: echoed verbatim, so a caller can confirm what it asked
    // for was used rather than silently normalised.
    const auto given = ChangelogLog::closeUnreleased(
        before, QStringLiteral("0.2.0"), QStringLiteral("2026-08-14"));
    ASSERT_TRUE(given.ok) << given.error.toStdString();
    EXPECT_EQ(given.date, QStringLiteral("2026-08-14"));

    // Omitted date: the resolved default, not an empty string. This is the
    // case the report is about — the caller cannot compute it, because it is
    // the server's clock that decides.
    const auto today = ChangelogLog::closeUnreleased(
        before, QStringLiteral("0.2.0"));
    ASSERT_TRUE(today.ok) << today.error.toStdString();
    EXPECT_FALSE(today.date.isEmpty())
        << "an omitted date must come back resolved, not blank";
    EXPECT_TRUE(today.heading.endsWith(today.date))
        << "the reported date must be the one in the heading, or it answers "
           "a different question than the caller asked";
}

// --------------------------------------------------------------- ANTS-4888 --
//
// ANTS-4360 made `summary` override the cited bullet's headline, and the
// schema went on saying "Ignored under add_from_roadmap (the ROADMAP headline
// is used)". A reporting session read that, believed it, and hand-edited
// CHANGELOG.md after the write — which is exactly the round-trip this op
// exists to remove. The behaviour was tested; the description was not.
//
// The pairing is the point: Ants4360SummaryOverridesTheRoadmapHeadline above
// pins what the code DOES, and this pins that the schema does not tell callers
// the opposite.

TEST(changelog_log_writer, Ants4888SchemaDoesNotCallSummaryIgnored) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(ci.empty());

    EXPECT_EQ(ci.find("Ignored under add_from_roadmap"), std::string::npos)
        << "the schema tells callers `summary` is ignored under "
           "add_from_roadmap, which ANTS-4360 made false";

    // And says what it does instead, so the correction cannot be reverted to
    // silence rather than to the truth.
    EXPECT_NE(ci.find("it OVERRIDES the cited bullet's"), std::string::npos)
        << "the schema no longer states that `summary` overrides the headline";
}

// ANTS-5108 — a section holding only headings or a comment has nothing to
// release. Any non-blank line counted, so a lone `### Added` or a placeholder
// comment let release cut an empty version block, on both release paths.
TEST(changelog_log_writer, Ants5108HeadingOnlySectionIsNothingToRelease) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Added\n\n<!-- placeholder -->\n\n"
        "## [0.1.0] - 2026-01-01\n\n- old.\n");
    const auto versioned = ChangelogLog::closeUnreleased(
        md, QStringLiteral("0.2.0"), QStringLiteral("2026-10-02"));
    EXPECT_FALSE(versioned.ok);
    EXPECT_EQ(versioned.code, QStringLiteral("nothing_to_release"));
    const auto dated = ChangelogLog::closeUnreleasedDated(
        md, QStringLiteral("2026-10-02"));
    EXPECT_FALSE(dated.ok);
    EXPECT_EQ(dated.code, QStringLiteral("nothing_to_release"));
}

// ANTS-6624 — a paragraph wrapped whole in parentheses is a placeholder note,
// as the skeleton's empty [Unreleased] carries, so it releases nothing. An
// entry beside it still releases.
TEST(changelog_log_writer, Ants6624PlaceholderNoteIsNothingToRelease) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n"
        "(Nothing yet. Scaffolding is not a release — the first dated section\n"
        "appears once something has actually shipped.)\n\n"
        "## [0.1.0] - 2026-01-01\n\n- old.\n");
    const auto versioned = ChangelogLog::closeUnreleased(
        md, QStringLiteral("0.2.0"), QStringLiteral("2026-10-02"));
    EXPECT_FALSE(versioned.ok);
    EXPECT_EQ(versioned.code, QStringLiteral("nothing_to_release"));
    const auto dated = ChangelogLog::closeUnreleasedDated(
        md, QStringLiteral("2026-10-02"));
    EXPECT_FALSE(dated.ok);
    EXPECT_EQ(dated.code, QStringLiteral("nothing_to_release"));

    QString withEntry = md;
    withEntry.replace(QStringLiteral("shipped.)\n"),
                      QStringLiteral("shipped.)\n\n### Added\n\n- **A thing.**\n"));
    EXPECT_TRUE(ChangelogLog::closeUnreleased(
        withEntry, QStringLiteral("0.2.0"), QStringLiteral("2026-10-02")).ok);
}

// ANTS-5388 — release always wrote ` - ` before the date. A file whose
// headings use ` — ` got a mismatched heading and a different anchor, which
// AppStream detail links depend on. The newest dated heading sets the style;
// a file with none keeps ` - `.
TEST(changelog_log_writer, Ants5388ReleaseMatchesExistingDashStyle) {
    const QString body = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Added\n\n- **New.** (P-2)\n\n");
    const auto emDash = ChangelogLog::closeUnreleased(
        body + QStringLiteral("## [0.1.0] — 2026-01-01\n\n- old.\n"
                              "## [0.0.1] - 2025-01-01\n\n- older.\n"),
        QStringLiteral("0.2.0"), QStringLiteral("2026-10-02"));
    ASSERT_TRUE(emDash.ok) << emDash.error.toStdString();
    EXPECT_EQ(emDash.heading, QStringLiteral("## [0.2.0] — 2026-10-02"));
    EXPECT_TRUE(emDash.markdown.contains(
        QStringLiteral("\n## [0.2.0] — 2026-10-02\n")));

    const auto enDash = ChangelogLog::closeUnreleased(
        body + QStringLiteral("## [0.1.0] – 2026-01-01\n\n- old.\n"),
        QStringLiteral("0.2.0"), QStringLiteral("2026-10-02"));
    ASSERT_TRUE(enDash.ok) << enDash.error.toStdString();
    EXPECT_EQ(enDash.heading, QStringLiteral("## [0.2.0] – 2026-10-02"));

    const auto none = ChangelogLog::closeUnreleased(
        body, QStringLiteral("0.2.0"), QStringLiteral("2026-10-02"));
    ASSERT_TRUE(none.ok) << none.error.toStdString();
    EXPECT_EQ(none.heading, QStringLiteral("## [0.2.0] - 2026-10-02"));
}

// ANTS-5108 — the writer finds a `### ` heading the way the reader does:
// at column 0 and outside a code fence (ChangelogQuery::parse). It used to
// match a trimmed line and ignore fences, so an indented or fenced
// `### Added` inside a bullet became an insert target. The reader is the
// oracle: the new entry must parse under the category it was written to.
namespace {
QString categoryOfEntry(const QString &md, const QString &needle) {
    const auto parsed = ChangelogQuery::parse(md, QStringLiteral("ANTS"));
    for (const auto &e : parsed.entries)
        if (e.text.contains(needle)) return e.category;
    return QStringLiteral("<not found>");
}
}  // namespace

TEST(changelog_log_writer, Ants5108IndentedHeadingIsNotAnInsertTarget) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Fixed\n\n"
        "- **A fix.** (ANTS-0002)\n  ### Added\n\n"
        "## [0.1.0] - 2026-01-01\n\n- old.\n");
    const auto r = ChangelogLog::insertUnreleasedEntry(
        md, QStringLiteral("Added"),
        QStringLiteral("- **New added entry.** (ANTS-0009)"));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.created_category);
    EXPECT_EQ(categoryOfEntry(r.markdown, QStringLiteral("New added entry")),
              QStringLiteral("Added"));
}

TEST(changelog_log_writer, Ants5108FencedHeadingIsNotAnInsertTarget) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Fixed\n\n"
        "- **A fix.** (ANTS-0002)\n\n```text\n### Added\n```\n\n"
        "## [0.1.0] - 2026-01-01\n\n- old.\n");
    const auto r = ChangelogLog::insertUnreleasedEntry(
        md, QStringLiteral("Added"),
        QStringLiteral("- **New added entry.** (ANTS-0009)"));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.created_category);
    EXPECT_EQ(categoryOfEntry(r.markdown, QStringLiteral("New added entry")),
              QStringLiteral("Added"));
    // Fenced lines belong to the bullet above them, as the reader has it.
    EXPECT_FALSE(r.malformed_section);
}

TEST(changelog_log_writer, Ants5108NormalizeKeepsAnIndentedHeadingInItsBullet) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Fixed\n\n"
        "- **A fix.** (ANTS-0002)\n  ### Notes\n\n"
        "### Added\n\n- **An addition.** (ANTS-0003)\n\n"
        "## [0.1.0] - 2026-01-01\n\n- old.\n");
    const auto r = ChangelogLog::normalizeUnreleased(md);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.order_before,
              (QStringList{QStringLiteral("Fixed"), QStringLiteral("Added")}));
    EXPECT_TRUE(r.markdown.contains(
        QStringLiteral("- **A fix.** (ANTS-0002)\n  ### Notes\n")));
}

TEST(changelog_log_writer, Ants5108DatedMergeIgnoresAnIndentedHeading) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Fixed\n\n"
        "- **A fix.** (ANTS-0002)\n  ### Notes\n\n"
        "## 2026-10-02\n\n### Fixed\n\n- **Old fix.** (ANTS-0001)\n");
    const auto r = ChangelogLog::closeUnreleasedDated(
        md, QStringLiteral("2026-10-02"));
    ASSERT_TRUE(r.ok) << r.code.toStdString() << ": " << r.error.toStdString();
    EXPECT_TRUE(r.merged);
}

// ANTS-5673 — a fix item's Layman line describes the DEFECT ("it should tell
// you to choose again"), so inherited as the body of a `### Fixed` entry it
// says the bug is live. Pressless hand-corrected two such entries on
// 2026-10-12. Under Fixed, for a fix-kind item, the inherited body is dropped
// and handed back as `layman_body_omitted`; an explicit `body` still wins, and
// a non-fix item keeps inheriting (Ants4360SummaryOverridesTheRoadmapHeadline).
TEST(changelog_log_writer, Ants5673FixedEntryDropsTheDefectLayman) {
    const QByteArray fixRoadmap(
        "# Roadmap\n\n"
        "## Work\n\n"
        "- \xE2\x9C\x85 [ANTS-0043] **The picker ignores a bad choice.**\n"
        "  **Layman:** The picker quietly ignores the choice; it should say so.\n"
        "  Kind: fix.\n"
        "  Source: test.\n");
    const auto run = [&](const QString &body, std::string *md) {
        QTemporaryDir tmp;
        EXPECT_TRUE(tmp.isValid());
        EXPECT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
        EXPECT_TRUE(writeFile(rmPath(tmp.path()), fixRoadmap));
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QStringLiteral("op")]         = QStringLiteral("add_from_roadmap");
        req[QStringLiteral("id")]         = QStringLiteral("ANTS-0043");
        req[QStringLiteral("summary")]    =
            QStringLiteral("The picker now says when a choice is not valid.");
        if (!body.isEmpty()) req[QStringLiteral("body")] = body;
        const QJsonObject resp = rc.cmdChangelogLog(req).object();
        *md = readFileStd(clPath(tmp.path()));
        return resp;
    };

    std::string md;
    const QJsonObject inherited = run(QString(), &md);
    ASSERT_TRUE(inherited.value(QStringLiteral("ok")).toBool())
        << inherited.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(inherited.value(QStringLiteral("category")).toString(),
              QStringLiteral("Fixed"));
    EXPECT_FALSE(contains(md, "quietly ignores the choice"))
        << "the defect's Layman line was written as a Fixed entry's body";
    EXPECT_EQ(inherited.value(QStringLiteral("layman_body_omitted")).toString(),
              QStringLiteral("The picker quietly ignores the choice; it should say so."))
        << "the dropped line must be handed back so the caller can reuse it";

    const QJsonObject given = run(QStringLiteral("It names the valid options."), &md);
    ASSERT_TRUE(given.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(contains(md, "It names the valid options."))
        << "an explicit body still wins";
    EXPECT_FALSE(given.contains(QStringLiteral("layman_body_omitted")))
        << "nothing was omitted when the caller gave a body";
}

// ANTS-5522 — op:"release" takes a `theme` and writes it as the `**Theme:**`
// line under the new version heading, in the same edit. It is part of the
// closed section, so released_body carries it.
TEST(changelog_log_writer, Ants5522ReleaseWritesTheTheme) {
    const QByteArray before(
        "# Changelog\n\n"
        "## [Unreleased]\n\n"
        "### Added\n\n"
        "- **A thing.** (PROJ-1)\n\n"
        "## [0.1.0] - 2026-01-01\n\n"
        "- old.\n");
    RemoteControl rc(nullptr);
    const auto release = [&](const QString &dir, const QJsonValue &theme, bool dated) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = dir;
        req[QStringLiteral("op")]         = QStringLiteral("release");
        req[QStringLiteral("date")]       = QStringLiteral("2026-08-14");
        if (dated) req[QStringLiteral("dated")] = true;
        else       req[QStringLiteral("version")] = QStringLiteral("0.2.0");
        if (!theme.isUndefined()) req[QStringLiteral("theme")] = theme;
        return rc.cmdChangelogLog(req).object();
    };
    const auto fresh = [&](QTemporaryDir &tmp, const QByteArray &content) {
        return tmp.isValid() && writeFile(clPath(tmp.path()), content);
    };

    QTemporaryDir themed;
    ASSERT_TRUE(fresh(themed, before));
    const QJsonObject resp = release(themed.path(), QStringLiteral("  Faster search  "), false);
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("theme")).toString(), QStringLiteral("Faster search"));
    EXPECT_TRUE(contains(readFileStd(clPath(themed.path())),
                         "## [0.2.0] - 2026-08-14\n\n**Theme:** Faster search\n\n### Added\n"));
    EXPECT_TRUE(resp.value(QStringLiteral("released_body")).toString()
                    .startsWith(QStringLiteral("**Theme:** Faster search\n\n### Added")));

    // No theme, no line: the existing behaviour.
    QTemporaryDir plain;
    ASSERT_TRUE(fresh(plain, before));
    ASSERT_TRUE(release(plain.path(), QJsonValue::Undefined, false)
                    .value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(contains(readFileStd(clPath(plain.path())), "**Theme:**"));

    // Refusals, each writing nothing: two lines, a non-string, a section that
    // already carries a Theme line, and the dated form, which has no heading
    // of its own on a same-day merge.
    QByteArray already(before);
    already.replace("### Added", "**Theme:** Typed by hand\n\n### Added");
    const struct { QByteArray content; QJsonValue theme; bool dated; } refused[] = {
        {before, QStringLiteral("one\ntwo"), false},
        {before, 7, false},
        {already, QStringLiteral("Faster search"), false},
        {before, QStringLiteral("Faster search"), true},
    };
    for (const auto &c : refused) {
        QTemporaryDir tmp;
        ASSERT_TRUE(fresh(tmp, c.content));
        EXPECT_EQ(release(tmp.path(), c.theme, c.dated).value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"));
        EXPECT_EQ(readFileStd(clPath(tmp.path())), c.content.toStdString());
    }
}

// ANTS-6264 — op:"release" reports its write as every other op does:
// bytes_written is the size change and file_bytes the file's new size.
TEST(changelog_log_writer, Ants6264ReleaseReportsFileBytes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));
    const qint64 before = QFileInfo(clPath(tmp.path())).size();

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    req[QStringLiteral("op")]         = QStringLiteral("release");
    req[QStringLiteral("version")]    = QStringLiteral("9.9.9");
    req[QStringLiteral("date")]       = QStringLiteral("2026-11-13");
    const QJsonObject resp = rc.cmdChangelogLog(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << resp.value(QStringLiteral("error")).toString().toStdString();
    const qint64 after = QFileInfo(clPath(tmp.path())).size();
    ASSERT_TRUE(resp.contains(QStringLiteral("file_bytes")));
    EXPECT_EQ(resp.value(QStringLiteral("file_bytes")).toInteger(), after);
    EXPECT_EQ(resp.value(QStringLiteral("bytes_written")).toInteger(), after - before);
}

// ANTS-6269 — a capped released_body keeps every whole character that fits.
// The section is two-byte characters only, and the two caps put the cut on a
// character boundary once and inside a character once.
TEST(changelog_log_writer, Ants6269CappedBodyKeepsWholeCharacters) {
    auto runRelease = [](int maxBodyBytes) -> QJsonObject {
        QByteArray cl = "# Changelog\n\n## [Unreleased]\n\n### Added\n\n";
        for (int i = 0; i < 40; ++i)
            cl += "- **" + QString(60, QChar(0xE9)).toUtf8() + "**\n";
        cl += "\n";
        QTemporaryDir tmp;
        EXPECT_TRUE(tmp.isValid());
        writeFile(clPath(tmp.path()), cl);
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")]     = tmp.path();
        req[QStringLiteral("op")]             = QStringLiteral("release");
        req[QStringLiteral("version")]        = QStringLiteral("1.2.3");
        req[QStringLiteral("max_body_bytes")] = maxBodyBytes;
        return rc.cmdChangelogLog(req).object();
    };
    const QByteArray full =
        runRelease(0).value(QStringLiteral("released_body")).toString().toUtf8();
    ASSERT_GT(full.size(), 2100);
    for (int cap : {2000, 2001}) {
        const QJsonObject out = runRelease(cap);
        ASSERT_TRUE(out.value(QStringLiteral("released_body_truncated")).toBool()) << cap;
        const QString body = out.value(QStringLiteral("released_body")).toString();
        const QByteArray head =
            body.left(body.indexOf(QStringLiteral("\n\n... [released_body truncated"))).toUtf8();
        qsizetype want = cap;
        while (want > 0 && (uchar(full.at(want)) & 0xC0) == 0x80) --want;
        EXPECT_EQ(head, full.left(want))
            << "cap " << cap << ": kept " << head.size() << " bytes, expected " << want;
    }
}

namespace {
QByteArray readWholeFile(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
}  // namespace

// ANTS-6468 — changelog_log takes turns on a changelog file. While another
// holder has the file's turn lock, add and add_batch refuse file_busy and
// leave the file as it was; once it is released, add writes.
TEST(changelog_log_writer, Ants6468WritersTakeTurns) {
    ants_test::XdgGuard guard;   // the lock folder sits beside the store
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(clPath(tmp.path()), QByteArray(kChangelog)));

    const int fd = FileTurn::openLock(
        QStringLiteral("file-turns"),
        QFileInfo(clPath(tmp.path())).canonicalFilePath());
    ASSERT_GE(fd, 0);
    ASSERT_EQ(::flock(fd, LOCK_EX | LOCK_NB), 0);
    FileTurn::setWaitMsForTest(50);

    RemoteControl rc(nullptr);
    QJsonObject add;
    add[QStringLiteral("caller_cwd")] = tmp.path();
    add[QStringLiteral("summary")]    = QStringLiteral("A turn-taking entry");
    add[QStringLiteral("category")]   = QStringLiteral("Fixed");
    QJsonObject entry;
    entry[QStringLiteral("summary")]  = QStringLiteral("A batched entry");
    entry[QStringLiteral("category")] = QStringLiteral("Fixed");
    QJsonObject batch;
    batch[QStringLiteral("caller_cwd")] = tmp.path();
    batch[QStringLiteral("op")]         = QStringLiteral("add_batch");
    batch[QStringLiteral("entries")]    = QJsonArray{entry};

    for (const QJsonObject &req : {add, batch}) {
        const QJsonObject r = rc.cmdChangelogLog(req).object();
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(r).toJson().toStdString();
        EXPECT_EQ(r.value(QStringLiteral("code")).toString().toStdString(),
                  "file_busy");
        EXPECT_EQ(readWholeFile(clPath(tmp.path())), QByteArray(kChangelog));
    }

    ::close(fd);   // releases the turn
    FileTurn::setWaitMsForTest(0);
    const QJsonObject r = rc.cmdChangelogLog(add).object();
    EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson().toStdString();
}

// ANTS-7292 — the changelog writer and changelog_query agree. Each case was
// wrong before the fix.
namespace {
const QString kEnDash = QString::fromUtf8("\xE2\x80\x93");
}

// An en dash between version and date is stripped as the em dash is.
TEST(changelog_log_writer, Ants7292EnDashIsAReleaseDateSeparator) {
    const QString md = "# Changelog\n\n## [Unreleased]\n\n## [1.0.0] " + kEnDash +
                       " 2026-01-01\n\n### Fixed\n\n- **A.** (ANTS-1)\n";
    const auto r = ChangelogQuery::parse(md, QStringLiteral("ANTS"));
    ASSERT_EQ(r.versions.size(), 2);
    EXPECT_EQ(r.versions.at(1).date, QStringLiteral("2026-01-01"));
    ASSERT_FALSE(r.entries.isEmpty());
    EXPECT_EQ(r.entries.last().date, QStringLiteral("2026-01-01"));
}

// A lower-case [unreleased] heading does not hide the file's separator.
TEST(changelog_log_writer, Ants7292LowerCaseUnreleasedKeepsTheFileSeparator) {
    const QString md = "# Changelog\n\n## [unreleased]\n\n### Fixed\n\n"
                       "- **B.** (ANTS-2)\n\n## [1.0.0] " + kEnDash +
                       " 2026-01-01\n\n### Fixed\n\n- **A.** (ANTS-1)\n";
    const auto r = ChangelogLog::closeUnreleased(md, QStringLiteral("1.1.0"),
                                                 QStringLiteral("2026-02-01"));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.heading, "## [1.1.0] " + kEnDash + " 2026-02-01");
}

// A section whose only heading is ### Notes, over bold bullets, is refused as
// feature-grouped (an undated topic over list-item bold runs is ANTS-3803's
// shape too), but the refusal no longer calls ### Notes a dated topic.
TEST(changelog_log_writer, Ants7292UndatedTopicRefusalDoesNotSayDated) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Notes\n\n- **A note.**\n\n"
        "## [1.0.0] - 2026-01-01\n");
    const auto r = ChangelogLog::insertUnreleasedEntry(
        md, QStringLiteral("Fixed"),
        ChangelogLog::formatBullet(QStringLiteral("Fix."), QString(),
                                   QStringLiteral("ANTS-3")));
    ASSERT_EQ(r.code, QStringLiteral("feature_grouped_section"));
    EXPECT_FALSE(r.error.contains(QStringLiteral("dated topics")))
        << r.error.toStdString();
}

// ### 2026-01-01 with no category is a dated topic for the writer and for
// changelog_query alike, so lint does not call it an unknown category.
TEST(changelog_log_writer, Ants7292DateAloneIsADatedTopicForBoth) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### 2026-01-01\n\nSome prose.\n\n"
        "## [1.0.0] - 2026-01-01\n");
    EXPECT_EQ(ChangelogLog::classifyUnreleased(md).datedCount, 1);
    const auto fs = ChangelogQuery::lint(md, QStringLiteral("CHANGELOG.md"));
    EXPECT_TRUE(std::none_of(fs.cbegin(), fs.cend(), [](const DocFinding::Finding &f) {
        return f.kind == QLatin1String("unknown_category");
    }));
}

// A line inside a code block that cites the id is not an entry citing it.
TEST(changelog_log_writer, Ants7292AmendIgnoresACitationInACodeBlock) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Fixed\n\n"
        "- **Other.** (ANTS-8)\n\n"
        "```text\n- quoted (ANTS-9) old words\n```\n\n"
        "- **Real fix.** (ANTS-9) old words\n\n## [1.0.0] - 2026-01-01\n");
    const auto r = ChangelogLog::amendUnreleased(
        md, QStringLiteral("old words"), QStringLiteral("new words"),
        QStringLiteral("ANTS-9"));
    ASSERT_TRUE(r.ok) << r.code.toStdString();
    EXPECT_TRUE(r.markdown.contains(QStringLiteral("- quoted (ANTS-9) old words")));
    EXPECT_TRUE(r.markdown.contains(QStringLiteral("(ANTS-9) new words")));
}

// A ### heading inside a code block is not the category whose style is copied.
TEST(changelog_log_writer, Ants7292BulletStyleIgnoresAHeadingInACodeBlock) {
    const QString md = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Added\n\n"
        "- plain added entry (ANTS-1).\n\n"
        "```md\n### Fixed\n\n- **bold** (ANTS-2)\n```\n\n"
        "## [1.0.0] - 2026-01-01\n");
    EXPECT_FALSE(ChangelogLog::unreleasedBulletStyle(md, QStringLiteral("Fixed")).bold);
}

// ANTS-7436 — the changelog verbs' repeated openings each live in one helper.
TEST(changelog_log_writer, Ants7436OpeningsAreOneHelperEach) {
    const std::string src = ants_test::stripComments(ants_test::slurpRemoteControl());
    ASSERT_FALSE(src.empty());
    // F339 — one "open the changelog or refuse changelog_read_failed".
    EXPECT_EQ(ants_test::countOccurrences(src, "\"changelog_read_failed\""), 1u);
    // F342 — one reply header, not hand-built in each op.
    const std::string header = ants_test::slurpFunctionBody(src, "QJsonObject clReplyHeader(");
    ASSERT_FALSE(header.empty());
    EXPECT_NE(header.find("out[\"file\"]"), std::string::npos);
    for (const char *fn : {"QJsonDocument clAmend(", "QJsonDocument clNormalize(",
                           "QJsonDocument clRelease(", "QJsonDocument clAddSubsection(",
                           "RemoteControl::cmdChangelogLogAddBatch("}) {
        const std::string body = ants_test::slurpFunctionBody(src, fn);
        ASSERT_FALSE(body.empty()) << fn;
        EXPECT_NE(body.find("clReplyHeader("), std::string::npos) << fn;
        EXPECT_EQ(body.find("out[\"file\"]"), std::string::npos) << fn;
    }
    // F340 — one roadmap read, in clReadRoadmap.
    EXPECT_NE(ants_test::slurpFunctionBody(src, "ClRoadmap clReadRoadmap(")
                  .find("RoadmapText::fromFile("), std::string::npos);
    for (const char *fn : {"RemoteControl::cmdChangelogLog(",
                           "RemoteControl::cmdChangelogLogAddBatch("}) {
        const std::string body = ants_test::slurpFunctionBody(src, fn);
        EXPECT_NE(body.find("clReadRoadmap("), std::string::npos) << fn;
        EXPECT_EQ(body.find("fromFile("), std::string::npos) << fn;
    }
    // F341 — the two write entry points open through the shared helpers.
    for (const char *fn : {"RemoteControl::cmdChangelogLog(",
                           "RemoteControl::cmdChangelogLogAddBatch("}) {
        const std::string body = ants_test::slurpFunctionBody(src, fn);
        ASSERT_FALSE(body.empty()) << fn;
        EXPECT_NE(body.find("clRequireCaller("), std::string::npos) << fn;
        EXPECT_NE(body.find("clOpenForWrite("), std::string::npos) << fn;
        EXPECT_EQ(body.find("caller_cwd"), std::string::npos) << fn;
        EXPECT_EQ(body.find("clFindChangelog("), std::string::npos) << fn;
    }
}

// ANTS-7994 — both changelog verbs refuse a missing or bad caller_cwd through
// the one pair of helpers; neither hand-builds the refusal.
TEST(changelog_log_writer, Ants7994CallerRefusalsAreOneBuilder) {
    // The counts read the changelog TU alone: other verbs' files use the
    // same code and wording through their own resolvers.
    const std::string changelogTu = ants_test::stripComments(ants_test::slurpFile(
        (QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
         + QStringLiteral("/../../../src/remotecontrol_changelog.cpp")).toStdString()));
    ASSERT_FALSE(changelogTu.empty());
    EXPECT_EQ(ants_test::countOccurrences(changelogTu, "\"caller_cwd_required\""), 1u);
    EXPECT_EQ(ants_test::countOccurrences(changelogTu, "does not canonicalise"), 1u);
    const std::string src = ants_test::stripComments(ants_test::slurpRemoteControl());
    ASSERT_FALSE(src.empty());
    const std::string query = ants_test::slurpFunctionBody(
        src, "RemoteControl::cmdChangelogQuery(");
    ASSERT_FALSE(query.empty());
    EXPECT_NE(query.find("clRequireCaller("), std::string::npos);
    EXPECT_NE(query.find("clCanonicalCaller("), std::string::npos);
    EXPECT_EQ(query.find("canonicalFilePath"), std::string::npos);
}

// ANTS-7447 (F520, F522) — one fence classifier and one newline flattener:
// the reader, the writer and the feedback renderer call MarkdownScan's.
TEST(changelog_log_writer, Ants7447OneFenceClassifierAndOneFlattener) {
    const QString dir = QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
                      + QStringLiteral("/../../../src/");
    const std::string scan = ants_test::stripComments(
        ants_test::slurpFile((dir + QStringLiteral("markdownscan.cpp")).toStdString()));
    const std::string log = ants_test::stripComments(
        ants_test::slurpFile((dir + QStringLiteral("changeloglog.cpp")).toStdString()));
    const std::string query = ants_test::stripComments(
        ants_test::slurpFile((dir + QStringLiteral("changelogquery.cpp")).toStdString()));
    const std::string feedback = ants_test::stripComments(
        ants_test::slurpFile((dir + QStringLiteral("feedbackfile.cpp")).toStdString()));
    EXPECT_EQ(ants_test::countOccurrences(scan, "QVector<bool> changelogFenceLines("), 1u);
    EXPECT_EQ(ants_test::countOccurrences(scan, "QString flattenNewlines("), 1u);
    EXPECT_EQ(ants_test::countOccurrences(log, "fenceOpenerChar("), 0u);
    EXPECT_EQ(ants_test::countOccurrences(query, "fenceOpenerChar("), 0u);
    EXPECT_NE(query.find("MarkdownScan::changelogFenceLines("), std::string::npos);
    EXPECT_EQ(ants_test::countOccurrences(feedback, "QStringLiteral(\"\\r\\n\"), QStringLiteral(\" \")"), 0u);
    EXPECT_NE(feedback.find("MarkdownScan::flattenNewlines("), std::string::npos);
    EXPECT_EQ(ants_test::countOccurrences(log, "QStringLiteral(\"\\r\\n\"), QStringLiteral(\" \")"), 0u);
}

// ANTS-6030 — a release date that is not YYYY-MM-DD never reaches the heading.
TEST(changelog_log_writer, Ants6030ReleaseDateMustBeIso) {
    const QString before = QStringLiteral(
        "# Changelog\n\n## [Unreleased]\n\n### Added\n\n- **A thing.** (PROJ-1)\n");
    for (const QString &date : {QStringLiteral("soon"),
                                QStringLiteral("2026-01-01\n## [x]")}) {
        const auto r = ChangelogLog::closeUnreleased(before, QStringLiteral("0.2.0"), date);
        EXPECT_FALSE(r.ok) << date.toStdString();
        EXPECT_EQ(r.code, QStringLiteral("bad_args"));
    }
}
