// ANTS-3745 — build_target_for engine conformance. Contract: spec.md beside
// this file.

#include "buildtargets.h"

#include <QFile>
#include <QString>
#include <QStringList>

#include <gtest/gtest.h>

#if !defined(ANTS_SOURCE_DIR)
#error "build_target_for test needs ANTS_SOURCE_DIR for the live CMake rows"
#endif

namespace {

QString slurp(const QString &abs) {
    QFile f(abs);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(f.readAll());
}

const BuildTargets::Target *byName(const QList<BuildTargets::Target> &ts,
                                   const char *name) {
    for (const auto &t : ts)
        if (t.name == QLatin1String(name)) return &t;
    return nullptr;
}

QStringList ownerNames(const QList<BuildTargets::Target> &ts,
                       const char *relPath) {
    QStringList out;
    for (const auto &t :
         BuildTargets::ownersOf(ts, QString::fromLatin1(relPath)))
        out.append(t.name);
    return out;
}

}  // namespace

TEST(BuildTargetFor, ParsesTheThreeDeclaringCommands) {
    const QString cm = QStringLiteral(
        "add_library(mylib STATIC\n"
        "    src/a.cpp\n"
        "    src/b.cpp\n"
        ")\n"
        "add_executable(myexe src/main.cpp)\n"
        "function(ants_add_gui_bundle name)\n"
        "    add_executable(${name} tests/bundle_main_gui.cpp ${B_SOURCES})\n"
        "endfunction()\n"
        "ants_add_gui_bundle(test_thing\n"
        "    LIBS    ants_core_lib\n"
        "    SOURCES tests/features/x/test_x.cpp\n"
        ")\n");
    const auto ts = BuildTargets::parse(cm);

    // Three targets, not four: the wrapper's own `add_executable(${name} …)`
    // is the function BODY, and counting it would invent a target named
    // `${name}` owning every bundle's main.
    ASSERT_EQ(ts.size(), 3) << "a ${name} expansion must not become a target";

    ASSERT_NE(byName(ts, "mylib"), nullptr);
    EXPECT_EQ(byName(ts, "mylib")->kind, QStringLiteral("library"));
    EXPECT_EQ(byName(ts, "myexe")->kind, QStringLiteral("executable"));
    EXPECT_EQ(byName(ts, "test_thing")->kind, QStringLiteral("bundle"));
    EXPECT_EQ(byName(ts, "test_thing")->command,
              QStringLiteral("ants_add_gui_bundle"));

    // The declaring line is 1-based, so a caller can open it.
    EXPECT_EQ(byName(ts, "mylib")->line, 1);
    EXPECT_EQ(byName(ts, "myexe")->line, 5);

    EXPECT_EQ(ownerNames(ts, "src/b.cpp"), QStringList{"mylib"});
    EXPECT_EQ(ownerNames(ts, "tests/features/x/test_x.cpp"),
              QStringList{"test_thing"});
}

TEST(BuildTargetFor, SourcesAreCollectedByShapeNotByKeyword) {
    const QString cm = QStringLiteral(
        "ants_add_core_bundle(test_core\n"
        "    LIBS    ants_core_lib\n"
        "            ants_roadmapstore_lib   # ANTS-3756\n"
        "    SOURCES tests/features/a/test_a.cpp   # a comment\n"
        "            tests/features/b/test_b.cpp\n"
        ")\n"
        "add_library(tiny STATIC src/tiny.cpp)\n");
    const auto ts = BuildTargets::parse(cm);
    ASSERT_EQ(ts.size(), 2);

    const auto *bundle = byName(ts, "test_core");
    ASSERT_NE(bundle, nullptr);
    // A LIBS entry, the SOURCES keyword itself and the target name are all
    // absent — they carry no `/`, which is what makes a keyword state machine
    // unnecessary here.
    EXPECT_EQ(bundle->sources.size(), 2) << bundle->sources.join(',').toStdString();
    EXPECT_TRUE(bundle->sources.contains(
        QStringLiteral("tests/features/b/test_b.cpp")));
    for (const QString &s : bundle->sources)
        EXPECT_TRUE(s.contains(QLatin1Char('/'))) << s.toStdString();

    // A one-line block terminates at its own close paren rather than running
    // on and swallowing the next target's sources.
    EXPECT_EQ(byName(ts, "tiny")->sources, QStringList{"src/tiny.cpp"});
}

TEST(BuildTargetFor, UnresolvableSourcesAreLeftUnowned) {
    const QString cm = QStringLiteral(
        "add_library(varlib STATIC\n"
        "    ${SOME_LIST}\n"
        "    src/${MODULE}/thing.cpp\n"
        "    src/plain.cpp\n"
        ")\n");
    const auto ts = BuildTargets::parse(cm);
    ASSERT_EQ(ts.size(), 1);
    // Only the literal path. A variable-driven one is reported unowned rather
    // than attributed — the verb's `found:false` is the honest answer, and a
    // wrong target name is worse than none because the caller acts on it.
    EXPECT_EQ(ts.at(0).sources, QStringList{"src/plain.cpp"});
    EXPECT_TRUE(ownerNames(ts, "src/whatever/thing.cpp").isEmpty());
}

