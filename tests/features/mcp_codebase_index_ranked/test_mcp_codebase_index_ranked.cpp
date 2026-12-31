#include "claudeintegration.h"
#include "mcpprojection.h"
#include "codebaseindex.h"
#include "symbolrank.h"

#include <algorithm>
#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QTemporaryDir>

namespace {
using namespace SymbolRank;

TEST(CodebaseIndexRanked, Nearby) {
    QVector<File> files{{"edit", {{"written"}}, {{"nearName", 1}, {"Class", 1}}},
                        {"near", {{"Class::nearName"}, {"unused"}}, {{"nextName", 1}}},
                        {"next", {{"nextName"}}}, {"far", {{"farName"}}}};
    const auto result = rank(files, {"edit"});
    ASSERT_EQ(result.symbols.size(), 2);
    EXPECT_EQ(result.symbols.first().symbol.name, "Class::nearName");
    EXPECT_EQ(result.symbols.last().path, "next");
    EXPECT_EQ(result.omitted, 1);
}

TEST(CodebaseIndexRanked, CommonAndTies) {
    QVector<File> files{{"edit", {}, {{"everywhere", 100}, {"return", 100}, {"abc", 100},
                                     {"firstName", 1}, {"otherName", 1}}}};
    for (int i = 0; i < 6; ++i)
        files.append(File{QString::number(i), {{"everywhere"}}});
    files.append(File{"a", {{"firstName", "func", 5}, {"firstName", "func", 2}}});
    files.append(File{"b", {{"otherName", "func", 1}, {"otherName", "func", 7}}});
    files.append(File{"c", {{"return"}, {"abc"}}});
    for (int pass = 0; pass < 2; ++pass) {
        const auto result = rank(files, {"edit"});
        ASSERT_EQ(result.symbols.size(), 4);
        EXPECT_EQ(result.symbols.first().path, "a");
        EXPECT_EQ(result.symbols.first().symbol.line, 2);
        EXPECT_EQ(result.symbols.last().path, "b");
        std::reverse(files.begin(), files.end());
    }
}

TEST(CodebaseIndexRanked, OtherLanguage) {
    const QVector<File> files{{"edit.py", {}, {{"sharedName", 1}}},
                              {"near.py", {{"sharedName"}}}, {"far.cpp", {{"sharedName"}}}};
    const auto result = rank(files, {"edit.py"});
    ASSERT_EQ(result.symbols.size(), 1);
    EXPECT_EQ(result.symbols.first().path, "near.py");
}

struct Project {
    QTemporaryDir dir;
    void write(const QString &path, const QByteArray &body) {
        QFile file(dir.filePath(path));
        ASSERT_TRUE(QDir().mkpath(QFileInfo(file).absolutePath()));
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(body), body.size());
    }
    QJsonObject ask(QJsonObject args = {}) {
        args["mode"] = "ranked";
        return CodebaseIndex::ranked(dir.path(), args, dir.filePath("cache"));
    }
};

TEST(CodebaseIndexRanked, FocusAndRefresh) {
    Project p;
    p.write("tests/edit.cpp", "void written() { targetName(); }\n");
    p.write("tests/other.cpp", "void targetName() {}\n");
    p.write("src/lib.cpp", "void targetName() {}\n");
    const QJsonObject args{{"focus", QJsonArray{"tests/edit.cpp"}}};
    const auto reply = p.ask(args);
    EXPECT_EQ(reply["changed_files"].toArray(), args["focus"].toArray());
    EXPECT_EQ(reply["omitted_symbols"].toInt(), 1);
    const auto files = reply["files"].toArray();
    ASSERT_EQ(files.size(), 1);
    EXPECT_EQ(files.first().toObject()["path"].toString(), "src/lib.cpp");
    EXPECT_EQ(p.ask(args), reply);
    p.write("src/lib.cpp", "void differentName() {}\n");
    EXPECT_TRUE(p.ask(args)["files"].toArray().isEmpty());
}

