// Feature-conformance test for the per-project .ants/project.json settings
// file (ANTS-2160). Behavioural invariants drive the pure
// ProjectSettings::load loader and the settings-aware CodebaseIndex /
// DocsIndex walks; wiring invariants source-scrape the consumers.
// See spec.md + docs/specs/ANTS-2160-per-project-ants-settings-file.md.

#include "../../_support/expect.h"
#include "projectsettings.h"
#include "codebaseindex.h"
#include "docsindex.h"

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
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

// Canonical root (isInsideProject canonicalises the candidate, so the root
// must be canonical for a consistent in-root verdict).
QString canon(const QTemporaryDir &d) {
    return QFileInfo(d.path()).canonicalFilePath();
}

int countPath(const QVector<CodebaseIndex::FileEntry> &files, const QString &rel) {
    int n = 0;
    for (const auto &fe : files) if (fe.path == rel) ++n;
    return n;
}
bool hasPath(const QVector<CodebaseIndex::FileEntry> &files, const QString &rel) {
    return countPath(files, rel) > 0;
}

}  // namespace

// INV-1 — absent file → all-nullopt; src/-only build unchanged.
TEST(ProjectSettings, AbsentFileNoOverride) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/a.c", cFile("a"));

    ProjectSettings::Settings s = ProjectSettings::load(root);
    EXPECT_FALSE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.testRoots.has_value());
    EXPECT_FALSE(s.docsDir.has_value());
    EXPECT_FALSE(s.roadmap.has_value());
    EXPECT_FALSE(s.changelog.has_value());
    EXPECT_FALSE(s.specsDir.has_value());

    CodebaseIndex::Index idx = CodebaseIndex::build(root, 1000);
    EXPECT_TRUE(hasPath(idx.files, QStringLiteral("src/a.c")));
}

// INV-2 — source_roots redirects the walk to a non-src layout.
TEST(ProjectSettings, SourceRootsNonSrcLayout) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/foo.c", cFile("foo"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[\"engine\"]}"));

    ProjectSettings::Settings s = ProjectSettings::load(root);
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral("engine")});

    CodebaseIndex::Index idx = CodebaseIndex::build(root, 1000);
    EXPECT_GT(idx.files.size(), 0);
    EXPECT_TRUE(hasPath(idx.files, QStringLiteral("engine/foo.c")));
}

// INV-3 — declared keys surface from load; docs_dir redirects DocsIndex.
TEST(ProjectSettings, DeclaredKeysSurfaceAndDocsDirRedirects) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/ROADMAP.md", QStringLiteral("# r\n"));
    writeFile(root + "/HISTORY.md", QStringLiteral("# c\n"));
    writeFile(root + "/documentation/guide.md", QStringLiteral("# Guide\n"));
    writeFile(root + "/design/specs/X.md", QStringLiteral("# X\n"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"roadmap\":\"ROADMAP.md\","
                             "\"changelog\":\"HISTORY.md\","
                             "\"docs_dir\":\"documentation\","
                             "\"specs_dir\":\"design/specs\"}"));

    ProjectSettings::Settings s = ProjectSettings::load(root);
    EXPECT_EQ(s.roadmap.value_or(QString()), QStringLiteral("ROADMAP.md"));
    EXPECT_EQ(s.changelog.value_or(QString()), QStringLiteral("HISTORY.md"));
    EXPECT_EQ(s.docsDir.value_or(QString()), QStringLiteral("documentation"));
    EXPECT_EQ(s.specsDir.value_or(QString()), QStringLiteral("design/specs"));

    // docs_dir redirects the DocsIndex walk to the declared dir.
    DocsIndex::Index didx = DocsIndex::build(root, 1000);
    bool sawGuide = false;
    for (const auto &de : didx.docs)
        if (de.path == QStringLiteral("documentation/guide.md")) sawGuide = true;
    EXPECT_TRUE(sawGuide);
}

// INV-4 — root-escape dropped; mixed array keeps valid entries.
TEST(ProjectSettings, EscapeDroppedMixedArrayKept) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/foo.c", cFile("foo"));

    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"roadmap\":\"../outside.md\","
                             "\"source_roots\":[\"engine\",\"/etc\"]}"));
    ProjectSettings::Settings s = ProjectSettings::load(root);
    EXPECT_FALSE(s.roadmap.has_value());               // escaping path dropped
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_EQ(*s.sourceRoots, QStringList{QStringLiteral("engine")});  // /etc dropped
}

