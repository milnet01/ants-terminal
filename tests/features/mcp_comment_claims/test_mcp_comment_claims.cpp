// ANTS-5786 — comment_claims. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "commentclaims.h"
#include "fileoutline.h"
#include "paginationengine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QTemporaryDir>

#include <fstream>
#include <memory>
#include <sstream>
#include "../../_support/testfiles.h"

namespace {

void writeFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

// Line numbers are pinned by the tests below.
const QByteArray kA =
    "// src/data.cpp holds \"the quick  brown fox jumps\" as it says.\n"            // 1
    "// src/data.cpp says \"a sentence found nowhere at all\"; \"a phrase near src/data.cpp\".\n" // 2
    "const char *s = \"// see src/missing.cpp ANTS-999\";\n"                       // 3
    "// see docs/gone.md, see `realFunction()`, see ghostFunction(), see addWidget and see the docs.\n" // 4
    "// see QWidget::event(), see helper.h, see MY_MACRO and `see no/such.md`.\n"   // 5
    "// ANTS-2 and ANTS-3 and ANTS-77 and CFG-12.\n"                                // 6
    "/* a ~140-line function\n"                                                     // 7
    " * holds the 5 keys, 3 seconds, 2026-10-19, v1.2 lists and 3, then rows */\n"   // 8
    "int realFunction() { return 0; }\n"                                            // 9
    "// first line of a block\n"                                                    // 10
    "// second line names ANTS-404\n"                                               // 11
    "// two on one line: ANTS-500 ANTS-501\n";                                      // 12

QTemporaryDir *fixture() {
    auto *dir = new QTemporaryDir;
    writeFile(dir->filePath("ROADMAP.md"), "- 📋 [ANTS-1] **One.**\n- ✅ [ANTS-2] **Two.**\n");
    writeFile(dir->filePath("docs/roadmap/0.5.md"), "- ✅ [ANTS-3] **Three.**\n");
    writeFile(dir->filePath("src/data.cpp"), "const char *msg = \"the quick brown fox jumps\";\n");
    writeFile(dir->filePath("src/a.cpp"), kA);
    writeFile(dir->filePath("src/s.py"), "x = \"# not a comment ANTS-600\"\n# ANTS-601 python\n");
    writeFile(dir->filePath("src/s.lua"), "local x = \"-- ANTS-610\" -- ANTS-611 lua\n");
    writeFile(dir->filePath("src/s.sh"), "echo ${#arr} $# # ANTS-620 shell\n");
    writeFile(dir->filePath("tests/test_x.cpp"), "// ANTS-700\n");
    return dir;
}

QJsonObject call(const QTemporaryDir &dir, const QJsonObject &args = {}) {
    return CommentClaims::run(QFileInfo(dir.path()).canonicalFilePath(), args);
}

QList<QJsonObject> rows(const QJsonObject &r, const char *bucket, const QString &kind) {
    QList<QJsonObject> out;
    for (const QJsonValue v : r.value(QLatin1String(bucket)).toArray())
        if (v.toObject().value(QStringLiteral("kind")).toString() == kind) out.append(v.toObject());
    return out;
}

QStringList quotes(const QList<QJsonObject> &rs) {
    QStringList out;
    for (const QJsonObject &o : rs) out.append(o.value(QStringLiteral("quote")).toString());
    return out;
}

} // namespace

TEST(CommentClaims, Inv1CommentsAreHarvested) {
    const QList<CommentClaims::Block> blocks =
        CommentClaims::harvest(QStringLiteral("a.cpp"), QString::fromUtf8(kA));
    for (const CommentClaims::Block &b : blocks)
        for (const CommentClaims::CommentLine &cl : b) EXPECT_NE(cl.line, 3) << "line 3 is a string";
    bool merged = false;
    for (const CommentClaims::Block &b : blocks)
        if (b.size() == 3 && b.at(0).line == 10 && b.at(2).line == 12) merged = true;
    EXPECT_TRUE(merged) << "lines 10 to 12 form one block";

    // Lua and shell are outside the directory walk's languages, so they are
    // named; the Python file is reached by the walk of src.
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"),
                                       QJsonArray{QStringLiteral("src"), QStringLiteral("src/s.lua"),
                                                  QStringLiteral("src/s.sh")}}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();
    const QStringList t = quotes(rows(r, "findings", QStringLiteral("unknown_ticket")));
    EXPECT_TRUE(t.contains(QStringLiteral("ANTS-601")));
    EXPECT_TRUE(t.contains(QStringLiteral("ANTS-611")));
    EXPECT_TRUE(t.contains(QStringLiteral("ANTS-620")));
    EXPECT_FALSE(t.contains(QStringLiteral("ANTS-600")));
    EXPECT_FALSE(t.contains(QStringLiteral("ANTS-610")));
    EXPECT_FALSE(t.contains(QStringLiteral("ANTS-999")));
}

