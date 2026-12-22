// ANTS-1636 — feature-conformance test for find_sources. Pure-function
// tests for FindSources::* plus source-grep wiring of the MCP tool.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"

#include "findsources.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <string>

#include <gtest/gtest.h>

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

// Build a tiny synthetic project tree under a QTemporaryDir for the
// findSources() golden-path tests.
struct Sandbox {
    QTemporaryDir dir;
    QString root;
    bool ok = false;

    // QTemporaryDir is non-movable on the project's Qt 6.2 CI baseline
    // (its move ctor only arrived in Qt 6.10), so Sandbox can't be
    // returned by value portably — populate in place instead.
    void build() {
        root = dir.path();
        if (!QDir(root).mkpath(QStringLiteral("src"))) return;
        if (!QDir(root).mkpath(QStringLiteral("tests/features/foo"))) return;
        // src/auditrunner.cpp — filename + body mentions "audit_run".
        write("src/auditrunner.cpp",
              "void AuditRunner::audit_run() {}\n"
              "void AuditRunner::audit_run_loop() {}\n");
        // src/auditrunner.h — header.
        write("src/auditrunner.h",
              "class AuditRunner { void audit_run(); };\n");
        // src/randomthing.cpp — unrelated.
        write("src/randomthing.cpp", "int main() { return 0; }\n");
        // src/testauditengine.cpp — content mentions audit_run.
        write("src/testauditengine.cpp",
              "// engine for test audit. audit_run called here.\n");
        // tests/features/foo/test_foo.cpp — role:test.
        write("tests/features/foo/test_foo.cpp",
              "// audit_run-ish test fixture\n");
        // moc-generated noise that must be skipped.
        write("src/moc_widget.cpp",
              "// audit_run pretend match (skip me)\n");
        ok = true;
    }
    void write(const QString &rel, const QByteArray &body) {
        QFile f(root + QLatin1Char('/') + rel);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
        f.write(body);
        f.close();
    }
};

}  // namespace

TEST(McpFindSources, Tokenise) {
    expect_reset();

    // INV-1 — punctuation split, short-token drop, roadmap-id drop.
    auto toks = FindSources::tokenise(
        QStringLiteral("audit cache invalidation in ANTS-1735 (model auto)"));
    expect(toks.contains(QStringLiteral("audit")),
           "INV-1: tokenises bare words");
    expect(toks.contains(QStringLiteral("cache")), "INV-1: cache token");
    expect(toks.contains(QStringLiteral("invalidation")),
           "INV-1: invalidation token");
    expect(toks.contains(QStringLiteral("model")), "INV-1: model token");
    expect(!toks.contains(QStringLiteral("in")),
           "INV-1: short token (in) dropped");
    expect(!toks.contains(QStringLiteral("ANTS-1735")),
           "INV-1: roadmap id dropped");

    EXPECT_EQ(0, expect_failures());
}

TEST(McpFindSources, VariantsForToken) {
    expect_reset();

    // INV-2 — variants cover snake/camel/dropped-separator.
    auto v = FindSources::variantsForToken(QStringLiteral("audit_run"));
    expect(v.contains(QStringLiteral("audit_run")),
           "INV-2: original lowercase variant present");
    expect(v.contains(QStringLiteral("auditRun")),
           "INV-2: camelCase variant present");
    expect(v.contains(QStringLiteral("auditrun")),
           "INV-2: dropped-separator variant present");
    // PascalCase emitted when token had separators.
    expect(v.contains(QStringLiteral("AuditRun")),
           "INV-2: PascalCase variant present when separators exist");

    // Camel-input → snake variant.
    auto v2 = FindSources::variantsForToken(QStringLiteral("AuditRunner"));
    expect(v2.contains(QStringLiteral("audit_runner")),
           "INV-2: camelCase input → snake_case variant present");

    EXPECT_EQ(0, expect_failures());
}

