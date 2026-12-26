// Feature-conformance test for the codebase_index MCP tool (ANTS-1637).
// Behavioural invariants drive the pure CodebaseIndex helper; wiring
// invariants source-scrape the registration sites. See spec.md +
// docs/specs/ANTS-1637-codebase-index-mcp-tool-pre.md.

#include "../../_support/expect.h"
#include "claudeintegration.h"
#include "codebaseindex.h"
#include "mcpprojection.h"

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include "../../_support/testfiles.h"

#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

using namespace CodebaseIndex;

std::string srcPath(const char *rel) {
    return std::string(ANTS_SOURCE_DIR) + "/" + rel;
}

void writeFile(const QString &path, const QString &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(content.toUtf8());
    f.close();
}

// A minimal C++ fixture with a known class + qualified method (FileOutline
// emits "class" Foo and "func" Foo::bar).
QString cppWith(const QString &cls, const QString &method) {
    return QStringLiteral("class %1 {\npublic:\n    void %2();\n};\n"
                          "void %1::%2() {\n    return;\n}\n")
        .arg(cls, method);
}

QueryParams summaryQ() { return QueryParams{}; }

}  // namespace

// INV-1 — cold build shape + no-source root.
TEST(CodebaseIndex, BuildShapeAndEmptyRoot) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/alpha.cpp", cppWith("Alpha", "run"));
    Index idx = build(dir.path(), 1000);
    ASSERT_EQ(idx.files.size(), 1);
    EXPECT_EQ(idx.files[0].path, QStringLiteral("src/alpha.cpp"));
    EXPECT_EQ(idx.files[0].language, QStringLiteral("cpp"));
    EXPECT_EQ(idx.files[0].role, QStringLiteral("impl"));
    bool sawMethod = false;
    for (const Symbol &s : idx.files[0].symbols)
        if (s.name == QStringLiteral("Alpha::run")) sawMethod = true;
    EXPECT_TRUE(sawMethod);

    QTemporaryDir empty;
    Index e = build(empty.path(), 1000);
    EXPECT_EQ(e.files.size(), 0);
    QJsonObject env = query(e, summaryQ(), 0, QStringLiteral("/c"));
    EXPECT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("file_count").toInt(), 0);
}

// ANTS-4419 — an empty index says WHY it is empty, and the three reasons are
// distinguishable. ANTS-2148 added the `empty` boolean and stopped there, so a
// caller could not tell "this project was never registered" from "there is no
// code here" and reasonably concluded the latter — reported by a Charls_Site
// session that fell back to grep on a real tree.
//
// All three branches are asserted because the ORDER is the load-bearing part.
// ProjectSettings::detect() does not walk when .ants/project.json is present,
// so totalSourceCount is 0 there by construction; a gate testing the count
// before `present` would label a registered project no_indexable_source. That
// is the same class of mistake as the missing-.git diagnosis this item exists
// to correct, which is why it gets its own case rather than a comment.
TEST(CodebaseIndex, Ants4419EmptyReasonNamesTheCondition) {
    // (a) source exists, but not under src/ or tests/, and nothing declares
    // where it lives — the reported case.
    {
        QTemporaryDir dir;
        writeFile(dir.path() + "/site/app.js", QStringLiteral("function f() {}\n"));
        const QString cache = dir.path() + "/cache.json";
        const QJsonObject env = serve(dir.path(), 1000, summaryQ(), Options{}, cache);
        EXPECT_EQ(env.value("file_count").toInt(), 0);
        ASSERT_TRUE(env.value("empty").toBool());
        EXPECT_EQ(env.value("empty_reason").toString(),
                  QStringLiteral("project_not_registered"))
            << "source outside src//tests/ with no .ants/project.json must say "
               "the project is unregistered, not that the tree is empty";
        EXPECT_FALSE(env.value("empty_hint").toString().isEmpty())
            << "the hint is the whole point — it names the one-step remedy";
        EXPECT_FALSE(env.value("empty_detail").toString().isEmpty())
            << "detect()'s measured counts must ride along";
    }
    // (b) genuinely nothing indexable anywhere.
    {
        QTemporaryDir dir;
        writeFile(dir.path() + "/notes.txt", QStringLiteral("prose\n"));
        const QString cache = dir.path() + "/cache.json";
        const QJsonObject env = serve(dir.path(), 1000, summaryQ(), Options{}, cache);
        ASSERT_TRUE(env.value("empty").toBool());
        EXPECT_EQ(env.value("empty_reason").toString(),
                  QStringLiteral("no_indexable_source"))
            << "a tree with no indexable suffix anywhere is accurately empty";
    }
    // (c) registered, but the declared roots hold no source. This is the case
    // detect()'s no-walk short-circuit would misreport if the count were
    // tested first.
    {
        QTemporaryDir dir;
        writeFile(dir.path() + "/declared/keep.txt", QStringLiteral("x\n"));
        writeFile(dir.path() + "/.ants/project.json",
                  QStringLiteral("{\"source_roots\":[\"declared\"]}\n"));
        const QString cache = dir.path() + "/cache.json";
        const QJsonObject env = serve(dir.path(), 1000, summaryQ(), Options{}, cache);
        ASSERT_TRUE(env.value("empty").toBool());
        EXPECT_EQ(env.value("empty_reason").toString(),
                  QStringLiteral("declared_roots_hold_no_source"))
            << "a present settings file must be reported as such; detect() "
               "skips the walk here, so a count-first gate reads 0 and says "
               "no_indexable_source";
    }
}

