// ANTS-1302 — feature-conformance test for focused_test.
// Behavioural coverage of the pure FocusedTest resolution lib +
// source-grep of the cmdFocusedTest / claudeintegration wiring.
// See spec.md and docs/specs/ANTS-1302-focused-test-mcp-run-only.md.

#include <gtest/gtest.h>

#include "claudeintegration.h"
#include "../../_support/srcgrep.h"

#include "focusedtest.h"
#include "remotecontrol.h"
#include "testrunners.h"
#include "testhistory.h"
#include "gitwrap.h"
#include <QStandardPaths>
#include <QDateTime>
#include <QRegularExpression>
#include "../../_support/peak_memory.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <string>
#include "../../_support/testfiles.h"

namespace FT = FocusedTest;

namespace {

void writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(body);
}


// A valid coverage map with one entry + an ignore for *.md.
FT::CoverageMap mapWith(QHash<QString, QStringList> entries,
                        QStringList def = {}, QStringList ign = {}) {
    FT::CoverageMap m;
    m.valid = true;
    m.schemaVersion = 1;
    m.entries = std::move(entries);
    m.defaultPatterns = std::move(def);
    m.ignoreGlobs = std::move(ign);
    return m;
}

}  // namespace

// INV-1 — empty changed set -> Full.
TEST(McpFocusedTest, ResolveFullOnEmpty) {
    const auto r = FT::resolve({}, mapWith({{"src/foo.cpp", {"Foo"}}}));
    EXPECT_EQ(r.selection, FT::Selection::Full);
}

// INV-2 — mapped file -> Map with the pattern union.
TEST(McpFocusedTest, ResolveMapMode) {
    const auto m = mapWith({{"src/foo.cpp", {"Foo", "Bar"}}});
    const auto r = FT::resolve({"src/foo.cpp"}, m);
    EXPECT_EQ(r.selection, FT::Selection::Map);
    ASSERT_EQ(r.patterns.size(), 2);
    EXPECT_EQ(r.patterns[0], "Foo");
    EXPECT_EQ(r.patterns[1], "Bar");
    ASSERT_EQ(r.mappedFiles.size(), 1);
    EXPECT_EQ(r.mappedFiles[0], "src/foo.cpp");
    EXPECT_TRUE(r.unmappedFiles.isEmpty());
}

// INV-3 — unmapped, non-ignored, no default -> Full.
TEST(McpFocusedTest, ResolveUnmappedForcesFull) {
    const auto m = mapWith({{"src/foo.cpp", {"Foo"}}});
    const auto r = FT::resolve({"src/bar.cpp"}, m);
    EXPECT_EQ(r.selection, FT::Selection::Full);
    ASSERT_EQ(r.unmappedFiles.size(), 1);
    EXPECT_EQ(r.unmappedFiles[0], "src/bar.cpp");
}

// INV-4 — ignored file skipped; mixed with mapped -> Map.
TEST(McpFocusedTest, ResolveIgnoreSkips) {
    const auto m = mapWith({{"src/foo.cpp", {"Foo"}}}, {}, {".md"});
    const auto r = FT::resolve({"src/foo.cpp", "CHANGELOG.md"}, m);
    EXPECT_EQ(r.selection, FT::Selection::Map);
    ASSERT_EQ(r.ignoredFiles.size(), 1);
    EXPECT_EQ(r.ignoredFiles[0], "CHANGELOG.md");
    ASSERT_EQ(r.patterns.size(), 1);
    EXPECT_EQ(r.patterns[0], "Foo");
}

// INV-5 — every changed file ignored -> Full.
TEST(McpFocusedTest, ResolveAllIgnoredFull) {
    const auto m = mapWith({{"src/foo.cpp", {"Foo"}}}, {}, {".md"});
    const auto r = FT::resolve({"README.md", "docs/x.md"}, m);
    EXPECT_EQ(r.selection, FT::Selection::Full);
    EXPECT_EQ(r.ignoredFiles.size(), 2);
    EXPECT_TRUE(r.patterns.isEmpty());
}

// INV-6 — unmapped file + non-empty default -> Map via default.
TEST(McpFocusedTest, ResolveDefaultPatterns) {
    const auto m = mapWith({{"src/foo.cpp", {"Foo"}}}, {"DefSuite"}, {});
    const auto r = FT::resolve({"src/baz.cpp"}, m);
    EXPECT_EQ(r.selection, FT::Selection::Map);
    ASSERT_EQ(r.patterns.size(), 1);
    EXPECT_EQ(r.patterns[0], "DefSuite");
    EXPECT_TRUE(r.unmappedFiles.isEmpty());
}

// INV-7 — loadCoverageMap error/valid classification.
TEST(McpFocusedTest, LoadCoverageMapClassification) {
    {  // absent
        QTemporaryDir td; ASSERT_TRUE(td.isValid());
        const auto m = FT::loadCoverageMap(td.path());
        EXPECT_FALSE(m.valid);
        EXPECT_EQ(m.error, "absent");
    }
    {  // bad_json
        QTemporaryDir td; ASSERT_TRUE(td.isValid());
        writeFile(td.path() + "/tests/coverage-map.json", "{ not json ");
        const auto m = FT::loadCoverageMap(td.path());
        EXPECT_FALSE(m.valid);
        EXPECT_EQ(m.error, "bad_json");
    }
    {  // bad_schema
        QTemporaryDir td; ASSERT_TRUE(td.isValid());
        writeFile(td.path() + "/tests/coverage-map.json",
                  "{\"schema_version\":2,\"map\":{}}");
        const auto m = FT::loadCoverageMap(td.path());
        EXPECT_FALSE(m.valid);
        EXPECT_EQ(m.error, "bad_schema");
    }
    {  // ANTS-4460 — a map value that is a STRING, not an array. toArray() on
       // one yields EMPTY, so the key used to be inserted carrying no
       // patterns: the file counted as MAPPED and contributed nothing to the
       // ctest -R regex, and the run selected no tests and reported success.
        QTemporaryDir td; ASSERT_TRUE(td.isValid());
        writeFile(td.path() + "/tests/coverage-map.json",
                  "{\"schema_version\":1,\"map\":{\"src/foo.cpp\":\"Foo\"}}");
        const auto m = FT::loadCoverageMap(td.path());
        EXPECT_FALSE(m.valid);
        EXPECT_EQ(m.error, "bad_schema");
    }
    {  // the same shape under `default`, which fed the identical empty list.
        QTemporaryDir td; ASSERT_TRUE(td.isValid());
        writeFile(td.path() + "/tests/coverage-map.json",
                  "{\"schema_version\":1,\"map\":{},\"default\":\"Foo\"}");
        const auto m = FT::loadCoverageMap(td.path());
        EXPECT_FALSE(m.valid);
        EXPECT_EQ(m.error, "bad_schema");
    }
    {  // an ABSENT `default` stays legitimate — the guard must not fire on it.
        QTemporaryDir td; ASSERT_TRUE(td.isValid());
        writeFile(td.path() + "/tests/coverage-map.json",
                  "{\"schema_version\":1,\"map\":{\"src/foo.cpp\":[\"Foo\"]}}");
        const auto m = FT::loadCoverageMap(td.path());
        EXPECT_TRUE(m.valid);
        EXPECT_TRUE(m.defaultPatterns.isEmpty());
    }
    {  // valid
        QTemporaryDir td; ASSERT_TRUE(td.isValid());
        writeFile(td.path() + "/tests/coverage-map.json",
                  "{\"schema_version\":1,"
                  "\"map\":{\"src/foo.cpp\":[\"Foo\"]},"
                  "\"ignore\":[\".md\"]}");
        const auto m = FT::loadCoverageMap(td.path());
        EXPECT_TRUE(m.valid);
        EXPECT_TRUE(m.error.isEmpty());
        ASSERT_TRUE(m.entries.contains("src/foo.cpp"));
        EXPECT_EQ(m.entries.value("src/foo.cpp"), QStringList{"Foo"});
        EXPECT_EQ(m.ignoreGlobs, QStringList{".md"});
    }
}

