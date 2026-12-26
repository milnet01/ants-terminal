// Feature-conformance test for ANTS-2045 — workspace_search emits an
// advisory hint when a multi-word query returns zero matches. Source-scrape
// of cmdWorkspaceSearch: the envelope builder is GUI-bound (needs a live
// RemoteControl), so the contract is pinned structurally.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

#include "remotecontrol.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include "../../_support/testfiles.h"

// ANTS-5139 — declared here rather than by including remotecontrol_internal.h,
// which only the remotecontrol sources may include (its INV-5). The definition
// links from the core library; a changed signature fails at link time.
namespace rcdetail {
QStringList rcShortBareAltTerms(const QString &pattern);
}

TEST(WorkspaceSearchPhraseHint, Inv1ZeroMatchPhraseHint) {
    const std::string src = ants_test::slurpRemoteControl();
    ASSERT_FALSE(src.empty());
    // The hint fires only on an empty result set with a whitespace query.
    EXPECT_TRUE(ants_test::contains(src, "nothingFound && pattern.trimmed().contains"))
        << "hint must gate on zero matches + a whitespace-bearing query";
    EXPECT_TRUE(ants_test::contains(src, "out[\"hint\"]"))
        << "the advisory hint must land on the envelope";
    // Both literal + regex phrasings present (isRegex branch).
    EXPECT_TRUE(ants_test::contains(src, "matched as one literal phrase"));
    EXPECT_TRUE(ants_test::contains(src, "matched as one regex pattern"));
}

// ANTS-2181 — a regex alternation carrying very short bare terms (e.g.
// "tan" in "constant") gets a complementary `regex_advisory`. The envelope
// builder is GUI-bound, so the contract is pinned structurally (mirrors the
// ANTS-2045 phrase-hint scrape above).
TEST(WorkspaceSearchPhraseHint, Ants2181RegexShortBareTermAdvisory) {
    const std::string src = ants_test::slurpRemoteControl();
    ASSERT_FALSE(src.empty());
    // The detector helper exists.
    EXPECT_TRUE(ants_test::contains(src, "rcShortBareAltTerms"))
        << "the short-bare-alternation-term detector must exist";
    // It gates on a top-level alternation and a purely [A-Za-z]{1,3} piece
    // (anchored / metacharacter-bearing pieces are exempt).
    EXPECT_TRUE(ants_test::contains(src, "^[A-Za-z]{1,3}$"))
        << "detector must match only short bare word terms";
    // The advisory is emitted under the isRegex branch on a distinct key.
    EXPECT_TRUE(ants_test::contains(src, "out[\"regex_advisory\"]"))
        << "the regex advisory must land on the envelope";
    EXPECT_TRUE(ants_test::contains(src, "anchor "))   // the \\b suggestion text
        << "the advisory must suggest anchoring with \\b";
}

// ANTS-3466 — companion to ANTS-2045 for the no-whitespace case: a
// regex:false pattern bearing regex metacharacters (e.g. `A|B|C`) that
// returns zero matches gets a "did you mean regex:true?" hint. Source-scrape
// (envelope builder is GUI-bound), mirroring the ANTS-2045 scrape above.
TEST(WorkspaceSearchPhraseHint, Ants3466MetacharRegexFalseHint) {
    const std::string src = ants_test::slurpRemoteControl();
    ASSERT_FALSE(src.empty());
    // The high-precision metachar detector helper exists.
    EXPECT_TRUE(ants_test::contains(src, "rcLooksLikeRegexButLiteral"))
        << "the metacharacter-intent detector must exist";
    // It fires only on the no-whitespace, regex:false, zero-match path (an
    // else-if off the ANTS-2045 whitespace branch so `hint` is never
    // double-set).
    EXPECT_TRUE(ants_test::contains(src, "rcLooksLikeRegexButLiteral(pattern))"))
        << "hint must gate on the metachar detector";
    EXPECT_TRUE(ants_test::contains(src, "nothingFound && !isRegex"))
        << "hint must gate on zero matches + regex:false";
    // The hint steers the caller to regex:true.
    EXPECT_TRUE(ants_test::contains(src, "did you mean regex:true?"))
        << "the advisory must suggest regex:true";
    // Detector is deliberately narrow — alternation is the canonical signal.
    EXPECT_TRUE(ants_test::contains(src, "pattern.contains(QChar('|'))"))
        << "alternation must be a detected metacharacter";
}

