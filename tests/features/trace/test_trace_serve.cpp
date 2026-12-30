// ANTS-5734 § 3, § 7 — the trace engine against the fixture project. One case
// per ship-1 invariant that trace::serve decides on its own: INV-1 to INV-12,
// INV-14 to INV-16, and ship 2's INV-19 and INV-20. Each case copies tests/features/trace/fixture/
// into a temporary directory outside any repository and serves from there:
// inside this repository the spec's own text would match the fixture names.
// Contract: docs/specs/ANTS-5734-trace-verb.md.

#include "trace/extract.h"
#include "trace/queries.h"
#include "trace/trace.h"
#include "../../_support/peak_memory.h"
#include "../../_support/heapfill.h"
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>

#include <functional>
#include <optional>
#include "../../_support/testfiles.h"

#ifndef TRACE_FIXTURE_DIR
#error "test_trace_serve needs TRACE_FIXTURE_DIR"
#endif

namespace {

// Copies the fixture, dot-directories included, into a fresh temporary
// directory and points XDG_DATA_HOME at an empty one, so a query file in the
// user's own data directory cannot change an answer.
class TraceServe : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(m_project.isValid());
        ASSERT_TRUE(m_data.isValid());
        const QString src = QStringLiteral(TRACE_FIXTURE_DIR);
        QDirIterator it(src, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot,
                        QDirIterator::Subdirectories);
        int copied = 0;
        while (it.hasNext()) {
            const QString from = it.next();
            const QString to = m_project.path() + from.mid(src.size());
            QDir().mkpath(QFileInfo(to).absolutePath());
            ASSERT_TRUE(QFile::copy(from, to)) << to.toStdString();
            ++copied;
        }
        ASSERT_GT(copied, 0) << "fixture not found at " << src.toStdString();
        m_root = QFileInfo(m_project.path()).canonicalFilePath();
        m_env.setEnv("XDG_DATA_HOME", m_data.path().toUtf8());
    }

    QJsonObject call(const QJsonObject &args) const { return trace::serve(args, m_root); }
    QJsonObject traceSymbol(const QString &symbol, const QStringList &include = {}) const {
        QJsonObject args{{QStringLiteral("symbol"), symbol}};
        if (!include.isEmpty())
            args.insert(QStringLiteral("include"), QJsonArray::fromStringList(include));
        return call(args);
    }
    bool write(const QString &rel, const QByteArray &text) const {
        const QString p = m_root + QLatin1Char('/') + rel;
        return ants_test::writeFile(p, text);
    }

    QTemporaryDir m_project;
    QTemporaryDir m_data;
    QString m_root;
    // After m_data, so XDG_DATA_HOME is restored before that directory goes.
    ants_test::XdgGuard m_env;
};

QJsonArray arr(const QJsonObject &o, const char *key) {
    return o.value(QLatin1String(key)).toArray();
}

std::string dump(const QJsonValue &v) {
    return (v.isObject() ? QJsonDocument(v.toObject()) : QJsonDocument(v.toArray()))
        .toJson(QJsonDocument::Compact)
        .toStdString();
}

QJsonArray rowsWhere(const QJsonArray &rows, const std::function<bool(const QJsonObject &)> &keep) {
    QJsonArray out;
    for (const QJsonValue &v : rows)
        if (keep(v.toObject())) out.append(v);
    return out;
}

std::optional<QJsonObject> notCovered(const QJsonObject &reply, const QString &reason) {
    for (const QJsonValue &v : arr(reply, "not_covered"))
        if (v.toObject().value(QStringLiteral("reason")).toString() == reason)
            return v.toObject();
    return std::nullopt;
}

// Every row of a reply, in section order, as one sequence (§ 2.2's paging
// order). `tests` is the one section whose rows sit one level down.
QStringList flatRows(const QJsonObject &reply) {
    static const char *const sections[] = {"definitions", "callers", "references", "tests",
                                           "docs", "spec_invariants", "roadmap_items"};
    QStringList out;
    for (const char *s : sections) {
        QJsonValue v = reply.value(QLatin1String(s));
        if (v.isObject()) v = v.toObject().value(QStringLiteral("files"));
        for (const QJsonValue &r : v.toArray())
            out << QString::fromLatin1(s) + QLatin1Char(' ') +
                       (r.isString() ? r.toString()
                                     : QString::fromUtf8(QJsonDocument(r.toObject())
                                                             .toJson(QJsonDocument::Compact)));
    }
    return out;
}

}  // namespace

// INV-1 — exactly one of symbol and path; a symbol outside § 2.1's shape.
TEST_F(TraceServe, Inv1RefusesNeitherBothAndMalformedSymbol) {
    for (const QJsonObject &args :
         {QJsonObject{},
          QJsonObject{{QStringLiteral("symbol"), QStringLiteral("spanFn")},
                      {QStringLiteral("path"), QStringLiteral("span.cpp")}},
          QJsonObject{{QStringLiteral("symbol"), QStringLiteral("a b")}},
          // ANTS-6455 — an empty or non-string path is no path.
          QJsonObject{{QStringLiteral("path"), QString()}},
          QJsonObject{{QStringLiteral("path"), 7}}}) {
        const QJsonObject r = call(args);
        SCOPED_TRACE(dump(args));
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool(true));
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    }
}

// INV-2 — a definition spans its whole node, not its name.
TEST_F(TraceServe, Inv2DefinitionSpansWholeNode) {
    const QJsonObject r = traceSymbol(QStringLiteral("spanFn"));
    const QJsonArray defs = arr(r, "definitions");
    ASSERT_EQ(defs.size(), 1) << dump(r);
    const QJsonObject d = defs.at(0).toObject();
    EXPECT_EQ(d.value(QStringLiteral("file")).toString(), QStringLiteral("span.cpp"));
    EXPECT_EQ(d.value(QStringLiteral("line")).toInt(), 3);
    EXPECT_EQ(d.value(QStringLiteral("end_line")).toInt(), 9);
}

// ANTS-6208 — a variable at file or namespace scope and an initialised member
// are definitions; a local is not.
TEST_F(TraceServe, Ants6208VariablesAreDefinitions) {
    for (const char *name : {"traceConstant", "traceArray", "traceGlobal", "traceMember"}) {
        const QJsonObject r = traceSymbol(QString::fromLatin1(name));
        const QJsonArray defs = arr(r, "definitions");
        ASSERT_EQ(defs.size(), 1) << name << dump(r);
        EXPECT_EQ(defs.at(0).toObject().value(QStringLiteral("kind")).toString(),
                  QStringLiteral("variable")) << name;
        EXPECT_EQ(defs.at(0).toObject().value(QStringLiteral("file")).toString(),
                  QStringLiteral("variables.cpp")) << name;
    }
    EXPECT_TRUE(arr(traceSymbol(QStringLiteral("traceLocal")), "definitions").isEmpty());
}

// ANTS-7050 — a function is a method only when its nearest enclosing
// definition is a class: a helper defined inside a method is a function.
TEST_F(TraceServe, Ants7050HelperInsideAMethodIsAFunction) {
    ASSERT_TRUE(write(QStringLiteral("nested_method.py"),
                      "class Box:\n"
                      "    def openBox(self):\n"
                      "        def helperInOpen():\n"
                      "            return 1\n"
                      "        return helperInOpen()\n"
                      "\n"
                      "    class Lid:\n"
                      "        def liftLid(self):\n"
                      "            pass\n"));
    const std::pair<const char *, const char *> expected[] = {
        {"openBox", "method"}, {"helperInOpen", "function"}, {"liftLid", "method"}};
    for (const auto &[name, kind] : expected) {
        const QJsonArray defs = arr(traceSymbol(QString::fromLatin1(name)), "definitions");
        ASSERT_EQ(defs.size(), 1) << name << dump(defs);
        EXPECT_EQ(defs.at(0).toObject().value(QStringLiteral("kind")).toString().toStdString(),
                  kind) << name;
    }
}

// ANTS-6342 — a file the grammar could not fully parse is named, and a `name(`
// in it is marked even where it reads as a string: on a real file the misparse
// turned a later call into one (ANTS-6344). In a clean file a string stays one.
TEST_F(TraceServe, Ants6342ParseErrorFileIsNamedAndItsCallsMarked) {
    ASSERT_TRUE(write(QStringLiteral("broken_page.py"),
                      "def broken(:\n"
                      "    pass\n"
                      "\n"
                      "HELD = \"parse_hidden_fn(entry)\"\n"
                      "NOTE = \"parse_hidden_fn alone\"\n"
                      "# parse_hidden_fn(entry) in a comment is no call\n"));
    ASSERT_TRUE(write(QStringLiteral("clean_page.py"),
                      "HELD = \"clean_hidden_fn(entry)\"\n"));
    const auto possibleCalls = [](const QJsonObject &reply) {
        return rowsWhere(arr(reply, "references"), [](const QJsonObject &o) {
            return o.value(QStringLiteral("possible_call")).toBool();
        });
    };
    const QJsonObject r = traceSymbol(QStringLiteral("parse_hidden_fn"));
    const auto row = notCovered(r, QStringLiteral("parse_error"));
    ASSERT_TRUE(row.has_value()) << dump(r);
    EXPECT_EQ(row->value(QStringLiteral("file")).toString(), QStringLiteral("broken_page.py"));
    EXPECT_TRUE(row->value(QStringLiteral("detail")).toString().contains(QStringLiteral("callers")));
    EXPECT_EQ(possibleCalls(r).size(), 1) << dump(r);

    const QJsonObject clean = traceSymbol(QStringLiteral("clean_hidden_fn"));
    EXPECT_FALSE(notCovered(clean, QStringLiteral("parse_error")).has_value()) << dump(clean);
    EXPECT_TRUE(possibleCalls(clean).isEmpty()) << dump(clean);
}