// INV-5 — non-existent dropped; file-typed source_root → fallback to src.
TEST(ProjectSettings, NonExistentDroppedFileTypedFallsBack) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/keep.c", cFile("keep"));
    writeFile(root + "/notadir.txt", QStringLiteral("x\n"));

    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"roadmap\":\"does/not/exist.md\","
                             "\"source_roots\":[\"notadir.txt\"]}"));
    ProjectSettings::Settings s = ProjectSettings::load(root);
    EXPECT_FALSE(s.roadmap.has_value());   // non-existent dropped at load

    // notadir.txt exists + in-root so load keeps it; candidates() rejects the
    // non-dir → source_roots effectively unset → fall back to src default.
    CodebaseIndex::Index idx = CodebaseIndex::build(root, 1000);
    EXPECT_TRUE(hasPath(idx.files, QStringLiteral("src/keep.c")));
}

// INV-6 — malformed / non-object / wrong-type / null → all-nullopt.
TEST(ProjectSettings, MalformedFailSafe) {
    auto allNull = [](const ProjectSettings::Settings &s) {
        return !s.sourceRoots && !s.testRoots && !s.docsDir &&
               !s.roadmap && !s.changelog && !s.specsDir;
    };
    {
        QTemporaryDir d; const QString r = canon(d);
        writeFile(r + "/.ants/project.json", QStringLiteral("{ truncated"));
        EXPECT_TRUE(allNull(ProjectSettings::load(r)));
    }
    {
        QTemporaryDir d; const QString r = canon(d);
        writeFile(r + "/.ants/project.json", QStringLiteral("[]"));  // non-object
        EXPECT_TRUE(allNull(ProjectSettings::load(r)));
    }
    {
        QTemporaryDir d; const QString r = canon(d);
        writeFile(r + "/.ants/project.json",
                  QStringLiteral("{\"source_roots\":\"src\"}"));  // string not array
        EXPECT_FALSE(ProjectSettings::load(r).sourceRoots.has_value());
    }
    {
        QTemporaryDir d; const QString r = canon(d);
        writeFile(r + "/.ants/project.json",
                  QStringLiteral("{\"roadmap\":null}"));  // null value
        EXPECT_FALSE(ProjectSettings::load(r).roadmap.has_value());
    }
}

// INV-7 — partial settings: only-present keys override.
TEST(ProjectSettings, PartialPerKeyIndependence) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/foo.c", cFile("foo"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[\"engine\"]}"));
    ProjectSettings::Settings s = ProjectSettings::load(root);
    EXPECT_TRUE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.roadmap.has_value());     // unset key stays nullopt
    EXPECT_FALSE(s.testRoots.has_value());
}

// INV-8 — case-mismatched declared path → treated as non-existent.
TEST(ProjectSettings, CaseSensitivity) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/ROADMAP.md", QStringLiteral("# r\n"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"roadmap\":\"roadmap.md\"}"));  // wrong case
    EXPECT_FALSE(ProjectSettings::load(root).roadmap.has_value());
}

// INV-9 — nested overlapping source_roots → file de-duped (appears once).
TEST(ProjectSettings, NestedRootsDedup) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/a/b/foo.c", cFile("foo"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[\"a\",\"a/b\"]}"));
    CodebaseIndex::Index idx = CodebaseIndex::build(root, 1000);
    EXPECT_EQ(countPath(idx.files, QStringLiteral("a/b/foo.c")), 1);
}

// INV-10 — empty array / blank string → treated as absent (fall back).
TEST(ProjectSettings, EmptyArrayBlankStringAsAbsent) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/src/keep.c", cFile("keep"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[],\"docs_dir\":\"\"}"));
    ProjectSettings::Settings s = ProjectSettings::load(root);
    EXPECT_FALSE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.docsDir.has_value());

    CodebaseIndex::Index idx = CodebaseIndex::build(root, 1000);
    EXPECT_TRUE(hasPath(idx.files, QStringLiteral("src/keep.c")));  // src default
}