TEST(CommentClaims, Inv2QuotationMissingFromItsFile) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QList<QJsonObject> q = rows(call(*dir), "findings", QStringLiteral("missing_quotation"));
    ASSERT_EQ(q.size(), 1);
    EXPECT_EQ(q.first().value(QStringLiteral("quote")).toString(),
              QStringLiteral("a sentence found nowhere at all"));
    EXPECT_EQ(q.first().value(QStringLiteral("line")).toInt(), 2);
    EXPECT_TRUE(q.first().value(QStringLiteral("why")).toString().contains(QStringLiteral("src/data.cpp")));
}

TEST(CommentClaims, Inv3DeadReference) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QList<QJsonObject> d = rows(call(*dir), "findings", QStringLiteral("dead_reference"));
    const QStringList q = quotes(d);
    EXPECT_EQ(q.size(), 2) << q.join(QStringLiteral(" | ")).toStdString();
    EXPECT_TRUE(q.filter(QStringLiteral("docs/gone.md")).size() == 1);
    EXPECT_TRUE(q.filter(QStringLiteral("ghostFunction")).size() == 1);
    for (const QJsonObject &o : d) EXPECT_EQ(o.value(QStringLiteral("line")).toInt(), 4);
}

// ANTS-6350 — measured on freellmapi: `see lib/alias-merge` names
// client/src/lib/alias-merge.ts, from client/src/pages.
TEST(CommentClaims, Inv3ShorterPathIsNotDead) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeFile(dir.filePath("client/lib/alias-merge.ts"), "");
    writeFile(dir.filePath("other/lib/alias-merge.js"), "");
    writeFile(dir.filePath("server/db/pricing.cpp"), "");
    writeFile(dir.filePath("server/db/tables/users.sql"), "");
    writeFile(dir.filePath("build/dep/noise.cpp"), "");
    writeFile(dir.filePath("src/a.cpp"),
              "// see lib/alias-merge\n"        // no extension, two files match
              "// see db/pricing.cpp\n"         // a shorter path
              "// see db/tables\n"              // a directory
              "// see db/ricing.cpp\n"          // part of a segment: dead
              "// see dep/noise.cpp\n"          // a noise directory: dead
              "// see lib/alias-merge.cpp\n");  // the wrong extension: dead
    const QStringList q = quotes(rows(call(dir), "findings", QStringLiteral("dead_reference")));
    EXPECT_EQ(q, (QStringList{QStringLiteral("see db/ricing.cpp"),
                              QStringLiteral("see dep/noise.cpp"),
                              QStringLiteral("see lib/alias-merge.cpp")}))
        << q.join(QStringLiteral(" | ")).toStdString();
}

// ANTS-6628 — when the path index is capped, a reference it cannot find is
// counted in scanned.paths_unchecked, never reported dead.
TEST(CommentClaims, Inv3bCappedPathIndexCountsUnchecked) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeFile(dir.filePath("db/one.cpp"), "");
    writeFile(dir.filePath("db/two.cpp"), "");
    writeFile(dir.filePath("src/a.cpp"), "// see db/missing.cpp\n");
    const QJsonObject full = call(dir);
    EXPECT_EQ(quotes(rows(full, "findings", QStringLiteral("dead_reference"))),
              QStringList{QStringLiteral("see db/missing.cpp")});
    EXPECT_EQ(full.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("paths_unchecked")).toInt(), 0);

    const int was = CommentClaims::setMaxPathsForTest(1);
    const QJsonObject capped = call(dir);
    CommentClaims::setMaxPathsForTest(was);
    EXPECT_TRUE(rows(capped, "findings", QStringLiteral("dead_reference")).isEmpty())
        << QJsonDocument(capped).toJson().constData();
    EXPECT_EQ(capped.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("paths_unchecked")).toInt(), 1);
}

