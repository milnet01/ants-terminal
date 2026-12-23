// ANTS-5787 — function_sizes. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "functionsizes.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <fstream>
#include <sstream>

namespace {

void writeFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

QJsonObject call(const QTemporaryDir &dir, const QJsonObject &args = {}) {
    return FunctionSizes::run(QFileInfo(dir.path()).canonicalFilePath(), args);
}

QJsonObject rowFor(const QJsonObject &r, const QString &symbol) {
    for (const QJsonValue v : r.value(QStringLiteral("functions")).toArray())
        if (v.toObject().value(QStringLiteral("symbol")).toString() == symbol)
            return v.toObject();
    return {};
}

// short_one: 3 lines; long_one: 7 lines with a brace in a string and a
// comment; a declaration with no body.
const QByteArray kCpp =
    "int declared(int x);\n"                  // 1
    "int short_one(int x) {\n"                // 2
    "    return x;\n"                         // 3
    "}\n"                                     // 4
    "int long_one(int x) {\n"                 // 5
    "    const char *s = \"}\"; // }\n"       // 6
    "    if (x) {\n"                          // 7
    "        x++;\n"                          // 8
    "    }\n"                                 // 9
    "    return x;\n"                         // 10
    "}\n";                                    // 11

} // namespace

TEST(FunctionSizes, Inv1RankedLongestFirst) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"), kCpp);
    const QJsonObject r = call(dir);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();
    const QJsonArray rows = r.value(QStringLiteral("functions")).toArray();
    ASSERT_EQ(rows.size(), 2);
    EXPECT_EQ(rows.at(0).toObject().value(QStringLiteral("symbol")).toString(),
              QStringLiteral("long_one"));
    EXPECT_EQ(rows.at(0).toObject().value(QStringLiteral("lines")).toInt(), 7);
    EXPECT_EQ(rows.at(1).toObject().value(QStringLiteral("lines")).toInt(), 3);

    const QJsonObject capped = call(dir, {{QStringLiteral("top"), 1}});
    EXPECT_EQ(capped.value(QStringLiteral("functions")).toArray().size(), 1);
    EXPECT_EQ(capped.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("functions_measured")).toInt(), 2);
}

// INV-1 — equal lengths rank by file, then by body_start.
TEST(FunctionSizes, Inv1TiesRankByFileThenBodyStart) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/b.cpp"), "int bee(int x) {\n    return x;\n}\n");
    writeFile(dir.filePath("src/a.cpp"),
              "int zed(int x) {\n    return x;\n}\n"
              "int abe(int x) {\n    return x;\n}\n");
    const QJsonArray rows = call(dir).value(QStringLiteral("functions")).toArray();
    QStringList order;
    for (const QJsonValue v : rows)
        order << v.toObject().value(QStringLiteral("symbol")).toString();
    EXPECT_EQ(order.join(QLatin1Char(' ')), QStringLiteral("zed abe bee"));
}

TEST(FunctionSizes, Inv2BraceBodyEndsAtItsBrace) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"), kCpp);
    const QJsonObject r = call(dir);
    const QJsonObject longOne = rowFor(r, QStringLiteral("long_one"));
    EXPECT_EQ(longOne.value(QStringLiteral("body_start")).toInt(), 5);
    EXPECT_EQ(longOne.value(QStringLiteral("body_end")).toInt(), 11);
    EXPECT_EQ(longOne.value(QStringLiteral("file")).toString(), QStringLiteral("src/a.cpp"));
    EXPECT_TRUE(rowFor(r, QStringLiteral("declared")).isEmpty())
        << "a declaration with no body is not a row";
}