TEST(CodebaseIndexRanked, NoGitAndLimits) {
    Project p;
    p.write("src/edit.cpp", "void written() { targetName(); }\n");
    p.write("src/good.cpp", "void targetName() {}\n");
    p.write("src/binary.cpp", QByteArray("void targetName() {}\n") + '\0');
    p.write("src/huge.cpp", QByteArray("void targetName() {}\n") + QByteArray(2100000, ' '));
    const auto reply = p.ask();
    EXPECT_EQ(reply["change_source"].toString(), "no_git");
    EXPECT_EQ(reply["changed_count"].toInt(-1), 0);
    EXPECT_EQ(reply["budget_bytes"].toInt(), 4096);
    EXPECT_EQ(reply["files"].toArray().size(), 1);
    EXPECT_EQ(p.ask({{"focus", QJsonArray{}}})["change_source"].toString(), "focus");
    EXPECT_FALSE(reply.contains("hint"));
    EXPECT_TRUE(p.ask({{"focus", QJsonArray{"notes.txt"}}}).contains("hint"));
    EXPECT_FALSE(p.ask({{"focus", QJsonArray{"src/edit.cpp"}}}).contains("hint"));
}

TEST(CodebaseIndexRanked, Bytes) {
    Project p;
    QByteArray names, uses;
    for (int i = 0; i < 40; ++i) {
        const auto name = "targetName" + QByteArray::number(i);
        names += "void " + name + "() { /* café */ }\n";
        uses += name + "();\n";
    }
    p.write("src/é.cpp", names);
    p.write("src/edit.cpp", uses);
    const QJsonArray focus{"src/edit.cpp"};
    const auto ask = [&](int budget) {
        return p.ask({{"focus", focus}, {"budget_bytes", budget}});
    };
    const auto reply = ask(1);
    const auto bytes = QJsonDocument(reply["files"].toArray()).toJson(QJsonDocument::Compact);
    ASSERT_TRUE(bytes.contains("é"));
    EXPECT_EQ(reply["used_bytes"].toInt(), bytes.size());
    EXPECT_EQ(reply["budget_bytes"].toInt(), 1024);
    EXPECT_LE(bytes.size(), 1024);
    EXPECT_TRUE(reply["truncated"].toBool());
    const auto full = ask(40000);
    EXPECT_EQ(full["budget_bytes"].toInt(), 32768);
    EXPECT_FALSE(full["truncated"].toBool());
    const int exact = full["used_bytes"].toInt();
    EXPECT_FALSE(ask(exact)["truncated"].toBool());
    EXPECT_TRUE(ask(exact - 1)["truncated"].toBool());
}

TEST(CodebaseIndexRanked, Refusals) {
    Project p;
    for (const auto key : {"symbol", "topic", "file_path", "path", "lane", "lane_files", "focus", "budget_bytes"})
        EXPECT_EQ(p.ask({{key, "bad"}})["code"].toString(), "bad_args");
    EXPECT_EQ(p.ask({{"focus", QJsonArray{"../escape"}}})["code"].toString(), "bad_path");
}

TEST(CodebaseIndexRanked, CodeOnly) {
    Project p;
    p.write("src/edit.cpp", "// fromComment()\n/* fromBlock() */\nconst auto s = \"fromString()\";\n");
    p.write("src/lib.cpp", "void fromComment() {}\nvoid fromBlock() {}\nvoid fromString() {}\n");
    const auto reply = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}});
    EXPECT_EQ(reply["files"].toArray(), QJsonArray{});
}

TEST(CodebaseIndexRanked, Weights) {
    QVector<File> files{{"edit", {}, {{"normal", 4}, {"_private", 4}, {"long_name", 1},
                                     {"longName", 1}, {"shared", 4}}},
                        {"a", {{"normal"}, {"_private"}, {"long_name"}, {"longName"}, {"shared"}}},
                        {"b", {{"shared"}}}};
    const auto result = rank(files, {"edit"});
    ASSERT_EQ(result.symbols.size(), 6);
    EXPECT_EQ(result.symbols.first().symbol.name, "long_name");
    EXPECT_EQ(result.symbols.at(1).symbol.name, "longName");
    EXPECT_EQ(result.symbols.at(2).symbol.name, "normal");
}

TEST(CodebaseIndexRanked, UnicodeName) {
    Project p;
    p.write("src/edit.cpp", "référence();\n");
    p.write("src/Dockerfile", "FROM référence\n");
    const auto reply = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}});
    const auto bytes = QJsonDocument(reply["files"].toArray()).toJson(QJsonDocument::Compact);
    ASSERT_TRUE(bytes.contains("\"name\":\"référence\""));
    EXPECT_EQ(reply["used_bytes"].toInt(), bytes.size());
}

TEST(CodebaseIndexRanked, ForwardDeclarations) {
    Project p;
    p.write("src/edit.cpp", "WidgetType *widget;\n");
    p.write("src/forward.h", "class WidgetType;\n");
    p.write("src/widget.h", "class WidgetType {};\n");
    const auto files = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}})["files"].toArray();
    ASSERT_EQ(files.size(), 1);
    EXPECT_EQ(files.first().toObject()["path"].toString(), "src/widget.h");
}