// ANTS-4419 — a NON-empty index gains no new fields, so the response shape is
// byte-identical for every project that was already working. The diagnostic is
// gated on query()'s own `empty` flag, which is set only on the summary path.
TEST(CodebaseIndex, Ants4419NonEmptyIndexIsUnannotated) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/alpha.cpp", cppWith("Alpha", "run"));
    const QString cache = dir.path() + "/cache.json";
    const QJsonObject env = serve(dir.path(), 1000, summaryQ(), Options{}, cache);
    ASSERT_GT(env.value("file_count").toInt(), 0);
    EXPECT_FALSE(env.value("empty").toBool());
    EXPECT_FALSE(env.contains("empty_reason"));
    EXPECT_FALSE(env.contains("empty_hint"));
    EXPECT_FALSE(env.contains("empty_detail"));
}

// INV-2 — refresh: changed re-outlined, removed pruned (files + laneToFiles),
// added gets its lane; refreshedOut == changed+added.
TEST(CodebaseIndex, RefreshDeltaAddedRemoved) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/keep.cpp", cppWith("Keep", "go"));
    writeFile(dir.path() + "/src/gone.cpp", cppWith("Gone", "go"));
    writeFile(dir.path() + "/src/thingengine.cpp", cppWith("ThingEngine", "tick"));
    Index prev = build(dir.path(), 1000);
    ASSERT_EQ(prev.files.size(), 3);
    ASSERT_TRUE(prev.laneToFiles.contains(QStringLiteral("thingengine")));

    // Mutate: change keep.cpp (new mtime via rewrite), delete gone.cpp, add
    // a new lane-family file.
    writeFile(dir.path() + "/src/keep.cpp", cppWith("Keep", "go2"));
    // A cached mtime no real file has, so keep.cpp reads as changed.
    for (FileEntry &fe : prev.files)
        if (fe.path == QStringLiteral("src/keep.cpp")) fe.mtimeMs = 1;
    QFile::remove(dir.path() + "/src/gone.cpp");
    writeFile(dir.path() + "/src/otherwidget.cpp", cppWith("OtherWidget", "paint"));

    int refreshed = -1;
    // Use a bumped now so generated_at advances; staleFiles compares mtimes.
    Index cur = refresh(prev, dir.path(), 2000, mapSourceMtimeMs(dir.path()),
                        Options{}, &refreshed);
    // gone removed, otherwidget added, keep maybe changed → file set is keep,
    // otherwidget, thingengine.
    QStringList paths;
    for (const FileEntry &fe : cur.files) paths << fe.path;
    EXPECT_TRUE(paths.contains(QStringLiteral("src/keep.cpp")));
    EXPECT_TRUE(paths.contains(QStringLiteral("src/otherwidget.cpp")));
    EXPECT_FALSE(paths.contains(QStringLiteral("src/gone.cpp")));
    // Removed file's lane (gone has no family lane → "" → not in laneToFiles);
    // assert the added family lane is present and the removed file's path is in
    // no lane list.
    EXPECT_TRUE(cur.laneToFiles.contains(QStringLiteral("otherwidget")));
    for (auto it = cur.laneToFiles.cbegin(); it != cur.laneToFiles.cend(); ++it)
        EXPECT_FALSE(it.value().contains(QStringLiteral("src/gone.cpp")));
    EXPECT_EQ(refreshed, 2);  // the added file and the changed one
    bool sawNewMethod = false;
    for (const FileEntry &fe : cur.files)
        for (const Symbol &s : fe.symbols)
            if (s.name == QStringLiteral("Keep::go2")) sawNewMethod = true;
    EXPECT_TRUE(sawNewMethod) << "the changed file was not re-outlined";
}

// INV-3 — map-source change re-derives laneToFiles with refreshedOut==0.
TEST(CodebaseIndex, MapSourceChangeRemapsLanesNoReoutline) {
    QTemporaryDir dir;
    // A plain file with no family suffix: lane only via the module map.
    writeFile(dir.path() + "/src/zeta.cpp", cppWith("Zeta", "run"));
    writeFile(dir.path() + "/CLAUDE.md",
              QStringLiteral("## Module map (src/)\n- `zeta` — the zeta unit.\n"));
    Index prev = build(dir.path(), 1000);
    ASSERT_TRUE(prev.laneToFiles.contains(QStringLiteral("zeta")));

    // Rewrite the map so zeta is no longer a lane name; drive a bumped
    // map-source mtime so staleFiles reports mapSourceChanged deterministically.
    writeFile(dir.path() + "/CLAUDE.md",
              QStringLiteral("## Module map (src/)\n- `omega` — the omega unit.\n"));
    StaleSet ss = staleFiles(prev, dir.path(), prev.mapSourceMtimeMs + 5000);
    EXPECT_TRUE(ss.mapSourceChanged);
    EXPECT_TRUE(ss.changed.isEmpty());
    EXPECT_TRUE(ss.added.isEmpty());

    int refreshed = -1;
    Index cur = refresh(prev, dir.path(), 2000, prev.mapSourceMtimeMs + 5000,
                        Options{}, &refreshed);
    EXPECT_EQ(refreshed, 0);  // map-only change re-outlines nothing
    EXPECT_FALSE(cur.laneToFiles.contains(QStringLiteral("zeta")));
}

// INV-4 — selector arity.
TEST(CodebaseIndex, SelectorArity) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/alpha.cpp", cppWith("Alpha", "run"));
    Index idx = build(dir.path(), 1000);

    QueryParams two; two.symbol = "x"; two.lane = "y";
    QJsonObject bad = query(idx, two, 0, QStringLiteral("/c"));
    EXPECT_FALSE(bad.value("ok").toBool());
    EXPECT_EQ(bad.value("code").toString(), QStringLiteral("bad_args"));

    QJsonObject sum = query(idx, summaryQ(), 0, QStringLiteral("/c"));
    EXPECT_TRUE(sum.value("ok").toBool());
    EXPECT_TRUE(sum.contains("lanes"));
    EXPECT_TRUE(sum.contains("languages"));
    EXPECT_TRUE(sum.contains("roles"));
    EXPECT_FALSE(sum.contains("matches"));  // never a full dump
}

