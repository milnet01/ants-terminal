// ANTS-3709 — feature-conformance test: IndieReviewEngine::
// deriveComputedPartition builds lanes from the file tree when no module
// map parses, instead of leaving the caller with an empty partition. See
// tests/features/indie_review_computed_partition/spec.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QProcess>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "indiereviewengine.h"
#include "subsystemmap.h"

#include <string>

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif

namespace {

void writeFile(const QString &root, const QString &rel, const QByteArray &body) {
    const QString abs = QDir(root).filePath(rel);
    QDir().mkpath(QFileInfo(abs).absolutePath());
    QFile f(abs);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(body);
}

// A project that describes its layout in prose — the shape every
// document-reading deriver returns nothing for.
QString seedProse(QTemporaryDir &tmp, const QStringList &relFiles) {
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    writeFile(root, QStringLiteral("CLAUDE.md"),
              "# Proj\n\nThe engine lives alongside the platform layer; "
              "see the README for how they fit together.\n");
    for (const QString &rel : relFiles)
        writeFile(root, rel, QByteArray("int x;\n"));
    SubsystemMap::clearCacheForTests();
    return root;
}

const IndieReviewEngine::Lane *laneNamed(
    const QList<IndieReviewEngine::Lane> &lanes, const QString &name) {
    for (const auto &l : lanes)
        if (l.name == name) return &l;
    return nullptr;
}

}  // namespace

// INV-1 — a prose layout still partitions, one lane per directory.
TEST(IndieReviewComputedPartition, Inv1ProseLayoutYieldsDirectoryLanes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("linuxdoom-1.10/m_misc.c"),
        QStringLiteral("linuxdoom-1.10/w_wad.c"),
        QStringLiteral("textscreen/txt_button.c"),
    });

    // The document-reading deriver finds nothing to work with...
    EXPECT_TRUE(IndieReviewEngine::derivePartition(root).isEmpty());
    // ...but the tree does.
    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    ASSERT_EQ(lanes.size(), 2) << "one lane per containing directory";
    const auto *doom = laneNamed(lanes, QStringLiteral("linuxdoom-1.10"));
    ASSERT_NE(doom, nullptr);
    EXPECT_EQ(doom->sourcePaths.size(), 2);
    EXPECT_TRUE(doom->sourcePaths.contains(
        QStringLiteral("linuxdoom-1.10/m_misc.c")));
    EXPECT_NE(laneNamed(lanes, QStringLiteral("textscreen")), nullptr);
}

// INV-2 — declared source_roots bound the walk.
TEST(IndieReviewComputedPartition, Inv2DeclaredSourceRootsBoundTheWalk) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("code/engine/a.c"),
        QStringLiteral("code/platform/b.c"),
        QStringLiteral("thirdparty/vendored/z.c"),
    });
    writeFile(root, QStringLiteral(".ants/project.json"),
              "{\"source_roots\":[\"code\"]}\n");

    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    ASSERT_EQ(lanes.size(), 2);
    for (const auto &l : lanes)
        for (const QString &p : l.sourcePaths)
            EXPECT_TRUE(p.startsWith(QStringLiteral("code/")))
                << "walk escaped the declared source_roots: "
                << p.toStdString();
}

// INV-3 — a flat directory over the per-lane cap splits into sub-lanes.
TEST(IndieReviewComputedPartition, Inv3LargeDirectorySplitsIntoSubLanes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QStringList files;
    for (int i = 0; i < 60; ++i)
        files << QStringLiteral("src/f%1.c").arg(i, 2, 10, QLatin1Char('0'));
    const QString root = seedProse(tmp, files);

    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    ASSERT_EQ(lanes.size(), 3) << "60 files at a 25-file cap → 3 sub-lanes";
    EXPECT_EQ(lanes[0].name, QStringLiteral("src (1/3)"));
    EXPECT_EQ(lanes[0].sourcePaths.size(), 25);
    EXPECT_EQ(lanes[2].sourcePaths.size(), 10);
    // Deterministic: sorted paths, so the split repeats across derivations.
    EXPECT_EQ(lanes[0].sourcePaths.first(), QStringLiteral("src/f00.c"));
    EXPECT_EQ(lanes[2].sourcePaths.last(), QStringLiteral("src/f59.c"));
}

// INV-4 — one small directory is not a partition; the guard holds.
TEST(IndieReviewComputedPartition, Inv4SingleDirectoryYieldsEmpty) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("src/a.c"), QStringLiteral("src/b.c"),
    });
    EXPECT_TRUE(IndieReviewEngine::deriveComputedPartition(root).isEmpty())
        << "a single lane must keep the caller's sparse_partition path";
}

