// ANTS-1303 — find_definition / find_caller regex scanner.
// See symbolquery.h header.

#include "symbolquery.h"
#include "digitseparator.h"
#include "pathvalidation.h"
#include "boundedreadline.h"
#include "fileoutline.h"
#include "walkrules.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QVarLengthArray>

namespace SymbolQuery {

namespace {

constexpr int kMaxLineBytes       = 1024;   // per-line regex-skip cap
constexpr int kDefaultMaxFiles    = 5000;
constexpr int kDefDefaultResults  = 50;
constexpr int kCallDefaultResults = 200;
constexpr int kSymbolMaxLen       = 128;

bool isAsciiAlpha(QChar c) {
    const ushort u = c.unicode();
    return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z');
}
bool isAsciiAlnum(QChar c) {
    const ushort u = c.unicode();
    return isAsciiAlpha(c) || (u >= '0' && u <= '9');
}

const char *langStr(Lang l) {
    switch (l) {
        case Lang::Cpp:     return "cpp";
        case Lang::Py:      return "py";
        case Lang::Lua:     return "lua";
        case Lang::Sh:      return "sh";
        case Lang::Generic: return "generic";
        case Lang::Cmake:   return "cmake";     // ANTS-5544
        case Lang::Asm:     return "asm";       // ANTS-6803
        case Lang::Yaml:    return "yaml";
        case Lang::Glsl:    return "glsl";
        case Lang::Auto:    return "";
    }
    return "";
}

// Map a lowercased extension to its language family; Auto == "skip".
Lang langForExt(const QString &ext) {
    if (FileOutline::isCFamilyExt(ext)) return Lang::Cpp;
    if (ext == QLatin1String("py") || ext == QLatin1String("pyi")) return Lang::Py;
    if (ext == QLatin1String("lua")) return Lang::Lua;
    if (FileOutline::isShExt(ext)) return Lang::Sh;
    if (FileOutline::isCmakeExt(ext)) return Lang::Cmake;   // ANTS-5544
    if (FileOutline::isAsmExt(ext)) return Lang::Asm;       // ANTS-6803
    if (FileOutline::isYamlExt(ext)) return Lang::Yaml;
    // ANTS-2150 — FileOutline's lists, so count → outline → symbol query
    // agree. Ruby (`.rb`) reuses Lang::Generic: `def`/`class`/`module` are in
    // the keyword alternation; the Generic def anchor carries an optional
    // `self.` receiver for singleton methods.
    if (FileOutline::isGenericExt(ext)) return Lang::Generic;
    if (FileOutline::isGlslExt(ext)) return Lang::Glsl;     // ANTS-3558
    return Lang::Auto;
}

// ANTS-4369 — the declaration test is "does the line end in `;`", and a
// trailing comment defeated it: two adjacent prototypes in one header were
// classified oppositely on nothing but a `// note`. Cut from the first `//`
// that is NOT inside a string or char literal, drop a trailing `/* … */`,
// then test. It compounds ANTS-4368 when both are live — that bug drops the
// real definition and this one relabels the surviving prototype AS the
// definition, so the envelope holds one result marked `definition` pointing
// at a line with no body, and nothing suggests the answer is incomplete.
//
// Returns the line with comments removed, so both tests below read code
// rather than prose.
QString codeWithoutComments(const QString &line) {
    QString code;
    code.reserve(line.size());
    QChar quote;                       // null when outside a literal
    for (int i = 0; i < line.size(); ++i) {
        const QChar c = line.at(i);
        if (!quote.isNull()) {
            if (c == QLatin1Char('\\')) {          // skip the escaped char
                code.append(c);
                if (i + 1 < line.size()) code.append(line.at(++i));
                continue;
            }
            if (c == quote) quote = QChar();
            code.append(c);
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            quote = c;
            code.append(c);
            continue;
        }
        if (c == QLatin1Char('/') && i + 1 < line.size()) {
            const QChar n = line.at(i + 1);
            if (n == QLatin1Char('/')) break;      // line comment: done
            if (n == QLatin1Char('*')) {
                const int close = line.indexOf(QStringLiteral("*/"), i + 2);
                if (close < 0) break;              // unterminated: rest is comment
                i = close + 1;
                continue;
            }
        }
        code.append(c);
    }
    return code.trimmed();
}

// True when the `[…]` ending `head` is a lambda's capture list rather than an
// array extent. `int m_sizes[3]` opens its bracket against the declarator;
// `auto f = []` cannot.
bool endsWithCaptureList(const QString &head) {
    if (!head.endsWith(QLatin1Char(']'))) return false;
    int depth = 0;
    for (int i = head.size() - 1; i >= 0; --i) {
        const QChar c = head.at(i);
        if (c == QLatin1Char(']')) ++depth;
        else if (c == QLatin1Char('[') && --depth == 0)
            return i == 0 || !(head.at(i - 1).isLetterOrNumber()
                               || head.at(i - 1) == QLatin1Char('_'));
    }
    return false;
}

// ANTS-7248 — `(` minus `)` in a line of code: above zero, a parameter list
// is still open at its end.
int parenDepth(const QString &code) {
    int depth = 0;
    for (const QChar c : code) {
        if (c == QLatin1Char('(')) ++depth;
        else if (c == QLatin1Char(')')) --depth;
    }
    return depth;
}

// A line is a DECLARATION when it ends in `;` and opens no body. ANTS-4358
// found the first half of the brace edge: `static const auto f = [](int n) {
// … };` ends in `;` and is a definition, and so is a one-line `struct Foo {
// int a; };`. ANTS-4821 found the other half — a brace also INITIALISES:
//
//     QTimer *m_timer{nullptr};      declaration
//     int m_scrollOffset = 0;        declaration — the same member, and the
//                                    two spellings used to disagree
//
// What precedes the first brace separates them. A body follows a parameter
// list, a capture list or a class-key; an initialiser follows the declarator
// it abuts.
bool looksLikeDeclaration(const QString &line) {
    const QString code = codeWithoutComments(line);
    // ANTS-4880 — an initialiser continued on the NEXT line ends in `=`, so
    // the trailing-`;` test below never saw it and a function-local variable
    // came back tagged `definition`, indistinguishable from the symbol's real
    // home. The ladder matching a local at all is a deliberate decision (see
    // the anchor comments): it is line-based with no scope tracking, and
    // reporting where a name is declared beats reporting that a visible name
    // does not exist. The single-line form `const T x = y;` was already
    // tagged `declaration` by that test. This is the same rule reaching the
    // shape that wrapped.
    //
    // `operator=` is not caught: a line ending in a bare `=` after a name is
    // an assignment, where an operator declaration ends in `)`, `;` or `{`.
    if (code.endsWith(QLatin1Char('=')) && !code.endsWith(QLatin1String("==")))
        return true;
    if (!code.endsWith(QLatin1Char(';'))) return false;
    const qsizetype brace = code.indexOf(QLatin1Char('{'));
    if (brace < 0) return true;

    const QString head = code.left(brace).trimmed();
    // A parameter list anywhere before the brace: `int f() const { … }`,
    // `auto f = [](int n) { … }`. A `)` cannot precede an initialiser's brace,
    // because that brace is the first one on the line.
    if (head.contains(QLatin1Char(')'))) return false;
    if (endsWithCaptureList(head)) return false;
    static const QStringList kClassKeys{
        QStringLiteral("struct"),  QStringLiteral("class"),
        QStringLiteral("union"),   QStringLiteral("enum"),
        QStringLiteral("typedef"), QStringLiteral("template")};
    return !kClassKeys.contains(head.left(head.indexOf(QLatin1Char(' '))));
}

// Per-call compiled anchors for one language. `def` holds the definition
// patterns (a line is a definition if any matches); `call` is the call anchor.
// `cppKind` selects the trailing-`;` declaration/definition split.
struct Anchors {
    QVector<QRegularExpression> def;
    QRegularExpression call;
    // ANTS-4603 — the two halves of the wrapped-signature anchor. Every
    // pattern in `def` matches ONE line, and a C++ member definition whose
    // return type is long conventionally puts that type on its own line:
    //
    //     std::optional<RemoteControl::RoadmapWriteTarget>
    //     RemoteControl::roadmapWriteTarget(const QString &projectRoot,
    //
    // The second line carries no return-type token, so no `def` pattern can
    // match it, and the symbol resolved to nothing at all — which reads as
    // "no such symbol" rather than "not found", so a caller designs around a
    // function that is there. `wrappedDef` matches the qualified-name line;
    // `wrappedPrev` is what the line ABOVE must look like for it to count.
    // Empty for every language but C++.
    QRegularExpression wrappedDef;
    QRegularExpression wrappedPrev;
    // ANTS-4828 — the name ALONE at column 0, for a signature whose parameter
    // list opens on the next line (`void*` / `getsfx` / `( char* name );`).
    QRegularExpression wrappedName;
    bool hasWrapped = false;
    // ANTS-5535 — an enumerator. `enumerator` is tried on a line that starts
    // inside an enum body (CppScope); `enumInline` on a line that opens the
    // body itself (`enum class E { A, B };`), anchored at the line start so
    // an enum quoted in a string does not count. Empty for every language
    // but C++.
    QRegularExpression enumerator;
    QRegularExpression enumInline;
    bool hasEnum = false;
    bool cppKind = false;
    bool pyKind = false;   // ANTS-5387 — an assignment row may be `local`
    const char *lang = "";
};

// The C++ return type, shared by the function and data-member forms: one or
// more type tokens, each holding a word character (so `: sym(` and
// `out << sym(` stay calls, ANTS-4924), each with an optional template
// argument list (a comma needs it, ANTS-3746; `[^();{]*` ignores `<>` balance
// because the trailing name anchors the end) and a separator (space, `*`,
// `&`); then an optional `Class::` qualifier.
const QLatin1String kReturnType(
    "(?:(?=[:<>~]*\\w)[\\w:<>~]+(?:<[^();{]*>)?[\\s*&]+)+(?:[\\w:]+::)?");

Anchors buildAnchors(Lang lang, const QString &s) {
    Anchors a;
    a.lang = langStr(lang);
    auto add = [&](const QString &pat) {
        QRegularExpression re(pat);
        re.optimize();
        a.def.append(re);
    };
    switch (lang) {
        case Lang::Cpp:
            // The function form, clause by clause:
            //   extern "C"     optional linkage prefix (ANTS-4368).
            //   (?!return…)    the first token is not an expression keyword,
            //                  so `return sym(` is a call (ANTS-2146).
            //   kReturnType    the return type, then an optional `Class::`.
            //   SYMBOL\s*\(    the name and its open paren.
            // Requiring a return-type token keeps a call such as `ns::sym(`
            // from reading as a definition (ANTS-1700). kMaxLineBytes bounds
            // backtracking.
            add(QStringLiteral("^[ \\t]*(?:extern\\s*\"C(?:\\+\\+)?\"\\s+)?(?!(?:return|co_return|co_await|co_yield|throw|else)\\b)") + kReturnType + s + QStringLiteral("\\s*\\("));
            // Out-of-line constructor / destructor definitions carry no
            // return type (`Foo::Foo(` / `Foo::~Foo(`); match them
            // explicitly so a class query still resolves its ctor/dtor.
            // (In-class ctor *declarations* — `Foo(` with no qualifier —
            // are indistinguishable from a call and intentionally left out.)
            add(QStringLiteral("^[ \\t]*") + s + QStringLiteral("::~?") + s + QStringLiteral("\\s*\\("));
            // ANTS-3465 — a type definition (`struct|class|union|enum[ class]
            // Foo`) carries no return type and no `(`, so neither pattern
            // above matched it: a pure type (no same-named ctor) returned
            // definitions_count:0. Match the keyword-led form, allowing an
            // optional `template<…>` / `typedef` prefix and one optional
            // ALL-CAPS export-macro token (`class QT_EXPORT Foo`). scanFile's
            // existing kind logic tags `Foo {` → definition, `Foo;` (forward
            // decl) → declaration, with no schema change.
            add(QStringLiteral("^[ \\t]*(?:template\\s*<[^>]*>\\s*)?(?:typedef\\s+)?(?:struct|class|union|enum(?:\\s+class|\\s+struct)?)\\s+(?:[A-Z_][A-Z0-9_]*\\s+)?") + s + QStringLiteral("\\b"));
            // ANTS-4358 — a lambda assigned to `auto` inside a function body.
            // ANTS-4090 added the brace family's top-level `const NAME =`;
            // C++ spells the same idea with `auto` and nests it, which is how
            // this codebase defines its shared MCP schema helpers
            // (makeEtagMatchProp, makeFieldsProp, makeRawProp, makeDryRunProp)
            // — four symbols `mcp-tools.md` cites by name and the resolver
            // could not find. NOT anchored to column 0: the whole point is
            // that these live at function-body indent.
            add(QStringLiteral("^\\s*(?:static\\s+)?(?:const\\s+)?(?:constexpr\\s+)?auto\\s+") + s + QStringLiteral("\\s*=\\s*\\["));
            // ANTS-3668 — a DATA MEMBER declaration. The three forms above
            // all require either a `(` (function) or a type keyword (class),
            // so every struct field, every `m_`-prefixed member, resolved
            // nowhere. Measured via doc_symbols' corpus calibration as the
            // single largest classified population of unresolved candidates
            // — the one that fires ANTS-3661 § 2.1's "something is missing"
            // gate.
            //
            // Shape: one or more type tokens, then the name, then a
            // terminator of `;`, `=` or `{`. The absence of `(` before that
            // terminator is what separates this from a function declaration
            // and from a call, and it is load-bearing rather than incidental.
            // An optional array extent (`int m_rows[8];`) sits between.
            //
            // kReturnType is the function form's, so a template argument list
            // with a comma (`QMap<QString, QStringList> m_byCategory;`) matches.
            //
            // This DOES also match a local variable, and that is a decision
            // rather than an oversight. The ladder is line-based with no
            // scope tracking, so "inside a class body" is not a question it
            // can ask; a local is a real declaration of that name, and the
            // existing kind logic tags both `declaration` because both end in
            // `;`. Reporting where a name is declared beats reporting that a
            // name the reader is looking at does not exist.
            //
            // The keyword lookahead is the same guard the return-type form
            // carries, widened by the statement keywords that can precede a
            // bare name (`case Foo:` and `using Foo =` are not declarations
            // of Foo in the sense a reader means).
            add(QStringLiteral(
                    "^[ \\t]*(?!(?:return|co_return|co_await|co_yield|throw|else|case|"
                    "default|using|typedef|friend|delete|goto|sizeof|new)\\b)")
                + kReturnType + s
                + QStringLiteral("\\s*(?:\\[[^\\]]*\\])?\\s*[;={]"));
            // ANTS-4346 — a namespace. `find_definition` returned an empty
            // `definitions[]` for one, which reads as "no such symbol" for a
            // thing that is plainly there. Tagged `namespace` by the kind
            // logic below so a caller can tell it from a function.
            add(QStringLiteral("^[ \\t]*namespace\\s+") + s + QStringLiteral("\\b"));
            // ANTS-4603 — the wrapped-return-type pair (see Anchors). Both
            // halves are deliberately narrow, because the qualified-name line
            // on its own is indistinguishable from a statement-position call
            // (`Foo::bar(x);`), which is what kept these patterns single-line.
            //
            // Anchored at COLUMN 0, with no `[ \t]*` slack: an out-of-line
            // definition sits at column 0 and a call inside a function body is
            // always indented. Measured over this tree — 30 wrapped
            // definitions at column 0, 0 indented — so the strict anchor costs
            // nothing here and removes the whole indented-call population.
            a.wrappedDef = QRegularExpression(
                QStringLiteral("^(?:[A-Za-z_]\\w*::)*") + s + QStringLiteral("\\s*\\("));
            // ANTS-4828 — the qualifier is optional: C puts an unqualified
            // name at column 0 under its return type. Measured over this tree
            // and a DOOM checkout, every such pair was a definition or a real
            // prototype. The name-alone form is resolved by scanFile, which
            // needs the NEXT line to see the parameter list open.
            a.wrappedName = QRegularExpression(
                QStringLiteral("^(?:[A-Za-z_]\\w*::)*") + s + QStringLiteral("\\s*$"));
            // And the line above must read as a return type: one token run of
            // type characters, ending in `>`, a word character, `*` or `&`.
            // The lookahead rejects a keyword, which is never a return type,
            // so `return` / `throw` / `else` on their own line cannot license
            // the call below them. A line ending `&&` is excluded in code —
            // it is a wrapped boolean expression, not a reference return.
            a.wrappedPrev = QRegularExpression(QStringLiteral(
                "^(?!(?:return|co_return|co_await|co_yield|throw|else|case|default)\\b)"
                "[A-Za-z_][\\w:<>,~ \\t*&]*[>\\w*&]$"));
            a.wrappedDef.optimize();
            a.wrappedPrev.optimize();
            a.wrappedName.optimize();
            a.hasWrapped = true;
            // ANTS-5535 — the name opens a list item (line start, `{` or `,`
            // before it) and closes one (`,`, `=`, `}` or the line end after
            // it), so a name inside another enumerator's initialiser is not
            // matched. Both run on the line with its comments removed.
            {
                const QString item =
                    QStringLiteral("\\s*") + s + QStringLiteral("\\s*(?:[,=}]|$)");
                a.enumerator = QRegularExpression(QStringLiteral("(?:^|[{,])") + item);
                a.enumInline = QRegularExpression(
                    QStringLiteral("^[ \\t]*(?:typedef\\s+)?enum\\b[^;{()]*\\{(?:[^}]*[,{])?") + item);
                a.enumerator.optimize();
                a.enumInline.optimize();
                a.hasEnum = true;
            }
            a.call = QRegularExpression(QStringLiteral("\\b") + s + QStringLiteral("\\s*\\("));
            a.cppKind = true;
            break;
        case Lang::Py:
            add(QStringLiteral("^\\s*(?:async\\s+)?(?:def|class)\\s+") + s + QStringLiteral("\\b"));
            // ANTS-5387 — an assignment target: `s = …`, `s: T = …` or a bare
            // annotation `s: T`. `(?!=)` keeps `s == x` out; `+=` never
            // matches because the operator follows the name.
            add(QStringLiteral("^\\s*") + s + QStringLiteral("\\s*(?::[^=]+)?(?:=(?!=)|$)"));
            a.pyKind = true;
            a.call = QRegularExpression(QStringLiteral("\\b") + s + QStringLiteral("\\s*\\("));
            break;
        case Lang::Lua:
            add(QStringLiteral("^\\s*(?:local\\s+)?function\\s+(?:[\\w.:]*[.:])?") + s + QStringLiteral("\\s*\\("));
            add(QStringLiteral("^\\s*(?:local\\s+)?") + s + QStringLiteral("\\s*=\\s*function\\b"));
            a.call = QRegularExpression(QStringLiteral("\\b") + s + QStringLiteral("\\s*\\("));
            break;
        case Lang::Sh:
            add(QStringLiteral("^\\s*(?:function\\s+)?") + s + QStringLiteral("\\s*\\(\\s*\\)"));
            add(QStringLiteral("^\\s*function\\s+") + s + QStringLiteral("\\b"));
            a.call = QRegularExpression(QStringLiteral("\\b") + s + QStringLiteral("\\b"));
            break;
        case Lang::Generic:
            // ANTS-2150 — (1)-(3) mirror FileOutline's three brace-family
            // patterns, spliced around the (escaped) query symbol `s`:
            // (1) keyword declaration (`pub fn s`, `class s`, `func (r R) s`,
            //     `def self.s` Ruby singleton — ANTS-2150 optional receiver;
            //     `pub(crate) fn s` — ANTS-5670),
            add(QStringLiteral("^\\s*(?:(?:pub(?:\\([^)]*\\))?|export|default|public|private|protected|internal|static|final|abstract|sealed|async|open|override|suspend|inline|const|unsafe|extern|data)\\s+)*(?:fn|fun|func|function|def|class|struct|enum|trait|impl|interface|type|module|object|protocol|extension|namespace|record)\\b(?:\\s+\\([^)]*\\))?\\s+(?:self\\.)?") + s + QStringLiteral("\\b"));
            // (2) C-style method definition (`private void s(...) {`),
            add(QStringLiteral("^\\s*(?!(?:return|if|for|while|switch|catch|else|throw|new|await|do|in|of)\\b)(?:[A-Za-z_$<>\\[\\].]+[\\s*&]+)+") + s + QStringLiteral("\\s*\\([^;{]*\\)\\s*(?:->\\s*[\\w$<>\\[\\].?]+\\s*|:\\s*[\\w$<>\\[\\].?]+\\s*)?\\{"));
            // (3) JS/TS arrow-function assignment (`const s = (...) =>`).
            add(QStringLiteral("^\\s*(?:export\\s+)?(?:default\\s+)?(?:const|let|var)\\s+") + s + QStringLiteral("\\s*=\\s*(?:async\\s+)?(?:\\([^)]*\\)|[A-Za-z_$][\\w$]*)\\s*=>"));
            // (4) ANTS-5670 — a Rust `const NAME: T` or `static [mut] NAME: T`.
            //     The `:` type Rust requires is the anchor, so a JS
            //     `const x = 1` does not match.
            add(QStringLiteral("^\\s*(?:pub(?:\\([^)]*\\))?\\s+)?(?:const|static)\\s+(?:mut\\s+)?") + s + QStringLiteral("\\s*:"));
            a.call = QRegularExpression(QStringLiteral("\\b") + s + QStringLiteral("\\s*\\("));
            break;
        case Lang::Cmake:
            // ANTS-5544 — the four commands that name what they create first:
            // option(NAME …), set(NAME …), function(NAME …), macro(NAME …).
            // CMake command names ignore case (`SET(`). A use is any whole
            // word: `${NAME}`, `if(NAME)`, a target or property argument.
            add(QStringLiteral("^\\s*(?i:option|set|function|macro)\\s*\\(\\s*") + s + QStringLiteral("\\b"));
            a.call = QRegularExpression(QStringLiteral("\\b") + s + QStringLiteral("\\b"));
            break;
        case Lang::Asm: {
            // ANTS-6803 — FileOutline's three NASM landmarks: `%macro NAME`,
            // `NAME equ`, and a column-0 `NAME:` label. ANTS-6779 — and
            // `%define NAME`, `%assign NAME`, `struc NAME`, and data named
            // with no colon (`NAME db 0`). `.`, `$`, `?` and the
            // rest are name characters, so `foo.loop` is not `foo`.
            const QString edge = QStringLiteral("(?![\\w$#@~?.])");
            add(QStringLiteral("^\\s*%(?i:i?macro)\\s+") + s + edge);
            add(QStringLiteral("^\\s*%(?i:i?x?define|i?assign)\\s+") + s + edge);
            add(QStringLiteral("^\\s*(?i:struc)\\s+") + s + edge);
            add(QStringLiteral("^") + s
                + QStringLiteral("\\s+(?i:d[bwdqtoyz]|res[bwdqtoyz]|incbin|times)\\b"));
            add(QStringLiteral("^") + s + QStringLiteral(":?\\s+(?i:equ)\\b"));
            add(QStringLiteral("^") + s + QStringLiteral(":"));
            a.call = QRegularExpression(QStringLiteral("(?<![\\w$#@~?.])") + s + edge);
            break;
        }
        case Lang::Yaml:
            // ANTS-6803 — a top-level key, as FileOutline lists it. A use is
            // the name as a whole word, `-` included (`build-linux` is not
            // `build`); `needs.build.outputs` is a use.
            add(QStringLiteral("^") + s + QStringLiteral("\\s*:(?:\\s|$)"));
            a.call = QRegularExpression(QStringLiteral("(?<![\\w-])") + s + QStringLiteral("(?![\\w-])"));
            break;
        case Lang::Glsl:
            // ANTS-3558 — a GLSL function definition/prototype is
            // `<qualifiers>* <rettype> <name>(<args>)` at line start. Require
            // one-or-more leading `word ` tokens (the return type, plus any
            // storage/precision qualifiers) BEFORE the name, then `(`. This
            // stops at `(` — it does NOT require `{` on the same line, so the
            // Allman next-line-brace style (`uint pcgHash(uint x)\n{`) common
            // in shader code still resolves (the Generic brace anchor misses
            // it). The negative lookahead rejects a statement-position call
            // (`return foo(`, `else foo(`): a bare/qualified call has no
            // leading return-type token, so it never matches. cppKind splits
            // a trailing-`;` prototype into `declaration`.
            add(QStringLiteral("^[ \\t]*(?!(?:return|else|if|for|while|do|switch|case|discard)\\b)(?:[A-Za-z_]\\w*\\s+)+") + s + QStringLiteral("\\s*\\("));
            a.call = QRegularExpression(QStringLiteral("\\b") + s + QStringLiteral("\\s*\\("));
            a.cppKind = true;
            break;
        case Lang::Auto:
            break;
    }
    a.call.optimize();
    return a;
}

// Mutable accumulators threaded through the recursive walk.
struct ScanState {
    int rootPrefixLen = 0;
    Lang langFilter = Lang::Auto;
    int maxFiles = kDefaultMaxFiles;
    int filesScanned = 0;
    bool walkCapped = false;
    QString stoppedAt;   // ANTS-5478 — root-relative file the cap stopped at

