// ANTS-5602 — source_scrapes. Contract: spec.md beside this file.

#include <gtest/gtest.h>

#include "buildtargets.h"
#include "sourcescrapes.h"
#include "../../_support/srcgrep.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>

#include <fstream>
#include <sstream>
#include "../../_support/testfiles.h"

namespace {

void writeFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

const QByteArray kCMake =
    "set(LIST_REL src/a.cpp src/b.cpp)\n"
    "list(TRANSFORM LIST_REL PREPEND \"${CMAKE_SOURCE_DIR}/\" OUTPUT_VARIABLE _abs)\n"
    "list(JOIN _abs \";\" _joined)\n"
    "target_compile_definitions(t PRIVATE\n"
    "    SRC_A_PATH=\"${CMAKE_SOURCE_DIR}/src/a.cpp\"  # a comment\n"
    "    SRC_B_PATH=\"${CMAKE_SOURCE_DIR}/src/b.cpp\"\n"
    "    ROOT_DIR=\"${CMAKE_SOURCE_DIR}\"\n"
    "    \"LIST_SOURCES=\\\"${_joined}\\\"\")\n";

const QByteArray kHelper =
    "#pragma once\n"
    "namespace t {\n"
    "inline std::string slurpAll() {\n"
    "    std::string out = slurpList(LIST_SOURCES);\n"
    "    return out;\n"
    "}\n"
    "}\n";

// Line numbers are pinned by the tests below.
const QByteArray kOne =
    "#include \"h.h\"\n"                                                     // 1
    "TEST(S, One) {\n"                                                        // 2
    "    const std::string src = slurpFile(SRC_A_PATH);\n"                    // 3
    "    EXPECT_NE(src.find(\"int a(\"), npos);\n"                            // 4
    "    EXPECT_NE(src.find(\"say \\\"hi\\\"\"), npos);\n"                    // 5
    "}\n"                                                                     // 6
    "TEST(S, List) {\n"                                                       // 7
    "    const std::string all = slurpList(LIST_SOURCES);\n"                  // 8
    "    EXPECT_NE(all.find(\"bee\"), npos);\n"                               // 9
    "}\n"                                                                     // 10
    "TEST(S, Dir) {\n"                                                        // 11
    "    const std::string d = slurpFile(std::string(ROOT_DIR) + \"/src/b.cpp\");\n" // 12
    "    EXPECT_NE(d.find(\"dee\"), npos);\n"                                 // 13
    "    const std::string fixture = \"src/zzz.cpp\";\n"                      // 14
    "    EXPECT_NE(fixture.find(\"zed\"), npos);\n"                           // 15
    "}\n"                                                                     // 16
    "TEST(S, ScopeA) {\n"                                                     // 17
    "    const std::string src = slurpFile(SRC_A_PATH);\n"                    // 18
    "    const std::string body = slurpFunctionBody(src, \"void f(\");\n"     // 19
    "    EXPECT_NE(body.find(\"why\"), npos);\n"                              // 20
    "}\n"                                                                     // 21
    "TEST(S, ScopeB) {\n"                                                     // 22
    "    const std::string src = slurpFile(SRC_B_PATH);\n"                    // 23
    "    EXPECT_NE(src.find(\"bonly\"), npos);\n"                             // 24
    "}\n"                                                                     // 25
    "TEST(S, Regex) {\n"                                                      // 26
    "    const std::string src = slurpFile(SRC_A_PATH);\n"                    // 27
    "    const std::regex re(R\"(a\\s*\\()\");\n"                             // 28
    "    EXPECT_TRUE(std::regex_search(src, re));\n"                          // 29
    "    const QString q = QString::fromStdString(src);\n"                    // 30
    "    EXPECT_TRUE(q.contains(QRegularExpression(QStringLiteral(\"b+\"))));\n" // 31
    "}\n"                                                                     // 32
    "TEST(S, Noise) {\n"                                                      // 33
    "    // slurpFile(SRC_A_PATH).find(\"commented\")\n"                      // 34
    "    const std::string s = \"SRC_A_PATH\";\n"                             // 35
    "    EXPECT_NE(s.find(\"strung\"), npos);\n"                              // 36
    "    const std::string src = slurpFile(SRC_A_PATH);\n"                    // 37
    "    for (const char *n : {\"x\"}) EXPECT_NE(src.find(n), npos);\n"       // 38
    "    const std::string call = \"held(\";\n"                               // 39
    "    EXPECT_NE(src.find(call), npos);\n"                                   // 40
    "}\n";                                                                    // 41

const QByteArray kTwo =
    "TEST(T, Helper) {\n"                                                     // 1
    "    EXPECT_NE(t::slurpAll().find(\"hat\"), npos);\n"                     // 2
    "}\n";                                                                    // 3

QTemporaryDir *fixture() {
    auto *dir = new QTemporaryDir;
    writeFile(dir->filePath("CMakeLists.txt"), kCMake);
    writeFile(dir->filePath("src/a.cpp"), "int a() { return 0; }\n");
    writeFile(dir->filePath("src/b.cpp"), "int b() { return 0; }\n");
    writeFile(dir->filePath("tests/_support/h.h"), kHelper);
    writeFile(dir->filePath("tests/one/test_one.cpp"), kOne);
    writeFile(dir->filePath("tests/two/test_two.cpp"), kTwo);
    return dir;
}

QJsonObject call(const QTemporaryDir &dir, const QJsonObject &args) {
    return SourceScrapes::run(QFileInfo(dir.path()).canonicalFilePath(), args);
}

QJsonObject forPath(const QTemporaryDir &dir, const char *path) {
    return call(dir, {{QStringLiteral("path"), QString::fromLatin1(path)}});
}

// The row for `anchor`, or empty.
QJsonObject row(const QJsonObject &r, const QString &anchor) {
    for (const QJsonValue v : r.value(QStringLiteral("scrapes")).toArray())
        if (v.toObject().value(QStringLiteral("anchor")).toString() == anchor) return v.toObject();
    return {};
}

} // namespace

TEST(SourceScrapes, Inv1DefinitionsReadTheirPaths) {
    const QHash<QString, QStringList> defs = BuildTargets::pathDefinitions(QString::fromUtf8(kCMake));
    EXPECT_EQ(defs.value(QStringLiteral("SRC_A_PATH")), QStringList{QStringLiteral("src/a.cpp")});
    EXPECT_EQ(defs.value(QStringLiteral("LIST_SOURCES")),
              (QStringList{QStringLiteral("src/a.cpp"), QStringLiteral("src/b.cpp")}));
    EXPECT_EQ(defs.value(QStringLiteral("ROOT_DIR")), QStringList{QString()});
    // ANTS-6655 — a list item naming the root itself is kept, as "".
    const QHash<QString, QStringList> listDefs = BuildTargets::pathDefinitions(QStringLiteral(
        "set(ROOTS \"${CMAKE_SOURCE_DIR}\" \"${CMAKE_SOURCE_DIR}/src/a.cpp\")\n"
        "target_compile_definitions(t PRIVATE ROOTS_LIST=\"${ROOTS}\")\n"));
    const QStringList roots = listDefs.value(QStringLiteral("ROOTS_LIST"));
    ASSERT_EQ(roots.size(), 2) << roots.join(',').toStdString();
    EXPECT_TRUE(roots.at(0).isEmpty());
    EXPECT_EQ(roots.at(1), QStringLiteral("src/a.cpp"));

    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    ASSERT_TRUE(a.value(QStringLiteral("ok")).toBool()) << QJsonDocument(a).toJson().constData();
    const QJsonObject one = row(a, QStringLiteral("int a("));
    EXPECT_EQ(one.value(QStringLiteral("path")).toString(), QStringLiteral("src/a.cpp"));
    EXPECT_EQ(one.value(QStringLiteral("test")).toString(), QStringLiteral("S.One"));
    EXPECT_EQ(one.value(QStringLiteral("file")).toString(), QStringLiteral("tests/one/test_one.cpp"));
    EXPECT_EQ(one.value(QStringLiteral("line")).toInt(), 4);
    EXPECT_EQ(one.value(QStringLiteral("kind")).toString(), QStringLiteral("literal"));
    EXPECT_FALSE(row(a, QStringLiteral("say \\\"hi\\\"")).isEmpty()) << "an anchor is verbatim";

    const QJsonObject b = forPath(*dir, "src/b.cpp");
    EXPECT_EQ(row(b, QStringLiteral("bee")).value(QStringLiteral("line")).toInt(), 9);
}

TEST(SourceScrapes, Inv2DirectoryDefinitionAndLiteral) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject b = forPath(*dir, "src/b.cpp");
    EXPECT_EQ(row(b, QStringLiteral("dee")).value(QStringLiteral("test")).toString(),
              QStringLiteral("S.Dir"));
    const QJsonObject all = forPath(*dir, ".");
    EXPECT_TRUE(row(all, QStringLiteral("zed")).isEmpty()) << "src/zzz.cpp does not exist";
}

TEST(SourceScrapes, Inv3HeaderHelperReads) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject b = forPath(*dir, "src/b.cpp");
    const QJsonObject hat = row(b, QStringLiteral("hat"));
    EXPECT_EQ(hat.value(QStringLiteral("file")).toString(), QStringLiteral("tests/two/test_two.cpp"));
    EXPECT_EQ(hat.value(QStringLiteral("test")).toString(), QStringLiteral("T.Helper"));
}

TEST(SourceScrapes, Inv4BindingsAreScopedAndFollowed) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    EXPECT_FALSE(row(a, QStringLiteral("void f(")).isEmpty());
    EXPECT_EQ(row(a, QStringLiteral("why")).value(QStringLiteral("test")).toString(),
              QStringLiteral("S.ScopeA")) << "body is bound through src";
    EXPECT_TRUE(row(a, QStringLiteral("bonly")).isEmpty()) << "ScopeB's src reads b.cpp only";
    const QJsonObject b = forPath(*dir, "src/b.cpp");
    EXPECT_EQ(row(b, QStringLiteral("bonly")).value(QStringLiteral("test")).toString(),
              QStringLiteral("S.ScopeB"));
}

TEST(SourceScrapes, Inv5LiteralAndRegexAnchors) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    const QJsonObject re = row(a, QStringLiteral("a\\s*\\("));
    EXPECT_EQ(re.value(QStringLiteral("kind")).toString(), QStringLiteral("regex"));
    EXPECT_EQ(re.value(QStringLiteral("line")).toInt(), 28);
    EXPECT_EQ(row(a, QStringLiteral("b+")).value(QStringLiteral("kind")).toString(),
              QStringLiteral("regex"));
}

TEST(SourceScrapes, Inv6CommentsStringsAndVariables) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    EXPECT_TRUE(row(a, QStringLiteral("commented")).isEmpty());
    EXPECT_TRUE(row(a, QStringLiteral("strung")).isEmpty());
    EXPECT_EQ(a.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("unresolved_anchors")).toInt(), 1);
    EXPECT_EQ(row(a, QStringLiteral("held(")).value(QStringLiteral("line")).toInt(), 39)
        << "a variable holding a literal is that literal";
}