// INV-6 — the walk reports what its suffix filter dropped (ANTS-4771).
TEST(IndieReviewComputedPartition, Inv6SuffixFilteredFilesAreReported) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // A mixed tree: source that partitions, config that the suffix filter
    // drops. The YAML sits in BOTH directories, including alongside the
    // Python at the root of a lane, so a path-shaped explanation is ruled out.
    //
    // ANTS-4826 — this fixture used SHELL as its dropped example, and shell is
    // now indexed, so the example moved to `.yml`. That is a real change in
    // what this partition covers rather than a fixture detail: the walk keys
    // on CodebaseIndex::isIndexableSuffix, so a shell-first project's own
    // sources used to be invisible to the review lanes, which is the harm
    // codebaseindex.cpp names for shaders and HTML in the same breath.
    // ANTS-6801 indexed YAML too, so the example moved again, to `.toml`.
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("oneup/updater.py"),
        QStringLiteral("oneup/bump.py"),
        QStringLiteral("oneup/update_system.sh"),
        QStringLiteral("oneup/settings.toml"),
        QStringLiteral("packaging/appimage.toml"),
        QStringLiteral("packaging/release.py"),
        // A build tree is noise: not walked, so not counted as dropped.
        QStringLiteral("build/x.toml"),
    });

    IndieReviewEngine::UnassignedSources dropped;
    const auto lanes = IndieReviewEngine::deriveComputedPartition(root, &dropped);

    ASSERT_EQ(lanes.size(), 2);
    const auto *oneup = laneNamed(lanes, QStringLiteral("oneup"));
    ASSERT_NE(oneup, nullptr);
    EXPECT_EQ(oneup->sourcePaths.size(), 3)
        << "ANTS-4826 — shell is a lane member now, beside the two Python files";

    // ...and it is not silent about the config it skipped.
    EXPECT_EQ(dropped.bySuffix.value(QStringLiteral("toml")), 2)
        << "reported per suffix, so a caller sees WHAT was dropped";
    EXPECT_FALSE(dropped.bySuffix.contains(QStringLiteral("py")))
        << "a file that made it into a lane is not unassigned";
    EXPECT_FALSE(dropped.bySuffix.contains(QStringLiteral("sh")))
        << "ANTS-4826 — shell reaches a lane, so it is no longer unassigned";
    // The seeded CLAUDE.md is dropped by the same filter and is reported too.
    // That is deliberate: it IS a file no lane covers, and deciding that
    // markdown does not count would reintroduce the judgement about which
    // extensions matter that this whole approach exists to avoid. The
    // per-suffix breakdown is what keeps it readable — a caller sees
    // `toml: 2` next to `md: 1` and can tell the signal from the prose.
    EXPECT_EQ(dropped.bySuffix.value(QStringLiteral("md")), 1);
    EXPECT_EQ(dropped.count, 3) << "count is the sum across suffixes";
}

// ANTS-6358 — an extensionless shebang script is lane source, as
// codebase_index has admitted it since ANTS-4963. A file with no extension
// and no execute bit stays out, and is reported under the empty suffix.
TEST(IndieReviewComputedPartition, ExtensionlessShebangScriptJoinsItsLane) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("oneup/updater.py"),
        QStringLiteral("packaging/release.py"),
    });
    writeFile(root, QStringLiteral("oneup/oneup"), "#!/bin/sh\necho hi\n");
    QFile script(QDir(root).filePath(QStringLiteral("oneup/oneup")));
    ASSERT_TRUE(script.setPermissions(script.permissions() | QFile::ExeOwner));
    writeFile(root, QStringLiteral("oneup/NOTES"), "#!/bin/sh but not executable\n");

    IndieReviewEngine::UnassignedSources dropped;
    const auto lanes = IndieReviewEngine::deriveComputedPartition(root, &dropped);

    const auto *oneup = laneNamed(lanes, QStringLiteral("oneup"));
    ASSERT_NE(oneup, nullptr);
    EXPECT_TRUE(oneup->sourcePaths.contains(QStringLiteral("oneup/oneup")))
        << "the script is a lane member";
    EXPECT_EQ(IndieReviewEngine::laneFileCount(root, *oneup), 2)
        << "the lane's own file walk counts it too";
    EXPECT_EQ(dropped.bySuffix.value(QString()), 1)
        << "the non-executable NOTES file is the one extensionless drop";
}

// INV-7 — a caller that passes no reporter still works (ANTS-4771).
TEST(IndieReviewComputedPartition, Inv7NullReporterIsHarmless) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("a/one.py"), QStringLiteral("a/tool.sh"),
        QStringLiteral("b/two.py"),
    });
    // The dialogs call the one-argument form; it must not crash or change.
    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    EXPECT_EQ(lanes.size(), 2);
}

// ANTS-4805 — the CI surface is reachable by the partition walk. isNoiseDir
// drops every dot-directory, which is right for an index and wrong for a
// review partition: .github holds the build and release workflows, and
// dropping it made them invisible to the lanes AND to the coverage report
// that exists to catch that.
TEST(IndieReviewComputedPartition, Ants4805CiSurfaceIsNotSilentlyDropped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("engine/core.py"),
        QStringLiteral("ui/window.py"),
    });
    writeFile(root, QStringLiteral(".github/workflows/ci.yml"),
              QByteArray("name: CI\n"));
    writeFile(root, QStringLiteral(".github/workflows/release.yml"),
              QByteArray("name: Release\n"));
    // A dot-directory that is NOT the CI surface, as the control: the rule is
    // one named exception, not a widening of the dot rule.
    writeFile(root, QStringLiteral(".venv/lib/thing.py"), QByteArray("x = 1\n"));
    SubsystemMap::clearCacheForTests();

    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    QStringList sample;
    const auto gap = IndieReviewEngine::unassignedForLanes(root, lanes, &sample);

    // ANTS-6801 — YAML is lane source now, so a lane claims the workflows
    // rather than the coverage report listing them.
    int laneFiles = 0;
    for (const auto &l : lanes) laneFiles += IndieReviewEngine::laneFileCount(root, l);
    EXPECT_EQ(laneFiles, 4) << "the two workflows sit in lanes beside the two Python files";
    EXPECT_FALSE(gap.bySuffix.contains(QStringLiteral("yml")));
    // .venv is still noise, and its .py would otherwise be indexable — so if
    // the dot rule had been widened rather than excepted, the count above
    // would be 5 and this would fire.
    for (const QString &p : sample)
        EXPECT_FALSE(p.contains(QStringLiteral(".venv")))
            << "the exception must be one directory, not the whole dot rule";
}

