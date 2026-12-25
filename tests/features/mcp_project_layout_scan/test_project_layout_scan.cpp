// Feature-conformance test for ANTS-1430 ProjectLayoutEngine.
// See tests/features/mcp_project_layout_scan/spec.md.

#include <gtest/gtest.h>

#include "projectlayoutengine.h"
#include "../../_support/peak_memory.h"
#include "sessionmemoryengine.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QTemporaryDir>
#include <QTextStream>

namespace PLE = ProjectLayoutEngine;

namespace {

void writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(body);
}

// An hour-old modification time, so a backdated scan still sees the file as
// unchanged and only the file a test edits afterwards can make it stale.
void makeOld(const QString &path) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::ReadWrite));
    ASSERT_TRUE(f.setFileTime(QDateTime::currentDateTime().addSecs(-3600),
                              QFileDevice::FileModificationTime));
}

}  // namespace

// INV-1 — empty project: scan returns mostly-empty envelope but
// probedPaths enumerates every well-known path the scanner tried.
TEST(ProjectLayoutEngine, ScanEmptyDirReturnsEmptyEnvelope) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.rootCwd,                 td.path());
    EXPECT_TRUE(env.roadmap.path.isEmpty());
    EXPECT_TRUE(env.roadmap.format.isEmpty());
    EXPECT_EQ(env.roadmap.bulletCountEstimate, 0);
    EXPECT_EQ(env.roadmap.sizeBytes,           qint64(0));
    EXPECT_TRUE(env.changelog.path.isEmpty());
    EXPECT_TRUE(env.specsDir.isEmpty());
    EXPECT_TRUE(env.standardsDir.isEmpty());
    EXPECT_TRUE(env.adrDir.isEmpty());
    EXPECT_TRUE(env.appstreamMetainfo.isEmpty());
    EXPECT_TRUE(env.counterFile.isEmpty());
    // Probed paths include the names we tried even when absent —
    // future scans can re-stat them for invalidation.
    EXPECT_TRUE(env.probedPaths.contains(QStringLiteral("ROADMAP.md")));
    EXPECT_TRUE(env.probedPaths.contains(QStringLiteral("CHANGELOG.md")));
    EXPECT_TRUE(env.probedPaths.contains(QStringLiteral("docs/specs")));
    EXPECT_TRUE(env.probedPaths.contains(QStringLiteral("docs/standards")));
    EXPECT_TRUE(env.probedPaths.contains(QStringLiteral("docs/decisions")));
    EXPECT_TRUE(env.probedPaths.contains(QStringLiteral(".roadmap-counter")));
}

// INV-2a — Ants-format detection: marker present → "ants-v1".
TEST(ProjectLayoutEngine, ScanDetectsAntsV1Marker) {
    QTemporaryDir td;
    writeFile(td.path() + "/ROADMAP.md",
        "<!-- ants-roadmap-format: 1 -->\n"
        "# Roadmap\n\n"
        "## Open\n"
        "- ✅ [ANTS-0001] **Shipped item**\n"
        "- 📋 [ANTS-0002] **Planned item**\n"
        "- 🚧 [ANTS-0003] **In progress**\n");
    writeFile(td.path() + "/CHANGELOG.md", "# Changelog\n");
    QDir(td.path()).mkpath(QStringLiteral("docs/specs"));
    QDir(td.path()).mkpath(QStringLiteral("docs/standards"));
    writeFile(td.path() + "/.roadmap-counter", "42\n");

    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.roadmap.path,                QString("ROADMAP.md"));
    EXPECT_EQ(env.roadmap.format,              QString("ants-v1"));
    EXPECT_TRUE(env.roadmap.formatMarkerPresent);
    EXPECT_EQ(env.roadmap.bulletCountEstimate, 3);
    EXPECT_GT(env.roadmap.sizeBytes,           qint64(0));
    EXPECT_EQ(env.changelog.path,              QString("CHANGELOG.md"));
    EXPECT_EQ(env.specsDir,                    QString("docs/specs"));
    EXPECT_EQ(env.standardsDir,                QString("docs/standards"));
    EXPECT_TRUE(env.adrDir.isEmpty());  // not created
    EXPECT_EQ(env.counterFile,                 QString(".roadmap-counter"));
}

// INV-2b — GFM task-list detection: no marker, `- [ ]`/`- [x]`
// bullets → "github-task-list".
TEST(ProjectLayoutEngine, ScanDetectsGfmTaskList) {
    QTemporaryDir td;
    writeFile(td.path() + "/ROADMAP.md",
        "# Vestige Roadmap\n\n"
        "## Phase 11A\n"
        "- [x] **Sh4.** Shipped item\n"
        "- [ ] **Ed1.** Planned item\n"
        "- [ ] **Ed2.** Another planned item\n");

    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.roadmap.format,              QString("github-task-list"));
    EXPECT_FALSE(env.roadmap.formatMarkerPresent);
    EXPECT_EQ(env.roadmap.bulletCountEstimate, 3);
}