TEST(SourceScrapes, Inv7FilteredAndOrdered) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"),
                                       QJsonArray{QStringLiteral("src/b.cpp"), QStringLiteral("src/a.cpp")}}});
    const QJsonArray rows = r.value(QStringLiteral("scrapes")).toArray();
    ASSERT_FALSE(rows.isEmpty());
    QString lastKey;
    for (const QJsonValue v : rows) {
        const QJsonObject o = v.toObject();
        const QString key = QStringLiteral("%1|%2|%3")
                                .arg(o.value(QStringLiteral("path")).toString(),
                                     o.value(QStringLiteral("file")).toString())
                                .arg(o.value(QStringLiteral("line")).toInt(), 4, 10, QLatin1Char('0'));
        EXPECT_LE(lastKey, key);
        lastKey = key;
    }
    EXPECT_EQ(rows.first().toObject().value(QStringLiteral("path")).toString(), QStringLiteral("src/a.cpp"));

    const QJsonObject b = forPath(*dir, "src/b.cpp");
    for (const QJsonValue v : b.value(QStringLiteral("scrapes")).toArray())
        EXPECT_EQ(v.toObject().value(QStringLiteral("path")).toString(), QStringLiteral("src/b.cpp"));
    bool helperRead = false;
    for (const QJsonValue v : b.value(QStringLiteral("readers")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("via")).toString() == QLatin1String("slurpAll"))
            helperRead = o.value(QStringLiteral("test")).toString() == QLatin1String("T.Helper");
    }
    EXPECT_TRUE(helperRead) << QJsonDocument(b).toJson().constData();

    const QJsonObject capped = call(*dir, {{QStringLiteral("path"), QStringLiteral("src/a.cpp")},
                                           {QStringLiteral("limit"), 1}});
    EXPECT_EQ(capped.value(QStringLiteral("scrapes")).toArray().size(), 1);
    EXPECT_GT(capped.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("scrapes_total")).toInt(), 1);
    EXPECT_TRUE(capped.value(QStringLiteral("scanned")).toObject()
                    .value(QStringLiteral("rows_truncated")).toBool());
    EXPECT_FALSE(b.value(QStringLiteral("scanned")).toObject()
                     .value(QStringLiteral("rows_truncated")).toBool());
    // ANTS-8004 — the cut is said at the top, with the totals.
    EXPECT_TRUE(capped.value(QStringLiteral("truncated")).toBool());
    const int total = capped.value(QStringLiteral("scanned")).toObject()
                          .value(QStringLiteral("scrapes_total")).toInt();
    EXPECT_TRUE(capped.value(QStringLiteral("warning")).toString()
                    .contains(QStringLiteral("1 of %1 scrapes").arg(total)))
        << capped.value(QStringLiteral("warning")).toString().toStdString();
    EXPECT_FALSE(b.contains(QStringLiteral("truncated")));
    EXPECT_FALSE(b.contains(QStringLiteral("warning")));
}

TEST(SourceScrapes, Inv8Refusals) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const auto code = [&](const QJsonObject &args) {
        return call(*dir, args).value(QStringLiteral("code")).toString();
    };
    EXPECT_EQ(code({{QStringLiteral("offset"), -1}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{1}}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("path"), QStringLiteral("src/a.cpp")}, {QStringLiteral("limit"), 0}}),
              QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("path"), QStringLiteral("src/a.cpp")}, {QStringLiteral("limit"), 5001}}),
              QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("path"), QStringLiteral("../outside")}}), QStringLiteral("bad_path"));
    EXPECT_EQ(code({{QStringLiteral("path"), QStringLiteral("missing.cpp")}}), QStringLiteral("bad_path"));
}

namespace {

// The reader rows of `path` from `file`.
QList<QJsonObject> readersFrom(const QJsonObject &r, const QString &file) {
    QList<QJsonObject> out;
    for (const QJsonValue v : r.value(QStringLiteral("readers")).toArray())
        if (v.toObject().value(QStringLiteral("file")).toString() == file) out.append(v.toObject());
    return out;
}

QTemporaryDir *scriptFixture() {
    auto *dir = new QTemporaryDir;
    writeFile(dir->filePath("src/pkg/__init__.py"), "");
    writeFile(dir->filePath("src/pkg/store.py"), "x = 1\n");
    writeFile(dir->filePath("src/pkg/words.py"), "y = 1\n");
    writeFile(dir->filePath("src/pkg/plain.py"), "z = 1\n");
    writeFile(dir->filePath("src/pkg/alt.py"), "w = 1\n");
    writeFile(dir->filePath("src/pkg/Bundle.h"), "int b;\n");
    writeFile(dir->filePath("scripts/gate.sh"), "true\n");
    writeFile(dir->filePath("tools/nested.sh"), "true\n");
    writeFile(dir->filePath("tests/test_py.py"),
              "import inspect\n"                                                      // 1
              "from pathlib import Path\n"                                            // 2
              "import pkg.store as store_module\n"                                    // 3
              "from pkg import (\n"                                                   // 4
              "    words,  # a comment\n"                                             // 5
              ")\n"                                                                   // 6
              "from pkg.plain import helper\n"                                        // 7
              "ROOT = Path(__file__).resolve().parent.parent\n"                       // 8
              "_SRC = Path(__file__).resolve().parents[1] / \"src\" / \"pkg\"\n"      // 9
              "def test_getsource():\n"                                               // 10
              "    inspect.getsource(store_module)\n"                                 // 11
              "    inspect.getsource(words)\n"                                        // 12
              "def test_function_source():\n"                                         // 13
              "    inspect.getsource(helper)\n"                                       // 14
              "def test_join(tmp_path):\n"                                            // 15
              "    (ROOT / \"scripts\" / \"gate.sh\").read_text()\n"                  // 16
              "    (_SRC / 'Bundle.h').read_text()\n"                                 // 17
              "def test_noise(tmp_path):\n"                                           // 18
              "    (tmp_path / \"src\" / \"pkg\" / \"store.py\").write_text(\"\")\n"  // 19
              "    # ROOT / \"tools\" / \"nested.sh\"\n"                              // 20
              "    \"\"\"\n"                                                          // 21
              "    ROOT / \"tools\" / \"nested.sh\"\n"                                // 22
              "    \"\"\"\n"                                                          // 23
              "    inspect.getsource(unknown_module)\n"                               // 24
              "def test_dunder_file():\n"                                             // 25
              "    Path(words.__file__).read_text(encoding=\"utf-8\")\n"              // 26
              "def test_method():\n"                                                  // 27
              "    inspect.getsource(helper.method)\n"                                // 28
              "ALT = pathlib.Path(__file__).parent.parent / \"src\"\n"                // 29
              "(ALT / \"pkg\" / \"alt.py\").read_text()\n");                         // 30
    writeFile(dir->filePath("tests/guard/test_guard.sh"),
              "#!/bin/bash\n"                                                         // 1
              "SRC=$1\n"                                                              // 2
              "sed -n 1p \"$SRC/src/pkg/Bundle.h\"\n"                                 // 3
              "here=\"$(cd \"$(dirname \"${BASH_SOURCE[0]}\")\" && pwd)\"\n"          // 4
              "TOP=\"$(cd \"$here/../..\" && pwd)\"\n"                                // 5
              "cp \"$TOP/scripts/gate.sh\" /dev/null\n"                               // 6
              "# cp \"$TOP/tools/nested.sh\"\n"                                       // 7
              "T=$(mktemp -d)\n"                                                      // 8
              "cp \"$T/tools/nested.sh\" /dev/null\n"                                 // 9
              "helper() {\n"                                                          // 10
              "    D=$1\n"                                                            // 11
              "    cat \"$D/tools/nested.sh\"\n"                                      // 12
              "}\n"                                                                   // 13
              "SRC=$(mktemp -d)\n"                                                    // 14
              "cat \"$SRC/tools/nested.sh\"\n");                                      // 15
    return dir;
}

} // namespace

TEST(SourceScrapes, Inv10PythonGetsourceReadsItsModule) {
    std::unique_ptr<QTemporaryDir> dir(scriptFixture());
    const QString file = QStringLiteral("tests/test_py.py");
    const auto reader = [&](const char *path) {
        const QList<QJsonObject> rows = readersFrom(forPath(*dir, path), file);
        return rows.isEmpty() ? QJsonObject() : rows.first();
    };
    const QJsonObject store = reader("src/pkg/store.py");
    EXPECT_EQ(store.value(QStringLiteral("test")).toString(), QStringLiteral("test_getsource"));
    EXPECT_EQ(store.value(QStringLiteral("line")).toInt(), 11);
    EXPECT_EQ(store.value(QStringLiteral("via")).toString(), QStringLiteral("inspect.getsource(store_module)"));
    EXPECT_EQ(reader("src/pkg/words.py").value(QStringLiteral("line")).toInt(), 12)
        << "a name in a bracketed from-import is a module";
    const QList<QJsonObject> words = readersFrom(forPath(*dir, "src/pkg/words.py"), file);
    ASSERT_EQ(words.size(), 2);
    EXPECT_EQ(words.last().value(QStringLiteral("test")).toString(), QStringLiteral("test_dunder_file"));
    EXPECT_EQ(reader("src/pkg/plain.py").value(QStringLiteral("test")).toString(),
              QStringLiteral("test_function_source")) << "a function reads the module holding it";
    const QList<QJsonObject> plain = readersFrom(forPath(*dir, "src/pkg/plain.py"), file);
    ASSERT_EQ(plain.size(), 2);
    EXPECT_EQ(plain.last().value(QStringLiteral("test")).toString(), QStringLiteral("test_method"))
        << "an attribute of an imported name reads the module holding the name";

    QTemporaryDir dotRoot;
    writeFile(dotRoot.filePath(".ants/project.json"), "{\"source_roots\": [\".\"]}\n");
    writeFile(dotRoot.filePath("pkg/m.py"), "x = 1\n");
    writeFile(dotRoot.filePath("tests/test_m.py"),
              "import inspect\nfrom pkg import m\ndef test_m():\n    inspect.getsource(m)\n");
    EXPECT_EQ(readersFrom(forPath(dotRoot, "pkg/m.py"), QStringLiteral("tests/test_m.py")).size(), 1)
        << "a source root of \".\" still gives a root-relative path";
}