TEST(FunctionSizes, Inv2aNoBraceBodyIsUnmeasured) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/k.kt"),
              "fun expr(x: Int) = x + 1\n"   // 1 — no brace body
              "fun braced(x: Int): Int {\n"   // 2
              "    return x\n"                // 3
              "}\n");                         // 4
    writeFile(dir.filePath("src/r.rb"),
              "def ruby_one\n"
              "  1\n"
              "end\n");
    const QJsonObject r = call(dir);
    EXPECT_TRUE(rowFor(r, QStringLiteral("expr")).isEmpty())
        << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(rowFor(r, QStringLiteral("braced")).value(QStringLiteral("body_end")).toInt(), 4);
    EXPECT_TRUE(rowFor(r, QStringLiteral("ruby_one")).isEmpty());
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unmeasured")).toInt(), 2);
    const QJsonArray named = r.value(QStringLiteral("unmeasured")).toArray();
    ASSERT_EQ(named.size(), 2);
    QStringList where;
    for (const QJsonValue v : named) {
        const QJsonObject o = v.toObject();
        where << QStringLiteral("%1:%2:%3").arg(o.value(QStringLiteral("file")).toString())
                     .arg(o.value(QStringLiteral("line")).toInt())
                     .arg(o.value(QStringLiteral("symbol")).toString());
        EXPECT_FALSE(o.value(QStringLiteral("why")).toString().isEmpty());
    }
    EXPECT_TRUE(where.contains(QStringLiteral("src/k.kt:1:expr"))) << where.join(' ').toStdString();
    EXPECT_TRUE(where.contains(QStringLiteral("src/r.rb:1:ruby_one"))) << where.join(' ').toStdString();
    EXPECT_EQ(r.value(QStringLiteral("not_covered")).toArray().size(), 1);
}

// ANTS-6783 — shell has no C comments: a glob `"$d"/*.repo` hid every brace to
// the end of the file, so a short function took the file's last `}`. A `#`
// comment, a '…' string, an escaped brace and a heredoc body hold no body brace.
TEST(FunctionSizes, Inv2bShellBodyEndsAtItsBrace) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/u.sh"),
              "copy() {\n"                                       // 1
              "    cp \"$d\"/*.repo \"$t\"/ || { return 0; }\n"  // 2
              "    echo '}' \\{ # don't } count\n"               // 3
              "    echo \"a\n"                                   // 4
              "}\"\n"                                            // 5, inside the string
              "}\n"                                              // 6
              "second() {\n"                                     // 7
              "    cat <<-'EOF' | wc\n"                          // 8
              "it's } here\n"                                    // 9, heredoc body
              "    EOF\n"                                        // 10
              "}\n");                                            // 11
    const QJsonObject r = call(dir);
    const QJsonObject copy = rowFor(r, QStringLiteral("copy"));
    EXPECT_EQ(copy.value(QStringLiteral("body_end")).toInt(), 6)
        << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(copy.value(QStringLiteral("nesting_depth")).toInt(), 2);
    EXPECT_EQ(rowFor(r, QStringLiteral("second")).value(QStringLiteral("body_end")).toInt(), 11);
}

// ANTS-6352 — a named Python script with no extension is measured, not counted
// as a scanned file holding no functions.
TEST(FunctionSizes, Inv10ExtensionlessPythonScriptIsMeasured) {
    QTemporaryDir dir;
    writeFile(dir.filePath("tools/lane-verify"),
              "#!/usr/bin/env python3\n"  // 1
              "def main():\n"             // 2
              "    return 1\n"            // 3
              "main()\n");                // 4
    const QJsonObject r = call(dir, {{QStringLiteral("paths"),
                                      QJsonArray{QStringLiteral("tools/lane-verify")}}});
    const QJsonObject row = rowFor(r, QStringLiteral("main"));
    EXPECT_EQ(row.value(QStringLiteral("body_end")).toInt(), 3)
        << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("top_level_lines")).toInt(), 1);
    EXPECT_TRUE(r.value(QStringLiteral("not_covered")).toArray().at(0).toString()
                    .contains(QStringLiteral("extensionless")));
}