TEST(CommentClaims, Inv4UnknownTicket) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QStringList t = quotes(rows(call(*dir), "findings", QStringLiteral("unknown_ticket")));
    EXPECT_TRUE(t.contains(QStringLiteral("ANTS-77")));
    EXPECT_FALSE(t.contains(QStringLiteral("ANTS-2")));
    EXPECT_FALSE(t.contains(QStringLiteral("ANTS-3"))) << "an archived id counts";
    EXPECT_FALSE(t.contains(QStringLiteral("CFG-12"))) << "another prefix is not checked";
}

// ANTS-5795 — an id the changelog cites is a real item that left the roadmap.
TEST(CommentClaims, Inv4ChangelogIdIsKnown) {
    QTemporaryDir dir;
    writeFile(dir.filePath("ROADMAP.md"), "- 📋 [ANTS-1] **One.**\n");
    writeFile(dir.filePath("CHANGELOG.md"),
              "## [0.1.0]\n- **ANTS-4 — Four shipped.**\n- **Five shipped.** (ANTS-5)\n");
    writeFile(dir.filePath("src/c.cpp"), "// ANTS-4 and ANTS-5 did this. ANTS-78 did not.\n");
    const QStringList t = quotes(rows(call(dir), "findings", QStringLiteral("unknown_ticket")));
    EXPECT_EQ(t, (QStringList{QStringLiteral("ANTS-78")}))
        << t.join(QStringLiteral(" | ")).toStdString();
}

// ANTS-7298 — measured on this project: 27 of 27 unknown_ticket rows were
// false. A version is not an id, an id below the prefix's first roadmap item
// is an example, a prefix seen only on an indented body line is another
// project's example, and an id repeated on a line is one claim.
TEST(CommentClaims, Ants7298ExampleIdsAreNotClaims) {
    QTemporaryDir dir;
    writeFile(dir.filePath("ROADMAP.md"),
              "- 📋 [ANTS-1001] **One.**\n  - ✅ [DEMO-0003] **An example in a body.**\n");
    writeFile(dir.filePath("src/c.cpp"),
              "// the C0 strip came in ANTS-0.7.52; an example id is ANTS-0042.\n"
              "// ANTS-1 and ANTS-999 sit below the first item.\n"
              "// DEMO-0057 is another project's example.\n"
              "// ANTS-1077 and ANTS-1077 again, then ANTS-1078.\n");
    const QJsonObject r = call(dir);
    EXPECT_EQ(quotes(rows(r, "findings", QStringLiteral("unknown_ticket"))),
              (QStringList{QStringLiteral("ANTS-1077"), QStringLiteral("ANTS-1078")}))
        << QJsonDocument(r).toJson().constData();
}

// ANTS-6784 — measured on OneUp: a roadmap item quoting `**INV-1**` made INV a
// ticket prefix, and a pair of flags read as a path.
TEST(CommentClaims, Inv4InvariantIdsAndFlagsAreNotClaims) {
    QTemporaryDir dir;
    writeFile(dir.filePath("ROADMAP.md"),
              "- 📋 [ANTS-1] **One.**\n  - **INV-1** Every theme supplies every key.\n");
    writeFile(dir.filePath("src/c.py"),
              "# INV-9 holds here; see --skip-repo/--auto-skip-repos. ANTS-78 did not.\n");
    const QJsonObject r = call(dir);
    EXPECT_EQ(quotes(rows(r, "findings", QStringLiteral("unknown_ticket"))),
              (QStringList{QStringLiteral("ANTS-78")}))
        << QJsonDocument(r).toJson().constData();
    EXPECT_TRUE(rows(r, "findings", QStringLiteral("dead_reference")).isEmpty())
        << QJsonDocument(r).toJson().constData();
}