// INV-11 — source_roots replaces src (not union); tests/ still walked.
TEST(ProjectSettings, ReplacementNotUnionTestsIndependent) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/a/x.c", cFile("x"));
    writeFile(root + "/src/y.c", cFile("y"));
    writeFile(root + "/tests/t.c", cFile("t"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[\"a\"]}"));
    CodebaseIndex::Index idx = CodebaseIndex::build(root, 1000);
    EXPECT_TRUE(hasPath(idx.files, QStringLiteral("a/x.c")));
    EXPECT_FALSE(hasPath(idx.files, QStringLiteral("src/y.c")));   // src not walked
    EXPECT_TRUE(hasPath(idx.files, QStringLiteral("tests/t.c")));  // tests default kept
}

// INV-12 — settings honoured on the warm refresh() path (no spurious churn).
TEST(ProjectSettings, RefreshPathHonoursSettings) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/a/x.c", cFile("x"));
    writeFile(root + "/src/y.c", cFile("y"));
    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"source_roots\":[\"a\"]}"));

    CodebaseIndex::Index prev = CodebaseIndex::build(root, 1000);
    ASSERT_TRUE(hasPath(prev.files, QStringLiteral("a/x.c")));
    ASSERT_FALSE(hasPath(prev.files, QStringLiteral("src/y.c")));

    int refreshed = -1;
    CodebaseIndex::Index cur =
        CodebaseIndex::refresh(prev, root, 2000,
                               CodebaseIndex::mapSourceMtimeMs(root),
                               CodebaseIndex::Options{}, &refreshed);
    EXPECT_EQ(refreshed, 0);  // unchanged tree → no spurious re-outline
    EXPECT_TRUE(hasPath(cur.files, QStringLiteral("a/x.c")));
    EXPECT_FALSE(hasPath(cur.files, QStringLiteral("src/y.c")));  // still scoped to a/
}

// INV-13 — ANTS-3357: op:detect discounts vendored / third-party trees so
// a bundled-dependency dir (DOOM ships SDL2 + Vulkan-Headers under
// `mingw-deps/`) is never ranked as the dominant source_root and never
// inflates the repo-wide total. The project's own code dir is suggested.
TEST(ProjectSettings, DetectDiscountsVendoredDeps) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    // Bundled deps: a *-deps staging tree + a conventional third_party name,
    // together holding far more files than the first-party code.
    for (int i = 0; i < 30; ++i)
        writeFile(root + QStringLiteral("/mingw-deps/SDL2/src/f%1.c").arg(i),
                  cFile(QStringLiteral("dep%1").arg(i)));
    for (int i = 0; i < 12; ++i)
        writeFile(root + QStringLiteral("/third_party/vk/g%1.c").arg(i),
                  cFile(QStringLiteral("vk%1").arg(i)));
    // First-party code in a non-src layout dir (the DOOM shape).
    for (int i = 0; i < 5; ++i)
        writeFile(root + QStringLiteral("/linuxdoom/h%1.c").arg(i),
                  cFile(QStringLiteral("game%1").arg(i)));

    ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    // Vendored dirs are excluded from both the suggestion and the total.
    EXPECT_EQ(s.totalSourceCount, 5);  // only linuxdoom/ counts
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.sourceRoots->contains(QStringLiteral("mingw-deps")));
    EXPECT_FALSE(s.sourceRoots->contains(QStringLiteral("third_party")));
    EXPECT_TRUE(s.sourceRoots->contains(QStringLiteral("linuxdoom")));
}

// ANTS-3393 — a committed Python virtualenv (`venv/`, NOT `.venv/`) + a
// bytecode cache (`__pycache__/`) must be discounted exactly like the
// vendored *-deps trees. The Contact_List session saw op:detect suggest
// source_roots=["venv"] because the virtualenv held 2340 of 2354 files.
// venv/env/__pycache__ are now in the isNoiseDir set.
TEST(ProjectSettings, DetectDiscountsPythonVirtualenv) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    for (int i = 0; i < 40; ++i)
        writeFile(root + QStringLiteral("/venv/lib/p%1.c").arg(i),
                  cFile(QStringLiteral("vend%1").arg(i)));
    for (int i = 0; i < 6; ++i)
        writeFile(root + QStringLiteral("/__pycache__/c%1.c").arg(i),
                  cFile(QStringLiteral("cache%1").arg(i)));
    // First-party code in a real subdir, so a suggestion can still be made.
    for (int i = 0; i < 5; ++i)
        writeFile(root + QStringLiteral("/app/m%1.c").arg(i),
                  cFile(QStringLiteral("route%1").arg(i)));

    ProjectSettings::Suggestion s = ProjectSettings::detect(root);
    EXPECT_EQ(s.totalSourceCount, 5);  // venv/ + __pycache__/ excluded from the total
    EXPECT_TRUE(s.excluded.contains(QStringLiteral("venv")));
    EXPECT_TRUE(s.excluded.contains(QStringLiteral("__pycache__")));
    ASSERT_TRUE(s.sourceRoots.has_value());
    EXPECT_FALSE(s.sourceRoots->contains(QStringLiteral("venv")));
    EXPECT_TRUE(s.sourceRoots->contains(QStringLiteral("app")));
}