// ANTS-5800 — a script's main body is code no function holds, so ranking only
// its small functions read as full coverage.
TEST(FunctionSizes, Inv9TopLevelCodeIsMeasured) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/run.sh"),
              "#!/bin/sh\n"          // 1, a comment
              "echo one\n"           // 2
              "\n"
              "small() {\n"          // 4
              "    echo body\n"
              "}\n"                  // 6
              "# a comment\n"
              "echo two\n"           // 8
              "echo three\n");       // 9
    writeFile(dir.filePath("src/m.py"),
              "import os\n"          // 1
              "def f():\n"           // 2
              "    return 1\n"
              "print(os.name)\n");   // 4
    writeFile(dir.filePath("src/a.cpp"), kCpp);

    const QJsonObject r = call(dir);   // the walk of src reaches the shell file
    const QJsonArray rows = r.value(QStringLiteral("top_level")).toArray();
    ASSERT_EQ(rows.size(), 2) << QJsonDocument(r).toJson().constData();
    const QJsonObject sh = rows.at(0).toObject();
    EXPECT_EQ(sh.value(QStringLiteral("file")).toString(), QStringLiteral("src/run.sh"));
    EXPECT_EQ(sh.value(QStringLiteral("lines")).toInt(), 3);
    EXPECT_EQ(sh.value(QStringLiteral("first_line")).toInt(), 2);
    EXPECT_EQ(sh.value(QStringLiteral("last_line")).toInt(), 9);
    const QJsonObject py = rows.at(1).toObject();
    EXPECT_EQ(py.value(QStringLiteral("file")).toString(), QStringLiteral("src/m.py"));
    EXPECT_EQ(py.value(QStringLiteral("lines")).toInt(), 2);
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("top_level_lines")).toInt(), 5);
    EXPECT_FALSE(rowFor(r, QStringLiteral("small")).isEmpty());

    const QJsonObject capped = call(dir, {{QStringLiteral("top"), 1}});
    EXPECT_EQ(capped.value(QStringLiteral("top_level")).toArray().size(), 1);
    EXPECT_EQ(capped.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("top_level_lines")).toInt(), 5);
}

TEST(FunctionSizes, Inv3PythonBodyEndsByIndentation) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/m.py"),
              "def first(x):\n"          // 1
              "    if x:\n"              // 2
              "        return 1\n"       // 3
              "\n"                       // 4
              "    # a comment\n"        // 5
              "    return 2\n"           // 6
              "\n"                       // 7
              "\n"                       // 8
              "def second():\n"          // 9
              "    pass\n");             // 10
    const QJsonObject r = call(dir);
    const QJsonObject first = rowFor(r, QStringLiteral("first"));
    ASSERT_FALSE(first.isEmpty()) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(first.value(QStringLiteral("body_end")).toInt(), 6);
    EXPECT_EQ(first.value(QStringLiteral("lines")).toInt(), 6);
    EXPECT_EQ(first.value(QStringLiteral("nesting_depth")).toInt(), 2);
    EXPECT_EQ(rowFor(r, QStringLiteral("second")).value(QStringLiteral("body_end")).toInt(), 10);
}

TEST(FunctionSizes, Inv4NestingDepth) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"), kCpp);
    const QJsonObject r = call(dir);
    EXPECT_EQ(rowFor(r, QStringLiteral("short_one")).value(QStringLiteral("nesting_depth")).toInt(), 1);
    EXPECT_EQ(rowFor(r, QStringLiteral("long_one")).value(QStringLiteral("nesting_depth")).toInt(), 2);
}

TEST(FunctionSizes, Inv5TestsAndGeneratedLeftOut) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"), kCpp);
    writeFile(dir.filePath("src/moc_a.cpp"), kCpp);
    writeFile(dir.filePath("src/tests/t.cpp"), kCpp);
    writeFile(dir.filePath("src/a_test.cpp"), kCpp);
    const QJsonObject args{{QStringLiteral("paths"), QJsonArray{QStringLiteral("src")}}};
    const QJsonObject r = call(dir, args);
    const QJsonObject scanned = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(scanned.value(QStringLiteral("files")).toInt(), 1);
    EXPECT_EQ(scanned.value(QStringLiteral("skipped_tests")).toInt(), 2);
    EXPECT_EQ(scanned.value(QStringLiteral("skipped_generated")).toInt(), 1);

    QJsonObject all = args;
    all[QStringLiteral("include_tests")] = true;
    all[QStringLiteral("include_generated")] = true;
    EXPECT_EQ(call(dir, all).value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("files")).toInt(), 4);

    const QJsonObject named{{QStringLiteral("paths"), QJsonArray{QStringLiteral("src/moc_a.cpp")}}};
    EXPECT_EQ(call(dir, named).value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("files")).toInt(), 1)
        << "a file named in paths is measured whatever it is";
}