TEST(CodebaseIndexRanked, ExistingQueries) {
    Project p;
    p.write("src/lib.cpp", "void targetName() {}\n");
    const auto query = [&](CodebaseIndex::QueryParams params) {
        return CodebaseIndex::serve(p.dir.path(), 1, params, {}, p.dir.filePath("normal"));
    };
    query({});
    const auto summary = query({});
    CodebaseIndex::QueryParams params;
    params.symbol = "targetName";
    const auto symbol = query(params);
    EXPECT_TRUE(symbol["found"].toBool());
    EXPECT_TRUE(p.ask({{"focus", QJsonArray{}}})["ok"].toBool());
    EXPECT_EQ(query({}), summary);
    EXPECT_EQ(query(params), symbol);
}

TEST(CodebaseIndexRanked, GitOrFocus) {
    Project p;
    p.write("git", R"(#!/bin/sh
case "$*" in
  diff*--name-only*HEAD*) printf 'src/edit.cpp\000' ;;
  ls-files*--others*--exclude-standard*) printf 'src/new file.cpp\000' ;;
  *) exit 1 ;;
esac
)");
    ASSERT_TRUE(QFile::setPermissions(p.dir.filePath("git"), QFile::ReadOwner | QFile::ExeOwner));
    const auto path = qgetenv("PATH");
    const auto restore = qScopeGuard([&] { qputenv("PATH", path); });
    qputenv("PATH", QFile::encodeName(p.dir.path()) + ':' + path);
    const QJsonArray both{"src/edit.cpp", "src/new file.cpp"};
    EXPECT_EQ(p.ask()["changed_files"].toArray(), both);
    const QJsonArray focus{"src/other.cpp"};
    EXPECT_EQ(p.ask({{"focus", focus}})["changed_files"].toArray(), focus);
}

TEST(CodebaseIndexRanked, NotTypeDefinitions) {
    Project p;
    p.write("src/edit.cpp", "WidgetType *widget;\n");
    p.write("src/use.cpp", "words << WidgetType(arg);\noperator WidgetType() const { return {}; }\n");
    const auto reply = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}});
    EXPECT_EQ(reply["files"].toArray(), QJsonArray{});
}

TEST(CodebaseIndexRanked, DefinitionIsNotAUse) {
    Project p;
    p.write("src/edit.cpp", "void editedFunction() {}\n");
    p.write("src/lib.h", "void editedFunction();\n");
    const auto reply = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}});
    EXPECT_EQ(reply["files"].toArray(), QJsonArray{});
}

TEST(CodebaseIndexRanked, EtagAndProjection) {
    Project p;
    p.write("src/edit.cpp", "void written() { targetName(); }\n");
    p.write("src/lib.cpp", "void targetName() {}\n");
    const QJsonObject args{{"focus", QJsonArray{"src/edit.cpp"}}};
    const auto text = [&] {
        return QString::fromUtf8(QJsonDocument(p.ask(args)).toJson(QJsonDocument::Compact));
    };
    const auto first = ClaudeIntegration::applyEtagPattern("codebase_index", args, text(), nullptr);
    const auto selected = mcp::projectFields(first, {"files", "etag"});
    const auto result = QJsonDocument::fromJson(selected.toUtf8()).object();
    EXPECT_EQ(result["files"].toArray().size(), 1);
    EXPECT_FALSE(result.contains("mode"));
    bool unchanged = false;
    ClaudeIntegration::applyEtagPattern("codebase_index", {{"etag_match", result["etag"]}}, text(), &unchanged);
    EXPECT_TRUE(unchanged);
}

TEST(CodebaseIndexRanked, Rarity) {
    QVector<File> files{{"edit", {}, {{"widelyUsed", 4}, {"rareName", 1}}},
                        {"a", {{"widelyUsed"}}}, {"b", {{"rareName"}}}};
    for (int i = 0; i < 8; ++i)
        files.append(File{QString::number(i), {}, {{"widelyUsed", 1}}});
    const auto result = rank(files, {"edit"});
    ASSERT_EQ(result.symbols.size(), 2);
    EXPECT_EQ(result.symbols.first().symbol.name, "rareName");
}