// ANTS-6344 — after a plain string nested in an f-string's field, a later field
// that opens with a line break, at a smaller indent, is not the end of the
// block: the file parses clean and what follows it is still found.
TEST_F(TraceServe, Ants6344FieldLineBreakAfterNestedStringParses) {
    ASSERT_TRUE(write(QStringLiteral("page.py"),
                      "def page():\n"
                      "    return f\"\"\"{say(\"b\")}\n"
                      "<p>{\n"
                      "say(\"d\" if e else \"f\")}</p>\"\"\"\n"
                      "\n"
                      "def after_page():\n"
                      "    pass\n"
                      "\n"
                      "after_page()\n"));
    const QJsonObject r = traceSymbol(QStringLiteral("after_page"));
    EXPECT_FALSE(notCovered(r, QStringLiteral("parse_error")).has_value()) << dump(r);
    EXPECT_EQ(arr(r, "definitions").size(), 1) << dump(r);
    EXPECT_EQ(arr(r, "callers").size(), 1) << dump(r);
}

// ANTS-7846 — Qt's keyword macros are not C++ to the grammar; a file using
// them parses clean, and a call behind `emit` is still a caller.
TEST_F(TraceServe, Ants7846QtKeywordsParseClean) {
    ASSERT_TRUE(write(QStringLiteral("panel.h"),
                      "class Panel : public QObject {\n"
                      "    Q_OBJECT\n"
                      "    Q_PROPERTY(int width READ width)\n"
                      "signals:\n"
                      "    void qtProbe();\n"
                      "private slots:\n"
                      "    void poll();\n"
                      "};\n"));
    ASSERT_TRUE(write(QStringLiteral("panel.cpp"),
                      "void Panel::poll() {\n"
                      "    if (ready)\n"
                      "        emit qtProbe();\n"
                      "}\n"));
    const QJsonObject r = traceSymbol(QStringLiteral("qtProbe"));
    EXPECT_FALSE(notCovered(r, QStringLiteral("parse_error")).has_value()) << dump(r);
    EXPECT_EQ(arr(r, "callers").size(), 1) << dump(r);
}

// ANTS-6209 — a name followed by `(` that did not parse as a call says so.
TEST_F(TraceServe, Ants6209MacroArgumentIsAPossibleCall) {
    const QJsonObject r = traceSymbol(QStringLiteral("macroArgFn"));
    const QJsonArray possible = rowsWhere(arr(r, "references"), [](const QJsonObject &o) {
        return o.value(QStringLiteral("possible_call")).toBool();
    });
    EXPECT_EQ(possible.size(), 1) << dump(r);
    // ANTS-6339 — a direct macro argument is not read as a prototype of it.
    const QJsonObject direct = traceSymbol(QStringLiteral("macroDirectFn"));
    EXPECT_EQ(arr(direct, "definitions").size(), 1) << dump(direct);
    EXPECT_EQ(rowsWhere(arr(direct, "references"), [](const QJsonObject &o) {
        return o.value(QStringLiteral("possible_call")).toBool();
    }).size(), 1) << dump(direct);
    const QJsonObject plain = traceSymbol(QStringLiteral("traceConstant"));
    EXPECT_TRUE(rowsWhere(arr(plain, "references"), [](const QJsonObject &o) {
        return o.value(QStringLiteral("possible_call")).toBool();
    }).isEmpty()) << "a plain use is not a possible call";
}

// ANTS-6204 — a qualifier narrows callers and references as well as definitions.
TEST_F(TraceServe, Ants6204QualifierNarrowsCallers) {
    const auto callLines = [&](const QJsonObject &r, const QString &file) {
        QList<int> out;
        for (const QJsonValue v : arr(r, "callers"))
            if (v.toObject().value(QStringLiteral("file")).toString() == file)
                out << v.toObject().value(QStringLiteral("call_line")).toInt();
        return out;
    };
    const QJsonObject py = traceSymbol(QStringLiteral("qual_module.qual_target"));
    ASSERT_EQ(arr(py, "definitions").size(), 1) << dump(py);
    EXPECT_EQ(callLines(py, QStringLiteral("qual_user.py")), (QList<int>{3, 5})) << dump(py);
    EXPECT_TRUE(callLines(py, QStringLiteral("qual_stranger.py")).isEmpty()) << dump(py);

    const QJsonObject cpp = traceSymbol(QStringLiteral("detail::qualNamed"));
    ASSERT_EQ(arr(cpp, "definitions").size(), 1) << dump(cpp);
    EXPECT_EQ(callLines(cpp, QStringLiteral("qual.cpp")), (QList<int>{5, 7})) << dump(cpp);
    EXPECT_EQ(rowsWhere(arr(cpp, "callers"), [](const QJsonObject &o) {
        return o.value(QStringLiteral("scope_unresolved")).toBool();
    }).size(), 1) << "obj.qualNamed() cannot be resolved, and says so";
    EXPECT_TRUE(rowsWhere(arr(cpp, "references"), [](const QJsonObject &o) {
        return o.value(QStringLiteral("file")).toString() == QLatin1String("qual.js");
    }).isEmpty()) << "another language's name is not this symbol";
    EXPECT_TRUE(callLines(cpp, QStringLiteral("qual.js")).isEmpty());

    const QJsonObject none = traceSymbol(QStringLiteral("nosuch::qualNamed"));
    EXPECT_TRUE(notCovered(none, QStringLiteral("qualifier_unmatched")).has_value()) << dump(none);

    // Without a qualifier nothing changes: every call counts.
    const QJsonObject bare = traceSymbol(QStringLiteral("qualNamed"));
    EXPECT_EQ(callLines(bare, QStringLiteral("qual.cpp")), (QList<int>{5, 6, 7})) << dump(bare);
    EXPECT_FALSE(rowsWhere(arr(bare, "callers"), [](const QJsonObject &o) {
        return o.value(QStringLiteral("scope_unresolved")).toBool();
    }).size() > 0);
}

// INV-3 — a prototype and two overloads: three entries, one a declaration.
TEST_F(TraceServe, Inv3PrototypeAndOverloadsAreSeparateEntries) {
    const QJsonObject r = traceSymbol(QStringLiteral("overloaded"));
    const QJsonArray defs = arr(r, "definitions");
    const auto isDecl = [](const QJsonObject &d) {
        return d.value(QStringLiteral("is_declaration")).toBool();
    };
    const QJsonArray decls = rowsWhere(defs, isDecl);
    const QJsonArray bodies = rowsWhere(defs, [&](const QJsonObject &d) { return !isDecl(d); });
    ASSERT_EQ(decls.size(), 1) << dump(defs);
    EXPECT_EQ(decls.at(0).toObject().value(QStringLiteral("file")).toString(),
              QStringLiteral("overloads.h"));
    ASSERT_EQ(bodies.size(), 2) << dump(defs);
    for (const QJsonValue &b : bodies)
        EXPECT_EQ(b.toObject().value(QStringLiteral("file")).toString(),
                  QStringLiteral("overloads.cpp"));
}

// INV-4 — one row per call site, named by the innermost enclosing definition.
TEST_F(TraceServe, Inv4OneCallerRowPerCallSiteInnermostEnclosing) {
    const QJsonObject r = traceSymbol(QStringLiteral("callee"));
    const QJsonArray callers = arr(r, "callers");
    ASSERT_EQ(callers.size(), 3) << dump(r);
    QStringList names;
    for (const QJsonValue &c : callers)
        names << c.toObject().value(QStringLiteral("caller")).toObject()
                     .value(QStringLiteral("name")).toString();
    EXPECT_EQ(names, (QStringList{QStringLiteral("outer"), QStringLiteral("outer"),
                                  QStringLiteral("inner")}));
}

// INV-5 — each occurrence gets exactly one reference kind.
TEST_F(TraceServe, Inv5EachOccurrenceGetsOneReferenceKind) {
    const QJsonObject r = traceSymbol(QStringLiteral("kindProbe"));
    QMap<QString, int> kinds;
    for (const QJsonValue &v : arr(r, "references"))
        ++kinds[v.toObject().value(QStringLiteral("kind")).toString()];
    const QMap<QString, int> expected{{QStringLiteral("import"), 1},
                                      {QStringLiteral("code"), 1},
                                      {QStringLiteral("comment"), 1},
                                      {QStringLiteral("string_or_config"), 2},
                                      {QStringLiteral("test"), 1},
                                      {QStringLiteral("unparsed"), 1}};
    EXPECT_EQ(kinds, expected) << dump(arr(r, "references"));
}

// INV-6 — a document row carries its nearest heading; a fenced match is not one.
TEST_F(TraceServe, Inv6DocRowCarriesNearestHeading) {
    const QJsonObject r = traceSymbol(QStringLiteral("docProbe"), {QStringLiteral("docs")});
    const QJsonArray docs = arr(r, "docs");
    ASSERT_EQ(docs.size(), 1) << dump(docs);
    const QJsonObject d = docs.at(0).toObject();
    EXPECT_EQ(d.value(QStringLiteral("file")).toString(), QStringLiteral("docs/guide.md"));
    EXPECT_EQ(d.value(QStringLiteral("heading")).toString(), QStringLiteral("Setup"));
    EXPECT_EQ(d.value(QStringLiteral("heading_line")).toInt(), 3);
    EXPECT_EQ(d.value(QStringLiteral("line")).toInt(), 5);
}

// ANTS-6002 — docs[] follows MarkdownScan's fence rule: a ```` fence hides the
// ``` line inside it, and a line opening with a ````span```` opens no fence.
TEST_F(TraceServe, Ants6002DocsUseTheSharedFenceRule) {
    const QJsonArray docs =
        arr(traceSymbol(QStringLiteral("fenceProbe"), {QStringLiteral("docs")}), "docs");
    ASSERT_EQ(docs.size(), 1) << dump(docs);
    const QJsonObject d = docs.at(0).toObject();
    EXPECT_EQ(d.value(QStringLiteral("heading")).toString(), QStringLiteral("Inline span"));
    EXPECT_EQ(d.value(QStringLiteral("line")).toInt(), 25);
}