// INV-8 — heuristic mode for an invalid map.
TEST(McpFocusedTest, HeuristicMode) {
    FT::CoverageMap invalid;  // valid==false by default
    const auto r = FT::resolve({"src/widget.cpp"}, invalid);
    EXPECT_EQ(r.selection, FT::Selection::Heuristic);
    ASSERT_EQ(r.patterns.size(), 1);
    EXPECT_EQ(r.patterns[0], "widget");

    // Non-source changes alone -> no patterns -> Full.
    const auto r2 = FT::resolve({"notes.md"}, invalid);
    EXPECT_EQ(r2.selection, FT::Selection::Full);
    EXPECT_TRUE(r2.patterns.isEmpty());
    // ANTS-2119 M1 — an unmappable file in heuristic mode is unmappedFiles, not
    // ignoredFiles (heuristic mode consults no ignore globs).
    EXPECT_TRUE(r2.unmappedFiles.contains("notes.md"));
    EXPECT_FALSE(r2.ignoredFiles.contains("notes.md"));
}

// ANTS-2119 M1 — a mappable source file changed ALONGSIDE an unmappable
// non-source file (no basename stem: Makefile, .json, .bin, dotfile) must force
// the full suite, matching map mode's INV-4 conservatism. Previously the
// non-source file was mislabelled as ignoredFiles and the run went Heuristic on
// only the source file's tests — less conservative than map mode.
TEST(McpFocusedTest, Ants2119HeuristicUnmappableForcesFull) {
    FT::CoverageMap invalid;  // valid==false → heuristic mode
    const auto r = FT::resolve({"src/widget.cpp", "data/blob.bin"}, invalid);
    EXPECT_EQ(r.selection, FT::Selection::Full)
        << "an unmappable file must force Full in heuristic mode (err toward "
           "more tests)";
    EXPECT_TRUE(r.unmappedFiles.contains("data/blob.bin"));
    EXPECT_FALSE(r.ignoredFiles.contains("data/blob.bin"))
        << "heuristic mode has no ignore globs — an unmappable file is not "
           "'ignored'";
    // The source file was still recognised (it just doesn't get to run alone).
    EXPECT_TRUE(r.mappedFiles.contains("src/widget.cpp"));
}

// INV-9 — buildCtestRegex OR-joins / handles empty.
TEST(McpFocusedTest, BuildCtestRegex) {
    EXPECT_EQ(FT::buildCtestRegex({"a", "b", "c"}), "(a|b|c)");
    EXPECT_EQ(FT::buildCtestRegex({"Only"}), "(Only)");
    EXPECT_EQ(FT::buildCtestRegex({}), "");
}

// INV-13 — the shipped tests/coverage-map.json is a valid v1 map.
TEST(McpFocusedTest, ShippedCoverageMapValid) {
#ifdef ANTS_SOURCE_DIR
    const auto m = FT::loadCoverageMap(QStringLiteral(ANTS_SOURCE_DIR));
    EXPECT_TRUE(m.valid) << "shipped tests/coverage-map.json failed to "
                            "load: " << m.error.toStdString();
    EXPECT_EQ(m.schemaVersion, 1);
    EXPECT_TRUE(m.entries.contains("src/focusedtest.cpp"));
#else
    GTEST_SKIP() << "ANTS_SOURCE_DIR not defined";
#endif
}

// INV-10..12 — source-grep wiring contract.
TEST(McpFocusedTest, WiringContract) {
#if defined(SRC_REMOTECONTROL_H_PATH) && defined(ANTS_RC_SOURCES) && \
    defined(ANTS_MAINWINDOW_SOURCES) && defined(ANTS_CLAUDEINTEGRATION_SOURCES)
    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string mwCpp = ants_test::slurpMainWindow();
    const std::string ci    = ants_test::slurpClaudeIntegration();

    // INV-10
    EXPECT_TRUE(ants_test::contains(rcHdr, "cmdFocusedTest(const QJsonObject &req)"));
    EXPECT_TRUE(ants_test::contains(rcHdr, "m_focusedTestInFlight"));
    EXPECT_TRUE(ants_test::contains(rcCpp, "RemoteControl::cmdFocusedTest("));
    EXPECT_TRUE(ants_test::contains(rcCpp, "ANTS-1302"));
    EXPECT_TRUE(ants_test::contains(rcCpp, "focused_test_in_flight"));
    EXPECT_TRUE(ants_test::contains(rcCpp, "no_build_dir"));
    EXPECT_TRUE(ants_test::contains(rcCpp, "downgraded_to_full"));
    EXPECT_TRUE(ants_test::contains(rcCpp, "TestResCache::parseCtestOutput"));
    // ANTS-3449 — ctest runs in parallel (-j, capped) so a broad-change
    // full-suite downgrade finishes inside the MCP transport budget instead
    // of surfacing as a spurious -32000 timeout.
    EXPECT_TRUE(ants_test::contains(rcCpp, "ANTS-3449"));
    EXPECT_TRUE(ants_test::contains(rcCpp, "qBound(1, QThread::idealThreadCount(), 4)"));

    // INV-11
    EXPECT_TRUE(ants_test::contains(mwCpp, "registerToolProvider(\"focused_test\""));
    {
        // ANTS-3681 — the registration entry, bounded by the next one.
        const std::string entry = ants_test::regionBetween(
            mwCpp, "registerToolProvider(\"focused_test\"", "registerToolProvider(");
        EXPECT_FALSE(entry.empty());
        EXPECT_TRUE(ants_test::contains(entry, "CallerCwdContract::Required"));
    }

    // INV-12 — each table is asked for focused_test's own entry.
    const QString verb = QStringLiteral("focused_test");
    EXPECT_TRUE(ants_test::contains(ci, "t[\"name\"] = \"focused_test\""));
    EXPECT_TRUE(ants_test::contains(ci, "focused_test"));
    const std::string kind = ants_test::regionBetween(
        ants_test::slurpFunctionBody(ci, "QString kindForName("),
        "\"focused_test\"", ";");
    EXPECT_TRUE(ants_test::contains(kind, "\"test\""));       // kindForName bucket
    EXPECT_TRUE(ants_test::contains(ants_test::squashWhitespace(ci),
                    "{QStringLiteral(\"focused_test\"), {800, 4000}}"));  // kCosts
    EXPECT_EQ(ClaudeIntegration::callerCwdContractFor(verb),
              ClaudeIntegration::CallerCwdContract::Required);
    EXPECT_EQ(ClaudeIntegration::rateLimitClassFor(verb),
              ClaudeIntegration::RateLimitClass::Expensive);
    {
        const auto p = ci.find("t[\"name\"] = \"focused_test\"");
        const auto end = p == std::string::npos
            ? std::string::npos : ci.find("tools.append(t);", p);
        const std::string block = end == std::string::npos
            ? std::string() : ci.substr(p, end - p);
        EXPECT_TRUE(ants_test::contains(block, "selection_hint"));
        EXPECT_TRUE(ants_test::contains(block, "changed_files"));
        EXPECT_TRUE(ants_test::mcpRequiresArg(block, "caller_cwd"));
    }
#else
    GTEST_SKIP() << "source-path defines not provided";
#endif
}