TEST(CommentClaims, Inv5CensusNumbers) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QList<QJsonObject> c = rows(call(*dir), "candidates", QStringLiteral("census_number"));
    const QStringList q = quotes(c);
    EXPECT_EQ(q, (QStringList{QStringLiteral("~140-line"), QStringLiteral("5 keys")}))
        << q.join(QStringLiteral(" | ")).toStdString();
    EXPECT_EQ(c.value(0).value(QStringLiteral("line")).toInt(), 7);
    EXPECT_EQ(c.value(1).value(QStringLiteral("line")).toInt(), 8);
}

TEST(CommentClaims, Inv5NumbersThatAreNotCounts) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/n.cpp"),
              "// §2 expects, § 3 keeps, §§ 4 and 5 holds, SS 6 says.\n"
              "// step 6 raises, Decision 10 refuses, section 7 lists, steps 8, 9 and 11 runs.\n"
              "// a 404 keeps, a 400 names it, $2 holds, UTA-0432 headers.\n"
              "// 90 degrees, 16 bytes, 8 bits, 32 pixels.\n"
              // Each of these is a count, and stays a candidate.
              "// the 7 keys, 404 files, 123 keeps, ~60 KB.\n");
    const QStringList q = quotes(rows(call(dir), "candidates", QStringLiteral("census_number")));
    EXPECT_EQ(q, (QStringList{QStringLiteral("~60 KB"), QStringLiteral("7 keys"),
                              QStringLiteral("404 files"), QStringLiteral("123 keeps")}))
        << q.join(QStringLiteral(" | ")).toStdString();
}

// ANTS-6140 — `~ 3` (a space after the tilde) is one claim, not two: the
// approximate pass marks the digit, which the later passes key on.
TEST(CommentClaims, Ants6140SpacedTildeIsOneClaim) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/t.cpp"), "// about ~ 3 lines of setup.\n");
    const QStringList q = quotes(rows(call(dir), "candidates", QStringLiteral("census_number")));
    EXPECT_EQ(q, QStringList{QStringLiteral("~ 3 lines")})
        << q.join(QStringLiteral(" | ")).toStdString();
}

TEST(CommentClaims, Inv6StableIds) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject r = call(*dir);
    QStringList ids;
    for (const QJsonObject &o : rows(r, "findings", QStringLiteral("unknown_ticket")))
        ids.append(o.value(QStringLiteral("id")).toString());
    EXPECT_TRUE(ids.contains(QStringLiteral("src/a.cpp:11:unknown_ticket:0")));
    EXPECT_TRUE(ids.contains(QStringLiteral("src/a.cpp:12:unknown_ticket:0")));
    EXPECT_TRUE(ids.contains(QStringLiteral("src/a.cpp:12:unknown_ticket:1")));
    EXPECT_EQ(QJsonDocument(call(*dir)).toJson(), QJsonDocument(r).toJson());
}

TEST(CommentClaims, Inv7ScopeAndCounts) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("src/moc_gen.cpp"), "// ANTS-701 in a generated file\n");
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"), QJsonArray{QStringLiteral(".")}}});
    const QJsonObject s = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(s.value(QStringLiteral("skipped_tests")).toInt(), 1);
    EXPECT_EQ(s.value(QStringLiteral("skipped_generated")).toInt(), 1);
    EXPECT_FALSE(quotes(rows(r, "findings", QStringLiteral("unknown_ticket"))).contains(QStringLiteral("ANTS-701")));
    EXPECT_EQ(r.value(QStringLiteral("limit")).toInt(), 500) << "the default limit";
    EXPECT_GT(s.value(QStringLiteral("comments")).toInt(), 0);
    EXPECT_EQ(s.value(QStringLiteral("symbols_unchecked")).toInt(), 0);
    EXPECT_FALSE(quotes(rows(r, "findings", QStringLiteral("unknown_ticket"))).contains(QStringLiteral("ANTS-700")));

    const QJsonObject withTests = call(*dir, {{QStringLiteral("paths"), QJsonArray{QStringLiteral(".")}},
                                              {QStringLiteral("include_tests"), true}});
    EXPECT_TRUE(quotes(rows(withTests, "findings", QStringLiteral("unknown_ticket")))
                    .contains(QStringLiteral("ANTS-700")));

    const QJsonObject capped = call(*dir, {{QStringLiteral("limit"), 1}});
    EXPECT_EQ(capped.value(QStringLiteral("findings")).toArray().size(), 1);
    EXPECT_GT(capped.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("findings_total")).toInt(), 1);
    EXPECT_TRUE(capped.value(QStringLiteral("scanned")).toObject()
                    .value(QStringLiteral("rows_truncated")).toBool());
    EXPECT_FALSE(s.value(QStringLiteral("rows_truncated")).toBool());
}