// INV-2c — unrecognised file: no marker, no GFM bullets → "unknown".
TEST(ProjectLayoutEngine, ScanReportsUnknownOnForeignFile) {
    QTemporaryDir td;
    writeFile(td.path() + "/ROADMAP.md",
        "# Random prose\n\n"
        "This file is not in any recognised roadmap format.\n");

    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.roadmap.format, QString("unknown"));
    EXPECT_EQ(env.roadmap.bulletCountEstimate, 0);
}

// INV-2d — AppStream metainfo glob discovers first .metainfo.xml.
TEST(ProjectLayoutEngine, ScanFindsAppStreamMetainfo) {
    QTemporaryDir td;
    writeFile(td.path() + "/packaging/com.example.app.metainfo.xml",
              "<component></component>");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.appstreamMetainfo,
              QString("packaging/com.example.app.metainfo.xml"));
}

// ANTS-4439 (reported by Fin Break) — every probe was SINGLE-LEVEL, and a
// project packaging for more than one distro puts each recipe in its own
// directory. finbreak's file is at packaging/obs/…metainfo.xml, beside
// packaging/flatpak/, and came back as an empty string — indistinguishable from
// a project shipping no AppStream metadata at all, which is the opposite
// behaviour. A release path keyed on the field silently skips the release-notes
// sync and nobody learns why.
TEST(ProjectLayoutEngine, Ants4439FindsMetainfoOneLevelUnderPackaging) {
    QTemporaryDir td;
    // The reported layout: two distro recipes side by side, nothing flat.
    writeFile(td.path() + "/packaging/flatpak/flatpak-build.yaml", "x: 1\n");
    writeFile(td.path() + "/packaging/obs/io.github.milnet01.finbreak.metainfo.xml",
              "<component></component>");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.appstreamMetainfo,
              QString("packaging/obs/io.github.milnet01.finbreak.metainfo.xml"));
}

TEST(ProjectLayoutEngine, Ants4439FindsMetainfoOneLevelUnderPkg) {
    QTemporaryDir td;
    writeFile(td.path() + "/pkg/arch/com.example.app.metainfo.xml",
              "<component></component>");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.appstreamMetainfo,
              QString("pkg/arch/com.example.app.metainfo.xml"));
}

// Probe ORDER is the guarantee that this widening cannot change an answer that
// already resolved: every flat *.metainfo.xml candidate is tried before any
// nested one. Without it a project carrying both would start reporting the
// nested file, which is a silent behaviour change for projects that were fine.
TEST(ProjectLayoutEngine, Ants4439FlatMetainfoStillBeatsANestedOne) {
    QTemporaryDir td;
    writeFile(td.path() + "/packaging/com.example.flat.metainfo.xml",
              "<component></component>");
    writeFile(td.path() + "/packaging/obs/com.example.nested.metainfo.xml",
              "<component></component>");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.appstreamMetainfo,
              QString("packaging/com.example.flat.metainfo.xml"))
        << "a flat candidate must still win, or the widening silently moves "
           "the answer for projects that already resolved";
}

// The pre-2016 AppStream spelling. Probed after EVERY *.metainfo.xml candidate,
// so a project carrying both keeps the current name.
TEST(ProjectLayoutEngine, Ants4439FindsLegacyAppdataXml) {
    QTemporaryDir td;
    writeFile(td.path() + "/packaging/com.example.app.appdata.xml",
              "<component></component>");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.appstreamMetainfo,
              QString("packaging/com.example.app.appdata.xml"));
}

TEST(ProjectLayoutEngine, Ants4439MetainfoBeatsAppdataEvenWhenNested) {
    QTemporaryDir td;
    // appdata flat, metainfo nested — the current name must still win, which is
    // only true because the pattern loop is the OUTER one.
    writeFile(td.path() + "/packaging/com.example.legacy.appdata.xml",
              "<component></component>");
    writeFile(td.path() + "/packaging/obs/com.example.current.metainfo.xml",
              "<component></component>");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.appstreamMetainfo,
              QString("packaging/obs/com.example.current.metainfo.xml"))
        << "*.metainfo.xml is the current spelling and must be preferred over "
           "a legacy *.appdata.xml wherever either sits";
}

// A widening that does not bump kProbeSetVersion leaves cached envelopes
// serving the old empty answer until 7-day TTL expiry. ANTS-1620 already paid
// for that once, on the ANTS-1493 widening of this same probe set.
TEST(ProjectLayoutEngine, Ants4439ProbeSetVersionWasBumped) {
    EXPECT_GE(PLE::kProbeSetVersion, 7)
        << "widening the AppStream probe set requires a kProbeSetVersion bump, "
           "or pre-existing caches keep the narrow answer until TTL";
}

