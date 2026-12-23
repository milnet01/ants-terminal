// ANTS-1883 — session_orient bundle verb.
// Source-grep style against the four registration sites.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "rootprovider.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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

// current_state's active_bullet over a roadmap holding `cards` after enough
// planned cards to overflow one roadmap_query page.
QJsonObject activeBulletAfterAFullPage(const QByteArray &cards) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return {};
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QFile f(root + QStringLiteral("/ROADMAP.md"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    QByteArray roadmap = "# Roadmap\n\n## Work\n\n";
    const QByteArray longHeadline(190, 'x');
    for (int i = 1; i <= 1500; ++i)
        roadmap += "- 📋 [ANTS-" + QByteArray::number(i) + "] **" + longHeadline + ".**\n";
    roadmap += cards;
    f.write(roadmap);
    f.close();

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    const QJsonObject out = rc.cmdCurrentState(req).object();
    EXPECT_TRUE(out.contains(QStringLiteral("active_bullet")))
        << QJsonDocument(out).toJson().toStdString();
    return out.value(QStringLiteral("active_bullet")).toObject();
}


// session_orient over a fresh project whose ROADMAP.md holds `roadmap`, or
// has none when it is empty. XDG is redirected so nothing real is touched.
QJsonObject orientOn(const QByteArray &roadmap) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return {};
    ants_test::XdgGuard guard;
    for (const char *var : {"XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME"})
        guard.setEnv(var, tmp.filePath(QStringLiteral("xdg")).toUtf8());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    if (!roadmap.isEmpty()) {
        QFile f(root + QStringLiteral("/ROADMAP.md"));
        if (!f.open(QIODevice::WriteOnly) || f.write(roadmap) != roadmap.size())
            return {};
    }
    ants::ServerCwdRootProvider roots;
    RemoteControl rc(nullptr, nullptr, &roots);
    return rc.cmdSessionOrient({{QStringLiteral("caller_cwd"), root}}).object();
}

// Prose with no section heading and no bullet: roadmap_query refuses it.
QByteArray unreadableRoadmap() {
    QByteArray b = "# Roadmap\n\n";
    for (int i = 0; i < 40; ++i)
        b += "This project keeps its plans as running prose.\n";
    return b;
}

}  // namespace

// ANTS-6349 — the in-progress item is found wherever it sits, not only on the
// first page, and carries the kind and lanes ANTS-1569 promises.
TEST(SessionOrientBundle, ActiveBulletFindsInProgressPastTheFirstPage) {
    const QJsonObject ab = activeBulletAfterAFullPage(
        "- 🚧 [ANTS-5000] **The item being worked on.**\n"
        "  Kind: fix.\n"
        "  Lanes: mcp.\n");
    EXPECT_EQ(ab.value(QStringLiteral("id")).toString().toStdString(), "ANTS-5000");
    EXPECT_EQ(ab.value(QStringLiteral("kind")).toString().toStdString(), "fix");
    EXPECT_EQ(ab.value(QStringLiteral("lanes")).toArray().size(), 1);
}

// ANTS-6349 — with nothing in progress, the first planned item is the pick.
TEST(SessionOrientBundle, ActiveBulletFallsBackToFirstPlanned) {
    const QJsonObject ab = activeBulletAfterAFullPage(QByteArray());
    EXPECT_EQ(ab.value(QStringLiteral("id")).toString().toStdString(), "ANTS-1");
    EXPECT_EQ(ab.value(QStringLiteral("status")).toString().toStdString(), "📋");
}

// INV-1 — envelope carries the three composed-verb keys.
TEST(session_orient_bundle, Inv1EnvelopeShape) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "cmdSessionOrient"),
           "INV-1: cmdSessionOrient symbol present");
    const std::string body =
        ants_test::slurpFunctionBody(cpp, "cmdSessionOrient");
    expect(contains(body, "\"current_state\"") &&
           contains(body, "\"project_layout\"") &&
           contains(body, "\"sections_index\""),
           "INV-1: bundle envelope includes the three composed-verb keys");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — upstream roadmap_query uses mode:section_index + status:active.
