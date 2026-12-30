// ANTS-5734 § 7 — the load test: every vendored language sets on a parser
// once and parses a line. It locks § 4's ABI failure mode ("a grammar's ABI
// is outside 13-15 ... ts_parser_set_language fails at first use"), so a
// grammar refresh that breaks a language fails here, before release.
// Contract: docs/specs/ANTS-5734-trace-verb.md.

#include "trace/extract.h"
#include "trace/languages.h"
#include "trace/predicates.h"
#include "trace/queries.h"

#include <tree_sitter/api.h>

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

TEST(TraceGrammars, EveryShipOneLanguageLoads) {
    // § 2.3's ship-1 table, then ship 3's batches, in order.
    const std::vector<std::string> expected = {
        "c", "cpp", "python", "bash", "lua", "glsl",
        "javascript", "typescript", "tsx", "rust", "go", "java",
        "c_sharp", "ruby", "qmljs", "make", "css",
        "scala", "zig", "julia", "objc",
        "kotlin", "cmake", "haskell", "r", "nix",
        "php", "ocaml", "ocaml_interface",
        "elixir", "dart", "swift", "perl", "sql"};
    std::vector<std::string> ids;
    for (const trace::Language &l : trace::languages()) ids.emplace_back(l.id);
    EXPECT_EQ(expected, ids) << "the vendored set must be § 2.3's ship-1 list and ship-3 batches";

    for (const trace::Language &l : trace::languages()) {
        SCOPED_TRACE(l.id);
        const TSLanguage *lang = l.language();
        ASSERT_NE(lang, nullptr);
        const uint32_t abi = ts_language_abi_version(lang);
        EXPECT_GE(abi, uint32_t(TREE_SITTER_MIN_COMPATIBLE_LANGUAGE_VERSION));
        EXPECT_LE(abi, uint32_t(TREE_SITTER_LANGUAGE_VERSION));

        TSParser *parser = ts_parser_new();
        EXPECT_TRUE(ts_parser_set_language(parser, lang))
            << "ts_parser_set_language refused, ABI " << abi;
        const char *src = "x\n";
        TSTree *tree = ts_parser_parse_string(parser, nullptr, src,
                                              uint32_t(std::strlen(src)));
        EXPECT_NE(tree, nullptr);
        if (tree) {
            EXPECT_GT(ts_node_end_byte(ts_tree_root_node(tree)), 0u);
            ts_tree_delete(tree);
        }
        ts_parser_delete(parser);
        EXPECT_EQ(trace::languageFor(QString::fromLatin1(l.id)), lang);
    }
    EXPECT_EQ(trace::languageFor(QStringLiteral("erlang")), nullptr);
}

TEST(TraceGrammars, PhpShebangIsPhp) {
    EXPECT_EQ(trace::languageForFile(QStringLiteral("tool"), "#!/usr/bin/env php\n<?php\n"),
              QStringLiteral("php"));
}

namespace {

// What a query finds in `text`: each definition as "kind scope::name first-last",
// a declaration with a leading "~", and each call as "receiver>name line".
struct Found { std::string defs, calls, strings, comments; };   // one per line
Found found(const char *lang, const char *text) {
    const QString id = QLatin1String(lang);
    const trace::Query q = trace::queryFor(id);
    EXPECT_NE(q.query, nullptr) << q.error.toStdString();
    const auto rows = trace::extractRows(id, q.query.get(), text, 10000);
    EXPECT_FALSE(rows->hasErrors) << lang;
    QStringList defs, calls;
    for (const trace::DefRow &d : rows->defs)
        defs << QStringLiteral("%1%2 %3 %4-%5").arg(d.isDeclaration ? QStringLiteral("~") : QString(), d.kind,
                                                        (d.scope + QStringList{d.name}).join(QStringLiteral("::")))
                        .arg(d.line).arg(d.endLine);
    for (const trace::CallRow &c : rows->calls)
        calls << QStringLiteral("%1>%2 %3").arg(c.receiver, c.name).arg(c.line);
    const auto texts = [text](const QVector<trace::ByteRange> &ranges) {
        QStringList out;
        for (const trace::ByteRange &r : ranges) out << QString::fromUtf8(text + r.start, qsizetype(r.end - r.start));
        return out.join(u'\n').toStdString();
    };
    return {defs.join(u'\n').toStdString(), calls.join(u'\n').toStdString(), texts(rows->strings), texts(rows->comments)};
}

std::string lines(const QStringList &rows) { return rows.join(u'\n').toStdString(); }

}  // namespace

