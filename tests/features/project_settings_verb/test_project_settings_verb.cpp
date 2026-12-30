// Feature-conformance test for ANTS-2161 — the layout detector + the
// project_settings verb's pure helpers (ProjectSettings::detect /
// ProjectSettings::applyWrite). Behavioural invariants drive the pure
// helpers against QTemporaryDir fixtures; verb-layer + wiring invariants
// source-scrape the handler/registration. See spec.md + docs/specs/ANTS-2161-auto-detect-non-standard-layout.md.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include "codebaseindex.h"
#include "fileturn.h"
#include "projectsettings.h"
#include "remotecontrol.h"

#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include "../../_support/testfiles.h"

#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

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
QString cFile(const QString &fn) {
    return QStringLiteral("int %1(int n) { return n + 1; }\n").arg(fn);
}
QString canon(const QTemporaryDir &d) {
    return QFileInfo(d.path()).canonicalFilePath();
}
QJsonObject jobj(std::initializer_list<std::pair<QString, QJsonValue>> kv) {
    QJsonObject o;
    for (const auto &p : kv) o[p.first] = p.second;
    return o;
}

}  // namespace

// INV-1 — standard src/ layout, no settings file → no suggestion.
TEST(ProjectSettingsVerb, StandardLayoutNoSuggestion) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    writeFile(root + "/src/b.c", cFile("b"));
    writeFile(root + "/tests/t.c", cFile("t"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_FALSE(s.present);
    EXPECT_FALSE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.reason.isEmpty());   // ANTS-3369 (INV-15): reason always set
    // INV-16: no-override path echoes whichever of src/tests hold source.
    ASSERT_TRUE(s.wouldUseRoots.has_value());
    EXPECT_TRUE(s.wouldUseRoots->contains(QStringLiteral("src")));
    EXPECT_TRUE(s.wouldUseRoots->contains(QStringLiteral("tests")));
}

// INV-2 — an existing settings file → present:true, no walk, no suggestion.
TEST(ProjectSettingsVerb, ConfiguredProjectShortCircuits) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));   // misplaced layout …
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[\"engine\"]}\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_TRUE(s.present);
    EXPECT_FALSE(s.sourceRoots.has_value());   // … but never second-guessed
    EXPECT_FALSE(s.reason.isEmpty());          // ANTS-3369 (INV-15): present branch
    // INV-16: present:true echoes the file's declared source_roots.
    ASSERT_TRUE(s.wouldUseRoots.has_value());
    EXPECT_EQ(*s.wouldUseRoots, QStringList{QStringLiteral("engine")});
}

// INV-3 — misplaced layout (code under engine/, no src/) → suggest engine.
TEST(ProjectSettingsVerb, MisplacedLayoutSuggestsSubdir) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));
    writeFile(root + "/engine/b.c", cFile("b"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral("engine")});
    EXPECT_EQ(s.defaultSourceCount, 0);
    EXPECT_EQ(s.totalSourceCount, 2);
    EXPECT_FALSE(s.reason.isEmpty());
}

// INV-4 — op:set writes a file that load() reads back, mode 0644.
TEST(ProjectSettingsVerb, WriteRoundTripWorldReadable) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));

    RemoteControl rc(nullptr);
    const QJsonObject env = rc.cmdProjectSettings(jobj(
        {{QStringLiteral("caller_cwd"), root},
         {QStringLiteral("op"), QStringLiteral("set")},
         {QStringLiteral("source_roots"), QJsonArray{QStringLiteral("engine")}}})).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();

    const QString path = root + "/.ants/project.json";
    const ProjectSettings::Settings loaded = ProjectSettings::load(root);
    ASSERT_TRUE(loaded.sourceRoots.has_value());
    EXPECT_EQ(*loaded.sourceRoots, QStringList{QStringLiteral("engine")});
    const QFileDevice::Permissions p = QFile(path).permissions();
    EXPECT_TRUE(p.testFlag(QFileDevice::ReadOther));   // world-readable
    EXPECT_TRUE(p.testFlag(QFileDevice::ReadGroup));
}

// INV-7 — set merges, preserving keys it didn't touch incl. unknown ones.
TEST(ProjectSettingsVerb, MergePreservesUnknownKeys) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/a/x.c", cFile("x"));
    writeFile(root + "/docs/readme.md", QStringLiteral("# d\n"));

    const QJsonObject existing = jobj({
        {QStringLiteral("docs_dir"), QStringLiteral("docs")},
        {QStringLiteral("future_key"), 1}});
    QString ec, ek, ev;
    const auto merged = ProjectSettings::applyWrite(
        existing, jobj({{QStringLiteral("source_roots"),
                         QJsonArray{QStringLiteral("a")}}}),
        root, &ec, &ek, &ev);
    ASSERT_TRUE(merged.has_value());
    EXPECT_TRUE(merged->contains(QStringLiteral("source_roots")));
    EXPECT_EQ(merged->value(QStringLiteral("docs_dir")).toString(),
              QStringLiteral("docs"));
    EXPECT_EQ(merged->value(QStringLiteral("future_key")).toInt(), 1);   // forward-compat
}

// INV-27 (ANTS-6509) — a write whose file would exceed
// ProjectSettings::kMaxFileBytes is refused, since load() would treat that
// file as malformed and drop every setting in it.
TEST(ProjectSettingsVerb, Ants6509WriteOverTheSizeLimitIsRefused) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    const QString big(int(ProjectSettings::kMaxFileBytes), QLatin1Char('n'));
    QString ec, ek, ev;
    const auto merged = ProjectSettings::applyWrite(
        QJsonObject{}, jobj({{QStringLiteral("_comment"), big}}), root, &ec, &ek, &ev);
    EXPECT_FALSE(merged.has_value()) << "a file load() would refuse was accepted";
    EXPECT_EQ(ec, QStringLiteral("bad_args"));

    const auto small = ProjectSettings::applyWrite(
        QJsonObject{}, jobj({{QStringLiteral("_comment"), QStringLiteral("why")}}),
        root, &ec, &ek, &ev);
    EXPECT_TRUE(small.has_value()) << "a small write must still pass";
}

// INV-8 — a null value removes a key; a null-only call on an absent key is a
// valid no-op (returns an object, never bad_args).
TEST(ProjectSettingsVerb, NullClearsAndNullOnlyIsNoOp) {
    QTemporaryDir dir;
    const QString root = canon(dir);

    QString ec, ek, ev;
    const auto cleared = ProjectSettings::applyWrite(
        jobj({{QStringLiteral("docs_dir"), QStringLiteral("docs")}}),
        jobj({{QStringLiteral("docs_dir"), QJsonValue::Null}}),
        root, &ec, &ek, &ev);
    ASSERT_TRUE(cleared.has_value());
    EXPECT_FALSE(cleared->contains(QStringLiteral("docs_dir")));   // removed

    const auto noop = ProjectSettings::applyWrite(
        QJsonObject{},
        jobj({{QStringLiteral("docs_dir"), QJsonValue::Null}}),
        root, &ec, &ek, &ev);
    ASSERT_TRUE(noop.has_value());                                 // not bad_args
    EXPECT_FALSE(noop->contains(QStringLiteral("docs_dir")));
}

// INV-9 — write-time validation: escape/absent + wrong-type → bad_path;
// wrong-shape (non-array) → bad_args; the merge never writes on failure.
TEST(ProjectSettingsVerb, WriteTimeValidation) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));   // src/ exists (a dir)

    QString ec, ek, ev;
    // Absent dir → bad_path.
    EXPECT_FALSE(ProjectSettings::applyWrite(
        QJsonObject{}, jobj({{QStringLiteral("source_roots"),
                              QJsonArray{QStringLiteral("nope")}}}),
        root, &ec, &ek, &ev).has_value());
    EXPECT_EQ(ec, QStringLiteral("bad_path"));
    EXPECT_EQ(ek, QStringLiteral("source_roots"));

    // A dir where a FILE is expected → bad_path.
    EXPECT_FALSE(ProjectSettings::applyWrite(
        QJsonObject{}, jobj({{QStringLiteral("roadmap"), QStringLiteral("src")}}),
        root, &ec, &ek, &ev).has_value());
    EXPECT_EQ(ec, QStringLiteral("bad_path"));

    // Wrong shape (string, not array) → bad_args.
    EXPECT_FALSE(ProjectSettings::applyWrite(
        QJsonObject{}, jobj({{QStringLiteral("source_roots"), QStringLiteral("src")}}),
        root, &ec, &ek, &ev).has_value());
    EXPECT_EQ(ec, QStringLiteral("bad_args"));

    // Root escape → bad_path.
    EXPECT_FALSE(ProjectSettings::applyWrite(
        QJsonObject{}, jobj({{QStringLiteral("docs_dir"), QStringLiteral("../escape")}}),
        root, &ec, &ek, &ev).has_value());
    EXPECT_EQ(ec, QStringLiteral("bad_path"));
}