TEST(McpFindSources, FindSourcesGoldenPath) {
    expect_reset();

    Sandbox s;
    s.build();
    expect(s.ok, "sandbox set up");

    // Query for "audit run" against the synthetic project.
    auto r = FindSources::findSources(
        QStringLiteral("audit run"), s.root);

    expect(!r.files.isEmpty(), "INV-3: golden-path returns matches");

    // Find auditrunner.cpp + auditrunner.h — they should be top hits
    // because the filename matches the tokens.
    bool foundImpl = false, foundHeader = false;
    bool generatedSkipped = true, randomDropped = true;
    int testRoleSeen = 0;
    for (const auto &h : r.files) {
        if (h.path == QStringLiteral("src/auditrunner.cpp")) {
            foundImpl = true;
            expect(h.role == QStringLiteral("impl"),
                   "INV-8: src/*.cpp role = impl");
        }
        if (h.path == QStringLiteral("src/auditrunner.h")) {
            foundHeader = true;
            expect(h.role == QStringLiteral("header"),
                   "INV-8: src/*.h role = header");
        }
        if (h.path.contains(QLatin1String("moc_"))) {
            generatedSkipped = false;
        }
        if (h.path == QStringLiteral("src/randomthing.cpp")) {
            randomDropped = false;
        }
        if (h.role == QStringLiteral("test")) ++testRoleSeen;
    }
    expect(foundImpl,   "INV-3: auditrunner.cpp in results");
    expect(foundHeader, "INV-3: auditrunner.h in results");
    expect(generatedSkipped,
           "INV-6: moc_ generated file skipped");
    expect(randomDropped,
           "INV-7: file with zero hits dropped from results");
    expect(testRoleSeen >= 1,
           "INV-8: tests/ path classified as role=test");

    EXPECT_EQ(0, expect_failures());
}

// ANTS-4120 — the generated-file skip is CodeWalk::isGeneratedSource, so a
// shader byte-array header (the ANTS-4096 omission) is skipped like moc_.
TEST(McpFindSources, Ants4120SkipsEveryGeneratedSourceShape) {
    Sandbox s;
    s.build();
    ASSERT_TRUE(s.ok);
    s.write("src/frag.spv.h", "// audit_run pretend match (skip me)\n");
    s.write("src/font.ttf.h", "// audit_run pretend match (skip me)\n");
    const auto r = FindSources::findSources(QStringLiteral("audit run"), s.root);
    ASSERT_FALSE(r.files.isEmpty());
    for (const auto &h : r.files) {
        EXPECT_FALSE(h.path.endsWith(QLatin1String(".spv.h")) ||
                     h.path.endsWith(QLatin1String(".ttf.h")))
            << "generated file returned: " << h.path.toStdString();
    }
}

TEST(McpFindSources, FindSourcesBadRoot) {
    expect_reset();
    auto r = FindSources::findSources(
        QStringLiteral("audit run"),
        QStringLiteral("/nonexistent/path/that/does/not/exist"));
    expect(r.files.isEmpty(),
           "bad root → empty result, no crash");
    EXPECT_EQ(0, expect_failures());
}

TEST(McpFindSources, PrewarmParity) {
    expect_reset();

    Sandbox s;
    s.build();
    expect(s.ok, "sandbox set up");

    // INV-14 — prewarm() shares collectCandidates() with findSources(), so
    // it warms EXACTLY the query's candidate set: its touched-file count
    // equals findSources().filesScanned for the same root.
    const int warmed  = FindSources::prewarm(s.root);
    const int scanned =
        FindSources::findSources(QStringLiteral("audit run"), s.root)
            .filesScanned;
    expect(warmed == scanned,
           "INV-14: prewarm touches the find_sources candidate set");
    expect(warmed > 0, "INV-14: prewarm warms a non-empty tree");

    // INV-14 — bad root warms nothing, no crash (parity with BadRoot).
    expect(FindSources::prewarm(
               QStringLiteral("/nonexistent/path/that/does/not/exist")) == 0,
           "INV-14: prewarm(bad root) == 0");

    EXPECT_EQ(0, expect_failures());
}