// ANTS-4806 — a derived lane over the test tree is LABELLED, not omitted.
// review-code's scope excludes tests and review-tests' is exactly them, so the
// consumer drops what it does not want and the verb decides for neither.
TEST(IndieReviewComputedPartition, Ants4806TestLanesAreLabelled) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("engine/core.py"),
        QStringLiteral("ui/window.py"),
        QStringLiteral("tests/test_core.py"),
    });

    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    const auto *tests  = laneNamed(lanes, QStringLiteral("tests"));
    const auto *engine = laneNamed(lanes, QStringLiteral("engine"));
    ASSERT_NE(tests, nullptr) << "the test tree must still BE a lane";
    ASSERT_NE(engine, nullptr);

    EXPECT_EQ(tests->kind, QStringLiteral("tests"));
    EXPECT_TRUE(engine->kind.isEmpty())
        << "an unlabelled lane must stay unlabelled — the absence of a label "
           "is not a claim that the lane is production code";
}

// ANTS-4816 — a lane of files the count cannot admit reports 0 AND says so,
// so "nothing here" is distinguishable from "nothing I could measure".
// finbreak measured three such lanes (.github, assets, packaging) carrying
// real files while counting zero — and 0 is the input too_coarse and
// total_lines both key on.
TEST(IndieReviewComputedPartition, Ants4816UncountedFilesAreReported) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();

    // A packaging lane: real files, none of them a suffix the index outlines.
    writeFile(root, QStringLiteral("packaging/app.spec"), QByteArray("Name: x\n"));
    writeFile(root, QStringLiteral("packaging/debian/control"), QByteArray("Package: x\n"));
    writeFile(root, QStringLiteral("packaging/app.metainfo.xml"), QByteArray("<c/>\n"));
    // And a source lane, as the control.
    writeFile(root, QStringLiteral("src/a.py"), QByteArray("x = 1\n"));

    IndieReviewEngine::Lane pkg;
    pkg.name        = QStringLiteral("packaging");
    pkg.sourcePaths = QStringList{QStringLiteral("packaging")};
    IndieReviewEngine::Lane src;
    src.name        = QStringLiteral("src");
    src.sourcePaths = QStringList{QStringLiteral("src")};

    // The premise: the lane is not empty and counts zero anyway.
    EXPECT_EQ(IndieReviewEngine::laneFileCount(root, pkg), 0);
    EXPECT_EQ(IndieReviewEngine::laneUncountedFiles(root, pkg), 3)
        << "three real files were there and not counted";

    // The control: a lane the walk DOES admit reports nothing uncounted, so
    // the signal means something rather than firing everywhere.
    EXPECT_EQ(IndieReviewEngine::laneFileCount(root, src), 1);
    EXPECT_EQ(IndieReviewEngine::laneUncountedFiles(root, src), 0);

    // A genuinely empty lane is still zero and zero — which is what makes the
    // pair readable as "empty" rather than "unmeasured".
    QDir().mkpath(QDir(root).filePath(QStringLiteral("hollow")));
    IndieReviewEngine::Lane hollow;
    hollow.name        = QStringLiteral("hollow");
    hollow.sourcePaths = QStringList{QStringLiteral("hollow")};
    EXPECT_EQ(IndieReviewEngine::laneFileCount(root, hollow), 0);
    EXPECT_EQ(IndieReviewEngine::laneUncountedFiles(root, hollow), 0);

    // ANTS-7356 — the partition verb's one walk gives the same three numbers,
    // a lane naming a single file included.
    IndieReviewEngine::Lane mixed;
    mixed.sourcePaths = QStringList{QStringLiteral("packaging"),
                                    QStringLiteral("src/a.py")};
    for (const auto &l : {pkg, src, hollow, mixed}) {
        const auto st = IndieReviewEngine::laneStats(root, l);
        bool capped = true;
        EXPECT_EQ(st.files, IndieReviewEngine::laneFileCount(root, l));
        EXPECT_EQ(st.uncounted, IndieReviewEngine::laneUncountedFiles(root, l));
        EXPECT_EQ(st.lines, IndieReviewEngine::laneLineCount(root, l, &capped));
        EXPECT_EQ(st.linesCapped, capped);
    }
    EXPECT_EQ(IndieReviewEngine::laneStats(root, mixed).files, 1);
    EXPECT_EQ(IndieReviewEngine::laneStats(root, mixed).uncounted, 3);
}

// ANTS-4811 — a project whose sources all sit under ONE directory gets a
// partition. Grouping by directory produced one lane, the >1 gate discarded
// it, and the verb answered `lanes:[], ok:true` — which is what a project with
// no subsystems looks like. LocalWebServerManager hit it with fifteen modules
// under one package directory.
TEST(IndieReviewComputedPartition, Ants4811SingleDirectoryStillPartitions) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();

    // Fifteen modules, one directory, each big enough that the whole is well
    // over a reviewer's budget — the shape file counts cannot see, since
    // fifteen is under every per-lane file threshold.
    QByteArray mod;
    for (int i = 0; i < 400; ++i) mod += "x = " + QByteArray::number(i) + "\n";
    for (int f = 0; f < 15; ++f)
        writeFile(root, QStringLiteral("src/lwsm/m%1.py")
                            .arg(f, 2, 10, QLatin1Char('0')), mod);
    SubsystemMap::clearCacheForTests();

    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    ASSERT_GT(lanes.size(), 1)
        << "one directory must still partition, not collapse to nothing";

    // Every file is placed exactly once: a split that drops or duplicates one
    // is worse than the empty partition it replaces.
    QStringList placed;
    for (const auto &l : lanes) placed += l.sourcePaths;
    EXPECT_EQ(placed.size(), 15);
    placed.sort();
    QStringList unique = placed;
    unique.removeDuplicates();
    EXPECT_EQ(unique.size(), 15) << "a file landed in two lanes";

    // Split by SIZE, so each lane is within a reviewer's budget.
    for (const auto &l : lanes)
        EXPECT_LE(IndieReviewEngine::laneLineCount(root, l),
                  IndieReviewEngine::kMaxReviewableLinesPerLane +
                      400 /* one file may overshoot; a file is not divisible */)
            << "lane " << l.name.toStdString();
}