// INV-3 — mtime invalidation: cache fresh when nothing changed;
// advance a probed path's mtime → isStale returns true.
TEST(ProjectLayoutEngine, IsStaleOnMtimeAdvance) {
    QTemporaryDir td;
    writeFile(td.path() + "/ROADMAP.md", "# Roadmap\n");
    auto env = PLE::scanLayout(td.path());
    // Pretend a small time has passed since the scan.
    const qint64 nowMs = env.scannedAtMs + 5;
    EXPECT_FALSE(PLE::isStale(env, nowMs));
    // ANTS-1471 — deterministic, no wall-clock sleep. isStale compares
    // each probed path's live mtime against cached.scannedAtMs, so
    // backdating scannedAtMs 2 s into the past makes the file's existing
    // (seconds-granular, truncated-down) mtime strictly newer than the
    // scan time — the staleness signal fires without waiting out the 1 s
    // filesystem mtime granularity. The re-write expresses the "file
    // changed after the scan" intent; the assertion no longer depends on
    // it landing in a later mtime second (was a QThread::msleep(1100)
    // flake on loaded CI runners).
    env.scannedAtMs = nowMs - 2000;
    writeFile(td.path() + "/ROADMAP.md", "# Roadmap (edited)\n");
    EXPECT_TRUE(PLE::isStale(env,
        QDateTime::currentMSecsSinceEpoch()));
}

// INV-3b (ANTS-6629) — a file found at scan time and deleted since makes
// the cache stale, so roadmap_found:true does not outlive the file.
TEST(ProjectLayoutEngine, Ants6629IsStaleWhenDiscoveredFileIsDeleted) {
    QTemporaryDir td;
    writeFile(td.path() + "/ROADMAP.md", "# Roadmap\n");
    const auto env = PLE::scanLayout(td.path());
    ASSERT_FALSE(env.roadmap.path.isEmpty());
    EXPECT_FALSE(PLE::isStale(env, env.scannedAtMs + 5));
    ASSERT_TRUE(QFile::remove(td.path() + "/ROADMAP.md"));
    EXPECT_TRUE(PLE::isStale(env, env.scannedAtMs + 5));
}

// INV-3c (ANTS-6987) — a roadmap declared in .ants/project.json is probed,
// so editing it makes the cache stale before the TTL. The scan time is
// backdated as in IsStaleOnMtimeAdvance; no other probed path exists.
TEST(ProjectLayoutEngine, Ants6987IsStaleOnDeclaredRoadmapEdit) {
    QTemporaryDir td;
    writeFile(td.path() + "/.ants/project.json", R"({"roadmap": "PLAN.md"})");
    writeFile(td.path() + "/PLAN.md", "# Plan\n");
    // project.json is probed too: age both, so only the PLAN.md edit is new.
    makeOld(td.path() + "/.ants/project.json");
    makeOld(td.path() + "/PLAN.md");
    auto env = PLE::scanLayout(td.path());
    ASSERT_EQ(env.roadmap.path, QStringLiteral("PLAN.md"));
    EXPECT_TRUE(env.probedPaths.contains(QStringLiteral("PLAN.md")));
    EXPECT_FALSE(PLE::isStale(env, env.scannedAtMs + 5));
    env.scannedAtMs -= 2000;
    writeFile(td.path() + "/PLAN.md", "# Plan (edited)\n");
    EXPECT_TRUE(PLE::isStale(env, QDateTime::currentMSecsSinceEpoch()));
}

// INV-3d (ANTS-7049) — a declared changelog is probed as the roadmap is.
TEST(ProjectLayoutEngine, Ants7049IsStaleOnDeclaredChangelogEdit) {
    QTemporaryDir td;
    writeFile(td.path() + "/.ants/project.json", R"({"changelog": "NEWS.md"})");
    writeFile(td.path() + "/NEWS.md", "# News\n");
    makeOld(td.path() + "/.ants/project.json");
    makeOld(td.path() + "/NEWS.md");
    auto env = PLE::scanLayout(td.path());
    ASSERT_EQ(env.changelog.path, QStringLiteral("NEWS.md"));
    EXPECT_TRUE(env.probedPaths.contains(QStringLiteral("NEWS.md")));
    EXPECT_FALSE(PLE::isStale(env, env.scannedAtMs + 5));
    env.scannedAtMs -= 2000;
    writeFile(td.path() + "/NEWS.md", "# News (edited)\n");
    EXPECT_TRUE(PLE::isStale(env, QDateTime::currentMSecsSinceEpoch()));
}

