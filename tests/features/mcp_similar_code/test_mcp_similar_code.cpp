// ANTS-1305 — feature-conformance test for similar_code. Live
// SimilarCode behaviour against a synthetic source tree + source-grep
// wiring contract. See spec.md.

#include "../../_support/expect.h"

#include "similarcode.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <cmath>
#include <cstdio>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

void writeFile(const QString &root, const QString &rel, const QString &body) {
    const QString full = root + QLatin1Char('/') + rel;
    QDir().mkpath(QFileInfo(full).absolutePath());
    QFile f(full);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        std::fprintf(stderr, "setup-fail: cannot write %s\n",
                     full.toUtf8().constData());
        std::exit(2);
    }
    f.write(body.toUtf8());
    f.close();
}

const SimilarCode::Match *findByFile(const SimilarCode::Result &r,
                                     const QString &file) {
    for (const auto &m : r.matches)
        if (m.file == file) return &m;
    return nullptr;
}

bool tokensEqual(const QStringList &got, std::initializer_list<const char *> want) {
    if (got.size() != static_cast<int>(want.size())) return false;
    int i = 0;
    for (const char *w : want)
        if (got.at(i++) != QLatin1String(w)) return false;
    return true;
}

}  // namespace

TEST(McpSimilarCode, TokenizeAndJaccard) {
    expect_reset();

    expect(tokensEqual(SimilarCode::tokenize(
               QStringLiteral("class FooDialog : public QDialog")),
               {"class", "foodialog", "public", "qdialog"}),
           "tokenize: class shape splits as expected");
    expect(tokensEqual(SimilarCode::tokenize(
               QStringLiteral("void cmdBar(const QJsonObject&)")),
               {"void", "cmdbar", "const", "qjsonobject"}),
           "tokenize: function shape splits on punctuation");
    expect(tokensEqual(SimilarCode::tokenize(QStringLiteral("cmd_bar")),
               {"cmd", "bar"}),
           "tokenize: underscore is a separator");
    expect(SimilarCode::tokenize(QStringLiteral("a + b")).isEmpty(),
           "tokenize: all-1-char tokens dropped");

    const QStringList a{QStringLiteral("a"), QStringLiteral("b"),
                        QStringLiteral("c")};
    const QStringList b{QStringLiteral("b"), QStringLiteral("c"),
                        QStringLiteral("d")};
    expect(std::abs(SimilarCode::jaccard(a, b) - 0.5) < 1e-9,
           "jaccard: 2/4 == 0.5");
    expect(SimilarCode::jaccard({QStringLiteral("x")},
                                {QStringLiteral("y")}) == 0.0,
           "jaccard: disjoint == 0");
    expect(SimilarCode::jaccard({}, {}) == 0.0,
           "jaccard: empty/empty == 0");

    EXPECT_EQ(0, expect_failures());
}