// ANTS-3489 — collectCandidates honours .ants/project.json source_roots so a
// C/C++ project laid out beyond src/ + tests/ is actually scanned, instead of
// yielding files_scanned:0 (which reads as "every token unmatched" — an empty
// index indistinguishable from "scanned but no hit").
TEST(McpFindSources, HonoursProjectSettingsRoots) {
    expect_reset();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    // C++ source under a non-default `engine/` root — no src/ or tests/.
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("engine")));
    auto put = [&](const QString &rel, const QByteArray &body) {
        QFile f(root + QLatin1Char('/') + rel);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body);
    };
    put(QStringLiteral("engine/widgetregistry.cpp"),
        "void WidgetRegistry::registerWidget() {}\n");

    // Without a project.json, the src/+tests/ default misses engine/ entirely:
    // files_scanned:0 — the exact ANTS-3489 symptom.
    const auto before =
        FindSources::findSources(QStringLiteral("widget registry"), root);
    expect(before.filesScanned == 0,
           "ANTS-3489: default src/+tests/ walk scans 0 on an engine/ layout");
    expect(before.files.isEmpty(), "ANTS-3489: and returns no files");

    // Declare source_roots:["engine"] — now the walk reaches it.
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral(".ants")));
    put(QStringLiteral(".ants/project.json"),
        "{\"source_roots\": [\"engine\"]}\n");
    const auto after =
        FindSources::findSources(QStringLiteral("widget registry"), root);
    expect(after.filesScanned > 0,
           "ANTS-3489: declared source_roots make the walk scan the tree");
    bool found = false;
    for (const auto &h : after.files)
        if (h.path.contains(QStringLiteral("widgetregistry"))) found = true;
    expect(found, "ANTS-3489: the engine/ source file is now found");

    EXPECT_EQ(0, expect_failures());
}

// ANTS-5987 — a token found only in the body of a file whose NAME matched a
// different token is a hit, not an unmatched term.
TEST(McpFindSources, Ants5987BodyHitCountsWhenNameMatchedAnotherToken) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("src")));
    QFile f(root + QStringLiteral("/src/alpha.cpp"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("void zebra() {}\n");
    f.close();

    const auto r = FindSources::findSources(QStringLiteral("alpha zebra"), root);
    ASSERT_EQ(r.files.size(), 1);
    EXPECT_TRUE(r.unmatchedTerms.isEmpty())
        << "unmatched: " << r.unmatchedTerms.join(", ").toStdString();
}

// ANTS-3489 — a committed virtualenv / node_modules under a flat-root
// source_roots=["."] must not drag vendored C/C++ into the candidate set.
TEST(McpFindSources, PrunesNoiseDirsUnderFlatRoot) {
    expect_reset();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();
    auto put = [&](const QString &rel, const QByteArray &body) {
        QFile f(root + QLatin1Char('/') + rel);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body);
    };
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("node_modules/pkg")));
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral(".ants")));
    put(QStringLiteral("app.cpp"), "void appMain() { /* widget */ }\n");
    put(QStringLiteral("node_modules/pkg/vendor.h"),
        "// widget widget widget vendored noise\n");
    put(QStringLiteral(".ants/project.json"),
        "{\"source_roots\": [\".\"]}\n");

    const auto r = FindSources::findSources(QStringLiteral("widget"), root);
    bool sawVendor = false;
    for (const auto &h : r.files)
        if (h.path.contains(QStringLiteral("node_modules"))) sawVendor = true;
    expect(!sawVendor, "ANTS-3489: vendored node_modules/ tree is pruned");
    // Positive control: the walk did scan the flat root.
    bool sawApp = false;
    for (const auto &h : r.files)
        if (h.path == QStringLiteral("app.cpp")) sawApp = true;
    expect(sawApp, "ANTS-3489: the real root-level file is still scanned");

    EXPECT_EQ(0, expect_failures());
}