// ANTS-4811 — and a small one-directory project still collapses, because
// there the refusal and its hint are the honest answer rather than a lane per
// handful of lines.
TEST(IndieReviewComputedPartition, Ants4811SmallSingleDirectoryStillCollapses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("src/only/a.py"),
        QStringLiteral("src/only/b.py"),
    });
    EXPECT_TRUE(IndieReviewEngine::deriveComputedPartition(root).isEmpty());
}

// ANTS-4809 — a directory the repository ignores yields no lane, and is not
// reported as a coverage gap either. LottoTracker got 14 of 17 lanes over a
// gitignored tree of scraped HTML; a lane is a subagent told to read what it
// names, and that tree held data the project deliberately excludes.
TEST(IndieReviewComputedPartition, Ants4809GitIgnoredTreeIsNeitherLaneNorGap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();

    writeFile(root, QStringLiteral("src/engine/core.py"), QByteArray("x = 1\n"));
    writeFile(root, QStringLiteral("src/ui/window.py"), QByteArray("x = 1\n"));
    writeFile(root, QStringLiteral("src/archive_cache/a.py"), QByteArray("x = 1\n"));
    writeFile(root, QStringLiteral("src/archive_cache/b.py"), QByteArray("x = 1\n"));
    writeFile(root, QStringLiteral(".gitignore"),
              QByteArray("src/archive_cache/\n"));

    // A real repository, or check-ignore has nothing to answer from. The
    // helper fails OPEN, so without this the test would pass vacuously —
    // which is why the control assertion below is not optional.
    ASSERT_EQ(QProcess::execute(QStringLiteral("git"),
                                {QStringLiteral("-C"), root,
                                 QStringLiteral("init"), QStringLiteral("-q")}), 0)
        << "git is required for this case; without a repo it proves nothing";

    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    ASSERT_FALSE(lanes.isEmpty());
    for (const auto &l : lanes) {
        EXPECT_FALSE(l.name.contains(QStringLiteral("archive_cache")))
            << "a gitignored tree became a review lane: " << l.name.toStdString();
        for (const QString &sp : l.sourcePaths)
            EXPECT_FALSE(sp.contains(QStringLiteral("archive_cache")))
                << "a gitignored file entered a lane: " << sp.toStdString();
    }
    // The control: the walk still found the real source, so the exclusion
    // above is the gitignore rule biting and not an empty partition.
    EXPECT_NE(laneNamed(lanes, QStringLiteral("src/engine")), nullptr);

    // And it is not a coverage gap: an ignored file is not uncovered, so
    // reporting it would be a false gap. The two walks must exclude the same
    // set or they contradict each other about one tree.
    QStringList sample;
    const auto gap = IndieReviewEngine::unassignedForLanes(root, lanes, &sample);
    for (const QString &p : sample)
        EXPECT_FALSE(p.contains(QStringLiteral("archive_cache")))
            << "an ignored file was reported as an uncovered one: "
            << p.toStdString();
    EXPECT_EQ(gap.bySuffix.value(QStringLiteral("py")), 0);
}

// ANTS-4804 — a lane's SIZE is measured, so the one-huge-file lane that
// file_count cannot see is not handed back as a single reviewable unit.
TEST(IndieReviewComputedPartition, Ants4804LaneLinesAreCountedNotJustFiles) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QDir().mkpath(QDir(root).filePath(QStringLiteral("src")));

    // One file, many lines — the Rolodex shape: file_count 1, and a whole
    // application behind it.
    QByteArray big;
    for (int i = 0; i < 3000; ++i) big += "int x" + QByteArray::number(i) + ";\n";
    writeFile(root, QStringLiteral("src/huge.py"), big);
    writeFile(root, QStringLiteral("src/small.py"), QByteArray("int y;\n"));

    IndieReviewEngine::Lane huge;
    huge.name        = QStringLiteral("huge");
    huge.sourcePaths = QStringList{QStringLiteral("src/huge.py")};
    IndieReviewEngine::Lane small;
    small.name        = QStringLiteral("small");
    small.sourcePaths = QStringList{QStringLiteral("src/small.py")};

    EXPECT_EQ(IndieReviewEngine::laneFileCount(root, huge), 1)
        << "the premise: by file count this lane looks trivial";
    bool capped = true;
    EXPECT_EQ(IndieReviewEngine::laneLineCount(root, huge, &capped), 3000);
    EXPECT_FALSE(capped) << "a 3k-line file must not hit the scan budget";
    EXPECT_GT(IndieReviewEngine::laneLineCount(root, huge),
              IndieReviewEngine::kMaxReviewableLinesPerLane)
        << "a whole-application lane must trip the line budget";
    EXPECT_LT(IndieReviewEngine::laneLineCount(root, small),
              IndieReviewEngine::kMaxReviewableLinesPerLane)
        << "a real lane must not";
}

// ANTS-4804 — a final line with no trailing newline is still a line, so the
// count does not depend on how the last file happens to end.
TEST(IndieReviewComputedPartition, Ants4804UnterminatedLastLineCounts) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    writeFile(root, QStringLiteral("src/a.py"), QByteArray("one\ntwo\nthree"));
    writeFile(root, QStringLiteral("src/b.py"), QByteArray("one\ntwo\nthree\n"));

    IndieReviewEngine::Lane a;
    a.name        = QStringLiteral("a");
    a.sourcePaths = QStringList{QStringLiteral("src/a.py")};
    IndieReviewEngine::Lane b;
    b.name        = QStringLiteral("b");
    b.sourcePaths = QStringList{QStringLiteral("src/b.py")};

    EXPECT_EQ(IndieReviewEngine::laneLineCount(root, a), 3);
    EXPECT_EQ(IndieReviewEngine::laneLineCount(root, b), 3);
}