// ANTS-5102 — a map pattern is validated for the regex dialect ctest -R
// actually uses (CMake's), not only as PCRE. `\d`, `{n}`, `(?:` and lazy
// quantifiers compile under PCRE but mean something else, or nothing, to
// CMake, so the run silently selected the wrong tests.
TEST(McpFocusedTest, Ants5102PatternsAreCheckedForCMakeRegex) {
    const auto load = [](const char *pattern) {
        QTemporaryDir td;
        writeFile(td.path() + "/tests/coverage-map.json",
                  QStringLiteral(R"({"schema_version":1,"map":{"src/foo.cpp":["%1"]}})")
                      .arg(QString::fromUtf8(pattern)).toUtf8());
        return FT::loadCoverageMap(td.path());
    };
    for (const char *bad : {R"(Foo\\d+)", R"(Foo{2})", R"((?:Foo))", R"(Foo.*?Bar)",
                            R"(\\bFoo)"}) {
        const auto m = load(bad);
        EXPECT_FALSE(m.valid) << bad << " was accepted";
        EXPECT_EQ(m.error, QStringLiteral("bad_pattern")) << bad;
    }
    for (const char *good : {R"(Foo.*Bar)", R"(^(Foo|Bar)\\.)", R"([A-Z]+Test)"}) {
        const auto m = load(good);
        EXPECT_TRUE(m.valid) << good << " was refused: " << m.error.toStdString();
    }
}

// ----- ANTS-5503 — runners other than ctest (INV-9..13 of
// docs/specs/ANTS-5503-multi-runner-tests.md).

namespace {

namespace TR = TestRunners;

TR::Command build(TR::Runner r, const QString &root, const QStringList &changed,
                  const FT::CoverageMap &map = {}) {
    return TR::buildCommand(r, root, changed, map);
}

QStringList sl(std::initializer_list<const char *> xs) {
    QStringList out;
    for (const char *x : xs) out << QString::fromLatin1(x);
    return out;
}

// Puts `dir` alone on PATH for the scope, so a stub stands in for a runner.
struct PathGuard {
    QByteArray saved = qgetenv("PATH");
    explicit PathGuard(const QString &dir) { qputenv("PATH", dir.toLocal8Bit()); }
    ~PathGuard() { qputenv("PATH", saved); }
};

void writeStub(const QString &dir, const char *program, const QByteArray &script) {
    const QString path = dir + QLatin1Char('/') + QString::fromLatin1(program);
    writeFile(path, "#!/bin/sh\n" + script);
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}

QJsonObject callFocused(const QString &root, QJsonObject req) {
    RemoteControl rc(nullptr);
    req[QStringLiteral("caller_cwd")] = root;
    return rc.cmdFocusedTest(req).object();
}

std::string dump(const QJsonObject &o) { return QJsonDocument(o).toJson().toStdString(); }

}  // namespace

// INV-9 — each runner's narrowed and full command, as § 2.4's table says.
TEST(McpFocusedTest, Ants5503Inv9CommandPerRunner) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    const QString root = td.path();
    writeFile(root + "/src/foo.py", "");
    writeFile(root + "/tests/test_foo.py", "");
    writeFile(root + "/Cargo.toml", "[package]\nname = \"top\"\n");
    writeFile(root + "/crates/bee/Cargo.toml", "[package]\nname = \"bee\"\n");

    TR::Command c = build(TR::Runner::Pytest, root, {"src/foo.py"});
    EXPECT_EQ(c.program, "python3");
    EXPECT_EQ(c.args, sl({"-m", "pytest", "-rfE", "-v", "./tests/test_foo.py"}));
    EXPECT_EQ(c.fullArgs, sl({"-m", "pytest", "-rfE", "-v"}));
    EXPECT_EQ(c.selection, "heuristic");
    EXPECT_EQ(c.selector, sl({"./tests/test_foo.py"}));
    c = build(TR::Runner::Pytest, root, {"tests/test_foo.py"});
    EXPECT_EQ(c.args, sl({"-m", "pytest", "-rfE", "-v", "./tests/test_foo.py"}));
    c = build(TR::Runner::Pytest, root, {"src/foo.py", "README.md"});
    EXPECT_EQ(c.selection, "full");
    EXPECT_EQ(c.args, c.fullArgs);
    EXPECT_TRUE(c.selector.isEmpty());

    c = build(TR::Runner::Jest, root, {"src/a.js"});
    EXPECT_EQ(c.program, "npx");
    EXPECT_EQ(c.args, sl({"--no-install", "jest", "--ci", "--verbose", "--findRelatedTests", "./src/a.js"}));
    EXPECT_EQ(c.fullArgs, sl({"--no-install", "jest", "--ci", "--verbose"}));
    EXPECT_EQ(c.selection, "related");

    c = build(TR::Runner::Vitest, root, {"src/a.js"});
    EXPECT_EQ(c.args, sl({"--no-install", "vitest", "related", "--run", "--reporter=verbose", "./src/a.js"}));
    EXPECT_EQ(c.fullArgs, sl({"--no-install", "vitest", "run", "--reporter=verbose"}));

    c = build(TR::Runner::Cargo, root, {"crates/bee/src/lib.rs", "src/main.rs"});
    EXPECT_EQ(c.program, "cargo");
    EXPECT_EQ(c.args, sl({"test", "--no-fail-fast", "-p", "bee", "-p", "top"}));
    EXPECT_EQ(c.fullArgs, sl({"test", "--no-fail-fast"}));
    EXPECT_EQ(c.selection, "related");

    c = build(TR::Runner::Go, root, {"pkg/a/a.go", "pkg/a/a_test.go", "cmd/b.go"});
    EXPECT_EQ(c.program, "go");
    EXPECT_EQ(c.args, sl({"test", "-v", "./pkg/a", "./cmd"}));
    EXPECT_EQ(c.fullArgs, sl({"test", "-v", "./..."}));
    c = build(TR::Runner::Go, root, {"pkg/a/a.go", "go.mod"});
    EXPECT_EQ(c.selection, "full");
    EXPECT_EQ(c.args, c.fullArgs);
}