// INV-7 — a spec invariant and a roadmap bullet naming the symbol, by id.
TEST_F(TraceServe, Inv7SpecInvariantAndRoadmapItemById) {
    const QJsonObject r = traceSymbol(
        QStringLiteral("specProbe"),
        {QStringLiteral("spec_invariants"), QStringLiteral("roadmap_items")});
    const QJsonArray specs = arr(r, "spec_invariants");
    ASSERT_EQ(specs.size(), 1) << dump(r);
    EXPECT_EQ(specs.at(0).toObject().value(QStringLiteral("spec")).toString(),
              QStringLiteral("FIX-0001"));
    EXPECT_EQ(specs.at(0).toObject().value(QStringLiteral("inv")).toString(),
              QStringLiteral("INV-2"));
    const QJsonArray items = arr(r, "roadmap_items");
    ASSERT_EQ(items.size(), 1) << dump(r);
    EXPECT_EQ(items.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("FIX-0002"));
}

// INV-30 (ANTS-7368) — a symbol call with no include returns the code
// sections and names the four it left out; a path call keeps every section.
TEST_F(TraceServe, Inv30DefaultSymbolCallLeavesDocSectionsOut) {
    const QJsonObject r = traceSymbol(QStringLiteral("docProbe"));
    for (const char *key : {"definitions", "callers", "references", "tests"})
        EXPECT_TRUE(r.contains(QLatin1String(key))) << key << " missing: " << dump(r);
    for (const char *key : {"callees", "docs", "spec_invariants", "roadmap_items"})
        EXPECT_FALSE(r.contains(QLatin1String(key))) << key << " sent by default: " << dump(r);
    const QJsonArray left = arr(r, "not_included");
    EXPECT_EQ(left, (QJsonArray{QStringLiteral("callees"), QStringLiteral("docs"),
                                QStringLiteral("spec_invariants"), QStringLiteral("roadmap_items")}))
        << dump(r);

    const QJsonObject p = call({{QStringLiteral("path"), QStringLiteral("docs/guide.md")}});
    EXPECT_TRUE(p.contains(QStringLiteral("docs"))) << dump(p);
    EXPECT_FALSE(p.contains(QStringLiteral("not_included"))) << dump(p);
}

// INV-8 — a capped reply is never trimmed silently; the pages rebuild it.
TEST_F(TraceServe, Inv8PagingRebuildsTheWholeAnswer) {
    const QString sym = QStringLiteral("pagedProbe");
    const QJsonObject whole = call({{QStringLiteral("symbol"), sym},
                                    {QStringLiteral("max_bytes"), 16 * 1024 * 1024}});
    ASSERT_FALSE(whole.value(QStringLiteral("truncated")).toBool(true));
    const QStringList all = flatRows(whole);
    ASSERT_GE(all.size(), 300);

    // A cap that fits about 50 rows beside the envelope.
    qint64 rowBytes = 0;
    for (const QString &row : all) rowBytes += row.toUtf8().size();
    const qint64 envelope =
        QJsonDocument(whole).toJson(QJsonDocument::Compact).size() - rowBytes;
    const int maxBytes = int(envelope + rowBytes * 50 / all.size());

    QStringList joined;
    int offset = 0, pages = 0;
    for (;;) {
        ASSERT_LT(++pages, 100) << "paging does not end";
        QJsonObject args{{QStringLiteral("symbol"), sym},
                         {QStringLiteral("max_bytes"), maxBytes}};
        if (offset) args.insert(QStringLiteral("offset"), offset);
        const QJsonObject page = call(args);
        ASSERT_TRUE(page.value(QStringLiteral("ok")).toBool()) << dump(page);
        EXPECT_LE(QJsonDocument(page).toJson(QJsonDocument::Compact).size(), maxBytes)
            << "page " << pages;
        const QStringList rows = flatRows(page);
        ASSERT_FALSE(rows.isEmpty()) << "page " << pages << " is empty";
        joined << rows;
        const QJsonValue next = page.value(QStringLiteral("next_offset"));
        if (next.isNull()) {
            EXPECT_FALSE(page.value(QStringLiteral("truncated")).toBool(true));
            break;
        }
        EXPECT_TRUE(page.value(QStringLiteral("truncated")).toBool()) << "page " << pages;
        EXPECT_EQ(next.toInt(), offset + int(rows.size()));
        offset = next.toInt();
    }
    EXPECT_GE(pages, 4);
    EXPECT_EQ(joined, all);
}

// INV-9 — a file in a language with no grammar is reported, not dropped.
TEST_F(TraceServe, Inv9NoGrammarLanguageIsReported) {
    const QJsonObject r = traceSymbol(QStringLiteral("kindProbe"));
    const auto ng = notCovered(r, QStringLiteral("no_grammar"));
    ASSERT_TRUE(ng.has_value()) << dump(arr(r, "not_covered"));
    EXPECT_EQ(ng->value(QStringLiteral("lang")).toString(), QStringLiteral("erlang"));
    EXPECT_EQ(ng->value(QStringLiteral("files")).toInt(), 1);
    EXPECT_EQ(rowsWhere(arr(r, "references"), [](const QJsonObject &o) {
                  return o.value(QStringLiteral("file")).toString() == QLatin1String("script.erl") &&
                         o.value(QStringLiteral("kind")).toString() == QLatin1String("unparsed");
              }).size(),
              1);
}

// INV-10 — an empty answer says what it looked at.
TEST_F(TraceServe, Inv10EmptyAnswerSaysWhatItScanned) {
    const QJsonObject r = traceSymbol(QStringLiteral("noSuchSymbol"));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    for (const char *s : {"definitions", "callers", "references", "docs", "spec_invariants",
                          "roadmap_items"})
        EXPECT_TRUE(arr(r, s).isEmpty()) << s;
    EXPECT_TRUE(r.value(QStringLiteral("tests")).toObject()
                    .value(QStringLiteral("files")).toArray().isEmpty());
    const QJsonObject scanned = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_GT(scanned.value(QStringLiteral("files")).toInt(), 0);
    QSet<QString> langs;
    for (const QJsonValue &v : scanned.value(QStringLiteral("languages")).toArray())
        langs.insert(v.toString());
    const QSet<QString> fixtureLangs{
        QStringLiteral("c"),          QStringLiteral("cpp"),  QStringLiteral("python"),
        QStringLiteral("bash"),       QStringLiteral("lua"),  QStringLiteral("glsl"),
        QStringLiteral("javascript"), QStringLiteral("typescript"), QStringLiteral("tsx"),
        QStringLiteral("rust"),       QStringLiteral("go"),   QStringLiteral("java"),
        QStringLiteral("c_sharp"),    QStringLiteral("ruby"), QStringLiteral("qmljs"),
        QStringLiteral("make"),       QStringLiteral("css"),
        QStringLiteral("scala"),      QStringLiteral("zig"),  QStringLiteral("julia"),
        QStringLiteral("objc"),
        QStringLiteral("kotlin"),     QStringLiteral("cmake"), QStringLiteral("haskell"),
        QStringLiteral("r"),          QStringLiteral("nix"),
        QStringLiteral("php"),        QStringLiteral("ocaml"),
        QStringLiteral("ocaml_interface"), QStringLiteral("elixir"), QStringLiteral("dart"),
        QStringLiteral("swift"),      QStringLiteral("perl"), QStringLiteral("sql"),
        QStringLiteral("asm")};
    EXPECT_EQ(langs, fixtureLangs) << dump(scanned);
}

// INV-11 — path mode finds tests, documents and config naming a file; a
// path outside the root refuses; a non-unique basename is not searched.
TEST_F(TraceServe, Inv11PathModeFindsTestsAndDocs) {
    const QJsonObject args{{QStringLiteral("path"), QStringLiteral("units/probe.service")}};
    const QJsonObject r = call(args);
    // Non-fatal, so the refusal and basename checks below still report.
    EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    const QJsonArray tests = r.value(QStringLiteral("tests")).toObject()
                                 .value(QStringLiteral("files")).toArray();
    EXPECT_EQ(tests.size(), 1) << dump(r);
    EXPECT_EQ(tests.at(0).toString(), QStringLiteral("tests/test_units.py"));
    const QJsonArray docs = arr(r, "docs");
    EXPECT_EQ(docs.size(), 1) << dump(docs);
    EXPECT_EQ(docs.at(0).toObject().value(QStringLiteral("file")).toString(),
              QStringLiteral("docs/guide.md"));
    const auto inConfig = [](const QJsonObject &o) {
        return o.value(QStringLiteral("file")).toString() == QLatin1String("config.json");
    };
    // config.json names only the basename: found while the basename is unique.
    EXPECT_EQ(rowsWhere(arr(r, "references"), inConfig).size(), 1) << dump(r);
    EXPECT_FALSE(notCovered(r, QStringLiteral("ambiguous_basename")).has_value());

    const QJsonObject out = call({{QStringLiteral("path"), QStringLiteral("../../etc/passwd")}});
    EXPECT_FALSE(out.value(QStringLiteral("ok")).toBool(true));
    EXPECT_EQ(out.value(QStringLiteral("code")).toString(), QStringLiteral("bad_path")) << dump(out);

    ASSERT_TRUE(write(QStringLiteral("other/probe.service"), "[Unit]\n"));
    const QJsonObject amb = call(args);
    ASSERT_TRUE(notCovered(amb, QStringLiteral("ambiguous_basename")).has_value())
        << dump(arr(amb, "not_covered"));
    EXPECT_TRUE(rowsWhere(arr(amb, "references"), inConfig).isEmpty()) << dump(amb);
    EXPECT_EQ(amb.value(QStringLiteral("tests")).toObject()
                  .value(QStringLiteral("files")).toArray().size(), 1);
}