// INV-3e (ANTS-7049) — .ants/project.json itself is probed, so pointing the
// project at another roadmap or changelog refreshes the cache.
TEST(ProjectLayoutEngine, Ants7049IsStaleOnProjectSettingsEdit) {
    QTemporaryDir td;
    writeFile(td.path() + "/.ants/project.json", R"({"roadmap": "PLAN.md"})");
    writeFile(td.path() + "/PLAN.md", "# Plan\n");
    makeOld(td.path() + "/.ants/project.json");
    makeOld(td.path() + "/PLAN.md");
    auto env = PLE::scanLayout(td.path());
    env.scannedAtMs -= 2000;
    EXPECT_FALSE(PLE::isStale(env, QDateTime::currentMSecsSinceEpoch()))
        << "nothing edited yet";
    writeFile(td.path() + "/.ants/project.json", R"({"roadmap": "OTHER.md"})");
    EXPECT_TRUE(PLE::isStale(env, QDateTime::currentMSecsSinceEpoch()));
}

// INV-3f (ANTS-7289) — a declared specs_dir is probed and discovered, so
// removing the folder makes the cache stale. Checked with a plain and a
// "./…/" spelling, both of which ProjectSettings::specsDirOf accepts.
TEST(ProjectLayoutEngine, Ants7289IsStaleWhenDeclaredSpecsDirIsRemoved) {
    for (const char *spelling : {"design/specs", "./design/specs/"}) {
        SCOPED_TRACE(spelling);
        QTemporaryDir td;
        writeFile(td.path() + "/.ants/project.json",
                  QByteArray(R"({"specs_dir": ")") + spelling + "\"}");
        writeFile(td.path() + "/design/specs/a.md", "# A\n");
        makeOld(td.path() + "/.ants/project.json");
        auto env = PLE::scanLayout(td.path());
        ASSERT_EQ(env.specsDir, QString::fromLatin1(spelling));
        EXPECT_TRUE(env.probedPaths.contains(QString::fromLatin1(spelling)));
        EXPECT_FALSE(PLE::isStale(env, env.scannedAtMs + 5));
        ASSERT_TRUE(QDir(td.path() + "/design/specs").removeRecursively());
        EXPECT_TRUE(PLE::isStale(env, env.scannedAtMs + 5));
    }
}

// INV-3g (ANTS-7289) — a folder named CHANGELOG.md is not a changelog, as a
// declared changelog that is a folder is not.
TEST(ProjectLayoutEngine, Ants7289FolderNamedChangelogIsNotChosen) {
    QTemporaryDir td;
    ASSERT_TRUE(QDir().mkpath(td.path() + "/CHANGELOG.md"));
    writeFile(td.path() + "/CHANGELOG.yaml", "releases: []\n");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.changelog.path, QStringLiteral("CHANGELOG.yaml"));
}

// INV-4 — TTL invalidation: a cached envelope older than ttlDays
// is stale even if nothing changed on disk.
TEST(ProjectLayoutEngine, IsStaleOnTtlExpiry) {
    QTemporaryDir td;
    writeFile(td.path() + "/ROADMAP.md", "# Roadmap\n");
    auto env = PLE::scanLayout(td.path());
    const qint64 ttlMs =
        static_cast<qint64>(env.ttlDays) * 24 * 3600 * 1000;
    EXPECT_FALSE(PLE::isStale(env, env.scannedAtMs + ttlMs));
    EXPECT_TRUE (PLE::isStale(env, env.scannedAtMs + ttlMs + 1));
}

// INV-9 (ANTS-8094) — a scan from the future (the clock moved back) and a
// deleted settings file both make the cached answer stale.
TEST(ProjectLayoutEngine, Ants8094IsStaleOnClockBackAndDeletedSettings) {
    QTemporaryDir td;
    writeFile(td.path() + "/ROADMAP.md", "# Roadmap\n");
    writeFile(td.path() + "/PLAN.md", "# Plan\n");
    writeFile(td.path() + "/.ants/project.json", R"({"roadmap": "PLAN.md"})");
    for (const char *f : {"/ROADMAP.md", "/PLAN.md", "/.ants/project.json"})
        makeOld(td.path() + QLatin1String(f));
    const auto env = PLE::scanLayout(td.path());
    ASSERT_EQ(env.roadmap.path, QStringLiteral("PLAN.md"));
    EXPECT_FALSE(PLE::isStale(env, env.scannedAtMs + 5));
    EXPECT_TRUE(PLE::isStale(env, env.scannedAtMs - 60000));
    ASSERT_TRUE(QFile::remove(td.path() + "/.ants/project.json"));
    EXPECT_TRUE(PLE::isStale(env, env.scannedAtMs + 5));
}

// INV-4b — scannedAtMs <= 0 (uninitialised cache) is always stale.
TEST(ProjectLayoutEngine, IsStaleOnUninitialised) {
    PLE::LayoutEnvelope env;
    EXPECT_TRUE(PLE::isStale(env, 1000));
}