// INV-5 — symbol hit + miss.
TEST(CodebaseIndex, SymbolHitAndMiss) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/alpha.cpp", cppWith("Alpha", "run"));
    Index idx = build(dir.path(), 1000);

    QueryParams hit; hit.symbol = "Alpha::run";
    QJsonObject h = query(idx, hit, 0, QStringLiteral("/c"));
    EXPECT_TRUE(h.value("found").toBool());
    ASSERT_GE(h.value("matches").toArray().size(), 1);
    EXPECT_EQ(h.value("matches").toArray()[0].toObject().value("path").toString(),
              QStringLiteral("src/alpha.cpp"));
    // The fixture defines Alpha::run on its fifth line.
    EXPECT_EQ(h.value("matches").toArray()[0].toObject().value("line").toInt(), 5);
    EXPECT_EQ(h.value("matches").toArray()[0].toObject().value("kind").toString(),
              QStringLiteral("func"));

    QueryParams miss; miss.symbol = "Nope::gone";
    QJsonObject m = query(idx, miss, 0, QStringLiteral("/c"));
    EXPECT_TRUE(m.value("ok").toBool());
    EXPECT_FALSE(m.value("found").toBool());
    EXPECT_EQ(m.value("matches").toArray().size(), 0);
}

// INV-6 — lane hit + unknown.
TEST(CodebaseIndex, LaneHitAndUnknown) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/fooengine.cpp", cppWith("FooEngine", "tick"));
    Index idx = build(dir.path(), 1000);

    QueryParams hit; hit.lane = "fooengine";
    QJsonObject h = query(idx, hit, 0, QStringLiteral("/c"));
    EXPECT_TRUE(h.value("found").toBool());
    ASSERT_GE(h.value("files").toArray().size(), 1);
    EXPECT_FALSE(h.value("files").toArray()[0].toObject()
                     .value("symbols").toArray().isEmpty());

    QueryParams unk; unk.lane = "doesnotexist";
    QJsonObject u = query(idx, unk, 0, QStringLiteral("/c"));
    EXPECT_TRUE(u.value("ok").toBool());
    EXPECT_FALSE(u.value("found").toBool());
    EXPECT_GE(u.value("lanes").toArray().size(), 1);  // available lanes echoed
}

// INV-7 (behavioural half) — file_path found / not-found.
TEST(CodebaseIndex, FilePathFoundAndMiss) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/alpha.cpp", cppWith("Alpha", "run"));
    Index idx = build(dir.path(), 1000);

    QueryParams hit; hit.filePath = "src/alpha.cpp";
    QJsonObject h = query(idx, hit, 0, QStringLiteral("/c"));
    EXPECT_TRUE(h.value("found").toBool());
    EXPECT_TRUE(h.value("entry").toObject().contains("symbols"));

    QueryParams miss; miss.filePath = "src/missing.cpp";
    QJsonObject m = query(idx, miss, 0, QStringLiteral("/c"));
    EXPECT_TRUE(m.value("ok").toBool());
    EXPECT_FALSE(m.value("found").toBool());
}

// INV-9 (behavioural) — warm-query etag stability: a fully-warm re-serve
// produces a byte-identical envelope (would 304), and refreshed_files drops
// to 0 after the cold build.
TEST(CodebaseIndex, WarmServeIsStable) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/alpha.cpp", cppWith("Alpha", "run"));
    const QString cache = dir.path() + "/cache.json";

    QJsonObject c1 = serve(dir.path(), 1000, summaryQ(), Options{}, cache);
    QJsonObject c2 = serve(dir.path(), 2000, summaryQ(), Options{}, cache);
    QJsonObject c3 = serve(dir.path(), 3000, summaryQ(), Options{}, cache);
    EXPECT_GE(c1.value("refreshed_files").toInt(), 1);  // cold build
    EXPECT_EQ(c2.value("refreshed_files").toInt(), 0);  // warm
    EXPECT_EQ(c3.value("refreshed_files").toInt(), 0);  // warm
    // call 2 and call 3 are byte-identical (stable etag → 304).
    EXPECT_EQ(QJsonDocument(c2).toJson(QJsonDocument::Compact),
              QJsonDocument(c3).toJson(QJsonDocument::Compact));
}

// INV-11 — file-count ceiling: deterministic prefix, tests/ dropped.
TEST(CodebaseIndex, FileCountCeiling) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/a.cpp", cppWith("A", "f"));
    writeFile(dir.path() + "/src/b.cpp", cppWith("B", "f"));
    writeFile(dir.path() + "/tests/t.cpp", cppWith("T", "f"));
    Options o; o.maxIndexFiles = 2;
    Index idx = build(dir.path(), 1000, o);
    EXPECT_TRUE(idx.filesTruncated);
    ASSERT_EQ(idx.files.size(), 2);
    EXPECT_EQ(idx.files[0].path, QStringLiteral("src/a.cpp"));
    EXPECT_EQ(idx.files[1].path, QStringLiteral("src/b.cpp"));
}

// ANTS-5103 — past the ceiling, the uncached tail is not "added". It was, so
// every call on a capped tree refreshed and rewrote the cache and never
// answered 304. A new file INSIDE the cached prefix still counts.
TEST(CodebaseIndex, Ants5103CappedIndexStaysWarm) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/b.cpp", cppWith("B", "f"));
    writeFile(dir.path() + "/src/c.cpp", cppWith("C", "f"));
    writeFile(dir.path() + "/tests/t.cpp", cppWith("T", "f"));
    const QString cache = dir.path() + "/cache.json";
    Options o; o.maxIndexFiles = 2;

    const QJsonObject c1 = serve(dir.path(), 1000, summaryQ(), o, cache);
    ASSERT_TRUE(c1.value("files_truncated").toBool());
    const QJsonObject c2 = serve(dir.path(), 2000, summaryQ(), o, cache);
    const QJsonObject c3 = serve(dir.path(), 3000, summaryQ(), o, cache);
    EXPECT_EQ(c2.value("refreshed_files").toInt(), 0)
        << "the uncached tail must not count as added on every call";
    EXPECT_EQ(QJsonDocument(c2).toJson(QJsonDocument::Compact),
              QJsonDocument(c3).toJson(QJsonDocument::Compact))
        << "two warm calls on a capped tree must be byte-identical (304)";

    // A file that sorts INTO the prefix is added.
    writeFile(dir.path() + "/src/a.cpp", cppWith("A", "f"));
    const QJsonObject c4 = serve(dir.path(), 4000, summaryQ(), o, cache);
    EXPECT_GE(c4.value("refreshed_files").toInt(), 1);
}