// ANTS-7443 (F455) — trace names test files by CodeWalk::isTestPath, as
// find_sources does: a file named *_test.* outside every test root is a test.
TEST_F(TraceServe, Ants7443TestFilesFollowTheSharedRule) {
    ASSERT_TRUE(write(QStringLiteral("units/only.conf"), "x=1\n"));
    ASSERT_TRUE(write(QStringLiteral("lib/only_conf_test.py"), "PATH = 'units/only.conf'\n"));
    const QJsonObject r = call({{QStringLiteral("path"), QStringLiteral("units/only.conf")}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    const QJsonArray tests = r.value(QStringLiteral("tests")).toObject()
                                 .value(QStringLiteral("files")).toArray();
    EXPECT_TRUE(tests.contains(QStringLiteral("lib/only_conf_test.py"))) << dump(r);
}

// INV-12 — the walk never follows a symlink.
TEST_F(TraceServe, Inv12WalkDoesNotFollowSymlinks) {
    QTemporaryDir outside;
    ASSERT_TRUE(outside.isValid());
    QFile leak(outside.path() + QStringLiteral("/leak.py"));
    ASSERT_TRUE(leak.open(QIODevice::WriteOnly));
    leak.write("kindProbe = 1\n");
    leak.close();
    ASSERT_TRUE(QFile::link(outside.path(), m_root + QStringLiteral("/linked")));

    const QJsonObject r = traceSymbol(QStringLiteral("kindProbe"));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    for (const QJsonValue &v : arr(r, "references"))
        EXPECT_FALSE(v.toObject().value(QStringLiteral("file")).toString()
                         .startsWith(QLatin1String("linked")))
            << dump(v);
}

// INV-14 — an edited query file changes the next answer without a restart.
TEST_F(TraceServe, Inv14EditedQueryFileChangesNextAnswer) {
    const QJsonObject before = traceSymbol(QStringLiteral("queryProbe"));
    ASSERT_EQ(arr(before, "callers").size(), 1) << dump(before);

    // python.scm without its @reference.call patterns.
    const QByteArray builtin = [] {
        QFile f(QStringLiteral(":/trace-queries/python.scm"));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }();
    ASSERT_FALSE(builtin.isEmpty());
    QByteArray edited;
    for (const QByteArray &line : builtin.split('\n'))
        if (!line.contains("@reference.call")) edited += line + '\n';
    ASSERT_NE(edited, builtin + '\n');
    QDir().mkpath(m_data.path() + QStringLiteral("/ants-terminal/trace-queries"));
    QFile user(m_data.path() + QStringLiteral("/ants-terminal/trace-queries/python.scm"));
    ASSERT_TRUE(user.open(QIODevice::WriteOnly));
    user.write(edited);
    user.close();

    const QJsonObject after = traceSymbol(QStringLiteral("queryProbe"));
    ASSERT_TRUE(after.value(QStringLiteral("ok")).toBool()) << dump(after);
    EXPECT_TRUE(arr(after, "callers").isEmpty()) << dump(after);
    EXPECT_EQ(arr(after, "definitions").size(), 1);
}

// INV-27 (ANTS-6504) — an edited query file's old compiled query is freed once
// nothing holds it, and lives on while a caller still does.
TEST_F(TraceServe, Ants6504SupersededQueryIsFreedOnceUnheld) {
    const QString dir = m_data.path() + QStringLiteral("/ants-terminal/trace-queries");
    ASSERT_TRUE(QDir().mkpath(dir));
    const QByteArray builtin = trace::builtinQueryText(QStringLiteral("python"));
    ASSERT_FALSE(builtin.isEmpty());
    const auto writeQuery = [&](const QByteArray &suffix) {
        QFile user(dir + QStringLiteral("/python.scm"));
        return user.open(QIODevice::WriteOnly) && user.write(builtin + suffix) > 0;
    };

    ASSERT_TRUE(writeQuery(";; first\n"));
    trace::Query first = trace::queryFor(QStringLiteral("python"));
    ASSERT_TRUE(first.query) << first.error.toStdString();
    const std::weak_ptr<const TSQuery> old = first.query;

    ASSERT_TRUE(writeQuery(";; second, a different size\n"));
    const trace::Query second = trace::queryFor(QStringLiteral("python"));
    ASSERT_TRUE(second.query) << second.error.toStdString();
    ASSERT_NE(second.query, first.query) << "the edited text was not recompiled";
    EXPECT_FALSE(old.expired()) << "a query was freed while a caller still held it";

    first = {};
    EXPECT_TRUE(old.expired()) << "the superseded query outlived its last holder";
}

// INV-36 (ANTS-5792) — a user's query with a predicate trace cannot apply is
// refused by name, not run without it.
TEST_F(TraceServe, Inv36UnknownPredicateStopsTheQuery) {
    const QString dir = m_data.path() + QStringLiteral("/ants-terminal/trace-queries");
    ASSERT_TRUE(QDir().mkpath(dir));
    QFile user(dir + QStringLiteral("/python.scm"));
    ASSERT_TRUE(user.open(QIODevice::WriteOnly));
    user.write(trace::builtinQueryText(QStringLiteral("python"))
               + "((function_definition name: (identifier) @name) @definition.function (#match? @name \"^x\"))\n");
    user.close();
    const trace::Query q = trace::queryFor(QStringLiteral("python"));
    EXPECT_EQ(q.query, nullptr);
    EXPECT_TRUE(q.error.contains(QLatin1String("#match?"))) << q.error.toStdString();
    EXPECT_TRUE(q.error.contains(user.fileName())) << q.error.toStdString();
}

// INV-15 — a file whose parse has errors still yields its definitions.
TEST_F(TraceServe, Inv15ParseErrorsStillYieldDefinitions) {
    const QJsonObject r = traceSymbol(QStringLiteral("afterError"));
    const QJsonArray defs = arr(r, "definitions");
    ASSERT_EQ(defs.size(), 1) << dump(r);
    EXPECT_EQ(defs.at(0).toObject().value(QStringLiteral("file")).toString(),
              QStringLiteral("broken.cpp"));
    EXPECT_GE(r.value(QStringLiteral("scanned")).toObject()
                  .value(QStringLiteral("files_with_parse_errors")).toInt(), 1)
        << dump(r.value(QStringLiteral("scanned")));
}

// INV-16 — a file over 2 MiB is reported, not parsed.
TEST_F(TraceServe, Inv16OversizeFileReportedNotParsed) {
    QByteArray big = "kindProbe = 1\n";
    const QByteArray filler(79, '#');
    while (big.size() < 3 * 1024 * 1024) big += filler + '\n';
    ASSERT_TRUE(write(QStringLiteral("big.py"), big));

    const QJsonObject r = traceSymbol(QStringLiteral("kindProbe"));
    const auto tl = notCovered(r, QStringLiteral("file_too_large"));
    ASSERT_TRUE(tl.has_value()) << dump(arr(r, "not_covered"));
    EXPECT_EQ(tl->value(QStringLiteral("file")).toString(), QStringLiteral("big.py"));
    EXPECT_TRUE(rowsWhere(arr(r, "references"), [](const QJsonObject &o) {
                    return o.value(QStringLiteral("file")).toString() == QLatin1String("big.py");
                }).isEmpty());
}

// INV-24 — limits rows name only the languages the symbol was found in.
TEST_F(TraceServe, Inv24LimitsOnlyForMatchedLanguages) {
    const QJsonObject r = traceSymbol(QStringLiteral("afterError"));   // broken.cpp only
    QStringList langs;
    for (const QJsonValue &v : arr(r, "not_covered"))
        if (v.toObject().value(QStringLiteral("reason")).toString() == QLatin1String("limits"))
            langs << v.toObject().value(QStringLiteral("lang")).toString();
    EXPECT_EQ(langs, QStringList{QStringLiteral("cpp")}) << dump(arr(r, "not_covered"));
}

// INV-25 — oversized files under one top-level directory fold into one row.
TEST_F(TraceServe, Inv25OversizeFilesFoldPerTopLevelDirectory) {
    QByteArray big = "x = 1\n";
    const QByteArray filler(79, '#');
    while (big.size() < 3 * 1024 * 1024) big += filler + '\n';
    ASSERT_TRUE(write(QStringLiteral("vendor/a/parser.c"), big));
    ASSERT_TRUE(write(QStringLiteral("vendor/b/parser.c"), big));

    const QJsonObject r = traceSymbol(QStringLiteral("kindProbe"));
    const QJsonArray rows = rowsWhere(arr(r, "not_covered"), [](const QJsonObject &o) {
        return o.value(QStringLiteral("reason")).toString() == QLatin1String("file_too_large");
    });
    ASSERT_EQ(rows.size(), 1) << dump(rows);
    const QJsonObject row = rows.at(0).toObject();
    EXPECT_EQ(row.value(QStringLiteral("dir")).toString(), QStringLiteral("vendor")) << dump(rows);
    EXPECT_EQ(row.value(QStringLiteral("files")).toInt(), 2) << dump(rows);
    EXPECT_FALSE(row.contains(QStringLiteral("file"))) << dump(rows);
}

// "caller>called@depth" of each caller row, in the reply's order.
QStringList callerPairs(const QJsonObject &r) {
    QStringList out;
    for (const QJsonValue &v : arr(r, "callers")) {
        const QJsonObject o = v.toObject();
        out << QStringLiteral("%1>%2@%3").arg(
            o.value(QStringLiteral("caller")).toObject().value(QStringLiteral("name")).toString(),
            o.value(QStringLiteral("calls")).toString(QStringLiteral("traced")),
            QString::number(o.value(QStringLiteral("depth")).toInt()));
    }
    return out;
}

// "caller>callee xN@depth=file:line,..." of each callee row, in the reply's order.
QStringList calleePairs(const QJsonObject &r) {
    QStringList out;
    for (const QJsonValue &v : arr(r, "callees")) {
        const QJsonObject o = v.toObject();
        QStringList at;
        for (const QJsonValue &d : o.value(QStringLiteral("definitions")).toArray())
            at << QStringLiteral("%1:%2").arg(d[QStringLiteral("file")].toString()).arg(d[QStringLiteral("line")].toInt());
        out << QStringLiteral("%1>%2 x%3@%4=%5").arg(
            o.value(QStringLiteral("caller")).toObject().value(QStringLiteral("name")).toString(),
            o.value(QStringLiteral("callee")).toString(),
            QString::number(o.value(QStringLiteral("calls")).toInt()),
            QString::number(o.value(QStringLiteral("depth")).toInt()), at.join(QLatin1Char(',')));
    }
    return out;
}

// INV-19 — callers of callers, each name once, so recursion ends.
TEST_F(TraceServe, Inv19CallersOfCallersTerminateOnRecursion) {
    const auto at = [&](int depth) {
        return callerPairs(call({{QStringLiteral("symbol"), QStringLiteral("leaf")},
                                 {QStringLiteral("include"), QJsonArray{QStringLiteral("callers")}},
                                 {QStringLiteral("depth"), depth}}));
    };
    EXPECT_EQ(at(1), (QStringList{"mid>traced@1", "mid>traced@1"}));
    const QStringList two{"leaf>mid@2", "mid>traced@1", "mid>traced@1", "top>mid@2"};
    EXPECT_EQ(at(2), two);
    EXPECT_EQ(at(3), two) << "leaf is the traced definition, so it is not walked again";

    ASSERT_TRUE(write(QStringLiteral("far.py"), "def a1():\n    pass\n\ndef a2():\n    a1()\n\n"
                                                "def a3():\n    a2()\n\ndef a4():\n    a3()\n\n"
                                                "def a5():\n    a4()\n"));
    EXPECT_EQ(callerPairs(call({{QStringLiteral("symbol"), QStringLiteral("a1")},
                                {QStringLiteral("include"), QJsonArray{QStringLiteral("callers")}},
                                {QStringLiteral("depth"), 3}})),
              (QStringList{"a2>traced@1", "a3>a2@2", "a4>a3@3"}));

    ASSERT_TRUE(write(QStringLiteral("self.py"), "def s1():\n    pass\n\ndef s2():\n    s1()\n    s2()\n"));
    EXPECT_EQ(callerPairs(call({{QStringLiteral("symbol"), QStringLiteral("s1")},
                                {QStringLiteral("include"), QJsonArray{QStringLiteral("callers")}},
                                {QStringLiteral("depth"), 3}})),
              (QStringList{"s2>traced@1", "s2>s2@2"}))
        << "a caller that calls itself is walked once";
}

// INV-20 — callees are the calls inside a definition's own range, each with
// where the name is defined.
TEST_F(TraceServe, Inv20CalleesAreTheCallsInsideTheDefinition) {
    const auto at = [&](const char *symbol, int depth) {
        return calleePairs(call({{QStringLiteral("symbol"), QLatin1String(symbol)},
                                 {QStringLiteral("include"), QJsonArray{QStringLiteral("callees")}},
                                 {QStringLiteral("depth"), depth}}));
    };
    EXPECT_EQ(at("mid", 1), (QStringList{"mid>leaf x2@1=chain.py:1", "mid>unknownHelper x1@1="}));
    EXPECT_EQ(at("top", 1), (QStringList{"top>mid x1@1=chain.py:6"}));
    EXPECT_EQ(at("top", 2), (QStringList{"mid>leaf x2@2=chain.py:1", "mid>unknownHelper x1@2=",
                                         "top>mid x1@1=chain.py:6"}));
    EXPECT_EQ(at("top", 3), (QStringList{"leaf>mid x1@3=chain.py:6", "mid>leaf x2@2=chain.py:1",
                                         "mid>unknownHelper x1@2=", "top>mid x1@1=chain.py:6"}))
        << "leaf calls mid, whose calls are already listed";
}

// INV-20 — a call means a definition in its own language, and one with a body,
// where there is one.
TEST_F(TraceServe, Inv20CalleeDefinitionsPreferLanguageAndBody) {
    ASSERT_TRUE(write(QStringLiteral("deep/a.h"), "int shared(int);\nint onlyDeclared(int);\n"));
    ASSERT_TRUE(write(QStringLiteral("deep/a.cpp"), "int shared(int n) {\n    return n;\n}\n"
                                                    "int deepUser() {\n    return shared(1) + onlyDeclared(2) + pyOnly(3);\n}\n"));
    ASSERT_TRUE(write(QStringLiteral("deep/b.py"), "def shared(n):\n    return n\n\ndef pyOnly(n):\n    return n\n"));
    EXPECT_EQ(calleePairs(traceSymbol(QStringLiteral("deepUser"), {QStringLiteral("callees")})),
              (QStringList{"deepUser>shared x1@1=deep/a.cpp:1", "deepUser>onlyDeclared x1@1=deep/a.h:2",
                           "deepUser>pyOnly x1@1=deep/b.py:4"}));

    // Python's `shared` is reached through pyOnly2, one level below C++'s.
    ASSERT_TRUE(write(QStringLiteral("deep/a.cpp"), "int shared(int n) {\n    return n;\n}\n"
                                                    "int deepUser() {\n    return shared(1) + pyOnly2(3);\n}\n"));
    ASSERT_TRUE(write(QStringLiteral("deep/b.py"), "def shared(n):\n    return farHelper(n)\n\n"
                                                   "def pyOnly2(n):\n    return shared(n)\n"));
    EXPECT_EQ(calleePairs(call({{QStringLiteral("symbol"), QStringLiteral("deepUser")},
                                {QStringLiteral("include"), QJsonArray{QStringLiteral("callees")}},
                                {QStringLiteral("depth"), 3}})),
              (QStringList{"deepUser>shared x1@1=deep/a.cpp:1", "deepUser>pyOnly2 x1@1=deep/b.py:4",
                           "shared>farHelper x1@3=", "pyOnly2>shared x1@2=deep/b.py:1"}));
}

// A callee row lists five definitions and says how many there are; two
// definitions on one line are two.
TEST_F(TraceServe, CalleeDefinitionsAreCappedAndCounted) {
    for (int i = 0; i < 6; ++i)
        ASSERT_TRUE(write(QStringLiteral("many%1.py").arg(i), "def manyDefs():\n    pass\n"));
    ASSERT_TRUE(write(QStringLiteral("caps.py"), "def capUser():\n    manyDefs()\n"));
    const QJsonObject r = traceSymbol(QStringLiteral("capUser"), {QStringLiteral("callees")});
    ASSERT_EQ(arr(r, "callees").size(), 1) << dump(r);
    const QJsonObject row = arr(r, "callees").at(0).toObject();
    EXPECT_EQ(row.value(QStringLiteral("definitions")).toArray().size(), 5);
    EXPECT_EQ(row.value(QStringLiteral("definitions_total")).toInt(), 6);

    ASSERT_TRUE(write(QStringLiteral("line.cpp"), "struct A { void run1() { alpha(); } }; struct B { void run1() { beta(); } };\n"
                                                  "void lineUser() {\n    run1();\n}\n"));
    EXPECT_EQ(calleePairs(call({{QStringLiteral("symbol"), QStringLiteral("lineUser")},
                                {QStringLiteral("include"), QJsonArray{QStringLiteral("callees")}},
                                {QStringLiteral("depth"), 2}})),
              (QStringList{"run1>alpha x1@2=", "run1>beta x1@2=", "lineUser>run1 x1@1=line.cpp:1,line.cpp:1"}));
}

// A file read only for the depth walk is counted, never named: it holds no
// reference to the symbol.
TEST_F(TraceServe, DepthParseErrorsFoldToOneRow) {
    for (const char *name : {"bad1.cpp", "bad2.cpp"})
        ASSERT_TRUE(write(QLatin1String(name), "int brokenHelper(int n) {\n    return n + ;\n}\n)))\n"));
    ASSERT_TRUE(write(QStringLiteral("good.cpp"), "int errUser() {\n    return brokenHelper(1);\n}\n"));
    const QJsonObject r = traceSymbol(QStringLiteral("errUser"), {QStringLiteral("callees")});
    const auto row = notCovered(r, QStringLiteral("parse_error"));
    ASSERT_TRUE(row.has_value()) << dump(r);
    EXPECT_FALSE(row->contains(QStringLiteral("file"))) << dump(*row);
    EXPECT_EQ(row->value(QStringLiteral("files")).toInt(), 2);
}

// `lang`, and a qualified symbol's own languages, hold at every depth.
TEST_F(TraceServe, DepthKeepsTheAskedLanguages) {
    ASSERT_TRUE(write(QStringLiteral("fam/store.cpp"), "struct Vault { void openIt(); };\nvoid Vault::openIt() {\n}\n"
                                                       "void runVault(Vault &v) {\n    v.openIt();\n}\n"
                                                       "void outerVault(Vault &v) {\n    runVault(v);\n}\n"));
    ASSERT_TRUE(write(QStringLiteral("fam/other.py"), "def pyVault():\n    runVault(1)\n"));
    const auto callers = [&](const char *symbol, const QString &lang) {
        QJsonObject args{{QStringLiteral("symbol"), QLatin1String(symbol)},
                         {QStringLiteral("include"), QJsonArray{QStringLiteral("callers")}},
                         {QStringLiteral("depth"), 2}};
        if (!lang.isEmpty()) args.insert(QStringLiteral("lang"), lang);
        return callerPairs(call(args));
    };
    const QStringList cppOnly{"runVault>traced@1", "outerVault>runVault@2"};
    EXPECT_EQ(callers("Vault::openIt", {}), cppOnly);
    EXPECT_EQ(callers("openIt", QStringLiteral("cpp")), cppOnly);
    EXPECT_EQ(callers("openIt", {}), cppOnly) << "Python's runVault is another function";
    ASSERT_TRUE(write(QStringLiteral("fam/far.py"), "def pyOpen():\n    openIt()\n\ndef pyOuter():\n    pyOpen()\n"));
    EXPECT_EQ(callers("openIt", {}), (QStringList{"pyOpen>traced@1", "pyOuter>pyOpen@2"}) + cppOnly)
        << "at depth 1 an unqualified symbol keeps every language";
}

// INV-34 — a level is walked only while fewer than 200 rows came before it, and
// the reply says where it stopped.
TEST_F(TraceServe, Inv34DepthStopsAt200Rows) {
    const auto project = [&](int callers) {
        QByteArray py = "def hub():\n    pass\n\ndef outer():\n    user0()\n\n";
        for (int i = 0; i < callers; ++i) py += "def user" + QByteArray::number(i) + "():\n    hub()\n\n";
        return write(QStringLiteral("many.py"), py);
    };
    const auto depthTwo = [&] {
        return call({{QStringLiteral("symbol"), QStringLiteral("hub")},
                     {QStringLiteral("include"), QJsonArray{QStringLiteral("callers")}},
                     {QStringLiteral("depth"), 2}});
    };
    ASSERT_TRUE(project(199));
    QJsonObject r = depthTwo();
    EXPECT_EQ(arr(r, "callers").size(), 200);
    EXPECT_FALSE(notCovered(r, QStringLiteral("depth_stopped")).has_value());
    ASSERT_TRUE(project(200));
    r = depthTwo();
    EXPECT_EQ(arr(r, "callers").size(), 200) << "no depth-2 row";
    const auto stopped = notCovered(r, QStringLiteral("depth_stopped"));
    ASSERT_TRUE(stopped.has_value()) << dump(arr(r, "not_covered"));
    EXPECT_EQ(stopped->value(QStringLiteral("section")).toString(), QStringLiteral("callers"));
    EXPECT_EQ(stopped->value(QStringLiteral("depth")).toInt(), 1);

    // Callees stop on their own, while the callers above them are still walked.
    const auto wide = [&](const QByteArray &helperBody) {
        QByteArray py = "def wide():\n";
        for (int i = 0; i < 200; ++i) py += "    help" + QByteArray::number(i) + "()\n";
        py += "\ndef help0():\n    " + helperBody + "\n\ndef up1():\n    wide()\n\ndef up2():\n    up1()\n";
        return write(QStringLiteral("many.py"), py);
    };
    const auto both = [&] {
        return call({{QStringLiteral("symbol"), QStringLiteral("wide")},
                     {QStringLiteral("include"), QJsonArray{QStringLiteral("callers"), QStringLiteral("callees")}},
                     {QStringLiteral("depth"), 3}});
    };
    ASSERT_TRUE(wide("leaf(1)"));
    r = both();
    EXPECT_EQ(callerPairs(r), (QStringList{"up1>traced@1", "up2>up1@2"}));
    EXPECT_EQ(arr(r, "callees").size(), 200);
    const auto calleesStopped = notCovered(r, QStringLiteral("depth_stopped"));
    ASSERT_TRUE(calleesStopped.has_value()) << dump(arr(r, "not_covered"));
    EXPECT_EQ(calleesStopped->value(QStringLiteral("section")).toString(), QStringLiteral("callees"));
    EXPECT_EQ(calleesStopped->value(QStringLiteral("depth")).toInt(), 1);
    ASSERT_TRUE(wide("pass"));
    EXPECT_FALSE(notCovered(both(), QStringLiteral("depth_stopped")).has_value()) << "nothing deeper was left out";
}

// § 2.9 — a caller whose text never names the traced symbol is still found, its
// parse is counted, and a call at file scope has no caller to walk on from.
TEST_F(TraceServe, DepthReachesFilesThatDoNotNameTheSymbol) {
    ASSERT_TRUE(write(QStringLiteral("far.py"), "mid(1)\n"));
    const QJsonObject r = call({{QStringLiteral("symbol"), QStringLiteral("leaf")},
                                {QStringLiteral("include"), QJsonArray{QStringLiteral("callers")}},
                                {QStringLiteral("depth"), 3}});
    EXPECT_TRUE(callerPairs(r).contains(QStringLiteral(">mid@2"))) << dump(r);
    EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject().value(QStringLiteral("files_parsed")).toInt(), 2);
}

// INV-35 — a qualified symbol keeps callers from a language that shares its family: a
// TSX file calls TypeScript.
TEST_F(TraceServe, Inv35QualifiedTypeScriptKeepsItsTsxCallers) {
    ASSERT_TRUE(write(QStringLiteral("fam/store.ts"), "export class Store {\n  loadAll() {\n    return 1;\n  }\n}\n"));
    ASSERT_TRUE(write(QStringLiteral("fam/view.tsx"), "export function View() {\n  return Store.loadAll();\n}\n"));
    const QJsonObject r = traceSymbol(QStringLiteral("Store.loadAll"), {QStringLiteral("callers")});
    ASSERT_EQ(arr(r, "callers").size(), 1) << dump(r);
}

// ANTS-6628 — a `depth` far outside int's range is refused before any cast
// (casting it is undefined behaviour, which UBSan reports).
TEST_F(TraceServe, DepthOutOfIntRangeRefusesBadArgs) {
    for (const double depth : {1e20, -1e20}) {
        SCOPED_TRACE(depth);
        const QJsonObject r = call({{QStringLiteral("symbol"), QStringLiteral("callee")},
                                    {QStringLiteral("depth"), depth}});
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args")) << dump(r);
        EXPECT_TRUE(r.value(QStringLiteral("error")).toString().contains(QStringLiteral("1, 2 or 3")))
            << dump(r);
    }
}

// § 2.3, ship 3's first batch — each new grammar yields shipThreeProbe's
// definition in its own file, and each language with calls yields a caller
// row there. A name in a CSS string is a string_or_config reference.
TEST_F(TraceServe, Ship3BatchDefinitionsAndCallers) {
    const QJsonObject r = traceSymbol(QStringLiteral("shipThreeProbe"));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    QSet<QString> defFiles, callerFiles;
    for (const QJsonValue &v : arr(r, "definitions"))
        defFiles.insert(v.toObject().value(QStringLiteral("file")).toString());
    for (const QJsonValue &v : arr(r, "callers"))
        callerFiles.insert(v.toObject().value(QStringLiteral("file")).toString());
    EXPECT_EQ(defFiles, (QSet<QString>{QStringLiteral("Probe.cs"), QStringLiteral("probe.rb"),
                                       QStringLiteral("Probe.qml"), QStringLiteral("Makefile"),
                                       QStringLiteral("probe.css")}))
        << dump(arr(r, "definitions"));
    EXPECT_EQ(callerFiles, (QSet<QString>{QStringLiteral("Probe.cs"), QStringLiteral("probe.rb"),
                                          QStringLiteral("Probe.qml"), QStringLiteral("Makefile")}))
        << dump(arr(r, "callers"));
    EXPECT_EQ(rowsWhere(arr(r, "references"), [](const QJsonObject &o) {
                  return o.value(QStringLiteral("file")).toString() == QLatin1String("probe.css") &&
                         o.value(QStringLiteral("kind")).toString() ==
                             QLatin1String("string_or_config");
              }).size(),
              1)
        << dump(arr(r, "references"));
    const QSet<QString> batch{QStringLiteral("c_sharp"), QStringLiteral("ruby"),
                              QStringLiteral("qmljs"), QStringLiteral("make"),
                              QStringLiteral("css")};
    for (const QJsonValue &v : arr(r, "not_covered"))
        EXPECT_FALSE(v.toObject().value(QStringLiteral("reason")).toString() ==
                         QLatin1String("no_grammar") &&
                     batch.contains(v.toObject().value(QStringLiteral("lang")).toString()))
            << dump(v);
}

// § 2.3, ship 3's second batch — the same shape with its own probe name, so
// neither batch's assertions see the other's fixtures.
TEST_F(TraceServe, Ship3SecondBatchDefinitionsAndCallers) {
    const QJsonObject r = traceSymbol(QStringLiteral("shipThreeBatchTwo"));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    QSet<QString> defFiles, callerFiles;
    for (const QJsonValue &v : arr(r, "definitions"))
        defFiles.insert(v.toObject().value(QStringLiteral("file")).toString());
    for (const QJsonValue &v : arr(r, "callers"))
        callerFiles.insert(v.toObject().value(QStringLiteral("file")).toString());
    const QSet<QString> files{QStringLiteral("probe.scala"), QStringLiteral("probe.zig"),
                              QStringLiteral("probe.jl"), QStringLiteral("Probe.m")};
    EXPECT_EQ(defFiles, files) << dump(arr(r, "definitions"));
    EXPECT_EQ(callerFiles, files) << dump(arr(r, "callers"));
    // Julia's `function f()` signature is itself a call_expression; the
    // definition's own name must not come back as a call of it.
    EXPECT_EQ(rowsWhere(arr(r, "callers"), [](const QJsonObject &o) {
                  return o.value(QStringLiteral("file")).toString() == QLatin1String("probe.jl");
              }).size(),
              1)
        << dump(arr(r, "callers"));
    const QSet<QString> batch{QStringLiteral("scala"), QStringLiteral("zig"),
                              QStringLiteral("julia"), QStringLiteral("objc")};
    for (const QJsonValue &v : arr(r, "not_covered"))
        EXPECT_FALSE(v.toObject().value(QStringLiteral("reason")).toString() ==
                         QLatin1String("no_grammar") &&
                     batch.contains(v.toObject().value(QStringLiteral("lang")).toString()))
            << dump(v);
}

// § 2.3, ship 3's third batch — the same shape with its own probe name. The
// Haskell probe's type signature is a declaration, not a second definition.
TEST_F(TraceServe, Ship3ThirdBatchDefinitionsAndCallers) {
    const QJsonObject r = traceSymbol(QStringLiteral("shipThreeBatchThree"));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    QSet<QString> defFiles, callerFiles;
    for (const QJsonValue &v : arr(r, "definitions"))
        defFiles.insert(v.toObject().value(QStringLiteral("file")).toString());
    for (const QJsonValue &v : arr(r, "callers"))
        callerFiles.insert(v.toObject().value(QStringLiteral("file")).toString());
    const QSet<QString> files{QStringLiteral("probe.kt"), QStringLiteral("probe.cmake"),
                              QStringLiteral("probe.hs"), QStringLiteral("probe.r"),
                              QStringLiteral("probe.nix")};
    EXPECT_EQ(defFiles, files) << dump(arr(r, "definitions"));
    EXPECT_EQ(callerFiles, files) << dump(arr(r, "callers"));
    const QSet<QString> batch{QStringLiteral("kotlin"), QStringLiteral("cmake"),
                              QStringLiteral("haskell"), QStringLiteral("r"),
                              QStringLiteral("nix")};
    for (const QJsonValue &v : arr(r, "not_covered"))
        EXPECT_FALSE(v.toObject().value(QStringLiteral("reason")).toString() ==
                         QLatin1String("no_grammar") &&
                     batch.contains(v.toObject().value(QStringLiteral("lang")).toString()))
            << dump(v);
}

// § 2.3, ship 3's fourth batch — the same shape with its own probe name. The
// .mli probe holds a declaration only: an interface file has no calls.
TEST_F(TraceServe, Ship3FourthBatchDefinitionsAndCallers) {
    const QJsonObject r = traceSymbol(QStringLiteral("shipThreeBatchFour"));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    QSet<QString> defFiles, declFiles, callerFiles;
    for (const QJsonValue &v : arr(r, "definitions")) {
        const QJsonObject o = v.toObject();
        (o.value(QStringLiteral("is_declaration")).toBool() ? declFiles : defFiles)
            .insert(o.value(QStringLiteral("file")).toString());
    }
    for (const QJsonValue &v : arr(r, "callers"))
        callerFiles.insert(v.toObject().value(QStringLiteral("file")).toString());
    const QSet<QString> files{QStringLiteral("probe.php"), QStringLiteral("probe.ml")};
    EXPECT_EQ(defFiles, files) << dump(arr(r, "definitions"));
    EXPECT_EQ(declFiles, QSet<QString>{QStringLiteral("probe.mli")})
        << dump(arr(r, "definitions"));
    EXPECT_EQ(callerFiles, files) << dump(arr(r, "callers"));
}

// § 2.3, ship 3's fifth batch — the same shape with its own probe name.
// § 2.1 (ANTS-8145) — a name may end in ? or !, and is then that name only.
TEST_F(TraceServe, NameEndingInAMark) {
    const auto rows = [this](const char *symbol, const char *section, const char *field) {
        QList<int> lines;
        for (const QJsonValue &v : arr(traceSymbol(QLatin1String(symbol)), section))
            lines << v.toObject().value(QLatin1String(field)).toInt();
        return lines;
    };
    EXPECT_EQ(rows("batch_ready?", "definitions", "line"), (QList<int>{9}));
    EXPECT_EQ(rows("batch_ready?", "callers", "call_line"), (QList<int>{14, 15}));
    EXPECT_EQ(rows("batch_ready", "definitions", "line"), (QList<int>{13}));
    for (const char *bad : {"batch?ready", "batch_ready??", "?", "batch?.ready"})
        EXPECT_EQ(traceSymbol(QLatin1String(bad)).value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args")) << bad;
}

TEST_F(TraceServe, Ship3FifthBatchDefinitionsAndCallers) {
    const QJsonObject r = traceSymbol(QStringLiteral("shipThreeBatchFive"));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    QStringList defs, callers;
    for (const QJsonValue &v : arr(r, "definitions")) defs << v.toObject().value(QStringLiteral("file")).toString();
    for (const QJsonValue &v : arr(r, "callers")) {
        const QJsonObject o = v.toObject();
        callers << QStringLiteral("%1 %2").arg(o.value(QStringLiteral("file")).toString(),
                                               o.value(QStringLiteral("caller")).toObject()
                                                   .value(QStringLiteral("name")).toString());
    }
    EXPECT_EQ(defs, (QStringList{"probe.dart", "probe.ex", "probe.pl", "probe.sql", "probe.swift"}));
    EXPECT_EQ(callers, (QStringList{
        "probe.dart measure", "probe.dart batchFiveCaller", "probe.ex batchFiveCaller", "probe.ex batchFiveCaller",
        "probe.pl batchFiveCaller", "probe.pl batchFiveCaller", "probe.pl batchFiveCaller", "probe.pl batchFiveCaller",
        "probe.pl viaParent", "probe.sql batch_five_view", "probe.sql ", "probe.swift measure"}));

    // A name written in one word with its module is found by its last part, in its module.
    for (const char *symbol : {"Probe.Tools.shipThreeBatchFive", "Probe::Tools::shipThreeBatchFive"}) {
        QStringList files;
        for (const QJsonValue &v : arr(traceSymbol(QLatin1String(symbol)), "definitions"))
            files << v.toObject().value(QStringLiteral("file")).toString();
        EXPECT_EQ(files, (QStringList{"probe.ex", "probe.pl"})) << symbol;
    }

    // Perl's SUPER may be the module asked for, so the call is kept and marked.
    bool parentCall = false;
    for (const QJsonValue &v : arr(traceSymbol(QStringLiteral("Probe::Tools::shipThreeBatchFive")), "callers")) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("caller")).toObject().value(QStringLiteral("name")) != QLatin1String("viaParent")) continue;
        parentCall = o.value(QStringLiteral("scope_unresolved")).toBool();
    }
    EXPECT_TRUE(parentCall);
}