TEST(session_orient_bundle, Inv2SectionsIndexModeAndStatus) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const auto pos = cpp.find("cmdSessionOrient");
    if (pos == std::string::npos) {
        expect(false, "INV-2: cmdSessionOrient body not found");
    } else {
        // ANTS-2064 — brace-matched body. The upstream call wires both args.
        const std::string body =
            ants_test::slurpFunctionBody(cpp, "cmdSessionOrient");
        expect(contains(body, "section_index") &&
               contains(body, "\"active\""),
               "INV-2: upstream call uses mode:section_index + "
               "status:active");
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — etag allowlist membership.
TEST(session_orient_bundle, Inv3EtagAllowlistMembership) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    // Anchor on the function definition line, not the first mention
    // (which is a comment far above the actual body).
    const auto isEtagPos = ci.find(
        "bool ClaudeIntegration::isEtagSupportedTool");
    if (isEtagPos == std::string::npos) {
        expect(false, "INV-3: isEtagSupportedTool definition not found");
    } else {
        const std::string body = ants_test::slurpFunctionBody(
            ci, "bool ClaudeIntegration::isEtagSupportedTool");
        expect(contains(body, "\"session_orient\""),
               "INV-3: session_orient registered in isEtagSupportedTool");
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — Required CallerCwdContract.
TEST(session_orient_bundle, Inv4CallerCwdRequired) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const auto fnPos = ci.find(
        "ClaudeIntegration::callerCwdContractFor");
    if (fnPos == std::string::npos) {
        expect(false, "INV-4: callerCwdContractFor definition not found");
    } else {
        const std::string body = ants_test::slurpFunctionBody(
            ci, "ClaudeIntegration::callerCwdContractFor");
        expect(contains(body, "\"session_orient\""),
               "INV-4: session_orient row present in callerCwdContractFor");
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — tools/list descriptor.
TEST(session_orient_bundle, Inv5ToolsListDescribesBundle) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    // Descriptor block must reference the verb name AND its three
    // composed children for caller orientation.
    const std::string region =
        ants_test::mcpToolDescriptor(ci, "session_orient");
    ASSERT_FALSE(region.empty());
    expect(contains(region, "current_state") &&
           contains(region, "project_layout") &&
           contains(region, "active roadmap"),
           "INV-5: the session_orient descriptor names its three parts");
    EXPECT_EQ(0, expect_failures());
}

// INV-6 — top-level ok reflects all-three success.
TEST(session_orient_bundle, Inv6PartialUpstreamFailure) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const auto pos = cpp.find("cmdSessionOrient");
    if (pos == std::string::npos) {
        expect(false, "INV-6: cmdSessionOrient body not found");
    } else {
        // Look within the cmdSessionOrient body for an
        // ok-aggregation pattern: `allOk &= ` or `if (!ok)` style.
        const std::string body =
            ants_test::slurpFunctionBody(cpp, "cmdSessionOrient");
        expect(contains(body, "allOk") || contains(body, "all_ok") ||
               contains(body, "ok && "),
               "INV-6: bundle top-level ok aggregates upstream ok values");
    }
    const QJsonObject r = orientOn(unreadableRoadmap());
    EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool(true))
        << QJsonDocument(r).toJson().left(1500).constData();
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3587 — a fresh project with no ROADMAP must keep top-level ok:true; the
// absent-but-optional artifact is surfaced via notices[], not ok:false. The
// ok-aggregation routes upstreams through the noteOrFail helper which treats a
// no_roadmap_loaded / no_roadmap refusal as a notice rather than a failure.
TEST(session_orient_bundle, Ants3587AbsentRoadmapKeepsOkAddsNotice) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const std::string body =
        ants_test::slurpFunctionBody(cpp, "cmdSessionOrient");
    expect(contains(body, "no_roadmap_loaded"),
           "ANTS-3587: absent-roadmap refusal recognised as optional");
    expect(contains(body, "notices"),
           "ANTS-3587: absent-optional artifacts surfaced via notices[]");
    expect(contains(body, "noteOrFail"),
           "ANTS-3587: upstreams routed through the absent-optional helper");
    const QJsonObject r = orientOn(QByteArray());
    EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(r).toJson().left(1500).constData();
    EXPECT_FALSE(r.value(QStringLiteral("notices")).toArray().isEmpty());
    EXPECT_EQ(0, expect_failures());
}