TEST(BuildTargetFor, GeneratorExpressionWrappedPathsResolve) {
    // This project's real lists use the wrapped form for optional sources, so
    // dropping the whole token would leave live sources unowned.
    const QString cm = QStringLiteral(
        "add_executable(app\n"
        "    src/main.cpp\n"
        "    $<$<BOOL:${ANTS_ENABLE_HELPER_CLI}>:src/helper.cpp>\n"
        ")\n");
    const auto ts = BuildTargets::parse(cm);
    ASSERT_EQ(ts.size(), 1);
    EXPECT_EQ(ownerNames(ts, "src/helper.cpp"), QStringList{"app"});
}

TEST(BuildTargetFor, GtestSuitesAreDeduplicatedInOrder) {
    const QString src = QStringLiteral(
        "// TEST(NotASuite, prose) — a mention in a comment\n"
        "TEST(Alpha, One) {}\n"
        "TEST_F(Beta, Two) {}\n"
        "TEST(Alpha, Three) {}\n"
        "TEST_P(Gamma, Four) {}\n"
        "    TEST(Delta, Indented) {}\n"
        "int x = 0; TEST(MidLine, No) {}\n");
    const QStringList got = BuildTargets::gtestSuites(src);
    // First-seen order, deduplicated. `NotASuite` is behind a comment marker
    // and `MidLine` is not at line start, so neither counts — an over-eager
    // scan here sends `ctest -R` at a suite that does not exist and reports
    // "no tests matched", which reads as a build problem.
    EXPECT_EQ(got, (QStringList{"Alpha", "Beta", "Gamma", "Delta"}));
}

// The two rows that matter most: the real file, and the two mappings ANTS-3745
// names as proof that recall does not substitute for a lookup.
TEST(BuildTargetFor, LiveCmakeMapsTheTwoNonObviousBundles) {
    const QString cm =
        slurp(QStringLiteral(ANTS_SOURCE_DIR) + QStringLiteral("/CMakeLists.txt"));
    ASSERT_FALSE(cm.isEmpty()) << "the project's own CMakeLists.txt must read";
    const auto ts = BuildTargets::parse(cm);
    EXPECT_GE(ts.size(), 10) << "the real file declares many targets";

    EXPECT_EQ(ownerNames(ts, "tests/features/cold_eyes_engine/"
                             "test_cold_eyes_engine.cpp"),
              QStringList{"test_audit"})
        << "the path says cold_eyes and the bundle is test_audit — the "
           "mapping ANTS-3745 was filed about";
    EXPECT_EQ(ownerNames(ts, "tests/features/spec_conformance/"
                             "test_spec_conformance.cpp"),
              QStringList{"test_claude"})
        << "…and this one is not test_core either";
}

TEST(BuildTargetFor, LiveCmakeOwnsALibrarySource) {
    const QString cm =
        slurp(QStringLiteral(ANTS_SOURCE_DIR) + QStringLiteral("/CMakeLists.txt"));
    ASSERT_FALSE(cm.isEmpty());
    const auto ts = BuildTargets::parse(cm);
    // A library source, so the answer is not test-only. This is the lookup
    // that tells you which archive to link a throwaway probe against.
    // ANTS-4932 § 2.2 — the window-free engines compile into ants_mcpcore_lib.
    EXPECT_EQ(ownerNames(ts, "src/buildtargets.cpp"),
              QStringList{"ants_mcpcore_lib"});
}

// ANTS-5251 — what a new, unlisted test source would need linked.
TEST(BuildTargetFor, QuotedIncludesAreFileNamesInOrder) {
    const QString src = QStringLiteral(
        "// #include \"commented.h\"\n"
        "#include \"remotecontrol.h\"\n"
        "#include <gtest/gtest.h>\n"
        "  #  include \"../../_support/expect.h\"\n"
        "#include \"remotecontrol.h\"\n"
        "const char *s = \"#include \\\"string.h\\\"\";\n");
    EXPECT_EQ(BuildTargets::quotedIncludes(src),
              (QStringList{"remotecontrol.h", "expect.h"}));
}