// INV-9 — a DECLARED partition is measured for coverage too (ANTS-4786).
TEST(IndieReviewComputedPartition, Inv9DeclaredPartitionCoverageIsMeasured) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("src/engine/core.cpp"),
        QStringLiteral("src/engine/core.h"),
        QStringLiteral("src/ui/window.cpp"),
        QStringLiteral("src/tools/run.sh"),
    });

    // One lane naming one directory — the shape a module map produces, and the
    // shape whose coverage nothing could previously ask about.
    IndieReviewEngine::Lane engine;
    engine.name        = QStringLiteral("engine");
    engine.sourcePaths = QStringList{QStringLiteral("src/engine")};

    QStringList sample;
    const auto gap = IndieReviewEngine::unassignedForLanes(
        root, QList<IndieReviewEngine::Lane>{engine}, &sample);

    EXPECT_FALSE(gap.bySuffix.contains(QStringLiteral("h")))
        << "a header inside the named directory IS covered by that lane";
    EXPECT_EQ(gap.bySuffix.value(QStringLiteral("cpp")), 1)
        << "src/ui/window.cpp is in no lane";
    // No suffix filter on this path: a shell script no lane names is a gap,
    // and calling it out of scope is the silence ANTS-4771 was filed about.
    EXPECT_EQ(gap.bySuffix.value(QStringLiteral("sh")), 1);
    EXPECT_EQ(gap.count, 2) << "count is the sum across suffixes";
    // ANTS-7012 — files that are no source are told apart from ones that are.
    IndieReviewEngine::Lane ui;
    ui.name        = QStringLiteral("ui");
    ui.sourcePaths = QStringList{QStringLiteral("src/ui")};
    EXPECT_EQ(gap.source, IndieReviewEngine::unassignedForLanes(root, {engine, ui}).source + 1)
        << "window.cpp is source; putting it in a lane takes one off";
    QFile notes(root + QStringLiteral("/src/tools/notes.md"));
    ASSERT_TRUE(notes.open(QIODevice::WriteOnly));
    notes.close();
    const auto wider = IndieReviewEngine::unassignedForLanes(root, {engine});
    EXPECT_EQ(wider.count, 3);
    EXPECT_EQ(wider.source, gap.source);

    EXPECT_TRUE(sample.contains(QStringLiteral("src/tools/run.sh")));
    EXPECT_TRUE(sample.contains(QStringLiteral("src/ui/window.cpp")));
    EXPECT_FALSE(sample.contains(QStringLiteral("src/engine/core.cpp")));
}

// INV-9 (ANTS-5640) — a file a lane names is assigned whatever its suffix, by
// path or through a directory. file_count still leaves it out.
TEST(IndieReviewComputedPartition, Inv9NamedNonSourceFileIsAssigned) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("src/app/main.cpp"),
        QStringLiteral("src/ci/build.toml"),
        QStringLiteral("src/pkg/AppRun"),
        QStringLiteral("src/pkg/app.desktop"),
        QStringLiteral("src/other/loose.toml"),
    });

    IndieReviewEngine::Lane app;
    app.name        = QStringLiteral("app");
    app.sourcePaths = QStringList{QStringLiteral("src/app")};
    IndieReviewEngine::Lane gate;
    gate.name        = QStringLiteral("ci-and-gate");
    gate.sourcePaths = QStringList{QStringLiteral("src/ci/build.toml"),
                                   QStringLiteral("src/pkg")};

    QStringList sample;
    const auto gap = IndieReviewEngine::unassignedForLanes(
        root, QList<IndieReviewEngine::Lane>{app, gate}, &sample);
    EXPECT_EQ(sample, QStringList{QStringLiteral("src/other/loose.toml")})
        << "only the file no lane names is unassigned";
    EXPECT_EQ(gap.count, 1);

    EXPECT_EQ(IndieReviewEngine::laneFileCount(root, gate), 0)
        << "file_count still admits only what the index can outline";
    EXPECT_EQ(IndieReviewEngine::laneUncountedFiles(root, gate), 3);
}

// INV-9 — a partition that covers everything reports nothing, so the fields'
// absence is a clean bill of health rather than a question nobody asked.
TEST(IndieReviewComputedPartition, Inv9FullCoverageReportsNothing) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("src/engine/core.cpp"),
        QStringLiteral("src/ui/window.cpp"),
    });

    IndieReviewEngine::Lane all;
    all.name        = QStringLiteral("all");
    all.sourcePaths = QStringList{QStringLiteral("src")};

    const auto gap = IndieReviewEngine::unassignedForLanes(
        root, QList<IndieReviewEngine::Lane>{all});
    EXPECT_EQ(gap.count, 0);
    EXPECT_TRUE(gap.bySuffix.isEmpty());
}

// INV-9 — the sample is sorted BEFORE it is capped, so it does not depend on
// directory-walk order: two runs over one tree must name the same files.
TEST(IndieReviewComputedPartition, Inv9SampleIsDeterministicAndCapped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QStringList files;
    for (int i = 0; i < 25; ++i)
        files << QStringLiteral("src/wide/f%1.cpp")
                     .arg(i, 2, 10, QLatin1Char('0'));
    const QString root = seedProse(tmp, files);

    QStringList sample;
    const auto gap = IndieReviewEngine::unassignedForLanes(
        root, QList<IndieReviewEngine::Lane>{}, &sample);

    EXPECT_EQ(gap.count, 25) << "the count is complete even when the sample is not";
    EXPECT_EQ(sample.size(), 20) << "sample is bounded";
    // Sorted-then-capped means the first names, not whichever 20 the walk hit.
    EXPECT_EQ(sample.first(), QStringLiteral("src/wide/f00.cpp"));
    EXPECT_EQ(sample.last(), QStringLiteral("src/wide/f19.cpp"));

    QStringList again;
    IndieReviewEngine::unassignedForLanes(
        root, QList<IndieReviewEngine::Lane>{}, &again);
    EXPECT_EQ(again, sample) << "two runs over one tree agree";
}

