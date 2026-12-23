// ANTS-1881 — roadmap_query mode:"headline_only".
// Source-grep style, matching the sibling ANTS-1437 / ANTS-1287 tests.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "claudeintegration.h"
#include "remotecontrol.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <string>

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

size_t countOccurrences(const std::string &hay, const std::string &needle) {
    size_t n = 0, pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) {
        ++n;
        pos += needle.size();
    }
    return n;
}


// A rollup, a narrator, and three rows of which two share an id.
QJsonObject liveQuery(const QJsonObject &extra) {
    QTemporaryDir tmp;
    QFile f(tmp.filePath(QStringLiteral("ROADMAP.md")));
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write("# Roadmap\n\n## Work\n\n"
            "- \xF0\x9F\x93\x8B\n"
            "- \xF0\x9F\x93\x8B **Trust-model gaps in IPC sockets.**\n"
            "- \xF0\x9F\x93\x8B [ANTS-9201] **First item.**\n  Kind: fix.\n"
            "- \xF0\x9F\x93\x8B [ANTS-9202] **Twin item.**\n  Kind: fix.\n"
            "- \xF0\x9F\x93\x8B [ANTS-9202] **Twin item again.**\n  Kind: fix.\n");
    f.close();
    RemoteControl rc(nullptr);
    QJsonObject req = extra;
    req[QStringLiteral("caller_cwd")] = tmp.path();
    return rc.cmdRoadmapQuery(req).object();
}

QJsonArray rowsOf(const QJsonObject &resp) {
    return resp.value(QStringLiteral("bullets")).toArray();
}

QStringList idsOf(const QJsonObject &resp) {
    QStringList out;
    for (const auto &v : rowsOf(resp))
        out << v.toObject().value(QStringLiteral("id")).toString();
    return out;
}

QJsonObject lean(QJsonObject extra = {}) {
    extra[QStringLiteral("mode")] = QStringLiteral("headline_only");
    return extra;
}

// Every row carries exactly the four headline_only keys.
void expectFourKeys(const QJsonObject &resp) {
    const QStringList want{QStringLiteral("headline_oneline"),
                           QStringLiteral("id"),
                           QStringLiteral("section_slug"),
                           QStringLiteral("status")};
    EXPECT_FALSE(rowsOf(resp).isEmpty());
    for (const auto &v : rowsOf(resp))
        EXPECT_EQ(v.toObject().keys(), want);
}

}  // namespace

// INV-1 — mode allow-set extended to three values.
TEST(roadmap_query_headline_only, Inv1ModeAcceptedAndRejected) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "mode != QLatin1String(\"bullets\")") ||
           contains(cpp, "mode != QLatin1String(\"headline_only\")"),
           "INV-1: mode allow-set guard present in cmdRoadmapQuery");
    expect(contains(cpp, "\"headline_only\""),
           "INV-1: cmdRoadmapQuery accepts the literal "
           "\"headline_only\" as a mode value");
    // bad_mode echo hygiene still applies (shared with bad_status).
    expect(contains(cpp, "bad_mode"),
           "INV-1: bad_mode error code preserved for unknown mode values");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — exactly four keys per projected bullet.