TEST(CodebaseIndexRanked, ImportLink) {
    Project p;
    p.write("src/edit.cpp", "#include \"bridge.h\"\nvoid edit() { sameName(); }\n");
    p.write("src/bridge.h", "#include \"target.h\"\n");
    for (const auto path : {"src/a.cpp", "src/target.cpp"})
        p.write(path, "void sameName() {}\n");
    const auto files = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}})["files"].toArray();
    ASSERT_EQ(files.size(), 2);
    EXPECT_EQ(files.first().toObject()["path"].toString(), "src/target.cpp");
}

TEST(CodebaseIndexRanked, MemberOwner) {
    const auto result = rank({{"edit", {}, {{"processItem", 1}, {"Known", 1}}},
                              {"lib", {{"Unknown::processItem"}, {"Known::processItem"}}}}, {"edit"});
    ASSERT_EQ(result.symbols.size(), 1);
    EXPECT_EQ(result.symbols.first().symbol.name, "Known::processItem");
}

TEST(CodebaseIndexRanked, LocalFunction) {
    Project p;
    p.write("src/edit.cpp", "void edit() { localFunction(); }\n");
    p.write("src/lib.cpp", "static void localFunction() {}\n");
    EXPECT_EQ(p.ask({{"focus", QJsonArray{"src/edit.cpp"}}})["files"].toArray(), QJsonArray{});
}

TEST(CodebaseIndexRanked, WeakHop) {
    Project p;
    p.write("src/edit.cpp", "#include \"target.h\"\nvoid edit() { strongName(); otherName(); }\n");
    p.write("src/target.h", "#include \"external.h\"\nvoid strongName() { guessedName(); }\n");
    p.write("src/guess.cpp", "void guessedName() {}\n");
    p.write("src/other.cpp", "void otherName() {}\n");
    const auto files = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}})["files"].toArray();
    ASSERT_EQ(files.size(), 3);
    EXPECT_EQ(files.at(1).toObject()["path"].toString(), "src/other.cpp");
}

TEST(CodebaseIndexRanked, FreeBeforeInlineMember) {
    const auto result = rank({{"edit", {}, {{"processItem", 1}}},
                              {"a.h", {{"processItem", "func", 1, "int processItem() const;"}}},
                              {"b.h", {{"processItem", "func", 1, "int processItem();"}}}}, {"edit"});
    ASSERT_EQ(result.symbols.size(), 2);
    EXPECT_EQ(result.symbols.first().path, "b.h");
}

TEST(CodebaseIndexRanked, ShortOwner) {
    Project p;
    p.write("src/edit.cpp", "void edit() { UI::showPanel(); }\n");
    p.write("src/ui.cpp", "void UI::showPanel() {}\n");
    const auto files = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}})["files"].toArray();
    ASSERT_EQ(files.size(), 1);
    EXPECT_EQ(files.first().toObject()["path"].toString(), "src/ui.cpp");
}

TEST(CodebaseIndexRanked, ModuleImports) {
    for (const auto &line : {"from target import sameName", "import target",
                             "import {sameName} from './target.js'", "const lib = require('./target')",
                             "use crate::target::sameName;", "mod target;", "import \"pkg/target\"",
                             "import (\n \"pkg/target\"\n)"}) {
        Project p;
        const bool go = QByteArray(line).startsWith("import (");
        const QString suffix = go ? ".go" : ".js", path = "src/edit" + suffix;
        p.write(path, QByteArray(line) + "\nsameName();\n");
        for (const auto file : {"src/a", "src/target"})
            p.write(file + suffix, go ? "func sameName() {}\n" : "function sameName() {}\n");
        const auto files = p.ask({{"focus", QJsonArray{path}}})["files"].toArray();
        ASSERT_EQ(files.size(), 2);
        EXPECT_EQ(files.first().toObject()["path"].toString(), "src/target" + suffix);
    }
}

TEST(CodebaseIndexRanked, MarkedAnonymousNamespace) {
    Project p;
    p.write("src/edit.cpp", "void edit() { internalName(); publicName(); }\n");
    p.write("src/lib.cpp", "namespace {\nvoid internalName() {}\n} // namespace\nvoid publicName() {}\n");
    const auto files = p.ask({{"focus", QJsonArray{"src/edit.cpp"}}})["files"].toArray();
    ASSERT_EQ(files.size(), 1);
    const auto symbols = files.first().toObject()["symbols"].toArray();
    ASSERT_EQ(symbols.size(), 1);
    EXPECT_EQ(symbols.first().toObject()["name"].toString(), "publicName");
}

} // namespace