// INV-15 — byte ceiling: tiny maxCacheBytes truncates, prefix survives.
TEST(CodebaseIndex, ByteCeiling) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/a.cpp", cppWith("A", "f"));
    writeFile(dir.path() + "/src/b.cpp", cppWith("B", "f"));
    writeFile(dir.path() + "/src/c.cpp", cppWith("C", "f"));
    Options o; o.maxCacheBytes = 1;  // forces stop after the first file
    Index idx = build(dir.path(), 1000, o);
    EXPECT_TRUE(idx.filesTruncated);
    ASSERT_GE(idx.files.size(), 1);
    EXPECT_EQ(idx.files[0].path, QStringLiteral("src/a.cpp"));
    EXPECT_LT(idx.files.size(), 3);
}

// INV-12 — toJson → fromJson round-trip equality.
TEST(CodebaseIndex, SerialisationRoundTrip) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/fooengine.cpp", cppWith("FooEngine", "tick"));
    writeFile(dir.path() + "/tests/t.cpp", cppWith("T", "f"));
    Index idx = build(dir.path(), 1000);
    const QByteArray a = QJsonDocument(toJson(idx)).toJson(QJsonDocument::Compact);
    Index rt = fromJson(toJson(idx));
    const QByteArray b = QJsonDocument(toJson(rt)).toJson(QJsonDocument::Compact);
    EXPECT_EQ(a, b);
    EXPECT_EQ(rt.files.size(), idx.files.size());
    EXPECT_EQ(rt.laneToFiles.size(), idx.laneToFiles.size());
}

// INV-13 — version-0 / foreign-root / garbage cache rebuilds.
TEST(CodebaseIndex, StaleCacheRebuilds) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/alpha.cpp", cppWith("Alpha", "run"));

    auto serveWith = [&](const QString &seed) {
        const QString cache = dir.path() + "/c.json";
        writeFile(cache, seed);
        QJsonObject env = serve(dir.path(), 1000, summaryQ(), Options{}, cache);
        // After serve, the cache must be a valid current-version index.
        QFile f(cache);
        EXPECT_TRUE(f.open(QIODevice::ReadOnly));
        Index loaded = fromJson(QJsonDocument::fromJson(f.readAll()).object());
        EXPECT_EQ(loaded.version, kIndexVersion);
        EXPECT_EQ(loaded.rootCanonical, dir.path());
        EXPECT_EQ(env.value("file_count").toInt(), 1);
    };
    serveWith(QStringLiteral("{\"version\":0,\"root_canonical\":\"%1\"}").arg(dir.path()));
    serveWith(QStringLiteral("{\"version\":1,\"root_canonical\":\"/somewhere/else\"}"));
    serveWith(QStringLiteral("}{ not json"));
}

// INV-14 — lane symbol cap: first symbol survives, symbols_truncated set.
TEST(CodebaseIndex, LaneSymbolCap) {
    QTemporaryDir dir;
    // Two files in one family lane, each with a method → ≥2 symbols.
    writeFile(dir.path() + "/src/capwidget.cpp", cppWith("CapWidget", "alpha"));
    writeFile(dir.path() + "/src/capwidgethelper.cpp", cppWith("CapWidget", "beta"));
    Index idx = build(dir.path(), 1000);
    // capwidget.cpp is the only file in the "capwidget" lane: its stem ends in
    // a family word. It holds two symbols, so a cap of one truncates.
    QueryParams q; q.lane = "capwidget";
    const QJsonObject full = query(idx, q, 0, QStringLiteral("/c"));
    ASSERT_TRUE(full.value("found").toBool());
    const QJsonArray all = full.value("files").toArray()[0].toObject()
                               .value("symbols").toArray();
    ASSERT_GE(all.size(), 2);
    Options o; o.maxQuerySymbols = 1;
    QJsonObject env = query(idx, q, 0, QStringLiteral("/c"), o);
    ASSERT_TRUE(env.value("found").toBool());
    EXPECT_TRUE(env.value("symbols_truncated").toBool());
    const QJsonArray kept = env.value("files").toArray()[0].toObject()
                                .value("symbols").toArray();
    ASSERT_EQ(kept.size(), 1);
    EXPECT_EQ(kept[0].toObject().value("name").toString(),
              all[0].toObject().value("name").toString());
}

// INV-16 — summary count integrity.
TEST(CodebaseIndex, SummarySumsToFileCount) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/a.cpp", cppWith("A", "f"));
    writeFile(dir.path() + "/src/b.h", QStringLiteral("class B { void g(); };\n"));
    writeFile(dir.path() + "/tests/t.cpp", cppWith("T", "f"));
    Index idx = build(dir.path(), 1000);
    QJsonObject env = query(idx, summaryQ(), 0, QStringLiteral("/c"));
    const int fc = env.value("file_count").toInt();
    int roleSum = 0, langSum = 0;
    const QJsonObject roles = env.value("roles").toObject();
    for (auto it = roles.begin(); it != roles.end(); ++it) roleSum += it.value().toInt();
    const QJsonObject langs = env.value("languages").toObject();
    for (auto it = langs.begin(); it != langs.end(); ++it) langSum += it.value().toInt();
    EXPECT_EQ(roleSum, fc);
    EXPECT_EQ(langSum, fc);
}