// INV-5 / INV-6 — round-trip fidelity. fromJson(toJson(env)) yields
// an equivalent envelope.
TEST(ProjectLayoutEngine, JsonRoundTrip) {
    QTemporaryDir td;
    writeFile(td.path() + "/ROADMAP.md",
        "<!-- ants-roadmap-format: 1 -->\n"
        "- ✅ [ANTS-0001] **A**\n"
        "- 📋 [ANTS-0002] **B**\n");
    writeFile(td.path() + "/CHANGELOG.md", "# CHANGELOG\n");
    writeFile(td.path() + "/.roadmap-counter", "7\n");
    QDir(td.path()).mkpath(QStringLiteral("docs/specs"));
    QDir(td.path()).mkpath(QStringLiteral("docs/decisions"));
    writeFile(td.path() + "/packaging/com.example.app.metainfo.xml",
              "<component></component>");

    const auto a = PLE::scanLayout(td.path());
    const auto j = PLE::toJson(a);
    const auto b = PLE::fromJson(j);
    EXPECT_EQ(a.adrDir, QStringLiteral("docs/decisions"));
    // The key names callers read: a rename on both sides would round-trip.
    QStringList keys{"scanned_at_ms", "ttl_days", "root_cwd", "roadmap", "changelog",
                     "specs_dir", "phases_dir", "standards_dir", "adr_dir",
                     "appstream_metainfo", "counter_file", "probed_paths",
                     "probe_set_version", "discovered", "roadmap_found",
                     "changelog_found", "standards_files"};
    keys.sort();
    EXPECT_EQ(j.keys(), keys);
    QStringList roadmapKeys{"path", "format", "format_marker_present",
                            "bullet_count_estimate", "size_bytes", "mtime_ms",
                            "sniffer_branches_tried"};
    roadmapKeys.sort();
    EXPECT_EQ(j.value("roadmap").toObject().keys(), roadmapKeys);
    EXPECT_EQ(b.scannedAtMs,                a.scannedAtMs);
    EXPECT_EQ(b.ttlDays,                    a.ttlDays);
    EXPECT_EQ(b.rootCwd,                    a.rootCwd);
    EXPECT_EQ(b.roadmap.path,               a.roadmap.path);
    EXPECT_EQ(b.roadmap.format,             a.roadmap.format);
    EXPECT_EQ(b.roadmap.formatMarkerPresent,a.roadmap.formatMarkerPresent);
    EXPECT_EQ(b.roadmap.bulletCountEstimate,a.roadmap.bulletCountEstimate);
    EXPECT_EQ(b.roadmap.sizeBytes,          a.roadmap.sizeBytes);
    EXPECT_EQ(b.roadmap.mtimeMs,            a.roadmap.mtimeMs);
    EXPECT_EQ(b.changelog.path,             a.changelog.path);
    EXPECT_EQ(b.changelog.sizeBytes,        a.changelog.sizeBytes);
    EXPECT_EQ(b.specsDir,                   a.specsDir);
    EXPECT_EQ(b.standardsDir,               a.standardsDir);
    EXPECT_EQ(b.adrDir,                     a.adrDir);
    EXPECT_EQ(b.appstreamMetainfo,          a.appstreamMetainfo);
    EXPECT_EQ(b.counterFile,                a.counterFile);
    EXPECT_EQ(b.probedPaths,                a.probedPaths);
    // ANTS-1574 — standards_files[] round-trips even when empty.
    EXPECT_EQ(b.standardsFiles,             a.standardsFiles);
    // ANTS-1620 — probe-set version round-trips.
    EXPECT_EQ(b.probeSetVersion,            a.probeSetVersion);
}

// ANTS-1574 INV-A — data/changelog.yaml is recognised as the changelog
// when no CHANGELOG.{md,yaml,yml} exists at root.
TEST(ProjectLayoutEngine, DataChangelogYamlIsRecognised) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    writeFile(td.path() + "/data/changelog.yaml",
              "- version: 1.0\n  date: 2026-05-18\n");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.changelog.path, QString("data/changelog.yaml"));
    EXPECT_TRUE(env.discovered.contains(QString("data/changelog.yaml")));
}

// ANTS-1574 INV-B — root CHANGELOG.md still wins over data/changelog.yaml
// (probe order: canonical root first).
TEST(ProjectLayoutEngine, RootChangelogStillWinsOverDataYaml) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    writeFile(td.path() + "/CHANGELOG.md",         "# Changelog\n");
    writeFile(td.path() + "/data/changelog.yaml",  "- version: x\n");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.changelog.path, QString("CHANGELOG.md"));
}