TEST(McpSimilarCode, LiveBehaviour) {
    expect_reset();

    QTemporaryDir tmp;
    expect(tmp.isValid(), "setup: QTemporaryDir valid");
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();

    // Two QDialog subclasses + one unrelated class in one header.
    writeFile(root, QStringLiteral("src/dialogs.h"),
              QStringLiteral("class RoadmapDialog : public QDialog {\n"   // L1
                             "};\n"
                             "class AuditDialog : public QDialog {\n"     // L3
                             "};\n"
                             "class PlainThing {\n"                       // L5
                             "};\n"));
    // A C++ member definition (FileOutline kind "func").
    writeFile(root, QStringLiteral("src/dialogs.cpp"),
              QStringLiteral("void RoadmapDialog::doRefresh() {\n"
                             "}\n"));
    // A Python module with a TOP-LEVEL def. FileOutline's rxPy anchors
    // at column 0, so only top-level def/class are extracted (an
    // indented method is not). Kept top-level so it is a real candidate.
    writeFile(root, QStringLiteral("app.py"),
              QStringLiteral("def compute(value):\n"
                             "    return value\n"));
    // Skipped dirs — a QDialog subclass that must never surface.
    const QString skipBody =
        QStringLiteral("class SkipMe : public QDialog {\n};\n");
    writeFile(root, QStringLiteral("build/skip.h"), skipBody);
    writeFile(root, QStringLiteral("node_modules/skip.h"), skipBody);
    writeFile(root, QStringLiteral(".hidden/skip.h"), skipBody);
    writeFile(root, QStringLiteral("build-x/skip.h"), skipBody);
    // A symlinked directory that leads outside the root is not followed.
    QTemporaryDir elsewhere;
    expect(elsewhere.isValid(), "setup: outside dir valid");
    writeFile(elsewhere.path(), QStringLiteral("skip.h"), skipBody);
    expect(QFile::link(elsewhere.path(), root + QStringLiteral("/linked")),
           "setup: directory symlink made");

    SimilarCode::Options def;  // all defaults (auto, cap 3)

    // INV — ranking: QDialog subclasses rank above the plain class.
    const auto q = SimilarCode::findSimilar(
        root, QStringLiteral("class FooDialog : public QDialog"), def);
    expect(q.ok, "ranking: ok");
    const auto *road = findByFile(q, QStringLiteral("src/dialogs.h"));
    expect(road != nullptr, "ranking: dialogs.h surfaced");
    // First two matches are the QDialog subclasses (score 0.6), both
    // kind=class, lang=cpp; PlainThing (0.2) ranks below.
    expect(q.matches.size() == 3, "ranking: all 3 score>0 classes returned");
    expect(!q.matches.isEmpty() &&
               q.matches.first().score > q.matches.last().score,
           "ranking: descending score order");
    expect(!q.matches.isEmpty() &&
               q.matches.first().kind == QStringLiteral("class") &&
               q.matches.first().lang == QStringLiteral("cpp"),
           "ranking: kind/lang from FileOutline");
    bool topTwoAreDialogs = q.matches.size() >= 2 &&
        q.matches.at(0).signature.contains(QStringLiteral("QDialog")) &&
        q.matches.at(1).signature.contains(QStringLiteral("QDialog"));
    expect(topTwoAreDialogs, "ranking: top two matches are QDialog subclasses");
    // Tie-break: RoadmapDialog (line 1) before AuditDialog (line 3).
    expect(q.matches.size() >= 2 &&
               q.matches.at(0).line < q.matches.at(1).line,
           "ranking: equal-score tie broken by (file,line) ascending");

    // INV — project-relative paths.
    bool relOk = true;
    for (const auto &m : q.matches)
        if (m.file.startsWith(QLatin1Char('/')) || m.file.contains(root))
            relOk = false;
    expect(relOk, "paths: project-relative (no temp-root prefix)");

    // INV — skipped dirs never contribute.
    const auto skip = SimilarCode::findSimilar(
        root, QStringLiteral("class SkipMe : public QDialog"), def);
    bool noSkip = true;
    for (const auto &m : skip.matches)
        if (m.signature.contains(QStringLiteral("SkipMe"))) noSkip = false;
    expect(noSkip, "skip: build/build-*/node_modules/dot-dir/symlinked classes not matched");

    // INV — C++ member def is captured as kind func.
    const auto fn = SimilarCode::findSimilar(
        root, QStringLiteral("void RoadmapDialog doRefresh"), def);
    bool sawFunc = false;
    for (const auto &m : fn.matches)
        if (m.kind == QStringLiteral("func") &&
            m.file == QStringLiteral("src/dialogs.cpp")) sawFunc = true;
    expect(sawFunc, "extract: C++ member definition surfaces as kind=func");

    // INV — lang filter: py-only finds the python def, no C++.
    SimilarCode::Options pyOnly;
    pyOnly.lang = SimilarCode::Lang::Py;
    const auto py = SimilarCode::findSimilar(
        root, QStringLiteral("def compute(self)"), pyOnly);
    bool pyHit = false, cppLeak = false;
    for (const auto &m : py.matches) {
        if (m.lang == QStringLiteral("py")) pyHit = true;
        if (m.lang == QStringLiteral("cpp")) cppLeak = true;
    }
    expect(pyHit, "lang=py: python signature found");
    expect(!cppLeak, "lang=py: no C++ signatures leak in");

    // INV — lang filter: cpp-only leaves the python def out.
    SimilarCode::Options cppOnly;
    cppOnly.lang = SimilarCode::Lang::Cpp;
    const auto cpp = SimilarCode::findSimilar(
        root, QStringLiteral("def compute(value) class RoadmapDialog"), cppOnly);
    bool cppHit = false, pyLeak = false;
    for (const auto &m : cpp.matches) {
        if (m.lang == QStringLiteral("cpp")) cppHit = true;
        if (m.lang == QStringLiteral("py")) pyLeak = true;
    }
    expect(cppHit, "lang=cpp: a C++ signature is found");
    expect(!pyLeak, "lang=cpp: no Python signatures leak in");

    // INV — score>0 only: a no-overlap shape returns empty.
    const auto none = SimilarCode::findSimilar(
        root, QStringLiteral("zzzznomatchzzzz wwwwnopezzz"), def);
    expect(none.ok && none.matches.isEmpty() && none.matchesTotal == 0,
           "empty: no token overlap → ok with empty matches");

    // INV — maxResults caps; matches_count pre-cap; truncated flips.
    SimilarCode::Options cap1;
    cap1.maxResults = 1;
    const auto capped = SimilarCode::findSimilar(
        root, QStringLiteral("class FooDialog : public QDialog"), cap1);
    expect(capped.matches.size() == 1, "cap: matches capped to maxResults");
    expect(capped.matchesTotal == 3, "cap: matchesTotal is pre-cap (3)");
    expect(capped.truncated, "cap: truncated set when capped");
    expect(!capped.matches.isEmpty() &&
               capped.matches.first().signature.contains(QStringLiteral("QDialog")),
           "cap: the single kept match is the best-ranked one");

    EXPECT_EQ(0, expect_failures());
}