TEST(roadmap_query_headline_only, Inv2KeySetExactlyFour) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The projection helper must explicitly write the four key set
    // and only the four key set; the easiest anchor is a named
    // helper whose body contains all four fields.
    expect(contains(cpp, "rcProjectHeadlineOnly") ||
           contains(cpp, "projectHeadlineOnly"),
           "INV-2: projection helper named in cmdRoadmapQuery "
           "(rcProjectHeadlineOnly or projectHeadlineOnly)");
    expectFourKeys(liveQuery(lean()));
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — rollup case (empty id + empty headline_oneline).
TEST(roadmap_query_headline_only, Inv2RollupEmpty) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The projection helper reads bullets from the cache where
    // `id` is empty for rollups; the projection preserves that
    // empty value rather than skipping the bullet. (The drop is
    // governed by include_section_headers upstream, not by the
    // projection.)
    expect(contains(cpp, "headline_only") ||
           contains(cpp, "rcProjectHeadlineOnly"),
           "INV-2: rollup-aware projection path present");
    const QJsonObject r =
        liveQuery(lean({{QStringLiteral("include_section_headers"), true}}));
    int rollups = 0;
    for (const auto &v : rowsOf(r)) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("headline_oneline")).toString().isEmpty()) {
            ++rollups;
            EXPECT_TRUE(o.value(QStringLiteral("id")).toString().isEmpty());
        }
    }
    EXPECT_EQ(rollups, 1);
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — narrator case (non-empty headline_oneline).
TEST(roadmap_query_headline_only, Inv2NarratorHeadlineNonEmpty) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The projection reads `headline_oneline` from the cached
    // object; narrator bullets have non-empty `headline` →
    // rcHeadlineOneline yields non-empty headline_oneline. The
    // anchor: the projection must source headline_oneline from
    // the cached object, NOT recompute via rcHeadlineOneline (the
    // cache already stored it via the bullets path).
    expect(contains(cpp, "headline_oneline"),
           "INV-2: projection reads headline_oneline (narrator "
           "case derives from headline non-emptiness)");
    const QJsonObject r =
        liveQuery(lean({{QStringLiteral("include_narrator_bullets"), true}}));
    int narrators = 0;
    for (const auto &v : rowsOf(r)) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("id")).toString().isEmpty()
            && !o.value(QStringLiteral("headline_oneline")).toString().isEmpty())
            ++narrators;
    }
    EXPECT_EQ(narrators, 1);
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — bullet-level fields= projection is NOT supported.
// The mode contract owns the bullet shape; fields= operates at
// top-level only (mcpprojection::projectFields). Source-grep
// confirms the projection helper is NOT inside any fields=
// branch.
TEST(roadmap_query_headline_only, Inv2FieldsDoesNotNarrowBullets) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The mode allow-set check happens BEFORE any fields= handling,
    // so the projection is mode-driven not fields-driven. Anchor:
    // mode validation precedes the bullet emit loops.
    expect(contains(cpp, "\"headline_only\""),
           "INV-2: mode driven projection (mode value validated "
           "before fields= projection)");
    expectFourKeys(liveQuery(
        lean({{QStringLiteral("fields"), QJsonArray{QStringLiteral("id")}}})));
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — combinator equivalence: same iteration order as bullets-mode.
TEST(roadmap_query_headline_only, Inv3CombinatorIdParity) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The headline_only emit path must iterate m_roadmapCacheBullets
    // (the same array bullets-mode walks), so the positional id
    // parity is grounded in the shared cache.
    expect(contains(cpp, "m_roadmapCacheBullets"),
           "INV-3: emit path walks m_roadmapCacheBullets (shared "
           "iteration order with bullets-mode)");
    const QStringList full = idsOf(liveQuery({}));
    EXPECT_EQ(full.size(), 3);
    EXPECT_EQ(idsOf(liveQuery(lean())), full);
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — etag short-circuit. The dispatcher wraps every
// roadmap_query response via applyEtagPattern when
// isEtagSupportedTool(name) is true; that gate is unchanged for
// headline_only because roadmap_query already lives in the
// allowlist. Cross-mode no-304 follows naturally (different
// payload bytes → different etag hash).
TEST(roadmap_query_headline_only, Inv4SameModeShortCircuit) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    expect(contains(cpp, "isEtagSupportedTool"),
           "INV-4: etag allowlist gate present");
    expect(contains(cpp, "\"roadmap_query\""),
           "INV-4: roadmap_query in the etag allowlist");
    EXPECT_TRUE(ClaudeIntegration::isEtagSupportedTool(
        QStringLiteral("roadmap_query")));
    EXPECT_EQ(0, expect_failures());
}

TEST(roadmap_query_headline_only, Inv4CrossModeNoShortCircuit) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    // applyEtagPattern hashes responseText — different mode → different
    // payload bytes → different etag → no 304. No code change required;
    // the etag wiring is mode-agnostic by hash.
    expect(contains(cpp, "applyEtagPattern"),
           "INV-4: applyEtagPattern wraps tool responses");
    expect(contains(cpp, "etagFor"),
           "INV-4: etag computed over response payload "
           "(mode-agnostic by hash)");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — combinator coverage at BOTH emission surfaces.