// ANTS-7443 (F439) — find_sources, codebase_index and CodeWalk::collect walk
// a tree through CodeWalk::walkTree alone; no second copy of the walk stays.
TEST(McpFindSources, Ants7443OneSharedDirectoryWalk) {
    std::string srcDir = SRC_REMOTECONTROL_H_PATH;
    srcDir.erase(srcDir.rfind('/') + 1);
    for (const char *f : {"findsources.cpp", "codebaseindex.cpp", "codewalk.cpp"}) {
        const std::string src = ants_test::slurpFile(srcDir + f);
        ASSERT_FALSE(src.empty()) << f;
        EXPECT_TRUE(contains(src, "walkTree(")) << f << " does not use CodeWalk::walkTree";
        EXPECT_FALSE(contains(src, "QDirIterator")) << f << " walks a tree of its own";
    }
}

// ANTS-7463 — each duplicate block, misleading name or hand-kept constant
// named by the review is gone. F469 is a comment and has no check here.
TEST(McpFindSources, Ants7463DuplicatesAndOldNamesAreGone) {
    std::string srcDir = SRC_REMOTECONTROL_H_PATH;
    srcDir.erase(srcDir.rfind('/') + 1);
    const auto src = [&](const char *f) {
        const std::string s = ants_test::slurpFile(srcDir + f);
        EXPECT_FALSE(s.empty()) << f;
        return s;
    };
    const auto count = [](const std::string &s, const std::string &needle) {
        int n = 0;
        for (size_t at = s.find(needle); at != std::string::npos; at = s.find(needle, at + 1)) ++n;
        return n;
    };
    const std::string region = src("readregion.cpp");
    EXPECT_EQ(count(region, "ambiguous = true"), 1) << "F456: resolveSection repeats its uniqueness rule";
    EXPECT_EQ(count(region, "raw = text.toUtf8()"), 1) << "F463: the extract loop re-syncs raw by hand";
    EXPECT_FALSE(contains(src("trace/trace.cpp"), "512 * 1024")) << "F458: trace keeps its own read caps";
    const std::string scrapes = src("sourcescrapes.cpp");
    EXPECT_FALSE(contains(scrapes, "readRows")) << "F461";
    EXPECT_FALSE(contains(scrapes, "readerRows")) << "F461";
    EXPECT_FALSE(contains(src("commentclaims.cpp"), "familyOf(")) << "F447";
    EXPECT_FALSE(contains(src("codebaseindex.cpp"), "withLane")) << "F443";
}