// INV-8 — the handler surfaces the uncovered files for whichever partition the
// reply carries (ANTS-4771; both paths since ANTS-4786).
TEST(IndieReviewComputedPartition, Inv8HandlerReportsUnassignedForTheCarriedPartition) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    const std::string handler =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdIndieReviewPartition");
    ASSERT_FALSE(handler.empty());

    // The reporter must actually be passed to the walk, or it stays empty and
    // every assertion below would pass against a permanently silent envelope.
    // ANTS-7434 — the walk runs in resolveReviewPartition.
    const std::string resolver = ants_test::slurpFunctionBody(
        rc, "static ReviewPartition resolveReviewPartition(");
    ASSERT_FALSE(resolver.empty());
    EXPECT_NE(resolver.find("deriveComputedPartition(root, &p.unassigned)"),
              std::string::npos)
        << "the walk must be given somewhere to record what it skipped";
    // ANTS-6676 — the coverage section lives in appendPartitionCoverage, and
    // the handler hands it the walk's reporter and `derived` once.
    EXPECT_NE(handler.find("appendPartitionCoverage(env, root, lanes, rp.derived, "
                           "rp.unassigned)"),
              std::string::npos)
        << "the handler must hand the walk's reporter to the coverage section";
    const std::string body =
        ants_test::slurpFunctionBody(rc, "static void appendPartitionCoverage(");
    ASSERT_FALSE(body.empty());
    EXPECT_NE(body.find("env[\"unassigned_count\"]"), std::string::npos);
    EXPECT_NE(body.find("env[\"unassigned_source\"] = unassigned.source"), std::string::npos);
    EXPECT_NE(body.find("env[\"unassigned_by_suffix\"]"), std::string::npos)
        << "a bare count cannot tell shell from documentation";

    // ANTS-4786 — the reported set must describe the partition the reply
    // carries. The computed walk answers for `derived`; the declared lanes are
    // measured by unassignedForLanes. Without the second branch the map path
    // reports nothing, which is the defect, and without the first the counts
    // would describe a partition the reply does not carry.
    const auto branch = body.find("if (!derived) {");
    ASSERT_NE(branch, std::string::npos);
    EXPECT_NE(body.find("IndieReviewEngine::unassignedForLanes(root, lanes"),
              std::string::npos)
        << "the declared partition must be measured against the tree";
    // NB: not `emit` — that is a Qt macro and expands to nothing here.
    const auto emitAt = body.find("env[\"unassigned_count\"]");
    ASSERT_NE(emitAt, std::string::npos);
    EXPECT_LT(branch, emitAt) << "measure before reporting";
    EXPECT_NE(body.find("env[\"unassigned_reason\"]"), std::string::npos)
        << "one number, two causes — the caller cannot act without knowing which";
}

// INV-5 — the handler labels the computed partition and keeps the hint.
TEST(IndieReviewComputedPartition, Inv5HandlerLabelsDerivedAndKeepsHint) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    const auto fn = rc.find("RemoteControl::cmdIndieReviewPartition");
    ASSERT_NE(fn, std::string::npos);
    // ANTS-4100 — was `rc.substr(fn, 4000)`. Adding the too-coarse signal to
    // this handler pushed `env["derived"]` past byte 4000 and reddened this
    // test, which asserts nothing about that signal: the fixed window measured
    // the function's LENGTH, not its behaviour. slurpFunctionBody brace-matches
    // the real body, which is what srcgrep.h exists for.
    const std::string body =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdIndieReviewPartition");
    ASSERT_FALSE(body.empty());

    // ANTS-7434 — the fallback is decided in resolveReviewPartition.
    EXPECT_NE(body.find("resolveReviewPartition(root)"), std::string::npos);
    const std::string resolver = ants_test::slurpFunctionBody(
        rc, "static ReviewPartition resolveReviewPartition(");
    ASSERT_FALSE(resolver.empty());
    const auto guard = resolver.find("if (p.lanes.size() <= 1)");
    const auto call  = resolver.find("deriveComputedPartition");
    ASSERT_NE(guard, std::string::npos)
        << "the fallback must be gated — a good partition is never shadowed";
    ASSERT_NE(call, std::string::npos);
    EXPECT_LT(guard, call);
    EXPECT_NE(body.find("env[\"derived\"]"), std::string::npos)
        << "a computed guess must not ship as a declared partition";
    EXPECT_NE(body.find("env[\"derived_from\"]"), std::string::npos)
        << "a derived partition must say what it was derived from";
    EXPECT_NE(rc.find("env[\"unassigned_hint\"]"), std::string::npos)
        << "files no lane covers are reported without saying what to do";
    EXPECT_NE(body.find("lanes.size() <= 1 || rp.derived"), std::string::npos)
        << "the sparse hint still applies to a derived partition";
}

// ANTS-6182 — a directory splits on lines as well as files, so no chunk is
// larger than one reviewer can hold.
TEST(IndieReviewComputedPartition, Ants6182ChunksKeepToTheLineBudget) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    const qint64 big = IndieReviewEngine::kMaxReviewableLinesPerLane / 2 + 1;
    QByteArray body;
    for (qint64 i = 0; i < big; ++i) body += "int x;\n";
    writeFile(root, QStringLiteral("CLAUDE.md"), "# Proj\n");
    for (const char *rel : {"src/a/one.cpp", "src/a/two.cpp", "src/a/three.cpp"})
        writeFile(root, QString::fromLatin1(rel), body);
    writeFile(root, QStringLiteral("src/b/small.cpp"), "int y;\n");
    SubsystemMap::clearCacheForTests();
    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    ASSERT_EQ(lanes.size(), 4);
    EXPECT_NE(laneNamed(lanes, QStringLiteral("src/a (3/3)")), nullptr);
    EXPECT_NE(laneNamed(lanes, QStringLiteral("src/b")), nullptr);
    for (const auto &l : lanes)
        EXPECT_LE(IndieReviewEngine::laneLineCount(root, l),
                  IndieReviewEngine::kMaxReviewableLinesPerLane) << l.name.toStdString();
}