TEST(SourceScrapes, Inv11PythonJoinsFromTheTestFile) {
    std::unique_ptr<QTemporaryDir> dir(scriptFixture());
    const QString file = QStringLiteral("tests/test_py.py");
    const QList<QJsonObject> gate = readersFrom(forPath(*dir, "scripts/gate.sh"), file);
    ASSERT_EQ(gate.size(), 1);
    EXPECT_EQ(gate.first().value(QStringLiteral("test")).toString(), QStringLiteral("test_join"));
    EXPECT_EQ(gate.first().value(QStringLiteral("line")).toInt(), 16);
    const QList<QJsonObject> bundle = readersFrom(forPath(*dir, "src/pkg/Bundle.h"), file);
    ASSERT_EQ(bundle.size(), 1) << "a variable holding a directory joins, in either quote";
    EXPECT_EQ(bundle.first().value(QStringLiteral("line")).toInt(), 17);
    const QList<QJsonObject> alt = readersFrom(forPath(*dir, "src/pkg/alt.py"), file);
    ASSERT_EQ(alt.size(), 1) << "pathlib.Path assigned, then joined";
    EXPECT_EQ(alt.first().value(QStringLiteral("line")).toInt(), 30);
    for (const QJsonObject &o : readersFrom(forPath(*dir, "src/pkg/store.py"), file))
        EXPECT_NE(o.value(QStringLiteral("line")).toInt(), 19) << "tmp_path is not the repository";
    EXPECT_TRUE(readersFrom(forPath(*dir, "tools/nested.sh"), file).isEmpty())
        << "a comment or a docstring reads nothing";
    // ANTS-6994 — so a child script held in a string is a named gap.
    bool named = false;
    for (const QJsonValue v : forPath(*dir, "tools/nested.sh").value(QStringLiteral("not_covered")).toArray())
        named = named || v.toString().contains(QStringLiteral("string literal"));
    EXPECT_TRUE(named) << "not_covered names Python code inside a string literal";
}

TEST(SourceScrapes, Inv12ShellJoinsFromAKnownRoot) {
    std::unique_ptr<QTemporaryDir> dir(scriptFixture());
    const QString file = QStringLiteral("tests/guard/test_guard.sh");
    const QList<QJsonObject> bundle = readersFrom(forPath(*dir, "src/pkg/Bundle.h"), file);
    ASSERT_EQ(bundle.size(), 1) << "SRC=$1 at the top level";
    EXPECT_EQ(bundle.first().value(QStringLiteral("line")).toInt(), 3);
    EXPECT_EQ(bundle.first().value(QStringLiteral("via")).toString(), QStringLiteral("$SRC/src/pkg/Bundle.h"));
    const QList<QJsonObject> gate = readersFrom(forPath(*dir, "scripts/gate.sh"), file);
    ASSERT_EQ(gate.size(), 1) << "dirname of BASH_SOURCE, then a cd up from it";
    EXPECT_EQ(gate.first().value(QStringLiteral("line")).toInt(), 6);
    EXPECT_TRUE(readersFrom(forPath(*dir, "tools/nested.sh"), file).isEmpty())
        << "a comment, a mktemp variable, a function's $1 and a rebound name read nothing";
}

// ANTS-6782 — measured on OneUp, whose tests are Python and shell only:
// scrapes_total was 0.
TEST(SourceScrapes, Inv15PythonAndShellAnchors) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/m.py"), "x = 1\n");
    writeFile(dir.filePath("tests/test_m.py"),
              "import re\n"                                                   // 1
              "from pathlib import Path\n"                                    // 2
              "ROOT = Path(__file__).parent.parent\n"                         // 3
              "def test_text():\n"                                            // 4
              "    src = (ROOT / \"src/m.py\").read_text()\n"                 // 5
              "    assert \"needle\" in src\n"                                // 6
              "    assert 'gone' not in src and src.count(\"twice\") == 2\n"  // 7
              "    assert re.search(r\"pat\\d+\", src)\n"                     // 8
              "    assert \"inline\" in (ROOT / \"src/m.py\").read_text()\n"  // 9
              "def test_other():\n"                                           // 10
              "    assert \"unbound\" in src\n"                               // 11
              "    assert \"plain\" in \"plain text\"\n");                    // 12
    writeFile(dir.filePath("tests/run.sh"),
              "#!/bin/bash\n"                                                 // 1
              "TOP=\"$(cd \"$(dirname \"${BASH_SOURCE[0]}\")/..\" && pwd)\"\n" // 2
              "grep -qF -- 'fixed text' \"$TOP/src/m.py\"\n"                  // 3
              "grep -qE \"re[0-9]\" \"$TOP/src/m.py\" || exit 1\n"            // 4
              "grep -q needle_unquoted \"$TOP/src/m.py\"\n");                 // 5
    const QJsonObject r = forPath(dir, "src/m.py");
    QStringList got;
    for (const QJsonValue v : r.value(QStringLiteral("scrapes")).toArray()) {
        const QJsonObject o = v.toObject();
        got << QStringLiteral("%1:%2:%3:%4:%5").arg(o.value(QStringLiteral("file")).toString())
                   .arg(o.value(QStringLiteral("line")).toInt())
                   .arg(o.value(QStringLiteral("test")).toString(),
                        o.value(QStringLiteral("anchor")).toString(),
                        o.value(QStringLiteral("kind")).toString());
    }
    got.sort();   // two anchors share line 7
    EXPECT_EQ(got, (QStringList{
                       QStringLiteral("tests/run.sh:3::fixed text:literal"),
                       QStringLiteral("tests/run.sh:4::re[0-9]:regex"),
                       QStringLiteral("tests/test_m.py:6:test_text:needle:literal"),
                       QStringLiteral("tests/test_m.py:7:test_text:gone:literal"),
                       QStringLiteral("tests/test_m.py:7:test_text:twice:literal"),
                       QStringLiteral("tests/test_m.py:8:test_text:pat\\d+:regex"),
                       QStringLiteral("tests/test_m.py:9:test_text:inline:literal")}))
        << QJsonDocument(r).toJson().constData();
}

// ANTS-6782 — a glob reader pins no text; skip_walks leaves it out.
TEST(SourceScrapes, Inv16SkipWalksDropsListingReaders) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/m.py"), "x = 1\n");
    writeFile(dir.filePath("tests/test_m.py"),
              "from pathlib import Path\n"
              "ROOT = Path(__file__).parent.parent\n"
              "def test_walk():\n"
              "    for p in (ROOT / \"src\").glob(\"*.py\"):\n"
              "        p.read_text()\n"
              "def test_read():\n"
              "    (ROOT / \"src/m.py\").read_text()\n");
    const auto tests = [&](const QJsonObject &args) {
        QJsonObject a = args;
        a[QStringLiteral("path")] = QStringLiteral("src/m.py");
        QStringList out;
        for (const QJsonObject &o : readersFrom(call(dir, a), QStringLiteral("tests/test_m.py")))
            out << o.value(QStringLiteral("test")).toString();
        out.sort();
        return out;
    };
    EXPECT_EQ(tests({}), (QStringList{QStringLiteral("test_read"), QStringLiteral("test_walk")}));
    EXPECT_EQ(tests({{QStringLiteral("skip_walks"), true}}), (QStringList{QStringLiteral("test_read")}));
    const QJsonObject bad = call(dir, {{QStringLiteral("path"), QStringLiteral("src/m.py")},
                                       {QStringLiteral("skip_walks"), QStringLiteral("yes")}});
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(bad).toJson().constData();
}

// ANTS-6280 — a test over a list of files searches all of them; its anchor is
// charged to the file holding it. One no file holds stays on each.
TEST(SourceScrapes, Ants6280ListAnchorIsChargedToItsHolder) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("tests/list/test_list.cpp"),
              "TEST(L, Held) {\n"
              "    const std::string all = slurpList(LIST_SOURCES);\n"
              "    EXPECT_NE(all.find(\"int b(\"), npos);\n"
              "    EXPECT_EQ(all.find(\"nowhere\"), npos);\n"
              "}\n");
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    EXPECT_TRUE(row(a, QStringLiteral("int b(")).isEmpty());
    EXPECT_FALSE(row(a, QStringLiteral("nowhere")).isEmpty());
    EXPECT_EQ(a.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("held_elsewhere")).toInt(), 1);
    const QJsonObject b = forPath(*dir, "src/b.cpp");
    EXPECT_FALSE(row(b, QStringLiteral("int b(")).isEmpty());
    EXPECT_FALSE(row(b, QStringLiteral("nowhere")).isEmpty());
    // The test still searches a.cpp for both, so its reader row counts both.
    for (const QJsonObject &o : readersFrom(a, QStringLiteral("tests/list/test_list.cpp")))
        EXPECT_EQ(o.value(QStringLiteral("scrapes")).toInt(), 2);
}