    // Anchors keyed by language ordinal. ANTS-7369 — anchorsFor() builds a
    // language's set the first time a file of it needs one, so a batch
    // needle, and the walk state, pay nothing for a language never matched.
    Anchors anchors[kLangCount];
    bool    anchorsBuilt[kLangCount] = {};
    QString escapedSymbol;   // the symbol as a regex literal

    // Definition buckets (definitions first, then declarations).
    bool collectDefs = false;
    int  defCap = 0;
    QVector<DefMatch> defsDefn;
    QVector<DefMatch> defsDecl;
    int  defsTotal = 0;

    // Caller bucket.
    bool collectCalls = false;
    int  callCap = 0;
    QVector<CallMatch> calls;
    int  callsTotal = 0;

    // ANTS-5357 — first use in code. `recordUse` is set on the batch walk
    // state; `firstUse` is filled on each needle's slot.
    bool recordUse = false;
    std::optional<CallMatch> firstUse;

    // ANTS-1950 — file-stem fallback hint. When a query matches no symbol
    // but exactly equals a source file's base name (e.g. asking for
    // `test_reference_harness`, which is a filename not a symbol), record
    // the first such file so the caller gets a "did you mean the file?"
    // nudge instead of a bare zero result.
    QString symbol;       // the queried symbol, for stem comparison
    QString fileStemHit;  // first rel path whose base name == symbol ("" = none)
    QByteArray symbolBytes;   // ANTS-7369 — `symbol` as UTF-8, for fileHolds()