// ANTS-6902 — a flat package splits by who imports whom, not by name: a file
// and what it imports share a lane, and a module everything imports ties none.
TEST(IndieReviewComputedPartition, Ants6902SplitFollowsImports) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    writeFile(root, QStringLiteral("CLAUDE.md"), "# Proj\n");
    QByteArray body;
    for (qint64 i = 0; i < IndieReviewEngine::kMaxReviewableLinesPerLane / 5; ++i) body += "x = 1\n";
    const auto mod = [&](const char *name, const QByteArray &imports) {
        writeFile(root, QStringLiteral("app/%1.py").arg(QLatin1String(name)),
                  "from .log_setup import logger\n" + imports + body);
    };
    // In name order each importer is lanes away from what it imports.
    mod("audio", "from app import zip_store\n");
    mod("cli", "import app.yaml_conf\n");
    mod("downloader", "from .worker import Job\n");
    mod("worker", "from .zmq_link import Link\n");
    mod("yaml_conf", "");
    mod("zip_store", "");
    mod("zmq_link", "");
    writeFile(root, QStringLiteral("app/log_setup.py"), "import logging\n");
    SubsystemMap::clearCacheForTests();

    const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
    const auto laneOf = [&lanes](const char *name) {
        const QString p = QStringLiteral("app/%1.py").arg(QLatin1String(name));
        for (int i = 0; i < lanes.size(); ++i)
            if (lanes.at(i).sourcePaths.contains(p)) return i;
        return -1;
    };
    ASSERT_GE(lanes.size(), 2);
    EXPECT_EQ(laneOf("audio"), laneOf("zip_store"));
    EXPECT_EQ(laneOf("cli"), laneOf("yaml_conf"));
    EXPECT_EQ(laneOf("downloader"), laneOf("worker"));
    EXPECT_EQ(laneOf("worker"), laneOf("zmq_link"));
    EXPECT_NE(laneOf("audio"), laneOf("worker")) << "what everything imports ties nothing";
    EXPECT_GE(laneOf("log_setup"), 0);
    for (const auto &l : lanes)
        EXPECT_LE(IndieReviewEngine::laneLineCount(root, l),
                  IndieReviewEngine::kMaxReviewableLinesPerLane) << l.name.toStdString();
}

// ANTS-6182 — the reply names code outside the source roots and a sample of
// the files the suffix filter dropped, and always carries too_coarse.
TEST(IndieReviewComputedPartition, Ants6182ReplyNamesWhatNoLaneCovers) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    writeFile(root, QStringLiteral("CLAUDE.md"), "# Proj\n");
    writeFile(root, QStringLiteral("src/a/one.cpp"), "int x;\n");
    writeFile(root, QStringLiteral("src/b/two.cpp"), "int y;\n");
    writeFile(root, QStringLiteral("src/a/Containerfile"), "FROM scratch\n");
    writeFile(root, QStringLiteral("scripts/run.sh"), "#!/bin/sh\n");
    writeFile(root, QStringLiteral(".githooks/pre-push"), "#!/bin/sh\n");
    writeFile(root, QStringLiteral("notes/readme.md"), "# no code\n");
    SubsystemMap::clearCacheForTests();
    IndieReviewEngine::UnassignedSources skipped;
    EXPECT_FALSE(IndieReviewEngine::deriveComputedPartition(root, &skipped).isEmpty());
    EXPECT_EQ(skipped.sample, QStringList{QStringLiteral("src/a/Containerfile")});
    const QMap<QString, int> outside = IndieReviewEngine::codeOutsideRoots(root);
    EXPECT_EQ(outside.value(QStringLiteral("scripts")), 1);
    EXPECT_EQ(outside.value(QStringLiteral(".githooks")), 1);
    EXPECT_FALSE(outside.contains(QStringLiteral("notes")));
    EXPECT_FALSE(outside.contains(QStringLiteral("src")));

    // The handler needs a MainWindow, so its wiring is read from the source.
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string body =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdIndieReviewPartition");
    const std::string coverage =
        ants_test::slurpFunctionBody(rc, "static void appendPartitionCoverage(");
    EXPECT_NE(coverage.find("env[\"outside_roots\"]"), std::string::npos);
    EXPECT_NE(coverage.find("unassignedSample = unassigned.sample"), std::string::npos);
    EXPECT_NE(body.find("env[\"too_coarse\"] = !coarseLanes.isEmpty()"), std::string::npos);
}

// ANTS-7847 — .cts, .mts and style sheets are review material: they join lanes
// and are counted there.
TEST(IndieReviewComputedPartition, Ants7847ModuleScriptsAndStyleSheetsJoinLanes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("src/ipc/preload.cts"),
        QStringLiteral("src/ipc/main.mts"),
        QStringLiteral("src/ui/styles.css"),
        QStringLiteral("src/ui/vendor.min.css"),   // generated: in no lane
    });

    IndieReviewEngine::UnassignedSources dropped;
    const auto lanes = IndieReviewEngine::deriveComputedPartition(root, &dropped);
    const auto *ipc = laneNamed(lanes, QStringLiteral("src/ipc"));
    const auto *ui  = laneNamed(lanes, QStringLiteral("src/ui"));
    ASSERT_NE(ipc, nullptr);
    ASSERT_NE(ui, nullptr) << "a directory of style sheets is a lane";
    EXPECT_EQ(IndieReviewEngine::laneFileCount(root, *ipc), 2);
    EXPECT_EQ(IndieReviewEngine::laneFileCount(root, *ui), 1);
    EXPECT_EQ(dropped.count, 0);
}