// INV-32 (ANTS-6779) — a NASM file's functions, data, constants, macros,
// structures and external names are definitions, each over its own lines.
TEST_F(TraceServe, Inv32AsmDefinitions) {
    struct Want { const char *name, *file, *kind; int line, endLine; bool declaration; };
    const Want wanted[] = {
        {"asmProbe", "probe.asm", "function", 13, 21, false},
        {"asmUser", "probe.asm", "function", 24, 28, false},
        {"asmText", "probe.asm", "variable", 7, 8, false},
        {"asmLen", "probe.asm", "constant", 9, 9, false},
        {"asmOther", "probe.asm", "function", 3, 3, true},
        {"ASM_SAVE", "probe.inc", "macro", 1, 6, false},
        {"ASM_WIDE", "probe.inc", "macro", 7, 8, false},
        {"ASM_STEP", "probe.inc", "constant", 9, 9, false},
        {"AsmBlock", "probe.inc", "type", 11, 13, false},
        {"asmBuffer", "probe.inc", "variable", 15, 15, false}};
    for (const Want &w : wanted) {
        SCOPED_TRACE(w.name);
        const QJsonArray defs = arr(traceSymbol(QString::fromLatin1(w.name)), "definitions");
        EXPECT_EQ(defs.size(), 1) << dump(defs);
        const QJsonObject d = defs.at(0).toObject();
        EXPECT_EQ(d.value(QStringLiteral("file")).toString(), QLatin1String(w.file));
        EXPECT_EQ(d.value(QStringLiteral("kind")).toString(), QLatin1String(w.kind));
        EXPECT_EQ(d.value(QStringLiteral("line")).toInt(), w.line);
        EXPECT_EQ(d.value(QStringLiteral("end_line")).toInt(), w.endLine);
        EXPECT_EQ(d.value(QStringLiteral("is_declaration")).toBool(), w.declaration);
        EXPECT_EQ(d.value(QStringLiteral("lang")).toString(), QStringLiteral("asm"));
    }
}

