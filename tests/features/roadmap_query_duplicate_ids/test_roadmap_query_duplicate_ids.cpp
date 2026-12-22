// ANTS-1646 — feature-conformance test for roadmap_query's
// duplicate-ID envelope field + cache plumbing. Source-grep style
// matches sibling roadmap_query feature tests.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "roadmapindex.h"
#include "remotecontrol.h"   // ANTS-4546 — drives the verb end to end

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <map>
#include <sstream>
#include <string>

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

int count(const std::string &hay, const std::string &needle) {
    int n = 0;
    std::string::size_type pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) {
        ++n;
        pos += needle.size();
    }
    return n;
}

}  // namespace

// INV-1 — helper exists and skips empty-id entries.
TEST(roadmap_query_duplicate_ids, Inv1HelperComputesOccurrences) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "rcComputeDuplicateIds"),
           "INV-1: rcComputeDuplicateIds helper present");
    expect(contains(cpp, "occurrences"),
           "INV-1: helper builds an `occurrences` array per id");
    expect(contains(cpp, "section_slug"),
           "INV-1: occurrences carry section_slug");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — recompute on every cache-fill path. Both paths (the refill
// and the shared cold fill) fill m_roadmapCacheBullets through one
// loader, loadBulletCache, which must call the detector after the fill.
TEST(roadmap_query_duplicate_ids, Inv2RecomputeOnCacheFill) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // ANTS-2067 — normalise whitespace so the single needle matches at
    // every indent depth, instead of enumerating indent variants
    // (which silently miss a new indentation).
    const std::string squashed = ants_test::squashWhitespace(cpp);
    const std::string fill =
        "m_roadmapCacheBullets = rcBuildBulletCacheArray(bullets);";
    const std::string recompute =
        "m_roadmapCacheDuplicateIds = "
        "rcComputeDuplicateIds(rc.m_roadmapCacheBullets);";
    // Every whole-roadmap fill is followed by a recompute.
    const int fills = static_cast<int>(
        ants_test::countOccurrences(squashed, fill));
    const int total = static_cast<int>(
        ants_test::countOccurrences(squashed, recompute));
    expect(fills >= 1 && total == fills,
           ("INV-2: one recompute per cache fill expected; found " +
            std::to_string(fills) + " fills and " +
            std::to_string(total) + " recomputes").c_str());
    // The loader holds that pair, and both fill paths go through it.
    const std::string loader = ants_test::slurpFunctionBody(
        cpp, "RemoteControl::RoadmapQueryCall::loadBulletCache(");
    const std::string sqLoader = ants_test::squashWhitespace(loader);
    const auto f = sqLoader.find(fill);
    expect(f != std::string::npos &&
               sqLoader.find(recompute, f) != std::string::npos,
           "INV-2: loadBulletCache recomputes after it fills the cache");
    for (const char *path : {"RemoteControl::RoadmapQueryCall::refillCache(",
                             "RemoteControl::RoadmapQueryCall::fillBulletsIfCold("}) {
        const std::string body = ants_test::slurpFunctionBody(cpp, path);
        expect(body.find("loadBulletCache()") != std::string::npos,
               (std::string("INV-2: ") + path +
                " fills the cache through loadBulletCache").c_str());
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — cache wipe clears the duplicate-id cache alongside the
// other cache members.
TEST(roadmap_query_duplicate_ids, Inv3CacheWipeClearsDescriptors) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "m_roadmapCacheDuplicateIds = QJsonArray();"),
           "INV-3: stale-cache wipe also clears the duplicate-id "
           "cache");
    EXPECT_EQ(0, expect_failures());
}

// INV-4/5 — envelope emission gated on non-empty descriptor,
// reachable from all three response-assembly paths.
TEST(roadmap_query_duplicate_ids, Inv45EmissionGatedAndThreePaths) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The whole cached array goes out on the roadmap-wide shapes
    // (section_index, export); ANTS-7350 scopes the list and id/ids
    // replies to the ids they return, through one method.
    // Avoid the Qt `emit` macro (defined to nothing) — it would
    // strip the identifier.
    const int emitCount = count(cpp,
        "out[\"duplicate_ids\"] = rc.m_roadmapCacheDuplicateIds;");
    expect(emitCount >= 2,
           ("INV-4/5: expected two whole-array emission sites; found " +
            std::to_string(emitCount)).c_str());
    expect(count(cpp, "emitScopedDuplicateIds();") >= 3,
           "INV-5: list, id and ids replies emit the scoped array");
    expect(contains(cpp, "!rc.m_roadmapCacheDuplicateIds.isEmpty()"),
           "INV-4: emission gated on non-empty descriptor (keeps "
           "back-compat envelope shape on a clean roadmap)");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1688 INV-7 — canonical-ID predicate behaviour. The detector