    // ANTS-3680 — batch mode. When `batch` is non-null this state owns the
    // WALK only (file count, cap, stem hints) and carries no symbol of its
    // own: scanFile fans each line out to the needles that line holds.
    // `bySymbol` keys on views into the caller's stable needle list.
    QVector<ScanState> *batch = nullptr;
    const QHash<QStringView, int> *bySymbol = nullptr;
    const QSet<QByteArray> *needleBytes = nullptr;   // ANTS-7369 — the needles as UTF-8
    const QMultiHash<QString, int> *byStem = nullptr;   // lowercased needle -> slots
};

// ANTS-3680 — the batch gate. Every anchor bounds the symbol on both sides
// (a separator, `::`, `~` or line start before it; `\b`, `(`, `=` or one of
// `;={` after), so a needle embedded in a longer identifier matches nothing.
// Whole-identifier tokens are therefore exactly the `contains` test the
// single-symbol path runs, at a cost independent of the needle count.
void needleSlots(const QHash<QStringView, int> &bySymbol, const QString &line,
                 QVarLengthArray<int, 8> &out) {
    out.clear();
    const QStringView v(line);
    qsizetype i = 0;
    while (i < v.size()) {
        const QChar c = v.at(i);
        if (!isAsciiAlpha(c) && c != QLatin1Char('_')) { ++i; continue; }
        qsizetype j = i + 1;
        while (j < v.size() && (isAsciiAlnum(v.at(j))
                                || v.at(j) == QLatin1Char('_'))) ++j;
        const auto it = bySymbol.constFind(v.mid(i, j - i));
        if (it != bySymbol.constEnd() && !out.contains(*it)) out.append(*it);
        i = j;
    }
}

// ANTS-5313 — where a C++/GLSL line starts: inside a function body, inside a
// parenthesised list, or neither. The ladder matches a local variable or a
// parameter on purpose (reporting where a name is declared beats reporting
// that it does not exist), but with no scope it tagged them `definition` or
// `declaration` — so a document naming a common word (`scope`, `internal`)
// "resolved" to whatever function happened to declare one. Measured at 11 of
// 14 wrong locator answers over 292 documents.
//
// Line-based and approximate by design: strings, character literals and
// comments are skipped so a brace inside one opens nothing; raw strings and
// preprocessor branches that duplicate an opening brace are not modelled. A
// brace opens CODE when it is nested in code, or when the text since the last
// statement boundary reads as a function head, a lambda or a control keyword
// — and never when that text carries a class-key, `namespace` or `enum`,
// because a type body holds members, not locals.
class CppScope {
public:
    bool local() const { return m_codeDepth > 0 || m_paren > 0; }
    // ANTS-5535 — the innermost open brace is an enum's body.
    bool inEnum() const { return !m_enumStack.isEmpty() && m_enumStack.last(); }