// INV-33 (ANTS-6779) — a call, a jump and a macro's use are callers, named by
// the label or macro around them. The rest are references by where they sit.
TEST_F(TraceServe, Inv33AsmCallersAndReferences) {
    const auto callers = [this](const char *name) {
        QStringList out;
        for (const QJsonValue &v : arr(traceSymbol(QString::fromLatin1(name)), "callers")) {
            const QJsonObject o = v.toObject();
            out << QStringLiteral("%1@%2").arg(
                o.value(QStringLiteral("caller")).toObject().value(QStringLiteral("name")).toString(),
                QString::number(o.value(QStringLiteral("call_line")).toInt()));
        }
        return out;
    };
    EXPECT_EQ(callers("asmProbe"), (QStringList{QStringLiteral("asmUser@25"),
                                                QStringLiteral("asmUser@27"),
                                                QStringLiteral("asmUser@28")}));
    EXPECT_EQ(callers("asmHelper"), (QStringList{QStringLiteral("asmProbe@17"),
                                                 QStringLiteral("ASM_SAVE@5")}));
    EXPECT_EQ(callers("ASM_SAVE"), QStringList{QStringLiteral("asmProbe@15")});

    const QJsonObject r = traceSymbol(QStringLiteral("asmProbe"));
    QStringList refs;
    for (const QJsonValue &v : arr(r, "references")) {
        const QJsonObject o = v.toObject();
        refs << QStringLiteral("%1@%2").arg(o.value(QStringLiteral("kind")).toString(),
                                            QString::number(o.value(QStringLiteral("line")).toInt()));
    }
    EXPECT_EQ(refs, (QStringList{QStringLiteral("comment@1"), QStringLiteral("code@4"),
                                 QStringLiteral("string_or_config@7"),
                                 QStringLiteral("comment@21"), QStringLiteral("code@26")}));
    for (const QJsonValue &v : arr(r, "not_covered"))
        EXPECT_NE(v.toObject().value(QStringLiteral("reason")).toString(),
                  QStringLiteral("parse_error")) << dump(v);
    const std::optional<QJsonObject> limits = notCovered(r, QStringLiteral("limits"));
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->value(QStringLiteral("lang")).toString(), QStringLiteral("asm"));
}