// INV-11 — the walk skips noise dirs; node_modules neither suggested nor
// counted toward the total.
TEST(ProjectSettingsVerb, NoiseDirsSkipped) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));
    for (int i = 0; i < 10; ++i)   // more JS files than engine has .c
        writeFile(root + QStringLiteral("/node_modules/m%1.js").arg(i),
                  QStringLiteral("function f%1(){}\n").arg(i));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral("engine")});
    EXPECT_EQ(s.totalSourceCount, 1);   // node_modules excluded from the total
}

// INV-12 (amended ANTS-3390) — source at the repo root with NO subdir now
// yields a whole-root ["."] suggestion (was: no suggestion). ["."] is the
// degenerate rootLevel>0 case of INV-17; it lets codebase_index reach the
// depth-0 files that a subdirs-only suggestion could never index.
TEST(ProjectSettingsVerb, RepoRootSourceSuggestsWholeRoot) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/a.c", cFile("a"));
    writeFile(root + "/b.c", cFile("b"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral(".")});
    EXPECT_EQ(s.totalSourceCount, 2);
    EXPECT_FALSE(s.reason.isEmpty());
}

// INV-24 (ANTS-4963) — a one-file tool shipped as an executable with no
// extension is source when its shebang names Python or a shell. Without the
// execute bit, or without a shebang, the same file is data.
namespace {
void writeExecutable(const QString &path, const QString &content) {
    writeFile(path, content);
    ASSERT_TRUE(QFile::setPermissions(
        path, QFile::permissions(path) | QFileDevice::ExeOwner));
}
}  // namespace

TEST(ProjectSettingsVerb, Inv24ExtensionlessShebangScriptCounts) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeExecutable(root + "/demoreel",
                    QStringLiteral("#!/usr/bin/env python3\ndef main():\n    pass\n"));
    writeFile(root + "/NOTES", QStringLiteral("#!/usr/bin/env python3\n"));
    writeExecutable(root + "/blob", QStringLiteral("no shebang here\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_EQ(s.totalSourceCount, 1);
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral(".")});
}

TEST(ProjectSettingsVerb, Inv24IndexAdmitsExtensionlessShebangScript) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeExecutable(root + "/src/tool", QStringLiteral("#!/bin/sh\necho hi\n"));
    writeFile(root + "/src/data", QStringLiteral("#!/bin/sh\n"));

    const CodebaseIndex::Index idx = CodebaseIndex::build(root, 0);
    QStringList paths;
    for (const CodebaseIndex::FileEntry &fe : idx.files) paths << fe.path;
    EXPECT_EQ(paths, QStringList{QStringLiteral("src/tool")});
}

// INV-14 — ANTS-3369: on a miss with NO root source (rootLevel==0), suggest
// ALL first-party source subdirs (not a dominant-cover subset), sorted count
// desc / name asc. Pure-subdir spread here (no root file) so the rootLevel==0
// branch is exercised — a miss WITH root source is INV-17's ["."] case.
TEST(ProjectSettingsVerb, MissSuggestsAllSourceSubdirs) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/app/a.c", cFile("a"));      // subdir (no root file)
    writeFile(root + "/engine/b.c", cFile("b"));   // subdir

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_EQ(s.defaultSourceCount, 0);   // a miss …
    ASSERT_TRUE(s.sourceRoots.has_value());  // … all subdirs suggested
    EXPECT_EQ(*s.sourceRoots,
              (QStringList{QStringLiteral("app"), QStringLiteral("engine")}));
    EXPECT_EQ(s.totalSourceCount, 2);
    EXPECT_FALSE(s.reason.isEmpty());
}

// ANTS-5668 — a fresh skeleton: src/ exists but holds no source yet, and the
// only counted source is helper scripts. src/ is where the code will go, so it
// leads the suggestion; the scripts stay covered beside it.
TEST(ProjectSettingsVerb, Ants5668EmptySrcLeadsTheSuggestion) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/.gitkeep", QString());
    writeFile(root + "/scripts/a.sh", QStringLiteral("#!/bin/sh\necho a\n"));
    writeFile(root + "/scripts/b.sh", QStringLiteral("#!/bin/sh\necho b\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.sourceRoots.has_value()) << s.reason.toStdString();
    EXPECT_EQ(*s.sourceRoots,
              (QStringList{QStringLiteral("src"), QStringLiteral("scripts")}));
    EXPECT_FALSE(s.reason.isEmpty());
}

// INV-17 (ANTS-3390) — a miss with source loose AT the repo root (rootLevel>0)
// suggests the whole-root ["."] walk, which subsumes both the depth-0 files
// and the subdir library in one entry (the RetroArch-class layout). Takes the
// rootLevel>0 branch, mutually exclusive with INV-14's subdir list.
TEST(ProjectSettingsVerb, MissWithRootSourceSuggestsWholeRoot) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/retroarch.c", cFile("retroarch"));    // loose at the root
    writeFile(root + "/libretro-common/x.c", cFile("x"));    // subdir library

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_EQ(s.defaultSourceCount, 0);   // a miss
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral(".")});
    EXPECT_EQ(s.totalSourceCount, 2);
    EXPECT_FALSE(s.reason.isEmpty());
}

// INV-17 (ANTS-6668) — root source still counts when the subdirectory walk
// spends the whole file budget (kDetectFileCeiling, 20000). Pre-fix the root
// listing was skipped at budget 0, so rootLevel stayed 0 and the miss
// suggested ["lib"], leaving main.c out of the index.
TEST(ProjectSettingsVerb, Ants6668RootSourceCountsPastTheBudget) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/main.c", cFile("main"));
    ASSERT_TRUE(QDir().mkpath(root + "/lib"));
    for (int i = 0; i < 20000; ++i) {
        QFile f(root + QStringLiteral("/lib/f%1.c").arg(i));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    }

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_EQ(s.defaultSourceCount, 0);   // a miss
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral(".")});
    EXPECT_EQ(s.totalSourceCount, 20001);
}

// INV-15 — ANTS-3369: detect() always sets a non-empty reason even when
// there is no suggestion (empty repo here; the present / no-override
// branches are covered by INV-2 / INV-1). nullopt sourceRoots — not an
// empty reason — is the "no suggestion" signal.
TEST(ProjectSettingsVerb, AlwaysSetsReasonEmptyRepo) {
    QTemporaryDir dir;
    const QString root = canon(dir);   // no source files at all
    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_FALSE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.reason.isEmpty());
}

// INV-16 — ANTS-3369: `excluded` echoes the skipped noise/vendored dirs
// (present on disk, minus dot-dirs) by name — covering a plain vendored
// name AND the *-deps suffix rule. (The present:true → wouldUseRoots echo
// is asserted in INV-2.)
TEST(ProjectSettingsVerb, ExcludedEchoesVendoredDirs) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));
    for (int i = 0; i < 5; ++i)   // a plain vendored name
        writeFile(root + QStringLiteral("/node_modules/m%1.js").arg(i),
                  QStringLiteral("function f%1(){}\n").arg(i));
    writeFile(root + "/mingw-deps/SDL2/x.c", cFile("x"));   // the *-deps suffix rule

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_TRUE(s.excluded.contains(QStringLiteral("node_modules")));
    EXPECT_TRUE(s.excluded.contains(QStringLiteral("mingw-deps")));
    // engine/ is first-party → suggested, not excluded.
    EXPECT_FALSE(s.excluded.contains(QStringLiteral("engine")));
}