// ANTS-7813 — findings are never cut; candidates are cut to keep the
// reply under the soft cap, so it never spills with the findings left out of
// its preview. The cut is said: rows_truncated and a hint naming the counts.
TEST(CommentClaims, Ants7813FindingsSurviveACandidateFlood) {
    QTemporaryDir dir;
    writeFile(dir.filePath("ROADMAP.md"), "- 📋 [ANTS-1] **One.**\n");
    QByteArray body = "// ANTS-404 is not on the roadmap.\n";
    for (int i = 0; i < 400; ++i)
        body += "// this block reads the 7 keys from the settings file.\n";
    writeFile(dir.filePath("src/flood.cpp"), body);

    const QJsonObject r = call(dir);
    const QJsonObject s = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(quotes(rows(r, "findings", QStringLiteral("unknown_ticket"))),
              QStringList{QStringLiteral("ANTS-404")});
    EXPECT_EQ(s.value(QStringLiteral("candidates_total")).toInt(), 400);
    const int sent = r.value(QStringLiteral("candidates")).toArray().size();
    EXPECT_GT(sent, 0);
    EXPECT_LT(sent, 400);
    EXPECT_LE(QJsonDocument(r).toJson(QJsonDocument::Compact).size(),
              PaginationEngine::softCapBytes());
    EXPECT_TRUE(s.value(QStringLiteral("rows_truncated")).toBool());
    // ANTS-7967 — the cut names the next page, and offset reaches it.
    EXPECT_TRUE(r.value(QStringLiteral("truncated")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("next_offset")).toInt(), sent);
    EXPECT_TRUE(r.value(QStringLiteral("warning")).toString()
                    .contains(QStringLiteral("1 to %1 of 400").arg(sent)))
        << r.value(QStringLiteral("warning")).toString().toStdString();
    int seen = 0, offset = 0;
    for (int page = 0; page < 40; ++page) {
        const QJsonObject p = call(dir, {{QStringLiteral("offset"), offset}});
        seen += p.value(QStringLiteral("candidates")).toArray().size();
        if (!p.contains(QStringLiteral("next_offset"))) break;
        offset = p.value(QStringLiteral("next_offset")).toInt();
    }
    EXPECT_EQ(seen, 400);

    // ANTS-6427 — offload:true sends the reply to a file, so nothing is cut
    // for size; `limit` still caps. offload:false keeps the size cut.
    const QJsonObject whole = call(dir, {{QStringLiteral("offload"), true}});
    EXPECT_EQ(whole.value(QStringLiteral("candidates")).toArray().size(), 400);
    EXPECT_FALSE(whole.contains(QStringLiteral("warning")));
    EXPECT_FALSE(whole.value(QStringLiteral("scanned")).toObject()
                     .value(QStringLiteral("rows_truncated")).toBool());
    EXPECT_EQ(call(dir, {{QStringLiteral("offload"), true}, {QStringLiteral("limit"), 300}})
                  .value(QStringLiteral("candidates")).toArray().size(), 300);
    EXPECT_LT(call(dir, {{QStringLiteral("offload"), false}})
                  .value(QStringLiteral("candidates")).toArray().size(), 400);

    // A reply under the cap is untouched: no warning, nothing marked cut.
    std::unique_ptr<QTemporaryDir> small(fixture());
    const QJsonObject s2 = call(*small);
    EXPECT_FALSE(s2.contains(QStringLiteral("warning")));
    EXPECT_FALSE(s2.value(QStringLiteral("scanned")).toObject()
                     .value(QStringLiteral("rows_truncated")).toBool());
}