// § 2.4 — a cargo file under no package, and a source with no pytest test,
// both run full.
TEST(McpFocusedTest, Ants5503UnplaceableChangeRunsFull) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    writeFile(td.path() + "/Cargo.toml", "[workspace]\nmembers = []\n");
    writeFile(td.path() + "/lonely.py", "");
    EXPECT_EQ(build(TR::Runner::Cargo, td.path(), {"x.rs"}).selection, "full");
    const TR::Command c = build(TR::Runner::Pytest, td.path(), {"lonely.py"});
    EXPECT_EQ(c.selection, "full");
    EXPECT_TRUE(c.unmappedFiles.contains("lonely.py"));
}

// ANTS-7284 (LD700) — the pytest walk skips build trees the way the test
// audit does (build, build-*, cmake-build-*), so a copied test there is
// never selected.
TEST(McpFocusedTest, Ants7284PytestWalkSkipsBuildTrees) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    const QString root = td.path();
    writeFile(root + "/src/foo.py", "");
    writeFile(root + "/tests/test_foo.py", "");
    writeFile(root + "/build-x/tests/test_foo.py", "");
    writeFile(root + "/cmake-build-debug/test_foo.py", "");
    const TR::Command c = build(TR::Runner::Pytest, root, {"src/foo.py"});
    EXPECT_EQ(c.selector, sl({"./tests/test_foo.py"})) << c.selector.join(" ").toStdString();
}

// INV-10 — a changed entry reaches the argument list only as ./<path> under
// the root; one outside the root is dropped into ignored_files.
TEST(McpFocusedTest, Ants5503Inv10EntriesAreRootRelativePaths) {
    QTemporaryDir td;
    ASSERT_TRUE(td.isValid());
    for (TR::Runner r : {TR::Runner::Jest, TR::Runner::Pytest}) {
        const TR::Command c =
            build(r, td.path(), {"--config=x.js", "../outside.py", "/etc/passwd"});
        EXPECT_FALSE(c.args.contains("--config=x.js")) << c.args.join(' ').toStdString();
        for (const QString &a : c.args)
            EXPECT_FALSE(a.contains("outside") || a.contains("passwd")) << a.toStdString();
        EXPECT_TRUE(c.ignoredFiles.contains("../outside.py"));
        EXPECT_TRUE(c.ignoredFiles.contains("/etc/passwd"));
    }
    const TR::Command j = build(TR::Runner::Jest, td.path(), {"--config=x.js", "../outside.py"});
    EXPECT_TRUE(j.args.contains("./--config=x.js"));
    // A valid map's ignore globs apply to every runner.
    const TR::Command m = build(TR::Runner::Jest, td.path(), {"README.md", "src/a.js"},
                                mapWith({}, {}, {".md"}));
    EXPECT_TRUE(m.ignoredFiles.contains("README.md"));
    EXPECT_EQ(m.selector, sl({"./src/a.js"}));
}

// INV-11 — a narrowed run reporting no test is re-run full, for jest too.
TEST(McpFocusedTest, Ants5503Inv11ZeroMatchNetEveryRunner) {
    QTemporaryDir td, bin;
    ASSERT_TRUE(td.isValid() && bin.isValid());
    writeFile(td.path() + "/package.json", R"({"devDependencies":{"jest":"^30"}})");
    writeStub(bin.path(), "npx",
              "case \"$*\" in *--findRelatedTests*)\n"
              "  echo 'No tests found, exiting with code 1'; exit 1;;\nesac\n"
              "echo 'Tests:       2 passed, 2 total'\necho 'Time:        0.1 s'\n");
    PathGuard pg(bin.path());
    QJsonObject req;
    req["changed_files"] = QJsonArray{"src/a.js"};
    const QJsonObject out = callFocused(td.path(), req);
    ASSERT_TRUE(out.value("ok").toBool()) << dump(out);
    EXPECT_EQ(out.value("runner").toString(), "jest");
    EXPECT_EQ(out.value("runner_evidence").toString(), "package.json");
    EXPECT_TRUE(out.value("downgraded_to_full").toBool()) << dump(out);
    EXPECT_EQ(out.value("selection").toString(), "full");
    EXPECT_EQ(out.value("passed").toInt(), 2);
    EXPECT_EQ(out.value("nothing_ran"), QJsonValue(false));
    EXPECT_TRUE(out.value("selector").toArray().isEmpty());
    EXPECT_FALSE(out.contains("ctest_filter"));
    EXPECT_FALSE(out.contains("build_dir"));
}

// ANTS-6795 — the runner's output is read as it arrives and only the last
// 2 MiB is kept, so 64 MiB of output never sits whole in memory, and the
// summary at its end is still parsed.
TEST(McpFocusedTest, Ants6795RunnerOutputMemoryIsBounded) {
    ANTS_TEST_SKIP_UNDER_ASAN();
    QTemporaryDir td, bin;
    ASSERT_TRUE(td.isValid() && bin.isValid());
    writeFile(td.path() + "/package.json", R"({"devDependencies":{"jest":"^30"}})");
    writeStub(bin.path(), "npx",
              "/usr/bin/head -c 67108864 /dev/zero | /usr/bin/tr '\\0' 'y'\necho\n"
              "echo 'Tests:       2 passed, 2 total'\necho 'Time:        0.1 s'\n");
    PathGuard pg(bin.path());
    QJsonObject req;
    req["changed_files"] = QJsonArray{"src/a.js"};
    callFocused(td.path(), req);   // warm first-call costs
    const int growth = ants_test::peakGrowthMiB([&] {
        return callFocused(td.path(), req).value("passed").toInt() == 2;
    });
    ASSERT_GE(growth, 0) << "fork failed";
    ASSERT_NE(growth, 251) << "the summary after 64 MiB of output was not parsed";
    // Measured 2026-11-16: 127 MiB before ANTS-6795, 13 MiB after.
    EXPECT_LT(growth, 32) << "64 MiB of runner output raised peak memory " << growth << " MiB";
}

// INV-12 — no marker refuses no_runner; a runner that will not start refuses
// runner_missing; one that crashes refuses runner_failed. ctest keeps its codes.
TEST(McpFocusedTest, Ants5503Inv12Refusals) {
    QTemporaryDir empty, bin;
    ASSERT_TRUE(empty.isValid() && bin.isValid());
    EXPECT_EQ(callFocused(empty.path(), {}).value("code").toString(), "no_runner");

    QJsonObject goReq;
    goReq["runner"] = "go";
    goReq["changed_files"] = QJsonArray{"a.go"};
    {
        PathGuard pg(bin.path());  // holds no go
        const QJsonObject out = callFocused(empty.path(), goReq);
        EXPECT_EQ(out.value("code").toString(), "runner_missing") << dump(out);
    }
    writeStub(bin.path(), "go", "kill -9 $$\n");
    {
        PathGuard pg(bin.path());
        const QJsonObject out = callFocused(empty.path(), goReq);
        EXPECT_EQ(out.value("code").toString(), "runner_failed") << dump(out);
    }
    QJsonObject bad;
    bad["runner"] = "mocha";
    EXPECT_EQ(callFocused(empty.path(), bad).value("code").toString(), "bad_args");

    writeFile(empty.path() + "/CMakeLists.txt", "project(x)\n");
    EXPECT_EQ(callFocused(empty.path(), {}).value("code").toString(), "no_build_dir");
}