// INV-19 (ANTS-3588) — a source_roots suggestion (misplaced layout) also
// proposes the conventional aux layout keys present on disk, so one op:init
// writes the whole block. engine/ holds 2 .c files (a miss: defaultSourceCount
// 1 < kMissRatio*3); the .md / root files are not indexable so docs/ is never
// proposed as a source subdir.
TEST(ProjectSettingsVerb, MisplacedLayoutProposesAuxKeys) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));
    writeFile(root + "/engine/b.c", cFile("b"));
    writeFile(root + "/tests/t.c", cFile("t"));
    writeFile(root + "/docs/x.md", QStringLiteral("# d\n"));
    writeFile(root + "/docs/specs/s.md", QStringLiteral("# s\n"));
    writeFile(root + "/ROADMAP.md", QStringLiteral("# r\n"));
    writeFile(root + "/CHANGELOG.md", QStringLiteral("# c\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral("engine")});  // docs/ NOT a source subdir
    ASSERT_TRUE(s.testRoots.has_value());
    EXPECT_EQ(*s.testRoots, QStringList{QStringLiteral("tests")});
    ASSERT_TRUE(s.docsDir.has_value());
    EXPECT_EQ(*s.docsDir, QStringLiteral("docs"));
    ASSERT_TRUE(s.specsDir.has_value());
    EXPECT_EQ(*s.specsDir, QStringLiteral("docs/specs"));
    ASSERT_TRUE(s.roadmap.has_value());
    EXPECT_EQ(*s.roadmap, QStringLiteral("ROADMAP.md"));
    ASSERT_TRUE(s.changelog.has_value());
    EXPECT_EQ(*s.changelog, QStringLiteral("CHANGELOG.md"));
}

// INV-19 negative — a standard layout makes no suggestion, so NO aux key is
// proposed even when CHANGELOG.md is present (the ride-along requires a
// source_roots suggestion).
TEST(ProjectSettingsVerb, StandardLayoutProposesNoAuxKeys) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    writeFile(root + "/src/b.c", cFile("b"));
    writeFile(root + "/tests/t.c", cFile("t"));
    writeFile(root + "/CHANGELOG.md", QStringLiteral("# c\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_FALSE(s.sourceRoots.has_value());   // default walk covers → no suggestion
    // INV-21 (ANTS-4093) — but the aux keys ARE proposed here now. They used
    // to ride along on a source_roots suggestion only, so this project got a
    // reply about source_roots and nothing else while five keys sat
    // undeclared and unmentioned.
    EXPECT_TRUE(s.testRoots.has_value());
    EXPECT_EQ(s.changelog.value_or(QString()), QStringLiteral("CHANGELOG.md"))
        << "CHANGELOG.md is on disk and undeclared — say so";
    EXPECT_FALSE(s.docsDir.has_value());       // no docs/ in this fixture
    EXPECT_FALSE(s.specsDir.has_value());
    EXPECT_FALSE(s.roadmap.has_value());
    // …and the verdict names what it is about.
    EXPECT_TRUE(s.reason.contains(QStringLiteral("no source_roots override needed")))
        << "\"no override needed\" was only ever true of source_roots";
}

// ANTS-4815 — a recognised key with no declaration is split by whether the
// caller can act on it. op:set refuses a path that is not on disk, so before
// the split a project that legitimately keeps no docs/ or docs/specs carried
// those keys in `undeclared[]` forever, clearable only by creating
// directories it did not want. That is indistinguishable from a genuine
// to-do, so the array as a whole became ignorable.
TEST(ProjectSettingsVerb, Ants4815UndeclaredSplitsOnActionability) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    writeFile(root + "/CHANGELOG.md", QStringLiteral("# c\n"));
    // Deliberately absent: docs/, docs/specs/, ROADMAP.md, tests/.

    static const QStringList kKeys = {
        QStringLiteral("source_roots"), QStringLiteral("test_roots"),
        QStringLiteral("docs_dir"), QStringLiteral("specs_dir"),
        QStringLiteral("roadmap"), QStringLiteral("changelog")};

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    const ProjectSettings::UndeclaredSplit split =
        ProjectSettings::splitUndeclared(root, s, kKeys, QStringList{});

    // On disk, so op:set would accept a declaration for these.
    EXPECT_TRUE(split.undeclared.contains(QStringLiteral("changelog")))
        << "CHANGELOG.md exists — declaring it is actionable";
    EXPECT_TRUE(split.undeclared.contains(QStringLiteral("source_roots")))
        << "src/ exists — declaring source_roots is actionable";

    // Not on disk: op:set refuses bad_path, so these are not a to-do list.
    EXPECT_TRUE(split.unavailable.contains(QStringLiteral("docs_dir")));
    EXPECT_TRUE(split.unavailable.contains(QStringLiteral("specs_dir")));
    EXPECT_TRUE(split.unavailable.contains(QStringLiteral("roadmap")));
    EXPECT_TRUE(split.unavailable.contains(QStringLiteral("test_roots")));

    // The partition is exactly the undeclared set — nothing invented, nothing
    // dropped, and no key in both halves.
    EXPECT_EQ(split.undeclared.size() + split.unavailable.size(), kKeys.size());
    for (const QString &k : split.undeclared)
        EXPECT_FALSE(split.unavailable.contains(k)) << k.toStdString();

    // A declared key appears in neither half.
    const ProjectSettings::UndeclaredSplit declaredOut =
        ProjectSettings::splitUndeclared(
            root, s, kKeys, QStringList{QStringLiteral("changelog")});
    EXPECT_FALSE(declaredOut.undeclared.contains(QStringLiteral("changelog")));
    EXPECT_FALSE(declaredOut.unavailable.contains(QStringLiteral("changelog")));
}

// ANTS-4815 — detect returns early on a configured project (INV-2) having
// proposed no aux keys at all, so classifying from the Suggestion alone would
// call every key unavailable there. The split probes the conventional path as
// well, which is what keeps that case honest.
TEST(ProjectSettingsVerb, Ants4815ConfiguredProjectStillSeesPathsOnDisk) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    writeFile(root + "/docs/x.md", QStringLiteral("# x\n"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"source_roots\": [\"src\"]}\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.present) << "fixture must take the configured short-circuit";
    ASSERT_FALSE(s.docsDir.has_value())
        << "the short-circuit proposes nothing — that is the trap being tested";

    const ProjectSettings::UndeclaredSplit split = ProjectSettings::splitUndeclared(
        root, s, QStringList{QStringLiteral("docs_dir"), QStringLiteral("roadmap")},
        QStringList{});
    EXPECT_TRUE(split.undeclared.contains(QStringLiteral("docs_dir")))
        << "docs/ is on disk, so declaring docs_dir is actionable";
    EXPECT_TRUE(split.unavailable.contains(QStringLiteral("roadmap")))
        << "no ROADMAP.md in this fixture";
}

// INV-22 (ANTS-4092) — a gitignored top-level dir is excluded from the walk
// rather than ranked as a source_root. Pre-fix, detect ignored .gitignore
// entirely while workspace_search defaults to respect_gitignore:true, so on a
// repo with no src/ — where the default walk indexes 0 files and detect is at
// its most confident — a state directory won.
TEST(ProjectSettingsVerb, Inv22GitignoredDirsExcluded) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));
    writeFile(root + "/engine/b.c", cFile("b"));
    writeFile(root + "/state/x.c", cFile("x"));
    writeFile(root + "/state/y.c", cFile("y"));
    writeFile(root + "/state/z.c", cFile("z"));
    writeFile(root + "/.gitignore", QStringLiteral("state/\n"));

    // Without a git repo the probe is a no-op, so `state` still ranks — which
    // is also the documented fallback when git is unavailable.
    const ProjectSettings::Suggestion before = ProjectSettings::detect(root);
    ASSERT_TRUE(before.sourceRoots.has_value());
    EXPECT_TRUE(before.sourceRoots->contains(QStringLiteral("state")))
        << "no repo → no ignore data → pre-4092 behaviour";

    QProcess git;
    git.setWorkingDirectory(root);
    git.start(QStringLiteral("git"), {QStringLiteral("init"), QStringLiteral("-q")});
    if (!git.waitForFinished(10000) || git.exitCode() != 0)
        GTEST_SKIP() << "git unavailable — the fallback leg above still ran";

    // A `git` first on PATH that logs its arguments, then runs the real one.
    QTemporaryDir bin;
    const QString log = bin.filePath(QStringLiteral("calls"));
    writeFile(bin.filePath(QStringLiteral("git")),
              QStringLiteral("#!/bin/sh\necho \"$@\" >> '%1'\nexec '%2' \"$@\"\n")
                  .arg(log, QStandardPaths::findExecutable(QStringLiteral("git"))));
    ASSERT_TRUE(QFile::setPermissions(bin.filePath(QStringLiteral("git")),
                                      QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    ants_test::XdgGuard env;
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    QFile calls(log);
    ASSERT_TRUE(calls.open(QIODevice::ReadOnly)) << "the logging git never ran";
    EXPECT_EQ(calls.readAll().count("check-ignore"), 1)
        << "INV-22: git is asked about ignored folders once, not once a folder";
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.sourceRoots->contains(QStringLiteral("state")))
        << "a gitignored dir must not be suggested as a source_root";
    EXPECT_TRUE(s.sourceRoots->contains(QStringLiteral("engine")));
    EXPECT_TRUE(s.excluded.contains(QStringLiteral("state")))
        << "and the caller is told what was discounted";
    // The ignored files are not counted either — they were never walked.
    EXPECT_EQ(s.totalSourceCount, 2);
}

