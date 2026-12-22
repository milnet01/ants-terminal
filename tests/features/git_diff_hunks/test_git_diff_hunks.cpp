// Feature-conformance test for spec.md (ANTS-3377).
//
// Behavioral + pure: drives GitWrap::parseDiffHunks against literal
// unified-diff fixtures. No git, no QProcess, no repo — the parser is a
// pure byte→struct transform, so every case runs unconditionally. INV-10 is
// the exception: it runs git_state op:diff against a real repository.

#include "gitwrap.h"
#include "remotecontrol.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <gtest/gtest.h>

using GitWrap::DiffFile;
using GitWrap::DiffHunk;

namespace {

const DiffFile *fileFor(const QVector<DiffFile> &v, const QString &path) {
    for (const DiffFile &f : v)
        if (f.path == path) return &f;
    return nullptr;
}

}  // namespace

// INV-1 — a modified file yields its `@@` hunks with parsed start/count and
// the full header line; path comes from the `+++ b/` line.
TEST(GitDiffHunks, ModifiedFileTwoHunks) {
    const QByteArray diff =
        "diff --git a/src/foo.cpp b/src/foo.cpp\n"
        "index 1111111..2222222 100644\n"
        "--- a/src/foo.cpp\n"
        "+++ b/src/foo.cpp\n"
        "@@ -10,3 +10,4 @@ void Foo::bar() {\n"
        " keep\n"
        "-drop\n"
        "+add1\n"
        "+add2\n"
        "@@ -30 +31,2 @@\n"
        "-x\n"
        "+y\n"
        "+z\n";
    const QVector<DiffFile> r = GitWrap::parseDiffHunks(diff, false);
    ASSERT_EQ(r.size(), 1);
    const DiffFile *f = fileFor(r, QStringLiteral("src/foo.cpp"));
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(f->hunks.size(), 2);

    const DiffHunk &h0 = f->hunks.at(0);
    EXPECT_EQ(h0.oldStart, 10);
    EXPECT_EQ(h0.oldCount, 3);
    EXPECT_EQ(h0.newStart, 10);
    EXPECT_EQ(h0.newCount, 4);
    EXPECT_EQ(h0.header,
              QStringLiteral("@@ -10,3 +10,4 @@ void Foo::bar() {"));
    // includeLines=false → no body captured.
    EXPECT_TRUE(h0.lines.isEmpty());

    // INV-2 — an omitted count defaults to 1 (`@@ -30 +31,2 @@`).
    const DiffHunk &h1 = f->hunks.at(1);
    EXPECT_EQ(h1.oldStart, 30);
    EXPECT_EQ(h1.oldCount, 1);   // omitted → 1
    EXPECT_EQ(h1.newStart, 31);
    EXPECT_EQ(h1.newCount, 2);
}

// INV-3 — an added file (`--- /dev/null`) takes its path from `+++ b/` and
// the pre-image hunk range is 0,0.
TEST(GitDiffHunks, AddedFileDevNull) {
    const QByteArray diff =
        "diff --git a/new.txt b/new.txt\n"
        "new file mode 100644\n"
        "index 0000000..e69de29\n"
        "--- /dev/null\n"
        "+++ b/new.txt\n"
        "@@ -0,0 +1,2 @@\n"
        "+hello\n"
        "+world\n";
    const QVector<DiffFile> r = GitWrap::parseDiffHunks(diff, false);
    ASSERT_EQ(r.size(), 1);
    const DiffFile *f = fileFor(r, QStringLiteral("new.txt"));
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(f->hunks.size(), 1);
    EXPECT_EQ(f->hunks.at(0).oldStart, 0);
    EXPECT_EQ(f->hunks.at(0).oldCount, 0);
    EXPECT_EQ(f->hunks.at(0).newStart, 1);
    EXPECT_EQ(f->hunks.at(0).newCount, 2);
}

// INV-4 — a deleted file (`+++ /dev/null`) takes its path from `--- a/`.
TEST(GitDiffHunks, DeletedFileDevNull) {
    const QByteArray diff =
        "diff --git a/gone.txt b/gone.txt\n"
        "deleted file mode 100644\n"
        "index e69de29..0000000\n"
        "--- a/gone.txt\n"
        "+++ /dev/null\n"
        "@@ -1,2 +0,0 @@\n"
        "-bye\n"
        "-now\n";
    const QVector<DiffFile> r = GitWrap::parseDiffHunks(diff, false);
    ASSERT_EQ(r.size(), 1);
    EXPECT_NE(fileFor(r, QStringLiteral("gone.txt")), nullptr);
}