// ANTS-6280 — the pre-build question: which text a test searches for did this
// edit remove? Only an anchor the ref's file held and no file of its test
// holds now is a row.
TEST(SourceScrapes, Ants6280LostSinceNamesRemovedAnchors) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const auto git = [&dir](const QStringList &args) {
        QProcess p;
        p.setWorkingDirectory(dir->path());
        p.start(QStringLiteral("git"),
                QStringList{QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                            QStringLiteral("-c"), QStringLiteral("user.name=t"),
                            QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false")} + args);
        return p.waitForFinished(20000) && p.exitCode() == 0;
    };
    writeFile(dir->filePath("src/a.cpp"),
              "int a() { return 0; }\n// say \"hi\"\nint moved;\nint kept;\nint two\n  words;\n");
    writeFile(dir->filePath("src/gone.cpp"), "int cee;\n");
    writeFile(dir->filePath("tests/lost/test_lost.cpp"),
              "TEST(G, Gone) {\n"
              "    const std::string g = slurpFile(std::string(ROOT_DIR) + \"/src/gone.cpp\");\n"
              "    EXPECT_NE(g.find(\"cee\"), npos);\n"
              "}\n"
              "TEST(G, List) {\n"
              "    const std::string all = slurpList(LIST_SOURCES);\n"
              "    EXPECT_NE(all.find(\"int moved;\"), npos);\n"
              "    EXPECT_NE(all.find(\"int two\\n  words;\"), npos);\n"
              "    EXPECT_EQ(all.find(\"never here\"), npos);\n"
              "}\n"
              "TEST(G, One) {\n"
              "    const std::string src = slurpFile(SRC_A_PATH);\n"
              "    EXPECT_NE(src.find(\"int kept;\"), npos);\n"
              "    EXPECT_NE(src.find(\"int moved;\"), npos);\n"
              "}\n");
    // In both files before, then in one: a test that looks in each file fails.
    writeFile(dir->filePath("src/b.cpp"), "int b() { return 0; }\nint two\n  words;\n");
    ASSERT_TRUE(git({QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(git({QStringLiteral("add"), QStringLiteral("-A")}));
    ASSERT_TRUE(git({QStringLiteral("commit"), QStringLiteral("-qm"), QStringLiteral("one")}));
    const auto lost = [&dir](const QJsonObject &extra = {}) {
        QJsonObject args = extra;
        args[QStringLiteral("lost_since")] = QStringLiteral("HEAD");
        return call(*dir, args);
    };
    const QJsonObject clean = lost();
    EXPECT_TRUE(clean.value(QStringLiteral("ok")).toBool()) << QJsonDocument(clean).toJson().constData();
    EXPECT_TRUE(clean.value(QStringLiteral("scrapes")).toArray().isEmpty());
    EXPECT_EQ(clean.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("changed_files")).toInt(), 0);

    writeFile(dir->filePath("src/a.cpp"), "int z;\nint kept;\n");
    writeFile(dir->filePath("src/b.cpp"), "int b() { return 0; }\nint moved;\nint two\n  words;\n");
    ASSERT_TRUE(QFile::remove(dir->filePath("src/gone.cpp")));
    const QJsonObject r = lost();
    QStringList got;
    for (const QJsonValue v : r.value(QStringLiteral("scrapes")).toArray()) {
        const QJsonObject o = v.toObject();
        got << o.value(QStringLiteral("path")).toString() + QLatin1Char(' ')
                   + o.value(QStringLiteral("test")).toString() + QLatin1Char(' ')
                   + o.value(QStringLiteral("anchor")).toString();
        EXPECT_EQ(o.value(QStringLiteral("still_in")).toString(),
                  got.last().contains(QStringLiteral("G.List")) ? QStringLiteral("src/b.cpp") : QString());
    }
    got.sort();
    // "int moved;" left a.cpp for b.cpp: lost to G.One, still found by G.List.
    EXPECT_EQ(got, (QStringList{QStringLiteral("src/a.cpp G.List int two\\n  words;"),
                                QStringLiteral("src/a.cpp G.One int moved;"),
                                QStringLiteral("src/a.cpp S.One int a("),
                                QStringLiteral("src/a.cpp S.One say \\\"hi\\\""),
                                QStringLiteral("src/a.cpp S.Regex a\\s*\\("),
                                QStringLiteral("src/gone.cpp G.Gone cee")}))
        << QJsonDocument(r).toJson().constData();
    EXPECT_FALSE(r.contains(QStringLiteral("readers")));
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("changed_files")).toInt(), 3);
    EXPECT_TRUE(lost({{QStringLiteral("path"), QStringLiteral("src/b.cpp")}})
                    .value(QStringLiteral("scrapes")).toArray().isEmpty());
    EXPECT_EQ(lost({{QStringLiteral("path"), QStringLiteral("src/gone.cpp")}})
                  .value(QStringLiteral("scrapes")).toArray().size(), 1) << "a deleted file can be asked about";
    EXPECT_EQ(call(*dir, {{QStringLiteral("path"), QStringLiteral("src/gone.cpp")}})
                  .value(QStringLiteral("code")).toString(), QStringLiteral("bad_path"));

    for (const QJsonValue &bad : {QJsonValue(QStringLiteral("nosuchref")), QJsonValue(QStringLiteral("--all")),
                                  QJsonValue(QString()), QJsonValue(3)})
        EXPECT_EQ(call(*dir, {{QStringLiteral("lost_since"), bad}}).value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args"));
    QTemporaryDir plain;
    writeFile(plain.filePath("src/a.cpp"), "int a;\n");
    EXPECT_EQ(call(plain, {{QStringLiteral("lost_since"), QStringLiteral("HEAD")}})
                  .value(QStringLiteral("code")).toString(), QStringLiteral("not_a_git_repo"));
}

// ANTS-6628 — a listing cut at 2,000 files, and a test file read only up to an
// unclosed raw string, are counted in `scanned`, so the rows do not read as
// complete.
TEST(SourceScrapes, Inv17CutListingsAndFilesAreCounted) {
    QTemporaryDir dir;
    for (int i = 0; i <= 2000; ++i)
        writeFile(dir.filePath(QStringLiteral("src/f%1.py").arg(i)), "x = 1\n");
    writeFile(dir.filePath("tests/test_g.py"),
              "from pathlib import Path\n"
              "ROOT = Path(__file__).parent.parent\n"
              "def test_walk():\n"
              "    for p in (ROOT / \"src\").glob(\"*.py\"):\n"
              "        p.read_text()\n");
    writeFile(dir.filePath("tests/test_raw.cpp"),
              "TEST(S, Raw) {\n"
              "    const char *s = R\"x(never closed;\n"
              "}\n");
    const QJsonObject r = call(dir, {{QStringLiteral("path"), QStringLiteral("src/f0.py")}});
    const QJsonObject scanned = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(scanned.value(QStringLiteral("files_cut_short")).toInt(), 1)
        << QJsonDocument(scanned).toJson().constData();
    EXPECT_GE(scanned.value(QStringLiteral("listings_capped")).toInt(), 1);
}

TEST(SourceScrapes, Inv13NoticeWhenNoTestFileWasRead) {
    QTemporaryDir empty;
    writeFile(empty.filePath(".ants/project.json"), "{\"test_roots\": [\"tests\"]}\n");
    writeFile(empty.filePath("src/a.js"), "a();\n");
    writeFile(empty.filePath("tests/a_test.rb"), "a()\n");   // ANTS-8010: .js is read now
    const QJsonObject r = forPath(empty, "src/a.js");
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("test_files")).toInt(), 0);
    const QJsonArray notices = r.value(QStringLiteral("notices")).toArray();
    ASSERT_EQ(notices.size(), 1) << QJsonDocument(r).toJson().constData();
    EXPECT_TRUE(notices.first().toString().contains(QStringLiteral("tests")));

    std::unique_ptr<QTemporaryDir> scripts(scriptFixture());
    const QJsonObject read = forPath(*scripts, "src/pkg/store.py");
    EXPECT_EQ(read.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("test_files")).toInt(), 2);
    EXPECT_FALSE(read.contains(QStringLiteral("notices")));
}

// ANTS-7443 (F455) / ANTS-6005 — declared test_roots none of which is a
// directory fall back to "tests", as every other walk resolves them. A
// missing entry is already dropped by ProjectSettings::load(); a file is not.
TEST(SourceScrapes, Ants6005TestRootsThatAreNotFoldersFallBackToTests) {
    QTemporaryDir dir;
    writeFile(dir.filePath(".ants/project.json"), "{\"test_roots\": [\"notes.txt\"]}\n");
    writeFile(dir.filePath("notes.txt"), "not a folder\n");
    writeFile(dir.filePath("src/a.py"), "x = 1\n");
    writeFile(dir.filePath("tests/test_a.py"), "def test_a():\n    open('src/a.py').read()\n");
    const QJsonObject r = forPath(dir, "src/a.py");
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("test_files")).toInt(), 1)
        << QJsonDocument(r).toJson().constData();
}

// ANTS-7443 (F455) — trace and source_scrapes resolve test roots through
// ProjectSettings::resolveRoots, and trace names test files by
// CodeWalk::isTestPath; neither keeps a copy of its own.
TEST(SourceScrapes, Ants7443OneTestRootRule) {
    const auto slurp = [](const char *rel) {
        return ants_test::slurpFile(std::string(ANTS_SRC_DIR) + rel);
    };
    const std::string trace = slurp("/trace/trace.cpp");
    const std::string scrapes = slurp("/sourcescrapes.cpp");
    ASSERT_FALSE(trace.empty());
    ASSERT_FALSE(scrapes.empty());
    for (const std::string *s : {&trace, &scrapes})
        EXPECT_NE(s->find("ProjectSettings::resolveRoots("), std::string::npos);
    EXPECT_NE(trace.find("CodeWalk::isTestPath("), std::string::npos);
    EXPECT_EQ(trace.find("isTestFile"), std::string::npos) << "trace keeps its own test rule";
    EXPECT_EQ(scrapes.find("testRoots.value_or"), std::string::npos)
        << "source_scrapes keeps its own test-root fallback";
}

TEST(SourceScrapes, Inv9Wiring) {
    const auto slurp = [](const char *rel) {
        return ants_test::slurpFile(std::string(ANTS_SRC_DIR) + rel);
    };
    const std::string reg = slurp("/mcptoolregistry.cpp");
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(reg.empty());
    ASSERT_FALSE(ci.empty());
    const auto at = reg.find("registerToolProvider(\"source_scrapes\"");
    ASSERT_NE(at, std::string::npos);
    // ANTS-3681 — this registration entry only, up to the next
    // registerToolProvider( call, not a byte window that also read the
    // neighbouring entry's contract.
    const std::string entry = ants_test::regionBetween(
        reg, "registerToolProvider(\"source_scrapes\"", "registerToolProvider(");
    ASSERT_FALSE(entry.empty());
    EXPECT_NE(entry.find("CallerCwdContract::Required"), std::string::npos);
    const auto scoped = reg.find("registerProjectScopedVerbs");
    ASSERT_NE(scoped, std::string::npos);
    EXPECT_LT(scoped, at);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"source_scrapes\"))"), std::string::npos);
    const auto schema = ci.find("t[\"name\"] = \"source_scrapes\";");
    ASSERT_NE(schema, std::string::npos);
    const auto end = ci.find("tools.append(t);", schema);
    ASSERT_NE(end, std::string::npos);
    const std::string body = ci.substr(schema, end - schema);
    EXPECT_NE(body.find("schema[\"type\"] = \"object\";"), std::string::npos);
}

// ANTS-6338 — os.path joins from __file__, and directory walks, are reads.
TEST(SourceScrapes, Ants6338OsPathAndWalksAreReads) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/one.py"), "x = 1\n");
    writeFile(dir.filePath("src/two.py"), "x = 2\n");
    writeFile(dir.filePath("src/deep/three.py"), "x = 3\n");
    writeFile(dir.filePath("src/notes.txt"), "x\n");
    writeFile(dir.filePath("src/__pycache__/one.pyc"), "x\n");
    writeFile(dir.filePath("tools/run.py"), "x = 4\n");
    writeFile(dir.filePath("tests/test_os.py"),
              "import os\n"
              "from pathlib import Path\n"
              "HERE = os.path.dirname(os.path.abspath(__file__))\n"
              "SRC = os.path.join(HERE, '..', 'src')\n"
              "ROOT = Path(__file__).parent.parent\n"
              "\n"
              "def test_join():\n"
              "    open(os.path.join(os.path.dirname(__file__), '..', 'tools', 'run.py')).read()\n"
              "\n"
              "def test_var():\n"
              "    open(os.path.join(SRC, 'one.py')).read()\n"
              "\n"
              "def test_glob():\n"
              "    for p in (ROOT / 'src').glob('*.py'):\n"
              "        p.read_text()\n"
              "\n"
              "def test_walk():\n"
              "    for a, b, c in os.walk(SRC):\n"
              "        pass\n"
              "\n"
              "def test_tree(tmp_path):\n"
              "    open(os.path.join(tmp_path, 'src', 'two.py')).read()\n");
    const QString file = QStringLiteral("tests/test_os.py");
    const auto tests = [&](const char *path) {
        QStringList out;
        for (const QJsonObject &o : readersFrom(forPath(dir, path), file))
            out << o.value(QStringLiteral("test")).toString();
        out.sort();
        return out;
    };
    EXPECT_EQ(tests("tools/run.py"), QStringList{QStringLiteral("test_join")});
    EXPECT_EQ(tests("src/one.py"), (QStringList{QStringLiteral("test_glob"), QStringLiteral("test_var"),
                                                QStringLiteral("test_walk")}));
    EXPECT_EQ(tests("src/two.py"), (QStringList{QStringLiteral("test_glob"), QStringLiteral("test_walk")}))
        << "a tmp_path tree is not the repository";
    EXPECT_EQ(tests("src/deep/three.py"), QStringList{QStringLiteral("test_walk")})
        << "glob stays in its directory; os.walk descends";
    EXPECT_EQ(tests("src/notes.txt"), QStringList{QStringLiteral("test_walk")});
    EXPECT_TRUE(tests("src/__pycache__/one.pyc").isEmpty()) << "a cache directory is not read";
}