    void consume(const QString &line) {
        const qsizetype n = line.size();
        for (qsizetype i = 0; i < n; ++i) {
            const QChar c = line.at(i);
            if (m_inComment) {
                if (c == QLatin1Char('*') && i + 1 < n && line.at(i + 1) == QLatin1Char('/')) {
                    m_inComment = false;
                    ++i;
                }
                continue;
            }
            if (c == QLatin1Char('/') && i + 1 < n) {
                if (line.at(i + 1) == QLatin1Char('/')) break;
                if (line.at(i + 1) == QLatin1Char('*')) { m_inComment = true; ++i; continue; }
            }
            if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                if (c == QLatin1Char('\'') && DigitSeparator::at(line, i)) continue;
                qsizetype j = i + 1;
                while (j < n && line.at(j) != c) j += (line.at(j) == QLatin1Char('\\')) ? 2 : 1;
                i = j;          // past the closing quote, or the end of the line
                m_head += QLatin1Char('x');
                continue;
            }
            switch (c.unicode()) {
            case '(': ++m_paren; break;
            case ')': if (m_paren > 0) --m_paren; break;
            case '{': {
                const bool code = m_codeDepth > 0 || headOpensCode();
                m_stack.push_back(code);
                m_enumStack.push_back(headOpensEnum());
                if (code) ++m_codeDepth;
                m_head.clear();
                continue;
            }
            case '}':
                if (!m_enumStack.isEmpty()) m_enumStack.removeLast();
                if (!m_stack.isEmpty() && m_stack.takeLast()) --m_codeDepth;
                // Back at file scope nothing can still be open: a paren left
                // unbalanced by a macro would otherwise mark the rest of the
                // file local.
                if (m_stack.isEmpty()) m_paren = 0;
                m_head.clear();
                continue;
            case ';':
                if (m_paren == 0) { m_head.clear(); continue; }
                break;
            default: break;
            }
            m_head += c;
        }
        m_head += QLatin1Char(' ');
        if (m_head.size() > 512) m_head = m_head.right(512);
    }

private:
    bool headOpensCode() const {
        static const QRegularExpression typeKey(QStringLiteral(
            "\\b(?:class|struct|union|enum|namespace)\\b"));
        static const QRegularExpression ctlKey(QStringLiteral(
            "(?:^|\\W)(?:else|do|try)$"));
        const QString h = m_head.trimmed();
        if (typeKey.match(h).hasMatch()) return false;
        return h.contains(QLatin1Char(')')) || h.endsWith(QLatin1Char(']'))
            || ctlKey.match(h).hasMatch();
    }

    // `enum E f() {` is a function returning an enum, so a `)` rules it out.
    bool headOpensEnum() const {
        static const QRegularExpression enumKey(QStringLiteral("\\benum\\b"));
        return !m_head.contains(QLatin1Char(')')) && enumKey.match(m_head).hasMatch();
    }

    QVector<bool> m_stack;   // true = the brace opened code
    QVector<bool> m_enumStack;   // parallel to m_stack; true = an enum body
    int m_codeDepth = 0;
    int m_paren = 0;
    bool m_inComment = false;
    QString m_head;          // text since the last statement boundary
};

// ANTS-5357 — a line with its comments and string literals blanked to spaces,
// so a token left in it is one the CODE uses. A name that survives only in a
// comment is how a deleted function lingers, and counting it as a use would
// hide exactly the rot doc_symbols exists to find. `m_closer` carries a block
// comment, a Lua long comment or a Python triple-quoted string across lines.
//
// Line-based and approximate, like CppScope. Shell strings are kept, since a
// shell script names its variables inside them; so are YAML strings, where a
// quoted value names a key (`needs: "build"`). A C-family `'` opens a
// literal only when it closes within five characters, so a Rust lifetime
// (`&'a str`) or a digit separator (`1'000`) does not blank the rest of the
// line. ANTS-7157 — `keepStrings` blanks the comments alone, for find_caller,
// where a name in a string literal still counts.
class CodeOnly {
public:
    explicit CodeOnly(Lang lang, bool keepStrings = false)
        : m_lang(lang), m_keepStrings(keepStrings) {}