// INV-13 — on a ctest project the envelope keeps ANTS-1302's fields and adds
// only runner, runner_evidence, selector and nothing_ran.
TEST(McpFocusedTest, Ants5503Inv13CtestEnvelopeKeys) {
    QTemporaryDir td, bin;
    ASSERT_TRUE(td.isValid() && bin.isValid());
    writeFile(td.path() + "/CMakeLists.txt", "project(x)\n");
    writeFile(td.path() + "/build/CMakeCache.txt", "");
    writeStub(bin.path(), "ctest",
              "echo '1/1 Test #1: foo.Bar ........   Passed    0.01 sec'\n"
              "echo '100% tests passed out of 1'\n");
    PathGuard pg(bin.path());
    QJsonObject req;
    req["changed_files"] = QJsonArray{"src/foo.cpp"};
    const QJsonObject out = callFocused(td.path(), req);
    ASSERT_TRUE(out.value("ok").toBool()) << dump(out);
    const QStringList keys = out.keys();
    const QSet<QString> got(keys.begin(), keys.end());
    const QSet<QString> want{
        // ANTS-1302 § 3.5, with the toJsonWire base it names.
        "ok", "passed", "failed", "skipped", "total", "failing_tests", "selection",
        "ctest_filter", "changed_files", "mapped_files", "unmapped_files",
        "ignored_files", "selection_reason", "duration_ms", "build_dir",
        "exit_code", "schema_version", "recorded_at_ms", "output_byte_size",
        "failing_tests_truncated",
        // ANTS-5503.
        "runner", "runner_evidence", "selector", "nothing_ran"};
    EXPECT_EQ(got, want) << dump(out);
    EXPECT_EQ(out.value("runner").toString(), "ctest");
    EXPECT_EQ(out.value("selector").toArray(), (QJsonArray{"-R", "(foo)"}));
}

// ANTS-5812 — a ctest crash refuses ctest_failed with the tail ctest printed,
// as ANTS-1302 § 3.4 step 7 says.
TEST(McpFocusedTest, Ants5812CtestFailedCarriesTail) {
    QTemporaryDir td, bin;
    ASSERT_TRUE(td.isValid() && bin.isValid());
    writeFile(td.path() + "/CMakeLists.txt", "project(x)\n");
    writeFile(td.path() + "/build/CMakeCache.txt", "");
    writeStub(bin.path(), "ctest", "echo 'last words before the crash'\nkill -9 $$\n");
    PathGuard pg(bin.path());
    const QJsonObject out = callFocused(td.path(), {});
    EXPECT_EQ(out.value("code").toString(), "ctest_failed") << dump(out);
    EXPECT_TRUE(out.value("output_tail").toString().contains("last words before the crash"))
        << dump(out);
}

// ANTS-6257 — ctest output nothing can parse refuses unrecognised_output with
// the tail, as the other runners' refusal does.
TEST(McpFocusedTest, Ants6257CtestUnrecognisedCarriesTail) {
    QTemporaryDir td, bin;
    ASSERT_TRUE(td.isValid() && bin.isValid());
    writeFile(td.path() + "/CMakeLists.txt", "project(x)\n");
    writeFile(td.path() + "/build/CMakeCache.txt", "");
    writeStub(bin.path(), "ctest", "echo 'no tests here, only this line'\n");
    PathGuard pg(bin.path());
    const QJsonObject out = callFocused(td.path(), {});
    EXPECT_EQ(out.value("code").toString(), "unrecognised_output") << dump(out);
    EXPECT_TRUE(out.value("output_tail").toString().contains("no tests here, only this line"))
        << dump(out);
}

// ANTS-7433 — the 0-match safety net (INV-11) and its reply fields are written
// once and shared by the ctest path and every other runner.
TEST(McpFocusedTest, Ants7433ZeroMatchNetWrittenOnce) {
    const std::string rcCpp = ants_test::slurpRemoteControl();
    EXPECT_EQ(ants_test::countOccurrences(rcCpp, "\"selection matched 0 tests\""), 1u);
    EXPECT_EQ(ants_test::countOccurrences(rcCpp, "runWithZeroMatchNet("), 3u)
        << "one definition and two callers";
    EXPECT_EQ(ants_test::countOccurrences(rcCpp, "noteDowngrade("), 3u)
        << "one definition and two callers";
}

// ANTS-5183
namespace {
struct LearnedProject {
    QTemporaryDir dir, bin;
    QString root = dir.path();
    QString path = root + "/.audit_cache/test-history.json";
    PathGuard guard{bin.path()};
    LearnedProject() {
        EXPECT_TRUE(dir.isValid() && bin.isValid());
        writeFile(root + "/build/CMakeCache.txt", "");
        writeStub(bin.path(), "ctest",
                  "echo \"$@\" > args\necho '1/1 Test #1: widget.Pass .... Passed 0.01 sec'\n");
    }
    QJsonObject history() const {
        return QJsonDocument::fromJson(ants_test::slurpBytes(path)).object();
    }
    void record(const QStringList &passes, const QStringList &fails, const QStringList &files,
                QChar code, const QString &runner = "ctest") {
        TestResCache::ParsedTests tests;
        tests.runner = runner;
        tests.passedNames = passes;
        tests.failed = fails.size();
        for (const auto &name : fails) TestResCache::appendFailure(tests, name, {});
        TestHistory::record(root, tests, QString(64, code), files);
    }
    QJsonObject run(const QStringList &files, bool only = false, const QString &runner = "ctest") {
        return callFocused(root, {{"runner", runner}, {"changed_files", QJsonArray::fromStringList(files)},
                                  {"learned_only", only}});
    }
};
}  // namespace

TEST(McpFocusedTest, LearnedTransitions) {
    LearnedProject p;
    p.record({"X", "flip"}, {}, {}, 'a');
    auto old = p.history();
    old.remove("links");
    writeFile(p.path, QJsonDocument(old).toJson());
    p.record({}, {"flip"}, {"item"}, 'a');
    p.record({}, {"X", "new"}, {"item"}, 'b');
    p.record({}, {"X"}, {"item"}, 'c');
    p.record({"X", "flip"}, {}, {}, 'd');
    p.record({}, {"X", "flip"}, {"item"}, 'e');
    p.record({}, {"X"}, {"item"}, 'f', "go");
    const auto out = p.run({"item"});
    const QJsonArray expected{QJsonObject{{"file", "item"}, {"tests", QJsonArray{
        QJsonObject{{"name", "X"}, {"times", 2}}}}}};
    EXPECT_EQ(out.value("learned").toArray(), expected) << dump(out);
    EXPECT_EQ(out.value("selection").toString(), "full") << dump(out);
    EXPECT_FALSE(ants_test::slurpBytes(p.root + "/args").contains("-R"));
}