// Wiring — every consumer calls ProjectSettings::load.
TEST(ProjectSettings, ConsumerWiring) {
    const std::string ci = ants_test::slurpFile(srcPath("src/codebaseindex.cpp"));
    const std::string di = ants_test::slurpFile(srcPath("src/docsindex.cpp"));
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string pl = ants_test::slurpFile(srcPath("src/projectlayoutengine.cpp"));
    EXPECT_TRUE(ants_test::contains(ci, "ProjectSettings::load"));   // candidates()
    EXPECT_TRUE(ants_test::contains(di, "ProjectSettings::load"));   // walkDocs()
    EXPECT_TRUE(ants_test::contains(rc, "ProjectSettings::load"));   // finders + spec routing
    EXPECT_TRUE(ants_test::contains(pl, "ProjectSettings::load"));   // scanLayout()
}

// ANTS-3353 — an off-default aux path is PROPOSED, and a conventional one is
// not. proposeAuxLayout only ever probed the conventional locations, so the
// project whose roadmap really is `docs/ROADMAP.md` — exactly the layout the
// settings file exists to pin — was the one that heard nothing.
//
// The resolution is injected rather than recomputed here: ProjectLayoutEngine
// already reads ProjectSettings, so calling it from ProjectSettings would
// leave the two modules with no order between them.
TEST(ProjectSettings, Ants3353ResolvedAuxPathIsProposedOverTheConvention) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    // A source layout that MISSES, so a suggestion is produced at all.
    writeFile(root + "/engine/foo.c", cFile("foo"));
    writeFile(root + "/docs/ROADMAP.md", QStringLiteral("# r\n"));

    ProjectSettings::ResolvedAux aux;
    aux.roadmap = QStringLiteral("docs/ROADMAP.md");
    const ProjectSettings::Suggestion s = ProjectSettings::detect(root, aux);

    EXPECT_EQ(s.roadmap.value_or(QString()), QStringLiteral("docs/ROADMAP.md"))
        << "the resolved off-default path is what a caller should declare";
}

// The silence half, and the one that keeps this from becoming noise: a
// resolved path EQUAL to the convention proposes nothing new, so a standard
// project's envelope is unchanged and stays ETag-stable.
TEST(ProjectSettings, Ants3353ConventionalResolvedPathChangesNothing) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/foo.c", cFile("foo"));
    writeFile(root + "/ROADMAP.md", QStringLiteral("# r\n"));

    ProjectSettings::ResolvedAux aux;
    aux.roadmap = QStringLiteral("ROADMAP.md");          // the default
    const ProjectSettings::Suggestion withHint = ProjectSettings::detect(root, aux);
    const ProjectSettings::Suggestion without  = ProjectSettings::detect(root);
    EXPECT_EQ(withHint.roadmap.value_or(QString()),
              without.roadmap.value_or(QString()))
        << "a conventional resolution must not change what is proposed";
}

// An EMPTY hint means "not resolved / not asked", never "resolved to
// nothing" — so it must leave the conventional probe exactly as it was.
// Without this the injection would silently delete a correct proposal on
// every caller that does not supply hints.
TEST(ProjectSettings, Ants3353EmptyHintLeavesTheConventionalProbeAlone) {
    QTemporaryDir dir;
    const QString root = canon(dir);
    writeFile(root + "/engine/foo.c", cFile("foo"));
    writeFile(root + "/ROADMAP.md", QStringLiteral("# r\n"));
    writeFile(root + "/CHANGELOG.md", QStringLiteral("# c\n"));

    const ProjectSettings::Suggestion s = ProjectSettings::detect(root, {});
    EXPECT_EQ(s.roadmap.value_or(QString()), QStringLiteral("ROADMAP.md"));
    EXPECT_EQ(s.changelog.value_or(QString()), QStringLiteral("CHANGELOG.md"));
}