// INV-22 (ANTS-8094) — an ignored folder is recognised whatever its name.
// Without -z git prints a non-ASCII name quoted, and it matched no folder.
TEST(ProjectSettingsVerb, Ants8094IgnoredFolderWithAnAccentIsExcluded) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    const QString odd = QString::fromUtf8("donn\303\251es");
    writeFile(root + "/engine/a.c", cFile("a"));
    writeFile(root + "/" + odd + "/x.c", cFile("x"));
    writeFile(root + "/" + odd + "/y.c", cFile("y"));
    writeFile(root + "/.gitignore", odd + QStringLiteral("/\n"));
    QProcess git;
    git.setWorkingDirectory(root);
    git.start(QStringLiteral("git"), {QStringLiteral("init"), QStringLiteral("-q")});
    if (!git.waitForFinished(10000) || git.exitCode() != 0) GTEST_SKIP() << "git unavailable";
    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.sourceRoots->contains(odd));
    EXPECT_TRUE(s.excluded.contains(odd));
}

// INV-5 / INV-6 / INV-10 / INV-13 — verb-layer + registration wiring
// (source-grep; the verb glue isn't unit-testable without RemoteControl).
// INV-20 (ANTS-3705) — op:detect echoes the CURRENT declaration, so the six
// keys can be inspected without a native Read of .ants/project.json. It reads
// the stored file rather than ProjectSettings::load(), because load() drops an
// entry whose path no longer resolves — the very state `declared_missing`
// exists to name.
TEST(ProjectSettingsVerb, Inv20DetectEchoesDeclaration) {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string ci = ants_test::slurpClaudeIntegration();

    EXPECT_TRUE(ants_test::contains(rc, "\"declared\""));
    EXPECT_TRUE(ants_test::contains(rc, "\"declared_missing\""));
    // Existence is judged with the same anchor check the loader uses, so the
    // echo and the drop cannot disagree.
    EXPECT_TRUE(ants_test::contains(rc, "PathValidation::isInsideProject(rootCanonical, abs)"));
    // Documented on the verb, else a caller never learns the field is there.
    EXPECT_TRUE(ants_test::contains(ci, "declared_missing"));

    // INV-21 (ANTS-4093) — `undeclared[]` names every recognised key with no
    // declaration, and the description says detect covers all six keys. A
    // reply that lists only what IS set is what got read as "nothing to do".
    EXPECT_TRUE(ants_test::contains(rc, "\"undeclared\""));
    EXPECT_TRUE(ants_test::contains(ci, "detect suggests ALL SIX recognised keys"));
    // INV-22 (ANTS-4092) — the gitignore probe, and its documentation.
    EXPECT_TRUE(ants_test::contains(ants_test::slurpFile(srcPath("src/projectsettings.cpp")),
                    "check-ignore"));
    EXPECT_TRUE(ants_test::contains(ci, "gitignored directories are excluded"));
}

TEST(ProjectSettingsVerb, VerbAndRegistrationWiring) {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const std::string mw = ants_test::slurpMainWindow();

    // INV-13 — Required contract registered in callerCwdContractFor(), and
    // registered as a tool provider; the write target is .ants/project.json.
    EXPECT_TRUE(ants_test::contains(ci, "if (toolName == QStringLiteral(\"project_settings\"))"));
    EXPECT_TRUE(ants_test::contains(ci, "C::Required"));
    EXPECT_TRUE(ants_test::contains(mw, "registerToolProvider(\"project_settings\""));
    EXPECT_TRUE(ants_test::contains(rc, "/.ants/project.json"));

}

// INV-5 / INV-6 / INV-10 / set's no-key guard: one call per refusal branch.
TEST(ProjectSettingsVerb, InitAndSetRefusals) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    const auto call = [&](const char *op, const QString &note = QString()) {
        RemoteControl remote(nullptr);
        QJsonObject req = jobj({{QStringLiteral("caller_cwd"), root},
                                {QStringLiteral("op"), QString::fromLatin1(op)}});
        if (!note.isEmpty()) req[QStringLiteral("not_a_key")] = note;
        return remote.cmdProjectSettings(req).object();
    };
    const auto code = [](const QJsonObject &o) {
        return o.value(QStringLiteral("code")).toString().toStdString();
    };

    // A standard layout: init has nothing to write.
    const QJsonObject nothing = call("init");
    EXPECT_TRUE(nothing.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(nothing).toJson().toStdString();
    EXPECT_FALSE(nothing.value(QStringLiteral("written")).toBool(true));
    EXPECT_FALSE(QFileInfo::exists(root + "/.ants/project.json"));

    EXPECT_EQ(code(call("set", QStringLiteral("x"))), "bad_args");

    writeFile(root + "/.ants/project.json", QStringLiteral("{}\n"));
    EXPECT_EQ(code(call("init")), "settings_exists");

    writeFile(root + "/.ants/project.json", QStringLiteral("not json"));
    EXPECT_EQ(code(call("set")), "unrecognised_format");
}

// ANTS-4648 — the present:true path returns before the walk (INV-2), so the
// two counts were never taken. Reporting 0 there is a measurement of nothing,
// and a session reading it "fixes" a declaration that was already right.
TEST(ProjectSettingsVerb, Ants4648ConfiguredProjectMarksCountsUncomputed) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));
    writeFile(root + "/engine/b.c", cFile("b"));
    const QString settings = root + "/.ants/project.json";
    writeFile(settings, QStringLiteral("{\"source_roots\":[\".\"]}\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.present);
    EXPECT_FALSE(s.countsComputed)
        << "no walk ran, so the counts carry no measurement";

    // The contrast is the same tree with the short-circuit removed: identical
    // files, and now the counts mean something.
    ASSERT_TRUE(QFile::remove(settings));
    const ProjectSettings::Suggestion w = ProjectSettings::detect(root);
    ASSERT_FALSE(w.present);
    EXPECT_TRUE(w.countsComputed);
    EXPECT_EQ(w.totalSourceCount, 2);
}

// ANTS-4648 (verb layer) — the envelope is where the zero was read. Absent
// reads as not-computed, which is what `compact:true` already does for empties;
// `counts_computed` is always present so absence is never ambiguous.
TEST(ProjectSettingsVerb, Ants4648DetectOmitsUncomputedCounts) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/a.c", cFile("a"));
    writeFile(root + "/engine/b.c", cFile("b"));
    const QString settings = root + "/.ants/project.json";
    writeFile(settings, QStringLiteral("{\"source_roots\":[\".\"]}\n"));

    RemoteControl rc(nullptr, nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["op"] = "detect";

    const QJsonObject skipped =
        rc.cmdProjectSettings(req).object().value("suggestion").toObject();
    ASSERT_FALSE(skipped.isEmpty());
    ASSERT_TRUE(skipped.contains("counts_computed"));
    EXPECT_FALSE(skipped.value("counts_computed").toBool());
    EXPECT_FALSE(skipped.contains("default_source_count"))
        << "a count nobody took must not be emitted as 0";
    EXPECT_FALSE(skipped.contains("total_source_count"));

    ASSERT_TRUE(QFile::remove(settings));
    const QJsonObject walked =
        rc.cmdProjectSettings(req).object().value("suggestion").toObject();
    EXPECT_TRUE(walked.value("counts_computed").toBool());
    EXPECT_EQ(walked.value("total_source_count").toInt(), 2);
}

// ---------------------------------------------------------------------------
// ANTS-4903 — op:"get", the read that is named like one.
//
// Reported by AI_Prompts. The verb took detect|init|set, and the standing
// project-layout instruction asks a session to answer "is .ants/project.json
// complete?" at orientation. The only route to that was op:"detect", whose
// name and documented purpose are to PROPOSE settings for a project that may
// have none — so every session paid a call it had to reason about before
// trusting, and one reading `detect` as write-shaped skips the check the
// instruction exists to force.
//
// The information was always reachable: detect echoes `declared`. This splits
// the read from the proposal, the way the other verbs do.

namespace {

QJsonObject settingsCall(const QString &root, const QString &op) {
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = op;
    return rc.cmdProjectSettings(req).object();
}

}  // namespace

// ANTS-5562 — a declared path that has gone is named by both reads.
TEST(ProjectSettingsVerb, DeclaredPathGoneFromDiskIsNamed) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/docs/readme.md", QStringLiteral("# d\n"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"docs_dir\": \"docs\"}\n"));
    ASSERT_TRUE(QDir(root + "/docs").removeRecursively());

    for (const char *op : {"detect", "get"}) {
        const QJsonObject env = settingsCall(root, QString::fromLatin1(op));
        EXPECT_TRUE(env.value(QStringLiteral("declared_missing")).toArray()
                        .contains(QStringLiteral("docs_dir: docs")))
            << op << ": " << QJsonDocument(env).toJson().toStdString();
    }
}