// ANTS-6346 — `vault\.py` under regex:false looks for a real backslash, finds
// nothing and gave no hint, which was misfiled as a search that misses files.
namespace rcdetail { bool rcLooksLikeRegexButLiteral(const QString &pattern); }
TEST(WorkspaceSearchPhraseHint, Ants6346EscapedPunctuationIsARegexSign) {
    using rcdetail::rcLooksLikeRegexButLiteral;
    EXPECT_TRUE(rcLooksLikeRegexButLiteral(QStringLiteral(R"(vault\.py)")));
    EXPECT_TRUE(rcLooksLikeRegexButLiteral(QStringLiteral(R"(foo\(bar\))")));
    EXPECT_TRUE(rcLooksLikeRegexButLiteral(QStringLiteral(R"(a\[0\])")));
    // Still narrow: a lone metacharacter is ordinary code, and so is a Windows
    // path's backslash before a letter this does not treat as an escape class.
    EXPECT_FALSE(rcLooksLikeRegexButLiteral(QStringLiteral("cfg.get(")));
    EXPECT_FALSE(rcLooksLikeRegexButLiteral(QStringLiteral("vault.py")));
    EXPECT_FALSE(rcLooksLikeRegexButLiteral(QStringLiteral(R"(C:\Users)")));
}

// ANTS-4420 — a pattern carrying HTML entities where the caller meant the
// literal characters returns zero matches and, before this, no hint at all:
// neither the ANTS-2045 branch (the pattern has no whitespace) nor ANTS-3466's
// (it was regex:true) could fire. Reported by a Charls_Site session:
// `&lt;h[123][^&gt;]*&gt;` found nothing and read as "this file has no
// headings", while the literal `<h[123][ >]` found 11 in the same file.
//
// Source-scraped for the reason the three tests above are: the envelope
// builder needs a live RemoteControl. So this pins the WIRING — that the
// detector exists, that it gates the hint, that it runs first, and that the
// hint names the literal characters. It does NOT exercise the matcher against
// a real pattern; rcContainsHtmlEntity lives in remotecontrol_internal.h,
// which no test includes, and making it test-facing is a wider change than
// this item earns.
TEST(WorkspaceSearchPhraseHint, Ants4420HtmlEntityHint) {
    const std::string src = ants_test::slurpRemoteControl();
    ASSERT_FALSE(src.empty());
    EXPECT_TRUE(ants_test::contains(src, "rcContainsHtmlEntity"))
        << "the HTML-entity detector must exist";
    EXPECT_TRUE(ants_test::contains(src, "nothingFound && rcContainsHtmlEntity(pattern)"))
        << "the hint must gate on zero matches + an entity-bearing pattern";
    // Ordered FIRST: an entity-bearing pattern that ALSO has whitespace must
    // be diagnosed as an entity problem, not sent to fix its spacing. The
    // ANTS-2045 branch is therefore an else-if off this one.
    EXPECT_TRUE(ants_test::contains(src, "else if (nothingFound && pattern.trimmed()"))
        << "the phrase branch must chain off the entity branch, so the more "
           "specific diagnosis wins and `hint` is still set at most once";
    EXPECT_TRUE(ants_test::contains(src, "did you \"\n            \"mean the literal characters")
                || ants_test::contains(src, "mean the literal characters"))
        << "the advisory must point at the literal characters";
    // Narrow by construction: `&` + a name + `;`. A bare `&` is ubiquitous in
    // real code (`a && b`) and carries no terminator, so it must not qualify.
    EXPECT_TRUE(ants_test::contains(src, "&(lt|gt|amp|quot|apos|nbsp|#[0-9]+|#x[0-9A-Fa-f]+);"))
        << "the detector must require a terminated entity, not a bare &";
}