TEST(CommentClaims, Inv10ShellFilesAndUnreadFiles) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("src/c.fish"), "# ANTS-630 fish\n");
    writeFile(dir->filePath("src/c.zsh"), "# ANTS-631 zsh\n");
    writeFile(dir->filePath("src/c.ksh"), "# ANTS-632 ksh\n");
    writeFile(dir->filePath("src/_completion"), "#compdef demoreel\n# ANTS-633 completion\n");
    writeFile(dir->filePath("src/runner"), "#!/usr/bin/env bash\n# ANTS-634 script\n");
    writeFile(dir->filePath("src/notes.txt"), "# ANTS-635 not code\n");
    writeFile(dir->filePath("src/noder"), "#!/usr/bin/env node\n# ANTS-636 another syntax\n");
    QJsonArray paths;
    for (const char *p : {"src/c.fish", "src/c.zsh", "src/c.ksh", "src/_completion", "src/runner",
                          "src/notes.txt", "src/noder"})
        paths.append(QString::fromLatin1(p));
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"), paths}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();

    const QStringList t = quotes(rows(r, "findings", QStringLiteral("unknown_ticket")));
    for (const char *id : {"ANTS-630", "ANTS-631", "ANTS-632", "ANTS-633", "ANTS-634"})
        EXPECT_TRUE(t.contains(QString::fromLatin1(id))) << id;
    EXPECT_FALSE(t.contains(QStringLiteral("ANTS-635")));
    EXPECT_FALSE(t.contains(QStringLiteral("ANTS-636")));

    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unread_files")).toInt(), 2);
    QStringList notCovered;
    for (const QJsonValue v : r.value(QStringLiteral("not_covered")).toArray())
        notCovered.append(v.toString());
    const QString named = notCovered.filter(QStringLiteral("src/notes.txt")).value(0);
    EXPECT_TRUE(named.contains(QStringLiteral("src/noder"))) << notCovered.join('\n').toStdString();
    EXPECT_FALSE(named.contains(QStringLiteral("src/runner")));
    EXPECT_FALSE(notCovered.filter(QStringLiteral("extensionless")).isEmpty())
        << "a directory walk does not reach these, and the reply must say so";

    // A long list is cut, and the count stays whole.
    std::unique_ptr<QTemporaryDir> many(fixture());
    QJsonArray lots;
    for (int i = 0; i < 25; ++i) {
        const QString rel = QStringLiteral("src/n%1.txt").arg(i);
        writeFile(many->filePath(rel), "x\n");
        lots.append(rel);
    }
    const QJsonObject cut = call(*many, {{QStringLiteral("paths"), lots}});
    EXPECT_EQ(cut.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unread_files")).toInt(), 25);
    QStringList cutLines;
    for (const QJsonValue v : cut.value(QStringLiteral("not_covered")).toArray())
        cutLines.append(v.toString());
    EXPECT_FALSE(cutLines.filter(QStringLiteral("and 5 more")).isEmpty()) << cutLines.join('\n').toStdString();
}

TEST(CommentClaims, Inv11MoreSlashCommentSuffixes) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QList<const char *> suffixes = {"tsx", "jsx", "mjs", "cjs", "uc", "vsh", "fsh"};
    int id = 640;
    QStringList expected;
    for (const char *s : suffixes) {
        const QString ticket = QStringLiteral("ANTS-%1").arg(id++);
        writeFile(dir->filePath(QStringLiteral("src/m.%1").arg(QLatin1String(s))),
                  QStringLiteral("// %1\n").arg(ticket).toUtf8());
        expected.append(ticket);
    }
    // A page's own text has no `//` comments (Inv15 covers its script blocks).
    writeFile(dir->filePath("src/page.html"), "// ANTS-660 page text\n");
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"), QJsonArray{QStringLiteral("src")}}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();

    const QStringList t = quotes(rows(r, "findings", QStringLiteral("unknown_ticket")));
    for (const QString &ticket : expected)
        EXPECT_TRUE(t.contains(ticket)) << ticket.toStdString() << "\n"
                                        << QJsonDocument(r).toJson().constData();
    EXPECT_FALSE(t.contains(QStringLiteral("ANTS-660")));
}