// ANTS-2148 — the C family (`.c`, `.hxx`) is admitted and outlined with the
// C++ regex set, so a C-only project is not an empty map; the summary carries
// a soft `empty` signal keyed off file_count (so a consuming session can tell
// "nothing admitted" from "small project" instead of trusting an empty index).
TEST(CodebaseIndex, CFamilyAdmittedAndEmptySignal) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/game.c",
              QStringLiteral("int update_state(int n) {\n    return n + 1;\n}\n"));
    writeFile(dir.path() + "/src/defs.hxx",
              QStringLiteral("struct Vec { int x; };\n"));
    writeFile(dir.path() + "/src/extra.cxx",
              QStringLiteral("int extra_fn(int n) {\n    return n;\n}\n"));
    Index idx = build(dir.path(), 1000);
    ASSERT_GE(idx.files.size(), 1);
    QStringList paths;
    for (const FileEntry &fe : idx.files) paths << fe.path;
    EXPECT_TRUE(paths.contains(QStringLiteral("src/game.c")))
        << "ANTS-2148: a .c file must be admitted to the index";
    EXPECT_TRUE(paths.contains(QStringLiteral("src/extra.cxx")))
        << "ANTS-2148: a .cxx file must be admitted to the index";
    bool sawCFunc = false;
    for (const FileEntry &fe : idx.files)
        if (fe.path == QStringLiteral("src/game.c"))
            for (const Symbol &s : fe.symbols)
                if (s.name == QStringLiteral("update_state")) sawCFunc = true;
    EXPECT_TRUE(sawCFunc) << "ANTS-2148: a .c free function must be outlined";

    QJsonObject env = query(idx, summaryQ(), 0, QStringLiteral("/c"));
    EXPECT_FALSE(env.value("empty").toBool());  // non-empty map → empty:false

    // A project with no admitted source must report empty:true alongside
    // file_count:0 (the soft signal DOOM asked for).
    QTemporaryDir noSrc;
    writeFile(noSrc.path() + "/README.txt", QStringLiteral("nothing to index\n"));
    Index e = build(noSrc.path(), 1000);
    EXPECT_EQ(e.files.size(), 0);
    QJsonObject ee = query(e, summaryQ(), 0, QStringLiteral("/c"));
    EXPECT_EQ(ee.value("file_count").toInt(), 0);
    EXPECT_TRUE(ee.value("empty").toBool())
        << "ANTS-2148: file_count:0 must carry empty:true";
}

// ANTS-3393 — a flat-root project that declares source_roots=["."] must not
// have its committed virtualenv / vendored / build trees indexed. The walk
// shares isNoiseDir with op:detect, pruning venv/, node_modules/,
// __pycache__/ and build*/ per directory component while the real root
// module survives. (Contact_List saw codebase_index report 2350 vendored
// files vs ~10 real ones, because source_roots=["."] is the only way to
// capture flat-root modules.)
TEST(CodebaseIndex, NoiseDirsPrunedUnderDotRoot) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[\".\"]}"));
    writeFile(dir.path() + "/app.cpp", cppWith("App", "run"));   // real root module
    // Vendored / cache / build trees that must be pruned.
    writeFile(dir.path() + "/venv/lib/dep.cpp", cppWith("Dep", "f"));
    writeFile(dir.path() + "/node_modules/pkg/mod.cpp", cppWith("Mod", "f"));
    writeFile(dir.path() + "/__pycache__/cached.cpp", cppWith("Cached", "f"));
    writeFile(dir.path() + "/build/out.cpp", cppWith("Out", "f"));

    Index idx = build(dir.path(), 1000);
    QStringList paths;
    for (const FileEntry &fe : idx.files) paths << fe.path;
    bool sawApp = false;
    for (const QString &p : paths)
        if (p.endsWith(QStringLiteral("app.cpp"))) sawApp = true;
    EXPECT_TRUE(sawApp) << "ANTS-3393: the real root-level module must still be indexed";
    for (const QString &p : paths) {
        const std::string ps = p.toStdString();
        EXPECT_FALSE(p.contains(QStringLiteral("venv/")))         << ps;
        EXPECT_FALSE(p.contains(QStringLiteral("node_modules/"))) << ps;
        EXPECT_FALSE(p.contains(QStringLiteral("__pycache__/")))  << ps;
        EXPECT_FALSE(p.contains(QStringLiteral("build/")))        << ps;
    }
}

// ANTS-3390 (INV-18) — a "." source_root must key files by their bare
// repo-relative path (`app.cpp`), NOT `./app.cpp`. The walk base `<root>/.`
// makes QDirIterator yield `./`-prefixed paths; walkSubtree strips the single
// leading `./`. Without the strip, the exact path match of
// the file_path lookup returns found:false for a bare `app.cpp` query — the
// exact RetroArch-class gap ANTS-3390 closes — and classifyRole/tests/ detection
// misses a `./tests/…` path. Retroactively repairs shipped ANTS-3393 keys.
TEST(CodebaseIndex, DotRootKeysBareRelativePath) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeFile(dir.path() + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[\".\"]}"));
    writeFile(dir.path() + "/app.cpp", cppWith("App", "run"));       // root file
    writeFile(dir.path() + "/sub/lib.cpp", cppWith("Lib", "f"));     // subdir file

    Index idx = build(dir.path(), 1000);
    bool exactRoot = false, exactSub = false, anyDotPrefixed = false;
    for (const FileEntry &fe : idx.files) {
        if (fe.path == QStringLiteral("app.cpp"))     exactRoot = true;
        if (fe.path == QStringLiteral("sub/lib.cpp")) exactSub = true;
        if (fe.path.startsWith(QStringLiteral("./"))) anyDotPrefixed = true;
    }
    EXPECT_TRUE(exactRoot)
        << "root file must key as 'app.cpp' (file_path is an exact match), not './app.cpp'";
    EXPECT_TRUE(exactSub)  << "subdir file must key as 'sub/lib.cpp'";
    EXPECT_FALSE(anyDotPrefixed) << "no './'-prefixed keys under a '.' source_root";
}