// ANTS-6343 — a walk's root may come from a module's __file__, climb with
// .parent, name a sub-directory in its pattern, or be each member of a tuple.
TEST(SourceScrapes, Ants6343WalksThroughModuleRootsAndTuples) {
    QTemporaryDir dir;
    writeFile(dir.filePath("pkg/words.py"), "x = 1\n");
    writeFile(dir.filePath("pkg/votes.py"), "x = 2\n");
    writeFile(dir.filePath("pkg_import/fetch.py"), "x = 3\n");
    writeFile(dir.filePath("other/alone.py"), "x = 4\n");
    writeFile(dir.filePath("tests/test_words.py"),
              "from pathlib import Path\n"
              "from pkg import words\n"
              "SOURCE = Path(words.__file__).parent\n"
              "NOT_IMPORTED = Path(ghost.__file__).parent\n"
              "\n"
              "def test_own():\n"
              "    for p in SOURCE.glob(\"*.py\"):\n"
              "        p.read_text()\n"
              "\n"
              "def test_sibling():\n"
              "    for p in sorted(SOURCE.parent.glob(\"pkg_import/*.py\")):\n"
              "        p.read_text()\n"
              "\n"
              "def test_ghost():\n"
              "    for p in NOT_IMPORTED.glob(\"*.py\"):\n"
              "        p.read_text()\n");
    writeFile(dir.filePath("tests/test_net.py"),
              "from pathlib import Path\n"
              "_SRC = Path(__file__).resolve().parent.parent / \"pkg\"\n"
              "_WALKED = (_SRC, _SRC.parent / \"pkg_import\")\n"
              "\n"
              "def test_net():\n"
              "    for s in sorted(path for root in _WALKED for path in root.rglob(\"*.py\")):\n"
              "        s.read_text()\n"
              "\n"
              "def test_tmp(tmp_path):\n"
              "    for root in (tmp_path, tmp_path / \"x\"):\n"
              "        list(root.rglob(\"*.py\"))\n");
    const auto tests = [&](const char *path, const char *file) {
        QStringList out;
        for (const QJsonObject &o : readersFrom(forPath(dir, path), QString::fromLatin1(file)))
            out << o.value(QStringLiteral("test")).toString();
        out.sort();
        return out;
    };
    EXPECT_EQ(tests("pkg/votes.py", "tests/test_words.py"), QStringList{QStringLiteral("test_own")});
    EXPECT_EQ(tests("pkg_import/fetch.py", "tests/test_words.py"),
              QStringList{QStringLiteral("test_sibling")});
    EXPECT_EQ(tests("pkg/votes.py", "tests/test_net.py"), QStringList{QStringLiteral("test_net")});
    EXPECT_EQ(tests("pkg_import/fetch.py", "tests/test_net.py"), QStringList{QStringLiteral("test_net")});
    EXPECT_TRUE(tests("other/alone.py", "tests/test_words.py").isEmpty());
    EXPECT_TRUE(tests("other/alone.py", "tests/test_net.py").isEmpty());
}

// ANTS-6340 — a definition in a test root's own CMakeLists.txt, joined with `/`.
TEST(SourceScrapes, Ants6340NestedDefinitionAndPathChain) {
    QTemporaryDir dir;
    writeFile(dir.filePath("CMakeLists.txt"), "project(x)\n");
    writeFile(dir.filePath("engine/r/render.cpp"), "int r;\n");
    writeFile(dir.filePath("assets/shaders/a.glsl"), "x\n");
    writeFile(dir.filePath("tests/CMakeLists.txt"),
              "add_executable(t test_r.cpp)\n"
              "target_compile_definitions(t PRIVATE SHADER_DIR=\"${CMAKE_SOURCE_DIR}/assets/shaders\")\n");
    writeFile(dir.filePath("tests/test_r.cpp"),
              "#include <gtest/gtest.h>\n"
              "TEST(R, Reads) {\n"
              "    std::ifstream f(std::filesystem::path(SHADER_DIR) / \"..\" / \"..\" / \"engine\" / \"r\" / \"render.cpp\");\n"
              "}\n");
    const QList<QJsonObject> rows = readersFrom(forPath(dir, "engine/r/render.cpp"), QStringLiteral("tests/test_r.cpp"));
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(rows.first().value(QStringLiteral("test")).toString(), QStringLiteral("R.Reads"));
}

// ANTS-6285 — a C test file is read too, as the other C-family verbs read it
// (FileOutline::isCFamilyExt includes `c`).
TEST(SourceScrapes, Ants6285ReadsCTestFiles) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("tests/three/test_three.c"),
              "TEST(C, Three) {\n"
              "    const char *src = slurpFile(SRC_A_PATH);\n"
              "    EXPECT_NE(src.find(\"int three_marker(\"), npos);\n"
              "}\n");
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    ASSERT_TRUE(a.value(QStringLiteral("ok")).toBool()) << QJsonDocument(a).toJson().constData();
    EXPECT_EQ(row(a, QStringLiteral("int three_marker(")).value(QStringLiteral("file")).toString(),
              QStringLiteral("tests/three/test_three.c"))
        << QJsonDocument(a).toJson().constData();
}

// ANTS-6292 — a test that reads a source through its own helper, joining
// __FILE__'s folder with a relative literal, is a reader of that source. The
// shape is session_save_worker's `source("sessionmanager.cpp")`.
TEST(SourceScrapes, Ants6292FileRelativeHelperReads) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("tests/four/test_four.cpp"),
              "QString source(const char *rel) {\n"
              "    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()\n"
              "            + QStringLiteral(\"/../../src/\") + QString::fromLatin1(rel));\n"
              "    f.open(QIODevice::ReadOnly);\n"
              "    return QString::fromUtf8(f.readAll());\n"
              "}\n"
              "TEST(F, Four) {\n"
              "    const QString src = source(\"a.cpp\");\n"
              "    EXPECT_TRUE(src.contains(\"int four_marker(\"));\n"
              "}\n");
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    ASSERT_TRUE(a.value(QStringLiteral("ok")).toBool()) << QJsonDocument(a).toJson().constData();
    const QJsonObject r = row(a, QStringLiteral("int four_marker("));
    EXPECT_EQ(r.value(QStringLiteral("file")).toString(), QStringLiteral("tests/four/test_four.cpp"))
        << QJsonDocument(a).toJson().constData();
    EXPECT_EQ(r.value(QStringLiteral("test")).toString(), QStringLiteral("F.Four"));
}

// ANTS-6292 — the same helper with the file as its default argument, as
// session_save_guards writes it: `source()` reads that file.
TEST(SourceScrapes, Ants6292DefaultArgumentHelperReads) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("tests/five/test_five.cpp"),
              "QString source(const char *rel = \"b.cpp\") {\n"
              "    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()\n"
              "            + QStringLiteral(\"/../../src/\") + QString::fromLatin1(rel));\n"
              "    f.open(QIODevice::ReadOnly);\n"
              "    return QString::fromUtf8(f.readAll());\n"
              "}\n"
              "TEST(F, Five) {\n"
              "    const QString s = source();\n"
              "    EXPECT_TRUE(s.contains(\"int five_marker(\"));\n"
              "}\n");
    const QJsonObject b = forPath(*dir, "src/b.cpp");
    ASSERT_TRUE(b.value(QStringLiteral("ok")).toBool()) << QJsonDocument(b).toJson().constData();
    EXPECT_EQ(row(b, QStringLiteral("int five_marker(")).value(QStringLiteral("file")).toString(),
              QStringLiteral("tests/five/test_five.cpp"))
        << QJsonDocument(b).toJson().constData();
}

// ANTS-6374 — DOOM_Ants' two shapes: a macro set outside CMake glued to a
// literal (`ROOT_MACRO "/a.cpp"`), and a file-local helper given a bare name
// (`slurp("b.cpp")`). A literal that names exactly one file in the tree is a
// read of it.
TEST(SourceScrapes, Ants6374GluedMacroAndBareNameRead) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("tests/six/six_test.cpp"),
              "static std::string slurp(const std::string &name) {\n"
              "    std::ifstream f(name);\n"
              "    return std::string();\n"
              "}\n"
              "int main() {\n"
              "    const std::string a = slurp(OUTSIDE_ROOT \"/a.cpp\");\n"
              "    check(a.find(\"int six_glued(\") != npos);\n"
              "    const std::string c = slurp(std::string(OUTSIDE_ROOT) + \"/a.cpp\");\n"
              "    check(c.find(\"int six_concat(\") != npos);\n"
              "    const std::string b = slurp(\"b.cpp\");\n"
              "    check(b.find(\"int six_bare(\") != npos);\n"
              "    check(b.find(\"vtparser.h\") != npos);\n"
              "    return 0;\n"
              "}\n");
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    EXPECT_EQ(row(a, QStringLiteral("int six_glued(")).value(QStringLiteral("file")).toString(),
              QStringLiteral("tests/six/six_test.cpp"))
        << QJsonDocument(a).toJson().constData();
    EXPECT_EQ(row(a, QStringLiteral("int six_concat(")).value(QStringLiteral("file")).toString(),
              QStringLiteral("tests/six/six_test.cpp"))
        << "std::string(MACRO) + \"/a.cpp\" is the same read";
    const QJsonObject b = forPath(*dir, "src/b.cpp");
    EXPECT_EQ(row(b, QStringLiteral("int six_bare(")).value(QStringLiteral("file")).toString(),
              QStringLiteral("tests/six/six_test.cpp"))
        << QJsonDocument(b).toJson().constData();
}