// must key only on the allocated `[A-Za-z][A-Za-z0-9_-]*-<digits>`
// shape; this is the unit reproduction of the cross-session bug where
// a 10-char content-hash nonce / Obsidian `^anchor` token (e.g.
// `35ra39wbn1`) was surfaced as a duplicate "ID" on a legacy roadmap.
TEST(roadmap_query_duplicate_ids, Inv7CanonicalIdPredicate) {
    expect_reset();
    // Accept: real allocated IDs across projects.
    expect(RoadmapIndex::isCanonicalId(QStringLiteral("ANTS-1688")),
           "INV-7: ANTS-1688 is canonical");
    expect(RoadmapIndex::isCanonicalId(QStringLiteral("VEST-0042")),
           "INV-7: multi-letter-prefix VEST-0042 is canonical");
    expect(RoadmapIndex::isCanonicalId(QStringLiteral("PROJ-1")),
           "INV-7: single-digit suffix is canonical");
    // Reject: the bug shapes + empties.
    expect(!RoadmapIndex::isCanonicalId(QStringLiteral("35ra39wbn1")),
           "INV-7: content-hash nonce is NOT a duplicate ID (the "
           "over-report bug)");
    expect(!RoadmapIndex::isCanonicalId(QString()),
           "INV-7: empty id is not canonical");
    expect(!RoadmapIndex::isCanonicalId(QStringLiteral("Sh4")),
           "INV-7: hyphen-less legacy bold-id is not canonical");
    expect(!RoadmapIndex::isCanonicalId(QStringLiteral("ANTS-")),
           "INV-7: prefix without digits is not canonical");
    expect(!RoadmapIndex::isCanonicalId(QStringLiteral("Phase 9F-1")),
           "INV-7: narrator headline with a space is not canonical");
    EXPECT_EQ(0, expect_failures());
}

// ANTS-1688 INV-8 — the detector is wired to the predicate + caps the
// per-ID occurrences tail so a legacy roadmap can't blow the response
// size budget.
TEST(roadmap_query_duplicate_ids, Inv8DetectorFiltersAndCaps) {
    expect_reset();
    const std::string cpp = ants_test::stripComments(ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(),
        "QJsonArray rcComputeDuplicateIds(const QJsonArray &bullets) {"));
    expect(contains(cpp, "RoadmapIndex::isCanonicalId"),
           "INV-8: rcComputeDuplicateIds keys on the canonical-ID "
           "predicate so anchors/hashes don't masquerade as IDs");
    expect(contains(cpp, "truncated_count"),
           "INV-8: occurrences tail capped with a truncated_count "
           "field (payload-shrink for large legacy roadmaps)");
    EXPECT_EQ(0, expect_failures());
}

// INV-6 — MCP descriptor advertises the field.
TEST(roadmap_query_duplicate_ids, Inv6McpDescriptorMentionsField) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    // ANTS-4575 — was a FIXED byte window from a bare `"roadmap_query"`
    // match, bumped 6→7→9 KiB, one bump per feature that touched the
    // schema. Adding the `id_inferred` paragraph pushed both anchors past
    // 9000 (ANTS-1646 to +9536, duplicate_ids to +9622) and reddened this
    // row, which names neither.
    //
    // ANTS-3720 already shipped the fix for exactly this shape and migrated
    // three chronic scrapes; it was explicitly not a blanket sweep, so this
    // one kept its window. Use the helper instead of a fourth bump: it
    // bounds the scrape from this tool's registration to the NEXT one
    // (measured here: 45,693 bytes, ending at roadmap_branch_drift), so it
    // tracks the code and cannot be outgrown.
    const std::string region =
        ants_test::mcpToolDescriptor(ci, "roadmap_query");
    ASSERT_FALSE(region.empty())
        << "INV-6 precondition: roadmap_query descriptor not found in "
           "claudeintegration.cpp";
    expect(contains(region, "duplicate_ids"),
           "INV-6: roadmap_query descriptor names duplicate_ids[] "
           "so the field is discoverable from tools/list");
    expect(contains(region, "ANTS-1646"),
           "INV-6: descriptor anchors the field to ANTS-1646 so a "
           "future audit can trace the rationale");
    EXPECT_EQ(0, expect_failures());
}