    QString strip(const QString &line) {
        QString out = line;
        const qsizetype n = line.size();
        auto blank = [&](qsizetype from, qsizetype to) {
            for (qsizetype k = from; k < qMin(to, n); ++k) out[k] = QLatin1Char(' ');
        };
        const bool cStyle = m_lang == Lang::Cpp || m_lang == Lang::Glsl
                            || m_lang == Lang::Generic;
        qsizetype i = 0;
        while (i < n) {
            if (!m_closer.isEmpty()) {
                const bool keep = m_keepStrings && m_closerIsString;
                const qsizetype end = line.indexOf(m_closer, i);
                if (end < 0) { if (!keep) blank(i, n); return out; }
                if (!keep) blank(i, end + m_closer.size());
                i = end + m_closer.size();
                m_closer.clear();
                m_closerIsString = false;
                continue;
            }
            const QChar c = line.at(i);
            const QStringView rest = QStringView(line).mid(i);
            if (cStyle && rest.startsWith(QLatin1String("//"))) { blank(i, n); return out; }
            if (cStyle && rest.startsWith(QLatin1String("/*"))) {
                m_closer = QStringLiteral("*/");
                blank(i, i + 2);
                i += 2;
                continue;
            }
            if (m_lang == Lang::Cmake && c == QLatin1Char('#')) {
                // ANTS-5544 — `#[[ … ]]` is CMake's block comment.
                if (!rest.mid(1).startsWith(QLatin1String("[["))) { blank(i, n); return out; }
                m_closer = QStringLiteral("]]");
                blank(i, i + 3);
                i += 3;
                continue;
            }
            if (m_lang == Lang::Lua && rest.startsWith(QLatin1String("--"))) {
                if (!rest.mid(2).startsWith(QLatin1String("[["))) { blank(i, n); return out; }
                m_closer = QStringLiteral("]]");
                blank(i, i + 4);
                i += 4;
                continue;
            }
            if (m_lang == Lang::Asm && c == QLatin1Char(';')) { blank(i, n); return out; }   // ANTS-6803
            if ((m_lang == Lang::Py || m_lang == Lang::Sh || m_lang == Lang::Yaml)
                && c == QLatin1Char('#')
                && (m_lang == Lang::Py || i == 0 || line.at(i - 1).isSpace())) {
                blank(i, n);
                return out;
            }
            if (m_lang == Lang::Py && (rest.startsWith(QLatin1String("\"\"\""))
                                       || rest.startsWith(QLatin1String("'''")))) {
                m_closer = rest.left(3).toString();
                m_closerIsString = true;
                if (!m_keepStrings) blank(i, i + 3);
                i += 3;
                continue;
            }
            // CMake quotes only with `"`; an apostrophe is an ordinary character.
            if (m_lang != Lang::Sh && m_lang != Lang::Yaml && (c == QLatin1Char('"')
                                       || (c == QLatin1Char('\'') && m_lang != Lang::Cmake))) {
                qsizetype j = i + 1;
                while (j < n && line.at(j) != c) j += (line.at(j) == QLatin1Char('\\')) ? 2 : 1;
                if (cStyle && c == QLatin1Char('\'') && (j >= n || j - i > 5)) { ++i; continue; }
                if (!m_keepStrings) blank(i, j + 1);
                i = j + 1;
                continue;
            }
            ++i;
        }
        return out;
    }

private:
    Lang m_lang;
    bool m_keepStrings;
    QString m_closer;   // non-empty inside a multi-line comment or string
    bool m_closerIsString = false;   // m_closer closes a string, not a comment
};

// ANTS-5387 — where a Python line starts: inside a `def` body or inside open
// brackets (a continuation line, where `name=` is a keyword argument), or at
// module or class-body level. Indentation closes a def: a code line indented
// no deeper than a def's own line ends it. Comments and strings are blanked
// first (CodeOnly), so a bracket or `def` in one counts for nothing.
// Backslash continuations are not modelled.
class PyScope {
public:
    // Call once per line, in order; returns whether this line starts local.
    bool step(const QString &line) {
        static const QRegularExpression defRe(QStringLiteral("^(?:async\\s+)?def\\b"));
        const QString code = m_code.strip(line);
        const bool continuation = m_depth > 0;
        const QString t = code.trimmed();
        qsizetype indent = 0;
        while (indent < line.size() && line.at(indent).isSpace()) ++indent;
        if (!continuation && !t.isEmpty())
            while (!m_defs.isEmpty() && m_defs.back() >= indent) m_defs.pop_back();
        const bool local = continuation || !m_defs.isEmpty();
        if (!continuation && defRe.match(t).hasMatch()) m_defs.push_back(indent);
        for (const QChar c : code) {
            if (c == QLatin1Char('(') || c == QLatin1Char('[') || c == QLatin1Char('{')) ++m_depth;
            else if ((c == QLatin1Char(')') || c == QLatin1Char(']') || c == QLatin1Char('}'))
                     && m_depth > 0) --m_depth;
        }
        return local;
    }

private:
    CodeOnly m_code{Lang::Py};
    QVector<qsizetype> m_defs;   // indents of the open defs, outermost first
    int m_depth = 0;             // open brackets
};

// ANTS-4358's function-local lambda is a name documents cite
// (makeFieldsProp and its siblings), so it keeps its kind inside a body.
bool isLambdaDef(const QString &trimmed) {
    static const QRegularExpression re(QStringLiteral("\\bauto\\s+\\w+\\s*=\\s*\\["));
    return re.match(trimmed).hasMatch();
}

// ANTS-5387 — a nested def or class keeps its kind; only an assignment
// inside a body becomes `local`.
bool isPyDefOrClass(const QString &trimmed) {
    static const QRegularExpression re(QStringLiteral("^(?:async\\s+)?(?:def|class)\\b"));
    return re.match(trimmed).hasMatch();
}

// Record one definition or declaration row. `trimmed` is the signature as
// reported; its shape decides the C++ kind. `local` — the line starts inside
// a function body or a parameter list (CppScope), so the row is tagged
// `local` and ranks after every definition. `kindText`, when given, decides
// the C++ kind in place of `trimmed` (ANTS-7248).
void recordDef(ScanState &st, const Anchors &an, const QString &rel,
               const QString &trimmed, int lineNo, bool local = false,
               bool enumerator = false, const QString &kindText = QString()) {
    ++st.defsTotal;
    QString kind = QStringLiteral("definition");
    if (enumerator) {
        // ANTS-5535 — an enumerator is defined where it is listed, whatever
        // the line around it ends with.
    } else if (an.cppKind) {
        if (trimmed.startsWith(QLatin1String("namespace"))) {
            // ANTS-4346 — neither a body nor a prototype.
            kind = QStringLiteral("namespace");
        } else if (local && !isLambdaDef(trimmed)) {
            kind = QStringLiteral("local");
        } else if (looksLikeDeclaration(kindText.isEmpty() ? trimmed : kindText)) {
            kind = QStringLiteral("declaration");
        }
    } else if (an.pyKind && local && !isPyDefOrClass(trimmed)) {
        kind = QStringLiteral("local");   // ANTS-5387 — see PyScope
    }
    QVector<DefMatch> &bucket =
        (kind == QStringLiteral("declaration") || kind == QStringLiteral("local"))
            ? st.defsDecl : st.defsDefn;
    if (bucket.size() < st.defCap) {
        DefMatch d;
        d.file = rel;
        d.line = lineNo;
        d.signature = trimmed;
        d.lang = QString::fromLatin1(an.lang);
        d.kind = std::move(kind);
        bucket.append(d);
    }
}

// ANTS-3680 — one line against ONE symbol's anchors, split out of scanFile so
// the batch walk can run the same matcher per needle a line carries. `line` is
// the raw decoded line, `thisLine` its trimmed form (computed once per line,
// not once per needle), `prevLine` the previous trimmed line for the wrapped
// pair.
void matchLine(ScanState &st, const Anchors &an, const QString &rel,
               const QString &line, const QString &thisLine,
               const QString &prevLine, int lineNo,
               bool *splitName = nullptr, bool localScope = false,
               bool inEnum = false, const QString *callText = nullptr,
               QString *openSig = nullptr) {
    bool isDef = false;
    for (const QRegularExpression &re : an.def) {
        if (re.match(line).hasMatch()) { isDef = true; break; }
    }

    // ANTS-5535 — an enumerator, tried once the anchors above have missed.
    bool isEnumerator = false;
    if (!isDef && an.hasEnum
        && (inEnum || line.contains(QLatin1String("enum")))) {
        const QString code = codeWithoutComments(line);
        isEnumerator = (inEnum && an.enumerator.match(code).hasMatch())
                       || an.enumInline.match(code).hasMatch();
        isDef = isEnumerator;
    }

    // ANTS-4603 — the wrapped-signature pair, tried only once the
    // single-line anchors have all missed. `&&` is excluded here rather
    // than in `wrappedPrev`: a reference return type legitimately ends in
    // a single `&` (`const std::vector<UrlSpan> &`), and telling that from
    // a wrapped boolean is a two-character test, not a regex.
    bool isWrapped = false;
    if (!isDef && an.hasWrapped && !prevLine.isEmpty()
        && !prevLine.endsWith(QLatin1String("&&"))
        && an.wrappedDef.match(line).hasMatch()
        && an.wrappedPrev.match(prevLine).hasMatch()) {
        isDef = true;
        isWrapped = true;
    }

    if (isDef && st.collectDefs) {
        // A wrapped match reports BOTH lines, so the signature carries the
        // return type the query was really about. `line` still names where
        // the symbol is, which is what a reader jumps to.
        const QString sig =
            isWrapped ? prevLine + QLatin1Char(' ') + thisLine : thisLine;
        // ANTS-7248 — a C++ parameter list still open at the end of the line
        // decides its kind where it closes, which only scanFile can see.
        if (openSig && an.cppKind && !isEnumerator
            && parenDepth(codeWithoutComments(thisLine)) > 0)
            *openSig = sig;
        else
            recordDef(st, an, rel, sig, lineNo, localScope, isEnumerator);
    }

    // ANTS-4828 — the name alone under a return type may begin a signature
    // whose parameter list opens on the next line. Only scanFile can see
    // that line, so this reports the candidate and scanFile decides.
    if (!isDef && splitName && an.hasWrapped && !prevLine.isEmpty()
        && !prevLine.endsWith(QLatin1String("&&"))
        && an.wrappedName.match(line).hasMatch()
        && an.wrappedPrev.match(prevLine).hasMatch())
        *splitName = true;

    // A definition line is never reported as a caller (INV-9). ANTS-7157 —
    // `callText` is the line with its comments blanked, when the caller has it.
    if (st.collectCalls && !isDef) {
        if (an.call.match(callText ? *callText : line).hasMatch()) {
            ++st.callsTotal;
            if (st.calls.size() < st.callCap) {
                CallMatch c;
                c.file = rel;
                c.line = lineNo;
                c.context = line.trimmed();
                c.lang = QString::fromLatin1(an.lang);
                st.calls.append(c);
            }
        }
    }
}

// ANTS-7369 — whether the file's bytes hold `needle`, read in blocks that
// overlap by the needle's length less one, so a match across two blocks is
// still seen. Leaves the file at its start.
bool fileHolds(QFile &f, const QByteArray &needle) {
    constexpr qint64 kBlock = 256 * 1024;
    QByteArray buf;
    bool found = false;
    while (!found && !f.atEnd()) {
        const QByteArray block = f.read(kBlock);
        if (block.isEmpty()) break;
        buf.append(block);
        found = buf.contains(needle);
        buf = buf.right(needle.size() - 1);
    }
    f.seek(0);
    return found;
}

// ANTS-7369 — whether any word of the file is one of `words`. A word is what
// needleSlots() reads as one: an ASCII letter or `_`, then letters, digits
// and `_`. A word cut by a block's end waits for the next block.
bool fileHoldsAnyWord(QFile &f, const QSet<QByteArray> &words) {
    constexpr qint64 kBlock = 256 * 1024;
    const auto starts = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };
    const auto continues = [&](char c) { return starts(c) || (c >= '0' && c <= '9'); };
    QByteArray buf;
    bool found = false;
    while (!found && !f.atEnd()) {
        const QByteArray block = f.read(kBlock);
        if (block.isEmpty()) break;
        buf.append(block);
        const bool last = f.atEnd();
        qsizetype i = 0;
        qsizetype keep = buf.size();
        while (i < buf.size()) {
            if (!starts(buf.at(i))) { ++i; continue; }
            qsizetype j = i + 1;
            while (j < buf.size() && continues(buf.at(j))) ++j;
            if (j == buf.size() && !last) { keep = i; break; }
            if (words.contains(QByteArray::fromRawData(buf.constData() + i, j - i))) {
                found = true;
                break;
            }
            i = j;
        }
        buf = buf.mid(keep);
    }
    f.seek(0);
    return found;
}