// ANTS-3380 — an incidental single-token overlap must not tie/outrank a
// genuinely richer (2+ shared token) signature. Pre-fix, token-set Jaccard
// let a 1-token-overlap trivial signature score HIGHER than a 2-token
// overlap and take the top slot; the ×0.5 single-token penalty flips it.
TEST(McpSimilarCode, Ants3380IncidentalOverlapPenalty) {
    expect_reset();

    QTemporaryDir tmp;
    expect(tmp.isValid(), "setup: QTemporaryDir valid");
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();

    // Two member-function definitions (FileOutline kind "func"):
    //  - Zeta::run()  shares only "run" with the query (1 token) →
    //    raw Jaccard 1/4 = 0.25.
    //  - Alpha::run(int cc, long dd, char ee) shares "alpha"+"run"
    //    (2 tokens) but has 9 signature tokens → raw Jaccard 2/9 ≈ 0.2222.
    // Pre-fix the trivial 0.25 outranks the rich 0.2222; post-fix the
    // penalty drops the trivial to 0.125, below the rich 0.2222.
    writeFile(root, QStringLiteral("src/trivial.cpp"),
              QStringLiteral("void Zeta::run() {\n"
                             "}\n"));
    writeFile(root, QStringLiteral("src/rich.cpp"),
              QStringLiteral("void Alpha::run(int cc, long dd, char ee) {\n"
                             "}\n"));

    SimilarCode::Options def;
    const auto q = SimilarCode::findSimilar(
        root, QStringLiteral("alpha run"), def);
    expect(q.ok, "penalty: ok");

    const auto *trivial = findByFile(q, QStringLiteral("src/trivial.cpp"));
    const auto *rich    = findByFile(q, QStringLiteral("src/rich.cpp"));
    expect(trivial != nullptr, "penalty: trivial candidate surfaced");
    expect(rich != nullptr, "penalty: rich candidate surfaced");

    // The single-token overlap is halved (0.25 → 0.125); the 2-token
    // overlap keeps its raw score. Pre-fix these were 0.25 and 0.2222.
    if (trivial) expect(std::abs(trivial->score - 0.125) < 1e-6,
                        "penalty: single-token overlap halved to 0.125");
    if (rich) expect(std::abs(rich->score - 0.2222) < 1e-4,
                     "penalty: two-token overlap keeps ~0.2222 (unpenalised)");

    // Ranking flips: the richer match is now first.
    expect(!q.matches.isEmpty() &&
               q.matches.first().file == QStringLiteral("src/rich.cpp"),
           "penalty: richer 2-token overlap now ranks above the trivial one");

    EXPECT_EQ(0, expect_failures());
}