// ANTS-7286 — a prefixed character literal (L'{', u8'(') is a literal, not a
// digit separator followed by code: its brace or parenthesis must not end or
// open a statement, so the reads and anchors after it keep their tests.
TEST(SourceScrapes, Ants7286PrefixedCharLiteralsAreLiterals) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    writeFile(dir->filePath("tests/seven/test_seven.cpp"),
              "TEST(W, Wide) {\n"
              "    const wchar_t open = L'{';\n"
              "    const char8_t paren = u8'(';\n"
              "    const std::string src = slurpFile(SRC_A_PATH);\n"
              "    EXPECT_NE(src.find(\"wide_anchor\"), npos);\n"
              "}\n"
              "TEST(W, After) {\n"
              "    const std::string src = slurpFile(SRC_B_PATH);\n"
              "    EXPECT_NE(src.find(\"after_anchor\"), npos);\n"
              "}\n");
    const QJsonObject a = forPath(*dir, "src/a.cpp");
    const QJsonObject wide = row(a, QStringLiteral("wide_anchor"));
    EXPECT_EQ(wide.value(QStringLiteral("test")).toString(), QStringLiteral("W.Wide"))
        << QJsonDocument(a).toJson().constData();
    EXPECT_EQ(wide.value(QStringLiteral("line")).toInt(), 5);
    const QJsonObject b = forPath(*dir, "src/b.cpp");
    const QJsonObject after = row(b, QStringLiteral("after_anchor"));
    EXPECT_EQ(after.value(QStringLiteral("test")).toString(), QStringLiteral("W.After"))
        << QJsonDocument(b).toJson().constData();
    EXPECT_EQ(after.value(QStringLiteral("line")).toInt(), 9);
}

// ANTS-7286 — the five C-family scanners share DigitSeparator::at, directly or
// through CharLiteral::opensAt, so no hand-written copy of the rule can drift
// from it again.
TEST(SourceScrapes, Ants7286ScannersShareTheDigitSeparatorRule) {
    for (const char *rel : {"/sourcescrapes.cpp", "/commentclaims.cpp", "/readregion.cpp",
                            "/docsymbols.cpp", "/symbolquery.cpp"}) {
        const std::string src = ants_test::slurpFile(std::string(ANTS_SRC_DIR) + rel);
        ASSERT_FALSE(src.empty()) << rel;
        EXPECT_TRUE(src.find("DigitSeparator::at(") != std::string::npos ||
                    src.find("CharLiteral::opensAt(") != std::string::npos)
            << rel << " must ask digitseparator.h, not keep its own copy";
    }
}

// ANTS-8010 — a JavaScript or TypeScript test: readFileSync from the root, a
// URL beside the test file, a join from import.meta.dirname or a bound path;
// anchors through expect(), the string methods and a regex's test().
TEST(SourceScrapes, Ants8010JavaScriptTestsAreRead) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/ui/styles.css"), ":root {}\n");
    writeFile(dir.filePath("src/m.ts"), "export const a = 1;\n");
    writeFile(dir.filePath("docs/spec.md"), "plain\n");
    writeFile(dir.filePath("tests/data/set.json"), "[]\n");
    writeFile(dir.filePath("tests/unit/a.test.ts"),
              "import { readFileSync } from \"node:fs\";\n"                                 // 1
              "import path from \"node:path\";\n"                                           // 2
              "import { a } from \"../../src/m.js\";\n"                                     // 3
              "const SPEC = readFileSync(\"docs/spec.md\", \"utf8\");\n"                    // 4
              "const ROOT = path.resolve(import.meta.dirname, \"../..\");\n"                // 5
              "describe(\"styles\", () => {\n"                                              // 6
              "  const css = readFileSync(path.join(ROOT, \"src/ui/styles.css\"), \"utf8\");\n" // 7
              "  it(\"has a root\", () => {\n"                                              // 8
              "    expect(css).toContain(\":root\"); const s = \"css.includes('quoted')\";\n" // 9
              "    expect(css).not.toMatch(/--gone: \\d+/);\n"                              // 10
              "    expect(css.includes('both') && css.indexOf(`tick`) > 0).toBe(true);\n" // 11
              "  });\n"                                                                     // 12
              "  it('reads a URL', () => {\n"                                               // 13
              "    const set = readFileSync(new URL(\"../data/set.json\", import.meta.url), \"utf8\");\n" // 14
              "    expect(/\\[\\]/.test(set)).toBe(true);\n"                                // 15
              "  });\n"                                                                     // 16
              "});\n"                                                                       // 17
              "it(\"outside\", () => {\n"                                                   // 18
              "  expect(css).toContain(\"unbound\");\n"                                     // 19
              "  // readFileSync(\"src/m.ts\")\n"                                           // 20
              "  expect(SPEC).toMatch(\"plain\");\n"                                        // 21
              "  expect(\"x\").toContain(\"literal only\");\n"                              // 22
              "  expect(readFileSync(\"src/m.ts\", \"utf8\")).toContain(\"inline\");\n"     // 23
              "});\n"                                                                       // 24
              "/* readFileSync(\"src/ui/styles.css\")\n"                                    // 25
              "*/\n"                                                                        // 26
              "const tmp = readFileSync(`/proc/${pid}/stat`, \"utf8\");\n"   // 27
              "const again = SPEC; again.includes(\"copied\");\n"                        // 28
              "let held = \"\";\n"                                                       // 29
              "held = readFileSync(\"src/m.ts\", \"utf8\");\n"                         // 30
              "held.includes(\"reassigned\");\n"                                        // 31
              "let late: string;\n"                                                      // 32
              "beforeAll(() => { late = readFileSync(\"src/ui/styles.css\", \"utf8\"); });\n" // 33
              "const f = () => /arrow/.test(late);\n"                                    // 34
              "/_under/.test(late);\n"                                                   // 35
              "it(\"one\", () => { const once = readFileSync(\"docs/spec.md\", \"utf8\"); });\n" // 36
              "once.includes(\"gone\");\n");                                            // 37
    const QJsonObject r = call(dir, {{QStringLiteral("paths"),
                          QJsonArray{QStringLiteral("src"), QStringLiteral("docs"), QStringLiteral("tests/data")}}});
    const auto rows = [&](const char *list, const char *extra) {
        QStringList out;
        for (const QJsonValue v : r.value(QString::fromLatin1(list)).toArray()) {
            const QJsonObject o = v.toObject();
            out << QStringLiteral("%1:%2:%3:%4").arg(o.value(QStringLiteral("path")).toString())
                       .arg(o.value(QStringLiteral("line")).toInt())
                       .arg(o.value(QStringLiteral("test")).toString(),
                            o.value(QString::fromLatin1(extra)).toString())
                   + (QByteArray(list) == "scrapes"
                          ? QLatin1Char(':') + o.value(QStringLiteral("kind")).toString()
                          : QString());
        }
        out.sort();
        return out;
    };
    EXPECT_EQ(rows("scrapes", "anchor").join(QLatin1Char('\n')).toStdString(), (QStringList{
        QStringLiteral("docs/spec.md:21:outside:plain:literal"),
        QStringLiteral("docs/spec.md:28::copied:literal"),
        QStringLiteral("src/m.ts:23:outside:inline:literal"),
        QStringLiteral("src/m.ts:31::reassigned:literal"),
        QStringLiteral("src/ui/styles.css:10:styles > has a root:--gone: \\d+:regex"),
        QStringLiteral("src/ui/styles.css:11:styles > has a root:both:literal"),
        QStringLiteral("src/ui/styles.css:11:styles > has a root:tick:literal"),
        QStringLiteral("src/ui/styles.css:34::arrow:regex"),
        QStringLiteral("src/ui/styles.css:35::_under:regex"),
        QStringLiteral("src/ui/styles.css:9:styles > has a root::root:literal"),
        QStringLiteral("tests/data/set.json:15:styles > reads a URL:\\[\\]:regex")}).join(QLatin1Char('\n')).toStdString())
        << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(rows("readers", "file").join(QLatin1Char('\n')).toStdString(), (QStringList{
        QStringLiteral("docs/spec.md:36:one:tests/unit/a.test.ts"),
        QStringLiteral("docs/spec.md:4::tests/unit/a.test.ts"),
        QStringLiteral("src/m.ts:23:outside:tests/unit/a.test.ts"),
        QStringLiteral("src/m.ts:30::tests/unit/a.test.ts"),
        QStringLiteral("src/ui/styles.css:33::tests/unit/a.test.ts"),
        QStringLiteral("src/ui/styles.css:7:styles:tests/unit/a.test.ts"),
        QStringLiteral("tests/data/set.json:14:styles > reads a URL:tests/unit/a.test.ts")}).join(QLatin1Char('\n')).toStdString())
        << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("test_files")).toInt(), 1);
}

// ANTS-8136 — code inside a template literal's ${…} is code: a read there is a
// reader, and a regex's exec() or test() may take the read itself.
TEST(SourceScrapes, Ants8136ReadInsideATemplateLiteral) {
    QTemporaryDir dir;
    writeFile(dir.filePath(".ants/project.json"), "{\"source_roots\": [\"scripts\"], \"test_roots\": [\"tests\"]}\n");
    writeFile(dir.filePath("scripts/ci.sh"), "NODE_VERSION='24'\n");
    writeFile(dir.filePath("scripts/b.sh"), "b\n");
    writeFile(dir.filePath("tests/a.test.ts"),
              "const v = `echo ${/^V='(\\d+)'$/m.exec(readFileSync(\"scripts/ci.sh\", \"utf8\"))![1]} and }`;\n"  // 1
              "const n = `a ${`b ${readFileSync(\"scripts/b.sh\")}`} c`;\n"                                   // 2
              "expect(/b/.test(readFileSync(\"scripts/b.sh\", \"utf8\"))).toBe(true);\n"                         // 3
              "const s = `readFileSync(\"scripts/ci.sh\") \\${readFileSync(\"scripts/ci.sh\")}`;\n"             // 4
              "const long = `one ${1}\n"                                                                        // 5
              "readFileSync(\"scripts/ci.sh\")`; readFileSync(\"scripts/b.sh\", \"latin1\");\n");              // 6
    const QJsonObject r = call(dir, {{QStringLiteral("paths"), QJsonArray{QStringLiteral("scripts")}}});
    QStringList got;
    for (const QJsonValue v : r.value(QStringLiteral("readers")).toArray()) {
        const QJsonObject o = v.toObject();
        got << QStringLiteral("reader:%1:%2").arg(o.value(QStringLiteral("path")).toString())
                   .arg(o.value(QStringLiteral("line")).toInt());
    }
    for (const QJsonValue v : r.value(QStringLiteral("scrapes")).toArray()) {
        const QJsonObject o = v.toObject();
        got << QStringLiteral("scrape:%1:%2:%3").arg(o.value(QStringLiteral("path")).toString())
                   .arg(o.value(QStringLiteral("line")).toInt()).arg(o.value(QStringLiteral("anchor")).toString());
    }
    got.sort();
    EXPECT_EQ(got.join(QLatin1Char('\n')).toStdString(), (QStringList{
        QStringLiteral("reader:scripts/b.sh:2"),
        QStringLiteral("reader:scripts/b.sh:3"),
        QStringLiteral("reader:scripts/b.sh:6"),
        QStringLiteral("reader:scripts/ci.sh:1"),
        QStringLiteral("scrape:scripts/b.sh:3:b"),
        QStringLiteral("scrape:scripts/ci.sh:1:^V='(\\d+)'$")}).join(QLatin1Char('\n')).toStdString())
        << QJsonDocument(r).toJson().constData();
}