// INV-1 — op:"get" answers the question, and carries no proposal.
TEST(ProjectSettingsVerb, Ants4903GetIsTheRead) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    writeFile(root + "/CHANGELOG.md", QStringLiteral("# c\n"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\n  \"source_roots\": [\"src\"],\n"
                             "  \"changelog\": \"CHANGELOG.md\"\n}\n"));

    const QJsonObject env = settingsCall(root, QStringLiteral("get"));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();

    const QJsonObject declared =
        env.value(QStringLiteral("declared")).toObject();
    EXPECT_TRUE(declared.contains(QStringLiteral("source_roots")));
    EXPECT_TRUE(declared.contains(QStringLiteral("changelog")));

    // The three fields a caller acts on ride the read unchanged.
    EXPECT_TRUE(env.contains(QStringLiteral("undeclared"))
                || env.contains(QStringLiteral("unavailable")))
        << "the read must still say what is NOT declared";

    // ANTS-5562 — all three ride both ops as arrays, empty when nothing
    // applies, so absent never has to mean "not computed".
    for (const QString &op : {QStringLiteral("get"), QStringLiteral("detect")}) {
        const QJsonObject r = op == QLatin1String("get") ? env
                                                         : settingsCall(root, op);
        for (const char *k : {"undeclared", "unavailable", "declared_missing"})
            EXPECT_TRUE(r.value(QLatin1String(k)).isArray())
                << "op:" << op.toStdString() << " omits " << k;
        EXPECT_TRUE(r.value(QStringLiteral("declared_missing")).toArray().isEmpty())
            << "every declared path resolves here";
    }

    // And the proposal does not: that is what makes this a read.
    EXPECT_FALSE(env.contains(QStringLiteral("suggestion")))
        << "op:get must not carry detect's proposal — the `suggestion` block "
           "on an already-declared project is the noise this op removes";
    EXPECT_EQ(env.value(QStringLiteral("op")).toString(),
              QStringLiteral("get"))
        << "the reply must name the op it answered";
}

// INV-2 — op:"get" writes nothing, on a project that has no settings file.
// The op it replaces is read-only too; what changes is that the NAME says so.
TEST(ProjectSettingsVerb, Ants4903GetCreatesNothing) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));

    const QJsonObject env = settingsCall(root, QStringLiteral("get"));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(env.value(QStringLiteral("present")).toBool());
    EXPECT_FALSE(QFileInfo::exists(root + "/.ants/project.json"))
        << "a read must not create the file it reports on";
    // Nothing declared, so every recognised key is accounted for on one of
    // the two undeclared arms.
    EXPECT_FALSE(env.contains(QStringLiteral("declared")));
}

// INV-3 — the refusal names every op, so a caller that guessed one wrong is
// told what to reach for.
TEST(ProjectSettingsVerb, Ants4903RefusalNamesEveryOp) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));

    const QJsonObject env = settingsCall(root, QStringLiteral("fetch"));
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_mode"));   // ANTS-6771
    EXPECT_TRUE(env.value(QStringLiteral("error")).toString()
                    .contains(QStringLiteral("get")))
        << "the refusal must name the read op: "
        << env.value(QStringLiteral("error")).toString().toStdString();
}

// ANTS-4890 — op:set writes `spec_test_clause_coverage`, and refuses a
// non-bool. Without the verb passing the key on, the call would refuse
// "supply at least one of" and the switch could only be hand-written.
TEST(ProjectSettingsVerb, Ants4890SetWritesSpecTestClauseCoverage) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    RemoteControl rc(nullptr);
    const auto set = [&](const QJsonValue &value) {
        QJsonObject s;
        s[QStringLiteral("caller_cwd")] = root;
        s[QStringLiteral("op")]         = QStringLiteral("set");
        s[QStringLiteral("spec_test_clause_coverage")] = value;
        return rc.cmdProjectSettings(s).object();
    };
    const QJsonObject bad = set(QStringLiteral("yes"));
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));

    const QJsonObject ok = set(true);
    ASSERT_TRUE(ok.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(ok).toJson().toStdString();
    EXPECT_EQ(ProjectSettings::load(root).specTestClauseCoverage,
              std::optional<bool>(true));
}

// ANTS-5728 — op:set writes `claude_chrome` and refuses a non-bool, so
// claude-config can turn a project on without hand-editing its file.
TEST(ProjectSettingsVerb, Ants5728SetWritesClaudeChrome) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    RemoteControl rc(nullptr);
    const auto set = [&](const QJsonValue &value) {
        QJsonObject s;
        s[QStringLiteral("caller_cwd")] = root;
        s[QStringLiteral("op")]         = QStringLiteral("set");
        s[QStringLiteral("claude_chrome")] = value;
        return rc.cmdProjectSettings(s).object();
    };
    EXPECT_EQ(set(1).value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));

    const QJsonObject ok = set(true);
    ASSERT_TRUE(ok.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(ok).toJson().toStdString();
    EXPECT_TRUE(ProjectSettings::claudeChromeFor(root));
}