TEST(McpSimilarCode, HardCapAndBadArgs) {
    expect_reset();

    QTemporaryDir tmp;
    expect(tmp.isValid(), "setup: QTemporaryDir valid");
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();

    // 25 QDialog subclasses, one per file — exceeds the hard cap of 20.
    for (int i = 0; i < 25; ++i) {
        writeFile(root, QStringLiteral("src/w%1.h").arg(i),
                  QStringLiteral("class Widget%1 : public QDialog {\n};\n").arg(i));
    }
    SimilarCode::Options big;
    big.maxResults = 100;  // above the hard cap
    const auto r = SimilarCode::findSimilar(
        root, QStringLiteral("class X : public QDialog"), big);
    expect(r.matches.size() == 20, "hardcap: matches clamped to 20");
    expect(r.matchesTotal == 25, "hardcap: matchesTotal is the pre-cap 25");
    expect(r.truncated, "hardcap: truncated set");

    // bad_args refusals from the lib.
    const auto empty = SimilarCode::findSimilar(root, QString(), big);
    expect(!empty.ok && empty.code == QStringLiteral("bad_args"),
           "bad_args: empty shape refused");
    const auto noTok = SimilarCode::findSimilar(
        root, QStringLiteral("a + b"), big);
    expect(!noTok.ok && noTok.code == QStringLiteral("bad_args"),
           "bad_args: token-empty shape refused");
    const auto tooLong = SimilarCode::findSimilar(
        root, QString(513, QLatin1Char('x')), big);
    expect(!tooLong.ok && tooLong.code == QStringLiteral("bad_args"),
           "bad_args: over-512-char shape refused");

    EXPECT_EQ(0, expect_failures());
}

// ANTS-4951 — `query` is an alias for `shape`.
//
// Reported by a session that called similar_code {query:...} and got bad_args
// with ignored_args:["query"]. The refusal is good and self-correcting in one
// cycle; the reason `query` is the natural guess is that workspace_search takes
// it as an alias for `pattern`, so the two search-shaped verbs in one family
// took different names for the same idea.
//
// Scraped rather than driven: the alias lives in the HANDLER, and this bundle
// cannot link RemoteControl — the same reason WiringContract below is a scrape.
// The needles are chosen to be absent from the pre-fix tree and to survive a
// re-wrap: each is a single short fragment on one source line.
TEST(McpSimilarCode, Ants4951QueryIsAnAliasForShape) {
    expect_reset();

    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();

    // The fallback itself: `shape` is read first and the alias consulted only
    // when it is empty.
    expect(contains(rcCpp, "shape = req.value(QStringLiteral(\"query\"))"),
           "alias: cmdSimilarCode falls back to `query`");
    expect(contains(rcCpp, "if (shape.isEmpty())"),
           "alias: the fallback is guarded");
    // ANTS-6360 — sending both names refuses bad_op_combo with supplied[]
    // (mcp-tools.md, schema hygiene), rather than silently using `shape`.
    expect(contains(rcCpp, "aliasClash(req, \"similar_code\", {\"shape\", \"query\"})"),
           "alias: shape + query together refuse instead of picking one");

    // Declared, or additionalProperties:false refuses the call before the
    // handler is reached, and ANTS-2175 reports it in ignored_args on a
    // permissive client — telling the caller its argument did nothing on the
    // call that argument had just steered (ANTS-4621's reasoning).
    expect(contains(ciCpp, "props[\"query\"] = p;"),
           "alias: `query` is declared in a tool schema");
    expect(contains(ciCpp, "ANTS-4951"),
           "alias: the schema says which argument it aliases");

    EXPECT_EQ(0, expect_failures());
}