// INV-22 — in a git checkout a git-ignored file is not walked, and a symlink
// git lists as a plain path is not followed.
TEST_F(TraceServe, Inv22GitWalkSkipsIgnoredFilesAndSymlinks) {
    QTemporaryDir outside;
    ASSERT_TRUE(outside.isValid());
    QFile out(outside.path() + QStringLiteral("/out.py"));
    ASSERT_TRUE(out.open(QIODevice::WriteOnly));
    out.write("def ignoredProbe():\n    pass\n");
    out.close();
    ASSERT_TRUE(QFile::link(outside.path(), m_root + QStringLiteral("/linked")));
    ASSERT_TRUE(write(QStringLiteral("archive/hidden.py"), "def ignoredProbe():\n    pass\n"));
    ASSERT_EQ(QProcess::execute(QStringLiteral("git"),
                                {QStringLiteral("-C"), m_root, QStringLiteral("init"),
                                 QStringLiteral("-q")}),
              0)
        << "INV-22 needs git";

    QJsonObject r = traceSymbol(QStringLiteral("ignoredProbe"));
    QJsonArray defs = arr(r, "definitions");
    ASSERT_EQ(defs.size(), 1) << dump(defs);
    EXPECT_EQ(defs.at(0).toObject().value(QStringLiteral("file")).toString(),
              QStringLiteral("archive/hidden.py"));

    ASSERT_TRUE(write(QStringLiteral(".gitignore"), "archive/\n"));
    r = traceSymbol(QStringLiteral("ignoredProbe"));
    EXPECT_TRUE(arr(r, "definitions").isEmpty()) << dump(arr(r, "definitions"));
}