// ANTS-3468 — opt-in lane→source-file digest. params.laneFiles augments each
// summary lane with a sorted `source_files` array of its NON-test paths so the
// session_orient bundle's first-call map is navigable; the default (opt-out)
// summary stays counts-only (no source_files / no lane_digest_truncated).
// Deterministic → keeps session_orient's 304 ETag stable; globally capped.
TEST(CodebaseIndex, LaneDigestOptIn) {
    QTemporaryDir dir;
    // A module-map lane "bar" so a tests/ file (bar_extra.cpp) also resolves to
    // it — proving the role==test exclusion, not just a no-lane skip.
    writeFile(dir.path() + "/CLAUDE.md",
              QStringLiteral("## Module map (src/)\n- `bar` — the bar unit.\n"));
    writeFile(dir.path() + "/src/bar.cpp", cppWith("Bar", "run"));
    writeFile(dir.path() + "/src/bar.h",
              QStringLiteral("class Bar { void run(); };\n"));
    writeFile(dir.path() + "/tests/bar_extra.cpp", cppWith("BarExtra", "run"));
    Index idx = build(dir.path(), 1000);
    ASSERT_TRUE(idx.laneToFiles.contains(QStringLiteral("bar")));

    // Opt-out default: counts-only, no digest fields.
    QJsonObject plain = query(idx, summaryQ(), 0, QStringLiteral("/c"));
    for (const QJsonValue &v : plain.value("lanes").toArray())
        EXPECT_FALSE(v.toObject().contains("source_files"));
    EXPECT_FALSE(plain.contains("lane_digest_truncated"));

    // Opt-in: lane "bar" lists its non-test source (cpp + h), excludes the test.
    QueryParams q; q.laneFiles = true;
    QJsonObject env = query(idx, q, 0, QStringLiteral("/c"));
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_TRUE(env.contains("lane_digest_truncated"));
    QStringList barFiles;
    for (const QJsonValue &v : env.value("lanes").toArray()) {
        const QJsonObject l = v.toObject();
        ASSERT_TRUE(l.contains("source_files"));
        if (l.value("lane").toString() == QStringLiteral("bar"))
            for (const QJsonValue &s : l.value("source_files").toArray())
                barFiles << s.toString();
    }
    EXPECT_TRUE(barFiles.contains(QStringLiteral("src/bar.cpp")));
    EXPECT_TRUE(barFiles.contains(QStringLiteral("src/bar.h")));
    EXPECT_FALSE(barFiles.contains(QStringLiteral("tests/bar_extra.cpp")));

    // Deterministic → stable ETag: two opt-in queries are byte-identical.
    QJsonObject env2 = query(idx, q, 0, QStringLiteral("/c"));
    EXPECT_EQ(QJsonDocument(env).toJson(QJsonDocument::Compact),
              QJsonDocument(env2).toJson(QJsonDocument::Compact));

    // Global cap: a tiny cap truncates the digest and flags it (no silent cap).
    Options o; o.maxLaneDigestFiles = 1;
    QJsonObject capped = query(idx, q, 0, QStringLiteral("/c"), o);
    EXPECT_TRUE(capped.value("lane_digest_truncated").toBool());
}

// ANTS-3503 — no-module-map fallback. A project with no parseable `## Module
// map` yields an empty lane digest; laneFiles:true then emits a flat top-level
// `source_files` digest (sorted, non-test, same cap/flag) so lane-less repos
// still get a navigable first-call map instead of a bare counts blob.
TEST(CodebaseIndex, NoModuleMapFallbackDigest) {
    QTemporaryDir dir;
    // No CLAUDE.md module map → no file resolves to a lane (the finbreak shape).
    writeFile(dir.path() + "/src/beta.cpp", cppWith("Beta", "run"));
    writeFile(dir.path() + "/src/alpha.cpp", cppWith("Alpha", "run"));
    writeFile(dir.path() + "/tests/alpha_test.cpp", cppWith("AlphaTest", "run"));
    Index idx = build(dir.path(), 1000);
    ASSERT_TRUE(idx.laneToFiles.isEmpty());

    // Opt-out default: no top-level source_files digest (shape unchanged).
    QJsonObject plain = query(idx, summaryQ(), 0, QStringLiteral("/c"));
    EXPECT_FALSE(plain.contains("source_files"));

    // Opt-in fallback: flat non-test digest, sorted; the test file is excluded.
    QueryParams q; q.laneFiles = true;
    QJsonObject env = query(idx, q, 0, QStringLiteral("/c"));
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("lane_count").toInt(), 0);
    ASSERT_TRUE(env.contains("source_files"));
    QStringList files;
    for (const QJsonValue &v : env.value("source_files").toArray())
        files << v.toString();
    EXPECT_TRUE(files.contains(QStringLiteral("src/alpha.cpp")));
    EXPECT_TRUE(files.contains(QStringLiteral("src/beta.cpp")));
    EXPECT_FALSE(files.contains(QStringLiteral("tests/alpha_test.cpp")));
    QStringList sorted = files; sorted.sort();
    EXPECT_EQ(files, sorted) << "fallback digest must be sorted (304-stable)";

    // Deterministic → stable ETag: two opt-in queries are byte-identical.
    QJsonObject env2 = query(idx, q, 0, QStringLiteral("/c"));
    EXPECT_EQ(QJsonDocument(env).toJson(QJsonDocument::Compact),
              QJsonDocument(env2).toJson(QJsonDocument::Compact));

    // Global cap: a tiny cap truncates the flat digest and flags it.
    Options o; o.maxLaneDigestFiles = 1;
    QJsonObject capped = query(idx, q, 0, QStringLiteral("/c"), o);
    EXPECT_EQ(capped.value("source_files").toArray().size(), 1);
    EXPECT_TRUE(capped.value("lane_digest_truncated").toBool());

    // ANTS-4560 — and under the name that matches the array. On this arm
    // there are no lanes, so `lane_digest_truncated` names a digest the
    // caller cannot see, while `files_truncated` — the flag whose name looks
    // right — is about the index's own cap and is correctly false. A reporter
    // read those two and concluded a 1120-file project had no renderer.
    EXPECT_TRUE(capped.value("source_files_truncated").toBool());
    EXPECT_FALSE(capped.value("files_truncated").toBool())
        << "files_truncated is the index cap and must not be repurposed";
    // Both flags travel together, so a caller keyed on either is served.
    EXPECT_FALSE(env.value("source_files_truncated").toBool())
        << "an uncapped digest must report false, not go absent — absent "
           "reads as 'this build does not have the flag'";
    EXPECT_TRUE(env.contains("source_files_truncated"));

    // The opt-out summary gains nothing: no digest, no digest flag.
    EXPECT_FALSE(plain.contains("source_files_truncated"));
}