// ANTS-1108 — op:set writes `release` and refuses half of one.
TEST(ProjectSettingsVerb, Ants1108SetWritesRelease) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    RemoteControl rc(nullptr);
    const auto set = [&](const QJsonObject &value) {
        return rc.cmdProjectSettings({{QStringLiteral("caller_cwd"), root}, {QStringLiteral("op"), QStringLiteral("set")},
                                      {QStringLiteral("release"), value}}).object();
    };
    EXPECT_EQ(set({{"rehearse", "a"}}).value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_TRUE(set({{"rehearse", "a"}, {"publish", "b"}}).value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(ProjectSettings::load(root).release.has_value());
    EXPECT_EQ(ProjectSettings::load(root).release->publish, QStringLiteral("b"));
}

// ANTS-4978 — op:set takes a free-text `note` saying WHY the settings are what
// they are. It is stored as the `_comment` key the file already tolerates, so
// the verb stays its only writer, and op:get echoes it as `note`.
TEST(ProjectSettingsVerb, Ants4978SetRecordsANoteAndGetEchoesIt) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    RemoteControl rc(nullptr);
    const auto call = [&](const QString &op, const QJsonValue &note) {
        QJsonObject s;
        s[QStringLiteral("caller_cwd")] = root;
        s[QStringLiteral("op")]         = op;
        if (!note.isUndefined()) s[QStringLiteral("note")] = note;
        return rc.cmdProjectSettings(s).object();
    };

    // A note alone is a valid set.
    const QJsonObject set = call(QStringLiteral("set"),
                                 QStringLiteral("source_roots narrowed: vendor/ is upstream"));
    ASSERT_TRUE(set.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(set).toJson().toStdString();
    QFile f(root + QStringLiteral("/.ants/project.json"));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(QJsonDocument::fromJson(f.readAll()).object()
                  .value(QStringLiteral("_comment")).toString(),
              QStringLiteral("source_roots narrowed: vendor/ is upstream"));
    f.close();

    EXPECT_EQ(call(QStringLiteral("get"), QJsonValue::Undefined)
                  .value(QStringLiteral("note")).toString(),
              QStringLiteral("source_roots narrowed: vendor/ is upstream"));

    // A non-string refuses; an empty string clears the note.
    EXPECT_EQ(call(QStringLiteral("set"), 3).value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"));
    ASSERT_TRUE(call(QStringLiteral("set"), QString()).value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(call(QStringLiteral("get"), QJsonValue::Undefined)
                     .contains(QStringLiteral("note")));
}

// ANTS-5521 — op:init says which recognised keys it left out. On a standard
// layout detect proposes no source_roots, so init writes the other keys; the
// reply names source_roots in undeclared[], and agrees with op:get afterwards.
TEST(ProjectSettingsVerb, Ants5521InitNamesTheKeysItLeftUndeclared) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    writeFile(root + "/src/b.c", cFile("b"));
    writeFile(root + "/tests/t.c", cFile("t"));
    writeFile(root + "/docs/x.md", QStringLiteral("# d\n"));
    writeFile(root + "/ROADMAP.md", QStringLiteral("# r\n"));
    writeFile(root + "/CHANGELOG.md", QStringLiteral("# c\n"));

    RemoteControl rc(nullptr);
    const auto call = [&](const QString &op, bool dryRun) {
        QJsonObject req = jobj({{QStringLiteral("caller_cwd"), root},
                                {QStringLiteral("op"), op}});
        if (dryRun) req[QStringLiteral("dry_run")] = true;
        return rc.cmdProjectSettings(req).object();
    };
    const QJsonArray sourceRoots{QStringLiteral("source_roots")};
    const QJsonArray specsDir{QStringLiteral("specs_dir")};

    const QJsonObject preview = call(QStringLiteral("init"), true);
    ASSERT_TRUE(preview.value(QStringLiteral("would_write")).toBool())
        << QJsonDocument(preview).toJson().toStdString();
    EXPECT_EQ(preview.value(QStringLiteral("undeclared")).toArray(), sourceRoots);

    const QJsonObject init = call(QStringLiteral("init"), false);
    ASSERT_TRUE(init.value(QStringLiteral("written")).toBool())
        << QJsonDocument(init).toJson().toStdString();
    EXPECT_FALSE(init.value(QStringLiteral("settings")).toObject()
                     .contains(QStringLiteral("source_roots")));
    EXPECT_EQ(init.value(QStringLiteral("undeclared")).toArray(), sourceRoots);
    EXPECT_EQ(init.value(QStringLiteral("unavailable")).toArray(), specsDir);

    const QJsonObject get = call(QStringLiteral("get"), false);
    EXPECT_EQ(init.value(QStringLiteral("undeclared")), get.value(QStringLiteral("undeclared")));
    EXPECT_EQ(init.value(QStringLiteral("unavailable")), get.value(QStringLiteral("unavailable")));
}

// ANTS-5665 — the default walk covers most of the source, but tracked source
// sits in another top-level directory. detect proposes that directory and
// names it, instead of saying no override is needed.
TEST(ProjectSettingsVerb, Ants5665SourceOutsideTheDefaultWalkIsProposed) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    writeFile(root + "/src/b.c", cFile("b"));
    writeFile(root + "/src/c.c", cFile("c"));
    writeFile(root + "/scripts/build.sh", QStringLiteral("#!/bin/sh\necho build\n"));
    writeFile(root + "/scripts/run.sh", QStringLiteral("#!/bin/sh\necho run\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_EQ(s.defaultSourceCount, 3);
    ASSERT_EQ(s.totalSourceCount, 5) << "fixture: the scripts must count as source";
    ASSERT_TRUE(s.sourceRoots.has_value()) << s.reason.toStdString();
    EXPECT_EQ(*s.sourceRoots,
              (QStringList{QStringLiteral("src"), QStringLiteral("scripts")}));
    EXPECT_TRUE(s.reason.contains(QStringLiteral("scripts (2)"))) << s.reason.toStdString();
    EXPECT_FALSE(s.reason.contains(QStringLiteral("no source_roots override needed")))
        << s.reason.toStdString();
}

// ANTS-5521 (INV-25) — an init with nothing to write still says what is left
// undeclared and unavailable.
TEST(ProjectSettingsVerb, Ants5521InitWithNothingToWriteStillSplitsTheKeys) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));   // no tests/: init would declare it

    RemoteControl rc(nullptr);
    const QJsonObject init = rc.cmdProjectSettings(
        jobj({{QStringLiteral("caller_cwd"), root},
              {QStringLiteral("op"), QStringLiteral("init")}})).object();
    ASSERT_TRUE(init.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(init).toJson().toStdString();
    ASSERT_FALSE(init.value(QStringLiteral("written")).toBool(true));
    EXPECT_TRUE(init.contains(QStringLiteral("undeclared")));
    EXPECT_TRUE(init.contains(QStringLiteral("unavailable")));
}

// ANTS-5665 (INV-26) — source loose at the repo root is listed and adds no root.
TEST(ProjectSettingsVerb, Ants5665LooseRootFilesAreListedNotProposed) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));
    writeFile(root + "/src/b.c", cFile("b"));
    writeFile(root + "/src/c.c", cFile("c"));
    writeFile(root + "/scripts/run.sh", QStringLiteral("#!/bin/sh\necho run\n"));
    writeFile(root + "/loose.c", cFile("loose"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    ASSERT_TRUE(s.sourceRoots.has_value()) << s.reason.toStdString();
    EXPECT_EQ(*s.sourceRoots,
              (QStringList{QStringLiteral("src"), QStringLiteral("scripts")}));
    EXPECT_TRUE(s.reason.contains(QStringLiteral("the repo root (1)")))
        << s.reason.toStdString();
}

// ANTS-6509 (INV-27) — an existing file over the size limit is treated as one
// that is not a JSON object, and is left as it was.
TEST(ProjectSettingsVerb, Ants6509OversizedExistingFileIsNotRewritten) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    const QString path = root + "/.ants/project.json";
    const QString big = QStringLiteral("{\"_comment\": \"")
        + QString(int(ProjectSettings::kMaxFileBytes), QLatin1Char('n'))
        + QStringLiteral("\"}");
    writeFile(path, big);
    const qint64 before = QFileInfo(path).size();

    RemoteControl rc(nullptr);
    const QJsonObject reply = rc.cmdProjectSettings(
        jobj({{QStringLiteral("caller_cwd"), root},
              {QStringLiteral("op"), QStringLiteral("set")},
              {QStringLiteral("note"), QStringLiteral("why")}})).object();
    EXPECT_FALSE(reply.value(QStringLiteral("ok")).toBool(true));
    EXPECT_EQ(reply.value(QStringLiteral("code")).toString(),
              QStringLiteral("unrecognised_format"));
    EXPECT_EQ(QFileInfo(path).size(), before);
}

namespace {

QJsonValue parsed(const char *json) {
    return QJsonDocument::fromJson(QByteArray("[") + json + "]").array().at(0);
}

// The refusal code of writing `key`: `json`, or "ok".
std::string writeCode(const char *key, const char *json) {
    QTemporaryDir dir;
    QString code;
    const auto merged = ProjectSettings::applyWrite(
        QJsonObject{}, jobj({{QString::fromUtf8(key), parsed(json)}}), canon(dir), &code, nullptr,
        nullptr);
    return merged ? "ok" : code.toStdString();
}

}  // namespace