// Live-roadmap sanity — the project's own ROADMAP.md must carry
// exactly one bullet per [ANTS-NNNN] id. The historical ANTS-1118
// cross-cite was deduped on 2026-05-20 (the Tier-1 0.7.65 entry is
// now a non-ID cross-reference), so there are zero intentional
// duplicates today. This test fires the moment a NEW collision
// lands — the same hand-edit drift `tools/check-roadmap.sh` guards.
TEST(roadmap_query_duplicate_ids, LiveRoadmapNoDuplicateBullets) {
    expect_reset();
    const std::string md = ants_test::slurpFile(ROADMAP_MD_PATH);
    // Hand-rolled scanner mirroring rcComputeDuplicateIds' predicate
    // (line begins with bullet status emoji + bracketed ANTS-id).
    // ASCII status check + UTF-8 emoji presence is plenty for
    // catching real duplicates; we don't need the full parser here.
    std::string line;
    std::stringstream in(md);
    int dupes = 0;
    std::string dupeNames;
    std::map<std::string, int> seen;
    while (std::getline(in, line)) {
        if (line.size() < 4 || line[0] != '-' || line[1] != ' ')
            continue;
        // Look for "[ANTS-" past the status emoji + space.
        const auto p = line.find("[ANTS-");
        if (p == std::string::npos) continue;
        const auto end = line.find(']', p);
        if (end == std::string::npos) continue;
        const std::string id = line.substr(p, end - p + 1);
        // Require the inside-bracket id to be ANTS-<digits>. Skips
        // the placeholder `[ANTS-NNNN]` literals used in roadmap
        // examples (the doc carries dozens) and the `[ANTS-1118+]`
        // shorthand that names a follow-up bundle.
        bool digitsOnly = id.size() > 7;  // "[ANTS-" + ≥1 digit + "]"
        for (std::size_t i = 6; digitsOnly && i + 1 < id.size(); ++i) {
            if (id[i] < '0' || id[i] > '9') digitsOnly = false;
        }
        if (!digitsOnly) continue;
        // Count second-or-later sightings as duplicates.
        if (++seen[id] == 2) {
            ++dupes;
            dupeNames += (dupeNames.empty() ? "" : ", ") + id;
        }
    }
    expect(dupes == 0,
           ("LiveRoadmap: duplicate bullet id(s) detected: " +
            (dupeNames.empty() ? std::string("(none)") : dupeNames) +
            " — each [ANTS-NNNN] must own exactly one bullet; "
            "renumber via roadmap_log op:append or convert the "
            "cross-cite to a non-ID reference").c_str());
    EXPECT_EQ(0, expect_failures());
}

// ANTS-4546 INV-9 — an AUTHORED id that addresses two bullets is a
// duplicate, whatever its shape. ANTS-1688 narrowed the detector to the
// canonical shape to stop 10-char content-hash NONCES over-reporting, and
// took the authored non-canonical ids with it: on a GFM roadmap two bullets
// leading with the same bold span (`**Photo mode**`) both carry id
// "Photo mode", roadmap_query said nothing, and roadmap_log then refused
// `bullet_ambiguous` — a read-time silence paid for at write time, which is
// the whole of the ANTS-4546 report. The nonces stay excluded: they are
// flagged `synthetic` by the reader, which is the property that actually
// distinguishes them.
//
// End to end through the verb rather than against the detector: this bundle
// may not include remotecontrol_internal.h (RcTuSplit INV-5), and the
// question is anyway whether the signal REACHES the caller.
TEST(roadmap_query_duplicate_ids, Inv9AuthoredNonCanonicalIdCollides) {
    expect_reset();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QFile f(QDir(tmp.path()).filePath(QStringLiteral("ROADMAP.md")));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QByteArray seed = "# Roadmap\n\n";
    for (int i = 0; i < 30; ++i)
        seed += "Padding to clear the minimum-parseable-size gate. \n";
    seed +=
        "\n## Systems\n\n"
        "- [ ] **Photo mode** — capture stills.\n"
        "  Kind: feature.\n"
        "\n"
        "- [ ] **Photo mode** — a second bullet nobody noticed shares it.\n"
        "  Kind: feature.\n"
        "\n"
        "- [ ] **Terrain System** — heightmap streaming, and unique.\n"
        "  Kind: feature.\n"
        "\n"
        // Two bullets with IDENTICAL text and no bold lead-in: the reader
        // synthesises the same content-hash id for both, which is exactly
        // ANTS-1688's over-report shape. It must stay unreported.
        "- [ ] no bold lead-in, so the reader synthesises a hash id.\n"
        "\n"
        "- [ ] no bold lead-in, so the reader synthesises a hash id.\n"
        "\n";
    ASSERT_EQ(f.write(seed), seed.size());
    f.close();

    RemoteControl rc(nullptr);
    QJsonObject r;
    r[QStringLiteral("caller_cwd")] = tmp.path();
    r[QStringLiteral("status")]     = QStringLiteral("all");
    const QJsonObject resp = rc.cmdRoadmapQuery(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();

    // ANTS-7350 — a list that returns neither duplicate does not carry it.
    QJsonObject narrow = r;
    narrow[QStringLiteral("query")] = QStringLiteral("Terrain");
    const QJsonObject narrowResp = rc.cmdRoadmapQuery(narrow).object();
    expect(narrowResp.value(QStringLiteral("count")).toInt() == 1,
           "ANTS-7350: the narrowed list returns the one Terrain row");
    expect(!narrowResp.contains(QStringLiteral("duplicate_ids")),
           "ANTS-7350: duplicate_ids scoped to the ids the reply returns");

    const QJsonArray dupes =
        resp.value(QStringLiteral("duplicate_ids")).toArray();
    expect(dupes.size() == 1,
           "INV-9: exactly one duplicate reported (the authored collision)");
    if (dupes.size() == 1) {
        const QJsonObject e = dupes.at(0).toObject();
        expect(e.value(QStringLiteral("id")).toString() ==
                   QStringLiteral("Photo mode"),
               "INV-9: the authored bold id is the one reported");
        expect(e.value(QStringLiteral("occurrences")).toArray().size() == 2,
               "INV-9: both occurrences carried");
    }
    EXPECT_EQ(0, expect_failures());
}