// ANTS-4753 — a `glob` naming a dot-directory returns zero matches and, before
// this, no reason at all: `include_hidden` defaults to false, ripgrep prunes
// the hidden directory during the walk, and the caller cannot tell an absent
// string from a path that was never read. Hit in-session: a glob over
// `.github/workflows/` came back empty and the conclusion drawn from it — that
// the release workflow had lost a step — was wrong.
//
// Measured on rg 15.2.0 before implementing, because the reported fix was half
// wrong: a glob naming a hidden DIRECTORY finds nothing without --hidden, but
// an explicitly-named `lane` under one IS descended, and a hidden FILE named
// by a glob is whitelisted through. So the advisory fires on `glob` alone —
// a lane-triggered warning would be a false alarm.
//
// Source-scraped for the reason the four tests above are: the envelope builder
// needs a live RemoteControl. This pins the WIRING — the detector exists, it
// gates on zero results, it reaches every return path that can emit a zero,
// and the hint names the argument that lifts it.
TEST(WorkspaceSearchPhraseHint, Ants4753HiddenGlobHint) {
    const std::string src = ants_test::slurpRemoteControl();
    ASSERT_FALSE(src.empty());
    EXPECT_TRUE(ants_test::contains(src, "rcGlobNamesHiddenPath"))
        << "the hidden-path glob detector must exist";
    // Gated on include_hidden being off — with it on, nothing was skipped.
    EXPECT_TRUE(ants_test::contains(src, "!include_hidden && std::any_of(globs.cbegin(), globs.cend(), rcGlobNamesHiddenPath)"))
        << "the advisory must gate on include_hidden:false + a dotted glob";
    EXPECT_TRUE(ants_test::contains(src, "out[\"hidden_paths_skipped\"] = true"))
        << "the flag must land on the envelope";
    // Ordered FIRST in the zero-match chain: when the walk never reached the
    // path, no hint about the PATTERN can be the right diagnosis.
    EXPECT_TRUE(ants_test::contains(src, "if (hiddenGlobZero) {"))
        << "the hidden-path branch must lead the zero-match hint chain";
    EXPECT_TRUE(ants_test::contains(src, "else if (nothingFound && rcContainsHtmlEntity(pattern))"))
        << "the entity branch must chain off it, so `hint` is set at most once";
    // ANTS-6958 — one zero for every mode, stamped where every mode's reply
    // ends. Ants6958HiddenGlobHintNeedsATrueZero runs the modes themselves.
    EXPECT_TRUE(ants_test::contains(src, "hiddenGlobZero = nothingFound && hiddenGlobSkipped;"))
        << "the advisory's zero must be the one no-match-event test";
    EXPECT_TRUE(ants_test::contains(src, "if (hiddenGlobZero) rcStampHiddenGlobSkipped(out);"))
        << "echoEffectiveArgs must stamp it, so every mode's reply carries it";
    // The hint names the argument that lifts the filter.
    EXPECT_TRUE(ants_test::contains(src, "include_hidden:true"))
        << "the advisory must name include_hidden:true as the fix";
    // A lane is descended even when hidden, so it must not trigger this.
    EXPECT_FALSE(ants_test::contains(src, "rcGlobNamesHiddenPath(laneRaw)"))
        << "a lane naming a hidden directory is searched anyway — no advisory";
}