// INV-28
TEST(ProjectSettingsVerb, Ants7977AuditKeysAreCheckedWhenWritten) {
    const char *skip = "audit_skip";
    EXPECT_EQ(writeCode(skip, R"([{"path":"third/","by":"owner","at":"2026-12-18"}])"), "ok");
    EXPECT_EQ(writeCode(skip, R"([{"path":"a/one file.js","by":"claude","at":"2026-12-18"}])"), "ok");
    for (const char *path : {"/etc/", "../up/", "a/../../up/", "./a", "a//b", "", "it's/", "a\\\\b",
                             "a\\nb"}) {
        const std::string json =
            std::string(R"([{"path":")") + path + R"(","by":"owner","at":"2026-12-18"}])";
        EXPECT_EQ(writeCode(skip, json.c_str()), "bad_args") << path;
    }
    EXPECT_EQ(writeCode(skip, R"([{"path":"a/","by":"someone","at":"2026-12-18"}])"), "bad_args");
    EXPECT_EQ(writeCode(skip, R"([{"path":"a/","by":"owner","at":"18-12-2026"}])"), "bad_args");
    EXPECT_EQ(writeCode(skip, R"([{"path":"a/","by":"owner"}])"), "bad_args");
    EXPECT_EQ(writeCode(skip, R"([{"path":"a/","by":"owner","at":"2026-12-18","x":1}])"), "bad_args");
    EXPECT_EQ(writeCode(skip, R"(["third/"])"), "bad_args");
    EXPECT_EQ(writeCode(skip, "[]"), "bad_args");

    const char *quiet = "audit_quiet_rules";
    EXPECT_EQ(writeCode(quiet, R"([{"checker":"ruff","rule":"UP031","by":"owner","at":"2026-12-18"}])"),
              "ok");
    EXPECT_EQ(writeCode(quiet, R"([{"checker":"ruff","rule":"UP031","by":"claude","at":"2026-12-18"}])"),
              "bad_args") << "only the owner may silence a rule";
    EXPECT_EQ(writeCode(quiet, R"([{"checker":"Ruff","rule":"UP031","by":"owner","at":"2026-12-18"}])"),
              "bad_args");

    EXPECT_EQ(writeCode("languages", R"({"add":["c++"],"remove":["lua"]})"), "ok");
    EXPECT_EQ(writeCode("languages", R"({"add":["lua"],"remove":["lua"]})"), "bad_args");
    EXPECT_EQ(writeCode("languages", R"({"add":["Lua"]})"), "bad_args");
    EXPECT_EQ(writeCode("languages", R"({"only":["lua"]})"), "bad_args");
    EXPECT_EQ(writeCode("languages", R"({"add":[]})"), "bad_args");
}

// INV-28 — a cloned repository supplies the file, so load() keeps only the
// entries op:set would have written.
TEST(ProjectSettingsVerb, Ants7977LoadDropsAMalformedAuditEntry) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/.ants/project.json", QStringLiteral(
        R"({"audit_skip":[{"path":"third/","by":"owner","at":"2026-12-18"},)"
        R"({"path":"x'; touch hit; '","by":"owner","at":"2026-12-18"},"bare/"],)"
        R"("languages":{"add":["java","B`d"],"remove":["lua"]}})"));
    const ProjectSettings::Settings s = ProjectSettings::load(root);
    EXPECT_EQ(s.auditSkip, QStringList{QStringLiteral("third/")});
    EXPECT_EQ(s.languagesAdd, QStringList{QStringLiteral("java")});
    EXPECT_EQ(s.languagesRemove, QStringList{QStringLiteral("lua")});
}

// INV-29
TEST(ProjectSettingsVerb, Ants7977DetectReportsTheLanguages) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.cpp", QStringLiteral("int a();\n"));
    writeFile(root + "/third/big.js", QString(4000, QLatin1Char('x')));
    writeFile(root + "/tool.py", QStringLiteral("a = 1111\n"));
    writeFile(root + "/CMakeLists.txt", QStringLiteral("project(x)\n"));
    writeFile(root + "/.ants/project.json", QStringLiteral(
        R"({"audit_skip":[{"path":"third/","by":"owner","at":"2026-12-18"},)"
        R"({"path":"gone/","by":"owner","at":"2026-12-18"}],)"
        R"("languages":{"add":["lua"],"remove":["python","go"]}})"));

    const QJsonObject env = settingsCall(root, QStringLiteral("detect"));
    const std::string all = QJsonDocument(env).toJson().toStdString();
    const QJsonObject audit = env.value(QStringLiteral("audit")).toObject();
    const QJsonArray languages = audit.value(QStringLiteral("languages")).toArray();
    ASSERT_EQ(languages.size(), 2) << all;
    for (const QJsonValue &l : languages) {
        EXPECT_NE(l.toObject().value(QStringLiteral("name")).toString(), QStringLiteral("javascript"));
        EXPECT_EQ(l.toObject().value(QStringLiteral("percent")).toInt(), 50) << all;
        EXPECT_EQ(l.toObject().value(QStringLiteral("files")).toInt(), 1);
    }
    EXPECT_EQ(audit.value(QStringLiteral("facets")).toArray(), QJsonArray{QStringLiteral("cmake")});
    EXPECT_EQ(audit.value(QStringLiteral("effective_languages")).toArray(),
              (QJsonArray{QStringLiteral("c++"), QStringLiteral("lua")})) << all;
    EXPECT_EQ(audit.value(QStringLiteral("drift")).toArray(),
              (QJsonArray{QStringLiteral("languages.add: no lua files"),
                          QStringLiteral("languages.remove: no go files")})) << all;

    // Both ops echo the keys as stored, and name a skipped path that is gone.
    for (const char *op : {"detect", "get"}) {
        const QJsonObject reply = settingsCall(root, QString::fromLatin1(op));
        const QJsonObject declared = reply.value(QStringLiteral("declared")).toObject();
        EXPECT_EQ(declared.value(QStringLiteral("audit_skip")).toArray().size(), 2) << op;
        EXPECT_TRUE(declared.contains(QStringLiteral("languages"))) << op;
        EXPECT_EQ(reply.value(QStringLiteral("declared_missing")).toArray(),
                  QJsonArray{QStringLiteral("audit_skip: gone/")}) << op;
    }
    EXPECT_FALSE(settingsCall(root, QStringLiteral("get")).contains(QStringLiteral("audit")));
}

// INV-30 — a link at .ants or .ants/project.json is refused before anything is
// written, dry run included, and what it points at is left alone.
TEST(ProjectSettingsVerb, Ants8105RefusesALinkedSettingsFile) {
    QTemporaryDir outside;
    const QString target = canon(outside) + "/project.json";
    const QString missing = canon(outside) + "/new.json";
    const QByteArray before = "{\"note\":1}";
    writeFile(target, QString::fromLatin1(before));

    RemoteControl rc(nullptr);
    const auto code = [&rc](const QString &root, const char *op, bool dryRun) {
        QJsonObject req{{"caller_cwd", root}, {"op", op}, {"note", "x"},
                        {"source_roots", QJsonArray{"src"}}};
        if (dryRun) req["dry_run"] = true;
        return rc.cmdProjectSettings(req).object().value("code").toString().toStdString();
    };
    for (const char *op : {"set", "init"}) {
        for (bool dryRun : {true, false}) {
            QTemporaryDir linkedFile, linkedFolder, dangling;
            for (QTemporaryDir *d : {&linkedFile, &linkedFolder, &dangling})
                writeFile(canon(*d) + "/src/a.cpp", QStringLiteral("int a;\n"));
            ASSERT_TRUE(QDir(canon(linkedFile)).mkdir(QStringLiteral(".ants")));
            ASSERT_TRUE(QFile::link(target, canon(linkedFile) + "/.ants/project.json"));
            ASSERT_TRUE(QFile::link(canon(outside), canon(linkedFolder) + "/.ants"));
            ASSERT_TRUE(QDir(canon(dangling)).mkdir(QStringLiteral(".ants")));
            ASSERT_TRUE(QFile::link(missing, canon(dangling) + "/.ants/project.json"));
            for (QTemporaryDir *d : {&linkedFile, &linkedFolder, &dangling})
                EXPECT_EQ(code(canon(*d), op, dryRun), "settings_linked") << op << dryRun;
        }
    }
    QFile f(target);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), before) << "the write went through the link";
    EXPECT_FALSE(QFile::exists(missing)) << "the write created the link's target";
}

namespace {

QJsonObject listEdit(const QString &root, const char *op, const char *key, const char *json,
                     bool dryRun = false) {
    RemoteControl rc(nullptr);
    QJsonObject req{{"caller_cwd", root}, {"op", op}, {key, parsed(json)}};
    if (dryRun) req["dry_run"] = true;
    return rc.cmdProjectSettings(req).object();
}

QJsonValue storedValue(const QString &root, const char *key) {
    return settingsCall(root, QStringLiteral("get")).value("declared").toObject().value(QLatin1String(key));
}

std::string text(const QJsonValue &v) {
    return QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact).toStdString();
}

}  // namespace

// INV-31
TEST(ProjectSettingsVerb, Ants8106AddAndRemoveChangeOneEntry) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/.ants/project.json", QStringLiteral(
        R"({"_comment":"why","audit_skip":[{"path":"a/","by":"owner","at":"2026-12-18"}]})"));

    const QJsonObject added = listEdit(root, "add", "audit_skip",
        R"([{"path":"b/","by":"claude","at":"2026-12-20"},{"path":"a/","by":"claude","at":"2026-12-20"}])");
    EXPECT_TRUE(added.value("written").toBool()) << QJsonDocument(added).toJson().constData();
    EXPECT_EQ(text(storedValue(root, "audit_skip")),
              R"([[{"at":"2026-12-18","by":"owner","path":"a/"},{"at":"2026-12-20","by":"claude","path":"b/"}]])")
        << "the stored a/ keeps its owner";

    const QJsonObject again = listEdit(root, "add", "audit_skip", R"([{"path":"b/","by":"owner","at":"2026-12-21"}])");
    EXPECT_TRUE(again.value("ok").toBool());
    EXPECT_FALSE(again.value("written").toBool(true));

    // An entry is removed by its name alone, and the last one clears the key.
    EXPECT_TRUE(listEdit(root, "remove", "audit_skip", R"([{"path":"a/"}])").value("written").toBool());
    EXPECT_EQ(storedValue(root, "audit_skip").toArray().size(), 1);
    EXPECT_FALSE(listEdit(root, "remove", "audit_skip", R"([{"path":"gone/"}])").value("written").toBool(true));
    EXPECT_FALSE(listEdit(root, "remove", "generated", R"(["gone/"])").value("written").toBool(true));
    EXPECT_TRUE(listEdit(root, "remove", "generated", R"(["gone/"])", true).value("dry_run").toBool());
    EXPECT_TRUE(listEdit(root, "remove", "audit_skip", R"([{"path":"b/"}])").value("written").toBool());
    EXPECT_TRUE(storedValue(root, "audit_skip").isUndefined());

    listEdit(root, "add", "audit_quiet_rules",
             R"([{"checker":"ruff","rule":"E1","by":"owner","at":"2026-12-18"},{"checker":"ruff","rule":"E2","by":"owner","at":"2026-12-18"}])");
    listEdit(root, "remove", "audit_quiet_rules", R"([{"checker":"ruff","rule":"E1"}])");
    EXPECT_EQ(text(storedValue(root, "audit_quiet_rules")),
              R"([[{"at":"2026-12-18","by":"owner","checker":"ruff","rule":"E2"}]])");

    listEdit(root, "add", "languages", R"({"add":["lua"],"remove":["go"]})");
    listEdit(root, "add", "languages", R"({"add":["c++"]})");
    EXPECT_EQ(text(storedValue(root, "languages")), R"([{"add":["lua","c++"],"remove":["go"]}])");
    listEdit(root, "remove", "languages", R"({"add":["lua","c++"]})");
    EXPECT_EQ(text(storedValue(root, "languages")), R"([{"remove":["go"]}])");
    listEdit(root, "remove", "languages", R"({"remove":["go"]})");
    EXPECT_TRUE(storedValue(root, "languages").isUndefined());

    // A preview writes nothing, and the note survived every write above.
    EXPECT_FALSE(listEdit(root, "add", "generated", R"(["out/"])", true).value("written").toBool(true));
    EXPECT_TRUE(storedValue(root, "generated").isUndefined());
    EXPECT_EQ(settingsCall(root, QStringLiteral("get")).value("note").toString(), QStringLiteral("why"));
}

// INV-31 — a declared source_roots replaces the default src/.
TEST(ProjectSettingsVerb, Ants8106AddKeepsTheDefaultFolder) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    for (const char *sub : {"/src/a.cpp", "/tools/b.cpp", "/old/c.cpp"})
        writeFile(root + QLatin1String(sub), QStringLiteral("int a;\n"));
    listEdit(root, "add", "source_roots", R"(["tools"])");
    EXPECT_EQ(text(storedValue(root, "source_roots")), R"([["src","tools"]])");
    listEdit(root, "add", "test_roots", R"(["tools"])");
    EXPECT_EQ(text(storedValue(root, "test_roots")), R"([["tools"]])") << "no tests folder to keep";

    // A stored folder that is gone blocks neither op, and "src/" is "src".
    listEdit(root, "add", "source_roots", R"(["old"])");
    ASSERT_TRUE(QDir(root + "/old").removeRecursively());
    listEdit(root, "remove", "source_roots", R"(["src/"])");
    EXPECT_EQ(text(storedValue(root, "source_roots")), R"([["tools","old"]])");
    EXPECT_TRUE(listEdit(root, "add", "source_roots", R"(["src"])").value("ok").toBool());
}

// INV-31
TEST(ProjectSettingsVerb, Ants8106ListEditRefusals) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    const QString file = root + "/.ants/project.json";
    writeFile(file, QStringLiteral(R"({"generated":"out/","languages":{"remove":["lua"]},"audit_skip":[{"path":"a/","by":"owner","at":"2026-12-18"}]})"));
    const QString before = ants_test::slurpQString(file);
    struct { const char *op, *key, *json, *code; } const cases[] = {
        {"add", "docs_dir", R"("docs")", "bad_args"},
        {"add", "claude_chrome", "true", "bad_args"},
        {"add", "audit_skip", "null", "bad_args"},
        {"remove", "audit_skip", "null", "bad_args"},
        {"remove", "audit_skip", "[]", "bad_args"},
        {"remove", "audit_skip", R"([{"by":"owner"}])", "bad_args"},
        {"remove", "audit_quiet_rules", R"([{"checker":"ruff"}])", "bad_args"},
        {"add", "audit_skip", R"([{"path":"b/"}])", "bad_args"},
        {"add", "source_roots", R"(["gone"])", "bad_path"},
        {"add", "generated", R"(["build/"])", "bad_args"},
        {"add", "languages", R"({"add":["lua"]})", "bad_args"},
        {"add", "languages", R"({"only":["go"]})", "bad_args"},
        {"remove", "languages", R"({"ad":["lua"]})", "bad_args"},
        {"remove", "languages", R"({})", "bad_args"},
    };
    for (const auto &c : cases)
        EXPECT_EQ(listEdit(root, c.op, c.key, c.json).value("code").toString().toStdString(), c.code)
            << c.op << " " << c.key << " " << c.json;
    EXPECT_EQ(ants_test::slurpQString(file), before);

    // A stored member that is no list is left for op:set, not dropped.
    writeFile(file, QStringLiteral(R"({"languages":{"add":"lua"}})"));
    EXPECT_EQ(listEdit(root, "remove", "languages", R"({"add":["go"]})").value("code").toString().toStdString(),
              "bad_args");
    EXPECT_EQ(text(storedValue(root, "languages")), R"([{"add":"lua"}])");

    // The most entries a list may hold counts the stored ones too.
    QJsonArray many;
    for (int i = 0; i < ProjectSettings::kMaxAuditEntries; ++i)
        many.append(QJsonObject{{"path", QStringLiteral("d%1/").arg(i)}, {"by", "owner"}, {"at", "2026-12-18"}});
    QString code;
    EXPECT_FALSE(ProjectSettings::applyListEdit(
        {{"audit_skip", many}}, {{"audit_skip", parsed(R"([{"path":"one-more/","by":"owner","at":"2026-12-18"}])")}},
        ProjectSettings::ListEdit::Add, root, &code, nullptr, nullptr).has_value());
    EXPECT_EQ(code, QStringLiteral("bad_args"));
}

// INV-32
TEST(ProjectSettingsVerb, Ants8106CallersAddingAtOnceAllLand) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    constexpr int kCallers = 8, kEach = 5;
    std::vector<QJsonObject> replies(kCallers * kEach);
    std::vector<std::thread> callers;
    for (int c = 0; c < kCallers; ++c)
        callers.emplace_back([&root, &replies, c] {
            for (int i = 0; i < kEach; ++i)
                replies[c * kEach + i] = listEdit(
                    root, "add", "generated", qPrintable(QStringLiteral("[\"g%1-%2/\"]").arg(c).arg(i)));
        });
    for (std::thread &t : callers) t.join();
    for (const QJsonObject &r : replies)
        ASSERT_TRUE(r.value("written").toBool()) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(storedValue(root, "generated").toArray().size(), kCallers * kEach);
}

// INV-33
TEST(ProjectSettingsVerb, Ants8106GetShowsEveryDeclaredKey) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    const QString stored = QStringLiteral(
        R"({"claude_chrome":false,"generated":["out/"],"id_format":{"prefix":"FOO"},"languages":{"add":["lua"]}})");
    QDir(root).mkpath(QStringLiteral(".ants"));
    writeFile(root + QStringLiteral("/.ants/project.json"), stored);
    EXPECT_EQ(settingsCall(root, QStringLiteral("get")).value("declared").toObject(),
              QJsonDocument::fromJson(stored.toUtf8()).object());
}

// INV-32
TEST(ProjectSettingsVerb, Ants8106AHeldTurnRefusesFileBusy) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    FileTurn::setWaitMsForTest(20);
    {
        const FileTurn held(QStringLiteral("file-turns"), root + QStringLiteral("/.ants/project.json"));
        ASSERT_TRUE(held.held());
        for (const char *op : {"init", "set", "add", "remove"}) {
            const QJsonObject r = listEdit(root, op, "generated", R"(["out/"])");
            EXPECT_EQ(r.value("code").toString().toStdString(), "file_busy") << op;
            EXPECT_GT(r.value("retry_after_ms").toInt(), 0);
        }
        EXPECT_TRUE(listEdit(root, "add", "generated", R"(["out/"])", true).value("ok").toBool()) << "a preview";
    }
    FileTurn::setWaitMsForTest(0);
    EXPECT_FALSE(QFileInfo::exists(root + "/.ants"));
}