// INV-8/9/10 — wiring: the registration, the two classifiers and the
// compaction table are asked about codebase_index itself.
TEST(CodebaseIndex, WiringRegistered) {
    const std::string mw = ants_test::stripComments(ants_test::slurpMainWindow());
    const std::string rc = ants_test::stripComments(ants_test::slurpRemoteControl());
    const QString verb = QStringLiteral("codebase_index");

    // caller_cwd Required (INV-8): in the registration and in the table.
    const std::string reg = ants_test::regionBetween(
        mw, "registerToolProvider(\"codebase_index\"", "registerToolProvider(");
    EXPECT_TRUE(ants_test::contains(reg, "CallerCwdContract::Required"));
    EXPECT_TRUE(ants_test::contains(reg, "&RemoteControl::cmdCodebaseIndex"));
    EXPECT_EQ(ClaudeIntegration::callerCwdContractFor(verb),
              ClaudeIntegration::CallerCwdContract::Required);
    // ETag-304 (INV-9); the handler emits no etag itself (the dispatcher
    // injects it).
    EXPECT_TRUE(ClaudeIntegration::isEtagSupportedTool(verb));
    EXPECT_FALSE(ants_test::contains(ants_test::slurpFile(srcPath("src/codebaseindex.cpp")), "\"etag\""));
    // Compaction table (INV-10). `fields=` needs no enrolment since
    // ANTS-4524 — every verb honours it; this row is the compaction answer.
    EXPECT_TRUE(mcp::isDefaultCompactTool(verb));
    // handler routes file_path through PathValidation (INV-7).
    const std::string handler = ants_test::slurpFunctionBody(
        rc, "QJsonDocument RemoteControl::cmdCodebaseIndex(");
    EXPECT_TRUE(ants_test::contains(handler, "PathValidation::validatePath("));
    // INV-18 (ANTS-2149) — each of the two verbs accepts the other's key.
    EXPECT_TRUE(ants_test::contains(handler, "req.value(QStringLiteral(\"path\"))"));
    const std::string outline = ants_test::slurpFunctionBody(
        rc, "QJsonDocument RemoteControl::cmdFileOutline(");
    EXPECT_TRUE(ants_test::contains(outline, "req.value(QStringLiteral(\"file_path\"))"));
    // atomic cache write (INV-12), through the cache both indexes share.
    EXPECT_TRUE(ants_test::contains(ants_test::slurpFile(srcPath("src/codebaseindex.cpp")), "IndexCache::loadRefreshWrite("));
    EXPECT_TRUE(ants_test::contains(ants_test::slurpFile(srcPath("src/indexcache.h")), "QSaveFile"));
}

// ANTS-4425 — the same drift ANTS-4096 fixed for shaders, one verb later.
// `FileOutline` has outlined HTML since ANTS-4361, and `isIndexableSuffix` did
// not admit it, so a site project's pages were invisible to codebase_index AND
// to the indie_review computed partition, which walks by this predicate.
// Measured on Charls_Site 2026-08-17: detect() counted 9 source files (the .js
// and .py) on a tree of ~40 HTML/CSS/JS files.
TEST(CodebaseIndex, Ants4425HtmlIsIndexable) {
    EXPECT_TRUE(CodebaseIndex::isIndexableSuffix(QStringLiteral("html")));
    EXPECT_TRUE(CodebaseIndex::isIndexableSuffix(QStringLiteral("htm")))
        << "pickModeByExt has always accepted both spellings; the index gate "
           "must key on the same predicate, not a second list";
}

// The standing rule this file's predicate comment opens with is that
// count -> outline -> symbol query cover the SAME files. `css` has no outline
// mode, so admitting it would be the same drift in the opposite direction:
// counting files the outline cannot read. It needs a mode first, or an explicit
// decision to count-but-not-outline. Asserted so the choice is deliberate and a
// later widening has to come here and change it on purpose.
TEST(CodebaseIndex, Ants4425CssIsNotIndexableWhileItHasNoOutlineMode) {
    EXPECT_FALSE(CodebaseIndex::isIndexableSuffix(QStringLiteral("css")))
        << "admitting css would count files file_outline cannot read, breaking "
           "the count/outline/symbol-query in-step rule in the other direction";
}

// The predicate is shared rather than copied, which is the whole point of
// ANTS-4096's precedent: a second list is the defect with an extra step.
TEST(CodebaseIndex, Ants4425IndexGateDelegatesToFileOutline) {
    const std::string ci = ants_test::slurpFile(srcPath("src/codebaseindex.cpp"));
    EXPECT_TRUE(ants_test::contains(ci, "FileOutline::isHtmlExt"))
        << "the html gate must delegate to FileOutline, the way the GLSL line "
           "above it already does";
}

