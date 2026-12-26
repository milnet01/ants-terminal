// Feature-conformance test for spec.md (canonical:
// docs/specs/ANTS-1347-cwd-anchor-cmdlaunch-cmdnewtab.md). Pins the cwdHasBadByte helper +
// the validatePath wiring in cmdLaunch / cmdNewTab.
//
// CB-1..CB-7 exercise cwdHasBadByte directly (pure helper).
// WI-1..WI-5 grep remotecontrol.h / .cpp for the wiring via the
// brace-matched function-body slurp helper (srcgrep.h).

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "remotecontrol.h"

#include <QChar>
#include <QString>

#include <string>

#include <gtest/gtest.h>

#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

// ---- Engine tests --------------------------------------------------

// ---- Wiring tests (source-grep) -----------------------------------

}  // namespace

TEST(RcLaunchCwdAnchor, CB1EmptyInputFalseCallerTreatsAbsence) {
    expect_reset();
    // CB-1 empty input → false (caller treats absence of cwd as
    // "inherit focused cwd" — no rejection needed here).
    {
        expect(!RemoteControl::cwdHasBadByte(QString()),
               "CB-1 empty input → false");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, CB2PureASCIIProjectRelativePathFalse) {
    expect_reset();
    // CB-2 pure ASCII project-relative path → false.
    {
        expect(!RemoteControl::cwdHasBadByte(
                   QStringLiteral("docs/specs/ANTS-1347-cwd-anchor-cmdlaunch-cmdnewtab.md")),
               "CB-2 pure ASCII → false");
        expect(!RemoteControl::cwdHasBadByte(
                   QStringLiteral("/home/user/project")),
               "CB-2 absolute ASCII → false");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, CB3C0Reject) {
    expect_reset();
    // CB-3 C0 reject — any byte in U+0000..U+001F (including HT/LF/CR;
    // unlike filterControlChars which allowlists those, paths reject
    // them all because a newline-in-path is never legitimate).
    {
        QString s; s.append(QChar(0x01));
        expect(RemoteControl::cwdHasBadByte(s),
               "CB-3a SOH (U+0001) rejected");
        QString s2; s2.append(QChar(0x1B));
        expect(RemoteControl::cwdHasBadByte(s2),
               "CB-3b ESC (U+001B) rejected");
        QString s3; s3.append('a').append(QChar(0x09));
        expect(RemoteControl::cwdHasBadByte(s3),
               "CB-3c HT (U+0009) rejected even in path");
        QString s4; s4.append('a').append(QChar(0x0A));
        expect(RemoteControl::cwdHasBadByte(s4),
               "CB-3d LF (U+000A) rejected even in path");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, CB4BackslashRejectWindowsPathConfusionVector) {
    expect_reset();
    // CB-4 backslash reject (Windows-path-confusion vector).
    {
        expect(RemoteControl::cwdHasBadByte(QStringLiteral("foo\\bar")),
               "CB-4 backslash rejected");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, CB5C1RejectU0080U009F) {
    expect_reset();
    // CB-5 C1 reject (U+0080..U+009F) — path-side counterpart to
    // ANTS-1335's byte-strip on text payloads.
    {
        QString s; s.append('a').append(QChar(0x80));
        expect(RemoteControl::cwdHasBadByte(s),
               "CB-5a C1 low (U+0080) rejected");
        QString s2; s2.append('a').append(QChar(0x9B));
        expect(RemoteControl::cwdHasBadByte(s2),
               "CB-5b CSI 8-bit (U+009B) rejected");
        QString s3; s3.append('a').append(QChar(0x9F));
        expect(RemoteControl::cwdHasBadByte(s3),
               "CB-5c C1 high (U+009F) rejected");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, CB6LegitimateNonASCIIPreserved) {
    expect_reset();
    // CB-6 legitimate non-ASCII preserved — é (U+00E9), CJK, emoji.
    {
        expect(!RemoteControl::cwdHasBadByte(
                   QStringLiteral("café/résumé")),
               "CB-6a Latin-1 supplement preserved");
        expect(!RemoteControl::cwdHasBadByte(
                   QStringLiteral("日本語/path")),
               "CB-6b CJK preserved");
        expect(!RemoteControl::cwdHasBadByte(
                   QStringLiteral("🦀/crustaceans")),
               "CB-6c emoji preserved");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, CB7ComposedDecomposedFormsBothPass) {
    expect_reset();
    // CB-7 — composed and decomposed forms of é both pass: a combining
    // mark is not a rejected character.
    {
        // Composed: U+00E9 directly.
        QString composed = QStringLiteral("café");
        // Decomposed: U+0065 (e) + U+0301 (combining acute).
        QString decomposed = QStringLiteral("café");
        expect(!RemoteControl::cwdHasBadByte(composed),
               "CB-7a composed form passes");
        expect(!RemoteControl::cwdHasBadByte(decomposed),
               "CB-7b decomposed form passes");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, WI1CwdHasBadByteDefinedExactlyOnceRemotecontrolH) {
    expect_reset();
    const std::string hdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    // WI-1 — cwdHasBadByte defined exactly once in remotecontrol.h.
    {
        const std::size_t count = ants_test::countOccurrences(
            ants_test::stripComments(hdr), "bool cwdHasBadByte(");
        expect(count == 1,
               (std::string("WI-1 expected 1 cwdHasBadByte definition "
                            "in remotecontrol.h, found ")
                + std::to_string(count)).c_str());
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, WI2OldPerVerbCwdHasControlLambdasRemoved) {
    expect_reset();
    const std::string rc  = ants_test::slurpRemoteControl();
    // WI-2 — old per-verb cwdHasControl lambdas removed.
    {
        const std::size_t count =
            ants_test::countOccurrences(rc, "cwdHasControl");
        expect(count == 0,
               (std::string("WI-2 expected 0 cwdHasControl occurrences "
                            "in remotecontrol.cpp, found ")
                + std::to_string(count)).c_str());
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, WI3PathValidationValidatePathCallSiteCountRises) {
    expect_reset();
    const std::string rc  = ants_test::slurpRemoteControl();
    // WI-3 — PathValidation::validatePath call-site count rises from
    // ANTS-1295's 8 to 10 (cmdLaunch + cmdNewTab add one each), then
    // to 11 with ANTS-1352's cmdIndieReviewDispatch, then to 13 with
    // ANTS-1413's cmdColdEyesSingleDoc + ANTS-1414's cmdCrossDocDiff
    // (the new lane-source-agnostic cross-doc-diff alias), then to 14
    // with ANTS-1302's cmdFocusedTest (validates the build_dir arg),
    // then to 15 with ANTS-1831's cmdColdEyesBrief (the ad-hoc-lane
    // doc_paths entries now route through the chokepoint), then to 16
    // with ANTS-1855's cmdReadLog (validates the `path` arg), then to 18
    // with ANTS-1962's resolveFeedbackPath helper (feedback_query /
    // feedback_log share it) + ANTS-1963's cmdSpecLog (validates the
    // `path` arg), then to 20 with ANTS-2021's cmdReadRegion + ANTS-2022's
    // cmdApplyEdits (each validates its `path` arg), then to 21 with
    // ANTS-1637's cmdCodebaseIndex (validates the `file_path` selector),
    // then to 22 with ANTS-1995's cmdSpecQuery `path` arg (the manual
    // ".."-substring check was replaced by the canonical chokepoint to
    // close a symlink-escape).
    {
        // ANTS-2068 — floor, not exact: the security invariant is "every
        // path-typed arg routes through the chokepoint", so MORE call-sites
        // are fine (a newly-validated arg shouldn't false-fail this test);
        // FEWER means a guard was dropped. 22 is the count at the time of
        // writing — relational, so it stops silently drifting on additions.
        const std::size_t count = ants_test::countOccurrences(
            rc, "PathValidation::validatePath(");
        expect(count >= 22,
               (std::string("WI-3 expected >= 22 validatePath call-sites "
                            "(a guard may have been dropped), found ")
                + std::to_string(count)).c_str());
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcLaunchCwdAnchor, WI4WI5BothVerbsCheckCwdThroughOne) {
    expect_reset();
    const std::string rc  = ants_test::slurpRemoteControl();
    // WI-4 / WI-5 — both verbs check `cwd` through the one shared helper,
    // and that helper honours allow_outside_root and calls
    // PathValidation::validatePath. The brace-matched slurp keeps this
    // robust to future body growth.
    {
        const std::string launchBody =
            ants_test::slurpFunctionBody(rc, "RemoteControl::cmdLaunch");
        const std::string newTabBody =
            ants_test::slurpFunctionBody(rc, "RemoteControl::cmdNewTab");
        const std::string helperBody =
            ants_test::slurpFunctionBody(rc, "QJsonObject newTabCwdRefusal(");
        expect(!launchBody.empty(), "WI-4 anchor: cmdLaunch body slurped");
        expect(!newTabBody.empty(), "WI-4 anchor: cmdNewTab body slurped");
        expect(!helperBody.empty(), "WI-4 anchor: newTabCwdRefusal body slurped");
        expect(launchBody.find("newTabCwdRefusal(") != std::string::npos,
               "WI-4a cmdLaunch checks cwd through newTabCwdRefusal");
        expect(newTabBody.find("newTabCwdRefusal(") != std::string::npos,
               "WI-4b cmdNewTab checks cwd through newTabCwdRefusal");
        expect(helperBody.find("\"allow_outside_root\"") != std::string::npos,
               "WI-4c newTabCwdRefusal references \"allow_outside_root\"");
        expect(helperBody.find("PathValidation::validatePath(") != std::string::npos,
               "WI-5 newTabCwdRefusal calls PathValidation::validatePath");
        const std::size_t hygiene = helperBody.find("cwdHasBadByte(cwd)");
        const std::size_t optOut = helperBody.find("\"allow_outside_root\").toBool(false)");
        expect(hygiene != std::string::npos && hygiene < optOut,
               "WI-6 (INV-3) the byte check runs before allow_outside_root returns");
        expect(helperBody.find("return refusal(\"bad_cwd\"") != std::string::npos
                   && helperBody.find("return check.bad ? check.err")
                       != std::string::npos,
               "WI-7 (INV-6) byte rejects are bad_cwd; anchor rejects pass "
               "validatePath's error through");
    }
    EXPECT_EQ(0, expect_finish());
}