// § 2.4, ANTS-5792 — in Elixir a definition, a keyword, a type and a call are
// one kind of node; only predicates tell them apart.
TEST(TraceQueries, Elixir) {
    const Found f = found("elixir", R"(defmodule Probe.Tools do
  alias Probe.Other
  @moduledoc "text"
  @limit 3
  @type size(x) :: integer
  @spec go(integer) :: size(integer)
  def go(x) when is_integer(x) do
    if x > @limit, do: Other.save(local(x))
  end
  defp quiet, do: x |> trim()
  defmacro mac(x), do: x
  @callback run(integer) :: :ok
  @impl true
  def head(a, b)
  def field(user), do: user.name
  def zero(x) do
    user.save()
    Other.now
  end
  defdelegate size(x), to: Other
end
defimpl Proto, for: Atom do
  def size(a), do: :erlang.byte_size(a)
end
)");
    EXPECT_EQ(f.defs, lines({"module Probe::Tools 1-21", "constant Probe::Tools::limit 4-4",
        "type Probe::Tools::size 5-5", "function Probe::Tools::go 7-9", "function Probe::Tools::quiet 10-10",
        "macro Probe::Tools::mac 11-11", "~function Probe::Tools::run 12-12", "~function Probe::Tools::head 14-14",
        "function Probe::Tools::field 15-15", "function Probe::Tools::zero 16-19",
        "function Probe::Tools::size 20-20", "function Proto::size 23-23"}));
    EXPECT_EQ(f.calls, lines({">is_integer 7", "Other>save 8", ">local 8", ">trim 10", ">save 17", "Other>now 18",
        ">byte_size 23"}));
}

// § 2.4 — in Dart a body is its signature's sibling: a definition runs to the body's end.
TEST(TraceQueries, Dart) {
    const Found f = found("dart", R"(abstract class Shape {
  Shape(this.x);
  factory Shape.make() => Shape(1);
  final int x;
  static const kMax = 3;
  double area();
  int get wide {
    return go(1);
  }
}
mixin Mix { void m() {} }
extension Ext on int { int twice() => this * 2; }
enum Color { red }
typedef Fn = int Function(int);
void run() {
  Shape.make().area();
  a?.b(1);
  x..c()..d(2);
  void inner() {
    super.close();
  }
}
int counter = 0;
class Edge {
  const Edge.all(this.v);
  const factory Edge.of(int v) = _Edge;
}
void more() {
  const Edge.all(8);
}
)");
    EXPECT_EQ(f.defs, lines({"class Shape 1-10", "method Shape::Shape 2-2", "method Shape::make 3-3",
        "field Shape::x 4-4", "constant Shape::kMax 5-5", "~method Shape::area 6-6", "method Shape::wide 7-9",
        "class Mix 11-11", "method Mix::m 11-11", "type Ext 12-12", "method Ext::twice 12-12", "type Color 13-13",
        "constant Color::red 13-13", "type Fn 14-14", "function run 15-22", "function inner 19-21",
        "variable counter 23-23", "class Edge 24-27", "method Edge::all 25-25", "method Edge::of 26-26",
        "function more 28-30"}));
    EXPECT_EQ(f.calls, lines({">Shape 3", ">go 8", ">make 16", ">area 16", ">b 17", ">c 18", ">d 18", ">close 20",
        ">Edge 29", ">all 29"}));
}

TEST(TraceQueries, Swift) {
    const Found f = found("swift", R"(import Foundation
struct Box {
    let size = 1
    init(x: Int) { setUp() }
    func measure() -> Int { return self.other(size) }
}
extension Net.Box { func more() {} }
enum Kind { case one, two }
protocol Shape { func area() -> Int
  associatedtype Item
  var title: String { get } }
typealias Name = String
let top = 5
func run() {
    items.map { helper($0) }
    send(.failure(error))
    Pair<Int>(value: 1)
}
)");
    EXPECT_EQ(f.defs, lines({"class Box 2-6", "field Box::size 3-3", "method Box::init 4-4",
        "method Box::measure 5-5", "method Box::more 7-7", "class Kind 8-8", "constant Kind::one 8-8",
        "constant Kind::two 8-8", "type Shape 9-11", "~method Shape::area 9-9", "~type Shape::Item 10-10",
        "~field Shape::title 11-11", "type Name 12-12", "variable top 13-13", "function run 14-18"}));
    EXPECT_EQ(f.calls, lines({">setUp 4", ">other 5", ">map 15", ">helper 15", ">send 16", ">failure 16", ">Pair 17"}));
}