const Anchors &anchorsFor(ScanState &st, int langOrd) {
    if (!st.anchorsBuilt[langOrd]) {
        st.anchors[langOrd] = buildAnchors(static_cast<Lang>(langOrd), st.escapedSymbol);
        st.anchorsBuilt[langOrd] = true;
    }
    return st.anchors[langOrd];
}

void scanFile(ScanState &st, const QFileInfo &fi, Lang lang) {
    const int langOrd = static_cast<int>(lang);
    QVarLengthArray<int, 8> hits;
    QFile f(fi.absoluteFilePath());
    if (!f.open(QIODevice::ReadOnly)) return;  // unopenable → not counted
    ++st.filesScanned;
    // ANTS-7369 — every anchor needs the symbol on its own line, so a file
    // whose bytes never hold it can match nothing: skip its line loop, and
    // the decoding and scope tracking that come with it. The batch walk tests
    // each line against all its needles below instead.
    if (!st.batch && !st.symbol.isEmpty() && !fileHolds(f, st.symbolBytes)) return;
    if (st.needleBytes && !fileHoldsAnyWord(f, *st.needleBytes)) return;

    const QString rel = fi.absoluteFilePath().mid(st.rootPrefixLen);
    int lineNo = 0;
    QString prevLine;   // ANTS-4603 — previous line, trimmed; "" at file start
    // ANTS-4828 — split signatures waiting for their parameter list. `slot`
    // is the batch needle, or -1 on the single-symbol path.
    // ANTS-7248 — a `deferred` entry is a definition row already matched,
    // whose parameter list was still open: `kindText` gathers the code of
    // the list until `depth` closes it. Its row is recorded however the
    // wait ends.
    struct Pending {
        int slot; int line; int span; QString sig; bool open; bool local;
        int depth = 0; QString kindText; bool deferred = false;
    };
    QList<Pending> pending;
    constexpr int kMaxSplitLines = 16;
    const auto recordPending = [&](const Pending &p) {
        ScanState &target = p.slot < 0 ? st : (*st.batch)[p.slot];
        if (target.collectDefs)
            recordDef(target, anchorsFor(target, langOrd), rel, p.sig, p.line,
                      p.local, false, p.kindText);
    };
    const auto flushDeferred = [&] {
        for (const Pending &p : std::as_const(pending))
            if (p.deferred) recordPending(p);
        pending.clear();
    };
    const auto openPending = [](int slot, int at, const QString &sig,
                                bool local, const QString &line) {
        const QString code = codeWithoutComments(line).trimmed();
        return Pending{slot, at, 0, sig, true, local, parenDepth(code), code, true};
    };
    // ANTS-5313 — keyed on the language, not on `an.cppKind`: in batch mode
    // this walk state builds no anchors of its own.
    const bool trackScope = lang == Lang::Cpp || lang == Lang::Glsl;
    CppScope scope;
    PyScope pyScope;   // ANTS-5387
    CodeOnly codeOnly(lang);
    CodeOnly commentsBlanked(lang, /*keepStrings=*/true);   // ANTS-7157
    QVarLengthArray<int, 8> codeHits;
    while (!f.atEnd()) {
        // ANTS-5103 — bounded: enough to tell a line over kMaxLineBytes,
        // which is skipped below, without holding the whole of it.
        QByteArray raw = BoundedReadLine::read(f, kMaxLineBytes + 2);
        ++lineNo;
        // ANTS-1786 — chop trailing CR/LF and length-check on the RAW
        // bytes before decoding. UTF-8 byte length is exactly what
        // kMaxLineBytes means, so checking the raw size avoids both the
        // per-line throwaway toUtf8() the old code did AND the QString
        // decode for over-long lines that are skipped anyway. Across a
        // multi-thousand-file scan that is millions of avoided allocs.
        while (!raw.isEmpty() && (raw.back() == '\n' || raw.back() == '\r'))
            raw.chop(1);
        if (raw.size() > kMaxLineBytes) {
            // INV-6 skips the line for matching but still advances lineNo.
            // The previous-line context has to be dropped with it: keeping it
            // would let a return type license a qualified call two lines
            // below, across text nothing looked at.
            prevLine.clear();
            flushDeferred();   // nothing may join across an unread line
            continue;                              // backtracking guard
        }
        const QString line = QString::fromUtf8(raw);
        const QString thisLine = line.trimmed();
        const bool local = trackScope ? scope.local()
                                      : (lang == Lang::Py && pyScope.step(line));
        const bool inEnum = trackScope && scope.inEnum();

        // ANTS-4828 — resolve split signatures. The line after the name must
        // open the parameter list with `(`; lines then join until its
        // parentheses balance, so the joined text ends as a prototype (`);`)
        // or a definition.
        // Anything else means the name was not a signature.
        for (qsizetype k = 0; k < pending.size();) {
            Pending &p = pending[k];
            if ((!p.open && !thisLine.startsWith(QLatin1Char('(')))
                || ++p.span > kMaxSplitLines) {
                if (p.deferred) recordPending(p);
                pending.removeAt(k);
                continue;
            }
            p.open = true;
            const QString code = codeWithoutComments(thisLine).trimmed();
            p.depth += parenDepth(code);
            if (p.deferred) p.kindText += QLatin1Char(' ') + code;
            else p.sig += QLatin1Char(' ') + thisLine;
            if (p.depth > 0) { ++k; continue; }
            recordPending(p);
            pending.removeAt(k);
        }

        // ANTS-3680 — every anchor that consumes the symbol (`def`,
        // `wrappedDef`, `call`) splices its escaped literal into the pattern
        // as mandatory text on THIS line, so a line without that literal can
        // match none of them. A substring test is a sound necessary
        // condition and skips the regex engine on almost every line.
        // `prevLine` still advances either way: the wrapped pair reads it,
        // and a line that is only ever context never carries the symbol.
        if (st.batch) {
            needleSlots(*st.bySymbol, line, hits);
            // ANTS-5357 — strip every line, hit or not: a block comment's
            // state has to advance through lines that name no needle.
            if (st.recordUse) {
                const QString code = codeOnly.strip(line);
                if (hits.isEmpty()) codeHits.clear();
                else needleSlots(*st.bySymbol, code, codeHits);
            }
            for (const int idx : hits) {
                ScanState &sl = (*st.batch)[idx];
                bool split = false;
                QString openSig;
                const int defsBefore = sl.defsTotal;
                matchLine(sl, anchorsFor(sl, langOrd), rel, line, thisLine,
                          prevLine, lineNo, &split, local, inEnum, nullptr, &openSig);
                if (!openSig.isEmpty())
                    pending.append(openPending(idx, lineNo, openSig, local, thisLine));
                if (st.recordUse && !sl.firstUse && sl.defsTotal == defsBefore
                    && openSig.isEmpty() && codeHits.contains(idx))
                    sl.firstUse = CallMatch{rel, lineNo, thisLine,
                                            QString::fromLatin1(langStr(lang))};
                if (split)
                    pending.append({idx, lineNo, 0,
                                    prevLine + QLatin1Char(' ') + thisLine,
                                    false, local, 0, QString(), false});
            }
        } else {
            // ANTS-7157 — strip every line, hit or not, as above.
            const QString callText =
                st.collectCalls ? commentsBlanked.strip(line) : QString();
            if (st.symbol.isEmpty() || line.contains(st.symbol)) {
                bool split = false;
                QString openSig;
                matchLine(st, anchorsFor(st, langOrd), rel, line, thisLine, prevLine, lineNo, &split, local,
                          inEnum, st.collectCalls ? &callText : nullptr, &openSig);
                if (!openSig.isEmpty())
                    pending.append(openPending(-1, lineNo, openSig, local, thisLine));
                if (split)
                    pending.append({-1, lineNo, 0,
                                    prevLine + QLatin1Char(' ') + thisLine, false, local,
                                    0, QString(), false});
            }
        }

        if (trackScope) scope.consume(line);
        prevLine = thisLine;
    }
    flushDeferred();   // ANTS-7248 — a list the file never closed
    f.close();
}