// ---------------------------------------------------------------- ANTS-5667 --
// docs/specs/ANTS-5667-outer-folder-repo-root.md. An outer folder that is not a
// git repository names its clone with `repo_root`; repoRootOf() maps the folder
// to that clone and to nothing else.

// INV-1 — the child the key names, and the folder unchanged for every value
// that does not name a directory inside it.
TEST(ProjectSettings, RepoRootOf) {
    QTemporaryDir outerTmp, elsewhere;
    ASSERT_TRUE(outerTmp.isValid());
    ASSERT_TRUE(elsewhere.isValid());
    const QString outer = canon(outerTmp);
    const QString away  = canon(elsewhere);
    QDir().mkpath(outer + "/clone");
    writeFile(outer + "/afile", QStringLiteral("x\n"));
    ASSERT_TRUE(QFile::link(away, outer + "/escape"));
    const QString clone = QFileInfo(outer + "/clone").canonicalFilePath();

    // No file at all.
    EXPECT_EQ(ProjectSettings::repoRootOf(outer), outer);

    const auto declare = [&](const QString &json) {
        writeFile(outer + "/.ants/project.json", json);
        return ProjectSettings::repoRootOf(outer);
    };
    EXPECT_EQ(declare(QStringLiteral("{\"repo_root\":\"clone\"}")), clone)
        << "a child folder must map to that child";
    EXPECT_EQ(declare(QStringLiteral("{}")), outer) << "no key";
    EXPECT_EQ(declare(QStringLiteral("{\"repo_root\":\"../x\"}")), outer);
    EXPECT_EQ(declare(QStringLiteral("{\"repo_root\":\"%1\"}").arg(away)), outer)
        << "an absolute path outside the folder";
    EXPECT_EQ(declare(QStringLiteral("{\"repo_root\":\"escape\"}")), outer)
        << "a symlink pointing outside the folder";
    EXPECT_EQ(declare(QStringLiteral("{\"repo_root\":\"missing\"}")), outer);
    EXPECT_EQ(declare(QStringLiteral("{\"repo_root\":\"afile\"}")), outer)
        << "a regular file is not a repository root";
}

// INV-9 — the id format is the repo root's, so two callers of one store row
// cannot allocate under two prefixes.
TEST(ProjectSettings, IdFormatFollowsRepoRoot) {
    QTemporaryDir outerTmp;
    ASSERT_TRUE(outerTmp.isValid());
    const QString outer = canon(outerTmp);
    writeFile(outer + "/clone/.ants/project.json",
              QStringLiteral("{\"id_format\":{\"prefix\":\"HG\"}}"));
    writeFile(outer + "/.ants/project.json",
              QStringLiteral("{\"repo_root\":\"clone\","
                             "\"id_format\":{\"prefix\":\"XX\"}}"));

    EXPECT_EQ(ProjectSettings::idFormatFor(outer).prefix, QStringLiteral("HG"))
        << "the outer folder's own id_format was read";
    // Control: the clone answers for itself.
    EXPECT_EQ(ProjectSettings::idFormatFor(
                  QFileInfo(outer + "/clone").canonicalFilePath()).prefix,
              QStringLiteral("HG"));
}

// ANTS-4890 — `spec_test_clause_coverage` is a bool. load() keeps a bool and
// drops anything else; applyWrite() refuses a non-bool with bad_args.
TEST(ProjectSettings, Ants4890SpecTestClauseCoverageIsABool) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    const auto loadWith = [&](const QString &json) {
        writeFile(root + "/.ants/project.json", json);
        return ProjectSettings::load(root).specTestClauseCoverage;
    };
    EXPECT_EQ(loadWith(QStringLiteral("{\"spec_test_clause_coverage\":true}")),
              std::optional<bool>(true));
    EXPECT_EQ(loadWith(QStringLiteral("{\"spec_test_clause_coverage\":false}")),
              std::optional<bool>(false));
    EXPECT_FALSE(loadWith(QStringLiteral("{\"spec_test_clause_coverage\":\"yes\"}"))
                     .has_value())
        << "a string is not a declaration";
    EXPECT_FALSE(loadWith(QStringLiteral("{}")).has_value());

    QString ec, ek, ev;
    const auto bad = ProjectSettings::applyWrite(
        QJsonObject{},
        QJsonObject{{QStringLiteral("spec_test_clause_coverage"), QStringLiteral("yes")}},
        root, &ec, &ek, &ev);
    EXPECT_FALSE(bad.has_value());
    EXPECT_EQ(ec, QStringLiteral("bad_args"));
    const auto good = ProjectSettings::applyWrite(
        QJsonObject{},
        QJsonObject{{QStringLiteral("spec_test_clause_coverage"), true}},
        root, &ec, &ek, &ev);
    ASSERT_TRUE(good.has_value());
    EXPECT_TRUE(good->value(QStringLiteral("spec_test_clause_coverage")).toBool());
}