// § 2.4 — a Perl package holds until the next one, or the end of its block.
TEST(TraceQueries, Perl) {
    const Found f = found("perl", R"(package Foo {
    sub inside { bare 1, 2; }
}
sub main_one { }
package Bar::Baz;
use constant LIMIT => 3;
use Options size => 3;
sub first { Foo::inside(1); &second(2); }
package Last;
sub Else::where { $self->first(1); Bar::Baz->first(2); $self->$name(3); $self->SUPER::up(1); }
use constant { ONE => 1, TWO => 2 };
__END__
=head2 first(1)

=cut
first(2)
)");
    EXPECT_EQ(f.defs, lines({"module Foo 1-3", "function Foo::inside 2-2", "function main_one 4-4",
        "module Bar::Baz 5-5", "constant Bar::Baz::LIMIT 6-6", "function Bar::Baz::first 8-8", "module Last 9-9",
        "function Last::Else::where 10-10", "constant Last::ONE 11-11", "constant Last::TWO 11-11"}));
    EXPECT_EQ(f.calls, lines({">bare 2", "Foo>inside 8", ">second 8", ">first 10", "Bar::Baz>first 10", ">$name 10",
        "SUPER>up 10"}));
    for (const char *after : {"=head2 first(1)", "first(2)"})
        EXPECT_NE(f.comments.find(after), std::string::npos) << after << " in: " << f.comments;
}

TEST(TraceQueries, Sql) {
    const Found f = found("sql", R"(CREATE TABLE IF NOT EXISTS shop.orders (
    id INTEGER REFERENCES people(id),
    name TEXT DEFAULT 'total(1)'
);
CREATE FUNCTION total(value INTEGER) RETURNS INTEGER AS $$
    SELECT twice(value);
$$ LANGUAGE SQL;
CREATE VIEW big AS SELECT total(id) FROM orders;
CREATE TRIGGER noted AFTER INSERT ON orders FOR EACH ROW EXECUTE FUNCTION note_it();
/* total(id) */
)");
    EXPECT_EQ(f.defs, lines({"type orders 1-4", "field orders::id 2-2", "field orders::name 3-3",
        "function total 5-7", "type big 8-8", "function noted 9-9"}));
    EXPECT_EQ(f.calls, lines({">twice 6", ">total 8", ">note_it 9"}));
    EXPECT_EQ(f.strings, "'total(1)'");
    EXPECT_EQ(f.comments, "/* total(id) */");
}

// § 2.4 — a predicate trace cannot apply stops the query: skipping it would
// match what it was written to rule out.
TEST(TraceQueries, PredicatesAreAppliedOrRefused) {
    const auto unsupported = [](const char *source) {
        uint32_t offset = 0;
        TSQueryError error = TSQueryErrorNone;
        const std::unique_ptr<TSQuery, decltype(&ts_query_delete)> q(
            ts_query_new(trace::languageFor(QStringLiteral("python")), source, uint32_t(std::strlen(source)),
                         &offset, &error), &ts_query_delete);
        EXPECT_NE(q, nullptr) << source;
        return trace::Predicates(q.get()).unsupported().toStdString();
    };
    EXPECT_EQ(unsupported("(identifier) @a"), "");
    EXPECT_EQ(unsupported(R"(((identifier) @a (#eq? @a "x") (#set! kind "y")))"), "");
    EXPECT_EQ(unsupported(R"(((identifier) @a (#not-any-of? @a "x" "y")))"), "");
    EXPECT_EQ(unsupported(R"(((identifier) @a (#match? @a "^x")))"), "#match?");
    EXPECT_EQ(unsupported(R"((call function: (identifier) @a arguments: (_) @b (#eq? @a @b)))"), "#eq?");
}

// § 2.4 — every built-in query file compiles against its vendored grammar,
// and carries the `;; limits:` sentence the not_covered entry reads.
TEST(TraceGrammars, EveryBuiltinQueryCompiles) {
    for (const trace::Language &l : trace::languages()) {
        SCOPED_TRACE(l.id);
        const QString id = QString::fromLatin1(l.id);
        EXPECT_FALSE(trace::builtinQueryText(id).isEmpty()) << "no built-in query";
        const trace::Query q = trace::queryFor(id);
        EXPECT_NE(q.query, nullptr) << q.error.toStdString();
        EXPECT_FALSE(q.limits.isEmpty()) << "no ;; limits: line";
    }
}