// INV-7 — tokenCostFor bucket.
TEST(session_orient_bundle, Inv7TokenCostBucketRegistered) {
    expect_reset();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const auto tcPos = ci.find("tokenCostFor");
    if (tcPos == std::string::npos) {
        // Fall back: look for the literal table pattern.
        expect(contains(ci, "\"session_orient\""),
               "INV-7: session_orient referenced somewhere "
               "(tokenCostFor table or descriptor)");
    } else {
        const std::string body =
            ants_test::slurpFunctionBody(ci, "tokenCostFor");
        expect(contains(body, "\"session_orient\""),
               "INV-7: session_orient row in tokenCostFor table");
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-8 (ANTS-2140) — the bundle eagerly refreshes the codebase index
// and embeds a TRIMMED summary: it invokes cmdCodebaseIndex under a
// `codebase_index` key, and strips the per-call-volatile fields so the
// session_orient dispatch-layer ETag stays stable across calls.
TEST(session_orient_bundle, Inv8CodebaseIndexRefreshTrimmed) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const auto pos = cpp.find("cmdSessionOrient");
    if (pos == std::string::npos) {
        expect(false, "INV-8: cmdSessionOrient body not found");
    } else {
        const std::string body =
            ants_test::slurpFunctionBody(cpp, "cmdSessionOrient");
        expect(contains(body, "cmdCodebaseIndex") &&
               contains(body, "\"codebase_index\""),
               "INV-8: bundle invokes cmdCodebaseIndex under a "
               "codebase_index key (eager refresh at session start)");
        expect(contains(body, "remove(QStringLiteral(\"generated_at_ms\"))") &&
               contains(body, "remove(QStringLiteral(\"refreshed_files\"))"),
               "INV-8: volatile fields stripped from the embedded "
               "summary (ETag stability)");
    }
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3468 — the embedded codebase_index can carry the lane→source-file
// digest. ANTS-7354 — only when the caller passes lane_files:true, since the
// digest is about 15 KB of every orient; the bundle forwards the caller's
// value rather than forcing it on.
TEST(session_orient_bundle, Inv10CodebaseIndexLaneDigest) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const auto pos = cpp.find("cmdSessionOrient");
    if (pos == std::string::npos) {
        expect(false, "INV-10: cmdSessionOrient body not found");
    } else {
        const std::string body =
            ants_test::slurpFunctionBody(cpp, "cmdSessionOrient");
        expect(contains(body,
                   "ciReq[QStringLiteral(\"lane_files\")] = "
                   "req.value(QStringLiteral(\"lane_files\")).toBool();"),
               "INV-10: bundle forwards the caller's lane_files to the "
               "embedded codebase_index (ANTS-7354 opt-in)");
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-9 (ANTS-1964) — the bundle surfaces the cross-session feedback
// backlog under a `feedback_pending` key, reusing the canonical
// FeedbackFile::parse (no bash reimplementation), gated to the
// maintainer project by the format-standard doc it ships, and surfacing
// only files whose delta is present (un-triaged input).
TEST(session_orient_bundle, Inv9FeedbackPendingScan) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const auto pos = cpp.find("cmdSessionOrient");
    if (pos == std::string::npos) {
        expect(false, "INV-9: cmdSessionOrient body not found");
    } else {
        const std::string body =
            ants_test::slurpFunctionBody(cpp, "cmdSessionOrient");
        expect(contains(body, "\"feedback_pending\""),
               "INV-9: bundle emits a feedback_pending envelope key");
        // ANTS-4896 moved the scan itself into buildFeedbackPendingBlock so a
        // headless test can drive it. The invariants below are unchanged and
        // still hold of the system; they are now read where the code lives.
        const std::string scan = ants_test::slurpFunctionBody(
            cpp, "RemoteControl::buildFeedbackPendingBlock");
        expect(contains(body, "buildFeedbackPendingBlock"),
               "INV-9: the bundle fills that key from the extracted scan");
        expect(contains(scan, "FeedbackFile::parse"),
               "INV-9: reuses the canonical parser (no bash reimpl)");
        expect(contains(scan, "mcp-feedback-files.md"),
               "INV-9: maintainer-only gate via the format-standard doc");
        // ANTS-4513 § 4.6 — which files are pending now comes from the
        // store's finding rows, which parse() classified.
        expect(contains(scan, "feedbackFindings"),
               "INV-9: surfaces only files with un-triaged findings");
    }
    EXPECT_EQ(0, expect_failures());
}

// INV-11 (ANTS-3499) — the bundle actively flags a stale MCP-server
// binary: it compares the running binary's ANTS_BUILD_COMMIT against the
// project HEAD (git rev-list --count <build>..HEAD) and, when behind,
// emits a `server_build_stale` block with a `behind_commits` count. The
// flag is advisory-only (emitted only when behind > 0), never fails the
// bundle.
TEST(session_orient_bundle, Inv11ServerBuildStaleFlag) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    const auto pos = cpp.find("cmdSessionOrient");
    if (pos == std::string::npos) {
        expect(false, "INV-11: cmdSessionOrient body not found");
    } else {
        const std::string body =
            ants_test::slurpFunctionBody(cpp, "cmdSessionOrient");
        expect(contains(body, "\"server_build_stale\""),
               "INV-11: bundle emits a server_build_stale envelope key");
        expect(contains(body, "\"behind_commits\""),
               "INV-11: stale block carries a behind_commits count");
        expect(contains(body, "rev-list") && contains(body, "--count"),
               "INV-11: behind count computed via git rev-list --count "
               "<build>..HEAD");
        expect(contains(body, "ANTS_BUILD_COMMIT"),
               "INV-11: staleness compares the running binary's build commit");
    }
    EXPECT_EQ(0, expect_failures());
}

// ANTS-3353 — the project_settings_suggestion gate is no longer the source
// count alone, and the emitted block is no longer source_roots alone.
//
// The old gate fired only when codebase_index came back near-empty, so a
// project whose source layout is fine and whose roadmap lives at
// `docs/ROADMAP.md` never heard that the settings file exists — and that is
// precisely the layout the file exists to pin. detect() had computed the aux
// block since ANTS-4093; this handler dropped every key of it.
//
// The handler needs a live MainWindow, so this is a scrape — bounded by the
// function body rather than a byte window (ANTS-3681).
TEST(SessionOrientBundle, Ants3353SuggestionCoversTheAuxLayout) {
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(), "cmdSessionOrient");
    ASSERT_FALSE(body.empty()) << "cmdSessionOrient body not found";

    // The gate admits an off-default aux layout, not only a thin index.
    EXPECT_NE(body.find("auxOffDefault"), std::string::npos)
        << "the aux layout must be able to open the suggestion on its own";
    EXPECT_NE(body.find("sourceLooksMisplaced || auxOffDefault"),
              std::string::npos)
        << "and either cause alone must be sufficient";

    // Every key detect() can propose is emitted, not just source_roots.
    for (const char *key : {"source_roots", "test_roots", "docs_dir",
                            "specs_dir", "roadmap", "changelog"})
        EXPECT_NE(body.find(std::string("\"") + key + "\""), std::string::npos)
            << "suggestion drops a key detect() computed: " << key;

    // ANTS-5940 — the block can open on a path key alone, so next_step must
    // not speak of source_roots.
    EXPECT_NE(body.find("to record these settings"), std::string::npos);
    EXPECT_EQ(body.find("index these source_roots"), std::string::npos);

    // The resolution is injected, not recomputed here — ProjectLayoutEngine
    // reads ProjectSettings, so the reverse call would leave the two modules
    // with no order between them.
    EXPECT_NE(body.find("ProjectLayoutEngine::scanLayout"), std::string::npos);
    EXPECT_NE(body.find("ProjectSettings::detect(rootCanonical, aux)"),
              std::string::npos)
        << "detect must receive the resolved paths rather than re-deriving";
}