// INV-23 — a binary file is skipped before the size check, so it is never
// reported as file_too_large.
TEST_F(TraceServe, Inv23BinaryFileNeverReportedTooLarge) {
    QByteArray blob("kindProbe\n");
    blob.append('\0');
    const QByteArray filler(79, '#');
    while (blob.size() < 3 * 1024 * 1024) blob += filler + '\n';
    ASSERT_TRUE(write(QStringLiteral("blob.bin"), blob));

    const QJsonObject r = traceSymbol(QStringLiteral("kindProbe"));
    for (const QJsonValue &v : arr(r, "not_covered"))
        EXPECT_NE(v.toObject().value(QStringLiteral("file")).toString(),
                  QStringLiteral("blob.bin"))
            << dump(v);
}

// INV-26 (ANTS-6503) — a name with a vast number of hits holds only the rows a
// page can show, not every row found. One file names it on 500,000 lines.
TEST_F(TraceServe, Ants6503ManyHitsHoldOnlyAPagesRows) {
    ANTS_TEST_SKIP_UNDER_ASAN();
    QByteArray many;
    many.reserve(1500 * 1024);
    for (int i = 0; i < 500000; ++i) many += "zq\n";
    ASSERT_TRUE(write(QStringLiteral("many.txt"), many));
    // A process's first call compiles the fixture languages' queries, a cost
    // paid once whatever the rows. A name found nowhere pays it here and
    // holds no rows, so it leaves nothing behind for the measured call to reuse.
    traceSymbol(QStringLiteral("warmUpNameFoundNowhere"));

    const int grew = ants_test::peakGrowthMiB([&] {
        const QJsonObject r = traceSymbol(QStringLiteral("zq"));
        const QJsonObject refs = r.value(QStringLiteral("counts")).toObject()
                                     .value(QStringLiteral("references")).toObject();
        return r.value(QStringLiteral("truncated")).toBool()
            && refs.value(QStringLiteral("total")).toInt() == 500000;
    });
    EXPECT_NE(grew, 251) << "the reply must be truncated and count all 500000 references";
    EXPECT_GE(grew, 0) << "fork failed";
    EXPECT_LE(grew, 32) << "peak memory grew " << grew << " MiB for one page of rows";
}

// INV-26 (ANTS-6503) — a page whose byte cap would fit more rows than are held
// ends where the held rows do, and the next page starts at the row after.
// A Python file's rows are `kind:"code"`, short enough that the held rows fit
// under the 4 MiB ceiling with room to spare.
TEST_F(TraceServe, Ants6503PageEndsWhereTheHeldRowsDo) {
    ants_test::stopHeapFill();   // took 41 s of ctest's 60 s on openSUSE
    constexpr int kLines = 70000;   // past the most rows one page holds
    constexpr int kMaxBytes = 4 * 1024 * 1024;
    QByteArray many;
    for (int i = 0; i < kLines; ++i) many += "zq\n";
    ASSERT_TRUE(write(QStringLiteral("many.py"), many));
    const auto page = [&](int offset) {
        QJsonObject args{{QStringLiteral("symbol"), QStringLiteral("zq")},
                         {QStringLiteral("max_bytes"), kMaxBytes}};
        if (offset) args.insert(QStringLiteral("offset"), offset);
        return call(args);
    };

    const QJsonObject first = page(0);
    const QJsonArray rows = arr(first, "references");
    ASSERT_FALSE(rows.isEmpty()) << dump(first);
    ASSERT_LT(rows.size(), kLines) << "the page held every row";
    ASSERT_TRUE(first.value(QStringLiteral("truncated")).toBool()) << "rows were left out silently";
    // The held rows ended the page, not the byte cap: one more row would fit.
    const qint64 rowBytes =
        QJsonDocument(rows.last().toObject()).toJson(QJsonDocument::Compact).size() + 1;
    EXPECT_LT(QJsonDocument(first).toJson(QJsonDocument::Compact).size() + rowBytes, kMaxBytes)
        << "the byte cap, not the held rows, ended the page";
    const int next = first.value(QStringLiteral("next_offset")).toInt(-1);
    ASSERT_EQ(next, int(rows.size()));
    const int lastLine = rows.last().toObject().value(QStringLiteral("line")).toInt();
    EXPECT_EQ(lastLine, next);

    const QJsonArray after = arr(page(next), "references");
    ASSERT_FALSE(after.isEmpty());
    EXPECT_EQ(after.first().toObject().value(QStringLiteral("line")).toInt(), lastLine + 1);
}

// INV-29 (ANTS-6628) — `max_bytes` is clamped to the read family's 4 MiB
// ceiling. 70,000 text rows of about 70 bytes are more than 4 MiB of rows, so
// an unclamped 64 MiB cap sends one page larger than the ceiling.
TEST_F(TraceServe, Ants6628MaxBytesClampsToTheFamilyCeiling) {
    QByteArray many;
    for (int i = 0; i < 70000; ++i) many += "zq\n";
    ASSERT_TRUE(write(QStringLiteral("many.txt"), many));
    const QJsonObject r = call({{QStringLiteral("symbol"), QStringLiteral("zq")},
                                {QStringLiteral("max_bytes"), 64 * 1024 * 1024}});
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << dump(r);
    EXPECT_TRUE(r.value(QStringLiteral("truncated")).toBool());
    EXPECT_LE(QJsonDocument(r).toJson(QJsonDocument::Compact).size(), 4 * 1024 * 1024)
        << "a 64 MiB max_bytes was not clamped to 4 MiB";
}

// INV-26 (ANTS-6503) — the rows held are the first in § 2.2's order, not the
// first found. Outside git the walk lists the folder `aa` before `aa.txt`, so
// it finds `aa/x.txt`'s rows first; in path order `aa.txt` comes first.
TEST_F(TraceServe, Ants6503HeldRowsAreTheFirstInOrder) {
    QByteArray lines;
    for (int i = 0; i < 150; ++i) lines += "zq\n";
    ASSERT_TRUE(write(QStringLiteral("aa/x.txt"), lines));
    ASSERT_TRUE(write(QStringLiteral("aa.txt"), lines));

    // Holds about a hundred rows per section, fewer than the 300 found.
    const QJsonObject r = call({{QStringLiteral("symbol"), QStringLiteral("zq")},
                                {QStringLiteral("max_bytes"), 4000}});
    const QJsonArray rows = arr(r, "references");
    ASSERT_FALSE(rows.isEmpty()) << dump(r);
    const QJsonObject head = rows.first().toObject();
    EXPECT_EQ(head.value(QStringLiteral("file")).toString(), QStringLiteral("aa.txt")) << dump(head);
    EXPECT_EQ(head.value(QStringLiteral("line")).toInt(), 1) << dump(head);
}

// INV-28 (ANTS-6505) — a file is read at most one byte past the size limit,
// so a file that grew after the walk measured it is reported too large, not
// read whole. Structural: no test can grow a file between the walk and the read.
TEST(TraceSource, Ants6505FileReadIsBounded) {
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpFile(TRACE_ENGINE_SOURCE)),
        "std::optional<QByteArray> readText(");
    ASSERT_FALSE(body.empty()) << "readText's body did not scrape";
    EXPECT_EQ(body.find("f.readAll()"), std::string::npos)
        << "readText reads a walked file with no bound";
    EXPECT_NE(body.find("f.read(kMaxFileBytes + 1"), std::string::npos)
        << "readText must read one byte past the limit at most";
}

// ANTS-5798 — a named lambda inside a function is a function definition; one at
// file or namespace scope stays the one variable row it was.
TEST_F(TraceServe, Ants5798LocalNamedLambdaIsADefinition) {
    ASSERT_TRUE(write(QStringLiteral("lambdas.cpp"),
                      "auto fileLambda = [](int x) { return x; };\n"
                      "namespace n { auto spaceLambda = [] { return 1; }; }\n"
                      "int hostFn(int k) {\n"
                      "    int plainLocal = k;\n"
                      "    const auto localLambda = [&](int x) {\n"
                      "        return x + plainLocal;\n"
                      "    };\n"
                      "    return localLambda(1);\n"
                      "}\n"));
    const QJsonObject r = traceSymbol(QStringLiteral("localLambda"));
    const QJsonArray defs = arr(r, "definitions");
    ASSERT_EQ(defs.size(), 1) << dump(r);
    const QJsonObject d = defs.at(0).toObject();
    EXPECT_EQ(d.value(QStringLiteral("kind")).toString(), QStringLiteral("function"));
    EXPECT_EQ(d.value(QStringLiteral("line")).toInt(), 5);
    EXPECT_EQ(d.value(QStringLiteral("end_line")).toInt(), 7);
    const QJsonArray callers = arr(r, "callers");
    ASSERT_EQ(callers.size(), 1) << dump(r);
    EXPECT_EQ(callers.at(0).toObject().value(QStringLiteral("caller")).toObject()
                  .value(QStringLiteral("name")).toString(), QStringLiteral("hostFn"));
    for (const char *name : {"fileLambda", "spaceLambda"}) {
        const QJsonArray one = arr(traceSymbol(QString::fromLatin1(name)), "definitions");
        ASSERT_EQ(one.size(), 1) << name << dump(one);
        EXPECT_EQ(one.at(0).toObject().value(QStringLiteral("kind")).toString(),
                  QStringLiteral("variable")) << name;
    }
    EXPECT_TRUE(arr(traceSymbol(QStringLiteral("plainLocal")), "definitions").isEmpty());
}