// ANTS-7864 — a script at the project root, outside every source root, is
// counted under "."; a gitignored one is not.
TEST(IndieReviewComputedPartition, Ants7864RootFilesOutsideRootsAreCounted) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_EQ(QProcess::execute(QStringLiteral("git"),
                                {QStringLiteral("-C"), root,
                                 QStringLiteral("init"), QStringLiteral("-q")}), 0)
        << "git is required for this case";
    writeFile(root, QStringLiteral(".ants/project.json"),
              "{\"source_roots\":[\"routes\"]}\n");
    writeFile(root, QStringLiteral("routes/api.py"), "x = 1\n");
    writeFile(root, QStringLiteral("templates/index.html"), "<p></p>\n");
    writeFile(root, QStringLiteral("app.py"), "x = 1\n");
    writeFile(root, QStringLiteral("config.py"), "x = 1\n");
    writeFile(root, QStringLiteral("README.md"), "# no code\n");
    writeFile(root, QStringLiteral(".gitignore"), "config.py\n");

    const QMap<QString, int> outside = IndieReviewEngine::codeOutsideRoots(root);
    EXPECT_EQ(outside.value(QStringLiteral(".")), 1) << "app.py alone";
    EXPECT_EQ(outside.value(QStringLiteral("templates")), 1);
}

// ANTS-5409 — a declared partition is asked the same question. Code a lane
// names is covered, by file or through a directory. Code under a nested source
// root is not outside, and what git ignores, a directory or one file, is no gap.
TEST(IndieReviewComputedPartition, Ants5409DeclaredPartitionNamesCodeOutsideRoots) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_EQ(QProcess::execute(QStringLiteral("git"),
                                {QStringLiteral("-C"), root,
                                 QStringLiteral("init"), QStringLiteral("-q")}), 0)
        << "git is required for this case";
    writeFile(root, QStringLiteral(".ants/project.json"),
              "{\"source_roots\":[\"src/app\"]}\n");
    writeFile(root, QStringLiteral("src/app/main.cpp"), "int x;\n");
    writeFile(root, QStringLiteral("src/other/extra.cpp"), "int x;\n");
    writeFile(root, QStringLiteral("tools/covered.py"), "x = 1\n");
    writeFile(root, QStringLiteral("tools/missed.py"), "x = 1\n");
    writeFile(root, QStringLiteral("scripts/deep/run.sh"), "#!/bin/sh\n");
    writeFile(root, QStringLiteral("launch.sh"), "#!/bin/sh\n");
    writeFile(root, QStringLiteral("scraped/page.py"), "x = 1\n");
    writeFile(root, QStringLiteral("tools/local.py"), "x = 1\n");
    writeFile(root, QStringLiteral(".gitignore"), "scraped/\ntools/local.py\n");

    IndieReviewEngine::Lane lane;
    lane.name = QStringLiteral("declared");
    lane.sourcePaths = {QStringLiteral("src/app"), QStringLiteral("scripts/"),
                        QStringLiteral("tools/covered.py"), QStringLiteral("launch.sh")};
    const QMap<QString, int> outside =
        IndieReviewEngine::codeOutsideRoots(root, {lane});
    const QMap<QString, int> expected{{QStringLiteral("src"), 1},
                                      {QStringLiteral("tools"), 1}};
    EXPECT_EQ(outside, expected)
        << "src counts other/extra.cpp alone, tools counts missed.py alone";

    // The handler asks for both kinds of partition: the call sits outside the
    // `derived` branch.
    const std::string coverage = ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(), "static void appendPartitionCoverage(");
    const auto ask = coverage.find("\n    const QMap<QString, int> outside =\n"
                                   "        IndieReviewEngine::codeOutsideRoots(root, lanes);");
    ASSERT_NE(ask, std::string::npos);
    EXPECT_LT(ask, coverage.find("if (unassigned.count <= 0) return;"))
        << "a partition with nothing unassigned must still name outside code";
}

// ANTS-7865 — the oversized fields are in every reply, so `fields` can name
// them on a partition with no lane over the line budget.
TEST(IndieReviewComputedPartition, Ants7865OversizedFieldsAreAlwaysPresent) {
    // The handler needs a MainWindow, so its wiring is read from the source.
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(), "RemoteControl::cmdIndieReviewPartition");
    EXPECT_NE(body.find("env[\"oversized\"] = !oversizedLanes.isEmpty()"),
              std::string::npos);
    EXPECT_NE(body.find("env[\"oversized_lanes\"] = ol;\n    if (!oversizedLanes.isEmpty())"),
              std::string::npos);
}

// ANTS-7831 — a tests/ directory below the top level is a test tree too, with
// or without declared test_roots: UT_MonsterHunt's analysis/mapcheck/tests
// came back unlabelled. A nested specs/ stays unlabelled: docs/specs is prose.
TEST(IndieReviewComputedPartition, Ants7831NestedTestsDirIsLabelled) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = seedProse(tmp, QStringList{
        QStringLiteral("engine/core.py"),
        QStringLiteral("analysis/tests/test_a.py"),
        QStringLiteral("analysis/mapcheck/tests/test_x.py"),
        QStringLiteral("docs/specs/gen.py"),
    });
    for (const bool declared : {false, true}) {
        if (declared)
            writeFile(root, QStringLiteral(".ants/project.json"),
                      QByteArray("{\"test_roots\":[\"analysis/tests\"]}\n"));
        const auto lanes = IndieReviewEngine::deriveComputedPartition(root);
        const auto *nested = laneNamed(lanes, QStringLiteral("analysis/mapcheck/tests"));
        const auto *specs  = laneNamed(lanes, QStringLiteral("docs/specs"));
        ASSERT_NE(nested, nullptr) << "declared=" << declared;
        ASSERT_NE(specs, nullptr) << "declared=" << declared;
        EXPECT_EQ(nested->kind, QStringLiteral("tests")) << "declared=" << declared;
        EXPECT_TRUE(specs->kind.isEmpty()) << "declared=" << declared;
    }
}