// INV-5 — includeLines captures the raw body (marker included), and a body
// line that itself begins `+++ ` is NOT mistaken for a file header once a
// hunk has opened (the unified-diff ambiguity).
TEST(GitDiffHunks, IncludeLinesAmbiguity) {
    const QByteArray diff =
        "diff --git a/a.txt b/a.txt\n"
        "--- a/a.txt\n"
        "+++ b/a.txt\n"
        "@@ -1,2 +1,3 @@\n"
        " ctx\n"
        "-old\n"
        "+++ new-body-line\n"   // added line whose text starts with "++ "
        "+tail\n";
    const QVector<DiffFile> r = GitWrap::parseDiffHunks(diff, true);
    ASSERT_EQ(r.size(), 1);
    // Path must still be a.txt — the "+++ new-body-line" body line did not
    // hijack the path.
    const DiffFile *f = fileFor(r, QStringLiteral("a.txt"));
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(f->hunks.size(), 1);
    const QStringList &body = f->hunks.at(0).lines;
    ASSERT_EQ(body.size(), 4);
    EXPECT_EQ(body.at(0), QStringLiteral(" ctx"));
    EXPECT_EQ(body.at(1), QStringLiteral("-old"));
    EXPECT_EQ(body.at(2), QStringLiteral("+++ new-body-line"));
    EXPECT_EQ(body.at(3), QStringLiteral("+tail"));
}

// INV-6 — a file with no content hunk (pure rename / mode change) is omitted;
// only the hunk-bearing file survives.
TEST(GitDiffHunks, PureRenameOmitted) {
    const QByteArray diff =
        "diff --git a/old-name.txt b/new-name.txt\n"
        "similarity index 100%\n"
        "rename from old-name.txt\n"
        "rename to new-name.txt\n"
        "diff --git a/edited.cpp b/edited.cpp\n"
        "--- a/edited.cpp\n"
        "+++ b/edited.cpp\n"
        "@@ -5,1 +5,1 @@\n"
        "-a\n"
        "+b\n";
    const QVector<DiffFile> r = GitWrap::parseDiffHunks(diff, false);
    ASSERT_EQ(r.size(), 1);
    EXPECT_NE(fileFor(r, QStringLiteral("edited.cpp")), nullptr);
    EXPECT_EQ(fileFor(r, QStringLiteral("new-name.txt")), nullptr);
}

// INV-7 — empty / hunk-less input yields an empty result (no crash).
TEST(GitDiffHunks, EmptyInput) {
    EXPECT_TRUE(GitWrap::parseDiffHunks(QByteArray(), false).isEmpty());
    EXPECT_TRUE(GitWrap::parseDiffHunks(QByteArray(), true).isEmpty());
}

// ANTS-5111 — a merge-conflict combined diff section after a normal file is a
// file boundary: its lines are not added to the previous file's hunks.
TEST(GitDiffHunks, CombinedDiffIsNotPartOfPreviousFile) {
    // git writes either spelling of the combined header.
    for (const char *header : {"diff --cc ", "diff --combined "}) {
    SCOPED_TRACE(header);
    const QByteArray diff =
        "diff --git a/src/a.cpp b/src/a.cpp\n"
        "--- a/src/a.cpp\n"
        "+++ b/src/a.cpp\n"
        "@@ -1 +1 @@\n"
        "-old\n"
        "+new\n"
        + QByteArray(header) + "src/conflict.cpp\n"
        "index 111,222..333\n"
        "--- a/src/conflict.cpp\n"
        "+++ b/src/conflict.cpp\n"
        "@@@ -1,1 -1,1 +1,5 @@@\n"
        "++<<<<<<< HEAD\n"
        " +ours\n"
        "++=======\n"
        "+ theirs\n"
        "++>>>>>>> branch\n";
    const QVector<DiffFile> r = GitWrap::parseDiffHunks(diff, true);
    ASSERT_EQ(r.size(), 1) << "the combined section was reported as, or merged into, a file";
    const DiffFile *a = fileFor(r, QStringLiteral("src/a.cpp"));
    ASSERT_NE(a, nullptr) << "src/a.cpp lost its path to the combined section's headers";
    ASSERT_EQ(a->hunks.size(), 1);
    EXPECT_EQ(a->hunks.at(0).lines.size(), 2)
        << "combined-diff lines were appended to the previous file's hunk";
    }
}