TEST(McpFocusedTest, LearnedNoiseLimits) {
    LearnedProject p;
    QStringList names, files;
    for (int i = 0; i < 51; ++i) names << QString::number(i);
    for (int i = 0; i < 41; ++i) files << "item" + QString::number(i);
    p.record(names, {}, {}, 'a');
    p.record({}, names, {"wide"}, 'b');
    p.record(names, {}, {}, 'c');
    p.record({}, {"0"}, files, 'd');
    p.record(names, {}, {}, 'e');
    p.record({}, names.mid(0, 50), files.mid(1), 'f');
    const auto out = p.run({"wide", "item0", "item1"});
    const auto learned = out.value("learned").toArray();
    ASSERT_EQ(learned.size(), 1) << dump(out);
    EXPECT_EQ(learned.at(0).toObject().value("file").toString(), "item1") << dump(out);
}

TEST(McpFocusedTest, LearnedRetention) {
    LearnedProject p;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    auto link = [](qint64 ms) { return QJsonObject{{"times", 1}, {"last_ms", ms}}; };
    QJsonObject links, tests;
    for (int i = 0; i < 500; ++i)
        links[QString::number(i)] = QJsonObject{{"ctest:X", link(now - 1000 + i)}};
    for (int i = 0; i < 20; ++i) tests["ctest:T" + QString::number(i)] = link(now - 100 + i);
    tests["ctest:expired"] = link(now - 181LL * 86400000);
    links["1"] = tests;
    p.record({"new"}, {}, {}, 'a');
    auto doc = p.history();
    doc["links"] = links;
    writeFile(p.path, QJsonDocument(doc).toJson());
    p.record({}, {"new"}, {"1", "extra"}, 'b');
    links = p.history().value("links").toObject();
    EXPECT_EQ(links.size(), 500);
    EXPECT_FALSE(links.contains("0"));
    tests = links.value("1").toObject();
    EXPECT_EQ(tests.size(), 20);
    EXPECT_FALSE(tests.contains("ctest:T0"));
    EXPECT_TRUE(tests.contains("ctest:new"));
    QStringList files;
    for (int i = 1; i <= 12; ++i) files << QString::number(i);
    const auto out = p.run(files, true);
    const auto learned = out.value("learned").toArray();
    ASSERT_EQ(learned.size(), 10) << dump(out);
    EXPECT_EQ(learned.at(0).toObject().value("tests").toArray().size(), 5) << dump(out);
    EXPECT_TRUE(out.value("ctest_filter").toString().contains("^T1$")) << dump(out);
}

TEST(McpFocusedTest, LearnedExpiry) {
    LearnedProject p;
    p.record({"old", "recent"}, {}, {}, 'a');
    auto doc = p.history();
    QJsonObject tests;
    for (int days : {179, 181})
        tests["ctest:T" + QString::number(days)] = QJsonObject{
            {"last_ms", QDateTime::currentMSecsSinceEpoch() - days * 86400000LL}, {"times", 1}};
    doc["links"] = QJsonObject{{"item", tests}};
    writeFile(p.path, QJsonDocument(doc).toJson());
    const auto out = p.run({"item"}, true);
    EXPECT_EQ(out.value("ctest_filter").toString(), "(^T179$)") << dump(out);
    EXPECT_FALSE(ants_test::slurpBytes(p.path).contains("T181"));
}

TEST(McpFocusedTest, LearnedFilters) {
    LearnedProject p;
    const QStringList names{"Suite/Case.Param/0", "a++b"};
    p.record(names, {}, {}, 'a');
    p.record({}, names, {"widget.cpp", "data"}, 'b');
    auto out = p.run({"widget.cpp"});
    const QRegularExpression joined(out.value("ctest_filter").toString());
    for (const auto &name : names) EXPECT_TRUE(joined.match(name).hasMatch()) << dump(out);
    EXPECT_TRUE(joined.match("widget.Pass").hasMatch()) << dump(out);
    EXPECT_TRUE(out.value("selection_reason").toString().contains("learned")) << dump(out);
    out = p.run({"widget.cpp", "data"}, true);
    const auto filter = out.value("ctest_filter").toString();
    ASSERT_TRUE(!filter.isEmpty()) << dump(out);
    EXPECT_TRUE(ants_test::slurpBytes(p.root + "/args").contains("-R " + filter.toUtf8())) << dump(out);
    const QRegularExpression exact(filter);
    for (const auto &name : names) EXPECT_TRUE(exact.match(name).hasMatch()) << dump(out);
    for (const auto *miss : {"Suite/CaseXParam/0", "aaab", "xa++b", "a++bx", "widget.Pass"})
        EXPECT_FALSE(exact.match(miss).hasMatch()) << miss << dump(out);
}

TEST(McpFocusedTest, LearnedMap) {
    LearnedProject p;
    for (const auto *name : {"explicit", "ignored", "other"}) {
        p.record({name}, {}, {}, 'a');
        p.record({}, {name}, {name}, 'b');
    }
    writeFile(p.root + "/tests/coverage-map.json",
              R"({"schema_version":1,"map":{"explicit":["base"]},"ignore":["ignored"],"default":["fallback"]})");
    writeStub(p.bin.path(), "ctest", "echo '1/1 Test #1: base .... Passed 0.01 sec'\n");
    const auto out = p.run({"explicit", "ignored", "other"});
    EXPECT_EQ(out.value("ctest_filter").toString(), "(base|fallback|^other$)") << dump(out);
    EXPECT_EQ(out.value("learned").toArray().size(), 1) << dump(out);
}

TEST(McpFocusedTest, LearnedSafetyNet) {
    LearnedProject p;
    p.record({"X"}, {}, {}, 'a');
    p.record({}, {"X"}, {"missing.cpp"}, 'b');
    writeStub(p.bin.path(), "ctest", "case \"$*\" in *-R*) echo '1/1 Test #1: X .... Passed 0.01 sec';;"
                                    " *) echo '100% tests passed out of 4';; esac\n");
    const auto out = p.run({"missing.cpp"});
    EXPECT_TRUE(out.value("downgraded_to_full").toBool()) << dump(out);
    EXPECT_EQ(out.value("total").toInt(), 4) << dump(out);
    const auto only = p.run({"missing.cpp"}, true);
    EXPECT_EQ(only.value("ctest_filter").toString(), "(^X$)") << dump(only);
}

TEST(McpFocusedTest, LearnedRefusal) {
    LearnedProject p;
    const auto out = p.run({"data"}, true);
    EXPECT_EQ(out.value("code").toString(), "no_tests_found") << dump(out);
    EXPECT_FALSE(out.value("error").toString().isEmpty()) << dump(out);
    EXPECT_FALSE(QFile::exists(p.root + "/args"));
}