// ANTS-5728 — `claude_chrome` is a bool, kept by load() and refused by
// applyWrite() when it is anything else, exactly like ANTS-4890's key.
TEST(ProjectSettings, Ants5728ClaudeChromeIsABool) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    const auto loadWith = [&](const QString &json) {
        writeFile(root + "/.ants/project.json", json);
        return ProjectSettings::load(root).claudeChrome;
    };
    EXPECT_EQ(loadWith(QStringLiteral("{\"claude_chrome\":true}")), std::optional<bool>(true));
    EXPECT_EQ(loadWith(QStringLiteral("{\"claude_chrome\":false}")), std::optional<bool>(false));
    EXPECT_FALSE(loadWith(QStringLiteral("{\"claude_chrome\":1}")).has_value())
        << "a number is not a declaration";

    QString ec, ek, ev;
    EXPECT_FALSE(ProjectSettings::applyWrite(
                     QJsonObject{}, QJsonObject{{QStringLiteral("claude_chrome"), 1}},
                     root, &ec, &ek, &ev)
                     .has_value());
    EXPECT_EQ(ec, QStringLiteral("bad_args"));
}

// ANTS-1108 — `release` is two commands that differ, each on one line, so
// that what the Workflow window shows is all that runs.
TEST(ProjectSettings, Ants1108ReleaseIsTwoCommands) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    const auto faulty = [&](const QString &release) {
        const QJsonValue value = QJsonDocument::fromJson("{\"r\":" + release.toUtf8() + "}").object().value("r");
        QString ec, ek, ev;
        const bool refused = !ProjectSettings::applyWrite({}, {{QStringLiteral("release"), value}}, root, &ec, &ek, &ev);
        writeFile(root + "/.ants/project.json", "{\"release\":" + release + "}");
        EXPECT_EQ(ProjectSettings::load(root).release.has_value(), !refused) << release.toStdString();
        EXPECT_EQ(ec, refused ? QStringLiteral("bad_args") : QString());
        return refused;
    };
    EXPECT_FALSE(faulty(QStringLiteral(R"({"rehearse":" ./r check ","publish":"./r go"})")));
    EXPECT_EQ(ProjectSettings::load(root).release->rehearse, QStringLiteral("./r check"));
    EXPECT_EQ(ProjectSettings::load(root).release->publish, QStringLiteral("./r go"));
    for (const char *bad : {R"("./r")", R"({"publish":"b"})", R"({"rehearse":"a","publish":" "})",
                            R"({"rehearse":"a","publish":"a "})", R"({"rehearse":"a","publish":"b\nc"})",
                            R"({"rehearse":"a","publish":3})", R"({"rehearse":"a","publish":"b","x":"c"})"})
        EXPECT_TRUE(faulty(QString::fromUtf8(bad))) << bad;
    EXPECT_TRUE(faulty(QStringLiteral(R"({"rehearse":"a","publish":"b%1c"})").arg(QChar(0x2028)))) << "a hidden line end";
    EXPECT_TRUE(faulty(QStringLiteral(R"({"rehearse":"a","publish":"%1"})").arg(QString(1001, QLatin1Char('b')))));
}

