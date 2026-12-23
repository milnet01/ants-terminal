// ANTS-1880 — spec_query + project_layout recognise docs/phases/.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QString>

#include <string>

// Declared here, not included: remotecontrol_internal.h stays inside the
// remotecontrol sources (RcTuSplit INV-5).
namespace rcdetail {
bool isValidSpecId(const QString &id);
}

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#if !defined(SRC_PROJECTLAYOUTENGINE_CPP_PATH) || !defined(SRC_PROJECTLAYOUTENGINE_H_PATH)
#error "SRC_PROJECTLAYOUTENGINE_{CPP,H}_PATH compile definitions required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// The named RemoteControl verb's body, comments stripped and whitespace
// squashed, so a comment or another function cannot satisfy a check.
std::string verbBody(const std::string &signature) {
    return ants_test::squashWhitespace(ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpRemoteControl()), signature));
}

}  // namespace

// INV-1 — id validator accepts ANTS-NNNN AND phase_*.
TEST(spec_query_phases_layout, Inv1IdValidatorAcceptsBothShapes) {
    expect_reset();
    expect(rcdetail::isValidSpecId(QStringLiteral("ANTS-1963")),
           "INV-1: ANTS-NNNN accepted");
    expect(rcdetail::isValidSpecId(QStringLiteral("phase_22_threading_design")),
           "INV-1: phase_NN_topic accepted");
    expect(!rcdetail::isValidSpecId(QStringLiteral("phase_design")),
           "INV-1: phase_ without a number refused");
    expect(!rcdetail::isValidSpecId(QStringLiteral("ANTS-")),
           "INV-1: prefix without a number refused");
    expect(!rcdetail::isValidSpecId(QStringLiteral("phase_22_../x")),
           "INV-1: a path is not an id");
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — per-id-shape routing.
TEST(spec_query_phases_layout, Inv2NoCrossDirFallback) {
    expect_reset();
    const std::string body = verbBody("QJsonDocument RemoteControl::cmdSpecQuery(");
    expect(contains(body, "isPhase = id.startsWith(QStringLiteral(\"phase_\"));"),
           "INV-2: the phase_ prefix decides the route");
    expect(contains(body, "isPhase ? QStringLiteral(\"docs/phases/\") "
                          ": (specsDir + QLatin1Char('/'))"),
           "INV-2: phase_ -> docs/phases/, otherwise the specs dir");
    expect(contains(body, "specsDir = ProjectSettings::specsDirOf(rootCanonical);"),
           "INV-2: the specs dir is the project's (docs/specs/ by default)");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — source field echoed.
TEST(spec_query_phases_layout, Inv3SourceFieldEchoed) {
    expect_reset();
    const std::string body = verbBody("QJsonDocument RemoteControl::cmdSpecQuery(");
    expect(contains(body, "result[\"source\"] = sourceTag;"),
           "INV-3: response carries `source` field");
    expect(contains(body, "sourceTag = isPhase ? QStringLiteral(\"phases\") "
                          ": QStringLiteral(\"specs\");"),
           "INV-3: source is \"phases\" or \"specs\"");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — LayoutEnvelope phasesDir field + phases_dir JSON key.
TEST(spec_query_phases_layout, Inv4LayoutEnvelopeCarriesPhasesDir) {
    expect_reset();
    const std::string cpp = ants_test::squashWhitespace(ants_test::stripComments(
        ants_test::slurpFile(SRC_PROJECTLAYOUTENGINE_CPP_PATH)));
    expect(contains(cpp, "for (const QString &cand : kPhasesCandidates) { "
                         "if (!env.phasesDir.isEmpty()) break; "
                         "scanDir(absoluteCwd, cand, env.phasesDir,"),
           "INV-4: the phases probe fills env.phasesDir");
    expect(contains(cpp, "root[QStringLiteral(\"phases_dir\")] = env.phasesDir;"),
           "INV-4: phases_dir JSON key written");
    expect(contains(cpp, "kPhasesCandidates = { QStringLiteral(\"docs/phases\"),"),
           "INV-4: docs/phases probed first");
    EXPECT_EQ(0, expect_failures());
}

// INV-5 — kProbeSetVersion bumped to at least 4 (ANTS-1880 raised it
// from 3→4; ANTS-1903 raised it to 5 after adding the body-scan
// fallback and the sniffer-trace echo). The contract here is "the
// counter advanced after the spec-shape probe widening" — any later
// bump satisfies it.
TEST(spec_query_phases_layout, Inv5ProbeSetVersionBumped) {
    expect_reset();
    const std::string h = ants_test::slurpFile(SRC_PROJECTLAYOUTENGINE_H_PATH);
    // ANTS-4439 — this was a whitelist of the literals 4, 5 and 6 while calling
    // itself "≥4", so bumping a constant whose entire purpose is to be bumped
    // reddened it, at a distance, in an unrelated suite. It had already been
    // extended twice for that reason. Parse the value instead: the assertion the
    // name states is the one it now makes, and no future bump touches this file.
    int version = -1;
    const std::string decl = "constexpr int kProbeSetVersion";
    const size_t at = h.find(decl);
    if (at != std::string::npos) {
        const size_t eq = h.find('=', at + decl.size());
        if (eq != std::string::npos) {
            size_t i = eq + 1;
            while (i < h.size() && (h[i] == ' ' || h[i] == '\t')) ++i;
            int acc = 0;
            bool any = false;
            while (i < h.size() && h[i] >= '0' && h[i] <= '9') {
                acc = acc * 10 + (h[i] - '0');
                any = true;
                ++i;
            }
            if (any) version = acc;
        }
    }
    expect(version >= 4, "INV-5: kProbeSetVersion bumped (≥4)",
           std::string("parsed ") + std::to_string(version));
    EXPECT_EQ(0, expect_failures());
}

// INV-6 — cmdInvariantCheck scans both dirs, adds new fields.
TEST(spec_query_phases_layout, Inv6InvariantCheckScansBothDirs) {
    expect_reset();
    const std::string body = verbBody("QJsonDocument RemoteControl::cmdInvariantCheck(");
    expect(contains(body, "result[\"phases_scanned\"] = m.first.phasesScanned;"),
           "INV-6: phases_scanned field emitted");
    expect(contains(body, "result[\"total_scanned\"] = m.first.total();"),
           "INV-6: total_scanned field emitted");
    EXPECT_EQ(0, expect_failures());
}

TEST(spec_query_phases_layout, Inv6SpecsScannedRetainsSpecsOnlyCount) {
    expect_reset();
    const std::string body = verbBody("QJsonDocument RemoteControl::cmdInvariantCheck(");
    // The specs_scanned field must continue to be assigned from the
    // specs-only file count (back-compat).
    expect(contains(body, "result[\"specs_scanned\"] = m.first.specsScanned;"),
           "INV-6: specs_scanned field retained");
    EXPECT_EQ(0, expect_failures());
}