// ANTS-1574 INV-C — standards-name fallback: when docs/standards/ is
// absent, a docs/*STANDARD*.md ≥ 100 lines populates standardsFiles[].
TEST(ProjectLayoutEngine, StandardsNameGlobFallbackPopulatesField) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    QByteArray body = "# Project design standards\n";
    for (int i = 0; i < 120; ++i) body.append("line\n");
    writeFile(td.path() + "/docs/RETRODB_DESIGN_STANDARDS.md", body);

    const auto env = PLE::scanLayout(td.path());
    EXPECT_TRUE(env.standardsDir.isEmpty())
        << "standards_dir must stay empty (no canonical dir found)";
    EXPECT_TRUE(env.standardsFiles.contains(
        QString("docs/RETRODB_DESIGN_STANDARDS.md")));
    EXPECT_TRUE(env.discovered.contains(
        QString("docs/RETRODB_DESIGN_STANDARDS.md")))
        << "fallback hit must also be folded into discovered[]";
}

// ANTS-1574 INV-D — sub-threshold stub files (< 100 lines) are NOT
// promoted by the name-glob fallback.
TEST(ProjectLayoutEngine, StandardsNameGlobFallbackRejectsShortStubs) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    writeFile(td.path() + "/docs/STYLE.md",
              "# Style\nL1\nL2\nL3\nL4\nL5\n");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_TRUE(env.standardsFiles.isEmpty());
    EXPECT_FALSE(env.discovered.contains(QString("docs/STYLE.md")));
}

// ANTS-1632 INV-10a — mixed-format roadmaps: file contains BOTH
// GFM task-list and ants-v1 emoji bullets, no format marker → the
// sniffer returns "mixed" instead of dropping out to "unknown".
TEST(ProjectLayoutEngine, ScanDetectsMixedFormatRoadmap) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    writeFile(td.path() + "/ROADMAP.md",
        "# Roadmap\n\n"
        "## Newer slice (GFM)\n"
        "- [x] **Sh1.** Shipped item\n"
        "- [ ] **Ed1.** Planned item\n\n"
        "## Older slice (ants-v1)\n"
        "- ✅ [ANTS-0001] **Done**\n"
        "- 📋 [ANTS-0002] **Planned**\n"
        "- 🚧 [ANTS-0003] **In progress**\n");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.roadmap.format, QString("mixed"));
    EXPECT_FALSE(env.roadmap.formatMarkerPresent);
    // bullet_count_estimate counts the union of both shapes.
    EXPECT_EQ(env.roadmap.bulletCountEstimate, 5);
}

// ANTS-1632 INV-10b — ants-v1 emoji-only ROADMAP (no format marker,
// no GFM bullets) is detected as "ants-v1" not "unknown". Prior to
// 1632 the sniffer required the format marker to call a file ants-v1.
TEST(ProjectLayoutEngine, ScanDetectsAntsV1WithoutMarker) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    writeFile(td.path() + "/ROADMAP.md",
        "# Roadmap\n\n"
        "## Open\n"
        "- ✅ [ANTS-0001] **Done**\n"
        "- 📋 [ANTS-0002] **Planned**\n");
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.roadmap.format, QString("ants-v1"));
    EXPECT_FALSE(env.roadmap.formatMarkerPresent)
        << "ANTS-1632: marker absent — format inferred from emoji "
           "bullets, formatMarkerPresent stays false";
    EXPECT_EQ(env.roadmap.bulletCountEstimate, 2);
}

// ANTS-1620 INV-9a — fresh scan tags the envelope with the current
// probe-set version; isStale returns false for the version it just
// produced.
TEST(ProjectLayoutEngine, ProbeSetVersionStampedOnScan) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.probeSetVersion, PLE::kProbeSetVersion);
    EXPECT_FALSE(PLE::isStale(env, env.scannedAtMs + 100));
}

// ANTS-1620 INV-9b — cached envelope with stale probe-set version
// (i.e. pre-widening) is invalidated regardless of mtime/TTL. This
// is the contract failure mode: pre-ANTS-1493 caches surfaced a
// narrow probed_paths[] echo until natural TTL expiry, hiding the
// fact that docs/private/ etc. were now probed.
TEST(ProjectLayoutEngine, IsStaleWhenProbeSetVersionRegressed) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    auto env = PLE::scanLayout(td.path());
    env.probeSetVersion = PLE::kProbeSetVersion - 1;
    EXPECT_TRUE(PLE::isStale(env, env.scannedAtMs + 100));
}

// ANTS-1620 INV-9c — fromJson on a pre-1620 envelope (no
// probe_set_version field) defaults the version to 0, which is
// < kProbeSetVersion ⇒ isStale invalidates.
TEST(ProjectLayoutEngine, LegacyEnvelopeWithoutProbeSetVersionIsStale) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    const auto fresh = PLE::scanLayout(td.path());
    auto j = PLE::toJson(fresh);
    j.remove(QStringLiteral("probe_set_version"));
    const auto legacy = PLE::fromJson(j);
    EXPECT_EQ(legacy.probeSetVersion, 0);
    EXPECT_TRUE(PLE::isStale(legacy, legacy.scannedAtMs + 100));
}