// ANTS-8010 — more files under test_roots in languages the verb does not read
// than files it reads gives a notice naming their suffixes; fewer gives none.
TEST(SourceScrapes, Ants8010NoticeWhenMostTestFilesAreUnread) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/a.cpp"), "int a;\n");
    writeFile(dir.filePath("tests/one_test.py"), "x = 1\n");
    writeFile(dir.filePath("tests/two_test.rb"), "x = 1\n");
    writeFile(dir.filePath("tests/three_test.rb"), "x = 1\n");
    const QJsonObject r = forPath(dir, "src/a.cpp");
    const QJsonObject scanned = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(scanned.value(QStringLiteral("test_files")).toInt(), 1);
    EXPECT_EQ(scanned.value(QStringLiteral("unread_test_files")).toInt(), 2);
    const QJsonArray notices = r.value(QStringLiteral("notices")).toArray();
    ASSERT_EQ(notices.size(), 1) << QJsonDocument(r).toJson().constData();
    EXPECT_TRUE(notices.first().toString().contains(QStringLiteral(".rb 2"))) << notices.first().toString().toStdString();

    writeFile(dir.filePath("tests/four_test.sh"), "true\n");
    const QJsonObject even = forPath(dir, "src/a.cpp");
    EXPECT_EQ(even.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("unread_test_files")).toInt(), 2);
    EXPECT_FALSE(even.contains(QStringLiteral("notices"))) << QJsonDocument(even).toJson().constData();
}

// ANTS-7834 — the text a test replaces is text it pins, also where the read is
// through a name holding the file and the literal opens the next line.
TEST(SourceScrapes, Ants7834ReplacedTextIsAnAnchor) {
    QTemporaryDir dir;
    writeFile(dir.filePath("tools_src/run.sh"), "ROOT=/x\n");
    writeFile(dir.filePath("tests/test_r.py"),
              "from pathlib import Path\n"                                    // 1
              "SCRIPT = Path(__file__).resolve().parents[1] / 'tools_src' / 'run.sh'\n" // 2
              "def test_copy(tmp_path):\n"                                    // 3
              "    (tmp_path / 'run.sh').write_text(SCRIPT.read_text().replace(\n" // 4
              "        'ROOT=/x', 'ROOT=/y', 1))\n"                           // 5
              "    text = SCRIPT.read_text()\n"                               // 6
              "    text.replace('inline', '')\n");                            // 7
    QStringList got;
    for (const QJsonValue v : forPath(dir, "tools_src/run.sh").value(QStringLiteral("scrapes")).toArray())
        got << QStringLiteral("%1:%2").arg(v.toObject().value(QStringLiteral("line")).toInt())
                   .arg(v.toObject().value(QStringLiteral("anchor")).toString());
    EXPECT_EQ(got, (QStringList{QStringLiteral("5:ROOT=/x"), QStringLiteral("7:inline")}));
}

// ANTS-7837 — a checker under scripts/ is read beside the tests, a literal
// beside a directory name reads its file, and a C++ directory scan over a
// definition copied with file(TO_CMAKE_PATH) reads every file it lists.
TEST(SourceScrapes, Ants7837CheckerScriptsAndDirectoryScans) {
    QTemporaryDir dir;
    writeFile(dir.filePath("CMakeLists.txt"),
              "file(TO_CMAKE_PATH \"${CMAKE_CURRENT_SOURCE_DIR}\" FWD)\n"
              "target_compile_definitions(t PRIVATE GAME_DIR=\"${FWD}\")\n");
    writeFile(dir.filePath("src/view.cpp"), "int v;\n");
    writeFile(dir.filePath("src/art/card.h"), "int c;\n");
    writeFile(dir.filePath("tests/ui.cpp"),
              "TEST(Ui, Scan) {\n"
              "    QDirIterator it(QStringLiteral(GAME_DIR \"/src\"),\n"
              "                    QStringList{QStringLiteral(\"*.cpp\")}, QDir::Files,\n"
              "                    QDirIterator::Subdirectories);\n"
              "    const QString path = it.next();\n"
              "    QFile source(path);\n"
              "    const QString all = QString::fromUtf8(source.readAll());\n"
              "    EXPECT_FALSE(all.contains(QLatin1String(\"singleShot(\")));\n"
              "}\n");
    writeFile(dir.filePath("scripts/art-check.py"),
              "from pathlib import Path\n"
              "SRC = Path(__file__).resolve().parent.parent / \"src\"\n"
              "CARD = \"art/card.h\"\n");

    const QJsonObject view = forPath(dir, "src/view.cpp");
    ASSERT_EQ(readersFrom(view, QStringLiteral("tests/ui.cpp")).size(), 1)
        << QJsonDocument(view).toJson().constData();
    ASSERT_EQ(view.value(QStringLiteral("scrapes")).toArray().size(), 1);
    EXPECT_EQ(view.value(QStringLiteral("scrapes")).toArray().first().toObject()
                  .value(QStringLiteral("anchor")).toString(), QStringLiteral("singleShot("));

    const QJsonObject card = forPath(dir, "src/art/card.h");
    EXPECT_EQ(readersFrom(card, QStringLiteral("scripts/art-check.py")).size(), 1)
        << QJsonDocument(card).toJson().constData();
    EXPECT_TRUE(readersFrom(card, QStringLiteral("tests/ui.cpp")).isEmpty())
        << "the scan's name filter is *.cpp";
    const QJsonObject scanned = card.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(scanned.value(QStringLiteral("test_files")).toInt(), 1);
    EXPECT_EQ(scanned.value(QStringLiteral("script_files")).toInt(), 1);
}

// ANTS-7850, ANTS-6428 — no path sweeps the project, and `offset` pages both
// lists, so every row is reachable under any limit.
TEST(SourceScrapes, Ants7850NoPathSweepsAndOffsetPages) {
    std::unique_ptr<QTemporaryDir> dir(fixture());
    const QJsonObject all = call(*dir, {});
    ASSERT_TRUE(all.value(QStringLiteral("ok")).toBool()) << QJsonDocument(all).toJson().constData();
    EXPECT_EQ(all, call(*dir, {{QStringLiteral("path"), QStringLiteral(".")}}));
    EXPECT_FALSE(all.contains(QStringLiteral("next_offset")));

    for (const char *list : {"scrapes", "readers"}) {
        const QJsonArray want = all.value(QLatin1String(list)).toArray();
        ASSERT_GT(want.size(), 2) << list;
        QJsonArray got;
        QJsonValue at = 0;
        for (int calls = 0; !at.isUndefined() && calls < 50; ++calls) {
            const QJsonObject page = call(*dir, {{QStringLiteral("limit"), 2}, {QStringLiteral("offset"), at}});
            for (const QJsonValue v : page.value(QLatin1String(list)).toArray()) got.append(v);
            EXPECT_EQ(page.value(QStringLiteral("truncated")).toBool(), page.contains(QStringLiteral("next_offset")));
            at = page.value(QStringLiteral("next_offset"));
        }
        EXPECT_EQ(got, want) << list;
    }
}

// ANTS-6777, ANTS-6938, ANTS-7013 — reads through a call's out argument, a
// range-for's list and a path beside __FILE__; and one that cannot be told.
TEST(SourceScrapes, Ants7013CppReadsThroughHelpersLoopsAndFile) {
    QTemporaryDir dir;
    writeFile(dir.filePath("CMakeLists.txt"),
              "target_compile_definitions(t PRIVATE ROOT_DIR=\"${CMAKE_SOURCE_DIR}\")\n");
    for (const char *f : {"src/mesh.c", "src/data.c", "src/trust.cpp", "src/x/dup.c", "src/y/dup.c"})
        writeFile(dir.filePath(QLatin1String(f)), "int x;\n");
    writeFile(dir.filePath("tests/t.cpp"),
              "TEST(G, Out) {\n"                                                          // 1
              "    const std::string mesh = slurp(ROOT_DIR \"/src/mesh.c\");\n"          // 2
              "    std::string b;\n"                                                       // 3
              "    if (get_body(\"mesh.c\", mesh, \"tile_size\", &b))\n"               // 4
              "        EXPECT_NE(call_pos(b, \"AtlasRowsFit\"), npos);\n"                // 5
              "}\n"                                                                        // 6
              "TEST(G, Loop) {\n"                                                          // 7
              "    for (const char *rel : {\"src/mesh.c\", \"src/data.c\"}) {\n"       // 8
              "        const std::string s = slurp(std::string(ROOT_DIR) + \"/\" + rel);\n" // 9
              "        EXPECT_NE(s.find(\"shared\"), npos);\n"                           // 10
              "    }\n"                                                                    // 11
              "}\n"                                                                        // 12
              "TEST(G, Unknown) {\n"                                                       // 13
              "    const std::string s = slurp(std::string(ROOT_DIR) + \"/\" + name);\n" // 14
              "}\n");                                                                      // 15
    writeFile(dir.filePath("tests/here/h.cpp"),
              "TEST(H, File) {\n"
              "    const QString p = QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()\n"
              "        + \"/../../src/trust.cpp\";\n"
              "    const QString s = slurp(p);\n"
              "    EXPECT_TRUE(s.contains(\"::saveToDisk(\"));\n"
              "}\n");
    const auto anchorsOf = [&dir](const char *path) {
        QStringList out;
        for (const QJsonValue v : forPath(dir, path).value(QStringLiteral("scrapes")).toArray())
            out << QStringLiteral("%1 %2").arg(v[QStringLiteral("test")].toString(),
                                               v[QStringLiteral("anchor")].toString());
        return out.join(QLatin1String(", ")).toStdString();
    };
    EXPECT_EQ(anchorsOf("src/mesh.c"), "G.Out tile_size, G.Out AtlasRowsFit, G.Loop shared");
    EXPECT_EQ(anchorsOf("src/data.c"), "G.Loop shared");
    EXPECT_EQ(anchorsOf("src/trust.cpp"), "H.File ::saveToDisk(");

    const QJsonObject scanned = forPath(dir, "src/data.c").value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(scanned.value(QStringLiteral("unresolved_reads")).toInt(), 1)
        << QJsonDocument(scanned).toJson().constData();
    EXPECT_EQ(scanned.value(QStringLiteral("unresolved_read_example")).toString(),
              QStringLiteral("tests/t.cpp:14 ROOT_DIR + name"));
}

// ANTS-6777 — a literal naming two files counts for either of them, and for no
// other path.
TEST(SourceScrapes, Ants6777AmbiguousLiteralIsCounted) {
    QTemporaryDir dir;
    for (const char *f : {"src/x/dup.c", "src/y/dup.c", "src/one.c"})
        writeFile(dir.filePath(QLatin1String(f)), "int x;\n");
    writeFile(dir.filePath("tests/t.cpp"),
              "TEST(D, Dup) { const std::string s = slurp(TREE \"/dup.c\"); }\n");
    const auto count = [&dir](const char *path) {
        return forPath(dir, path).value(QStringLiteral("scanned")).toObject()
            .value(QStringLiteral("unresolved_reads")).toInt(-1);
    };
    EXPECT_EQ(count("src/x/dup.c"), 1);
    EXPECT_EQ(count("src/one.c"), 0);
}