// ANTS-6824 — the role rule find_sources uses: test first (`tests/` prefix,
// `/tests/` inside, a `test_` file name), then a .h/.hpp/.hh/.hxx header in
// any case, else impl. Before it, tests/x.h was a header here, .hxx was impl,
// and src/tests/ was impl.
TEST(CodebaseIndex, Ants6824RoleRuleSharedWithFindSources) {
    QTemporaryDir dir;
    for (const char *rel : {"src/plain.cpp", "src/wide.hxx", "src/Shout.H",
                            "tests/fixture.h", "src/tests/inner.cpp",
                            "src/test_named.cpp"})
        writeFile(dir.path() + QLatin1Char('/') + QString::fromLatin1(rel),
                  cppWith("K", "run"));
    const Index idx = build(dir.path(), 1000);
    QHash<QString, QString> role;
    for (const auto &fe : idx.files) role.insert(fe.path, fe.role);
    EXPECT_EQ(role.value(QStringLiteral("src/plain.cpp")), QStringLiteral("impl"));
    EXPECT_EQ(role.value(QStringLiteral("src/wide.hxx")), QStringLiteral("header"));
    EXPECT_EQ(role.value(QStringLiteral("src/Shout.H")), QStringLiteral("header"));
    EXPECT_EQ(role.value(QStringLiteral("tests/fixture.h")), QStringLiteral("test"));
    EXPECT_EQ(role.value(QStringLiteral("src/tests/inner.cpp")),
              QStringLiteral("test"));
    EXPECT_EQ(role.value(QStringLiteral("src/test_named.cpp")),
              QStringLiteral("test"));
}

// ANTS-7285 (LD707) — every C-family extension gets a family-word lane, .c
// and .cxx included; and a declared test root's file is a test (F438).
TEST(CodebaseIndex, Ants7285CFamilyLaneAndDeclaredTestRoot) {
    QTemporaryDir dir;
    writeFile(dir.path() + "/src/audioengine.c", "int audio_tick(void) {\n    return 0;\n}\n");
    writeFile(dir.path() + "/src/mixerengine.cxx", cppWith("MixerEngine", "mix"));
    writeFile(dir.path() + "/qa/probe.cpp", cppWith("Probe", "run"));
    writeFile(dir.path() + "/.ants/project.json", "{\"test_roots\": [\"qa\"]}\n");
    Index idx = build(dir.path(), 1000);
    EXPECT_TRUE(idx.laneToFiles.contains(QStringLiteral("audioengine")));
    EXPECT_TRUE(idx.laneToFiles.contains(QStringLiteral("mixerengine")));
    QueryParams q; q.filePath = "qa/probe.cpp";
    const QJsonObject e = query(idx, q, 0, QStringLiteral("/c")).value("entry").toObject();
    EXPECT_EQ(e.value("role").toString().toStdString(), "test")
        << QJsonDocument(e).toJson().toStdString();
}

// INV-22 — ANTS-4914: each file's purpose, and the files found by topic.
TEST(CodebaseIndex, Inv22PurposeAndTopic) {
    QTemporaryDir dir;
    const QString cache = dir.path() + "/cache.json";
    writeFile(dir.path() + "/src/logs.h", "// The session log's age sweep.\n#pragma once\n");
    writeFile(dir.path() + "/src/logs.cpp", "#include \"logs.h\"\n");
    writeFile(dir.path() + "/src/session.cpp", "// Restores a session.\nint x;\n");
    writeFile(dir.path() + "/src/bare.cpp", "int y;\n");
    const auto ask = [&](const QueryParams &q, const Options &o = {}) {
        return serve(dir.path(), 1000, q, o, cache);
    };
    const auto paths = [](const QJsonObject &env) {
        std::string out;
        for (const auto files = env.value("files").toArray(); const QJsonValue &f : files)
            out += f.toObject().value("path").toString().toStdString() + ' ';
        return out;
    };
    QueryParams topic;
    topic.topic = QStringLiteral("Session LOG");
    // Asked twice: the second answer comes from the cache.
    for (int i = 0; i < 2; ++i) {
        const QJsonObject env = ask(topic);
        EXPECT_TRUE(env.value("found").toBool());
        EXPECT_EQ(env.value("words_matched").toInt(), 2);
        EXPECT_EQ(paths(env), "src/logs.cpp src/logs.h ") << "the files with both words only";
        EXPECT_EQ(env.value("files").toArray().at(0).toObject().value("purpose").toString(),
                  "The session log's age sweep");
    }
    topic.topic = QStringLiteral("session nowhere");
    QJsonObject env = ask(topic);
    EXPECT_EQ(env.value("words_asked").toInt(), 2);
    EXPECT_EQ(env.value("words_matched").toInt(), 1);
    EXPECT_EQ(env.value("matched_files").toInt(), 3);
    Options one;
    one.maxTopicFiles = 1;
    env = ask(topic, one);
    EXPECT_EQ(env.value("files").toArray().size(), 1);
    EXPECT_EQ(env.value("matched_files").toInt(), 3);
    EXPECT_TRUE(env.value("topic_truncated").toBool());
    topic.topic = QStringLiteral("age");
    EXPECT_EQ(paths(ask(topic)), "src/logs.cpp src/logs.h ");
    topic.topic = QStringLiteral("ore");
    EXPECT_FALSE(ask(topic).value("found").toBool()) << "Restores holds it, but no word starts so";
    topic.topic = QStringLiteral("nowhere");
    EXPECT_FALSE(ask(topic).value("found").toBool());

    QueryParams oneFile;
    oneFile.filePath = QStringLiteral("src/logs.cpp");
    EXPECT_EQ(ask(oneFile).value("entry").toObject().value("purpose").toString(),
              "The session log's age sweep");
    EXPECT_EQ(ask(summaryQ()).value("files_without_purpose").toInt(), 1);
    oneFile.topic = QStringLiteral("x");
    EXPECT_EQ(ask(oneFile).value("code").toString(), "bad_args");
}