// ANTS-1620 INV-9d — fresh scan's probed_paths[] surfaces the
// widened ANTS-1493 candidates (docs/private/, docs/internal/,
// docs/fork/) even when none of those directories exist on disk.
// Contract: the echo must list every path actually probed.
TEST(ProjectLayoutEngine, ProbedPathsIncludeWidenedForkCandidates) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    const auto env = PLE::scanLayout(td.path());
    EXPECT_TRUE(env.probedPaths.contains(
        QStringLiteral("docs/private/ROADMAP.md")));
    EXPECT_TRUE(env.probedPaths.contains(
        QStringLiteral("docs/internal/ROADMAP.md")));
    EXPECT_TRUE(env.probedPaths.contains(
        QStringLiteral("docs/fork/ROADMAP.md")));
    EXPECT_TRUE(env.probedPaths.contains(
        QStringLiteral("docs/private/CHANGELOG.md")));
    EXPECT_TRUE(env.probedPaths.contains(
        QStringLiteral("docs/private/specs")));
}

// ANTS-1574 INV-E / ANTS-2138 — when docs/standards/ exists, the
// name-glob fallback is suppressed (it must not promote a docs/*.md
// from OUTSIDE the canonical dir), but standards_files now enumerates
// the *.md INSIDE the canonical dir so the field reflects reality.
TEST(ProjectLayoutEngine, StandardsNameGlobFallbackSkippedWhenDirPresent) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    QDir(td.path()).mkpath(QStringLiteral("docs/standards"));
    writeFile(td.path() + "/docs/standards/coding.md", "x");
    QByteArray body = "# Design\n";
    for (int i = 0; i < 200; ++i) body.append("line\n");
    writeFile(td.path() + "/docs/EXTRA_DESIGN_GUIDE.md", body);

    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.standardsDir, QString("docs/standards"));
    // ANTS-2138 — the canonical dir's own *.md is enumerated...
    EXPECT_TRUE(env.standardsFiles.contains(
        QString("docs/standards/coding.md")))
        << "canonical standards dir *.md must populate standards_files";
    // ...but the name-glob fallback must NOT promote docs/*.md from
    // outside the canonical dir.
    EXPECT_FALSE(env.standardsFiles.contains(
        QString("docs/EXTRA_DESIGN_GUIDE.md")))
        << "fallback must not fire when a canonical dir resolved";
}

// ANTS-2138 — a populated canonical docs/standards/ dir enumerates ALL
// its *.md into standards_files, sorted, with no name-regex/min-lines
// filter (every file in a dedicated standards dir IS a standard). The
// bug this regression-locks: standards_dir resolved but standards_files
// stayed [] because enumeration only ran in the no-canonical-dir branch.
TEST(ProjectLayoutEngine, StandardsDirEnumeratesMarkdownFiles) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    QDir(td.path()).mkpath(QStringLiteral("docs/standards"));
    writeFile(td.path() + "/docs/standards/coding.md",  "# Coding\n");
    writeFile(td.path() + "/docs/standards/testing.md", "# Testing\n");
    writeFile(td.path() + "/docs/standards/commits.md", "# Commits\n");
    // A non-markdown file must be ignored.
    writeFile(td.path() + "/docs/standards/notes.txt", "ignore me\n");

    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.standardsDir, QString("docs/standards"));
    const QStringList expected = {
        QStringLiteral("docs/standards/coding.md"),
        QStringLiteral("docs/standards/commits.md"),
        QStringLiteral("docs/standards/testing.md"),
    };
    EXPECT_EQ(env.standardsFiles, expected)
        << "standards_files must enumerate the resolved dir's *.md, sorted";
    // INV-7 — nothing was cut, so nothing is announced.
    const QJsonObject j = PLE::toJson(env);
    EXPECT_FALSE(j.contains(QStringLiteral("standards_files_truncated")));
    EXPECT_FALSE(j.contains(QStringLiteral("standards_files_total")));
}

// ANTS-5106 / INV-7 — the envelope is cached through session_memory,
// which refuses a value over kMaxValueBytes. An unbounded standards
// list made a large project's envelope too big to store, so every call
// rescanned. The list is bounded, a sorted prefix is kept, and the cut
// is announced with the true total.
TEST(ProjectLayoutEngine, Ants5106LargeStandardsDirStillFitsTheCache) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    constexpr int kFiles = 1000;
    for (int i = 0; i < kFiles; ++i)
        writeFile(td.path() + QStringLiteral(
                      "/docs/standards/%1-a-fairly-long-standard-name.md")
                      .arg(i, 4, 10, QLatin1Char('0')),
                  "# S\n");

    const auto env = PLE::scanLayout(td.path());
    const QJsonObject j = PLE::toJson(env);
    EXPECT_LE(SessionMemoryEngine::serializedSize(QJsonValue(j)),
              SessionMemoryEngine::kMaxValueBytes)
        << "the envelope must fit session_memory's per-value cap";
    ASSERT_FALSE(env.standardsFiles.isEmpty());
    EXPECT_LT(env.standardsFiles.size(), kFiles);
    EXPECT_EQ(env.standardsFiles.first(),
              QStringLiteral("docs/standards/0000-a-fairly-long-standard-name.md"));
    EXPECT_TRUE(j.value(QStringLiteral("standards_files_truncated")).toBool());
    EXPECT_EQ(j.value(QStringLiteral("standards_files_total")).toInt(), kFiles);
    // The announcement survives the cache round trip.
    const QJsonObject again = PLE::toJson(PLE::fromJson(j));
    EXPECT_EQ(again.value(QStringLiteral("standards_files_total")).toInt(),
              kFiles);
}