// ANTS-5734 — the entry order, the skipped directories and the symlink rule
// are src/walkrules.h's, shared with the trace engine.
using walkrules::skippedDir;

void walk(ScanState &st, const QString &dirPath) {  // NOLINT(misc-no-recursion): directory depth; symlinks are not followed
    if (st.walkCapped) return;
    const QFileInfoList entries = walkrules::entries(dirPath);
    for (const QFileInfo &fi : entries) {
        if (st.walkCapped) return;
        if (!walkrules::followed(fi)) continue;  // never out of root

        if (fi.isDir()) {
            if (skippedDir(fi)) continue;
            walk(st, fi.absoluteFilePath());
            continue;
        }
        if (!fi.isFile()) continue;

        // ANTS-5544 — CMakeLists.txt is the one file known by its name.
        const Lang lang = fi.fileName() == QLatin1String("CMakeLists.txt")
                              ? Lang::Cmake
                              : langForExt(fi.suffix().toLower());
        if (lang == Lang::Auto) continue;  // unknown extension

        // ANTS-1950 — note a file whose base name equals the query, before
        // the lang filter so a stem hint surfaces even when the filter would
        // otherwise skip the file. Recorded once (first walk-order hit).
        // ANTS-4346 — compare case-INSENSITIVELY. The exact compare could
        // never fire on this codebase's own convention, where a PascalCase
        // symbol (`DocIntegrity`) lives in a lowercase file
        // (`docintegrity.cpp`), so the rescue existed and was unreachable
        // for precisely the queries that most need it.
        if (st.fileStemHit.isEmpty() && !st.symbol.isEmpty()
            && fi.completeBaseName().compare(st.symbol, Qt::CaseInsensitive) == 0)
            st.fileStemHit = fi.absoluteFilePath().mid(st.rootPrefixLen);
        // ANTS-3680 — the same hint per needle, keyed on the lowercased stem
        // so the batch pays one hash lookup per file rather than one compare
        // per needle per file. Needles differing only in case share a stem,
        // so each of them gets the hint (ANTS-6628).
        if (st.byStem) {
            const auto [from, to] = st.byStem->equal_range(fi.completeBaseName().toLower());
            for (auto it = from; it != to; ++it) {
                ScanState &sl = (*st.batch)[*it];
                if (sl.fileStemHit.isEmpty())
                    sl.fileStemHit = fi.absoluteFilePath().mid(st.rootPrefixLen);
            }
        }

        if (st.langFilter != Lang::Auto && lang != st.langFilter) continue;

        if (st.filesScanned >= st.maxFiles) {
            st.walkCapped = true;
            st.stoppedAt = fi.absoluteFilePath().mid(st.rootPrefixLen);   // ANTS-5478
            return;
        }
        scanFile(st, fi, lang);
    }
}

// ANTS-5478 — where a capped walk stopped, and the top-level directories it
// never entered, so an empty result is not read as "not defined here".
void describeCap(const QString &root, const QString &stoppedAt,
                 QString *stoppedIn, QStringList *unreached) {
    const QString top = stoppedAt.section(QLatin1Char('/'), 0, 0);
    if (stoppedAt.contains(QLatin1Char('/'))) *stoppedIn = top;
    bool past = false;
    for (const QFileInfo &fi : walkrules::entries(root)) {
        if (past && fi.isDir() && walkrules::followed(fi) && !skippedDir(fi))
            *unreached << fi.fileName();
        if (fi.fileName() == top) past = true;
    }
}

// describeCap for a walk of `scanRoot`, which is `root` or a lane under it.
// stoppedAt is root-relative and describeCap reads the lane's own top-level
// folders, so both sides are re-based onto the lane.
void describeLaneCap(const QString &root, const QString &scanRoot,
                     const QString &stoppedAt, QString *stoppedIn,
                     QStringList *unreached) {
    const QString laneRel = scanRoot.mid(root.size() + 1);
    const QString lanePrefix =
        laneRel.isEmpty() ? QString() : laneRel + QLatin1Char('/');
    describeCap(scanRoot, stoppedAt.mid(lanePrefix.size()), stoppedIn, unreached);
    if (lanePrefix.isEmpty()) return;
    if (!stoppedIn->isEmpty()) stoppedIn->prepend(lanePrefix);
    for (QString &u : *unreached) u.prepend(lanePrefix);
}

// ANTS-3805 — the folder a `lane` scopes the walk to. Cleaned and re-checked
// against the root so a `..` cannot walk outside the project; a lane that
// does not resolve under the root, or does not exist, is ignored rather than
// refused — the answer is then the whole-project scan the caller would have
// got anyway, never a silent empty result that reads as "not found".
QString laneScanRoot(const QString &rootCanonical, const QString &lane) {
    QString root = QDir::cleanPath(rootCanonical);
    if (lane.isEmpty()) return root;
    QString cand = QDir::cleanPath(root + QLatin1Char('/') + lane);
    // ANTS-6456 — and by its real location, so a symlinked lane that
    // leads out of the root is ignored too.
    if ((cand == root || cand.startsWith(root + QLatin1Char('/'))) &&
        QFileInfo(cand).isDir() &&
        PathValidation::isInsideProject(rootCanonical, cand))
        return cand;
    return root;
}

void prepare(ScanState &st, const QString &rootCanonical,
             const QString &symbol, const Options &opts) {
    const QString root = QDir::cleanPath(rootCanonical);
    st.rootPrefixLen = root.length() + 1;  // strip "<root>/"
    st.symbol = symbol;                     // ANTS-1950 — stem-hint comparison
    st.symbolBytes = symbol.toUtf8();
    st.langFilter = opts.lang;
    st.maxFiles = (opts.maxFiles > 0) ? opts.maxFiles : kDefaultMaxFiles;

    st.escapedSymbol = QRegularExpression::escape(symbol);
}