// ANTS-5728 — a launch asks the NEAREST .ants/project.json at or above the
// folder it starts in, so a terminal sitting in a subfolder still gets the
// project's choice. A nearer file decides, even when it says false.
TEST(ProjectSettings, Ants5728ClaudeChromeForWalksUp) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    QDir().mkpath(root + "/a/b");
    // The walk goes to `/`, so this holds only where no folder above the
    // temporary directory declares anything.
    bool declaredAbove = false;
    for (QDir up(root); up.cdUp() && !declaredAbove;)
        declaredAbove = QFileInfo::exists(up.filePath(QStringLiteral(".ants/project.json")));
    if (!declaredAbove) {
        EXPECT_FALSE(ProjectSettings::claudeChromeFor(root + "/a/b")) << "no file anywhere";
    }

    writeFile(root + "/.ants/project.json", QStringLiteral("{\"claude_chrome\":true}"));
    EXPECT_TRUE(ProjectSettings::claudeChromeFor(root));
    EXPECT_TRUE(ProjectSettings::claudeChromeFor(root + "/a/b"));

    writeFile(root + "/a/.ants/project.json", QStringLiteral("{\"claude_chrome\":false}"));
    EXPECT_FALSE(ProjectSettings::claudeChromeFor(root + "/a/b"));
}

// INV-16 (ANTS-6629) — the walk reaches `/`, so a file owned by anyone but
// the trusted uid is skipped. A test cannot create a file another user owns,
// so it asks for a uid that owns none of them.
TEST(ProjectSettings, Ants6629ClaudeChromeForSkipsAForeignOwner) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    writeFile(root + "/.ants/project.json", QStringLiteral("{\"claude_chrome\":true}"));
    const uint mine = QFileInfo(root + "/.ants/project.json").ownerId();
    EXPECT_TRUE(ProjectSettings::claudeChromeFor(root, mine));
    EXPECT_FALSE(ProjectSettings::claudeChromeFor(root, mine + 1))
        << "a file the trusted uid does not own decided the launch";
}

// ANTS-5728 — every place Ants types a Claude Code launch builds it through
// MainWindow::claudeLaunch, so --chrome reaches all four. A literal
// "&& claude" or "\"claude \"" left behind is a launch that skips the key.
TEST(ProjectSettings, Ants5728EveryLaunchUsesTheHelper) {
    const std::string mw = ants_test::slurpFile(srcPath("src/mainwindow.cpp"));
    const std::string menus = ants_test::slurpFile(srcPath("src/mainwindow_menus.cpp"));
    ASSERT_FALSE(mw.empty());
    ASSERT_FALSE(menus.empty());
    EXPECT_FALSE(ants_test::contains(mw, "&& claude")) << "a Projects-dialog launch bypasses claudeLaunch";
    EXPECT_FALSE(ants_test::contains(menus, "QStringLiteral(\"claude \")")) << "the audit launch bypasses claudeLaunch";
    size_t n = 0;
    for (const std::string &s : {mw, menus})
        for (size_t at = s.find("claudeLaunch("); at != std::string::npos;
             at = s.find("claudeLaunch(", at + 1))
            ++n;
    EXPECT_GE(n, 5u) << "the definition plus the four launches";
}

// ANTS-5705 — a project marks its machine-made files in `generated`
// (.ants/project.json) or with `linguist-generated` (.gitattributes).
TEST(ProjectSettings, Ants5705GeneratedGlobsComeFromBothFiles) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    EXPECT_TRUE(ProjectSettings::generatedGlobs(root).isEmpty()) << "neither file exists";

    writeFile(root + "/.ants/project.json",
              QStringLiteral("{\"generated\":[\"ROADMAP.md\",\"docs/roadmap/**\",7,\"\",\"../out\",\"!x\"]}"));
    writeFile(root + "/.gitattributes",
              QStringLiteral("# a comment\n"
                             "gen/*.c linguist-generated=true\n"
                             "*.pb.h text linguist-generated\n"
                             "keep.c -linguist-generated\n"
                             "no.c linguist-generated=false\n"
                             "other.c text\n"));
    const QStringList globs = ProjectSettings::generatedGlobs(root);
    EXPECT_EQ(globs, (QStringList{QStringLiteral("ROADMAP.md"), QStringLiteral("docs/roadmap/**"),
                                  QStringLiteral("gen/*.c"), QStringLiteral("*.pb.h")}));

    const auto gen = [&](const char *rel) {
        return ProjectSettings::isGeneratedPath(QLatin1String(rel), globs);
    };
    EXPECT_TRUE(gen("ROADMAP.md"));
    EXPECT_TRUE(gen("sub/ROADMAP.md")) << "a glob with no slash matches at any depth";
    EXPECT_TRUE(gen("docs/roadmap/0.5.md"));
    EXPECT_TRUE(gen("src/a.pb.h"));
    EXPECT_TRUE(gen("gen/x.c"));
    EXPECT_FALSE(gen("src/gen/x.c")) << "a glob with a slash is anchored at the root";
    EXPECT_FALSE(gen("src/main.cpp"));
    EXPECT_FALSE(gen("keep.c"));
    EXPECT_FALSE(gen("no.c"));
}