// A lane naming a hidden directory is searched, so its zero carries no
// hidden-path advisory, whatever the handler calls the variable.
TEST(WorkspaceSearchPhraseHint, HiddenLaneZeroHasNoHiddenPathsAdvisory) {
    if (QStandardPaths::findExecutable(QStringLiteral("rg")).isEmpty())
        GTEST_SKIP() << "ripgrep not installed";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral(".hidden")));
    {
        QFile f(root + QStringLiteral("/.hidden/notes.txt"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("present\n");
    }
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdWorkspaceSearch(
        {{QStringLiteral("caller_cwd"), root},
         {QStringLiteral("pattern"), QStringLiteral("absentneedle")},
         {QStringLiteral("lane"), QStringLiteral(".hidden")}}).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(out.contains(QStringLiteral("hidden_paths_skipped")));
}

// ANTS-7109 — the zero-match hints need a true zero too: a page past real
// matches found something, so it gets no "nothing found" hint.
TEST(WorkspaceSearchPhraseHint, Ants7109HintsNeedATrueZero) {
    if (QStandardPaths::findExecutable(QStringLiteral("rg")).isEmpty())
        GTEST_SKIP() << "ripgrep not installed";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    {
        QFile f(root + QStringLiteral("/notes7109.txt"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("alpha 7109 beta\nalpha 7109 beta\n");
    }
    RemoteControl rc(nullptr);
    const auto search = [&](QJsonObject req) {
        req[QStringLiteral("caller_cwd")] = root;
        return rc.cmdWorkspaceSearch(req).object();
    };
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    const QJsonObject paged = search({{QStringLiteral("pattern"), QStringLiteral("alpha 7109 beta")},
                                      {QStringLiteral("offset"), 5}});
    ASSERT_TRUE(paged.value(QStringLiteral("ok")).toBool()) << dump(paged);
    ASSERT_TRUE(paged.value(QStringLiteral("matches")).toArray().isEmpty()) << dump(paged);
    EXPECT_FALSE(paged.contains(QStringLiteral("hint"))) << "offset past real matches " << dump(paged);

    // A true zero still gets the phrase hint.
    const QJsonObject zero = search({{QStringLiteral("pattern"), QStringLiteral("alpha 7109 gamma")}});
    EXPECT_TRUE(zero.contains(QStringLiteral("hint"))) << dump(zero);
}

// ANTS-6958 — the four modes tested four different zeros, so the same search
// got the advisory in one mode and not another. A hidden FILE named by a glob
// is searched (rg whitelists it), so such a search can find matches and still
// return no rows. Only no match at all is the advisory's zero.
TEST(WorkspaceSearchPhraseHint, Ants6958HiddenGlobHintNeedsATrueZero) {
    if (QStandardPaths::findExecutable(QStringLiteral("rg")).isEmpty())
        GTEST_SKIP() << "ripgrep not installed";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    {
        QFile f(root + QStringLiteral("/.conf6958"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("needle_6958 one\nneedle_6958 two\n");
    }
    RemoteControl rc(nullptr);
    const auto search = [&](QJsonObject req) {
        req[QStringLiteral("caller_cwd")] = root;
        req[QStringLiteral("glob")]       = QStringLiteral(".conf6958");
        return rc.cmdWorkspaceSearch(req).object();
    };
    const auto dump = [](const QJsonObject &o) {
        return QJsonDocument(o).toJson(QJsonDocument::Compact).toStdString();
    };
    const QString flag = QStringLiteral("hidden_paths_skipped");
    const QString needle = QStringLiteral("needle_6958");

    // count_only states the fact the other modes must agree with.
    const QJsonObject counted = search({{QStringLiteral("pattern"), needle},
                                        {QStringLiteral("count_only"), true}});
    ASSERT_EQ(counted.value(QStringLiteral("count")).toInt(), 2) << dump(counted);
    EXPECT_FALSE(counted.contains(flag)) << dump(counted);

    // A page past both matches: no rows, but the pattern is present.
    const QJsonObject paged = search({{QStringLiteral("pattern"), needle},
                                      {QStringLiteral("offset"), 5}});
    ASSERT_TRUE(paged.value(QStringLiteral("ok")).toBool()) << dump(paged);
    ASSERT_TRUE(paged.value(QStringLiteral("matches")).toArray().isEmpty()) << dump(paged);
    EXPECT_FALSE(paged.contains(flag)) << "offset past real matches " << dump(paged);

    // Empty-width hits: no distinct strings, but two matching lines.
    const QJsonObject empty = search({{QStringLiteral("pattern"), QStringLiteral("x*")},
                                      {QStringLiteral("regex"), true},
                                      {QStringLiteral("matches_only"), true}});
    ASSERT_EQ(empty.value(QStringLiteral("count")).toInt(), 2) << dump(empty);
    ASSERT_TRUE(empty.value(QStringLiteral("matches")).toArray().isEmpty()) << dump(empty);
    EXPECT_FALSE(empty.contains(flag)) << "empty-width matches_only " << dump(empty);

    // A true zero still carries it, in every mode.
    for (const char *mode : {"", "count_only", "files_only", "matches_only"}) {
        QJsonObject req{{QStringLiteral("pattern"), QStringLiteral("absent_6958")}};
        if (*mode) req[QString::fromLatin1(mode)] = true;
        const QJsonObject zero = search(req);
        EXPECT_TRUE(zero.value(flag).toBool()) << "mode '" << mode << "' " << dump(zero);
    }
}

// ANTS-7870 — a literal `a|b` that finds nothing is told to pass regex:true, in
// every mode, with or without spaces around it. `||` is code, not alternation.
TEST(WorkspaceSearchPhraseHint, Ants7870LiteralPipeNamesRegexTrue) {
    if (QStandardPaths::findExecutable(QStringLiteral("rg")).isEmpty())
        GTEST_SKIP() << "ripgrep not installed";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    {
        QFile f(root + QStringLiteral("/notes7870.txt"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("alpha\nbeta\n");
    }
    RemoteControl rc(nullptr);
    const auto hint = [&](const char *pattern, const char *mode = "") {
        QJsonObject req{{QStringLiteral("caller_cwd"), root},
                        {QStringLiteral("pattern"), QString::fromLatin1(pattern)}};
        if (*mode) req[QString::fromLatin1(mode)] = true;
        return rc.cmdWorkspaceSearch(req).object().value(QStringLiteral("hint")).toString();
    };
    const QString want = QStringLiteral("regex:true for alternation");
    for (const char *mode : {"", "count_only", "files_only", "matches_only"})
        EXPECT_TRUE(hint("alpha|beta", mode).contains(want)) << "mode '" << mode << "'";
    EXPECT_TRUE(hint("gamma ray|delta").contains(want));
    EXPECT_FALSE(hint("gamma || delta").contains(want));
}

// ANTS-5139 — `\b(TODO|FIXME|TBD|XXX)\b` drew a regex_advisory naming TBD as
// a short bare term, though the boundaries around the group anchor every
// alternative. A pattern that is not wrapped whole is still judged per piece.
TEST(WorkspaceSearchPhraseHint, Ants5139BoundedGroupIsAnchored) {
    using rcdetail::rcShortBareAltTerms;
    EXPECT_TRUE(rcShortBareAltTerms(QStringLiteral("\\b(TODO|FIXME|TBD|XXX)\\b")).isEmpty())
        << "the reported pattern: every alternative is anchored";
    EXPECT_TRUE(rcShortBareAltTerms(QStringLiteral("\\b(?:tan|cos)\\b")).isEmpty())
        << "a non-capturing bounded group is anchored too";
    EXPECT_EQ(rcShortBareAltTerms(QStringLiteral("tan|cosine")),
              QStringList{QStringLiteral("tan")})
        << "an unanchored short term is still flagged";
    EXPECT_EQ(rcShortBareAltTerms(QStringLiteral("(tan)|\\b(TBD)\\b")),
              QStringList{QStringLiteral("tan")})
        << "a group that does not span the whole pattern anchors nothing else";
}