// A symlinked file under a source root that points outside the project is
// not read: the walk must stay inside the root subtree, as codebase_index's
// does (QDir::NoSymLinks).
TEST(McpFindSources, DoesNotFollowSymlinkOutOfRoot) {
    expect_reset();

    QTemporaryDir tmp, outside;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(outside.isValid());
    const QString root = tmp.path();
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("src")));
    {
        QFile f(outside.path() + QStringLiteral("/secret.cpp"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("// zebrafinch zebrafinch zebrafinch outside the project\n");
    }
    ASSERT_TRUE(QFile::link(outside.path() + QStringLiteral("/secret.cpp"),
                            root + QStringLiteral("/src/leak.cpp")));

    const auto r = FindSources::findSources(QStringLiteral("zebrafinch"), root);
    bool sawLink = false;
    for (const auto &h : r.files)
        if (h.path.contains(QStringLiteral("leak.cpp"))) sawLink = true;
    expect(!sawLink, "a symlinked file pointing outside the root is not read");

    EXPECT_EQ(0, expect_failures());
}

TEST(McpFindSources, WiringContract) {
    expect_reset();

    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string mwCpp = ants_test::slurpMainWindow();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();

    // INV-9 — declaration + definition.
    expect(contains(rcHdr, "cmdFindSources"),
           "INV-9: declared in remotecontrol.h");
    expect(contains(rcCpp, "RemoteControl::cmdFindSources"),
           "INV-9: defined in remotecontrol.cpp");

    // INV-10 — mainwindow registration with Required contract.
    expect(contains(mwCpp, "registerToolProvider(\"find_sources\""),
           "INV-10: find_sources registered in mainwindow.cpp");
    expect(contains(mwCpp,
               "CallerCwdContract::Required,\n"
               "        rcDelegate(rc, &RemoteControl::cmdFindSources)"),
           "INV-10: registered with Required contract");

    // INV-11 — claudeintegration descriptor + cost + bucket + contract.
    expect(contains(ciCpp, "t[\"name\"] = \"find_sources\""),
           "INV-11: tool descriptor present");
    expect(ants_test::squashWhitespace(ciCpp).find(
               "{QStringLiteral(\"find_sources\"), {600, 3500}}") != std::string::npos,
           "INV-11: find_sources' own token-cost row");
    expect(contains(ciCpp,
               "name == QLatin1String(\"find_sources\")"),
           "INV-11: kindForName workspace bucket membership");
    // ANTS-2067 — normalise whitespace: the source aligns `return` with
    // spaces, so an exact-string match was fragile to a realignment.
    expect(ants_test::squashWhitespace(ciCpp).find(
               "if (toolName == QStringLiteral(\"find_sources\")) "
               "return C::Required;") != std::string::npos,
           "INV-11: callerCwdContractFor Required branch");

    // ANTS-3415 — `symbol` accepted as an alias for `topic` (handler
    // fallback + schema prop so it isn't flagged in ignored_args).
    expect(contains(rcCpp, "req.value(QStringLiteral(\"symbol\"))"),
           "INV-12: handler reads the `symbol` alias for `topic`");
    expect(contains(ciCpp, "props[\"symbol\"]"),
           "INV-12: schema declares the `symbol` alias prop");

    // INV-13 (ANTS-3435) — an empty result carries a redirect `hint` so a
    // caller doesn't read files_count:0 as a genuine "no such code". The
    // hint names the exact-match verbs (workspace_search / find_definition /
    // find_caller) find_sources' filename/keyword ranking can't substitute for.
    const std::string handler = ants_test::slurpFunctionBody(
        rcCpp, "QJsonDocument RemoteControl::cmdFindSources(");
    const std::string code = ants_test::stripComments(handler);
    expect(contains(code, "if (files.isEmpty())") &&
               contains(code, "out[QStringLiteral(\"hint\")]"),
           "INV-13: cmdFindSources emits a hint on an empty result");
    expect(contains(handler, "ANTS-3435"),
           "INV-13: empty-result hint carries an ANTS-3435 anchor");
    expect(contains(code, "workspace_search") &&
               contains(code, "find_caller"),
           "INV-13: hint redirects to workspace_search / find_caller");

    // INV-15 (ANTS-3489) — a DISTINCT hint fires when the candidate set was
    // empty (files_scanned:0), naming the empty-index cause (non-C/C++ project
    // or an undeclared source_root) rather than the generic no-match redirect.
    expect(contains(rcCpp, "res.filesScanned == 0"),
           "INV-15: cmdFindSources branches on an empty candidate set");
    expect(contains(rcCpp, "scanned 0 files") &&
               contains(rcCpp, "source_roots"),
           "INV-15: files_scanned:0 hint names the empty-index cause + source_roots");

    EXPECT_EQ(0, expect_failures());
}

// ANTS-5103 — the candidate walk is capped by Options::maxFiles and says so.
// It scanned every file under the roots with no count cap; the header
// recorded ~52 s cold on this repo.
TEST(McpFindSources, Ants5103WalkIsCappedAndSaysSo) {
    Sandbox s;
    s.build();
    ASSERT_TRUE(s.ok);
    FindSources::Options o;
    o.maxFiles = 2;
    const auto r = FindSources::findSources(QStringLiteral("audit run"), s.root, o);
    EXPECT_TRUE(r.walkCapped) << "five candidate files must trip a cap of two";
    EXPECT_LE(r.filesScanned, 2);

    const auto whole = FindSources::findSources(QStringLiteral("audit run"), s.root);
    EXPECT_FALSE(whole.walkCapped) << "the default cap must not fire on a small tree";
}

// ANTS-6824 — find_sources and codebase_index share one role rule: test
// first (`tests/` prefix, `/tests/` inside, a `test_` file name), then a
// .h/.hpp/.hh/.hxx header, else impl. Before it, a `test_` name was impl here.
TEST(McpFindSources, Ants6824RoleRuleSharedWithCodebaseIndex) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto put = [&](const QString &rel) {
        const QString abs = dir.path() + QLatin1Char('/') + rel;
        QDir().mkpath(QFileInfo(abs).absolutePath());
        QFile f(abs);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("// gizmo\nint gizmo = 1;\n");
    };
    for (const char *rel : {"src/gizmo.cpp", "src/gizmo.hxx", "tests/gizmo.h",
                            "src/tests/gizmo_more.cpp", "src/test_gizmo.cpp"})
        put(QString::fromLatin1(rel));
    const auto r = FindSources::findSources(
        QStringLiteral("gizmo"), QDir(dir.path()).canonicalPath());
    QHash<QString, QString> role;
    for (const auto &h : r.files) role.insert(h.path, h.role);
    EXPECT_EQ(role.value(QStringLiteral("src/gizmo.cpp")), QStringLiteral("impl"));
    EXPECT_EQ(role.value(QStringLiteral("src/gizmo.hxx")), QStringLiteral("header"));
    EXPECT_EQ(role.value(QStringLiteral("tests/gizmo.h")), QStringLiteral("test"));
    EXPECT_EQ(role.value(QStringLiteral("src/tests/gizmo_more.cpp")),
              QStringLiteral("test"));
    EXPECT_EQ(role.value(QStringLiteral("src/test_gizmo.cpp")), QStringLiteral("test"))
        << "a test_ file name is a test, as codebase_index says";
}