// ANTS-6628 — paths that overlap (`src` and `src/tests`) walk one file once,
// so the skip counts are not inflated.
TEST(FunctionSizes, Inv5OverlappingPathsCountEachFileOnce) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"), kCpp);
    writeFile(dir.filePath("src/tests/t.cpp"), kCpp);
    const QJsonObject r = call(dir, {{QStringLiteral("paths"),
                                      QJsonArray{QStringLiteral("src"), QStringLiteral("src/tests")}}});
    const QJsonObject scanned = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(scanned.value(QStringLiteral("files")).toInt(), 1) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(scanned.value(QStringLiteral("skipped_tests")).toInt(), 1);
}

// ANTS-6628 — a declaration followed by a `//` comment is still a declaration:
// not a row, and not counted as unmeasured.
TEST(FunctionSizes, Inv2DeclarationWithTrailingCommentIsNotARow) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"),
              "int declared(int x); // defined below\n"
              "int defined(int x) {\n"
              "    return x;\n"
              "}\n");
    const QJsonObject r = call(dir);
    EXPECT_TRUE(rowFor(r, QStringLiteral("declared")).isEmpty()) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(rowFor(r, QStringLiteral("defined")).value(QStringLiteral("body_end")).toInt(), 4);
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unmeasured")).toInt(), 0);
}

// ANTS-5990 — a block comment, or a comment holding a quote, comes off too.
TEST(FunctionSizes, Inv2DeclarationWithBlockOrQuotedCommentIsNotARow) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"),
              "int blocked(void); /* note */\n"
              "int quoted(void); // see \"x\"\n"
              "int defined(int x) {\n"
              "    return x;\n"
              "}\n");
    const QJsonObject r = call(dir);
    EXPECT_TRUE(rowFor(r, QStringLiteral("blocked")).isEmpty()) << QJsonDocument(r).toJson().constData();
    EXPECT_TRUE(rowFor(r, QStringLiteral("quoted")).isEmpty()) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(rowFor(r, QStringLiteral("defined")).value(QStringLiteral("body_end")).toInt(), 5);
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unmeasured")).toInt(), 0);
}

// ANTS-5990 — a Rust lifetime's `'` opens no quoted text, so the comment
// after it still comes off.
TEST(FunctionSizes, Inv2DeclarationWithLifetimeAndCommentIsNotARow) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.rs"),
              "trait Named {\n"
              "    fn name(&self) -> &'static str; // the name\n"
              "}\n");
    const QJsonObject r = call(dir);
    EXPECT_TRUE(rowFor(r, QStringLiteral("name")).isEmpty()) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unmeasured")).toInt(), 0);
}

TEST(FunctionSizes, Inv6EmptyAnswerSaysWhatItScanned) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/notes.cpp"), "// no functions here\n");
    const QJsonObject r = call(dir);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(r.value(QStringLiteral("functions")).toArray().isEmpty());
    const QJsonObject scanned = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(scanned.value(QStringLiteral("files")).toInt(), 1);
    EXPECT_EQ(scanned.value(QStringLiteral("functions_measured")).toInt(), 0);
    EXPECT_TRUE(scanned.contains(QStringLiteral("unmeasured")));
}

TEST(FunctionSizes, Inv7Refusals) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"), kCpp);
    const auto code = [&](const QJsonObject &args) {
        return call(dir, args).value(QStringLiteral("code")).toString();
    };
    EXPECT_EQ(code({{QStringLiteral("top"), 0}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("top"), 501}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{1}}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{QStringLiteral("../outside")}}}),
              QStringLiteral("bad_path"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{QStringLiteral("missing")}}}),
              QStringLiteral("bad_path"));
}