// ANTS-5106 / INV-7 — the docs/*STANDARD*.md fallback feeds both
// standards_files and discovered[], so it is bounded the same way.
TEST(ProjectLayoutEngine, Ants5106LargeStandardsFallbackStillFitsTheCache) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    QByteArray body;
    for (int i = 0; i < 100; ++i) body.append("line\n");
    constexpr int kFiles = 400;
    for (int i = 0; i < kFiles; ++i)
        writeFile(td.path() + QStringLiteral(
                      "/docs/%1_A_FAIRLY_LONG_CODING_STANDARD.md")
                      .arg(i, 4, 10, QLatin1Char('0')),
                  body);

    const auto env = PLE::scanLayout(td.path());
    ASSERT_TRUE(env.standardsDir.isEmpty());
    const QJsonObject j = PLE::toJson(env);
    EXPECT_LE(SessionMemoryEngine::serializedSize(QJsonValue(j)),
              SessionMemoryEngine::kMaxValueBytes)
        << "the envelope must fit session_memory's per-value cap";
    EXPECT_LT(env.standardsFiles.size(), kFiles);
    EXPECT_TRUE(j.value(QStringLiteral("standards_files_truncated")).toBool());
    EXPECT_EQ(j.value(QStringLiteral("standards_files_total")).toInt(), kFiles);
}

// ANTS-1903 guard — a preamble longer than the head sniff hides the bullets
// from it; the full-body pass still finds the format and counts them.
TEST(ProjectLayoutEngine, Ants1903LongPreambleIsSniffedInFull) {
    QTemporaryDir td;
    QByteArray body = "# Roadmap\n\n";
    while (body.size() < 16 * 1024) body += "Prose that is not a bullet.\n";
    body += "- [ ] one\n- [x] two\n";
    writeFile(td.path() + "/ROADMAP.md", body);

    const auto env = PLE::scanLayout(td.path());
    EXPECT_EQ(env.roadmap.format, QString("github-task-list"));
    EXPECT_TRUE(env.roadmap.snifferTrace.fullScan);
    EXPECT_EQ(env.roadmap.bulletCountEstimate, 2);
}

// ANTS-6510 — the roadmap is read a line at a time, never held whole. The
// fixture ends in one 64 MiB line, a sparse run of NUL bytes.
TEST(ProjectLayoutEngine, Ants6510RoadmapIsNotHeldWhole) {
    ANTS_TEST_SKIP_UNDER_ASAN();
    QTemporaryDir td;
    const QString path = td.path() + "/ROADMAP.md";
    writeFile(path, "# Roadmap\n- [ ] one\n");
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::ReadWrite));
        ASSERT_TRUE(f.resize(qint64(64) * 1024 * 1024));
    }
    const int grew = ants_test::peakGrowthMiB([&] {
        const auto env = PLE::scanLayout(td.path());
        return env.roadmap.bulletCountEstimate == 1;
    });
    EXPECT_NE(grew, 251) << "the scan must still count the one bullet";
    EXPECT_GE(grew, 0) << "fork failed";
    EXPECT_LE(grew, 16) << "peak memory grew " << grew << " MiB scanning the roadmap";
}

// INV-8 (ANTS-7271) — project_layout finds a roadmap in every folder the
// roadmap verbs probe, and the widening bumped the probe-set version.
TEST(ProjectLayoutEngine, Ants7271FindsRoadmapInEveryVerbFolder) {
    for (const QString &rel : {QStringLiteral("docs/ROADMAP.md"),
                              QStringLiteral(".github/roadmap.md")}) {
        QTemporaryDir td;
        ASSERT_TRUE(td.isValid());
        writeFile(td.path() + QLatin1Char('/') + rel, "# Roadmap\n");
        const auto env = PLE::scanLayout(td.path());
        EXPECT_EQ(env.roadmap.path, rel) << rel.toStdString();
    }
    EXPECT_GE(PLE::kProbeSetVersion, 10)
        << "widening the roadmap probe set requires a kProbeSetVersion bump";
}