TEST(BuildTargetFor, CandidatesRankByHeadersCovered) {
    const QString cm = QStringLiteral(
        "add_library(some_lib STATIC src/lib.cpp)\n"
        "ants_add_gui_bundle(test_small\n"
        "    SOURCES tests/a/a.cpp\n"
        ")\n"
        "ants_add_gui_bundle(test_big\n"
        "    SOURCES tests/b/b1.cpp tests/b/b2.cpp\n"
        ")\n"
        "ants_add_gui_bundle(test_other\n"
        "    SOURCES tests/c/c.cpp\n"
        ")\n");
    const QHash<QString, QString> files = {
        {"src/lib.cpp", "#include \"one.h\"\n#include \"two.h\"\n"},
        {"tests/a/a.cpp", "#include \"one.h\"\n"},
        {"tests/b/b1.cpp", "#include \"one.h\"\n"},
        {"tests/b/b2.cpp", "#include \"two.h\"\n"},
        {"tests/c/c.cpp", "#include \"unrelated.h\"\n"},
    };
    const auto read = [&](const QString &p) { return files.value(p); };
    const auto ts = BuildTargets::parse(cm);
    const QStringList want = {"one.h", "two.h"};

    const auto got = BuildTargets::candidateBundles(ts, want, read);
    ASSERT_EQ(got.size(), 2)
        << "a library cannot own a test, and test_other covers nothing";
    EXPECT_EQ(got.at(0).name, QStringLiteral("test_big"));
    EXPECT_EQ(got.at(0).headersCovered, want);
    EXPECT_TRUE(got.at(0).headersMissing.isEmpty());
    EXPECT_EQ(got.at(1).name, QStringLiteral("test_small"));
    EXPECT_EQ(got.at(1).headersMissing, QStringList{"two.h"});

    EXPECT_EQ(BuildTargets::candidateBundles(ts, want, read, 1).size(), 1)
        << "the limit holds";
    EXPECT_TRUE(BuildTargets::candidateBundles(ts, {}, read).isEmpty())
        << "no headers is no evidence, so no suggestion";
}

TEST(BuildTargetFor, CandidatesBreakATieBySourcesThenOrder) {
    const QString cm = QStringLiteral(
        "ants_add_gui_bundle(test_first\n    SOURCES tests/a/a.cpp\n)\n"
        "ants_add_gui_bundle(test_second\n    SOURCES tests/b/b.cpp\n)\n"
        "ants_add_gui_bundle(test_third\n"
        "    SOURCES tests/c/c1.cpp tests/c/c2.cpp\n)\n");
    const auto read = [](const QString &) {
        return QStringLiteral("#include \"one.h\"\n");
    };
    const auto got = BuildTargets::candidateBundles(
        BuildTargets::parse(cm), {"one.h"}, read);
    ASSERT_EQ(got.size(), 3);
    EXPECT_EQ(got.at(0).name, QStringLiteral("test_third")) << "more sources";
    EXPECT_EQ(got.at(1).name, QStringLiteral("test_first")) << "declared first";
    EXPECT_EQ(got.at(2).name, QStringLiteral("test_second"));
}

// The case the item was filed on: a roadmap-store test built into test_core
// could not resolve RemoteControl's externals, measured on ANTS-4500.
TEST(BuildTargetFor, LiveCmakeSendsARemoteControlTestToTestClaude) {
    const QString rootDir = QStringLiteral(ANTS_SOURCE_DIR);
    const auto ts = BuildTargets::parse(slurp(rootDir + "/CMakeLists.txt"));
    const auto read = [&](const QString &p) { return slurp(rootDir + "/" + p); };
    const auto got =
        BuildTargets::candidateBundles(ts, {"remotecontrol.h"}, read);
    ASSERT_FALSE(got.isEmpty());
    EXPECT_EQ(got.first().name, QStringLiteral("test_claude"));
}

// ANTS-6642 — the verb never opens a FIFO: opening one blocks the MCP worker
// until a writer appears. A FIFO `cmake_path` refuses bad_path; a FIFO `path`
// is answered without reading it. Each call runs in a child, so pre-fix code
// fails at the deadline.
#include "remotecontrol.h"
#include "../../_support/bounded_child.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

#include <sys/stat.h>