// ANTS-7443 (F437) — the comment scanner takes its C-family suffixes from
// FileOutline's lists, so every suffix those lists know is read here too.
TEST(CommentClaims, Inv13SharedSuffixListsReachTheScanner) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    QStringList suffixes = FileOutline::glslExtensions();
    suffixes << QStringLiteral("kts") << QStringLiteral("scala") << QStringLiteral("sc")
             << QStringLiteral("php");
    int id = 7000;
    QStringList expected;
    QJsonArray paths;
    for (const QString &s : std::as_const(suffixes)) {
        const QString ticket = QStringLiteral("ANTS-%1").arg(id++);
        const QString rel = QStringLiteral("src/m.%1").arg(s);
        writeFile(dir->filePath(rel), QStringLiteral("// %1\n").arg(ticket).toUtf8());
        paths.append(rel);
        expected.append(ticket);
    }
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"), paths}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();

    const QStringList t = quotes(rows(r, "findings", QStringLiteral("unknown_ticket")));
    for (const QString &ticket : expected)
        EXPECT_TRUE(t.contains(ticket)) << ticket.toStdString() << "\n"
                                        << QJsonDocument(r).toJson().constData();
}

// ANTS-6909 — JSON with comments (Cloudflare's wrangler.jsonc), named in
// `paths`: a directory walk does not reach it, as INV-10's shell files.
TEST(CommentClaims, Inv12JsonWithCommentsNamedInPaths) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("relay/wrangler.jsonc"),
              "{\n  // ANTS-670 line comment\n  \"name\": \"relay\"\n}\n");
    writeFile(dir->filePath("relay/settings.json5"),
              "{\n  /* ANTS-671 block comment */\n  limit: 5,\n}\n");
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"),
        QJsonArray{QStringLiteral("relay/wrangler.jsonc"),
                   QStringLiteral("relay/settings.json5")}}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();

    const QStringList t = quotes(rows(r, "findings", QStringLiteral("unknown_ticket")));
    EXPECT_TRUE(t.contains(QStringLiteral("ANTS-670"))) << QJsonDocument(r).toJson().constData();
    EXPECT_TRUE(t.contains(QStringLiteral("ANTS-671"))) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unread_files")).toInt(), 0);
}

TEST(CommentClaims, Inv14PackagingFilesAreRead) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("pkg/PKGBUILD"), "# ANTS-680 here\npkgname=x\n");
    writeFile(dir->filePath("pkg/debian/rules"), "#!/usr/bin/make -f\n# ANTS-681 here\n%:\n");
    writeFile(dir->filePath("pkg/app.spec"), "# ANTS-682 here\nName: app\n");
    writeFile(dir->filePath("pkg/info.cpp.in"), "// ANTS-683 here\nint x = @X@;\n");
    writeFile(dir->filePath("pkg/odd.in"), "// ANTS-684 here\n");
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"),
        QJsonArray{"pkg/PKGBUILD", "pkg/debian/rules", "pkg/app.spec", "pkg/info.cpp.in", "pkg/odd.in"}}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();
    QStringList t = quotes(rows(r, "findings", QStringLiteral("unknown_ticket")));
    t.sort();
    EXPECT_EQ(t, (QStringList{"ANTS-680", "ANTS-681", "ANTS-682", "ANTS-683"}))
        << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unread_files")).toInt(), 1) << "odd.in makes no known file";
}