TEST(McpSimilarCode, WiringContract) {
    expect_reset();

    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string mwCpp = ants_test::slurpMainWindow();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();

    expect(contains(rcHdr, "cmdSimilarCode"),
           "wiring: handler declared in remotecontrol.h");
    expect(contains(rcCpp, "RemoteControl::cmdSimilarCode"),
           "wiring: cmdSimilarCode defined");
    expect(contains(rcCpp, "\"similar-code\""),
           "wiring: IPC dispatch verb wired");

    expect(contains(mwCpp, "registerToolProvider(\"similar_code\""),
           "wiring: tool registered in mainwindow.cpp");

    expect(contains(ciCpp, "t[\"name\"] = \"similar_code\""),
           "wiring: tool descriptor present");
    expect(contains(ciCpp, "\"similar_code\"),       {600,  2500}"),
           "wiring: similar_code token-cost entry");
    // kindForName branch: QLatin1String form is unique to the bucket
    // map (the contract uses QStringLiteral); "pattern" return is the
    // only QStringLiteral("pattern") in the file.
    expect(contains(ciCpp, "QLatin1String(\"similar_code\")"),
           "wiring: kindForName has a similar_code branch");
    expect(contains(ciCpp, "QStringLiteral(\"pattern\")"),
           "wiring: kindForName pattern bucket return present");
    expect(contains(ciCpp,
               "if (toolName == QStringLiteral(\"similar_code\"))        return C::Required;"),
           "wiring: similar_code contract Required");

    EXPECT_EQ(0, expect_failures());
}

// ANTS-2150 follow-on (3) — similar_code scans the brace family the symbol
// verbs already cover (Rust, Go, JS/TS, …), and lang:"generic" restricts to it.
TEST(McpSimilarCode, Ants2150BraceFamilyIsScanned) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    writeFile(root, QStringLiteral("src/lib.rs"),
              QStringLiteral("pub fn parse_config(path: &str) -> Config {\n}\n"));
    writeFile(root, QStringLiteral("src/conf.h"),
              QStringLiteral("Config parse_config(const char *path);\n"));

    const auto all = SimilarCode::findSimilar(
        root, QStringLiteral("fn parse_config(path: &str) -> Config"), {});
    ASSERT_TRUE(all.ok);
    const auto *rs = findByFile(all, QStringLiteral("src/lib.rs"));
    ASSERT_NE(rs, nullptr) << "a Rust signature must be a candidate";
    EXPECT_EQ(rs->lang.toStdString(), "generic");

    SimilarCode::Options only;
    only.lang = SimilarCode::parseLang(QStringLiteral("generic"));
    const auto gen = SimilarCode::findSimilar(
        root, QStringLiteral("fn parse_config(path: &str) -> Config"), only);
    ASSERT_TRUE(gen.ok);
    EXPECT_NE(findByFile(gen, QStringLiteral("src/lib.rs")), nullptr);
    EXPECT_EQ(findByFile(gen, QStringLiteral("src/conf.h")), nullptr)
        << "lang:\"generic\" must leave the C++ header out";
}