// INV-9 (ANTS-6650) — a header names the file as it is on disk: the tab git
// appends to a name holding a space is dropped, and a C-quoted name (a quote,
// a backslash, a control byte, or a non-ASCII byte under the default
// core.quotePath) is decoded.
TEST(GitDiffHunks, Ants6650HeaderPathsAreDecoded) {
    const QByteArray diff =
        "diff --git a/my file.txt b/my file.txt\n"
        "--- a/my file.txt\t\n"
        "+++ b/my file.txt\t\n"
        "@@ -1 +1 @@\n"
        "-old\n"
        "+new\n"
        "diff --git \"a/\\303\\251 \\\"q\\\"\\ttab.txt\" \"b/\\303\\251 \\\"q\\\"\\ttab.txt\"\n"
        "--- \"a/\\303\\251 \\\"q\\\"\\ttab.txt\"\t\n"
        "+++ \"b/\\303\\251 \\\"q\\\"\\ttab.txt\"\t\n"
        "@@ -1 +1 @@\n"
        "-old\n"
        "+new\n";
    const QVector<DiffFile> r = GitWrap::parseDiffHunks(diff, false);
    ASSERT_EQ(r.size(), 2);
    EXPECT_EQ(r.at(0).path, QStringLiteral("my file.txt"));
    EXPECT_EQ(r.at(1).path, QString::fromUtf8("\xc3\xa9 \"q\"\ttab.txt"));
    EXPECT_EQ(GitWrap::diffHeaderPath(QStringLiteral("--- /dev/null")), QString());
}

namespace {

bool git6650(const QString &cwd, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(cwd);
    p.start(QStandardPaths::findExecutable(QStringLiteral("git")), args);
    return p.waitForFinished(60000) && p.exitStatus() == QProcess::NormalExit &&
           p.exitCode() == 0;
}

bool write6650(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
}

}  // namespace

// INV-10 (ANTS-6650) — git_state op:diff names files as they are on disk
// whatever the repository's diff settings say: diff.mnemonicPrefix (c/ and i/
// in place of a/ and b/), a name holding a space, a non-ASCII name.
TEST(GitDiffHunks, Ants6650GitStateDiffIgnoresUserDiffSettings) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(git6650(root, {QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(git6650(root, {QStringLiteral("config"), QStringLiteral("diff.mnemonicPrefix"),
                               QStringLiteral("true")}));
    const QString spaced = QStringLiteral("my file.txt");
    const QString accented = QString::fromUtf8("caf\xc3\xa9.txt");
    ASSERT_TRUE(write6650(root + QLatin1Char('/') + spaced, "one\n"));
    ASSERT_TRUE(write6650(root + QLatin1Char('/') + accented, "one\n"));
    ASSERT_TRUE(git6650(root, {QStringLiteral("add"), QStringLiteral("-A")}));

    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdGitState({{QStringLiteral("caller_cwd"), root},
                                            {QStringLiteral("op"), QStringLiteral("diff")},
                                            {QStringLiteral("staged"), true},
                                            {QStringLiteral("hunks"), true}}).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    QSet<QString> paths;
    for (const auto &v : out.value(QStringLiteral("files")).toArray())
        paths.insert(v.toObject().value(QStringLiteral("path")).toString());
    EXPECT_EQ(paths, (QSet<QString>{spaced, accented}))
        << QJsonDocument(out).toJson().toStdString();
}

// ANTS-7294 — the one git path decoder. A short octal escape is not a byte:
// the copy Review Changes had read "\7b" as a NUL and dropped the "b".
TEST(GitDiffHunks, Ants7294UnquotePathDecodesAsGitQuotes) {
    EXPECT_EQ(GitWrap::unquotePath(QStringLiteral("plain name")), QStringLiteral("plain name"));
    EXPECT_EQ(GitWrap::unquotePath(QStringLiteral("\"\\303\\251 \\\"q\\\"\\ttab\"")),
              QString::fromUtf8("\xc3\xa9 \"q\"\ttab"));
    EXPECT_EQ(GitWrap::unquotePath(QStringLiteral("\"a\\7b\"")), QStringLiteral("a7b"));
}

// ANTS-7294 — the one diff --git header parser, moved from Review Changes.
TEST(GitDiffHunks, Ants7294DiffGitHeaderPath) {
    EXPECT_EQ(GitWrap::diffGitHeaderPath(QStringLiteral("diff --git a/x b/y.txt b/x b/y.txt")),
              QStringLiteral("x b/y.txt"));
    EXPECT_EQ(GitWrap::diffGitHeaderPath(QStringLiteral("diff --git \"a/q\\\".md\" \"b/q\\\".md\"")),
              QStringLiteral("q\".md"));
    EXPECT_EQ(GitWrap::diffGitHeaderPath(QStringLiteral("diff --git a/old.txt b/new.txt")),
              QStringLiteral("new.txt"));
    EXPECT_EQ(GitWrap::diffGitHeaderPath(QStringLiteral("+++ b/x")), QString());
}