// ANTS-7869 — a page's comments, those in its script and style blocks, and a
// stylesheet's are read, each at its own line.
TEST(CommentClaims, Inv15PagesAndStyleSheetsAreRead) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("src/page.html"),
              "<!-- ANTS-801 markup -->\n"                                  // 1
              "<p>// ANTS-802 text</p>\n"                                    // 2
              "{# ANTS-803\n   template #}\n"                              // 3-4
              "<script\n   type=\"module\">\n"                            // 5-6
              "const u = \"// ANTS-804\";\n// ANTS-805 script\n"         // 7-8
              "</script>\n"                                                  // 9
              "<style>\n/* ANTS-806 style */\n</style>\n"                 // 10-12
              "<!-- ANTS-807 after -->\n");                                  // 13
    writeFile(dir->filePath("src/site.css"), "a { background: url(https://x/ANTS-808); } /* ANTS-809 */\n");
    writeFile(dir->filePath("src/site.scss"), "// ANTS-810 sass\n");
    writeFile(dir->filePath("src/skip.css"), "/* ANTS-811 */\n");
    const QJsonObject r = call(*dir, {{QStringLiteral("exclude"), QJsonArray{QStringLiteral("skip.css")}}});
    QMap<QString, int> at;
    for (const QJsonObject &o : rows(r, "findings", QStringLiteral("unknown_ticket")))
        at.insert(o.value(QStringLiteral("quote")).toString(), o.value(QStringLiteral("line")).toInt());
    const QMap<QString, int> want = {{QStringLiteral("ANTS-801"), 1}, {QStringLiteral("ANTS-803"), 3},
                                     {QStringLiteral("ANTS-805"), 8}, {QStringLiteral("ANTS-806"), 11},
                                     {QStringLiteral("ANTS-807"), 13}, {QStringLiteral("ANTS-809"), 1},
                                     {QStringLiteral("ANTS-810"), 1}};
    for (auto it = want.cbegin(); it != want.cend(); ++it)
        EXPECT_EQ(at.value(it.key()), it.value()) << it.key().toStdString();
    for (const char *no : {"ANTS-802", "ANTS-804", "ANTS-808", "ANTS-811"})
        EXPECT_FALSE(at.contains(QLatin1String(no))) << no;
}

TEST(CommentClaims, Inv8Refusals) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const auto code = [&](const QJsonObject &args) {
        return call(*dir, args).value(QStringLiteral("code")).toString();
    };
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{1}}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("limit"), 0}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("limit"), 5001}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{QStringLiteral("../outside")}}}),
              QStringLiteral("bad_path"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{QStringLiteral("missing")}}}),
              QStringLiteral("bad_path"));
}

TEST(CommentClaims, Inv9Wiring) {
    const auto slurp = [](const char *rel) {
        return ants_test::slurpFile(std::string(ANTS_SRC_DIR) + rel);
    };
    const std::string reg = slurp("/mcptoolregistry.cpp");
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(reg.empty());
    ASSERT_FALSE(ci.empty());
    const auto at = reg.find("registerToolProvider(\"comment_claims\"");
    ASSERT_NE(at, std::string::npos);
    // ANTS-3681 — the registration entry, bounded by the next one.
    EXPECT_NE(ants_test::regionBetween(reg, "registerToolProvider(\"comment_claims\"",
                                       "registerToolProvider(")
                  .find("CallerCwdContract::Required"),
              std::string::npos);
    // The entry sits in the forwards list, which registerProjectScopedVerbs
    // runs. test_mcp_undeclared_args_refused owns the closed-schema check.
    EXPECT_NE(ants_test::slurpFunctionBody(
                  reg, "void registerRcForwards(ToolSink &sink, const RemoteControlGetter &rc) {")
                  .find("registerToolProvider(\"comment_claims\""),
              std::string::npos);
    EXPECT_NE(ants_test::slurpFunctionBody(reg, "void registerProjectScopedVerbs(")
                  .find("registerRcForwards(sink, rc);"),
              std::string::npos);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"comment_claims\"))"), std::string::npos);
    const auto schema = ci.find("t[\"name\"] = \"comment_claims\";");
    ASSERT_NE(schema, std::string::npos);
    const auto end = ci.find("tools.append(t);", schema);
    ASSERT_NE(end, std::string::npos);
    const std::string body = ci.substr(schema, end - schema);
    EXPECT_NE(body.find("schema[\"type\"] = \"object\";"), std::string::npos);
}

// ANTS-6453 — a comment naming a file outside the root does not get that file
// read: its quotation is reported missing, not confirmed from the outside file.
TEST(CommentClaims, Ants6453FileOutsideRootIsNotRead) {
    QTemporaryDir parent;
    ASSERT_TRUE(parent.isValid());
    writeFile(parent.filePath("out/secret.txt"), "the hidden secret phrase here\n");
    writeFile(parent.filePath("proj/src/a.cpp"),
              "// ../out/secret.txt holds \"the hidden secret phrase here\" as it says.\n");
    const QJsonObject r = CommentClaims::run(
        QFileInfo(parent.filePath("proj")).canonicalFilePath(), {});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(quotes(rows(r, "findings", QStringLiteral("missing_quotation"))),
              QStringList{QStringLiteral("the hidden secret phrase here")})
        << QJsonDocument(r).toJson().constData();
}