TEST(roadmap_query_headline_only, Inv5CombinatorCoverageSourceGrep) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // Every arg cmdRoadmapQuery validates today has its handling
    // in the bullets-mode / id-branch paths; the projection
    // applies at the emit points, so passing existing combinator
    // tests vouches for coverage. Anchor: the projection helper
    // is called from both the main emit loop and the idArg branch.
    expect(contains(cpp, "rcProjectHeadlineOnly") ||
           contains(cpp, "projectHeadlineOnly"),
           "INV-5: shared projection helper named");
    expectFourKeys(liveQuery(lean(
        {{QStringLiteral("section"), QStringLiteral("work")}})));
    expectFourKeys(liveQuery(lean(
        {{QStringLiteral("id"), QStringLiteral("ANTS-9201")}})));
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — id selector projects too (NOT bullets-mode-only).
TEST(roadmap_query_headline_only, Inv5IdSelectorProjected) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The id-branch (matches.append) builds its own envelope; the
    // projection must be applied to that matches array too.
    // Anchor: a helper invocation on `matches` inside the
    // id-branch, conditional on mode == "headline_only".
    // The simplest check: the id-branch references "headline_only"
    // or the projection helper near the matches.append site.
    // ANTS-4727 — `matches.append(v)` is NOT unique: the plural `ids` branch
    // carries the same call. Taking the first occurrence lands on the `id`
    // branch only because of where the two sit in the file, and reordered the
    // window would cover a branch that ALSO projects — so the assertion below
    // would hold and the test would report nothing. Scoped to the `id`
    // path's own method (ANTS-6164), whose opening occurs once.
    const auto idBranchOpen =
        cpp.find("RoadmapQueryCall::byId() -> QJsonDocument {");
    const auto idBranchPos =
        idBranchOpen == std::string::npos
            ? std::string::npos
            : cpp.find("matches.append(v)", idBranchOpen);
    expect(idBranchPos != std::string::npos,
           "INV-5: id-branch site (matches.append) present");
    if (idBranchPos != std::string::npos) {
        // Look within ~3500 chars after matches.append for the
        // projection / headline_only reference (projection lives
        // after body-strip + envelope assembly so the window must
        // cover the full id-branch tail). Widened from 2000 → 3500 by
        // ANTS-3387, which inserted a bad_id_format guard inside the
        // not-found branch between matches.append and the projection.
        // ANTS-6244 — the id and ids paths project in their shared tail,
        // shapeTargetedRows; the id path must call it, and it must project.
        const std::string window = cpp.substr(idBranchPos,
            std::min<size_t>(3500, cpp.size() - idBranchPos));
        expect(contains(window, "shapeTargetedRows(matches);"),
               "INV-5: id-branch runs the shared targeted tail");
        const std::string tail = ants_test::slurpFunctionBody(
            cpp, "void RemoteControl::RoadmapQueryCall::shapeTargetedRows");
        expect(contains(tail, "rcProjectHeadlineOnly(matches)"),
               "INV-5: the targeted tail projects under mode:\"headline_only\"");
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-6 — pagination on the projected set.
TEST(roadmap_query_headline_only, Inv6PaginationOnProjectedSet) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The PaginationEngine call site must operate on the same
    // `filtered` array that the projection produces. The existing
    // bullets-mode pagination already does this (one call site per
    // emission branch); the projection must happen before pagination
    // so the auto-truncate measures the right bytes.
    expect(contains(cpp, "PaginationEngine::pageBullets("),
           "INV-6: PaginationEngine drives the page slice");
    // ANTS-3577 — the projection must run on the FULL `filtered` array BEFORE
    // pagination (so the soft-cap measure counts the LEAN bytes), at both
    // bullet-emitting branches (section + full-file). The pre-3577 code
    // projected page.slice AFTER the fat measure, dropping more rows than the
    // lean shape needs; that regression is now pinned out. (This restores the
    // behaviour ANTS-1881 INV-6 always specified; the weak "is pageBullets
    // called at all" check above let the drift slip through.) ANTS-6129 —
    // both branches share one tail, so there is one projection site.
    expect(countOccurrences(cpp, "rcProjectHeadlineOnly(filtered)") == 1,
           "INV-6: headline_only projects `filtered` before pagination in "
           "the shared bullet tail (measure counts lean bytes)");
    // ANTS-6129 — one shared bullet tail, called from both arms.
    expect(contains(cpp, "emitBulletPage(filtered, counts, /*inSection=*/true);") &&
           contains(cpp, "emitBulletPage(filtered, counts, /*inSection=*/false);"),
           "the section and full-file arms both call emitBulletPage");
    expect(!contains(cpp, "rcProjectHeadlineOnly(page.slice)"),
           "INV-6: no post-pagination projection of page.slice remains "
           "(it would measure the fat row and over-drop)");
    EXPECT_EQ(0, expect_failures());
}

// INV-7 — tools/list schema enumerates the third value.
TEST(roadmap_query_headline_only, Inv7ToolsListEnumerates) {
    expect_reset();
    const std::string cpp = ants_test::slurpClaudeIntegration();
    // The anchor must be the modeEnum.append("headline_only") site
    // (the descriptor's enum population), NOT the descriptor's
    // prose `description` string (which may also contain the literal
    // "headline_only" once §7 lands).
    expect(contains(cpp, "modeEnum.append(\"headline_only\")") ||
           contains(cpp, "modeEnum.append(QStringLiteral(\"headline_only\"))") ||
           contains(cpp, "modeEnum << \"headline_only\""),
           "INV-7: tools/list descriptor's modeEnum lists "
           "\"headline_only\" as an accepted value");
    EXPECT_EQ(0, expect_failures());
}

// INV-8 — duplicate_ids[] retained (mode-agnostic top-level diagnostic).
TEST(roadmap_query_headline_only, Inv8DuplicateIdsParity) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // duplicate_ids emission in the bullets path (full-file +
    // section + id-branch) is shared across modes — the cache is
    // m_roadmapCacheDuplicateIds and the gate is non-emptiness.
    expect(contains(cpp, "m_roadmapCacheDuplicateIds"),
           "INV-8: shared duplicate_ids cache referenced from "
           "the bullets-emission branches");
    const QJsonObject r = liveQuery(lean());
    EXPECT_FALSE(r.value(QStringLiteral("duplicate_ids")).toArray().isEmpty());
    EXPECT_EQ(0, expect_failures());
}