TEST(FunctionSizes, Inv8Wiring) {
    const auto slurp = [](const char *rel) {
        std::ifstream f(std::string(ANTS_SRC_DIR) + rel);
        std::stringstream ss;
        ss << f.rdbuf();
        return ss.str();
    };
    const std::string reg = slurp("/mcptoolregistry.cpp");
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(reg.empty());
    ASSERT_FALSE(ci.empty());
    const auto at = reg.find("registerToolProvider(\"function_sizes\"");
    ASSERT_NE(at, std::string::npos);
    // ANTS-3681 — the registration entry, bounded by the next one.
    EXPECT_NE(ants_test::regionBetween(reg, "registerToolProvider(\"function_sizes\"",
                                       "registerToolProvider(")
                  .find("CallerCwdContract::Required"),
              std::string::npos);
    // The entry sits in the forwards list, which registerProjectScopedVerbs
    // runs. test_mcp_undeclared_args_refused owns the closed-schema check.
    EXPECT_NE(ants_test::slurpFunctionBody(
                  reg, "void registerRcForwards(ToolSink &sink, const RemoteControlGetter &rc) {")
                  .find("registerToolProvider(\"function_sizes\""),
              std::string::npos);
    EXPECT_NE(ants_test::slurpFunctionBody(reg, "void registerProjectScopedVerbs(")
                  .find("registerRcForwards(sink, rc);"),
              std::string::npos);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"function_sizes\"))"), std::string::npos);
    const auto schema = ci.find("t[\"name\"] = \"function_sizes\";");
    ASSERT_NE(schema, std::string::npos);
    const auto end = ci.find("tools.append(t);", schema);
    ASSERT_NE(end, std::string::npos);
    const std::string body = ci.substr(schema, end - schema);
    EXPECT_NE(body.find("schema[\"type\"] = \"object\";"), std::string::npos);
}

// INV-12 (ANTS-7305) — per_path:true applies top to each paths entry, so one
// long directory cannot crowd another out; each row names its entry.
TEST(FunctionSizes, Inv12PerPathTopAppliesToEachPath) {
    QTemporaryDir dir;
    writeFile(dir.filePath("a/x.cpp"), kCpp);
    writeFile(dir.filePath("b/y.cpp"), kCpp);
    const QJsonArray paths{QStringLiteral("a"), QStringLiteral("./b/")};
    const QJsonArray global = call(dir, {{QStringLiteral("paths"), paths},
                                         {QStringLiteral("top"), 1}})
                                  .value(QStringLiteral("functions")).toArray();
    EXPECT_EQ(global.size(), 1);
    const QJsonObject r = call(dir, {{QStringLiteral("paths"), paths},
                                     {QStringLiteral("top"), 1},
                                     {QStringLiteral("per_path"), true}});
    const QJsonArray rows = r.value(QStringLiteral("functions")).toArray();
    ASSERT_EQ(rows.size(), 2) << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(rows.at(0)[QStringLiteral("file")].toString(), QStringLiteral("a/x.cpp"));
    EXPECT_EQ(rows.at(0)[QStringLiteral("path")].toString(), QStringLiteral("a"));
    EXPECT_EQ(rows.at(0)[QStringLiteral("symbol")].toString(), QStringLiteral("long_one"));
    EXPECT_EQ(rows.at(1)[QStringLiteral("file")].toString(), QStringLiteral("b/y.cpp"));
    EXPECT_EQ(rows.at(1)[QStringLiteral("path")].toString(), QStringLiteral("./b/"));
    // Without paths there is nothing to group by.
    EXPECT_EQ(call(dir, {{QStringLiteral("per_path"), true}})
                  .value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
}

// INV-13 (ANTS-7872, ANTS-6429) — `min_lines` drops shorter functions, and
// `offset` reaches every function and every unmeasured symbol under any top.
TEST(FunctionSizes, Inv13MinLinesAndOffsetReachEveryRow) {
    QTemporaryDir dir;
    writeFile(dir.filePath("a/x.cpp"), kCpp);
    writeFile(dir.filePath("b/y.cpp"), kCpp);
    writeFile(dir.filePath("b/z.rb"), "def one\n  1\nend\ndef two\n  2\nend\n");
    const QJsonArray paths{QStringLiteral("a"), QStringLiteral("b")};
    const auto with = [&](QJsonObject args) {
        args[QStringLiteral("paths")] = paths;
        return call(dir, args);
    };
    const auto names = [](const QJsonObject &r, const char *list, const char *key) {
        QStringList out;
        for (const QJsonValue v : r.value(QLatin1String(list)).toArray())
            out << v[QStringLiteral("file")].toString() + QLatin1Char(' ') + v[QLatin1String(key)].toString();
        return out;
    };

    const QJsonObject longOnes = with({{QStringLiteral("min_lines"), 4}});
    EXPECT_EQ(names(longOnes, "functions", "symbol"),
              (QStringList{QStringLiteral("a/x.cpp long_one"), QStringLiteral("b/y.cpp long_one")}));
    EXPECT_EQ(longOnes[QStringLiteral("scanned")][QStringLiteral("functions_measured")].toInt(), 4);
    EXPECT_EQ(longOnes[QStringLiteral("scanned")][QStringLiteral("functions_at_min_lines")].toInt(), 2);
    EXPECT_FALSE(longOnes.contains(QStringLiteral("next_offset")));

    const QJsonObject all = with({});
    for (const char *list : {"functions", "unmeasured"}) {
        const QStringList want = names(all, list, "symbol");
        ASSERT_GE(want.size(), 2) << list;
        QStringList got;
        QJsonValue at = 0;
        for (int calls = 0; !at.isUndefined() && calls < 20; ++calls) {
            const QJsonObject page = with({{QStringLiteral("top"), 1}, {QStringLiteral("offset"), at}});
            got += names(page, list, "symbol");
            at = page.value(QStringLiteral("next_offset"));
        }
        EXPECT_EQ(got, want) << list;
    }

    const QJsonObject second = with({{QStringLiteral("top"), 1}, {QStringLiteral("offset"), 1},
                                     {QStringLiteral("per_path"), true}});
    EXPECT_EQ(names(second, "functions", "symbol"),
              (QStringList{QStringLiteral("a/x.cpp short_one"), QStringLiteral("b/y.cpp short_one")}))
        << "each entry's own second row";

    EXPECT_EQ(with({{QStringLiteral("min_lines"), 0}})[QStringLiteral("code")].toString(),
              QStringLiteral("bad_args"));
    EXPECT_EQ(with({{QStringLiteral("offset"), -1}})[QStringLiteral("code")].toString(),
              QStringLiteral("bad_args"));
}

// INV-11 (ANTS-6501) — a file over CodeWalk::kMaxFileBytes is never read; the
// reply counts it in scanned.skipped_too_large. A file that grows past the
// limit between the walk and the read is not covered here: nothing can write
// to it at that point without a seam in the walk.
TEST(FunctionSizes, Inv11OversizedFileIsSkippedAndCounted) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"), kCpp);
    QByteArray big = kCpp;
    while (big.size() <= qsizetype{3} * 1024 * 1024)
        big += "// filler line that only makes the file large\n";
    writeFile(dir.filePath("src/big.cpp"), big);
    const QJsonObject r = call(dir, {{QStringLiteral("paths"), QJsonArray{QStringLiteral("src")}}});
    const QJsonObject scanned = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(scanned.value(QStringLiteral("files")).toInt(), 1);
    EXPECT_EQ(scanned.value(QStringLiteral("skipped_too_large")).toInt(), 1);
}