// ANTS-7285 (F438, LD709) — a file under a declared test root is a test, in
// find_sources and codebase_index alike, whatever its name.
TEST(McpFindSources, Ants7285DeclaredTestRootIsATest) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = QDir(dir.path()).canonicalPath();
    for (const auto &[rel, body] : {std::pair<const char *, const char *>{
                                        "qa/gizmo_check.cpp", "int gizmo = 1;\n"},
                                    {"src/gizmo.cpp", "int gizmo = 2;\n"},
                                    {".ants/project.json", "{\"test_roots\": [\"qa\"]}\n"}}) {
        const QString abs = root + QLatin1Char('/') + QString::fromLatin1(rel);
        QDir().mkpath(QFileInfo(abs).absolutePath());
        QFile f(abs);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(body);
    }
    QHash<QString, QString> role;
    for (const auto &h : FindSources::findSources(QStringLiteral("gizmo"), root).files)
        role.insert(h.path, h.role);
    EXPECT_EQ(role.value(QStringLiteral("qa/gizmo_check.cpp")).toStdString(), "test");
    EXPECT_EQ(role.value(QStringLiteral("src/gizmo.cpp")).toStdString(), "impl");
}

// ANTS-7285 (LD705, F448) — a snake_case word is one token, so its PascalCase
// variant reaches ModelAutoSwitch.
TEST(McpFindSources, Ants7285SnakeCaseWordIsOneToken) {
    const QStringList toks = FindSources::tokenise(QStringLiteral("model_auto_switch cache"));
    EXPECT_EQ(toks, (QStringList{QStringLiteral("model_auto_switch"), QStringLiteral("cache")}));
}