TEST(McpFocusedTest, LearnedOtherRunners) {
    LearnedProject p;
    writeFile(p.root + "/test_b.py", "");
    writeStub(p.bin.path(), "python3", "echo \"$@\" > args\necho 'test_a.py::test_y PASSED'\necho '2 passed in 0.01s'\n");
    p.record({"test_b.py::test_x"}, {}, {}, 'a', "pytest");
    p.record({}, {"test_b.py::test_x"}, {"test_a.py", "data"}, 'b', "pytest");
    const auto out = p.run({"test_a.py"}, false, "pytest");
    EXPECT_TRUE(ants_test::slurpBytes(p.root + "/args").contains("./test_a.py ./test_b.py::test_x")) << dump(out);
    const auto only = p.run({"data"}, true, "pytest");
    EXPECT_EQ(only.value("selector").toArray(), QJsonArray{"./test_b.py::test_x"}) << dump(only);
    EXPECT_EQ(p.run({"data"}, true, "go").value("code").toString(), "no_tests_found");
    writeStub(p.bin.path(), "go", "echo \"$@\" > args\necho '=== RUN   TestGo'\necho '--- PASS: TestGo (0.01s)'\n");
    p.record({"TestGo"}, {}, {}, 'a', "go");
    p.record({}, {"TestGo"}, {"data"}, 'b', "go");
    const auto go = p.run({"data"}, true, "go");
    EXPECT_TRUE(ants_test::slurpBytes(p.root + "/args").contains("-run ^TestGo$")) << dump(go);
}

TEST(McpFocusedTest, LearnedFailureCount) {
    LearnedProject p;
    QStringList passes;
    QString output;
    for (int i = 1; i <= 51; ++i) {
        const auto name = "Test" + QString::number(i);
        if (i == 51) passes << name;
        output += QString("%1/51 Test #%1: %2 .... ***Failed 0.01 sec\n").arg(i).arg(name);
    }
    p.record(passes, {}, {}, 'a');
    TestHistory::record(p.root, TestResCache::parseCtestOutput(output), QString(64, 'b'), {"data"});
    const auto out = p.run({"data"}, true);
    EXPECT_EQ(out.value("ctest_filter").toString(), "(^Test51$)") << dump(out);
}

TEST(McpFocusedTest, LearnedFingerprint) {
    LearnedProject p;
    writeFile(p.root + "/extra", "untracked");
    writeFile(p.root + "/build/.ninja_log", "log");
    writeStub(p.bin.path(), "git", R"sh(case "$1" in
config) exit 1;;
rev-parse) printf '\nhead\n';;
diff) case "$*" in *--numstat*) printf '1\t0\ttracked\0\0';; esac
      printf 'diff --git a/tracked b/tracked\n';;
ls-files) printf 'extra\0';;
esac
)sh");
    p.record({"X"}, {}, {}, 'a');
    writeStub(p.bin.path(), "ctest", "echo '1/1 Test #1: X .... ***Failed 0.01 sec'\n");
    const auto out = p.run({"requested"});
    EXPECT_TRUE(out.value("ok").toBool()) << dump(out);
    const auto files = p.history().value("links").toObject().keys();
    EXPECT_EQ(files, (QStringList{"extra", "tracked"})) << dump(p.history());
}

TEST(McpFocusedTest, LearnedUnknownCode) {
    LearnedProject p;
    TestResCache::ParsedTests pass;
    pass.notePass("X");
    TestHistory::record(p.root, pass, {});
    p.record({}, {"X"}, {"unknown"}, 'b');
    p.record({"Y"}, {}, {}, 'c');
    p.record({}, {"Y"}, {"known"}, 'd');
    const auto out = p.run({"unknown", "known"}, true);
    EXPECT_EQ(out.value("ctest_filter").toString(), "(^Y$)") << dump(out);
}

TEST(McpFocusedTest, LearnedRecordedRun) {
    LearnedProject p;
    writeStub(p.bin.path(), "git", R"sh(case "$1" in
config) exit 1;;
rev-parse) printf '\nhead\n';;
diff) printf '1\t0\ttracked\0\0diff --git a/tracked b/tracked\n';;
esac
)sh");
    p.record({"TestX"}, {}, {}, 'a', "go");
    RemoteControl rc(nullptr);
    const auto out = rc.cmdTestResults({{"caller_cwd", p.root}, {"op", "record"}, {"runner", "go"},
        {"finished_at_ms", QDateTime::currentMSecsSinceEpoch()}, {"exit_code", 1},
        {"output", "=== RUN   TestX\n--- FAIL: TestX (0.01s)"}}).object();
    ASSERT_TRUE(out.value("ok").toBool()) << dump(out);
    EXPECT_TRUE(p.history().value("links").toObject().value("tracked").toObject().contains("go:TestX"))
        << dump(p.history());
}

TEST(McpFocusedTest, LearnedMapNet) {
    LearnedProject p;
    p.record({"widget.Pass"}, {}, {}, 'a');
    p.record({}, {"widget.Pass"}, {"data"}, 'b');
    writeFile(p.root + "/tests/coverage-map.json",
              R"({"schema_version":1,"map":{"explicit":["base"]},"default":["fallback"]})");
    const auto out = p.run({"data", "explicit"});
    EXPECT_TRUE(out.value("downgraded_to_full").toBool()) << dump(out);
}

TEST(McpFocusedTest, LearnedPytestNet) {
    LearnedProject p;
    writeFile(p.root + "/test_b.py", "");
    p.record({"test_b.py::test_x"}, {}, {}, 'a', "pytest");
    p.record({}, {"test_b.py::test_x"}, {"test_a.py"}, 'b', "pytest");
    writeStub(p.bin.path(), "python3", "echo 'test_b.py::test_x PASSED'\necho '1 passed in 0.01s'\n");
    const auto out = p.run({"test_a.py"}, false, "pytest");
    EXPECT_TRUE(out.value("downgraded_to_full").toBool()) << dump(out);
}

TEST(McpFocusedTest, LearnedPytestRetry) {
    LearnedProject p;
    writeFile(p.root + "/test_b.py", "");
    const QStringList ids{"test_b.py::gone", "removed.py::gone"};
    p.record(ids, {}, {}, 'a', "pytest");
    p.record({}, ids, {"test_a.py"}, 'b', "pytest");
    writeStub(p.bin.path(), "python3", R"sh(echo "$@" >> args
case "$*" in *gone*) exit 4;; esac
echo 'test_a.py::test_y PASSED'
echo '1 passed in 0.01s'
)sh");
    const auto out = p.run({"test_a.py"}, false, "pytest");
    EXPECT_EQ(out.value("selector").toArray(), QJsonArray{"./test_a.py"}) << dump(out);
    EXPECT_EQ(ants_test::slurpBytes(p.root + "/args"),
              "-m pytest -rfE -v ./test_a.py ./test_b.py::gone\n-m pytest -rfE -v ./test_a.py\n");
}