TEST(BuildTargetFor, Ants6642FifoIsNeverOpened) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QDir root(tmp.path());
    ASSERT_TRUE(root.mkpath(QStringLiteral("src")));
    {
        QFile cm(root.filePath(QStringLiteral("CMakeLists.txt")));
        ASSERT_TRUE(cm.open(QIODevice::WriteOnly));
        cm.write("add_executable(app src/main.cpp)\n");
    }
    for (const char *name : {"pipe.cmake", "src/pipe.cpp"})
        ASSERT_EQ(::mkfifo(QFile::encodeName(root.filePath(QString::fromLatin1(name)))
                               .constData(), 0600), 0) << name;
    RemoteControl rc(nullptr);

    QJsonObject cmakeReq;
    cmakeReq[QStringLiteral("caller_cwd")] = tmp.path();
    cmakeReq[QStringLiteral("path")]       = QStringLiteral("src/main.cpp");
    cmakeReq[QStringLiteral("cmake_path")] = QStringLiteral("pipe.cmake");
    EXPECT_EQ(ants_test::runInChildWithin(10000, [&] {
        return rc.cmdBuildTargetFor(cmakeReq).object()
                       .value(QStringLiteral("code")).toString()
                   == QStringLiteral("bad_path") ? 0 : 1;
    }), 0) << "-1: blocked opening a FIFO cmake_path; 1: it did not refuse bad_path";

    QJsonObject pathReq;
    pathReq[QStringLiteral("caller_cwd")] = tmp.path();
    pathReq[QStringLiteral("path")]       = QStringLiteral("src/pipe.cpp");
    EXPECT_EQ(ants_test::runInChildWithin(10000, [&] {
        return rc.cmdBuildTargetFor(pathReq).object()
                   .value(QStringLiteral("ok")).toBool() ? 0 : 1;
    }), 0) << "-1: blocked opening a FIFO path; 1: the call did not answer ok";
}

// ANTS-7441 (F435) — parse() walks commands(), so a quoted # is not a comment
// and a quoted paren does not end the call early.
TEST(BuildTargetFor, QuotedHashAndParenStayInsideTheCall) {
    const QString cm = QStringLiteral(
        "add_library(mylib STATIC\n"
        "    \"src/a#b.cpp\" \"x)y\"\n"
        "    src/c.cpp # trailing comment src/ignored.cpp\n"
        ")\n");
    const auto ts = BuildTargets::parse(cm);
    ASSERT_EQ(ts.size(), 1);
    EXPECT_EQ(ts.first().sources,
              (QStringList{QStringLiteral("src/a#b.cpp"),
                           QStringLiteral("src/c.cpp")}));
}

// ANTS-5421 — paths[] answers several files in one call, each entry the reply
// its path gets alone.
TEST(BuildTargetFor, Ants5421PathsAnswersEachPath) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QFile cm(QDir(tmp.path()).filePath(QStringLiteral("CMakeLists.txt")));
    ASSERT_TRUE(cm.open(QIODevice::WriteOnly));
    cm.write("add_executable(app src/main.cpp)\nadd_library(core src/core.cpp)\n");
    cm.close();
    RemoteControl rc(nullptr);
    const auto call = [&](const char *key, const QJsonValue &v) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = tmp.path();
        req[QLatin1String(key)]           = v;
        return rc.cmdBuildTargetFor(req).object();
    };
    const QStringList paths{QStringLiteral("src/main.cpp"), QStringLiteral("src/core.cpp"),
                            QStringLiteral("src/none.h"), QStringLiteral("../out.cpp")};
    const QJsonObject r = call("paths", QJsonArray::fromStringList(paths));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool())
        << r.value(QStringLiteral("error")).toString().toStdString();
    const QJsonArray files = r.value(QStringLiteral("files")).toArray();
    ASSERT_EQ(files.size(), paths.size());
    EXPECT_EQ(r.value(QStringLiteral("count")).toInt(), int(paths.size()));
    for (int i = 0; i < paths.size(); ++i)
        EXPECT_EQ(files.at(i).toObject(), call("path", paths.at(i))) << i;
    EXPECT_EQ(files.at(1).toObject().value(QStringLiteral("targets")).toArray()
                  .first().toObject().value(QStringLiteral("name")).toString(),
              QStringLiteral("core"));
    EXPECT_FALSE(files.at(3).toObject().value(QStringLiteral("ok")).toBool());

    // The CMake file is read once for the call, so a bad one refuses the call.
    QJsonObject noCmake{{QStringLiteral("caller_cwd"), tmp.path()},
                        {QStringLiteral("cmake_path"), QStringLiteral("absent.txt")},
                        {QStringLiteral("paths"), QJsonArray::fromStringList(paths)}};
    EXPECT_EQ(rc.cmdBuildTargetFor(noCmake).object().value(QStringLiteral("code")).toString(),
              QStringLiteral("not_found"));

    // An empty, mistyped or over-long paths refuses, and so does sending both.
    QJsonArray many;
    for (int i = 0; i < 101; ++i) many.append(QStringLiteral("src/main.cpp"));
    for (const QJsonValue &bad : {QJsonValue(QJsonArray{}), QJsonValue(QStringLiteral("a")),
                                  QJsonValue(QJsonArray{1}), QJsonValue(many)})
        EXPECT_EQ(call("paths", bad).value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"));
    QJsonObject both;
    both[QStringLiteral("caller_cwd")] = tmp.path();
    both[QStringLiteral("path")]       = paths.first();
    both[QStringLiteral("paths")]      = QJsonArray{paths.first()};
    EXPECT_EQ(rc.cmdBuildTargetFor(both).object().value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_op_combo"));
}