// Assemble one needle's result: definitions first, then declarations, each
// already in walk (path) order, truncated to the per-needle cap. `filesScanned`
// and `walkCapped` describe the WALK, which the batch shares across needles.
DefResult finishDefs(const ScanState &st, int filesScanned, bool walkCapped) {
    DefResult r;
    r.definitions = st.defsDefn;
    for (const DefMatch &d : st.defsDecl) r.definitions.append(d);
    if (r.definitions.size() > st.defCap) r.definitions.resize(st.defCap);

    r.definitionsTotal = st.defsTotal;
    r.filesScanned = filesScanned;
    r.walkCapped = walkCapped;
    r.truncated = st.defsTotal > r.definitions.size();
    // ANTS-1950 — only a hint when there was nothing to find: a real symbol
    // that also happens to share a file's stem should not be second-guessed.
    if (r.definitions.isEmpty())
        r.fileStemHint = st.fileStemHit;
    r.firstUse = st.firstUse;
    return r;
}

bool rootUsable(const QString &rootCanonical) {
    return !rootCanonical.isEmpty() && QFileInfo(rootCanonical).isDir();
}

}  // namespace

Lang parseLang(const QString &s) {
    // ANTS-7443 (F457) — langStr() is the one name table.
    for (int i = static_cast<int>(Lang::Auto) + 1; i < kLangCount; ++i)
        if (s == QLatin1String(langStr(static_cast<Lang>(i))))
            return static_cast<Lang>(i);
    return Lang::Auto;
}

QStringList dependencyRoots(const QString &rootCanonical) {
    QStringList out;
    if (rootCanonical.isEmpty()) return out;
    const QString deps = rootCanonical + QLatin1String("/build/_deps");
    if (!walkrules::followed(QFileInfo(rootCanonical + QLatin1String("/build")))
        || !walkrules::followed(QFileInfo(deps)))
        return out;
    for (const QFileInfo &fi : walkrules::entries(deps))
        if (fi.isDir() && walkrules::followed(fi)
            && fi.fileName().endsWith(QLatin1String("-src")))
            out << fi.absoluteFilePath();
    return out;
}

bool isValidSymbol(const QString &symbol) {
    if (symbol.isEmpty() || symbol.size() > kSymbolMaxLen) return false;
    const QChar c0 = symbol.at(0);
    if (!isAsciiAlpha(c0) && c0 != QLatin1Char('_')) return false;
    for (int i = 1; i < symbol.size(); ++i) {
        const QChar c = symbol.at(i);
        if (!isAsciiAlnum(c) && c != QLatin1Char('_')) return false;
    }
    return true;
}

bool isWalkedFile(const QString &fileName) {
    QStringList parts = fileName.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.isEmpty()) return false;
    const QFileInfo fi(parts.takeLast());
    // A file under a folder the walk does not enter (.github/, build/) is
    // never read, whatever its extension.
    for (const QString &dir : std::as_const(parts))
        if (walkrules::skippedDirName(dir)) return false;
    return fi.fileName() == QLatin1String("CMakeLists.txt")
           || langForExt(fi.suffix().toLower()) != Lang::Auto;
}

namespace {
// The bad_args refusal for a symbol isValidSymbol rejects.
template <typename R>
R invalidSymbol(const QString &verb) {
    R r;
    r.ok = false;
    r.code = QStringLiteral("bad_args");
    r.error = verb + QStringLiteral(": invalid symbol");
    return r;
}
}  // namespace

DefResult findDefinition(const QString &rootCanonical,
                         const QString &symbol,
                         const Options &opts) {
    DefResult r;
    if (!isValidSymbol(symbol))
        return invalidSymbol<DefResult>(QStringLiteral("find_definition"));
    if (!rootUsable(rootCanonical)) return r;  // empty ok result

    ScanState st;
    prepare(st, rootCanonical, symbol, opts);
    st.collectDefs = true;
    st.defCap = (opts.maxResults > 0) ? opts.maxResults : kDefDefaultResults;

    // ANTS-5712 — `lane` scopes the walk, as find_caller's does.
    const QString root = QDir::cleanPath(rootCanonical);
    const QString scanRoot = laneScanRoot(rootCanonical, opts.lane);
    walk(st, scanRoot);
    DefResult found = finishDefs(st, st.filesScanned, st.walkCapped);
    if (st.walkCapped)
        describeLaneCap(root, scanRoot, st.stoppedAt,
                        &found.walkStoppedIn, &found.walkUnreached);
    return found;
}

// ANTS-3680 — N needles in ONE walk. Equivalent to calling findDefinition
// once per symbol: same anchors, same caps, same ordering. What it removes is
// the per-needle re-walk — measured at ~81 ms a needle on this tree after the
// per-line prefilter, of which ~45 ms was re-reading files already read.
//
// Caps stay per-needle (`maxResults` bounds each result, not the batch) so one
// popular name cannot eat the budget; `maxFiles` is per-WALK, which is what it
// already meant. RAM is one file's lines at a time, as before — nothing is
// cached across files.
QHash<QString, DefResult> findDefinitions(const QString &rootCanonical,
                                          const QStringList &symbols,
                                          const Options &opts) {
    QHash<QString, DefResult> out;
    QStringList needles;                 // stable: `bySymbol` views into it
    needles.reserve(symbols.size());
    for (const QString &sym : symbols) {
        if (out.contains(sym)) continue;             // duplicate needle
        if (!isValidSymbol(sym)) {
            out.insert(sym, invalidSymbol<DefResult>(QStringLiteral("find_definition")));
            continue;
        }
        out.insert(sym, DefResult{});
        needles << sym;
    }
    if (needles.isEmpty() || !rootUsable(rootCanonical)) return out;

    QVector<ScanState> batchSlots(needles.size());
    QHash<QStringView, int> bySymbol;
    QMultiHash<QString, int> byStem;
    for (int i = 0; i < needles.size(); ++i) {
        prepare(batchSlots[i], rootCanonical, needles.at(i), opts);
        batchSlots[i].collectDefs = true;
        batchSlots[i].defCap = (opts.maxResults > 0) ? opts.maxResults
                                                : kDefDefaultResults;
        bySymbol.insert(QStringView(needles.at(i)), i);
        byStem.insert(needles.at(i).toLower(), i);
    }

    // The walk state carries no symbol of its own; it owns the file budget.
    ScanState walkSt;
    prepare(walkSt, rootCanonical, QString(), opts);
    walkSt.batch = &batchSlots;
    walkSt.bySymbol = &bySymbol;
    QSet<QByteArray> needleBytes;
    for (const QString &n : std::as_const(needles)) needleBytes.insert(n.toUtf8());
    walkSt.needleBytes = &needleBytes;
    walkSt.byStem = &byStem;
    walkSt.recordUse = opts.recordFirstUse;
    walk(walkSt, QDir::cleanPath(rootCanonical));

    QString stoppedIn;
    QStringList unreached;
    if (walkSt.walkCapped)
        describeCap(QDir::cleanPath(rootCanonical), walkSt.stoppedAt,
                    &stoppedIn, &unreached);
    for (int i = 0; i < needles.size(); ++i) {
        DefResult &res = out[needles.at(i)];
        res = finishDefs(batchSlots[i], walkSt.filesScanned, walkSt.walkCapped);
        res.walkStoppedIn = stoppedIn;
        res.walkUnreached = unreached;
    }
    return out;
}

CallResult findCaller(const QString &rootCanonical,
                      const QString &symbol,
                      const Options &opts) {
    CallResult r;
    if (!isValidSymbol(symbol))
        return invalidSymbol<CallResult>(QStringLiteral("find_caller"));
    if (!rootUsable(rootCanonical)) return r;  // empty ok result

    ScanState st;
    prepare(st, rootCanonical, symbol, opts);
    st.collectCalls = true;
    st.callCap = (opts.maxResults > 0) ? opts.maxResults : kCallDefaultResults;
    // Also collect definitions (a small bucket) so we can attach the
    // best def for the "where + who" round trip.
    st.collectDefs = true;
    st.defCap = kDefDefaultResults;

    const QString scanRoot = laneScanRoot(rootCanonical, opts.lane);   // ANTS-3805
    walk(st, scanRoot);
    if (st.walkCapped)   // ANTS-7003
        describeLaneCap(QDir::cleanPath(rootCanonical), scanRoot, st.stoppedAt,
                        &r.walkStoppedIn, &r.walkUnreached);

    r.callers = st.calls;
    r.callersTotal = st.callsTotal;
    r.filesScanned = st.filesScanned;
    r.walkCapped = st.walkCapped;
    r.truncated = st.callsTotal > r.callers.size();

    // Best def: first definition, else first declaration (walk order).
    if (!st.defsDefn.isEmpty())      r.definition = st.defsDefn.first();
    else if (!st.defsDecl.isEmpty()) r.definition = st.defsDecl.first();

    return r;
}

}  // namespace SymbolQuery