TEST(McpFocusedTest, LearnedNames) {
    for (const auto &runner : QStringList{"cargo", "jest", "vitest"}) {
        LearnedProject p;
        const bool cargo = runner == "cargo", jest = runner == "jest";
        const QString name = cargo ? "math::add" : jest ? "a.test.js › add" : "a.test.js > math > add";
        p.record({name}, {}, {}, 'a', runner);
        p.record({}, {name}, {"data"}, 'b', runner);
        const QByteArray summary = cargo ? "test result: ok. 1 passed; 0 failed; 0 ignored;"
            : jest ? "Tests: 1 passed, 1 total" : " Tests  1 passed (1)";
        writeStub(p.bin.path(), cargo ? "cargo" : "npx",
                  "printf '%s\\n' \"$@\" > args\necho '" + summary + "'\n");
        const auto out = p.run({"data"}, true, runner);
        EXPECT_TRUE(out.value("ok").toBool()) << dump(out);
        const QByteArray expected = cargo ? "test\n--no-fail-fast\n--\n--exact\n--\nmath::add\n"
            : jest ? "--no-install\njest\n--ci\n--verbose\n-t\n^add$\n"
                   : "--no-install\nvitest\nrun\n--reporter=verbose\n-t\n^math\\ add$\n";
        EXPECT_EQ(ants_test::slurpBytes(p.root + "/args"), expected) << runner.toStdString();
    }
}

TEST(McpFocusedTest, LearnedSkipped) {
    LearnedProject p;
    p.record({"suite › name"}, {}, {}, 'a', "jest");
    p.record({}, {"suite › name"}, {"data"}, 'b', "jest");
    writeStub(p.bin.path(), "npx", "echo 'Tests: 1 skipped, 1 total'\n");
    const auto out = p.run({"data"}, true, "jest");
    EXPECT_EQ(out.value("code").toString(), "no_tests_found") << dump(out);
}

TEST(McpFocusedTest, LearnedMissing) {
    LearnedProject p;
    p.record({"X"}, {}, {}, 'a');
    p.record({}, {"X"}, {"item"}, 'b');
    QStringList files{"item", "CMakeLists.txt"};
    for (int i = 0; i < 12; ++i) files << QString::number(i);
    const auto out = p.run(files, true);
    EXPECT_TRUE(out.value("selection_reason").toString().contains("build-system")) << dump(out);
    EXPECT_EQ(out.value("learned_missing").toArray(), QJsonArray::fromStringList(files.mid(1, 10))) << dump(out);
    EXPECT_FALSE(p.run({"item"}, true).contains("learned_missing"));
}

TEST(McpFocusedTest, LearnedUnlearn) {
    LearnedProject p;
    p.record({"flip", "gone", "widget.Pass"}, {}, {}, 'a');
    p.record({}, {"flip", "gone", "widget.Pass"}, {"data"}, 'b');
    p.record({"flip"}, {}, {}, 'b');
    EXPECT_EQ(TestHistory::links(p.root).value("data").toObject().size(), 2);
    p.run({"widget.cpp"});
    EXPECT_EQ(TestHistory::links(p.root).value("data").toObject().size(), 2);
    p.run({"data"});
    EXPECT_EQ(TestHistory::links(p.root).value("data").toObject().keys(), QStringList{"ctest:widget.Pass"});
}

TEST(McpFocusedTest, LearnedCap) {
    LearnedProject p;
    p.record({}, {}, {}, 'a');
    auto doc = p.history();
    QJsonObject links;
    QStringList files;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (int i = 0; i <= 200; ++i) {
        files << QString::number(i);
        links[files.last()] = QJsonObject{{"ctest:X" + files.last(),
            QJsonObject{{"times", 1}, {"last_ms", now - 200 + i}}}};
    }
    doc["links"] = links;
    writeFile(p.path, QJsonDocument(doc).toJson());
    const auto out = p.run(files, true);
    const auto filter = out.value("ctest_filter").toString();
    EXPECT_EQ(filter.count('^'), 200);
    EXPECT_TRUE(filter.startsWith("(^X200$|"));
    EXPECT_FALSE(filter.contains("^X0$"));
    EXPECT_TRUE(out.value("selection_reason").toString().contains("200"));
}

TEST(McpFocusedTest, LearnedSize) {
    LearnedProject p;
    QStringList files;
    for (int i = 0; i < 40; ++i) files << QString::number(i);
    const QString large(110000, 'x');
    p.record({large}, {}, {}, 'a');
    auto doc = p.history();
    const QJsonObject old{{"times", 1}, {"last_ms", QDateTime::currentMSecsSinceEpoch() - 86400000}};
    doc["links"] = QJsonObject{{"old", QJsonObject{{"ctest:old", old}}}};
    writeFile(p.path, QJsonDocument(doc).toJson());
    p.record({}, {large}, files, 'b');
    EXPECT_TRUE(QFileInfo(p.path).size() <= 4 * 1024 * 1024);
    const auto kept = TestHistory::links(p.root);
    EXPECT_TRUE(!kept.isEmpty());
    EXPECT_FALSE(kept.contains("old"));
    EXPECT_EQ(p.history().value("runs").toArray().last().toObject().value("code").toString(), QString(64, 'b'));
}

TEST(McpFocusedTest, LearnedGit) {
    if (QStandardPaths::findExecutable("git").isEmpty()) GTEST_SKIP() << "git unavailable";
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto root = dir.path();
    auto git = [&](const QStringList &args) {
        const auto result = GitWrap::run(root, args);
        EXPECT_EQ(result.exitCode, 0) << args.join(' ').toStdString();
    };
    git({"init", "-q"});
    writeFile(dir.filePath("old.txt"), "rename\n");
    writeFile(dir.filePath("delete.txt"), "delete\n");
    writeFile(dir.filePath("with space.txt"), "one\n");
    writeFile(dir.filePath("bin"), QByteArray("a\0b", 3));
    git({"add", "."});
    git({"-c", "user.name=test", "-c", "user.email=test@example.invalid",
         "commit", "--no-gpg-sign", "-qm", "base"});
    git({"mv", "old.txt", "new.txt"});
    git({"rm", "delete.txt"});
    writeFile(dir.filePath("with space.txt"), "two\n");
    writeFile(dir.filePath("bin"), QByteArray("a\0c", 3));
    writeFile(dir.filePath("extra.txt"), "new\n");
    QStringList paths;
    const auto code = TestHistory::fingerprint(root, 0, {}, &paths);
    ASSERT_TRUE(!code.isEmpty());
    EXPECT_EQ(code, TestHistory::fingerprint(root));
    TestResCache::ParsedTests pass, fail;
    pass.notePass("X");
    TestResCache::appendFailure(fail, "X", {});
    TestHistory::record(root, pass, QString(64, 'a'));
    TestHistory::record(root, fail, code, paths);
    const QStringList expected{"bin", "delete.txt", "extra.txt", "new.txt", "with space.txt"};
    paths.sort();
    EXPECT_EQ(paths, expected);
    EXPECT_EQ(TestHistory::links(root).keys(), expected);
}