// ANTS-7371 — measure() re-opens the file for its outline, and with a
// containRoot that open refuses a link out of the project, as run()'s does.
TEST(FunctionSizes, Ants7371OutlineOpenStaysInsideTheRoot) {
    QTemporaryDir outside, project;
    ASSERT_TRUE(outside.isValid() && project.isValid());
    const QString target = outside.path() + QStringLiteral("/far.cpp");
    writeFile(target, kCpp);
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString link = root + QStringLiteral("/near.cpp");
    ASSERT_TRUE(QFile::link(target, link));

    QList<FunctionSizes::Unmeasured> skipped;
    const QStringList lines = QString::fromUtf8(kCpp).split(QLatin1Char('\n'));
    EXPECT_FALSE(FunctionSizes::measure(link, lines, &skipped).isEmpty());   // no root: followed
    EXPECT_TRUE(FunctionSizes::measure(link, lines, &skipped, nullptr, root).isEmpty());
}

// ANTS-7435 (F361) — readability verbs forward through the shared helper.
TEST(FunctionSizes, Ants7435ReadabilityUsesSharedPresentKeys) {
    const std::string src = ants_test::slurpFile(ANTS_SRC_DIR "/remotecontrol_readability.cpp");
    ASSERT_FALSE(src.empty());
    EXPECT_EQ(src.find("QJsonObject forward("), std::string::npos);
    EXPECT_EQ(ants_test::countOccurrences(src, "ants::pickPresentKeys("), 4u);
    EXPECT_NE(src.find("jsonpresentkeys.h"), std::string::npos);
}