// ANTS-5705 — project_settings op:set refuses a `generated` it cannot use.
TEST(ProjectSettings, Ants5705ApplyWriteValidatesGenerated) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    const auto write = [&](const QJsonValue &v, QString *code) {
        QString ek, ev;
        return ProjectSettings::applyWrite(
            QJsonObject{}, QJsonObject{{QStringLiteral("generated"), v}}, root, code, &ek, &ev);
    };
    QString code;
    EXPECT_FALSE(write(QStringLiteral("ROADMAP.md"), &code).has_value());
    EXPECT_EQ(code, QStringLiteral("bad_args"));
    code.clear();
    EXPECT_FALSE(write(QJsonArray{QStringLiteral("../out")}, &code).has_value());
    EXPECT_EQ(code, QStringLiteral("bad_args"));
    code.clear();
    EXPECT_FALSE(write(QJsonArray{}, &code).has_value());
    EXPECT_EQ(code, QStringLiteral("bad_args"));
    const auto ok = write(QJsonArray{QStringLiteral("docs/roadmap/**")}, &code);
    ASSERT_TRUE(ok.has_value());
    EXPECT_EQ(ok->value(QStringLiteral("generated")).toArray(),
              QJsonArray{QStringLiteral("docs/roadmap/**")});
}

// ANTS-5705 — codebase_index leaves a generated file out of the index.
TEST(ProjectSettings, Ants5705CodebaseIndexSkipsGenerated) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    writeFile(root + "/src/alpha.c", cFile("alpha"));
    writeFile(root + "/src/parser_out.c", cFile("made"));
    writeFile(root + "/.ants/project.json", QStringLiteral("{\"generated\":[\"src/parser_out.c\"]}"));
    const CodebaseIndex::Index idx = CodebaseIndex::build(root, 1000);
    EXPECT_EQ(countPath(idx.files, QStringLiteral("src/alpha.c")), 1);
    EXPECT_EQ(countPath(idx.files, QStringLiteral("src/parser_out.c")), 0);
}

// INV-14 (ANTS-6509) — a project.json over kMaxFileBytes is malformed: it
// loads as all-nullopt and is never read whole. The same text unpadded loads.
TEST(ProjectSettings, Ants6509OversizedFileIsMalformed) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    ASSERT_TRUE(QDir(root).mkpath(QStringLiteral("lib")));
    const QString json = QStringLiteral("{\"source_roots\": [\"lib\"]}");

    writeFile(root + "/.ants/project.json", json);
    ASSERT_TRUE(ProjectSettings::load(root).sourceRoots.has_value())
        << "the unpadded file must load, or the next check proves nothing";

    writeFile(root + "/.ants/project.json",
              json + QString(int(ProjectSettings::kMaxFileBytes), QLatin1Char(' ')));
    EXPECT_FALSE(ProjectSettings::load(root).sourceRoots.has_value())
        << "a project.json over the size limit was read and used";
}

// INV-15 (ANTS-6797) — a .gitattributes over 1 MiB declares no generated
// globs and is never read whole. The same text unpadded declares one.
TEST(ProjectSettings, Ants6797OversizedGitattributesDeclaresNothing) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = canon(tmp);
    const QString marked = QStringLiteral("gen/*.c linguist-generated=true\n");

    writeFile(root + "/.gitattributes", marked);
    ASSERT_TRUE(ProjectSettings::generatedGlobs(root).contains(QStringLiteral("gen/*.c")))
        << "the unpadded file must declare the glob, or the next check proves nothing";

    writeFile(root + "/.gitattributes",
              marked + QLatin1Char('#') + QString(1 << 20, QLatin1Char(' ')));
    EXPECT_FALSE(ProjectSettings::generatedGlobs(root).contains(QStringLiteral("gen/*.c")))
        << "a .gitattributes over the size limit was read and used";
}