// ANTS-7285 (LD706) — a token counts at most 50 body hits per file.
TEST(McpFindSources, Ants7285PerTokenCapIsFifty) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QDir().mkpath(dir.path() + QStringLiteral("/src"));
    QFile f(dir.path() + QStringLiteral("/src/many.cpp"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    for (int i = 0; i < 60; ++i) f.write("int widgetry = 0;\n");
    f.close();
    const auto r = FindSources::findSources(QStringLiteral("widgetry"),
                                            QDir(dir.path()).canonicalPath());
    ASSERT_EQ(r.files.size(), 1);
    EXPECT_TRUE(r.files.first().evidence.join(QLatin1Char(' ')).contains(QStringLiteral("× 50")))
        << r.files.first().evidence.join(QLatin1Char('|')).toStdString();
}

namespace {
void putSource(const QString &root, const QString &rel, const QByteArray &body) {
    QDir().mkpath(QFileInfo(root + QLatin1Char('/') + rel).absolutePath());
    QFile f(root + QLatin1Char('/') + rel);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(body);
}
}  // namespace

// INV-3 — equal scores are ordered by path.
TEST(McpFindSources, Inv3TiesOrderByPath) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    for (const char *name : {"src/c.cpp", "src/a.cpp", "src/b.cpp"})
        putSource(tmp.path(), QString::fromLatin1(name), "// zebrafinch\n");
    const auto r = FindSources::findSources(QStringLiteral("zebrafinch"), tmp.path());
    ASSERT_EQ(r.files.size(), 3);
    EXPECT_EQ(r.files[0].path, QStringLiteral("src/a.cpp"));
    EXPECT_EQ(r.files[1].path, QStringLiteral("src/b.cpp"));
    EXPECT_EQ(r.files[2].path, QStringLiteral("src/c.cpp"));
}

// INV-3 — default cap 20, hard cap 100, and truncated says when it cut.
TEST(McpFindSources, Inv3ResultCaps) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    for (int i = 0; i < 101; ++i)
        putSource(tmp.path(), QStringLiteral("src/f%1.cpp").arg(i), "// zebrafinch\n");
    const auto dflt = FindSources::findSources(QStringLiteral("zebrafinch"), tmp.path());
    EXPECT_EQ(dflt.files.size(), 20);
    EXPECT_TRUE(dflt.truncated);
    FindSources::Options o;
    o.maxResults = 500;
    const auto hard = FindSources::findSources(QStringLiteral("zebrafinch"), tmp.path(), o);
    EXPECT_EQ(hard.files.size(), 100);
    EXPECT_TRUE(hard.truncated);

    QTemporaryDir small;
    ASSERT_TRUE(small.isValid());
    putSource(small.path(), QStringLiteral("src/only.cpp"), "// zebrafinch\n");
    EXPECT_FALSE(FindSources::findSources(QStringLiteral("zebrafinch"), small.path()).truncated);
}

// INV-4 — a body hit past contentByteCap is not read.
TEST(McpFindSources, Inv4ContentByteCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    putSource(tmp.path(), QStringLiteral("src/late.cpp"),
              QByteArray(200, ' ') + "zebrafinch\n");
    EXPECT_EQ(FindSources::findSources(QStringLiteral("zebrafinch"), tmp.path()).files.size(), 1);
    FindSources::Options o;
    o.contentByteCap = 64;
    EXPECT_TRUE(FindSources::findSources(QStringLiteral("zebrafinch"), tmp.path(), o)
                    .files.isEmpty());
}

// INV-5 — a token scores once for the name, however many variants match.
TEST(McpFindSources, Inv5FilenameCountsATokenOnce) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    putSource(tmp.path(), QStringLiteral("src/zebra_finch_zebrafinch.cpp"), "\n");
    const auto r = FindSources::findSources(QStringLiteral("zebra_finch"), tmp.path());
    ASSERT_EQ(r.files.size(), 1);
    EXPECT_EQ(r.files[0].score, 50);
}