// ANTS-7818, ANTS-7872 — a reader that lists files says so, each reader counts
// the anchors its test has in that file, and Python text passed through a
// helper is still the file's text.
TEST(SourceScrapes, Ants7872ReadersSayWalkAndAnchorsAndPythonHelpersCarryText) {
    QTemporaryDir dir;
    writeFile(dir.filePath("src/app.py"), "x = 1\n");
    writeFile(dir.filePath("tests/test_app.py"),
              "from pathlib import Path\n"
              "ROOT = Path(__file__).resolve().parent.parent\n"
              "def test_body():\n"
              "    src = (ROOT / \"src\" / \"app.py\").read_text()\n"
              "    body = part_of(src, \"load\")\n"
              "    assert \"held\" in body\n"
              "    assert \"inline\" in part_of(src, \"save\")\n"
              "    size = len(other)\n"
              "    assert \"no\" in size\n"
              "def test_walk():\n"
              "    for p in (ROOT / \"src\").rglob(\"*.py\"):\n"
              "        assert p\n");
    const QJsonObject r = forPath(dir, "src/app.py");
    QStringList anchors;
    for (const QJsonValue v : r.value(QStringLiteral("scrapes")).toArray())
        anchors << v[QStringLiteral("anchor")].toString();
    EXPECT_EQ(anchors, (QStringList{QStringLiteral("held"), QStringLiteral("inline")}))
        << QJsonDocument(r).toJson().constData();
    const QList<QJsonObject> readers = readersFrom(r, QStringLiteral("tests/test_app.py"));
    ASSERT_EQ(readers.size(), 2);
    EXPECT_FALSE(readers.at(0).contains(QStringLiteral("walk")));
    EXPECT_EQ(readers.at(0).value(QStringLiteral("scrapes")).toInt(), 2);
    EXPECT_TRUE(readers.at(1).value(QStringLiteral("walk")).toBool());
    EXPECT_EQ(readers.at(1).value(QStringLiteral("scrapes")).toInt(-1), 0);
}

// ANTS-8131 — a path written from the root, where the test runner starts, reads
// its file; one that is not there but names a file elsewhere is counted.
TEST(SourceScrapes, Ants8131PythonReadsFromTheRoot) {
    QTemporaryDir dir;
    for (const char *f : {"src/a.py", "src/b.py", "hooks/c.py"})
        writeFile(dir.filePath(QLatin1String(f)), "x = 1\n");
    writeFile(dir.filePath("tests/test_a.py"),
              "import pathlib\n"
              "from pathlib import Path\n"
              "def test_path():\n"
              "    src = Path(\"src/a.py\").read_text()\n"
              "    assert \"one\" in src\n"
              "def test_open():\n"
              "    assert \"two\" in open('src/a.py', encoding=\"utf-8\").read()\n"
              "def test_held():\n"
              "    p = pathlib.Path(\"src/a.py\")\n"
              "    assert \"three\" in p.read_text()\n"
              "def test_join():\n"
              "    assert \"four\" in (Path(\"src\") / \"a.py\").read_text()\n"
              "def test_with():\n"
              "    with Path(\"src/a.py\").open() as f:\n"
              "        f.read()\n"
              "def test_none(tmp_path):\n"
              "    open(\"src/a.py\", \"w\").write(\"x\")\n"
              "    Path(\"src/a.py\").open(mode=\"a\")\n"
              "    (tmp_path / Path(\"src/a.py\")).read_text()\n"
              "    (tmp_path / pathlib.Path(\"src\") / \"a.py\").read_text()\n"
              "    assert made == Path(\"src/a.py\")\n");
    writeFile(dir.filePath("tests/test_b.py"),
              "def test_elsewhere():\n"
              "    open(\"b.py\").read()\n"
              "    Path(\"../hooks/c.py\").read_text()\n"
              "    open(\"out.txt\").read()\n"
              "    open(\"/b.py\").read()\n");
    const QJsonObject r = forPath(dir, "src/a.py");
    QStringList anchors, tests;
    for (const QJsonValue v : r.value(QStringLiteral("scrapes")).toArray())
        anchors << v[QStringLiteral("anchor")].toString();
    for (const QJsonObject &o : readersFrom(r, QStringLiteral("tests/test_a.py")))
        tests << o.value(QStringLiteral("test")).toString();
    EXPECT_EQ(anchors, (QStringList{QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three"),
                                    QStringLiteral("four")}))
        << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(tests, (QStringList{QStringLiteral("test_path"), QStringLiteral("test_open"),
                                  QStringLiteral("test_held"), QStringLiteral("test_join"),
                                  QStringLiteral("test_with")}));
    const auto scanned = [&dir](const char *path) {
        return forPath(dir, path).value(QStringLiteral("scanned")).toObject();
    };
    EXPECT_EQ(scanned("src/a.py").value(QStringLiteral("unresolved_reads")).toInt(-1), 0);
    EXPECT_EQ(scanned("src/b.py").value(QStringLiteral("unresolved_reads")).toInt(-1), 1);
    EXPECT_EQ(scanned("src/b.py").value(QStringLiteral("unresolved_read_example")).toString(),
              QStringLiteral("tests/test_b.py:2 open(\"b.py\")"));
    EXPECT_EQ(scanned("hooks/c.py").value(QStringLiteral("unresolved_reads")).toInt(-1), 1)
        << "a file outside the source roots";
}

// ANTS-8133 — the name `with open(P) as f` binds reads P's file.
TEST(SourceScrapes, Ants8133PythonWithOpenHoldsTheFile) {
    QTemporaryDir dir;
    for (const char *f : {"src/a.py", "src/b.py"})
        writeFile(dir.filePath(QLatin1String(f)), "x = 1\n");
    writeFile(dir.filePath("tests/test_a.py"),
              "import os\n"
              "from pathlib import Path\n"
              "ROOT = Path(__file__).parent.parent\n"
              "HERE = os.path.dirname(os.path.dirname(__file__))\n"
              "A = ROOT / \"src/a.py\"\n"
              "with open(A) as f:\n"
              "    MODULE = f.read()\n"
              "def test_module():\n"
              "    assert \"module\" in MODULE\n"
              "def test_literal():\n"
              "    with open(\"src/a.py\", encoding=\"utf-8\") as f:\n"
              "        src = f.read()\n"
              "    assert \"literal\" in src\n"
              "def test_inline():\n"
              "    with open(os.path.join(HERE, \"src\", \"a.py\")) as f:\n"
              "        assert \"inline\" in f.read()\n"
              "def test_path_open():\n"
              "    with (ROOT / \"src/a.py\").open() as f:\n"
              "        assert \"path open\" in f.read()\n"
              "def test_held_open():\n"
              "    with A.open(\"r\") as f: src = f.read()\n"
              "    assert \"held open\" in src\n"
              "def test_two():\n"
              "    with open(\"src/b.py\") as g, open(A) as f:\n"
              "        assert \"second\" in f.read()\n"
              "        assert \"first\" in g.read()\n"
              "def test_none(tmp_path):\n"
              "    with open(A) as f:\n"
              "        assert \"the handle\" in f\n"
              "    with open(tmp_path / \"a.py\") as f:\n"
              "        assert \"fixture\" in f.read()\n"
              "    with open(A, \"w+\") as f:\n"
              "        assert \"written\" in f.read()\n"
              "    with gzip.open(A) as f:\n"
              "        assert \"unpacked\" in f.read()\n"
              "def test_after():\n"
              "    f = make()\n"
              "    assert \"rebound\" in f.read()\n"
              "def test_param(f, *A):\n"
              "    assert \"parameter\" in f.read()\n"
              "def test_loop(files):\n"
              "    for i, f in enumerate(files):\n"
              "        assert \"looped\" in f.read()\n"
              "def test_quoted(d):\n"
              "    with open(d / \"smile(.txt\") as f:\n"
              "        assert \"bracket\" in f.read()\n"
              "    with open(\"notes as draft, v2.txt\") as f:\n"
              "        assert \"as\" in f.read()\n");
    const auto anchors = [&dir](const char *path) {
        QStringList out;
        for (const QJsonValue v : forPath(dir, path).value(QStringLiteral("scrapes")).toArray())
            out << v[QStringLiteral("test")].toString() + QLatin1Char(':') + v[QStringLiteral("anchor")].toString();
        return out;
    };
    EXPECT_EQ(anchors("src/a.py"),
              (QStringList{QStringLiteral("test_module:module"), QStringLiteral("test_literal:literal"),
                           QStringLiteral("test_inline:inline"), QStringLiteral("test_path_open:path open"),
                           QStringLiteral("test_held_open:held open"), QStringLiteral("test_two:second")}));
    EXPECT_EQ(anchors("src/b.py"), QStringList{QStringLiteral("test_two:first")});
}

// ANTS-7859 — a gate script at the root, which goes to its own folder and then
// names files bare, on a grep, sed or awk command or in Python it carries.
TEST(SourceScrapes, Ants7859RootGateScriptIsRead) {
    QTemporaryDir dir;
    for (const char *f : {"app", "notes.md", "other"}) writeFile(dir.filePath(QLatin1String(f)), "x\n");
    writeFile(dir.filePath("ci.sh"),
              "grep -q early other\n"                                    // 1
              "cd \"$(dirname \"$0\")\" || exit 1\n"                 // 2
              "v=$(sed -n 's/^version = other//p' app)\n"                // 3
              "grep -qF 'pinned text' app\n"                             // 4
              "python3 - <<'PY'\n"                                       // 5
              "source = pathlib.Path(\"notes.md\").read_text()\n"      // 6
              "PY\n"                                                     // 7
              "echo other\n");                                           // 8
    const auto lines = [&dir](const char *path) {
        QStringList out;
        for (const QJsonObject &o : readersFrom(forPath(dir, path), QStringLiteral("ci.sh")))
            out << QString::number(o.value(QStringLiteral("line")).toInt());
        return out.join(QLatin1Char(' ')).toStdString();
    };
    EXPECT_EQ(lines("notes.md"), "6");
    EXPECT_EQ(lines("other"), "") << "read before the cd, a name in quotes, and one only echoed";
    const QJsonObject app = forPath(dir, "app");
    EXPECT_FALSE(readersFrom(app, QStringLiteral("ci.sh")).isEmpty());
    ASSERT_EQ(app.value(QStringLiteral("scrapes")).toArray().size(), 1)
        << QJsonDocument(app).toJson().constData();
    EXPECT_EQ(app.value(QStringLiteral("scrapes")).toArray().first()[QStringLiteral("anchor")].toString(),
              QStringLiteral("pinned text"));
}
