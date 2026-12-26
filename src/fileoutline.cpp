// ANTS-1249 — file_outline regex scanner. See fileoutline.h header.

#include "fileoutline.h"
#include "boundedreadline.h"

#include "markdownscan.h"   // ANTS-4520 — shared blockquote strip
#include "pathvalidation.h"
#include "rawstring.h"
#include "utf8cut.h"

#include <QSet>
#include <QHash>
#include <QPair>
#include <QVector>
#include <algorithm>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QString>

namespace FileOutline {

// ANTS-3800 — the one GLSL extension list. SymbolQuery::langForExt,
// CodebaseIndex::isIndexableSuffix and the trace verb's table all read it:
// the whole defect was three verbs disagreeing about which files are GLSL.
// Note what it omits, and why: `.vs`/`.fs`/`.gs` are excluded because `.fs` is
// also F# source.
// ANTS-4096 — hoisted out of the anonymous namespace and declared in the
// header so CodebaseIndex::isIndexableSuffix reuses this list instead of
// growing the fourth copy the comment above warns about.
const QStringList &glslExtensions() {
    static const QStringList kGlsl = {
        QStringLiteral("glsl"), QStringLiteral("comp"), QStringLiteral("frag"),
        QStringLiteral("vert"), QStringLiteral("geom"), QStringLiteral("tesc"),
        QStringLiteral("tese"), QStringLiteral("vsh"),  QStringLiteral("fsh"),
        QStringLiteral("mesh"), QStringLiteral("task"), QStringLiteral("rgen"),
        QStringLiteral("rchit"),QStringLiteral("rmiss"),QStringLiteral("rahit"),
        QStringLiteral("rint"), QStringLiteral("rcall"),
    };
    return kGlsl;
}

bool isGlslExt(const QString &ext) {
    static const QSet<QString> kGlsl(glslExtensions().cbegin(),
                                     glslExtensions().cend());
    return kGlsl.contains(ext);
}

// ANTS-4826 — the SAME pair SymbolQuery::langForExt maps to Lang::Sh, for the
// reason ANTS-3800's comment above gives: a second list is the drift with an
// extra step. `.zsh` and `.ksh` are deliberately absent, because that lane does
// not claim them either and this verb must not be the one that widens the set.
bool isShExt(const QString &ext) {
    return ext == QLatin1String("sh") || ext == QLatin1String("bash");
}

// ANTS-6801 — `.inc` is how a NASM project names its include files.
bool isAsmExt(const QString &ext) {
    return ext == QLatin1String("asm") || ext == QLatin1String("nasm")
        || ext == QLatin1String("inc");
}
bool isCmakeExt(const QString &ext) { return ext == QLatin1String("cmake"); }
bool isCmakeFileName(const QString &fileName) {
    return fileName == QLatin1String("CMakeLists.txt");
}
bool isYamlExt(const QString &ext) {
    return ext == QLatin1String("yml") || ext == QLatin1String("yaml");
}
bool isContainerFileName(const QString &fileName) {
    static const QRegularExpression rx(QStringLiteral(
        R"(^(?:Container|Docker)file(?:\.[\w.-]+)?$|\.(?:container|docker|Container|Docker)file$)"));
    // A note, an ignore list or a backup beside one.
    static const QSet<QString> kNotOne{
        QStringLiteral("md"), QStringLiteral("markdown"), QStringLiteral("txt"),
        QStringLiteral("dockerignore"), QStringLiteral("containerignore"),
        QStringLiteral("bak"), QStringLiteral("orig")};
    return rx.match(fileName).hasMatch()
        && !kNotOne.contains(QFileInfo(fileName).suffix().toLower());
}

// ANTS-4826 — reads the direct form (`#!/bin/sh`) and the env form
// (`#!/usr/bin/env bash`), which is what these scripts are actually written with.
QByteArray shebangInterpreter(const QByteArray &firstLine) {
    QByteArray l = firstLine.trimmed();
    if (!l.startsWith("#!")) return {};
    l = l.mid(2).trimmed();
    // Split on whitespace: the interpreter, then its arguments. Under `env`
    // the interpreter is the first argument instead.
    const QList<QByteArray> parts = l.split(' ');
    QByteArray interp;
    for (const QByteArray &p : parts) {
        if (p.isEmpty()) continue;
        const QByteArray base = p.mid(p.lastIndexOf('/') + 1);
        if (base == "env") { interp.clear(); continue; }
        if (base.startsWith('-')) continue;   // `env -S`, `sh -e`
        interp = base;
        break;
    }
    return interp;
}

// Wider than isShExt on purpose: it reads only extensionless files, which
// SymbolQuery::langForExt never classes, so admitting ksh and zsh here leaves
// the extension set the two lanes share unchanged.
bool isShShebang(const QByteArray &firstLine) {
    const QByteArray interp = shebangInterpreter(firstLine);
    return interp == "sh"   || interp == "bash" || interp == "dash" ||
           interp == "ksh"  || interp == "zsh"  || interp == "ash";
}

// ANTS-6352 — `python`, `python3`, `python3.13`.
bool isPythonShebang(const QByteArray &firstLine) {
    return shebangInterpreter(firstLine).startsWith("python");
}

bool isPyInstallerSpec(const QByteArray &body) {
    static const QRegularExpression rx(QStringLiteral(R"(^(?:\w+\s*=\s*)?Analysis\()"),
                                       QRegularExpression::MultilineOption);
    return rx.match(QString::fromUtf8(body)).hasMatch();
}

bool isPyInstallerSpec(const QFileInfo &file) {
    if (file.suffix().toLower() != QLatin1String("spec")) return false;
    QFile f(file.filePath());
    return f.open(QIODevice::ReadOnly) && isPyInstallerSpec(f.read(kSpecSniffBytes));
}

// ANTS-4425 — see the header. `.htm` is the DOS-era spelling of the same thing
// and pickModeByExt has always accepted both.
bool isHtmlExt(const QString &ext) {
    return ext == QLatin1String("html") || ext == QLatin1String("htm");
}

namespace {

constexpr int kMaxLineBytes      = 1024;   // ANTS-1249-INV-8
constexpr int kHeaderDocByteCap  = 2048;   // ANTS-1249-INV-9
constexpr int kHeaderDocMaxLines = 30;

// Regex set — `static const`, `.optimize()` called once (Qt does this
// implicitly on first match call after construction). PCRE2 JIT is
// enabled at the QRegularExpression compile call. Possessive
// quantifiers (`+` after `+`) bound backtracking — INV-8.
//
// ANTS-1249-INV-8: regex set compiled once per process. The QtMagic
// init pattern (`Q_GLOBAL_STATIC` would be heavier here) — block-
// scope `static const` initialises on first use and survives the
// process.

// ANTS-6139 — the pieces the C++ function patterns below share, named once so
// a fix to one reaches every pattern built from it. The history of each piece
// is on rxCppFunc.
namespace cppre {
// ANTS-3351 — an optional `extern "C"` / `extern "C++"` linkage prefix.
QString externPrefix() { return QStringLiteral(R"((?:extern\s*"[^"]*"\s*)?)"); }
// Group 1: an optional leading modifier.
QString leadModifier() {
    return QStringLiteral(R"((static|inline|template[^>]*>)?\s*)");
}
// ANTS-2147 — a reserved keyword is never a return type, so a line opening
// with one is a statement, never a definition. `extra` adds words a pattern
// with no return type must also reject.
QString notKeyword(const QString &extra = QString()) {
    return QStringLiteral("(?!(?:return|co_return|co_await|co_yield|throw|"
                          "else|if|for|while|switch|do|catch") +
           extra + QStringLiteral(R"()\b))");
}
// ANTS-2028 / ANTS-3433 — one or more return-type tokens, each followed by a
// real separator.
QString returnType() {
    return QStringLiteral(R"((?:(?![\w:<>]+\s*\()[\w:<>]+[\s*&]+)++)");
}
// ANTS-3412 — the inside of an argument list, balancing one level of inner
// parens. args() is the closed list.
QString argsInner() { return QStringLiteral(R"((?:[^()]++|\([^()]*+\))*+)"); }
QString args() { return QStringLiteral(R"(\()") + argsInner() + QStringLiteral(R"(\))"); }
// ANTS-3412 — the cv / ref / noexcept / spec qualifier run after `)`.
QString qualifiers() {
    return QStringLiteral(R"((?:\s*(?:const|volatile|noexcept\s*)") + args() +
           QStringLiteral(R"(|noexcept|override|final|mutable|&&|&|=\s*(?:0|default|delete)))*+)");
}
// `ReturnType name` up to the `(`, as rxCppFunc and its two siblings open.
QString funcHead() {
    return QLatin1Char('^') + externPrefix() + leadModifier() + notKeyword() +
           returnType() + QStringLiteral(R"((\w+)\s*)");
}
// Every pattern in this file is built here, so how they compile changes once.
QRegularExpression optimized(const QString &pattern,
                             QRegularExpression::PatternOptions options = {}) {
    QRegularExpression r(pattern, options);
    r.optimize();
    return r;
}
}  // namespace cppre

// ANTS-5021 — an out-of-line constructor or destructor carries no return
// type, so rxCppMember (which requires one) and rxCppFunc both skipped it:
// `Foo::Foo(QObject *parent) : QObject(parent) {}` and `Foo::~Foo() {` never
// reached the outline, and read_region symbol= could not find them. The
// method name must repeat the class name (the backreference), and the line
// starts at column 0, so a call inside a body cannot match.
// ANTS-5019 — a gtest test block: `TEST(Suite, Case) {` and its TEST_F /
// TEST_P / TYPED_TEST siblings. It has no return type, so no function pattern
// matched it: an outline of a test file could not say which tests it held,
// and because the block never opened a body, every local declared inside it
// (`FakeHttpServer server(...)`) was outlined as a function.
const QRegularExpression &rxCppGtest() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(
            R"(^(?:TEST|TEST_F|TEST_P|TYPED_TEST|TYPED_TEST_P)\s*\(\s*(\w+)\s*,\s*(\w+)\s*\))"));
    return rx;
}

// ANTS-5349 — Catch2's test blocks, the same shape as gtest's: no return type,
// so a Catch2 file outlined as empty and its locals as functions. Named by
// the quoted test name, as written (escapes kept). TEST_CASE_METHOD's fixture
// class comes first.
const QRegularExpression &rxCppCatch2() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(
            R"re(^(?:TEST_CASE|TEST_CASE_METHOD|SCENARIO)\s*\(\s*(?:[\w:]+\s*,\s*)?"((?:[^"\\]|\\.)*)")re"));
    return rx;
}

// ANTS-5349 — a SECTION inside a Catch2 test block, outlined as kind
// "section" so a reader can see which cases a test runs.
const QRegularExpression &rxCppCatch2Section() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(
            R"re(^\s*SECTION\s*\(\s*"((?:[^"\\]|\\.)*)")re"));
    return rx;
}

const QRegularExpression &rxCppCtorDtor() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(
            R"(^(?:[A-Za-z_]\w*::)*([A-Za-z_]\w*)::~?\1\s*\()"));
    return rx;
}

const QRegularExpression &rxCppMember() {
    static const QRegularExpression rx = []{
        // ANTS-3433 — the return type is one-or-more `[\w:<>]+` tokens each
        // followed by a real separator `[\s*&]+` (the same shape as
        // rxCppFunc's ANTS-2028 group). The old single `[\w:]+` return-type
        // token dropped every out-of-line member whose return type is a
        // space-separated builtin — `unsigned int`, `long long`, `unsigned
        // char`, `const T&` — because the second word had no `::` and the
        // qualified-name matcher never reached the real `Class::method`.
        // The leading keyword lookahead rejects a col-0 `return Foo::bar(`
        // statement (mirrors rxCppFunc's ANTS-2147 guard); the qualified
        // name still starts at the run after the last return-type token.
        return cppre::optimized(QLatin1Char('^') + cppre::notKeyword() +
                                cppre::returnType() +
                                QStringLiteral(R"([\w:]+::[\w~]+\s*\()"));
    }();
    return rx;
}
const QRegularExpression &rxCppType() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^(class|struct|union|namespace)\s+(\w+))"));
    return rx;
}
// ANTS-2228 — opening line of the dominant C aggregate idiom
// `typedef struct [TAG] {` (brace opens on this line). Group 1 = optional
// struct tag (absent for an anonymous `typedef struct { … } ALIAS;`). The
// alias sits on the matching close line, captured by rxCppTypedefStructClose.
// Distinct from rxCppType, which only catches a bare `struct X` / forward decl.
const QRegularExpression &rxCppTypedefStructOpen() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^typedef\s+struct\s+(\w+)?\s*\{)"));
    return rx;
}
// ANTS-2228 — `} ALIAS;` (or `} ALIAS, *PTR;`) closing line of a
// typedef-struct; group 1 = the typedef alias.
const QRegularExpression &rxCppTypedefStructClose() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(\}\s*(\w+)\s*[;,])"));
    return rx;
}
const QRegularExpression &rxCppFunc() {
    // Possessive `++` quantifiers bound backtracking on adversarial
    // input. The PCRE2 engine emits a single linear scan.
    //
    // ANTS-2028: the return type is one-or-more `[\w:<>]+` tokens, each
    // followed by a real separator `[\s*&]+`. The earlier
    // `[\w:<>&*\s]++\s++(\w+)` folded the return type AND the name into
    // one possessive class, so for `int alpha()` it consumed "int alpha"
    // and the trailing `\s++(\w+)` had nothing left (no backtrack) —
    // free functions never matched. Splitting the return-type tokens
    // from the name capture leaves `(\w+)` an identifier to grab. The
    // inner classes are disjoint (word/colon/angle vs space/star/amp),
    // so the scan stays linear (INV-8).
    //
    // ANTS-2147: a statement-position call (`return foo(...)`,
    // `throw foo(...)`, `else foo(...)` …) has a leading keyword + space
    // that the return-type group `(?:(?![\w:<>]+\s*\()[\w:<>]+[\s*&]+)++` would otherwise
    // absorb, emitting the call site as a spurious function symbol. The
    // negative lookahead rejects an expression-introducing reserved
    // keyword as the first token — a keyword is never a return type, so
    // no real definition is lost. Mirrors the symbolquery.cpp guard.
    //
    // ANTS-3351: an optional leading `extern "C"` (or `extern "C++"`)
    // linkage specifier is consumed by the non-capturing prefix. The `"C"`
    // string literal is not a `[\w:<>]` token, so without this the
    // return-type group stopped after `extern ` and the name capture
    // failed — every `extern "C"` function definition went undetected,
    // and (worse) its body's most-vexing-parse locals leaked as file-scope
    // funcs because the enclosing function never opened a scope. DOOM's
    // r_vulkan.cpp (RB_VulkanProbe + the RB_Vulkan_* entry points). The
    // prefix is shared by rxCppFuncOpen / rxCppFuncHeaderOpen (cppre).
    //
    // ANTS-3412: two coupled arg-list / tail defects (Vestige job_system.h).
    //  (a) the old `\([^)]*\)` arg matcher closed on the FIRST ')', so a
    //      parameter whose type carries an inner paren pair — the empty
    //      `std::function<void()>` or the populated `std::function<void(
    //      uint32_t,uint32_t)>` — ended the arg list early and the trailing
    //      `>` broke the tail, dropping the whole method. Replaced with a
    //      one-level-nested paren matcher `\((?:[^()]++|\([^()]*+\))*+\)`
    //      (all-possessive → still a single linear scan, INV-8), which
    //      balances one level of parens inside the declarator list.
    //  (b) the old `\)\s*[{;]` tail forbade any qualifier between ')' and
    //      the body, so an inline `T f() const { … }` accessor never
    //      matched. An optional cv/ref/noexcept/spec qualifier run is now
    //      allowed before the `[{;]` terminator. The qualifier group is
    //      shared with rxCppFuncOpen (cppre::qualifiers).
    static const QRegularExpression rx = []{
        return cppre::optimized(cppre::funcHead() + cppre::args() +
                                cppre::qualifiers() +
                                QStringLiteral(R"(\s*[{;])"));
    }();
    return rx;
}
const QRegularExpression &rxCppQt() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^(signals|slots|public|private|protected|Q_(?:PROPERTY|INVOKABLE|DECLARE_\w+))\s*[:(])"));
    return rx;
}
// ANTS-2159 — multi-line definition support. `rxCppFuncOpen` is rxCppFunc
// with the trailing terminator relaxed to end-of-line: it matches a
// `ReturnType name(args)` header whose body `{` sits on the NEXT line
// (id-Software / GNU brace style). Control keywords are rejected up front.
const QRegularExpression &rxCppFuncOpen() {
    static const QRegularExpression rx = []{
        // ANTS-3412 — same nested-paren arg matcher + tail-qualifier run as
        // rxCppFunc, with the terminator relaxed to end-of-line (body `{` on
        // the next line). So a `ReturnType name(std::function<void()> cb) const`
        // whose brace sits below is still detected.
        return cppre::optimized(cppre::funcHead() + cppre::args() +
                                cppre::qualifiers() + QStringLiteral(R"(\s*$)"));
    }();
    return rx;
}
// ANTS-2159 — a bare `name(args)` (no return type, no terminator) line: the
// continuation of an old-style definition whose return type was on the
// PREVIOUS line (paired with a pending-return-type line by the scanner).
const QRegularExpression &rxCppNameArgs() {
    static const QRegularExpression rx = []{
        return cppre::optimized(
            QStringLiteral(R"(^\s*)") +
            cppre::notKeyword(QStringLiteral("|sizeof|new|delete")) +
            QStringLiteral(R"(([A-Za-z_]\w*(?:::[\w~]+)?)\s*)") + cppre::args() +
            QStringLiteral(R"(\s*$)"));
    }();
    return rx;
}
// ANTS-2148 follow-up — the OPENING line of a function whose parameter list
// wraps across source lines: `ReturnType name(` with args that do NOT close on
// this line (no ')' closes the list before end-of-line; an inner pair such as
// `std::function<void()>` may close, ANTS-6139). rxCppFuncOpen
// only matched a closed `(args)`; this catches id-Software / K&R prototypes
// like `static void emit_wall(builder_t* bld, seg_t* seg, ...,` whose ')' sits
// 2-3 lines down. Control keywords are rejected up front as in the siblings.
const QRegularExpression &rxCppFuncHeaderOpen() {
    static const QRegularExpression rx = []{
        return cppre::optimized(cppre::funcHead() + QStringLiteral(R"(\()") +
                                cppre::argsInner() +
                                QStringLiteral(R"((?:\([^)]*)?$)"));
    }();
    return rx;
}
// ANTS-2159 — a line that is ONLY return-type / modifier tokens (no parens,
// terminator, brace or `=`): a candidate return type for an old-style
// definition split across lines. Statement / declaration keywords are
// rejected so a bare `return`/`else`/`class` line is never a pending type.
const QRegularExpression &rxCppTypeOnly() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^\s*(?!(?:return|co_return|else|do|case|default|break|continue|goto|public|private|protected|using|namespace|typedef|friend|template|class|struct|enum|union)\b)[\w:<>*&]+(?:\s+[\w:<>*&]+)*\s*$)"));
    return rx;
}
// ANTS-2159 — net `{` minus `}` on a line, ignoring braces inside string /
// char literals, line comments, and block comments, so the scope counter
// doesn't drift on `"{"` or `// {`. `inBlock` carries block-comment state
// across lines, and `rawClose` the text that ends an open raw string.
// ANTS-3735 — `lastCodeIdxOut` optionally reports the index of the line's
// last non-space CODE character (comments excluded), which is what the
// declaration-vs-definition terminator test needs.
int netBraceDelta(const QString &line, bool &inBlock, QString &rawClose,
                  int *parenDeltaOut = nullptr, int *lastCodeIdxOut = nullptr) {
    int delta = 0;
    if (parenDeltaOut) *parenDeltaOut = 0;
    if (lastCodeIdxOut) *lastCodeIdxOut = -1;
    const int n = line.size();
    int first = 0;
    if (!rawClose.isEmpty()) {
        const int end = line.indexOf(rawClose);
        if (end < 0) return 0;
        first = end + rawClose.size();
        if (lastCodeIdxOut) *lastCodeIdxOut = first - 1;
        rawClose.clear();
    }
    for (int i = first; i < n; ++i) {
        const QChar c = line.at(i);
        if (inBlock) {
            if (c == QLatin1Char('*') && i + 1 < n
                && line.at(i + 1) == QLatin1Char('/')) { inBlock = false; ++i; }
            continue;
        }
        if (c == QLatin1Char('/') && i + 1 < n) {
            const QChar d = line.at(i + 1);
            if (d == QLatin1Char('/')) break;                       // line comment
            if (d == QLatin1Char('*')) { inBlock = true; ++i; continue; }
        }
        // ANTS-3735 — this character is CODE (past the comment tests above).
        // Record it so the caller can test a line's real terminator without a
        // trailing comment hiding it: `int f(void);   // note` ends in ';',
        // but QString::endsWith(';') on the raw line says otherwise, which
        // read as "this definition opens a body" and latched the scanner
        // inside a phantom function for the rest of the file.
        if (lastCodeIdxOut && !c.isSpace()) *lastCodeIdxOut = i;
        if (c == QLatin1Char('"')) {
            // Raw string R"delim( … )delim": its content — incl. braces in a
            // regex literal like R"({1,6})" — is fully literal and must not
            // move the depth. Critical for self-scan (this codebase's regex
            // builders sit inside function bodies).
            QString close;
            qsizetype open = 0;
            if (RawString::opensAt(line, i, &close, &open)) {
                const int end = line.indexOf(close, open + 1);
                if (end < 0) { rawClose = close; break; }  // runs on
                i = end + close.size() - 1;
                if (lastCodeIdxOut) *lastCodeIdxOut = i;
                continue;
            }
            for (++i; i < n; ++i) {              // ordinary string literal
                const QChar e = line.at(i);
                if (e == QLatin1Char('\\')) { ++i; continue; }
                if (e == QLatin1Char('"')) break;
            }
            if (lastCodeIdxOut) *lastCodeIdxOut = qMin(i, n - 1);
            continue;
        }
        if (c == QLatin1Char('\'')) {            // char literal
            for (++i; i < n; ++i) {
                const QChar e = line.at(i);
                if (e == QLatin1Char('\\')) { ++i; continue; }
                if (e == QLatin1Char('\'')) break;
            }
            if (lastCodeIdxOut) *lastCodeIdxOut = qMin(i, n - 1);
            continue;
        }
        if (c == QLatin1Char('{')) ++delta;
        else if (c == QLatin1Char('}')) --delta;
        else if (parenDeltaOut) {
            // ANTS-2148 follow-up — the same literal/comment-aware pass tallies
            // parens so the wrapped-parameter-list collector shares one scan
            // (no second pass, no double-toggle of the block-comment state).
            if (c == QLatin1Char('(')) ++*parenDeltaOut;
            else if (c == QLatin1Char(')')) --*parenDeltaOut;
        }
    }
    return delta;
}
// ANTS-4361 — an element's `id="…"` attribute: the anchor a caller navigates
// to. Single or double quoted, since a hand-written page uses both.
const QRegularExpression &rxHtmlId() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(
            R"(\bid\s*=\s*["\']([A-Za-z_][\w:.-]*)["\'])"));
    return rx;
}
// ANTS-4379 — a TOP-LEVEL Python assignment (`NAME = …`, `NAME: T = …`).
// The brace family has carried a `const` kind since ANTS-4090; Python had no
// equivalent, and doc_symbols shares this index — so a spec citing a
// module-level constant read as a broken reference.
//
// It bites a specific and unavoidable shape: a codebase whose user-facing
// error strings are module constants, which is the natural Python idiom and
// exactly what a spec ABOUT error messages must cite.
//
// Anchored at column 0 — an indented assignment is a local or a class
// attribute, not a module constant, and emitting those would bury the outline
// in every intermediate variable in every function body.
const QRegularExpression &rxPyConst() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(
            R"(^([A-Za-z_]\w*)\s*(?::[^=]+)?=(?!=))"));
    return rx;
}
const QRegularExpression &rxPy() {
    // ANTS-3404 — capture leading indentation (group 1) so an indented
    // `def`/`class` is matched too, not only a top-level `^def`. compute()
    // uses the indent to qualify a class method as `Class.method` (so
    // read_region symbol-mode can address it). Groups: 1=indent,
    // 2=async?, 3=keyword, 4=name.
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^(\s*)(async\s+)?(def|class)\s+(\w+))"));
    return rx;
}

// ANTS-2150 — brace-family generic outline (Mode::Generic). Three regexes
// cover the top-level declaration surface shared across Rust / Go / JS / TS /
// Java / C# / Kotlin / Swift / Scala / PHP. Possessive quantifiers (`*+`,
// `++`) + the per-line byte cap bound backtracking (INV-8), same as the C++ set.
// Ruby (`.rb`) folds in here too: `def`/`class`/`module` are already in the
// keyword alternation, and `end`-blocks are irrelevant to a line-oriented
// outline. rxGenericDecl carries an optional `self.` receiver (`def self.x`
// singleton methods) and an optional trailing `?`/`!` (Ruby predicate/bang
// names) — both no-ops for the brace-family languages. Ruby's `#`-comment
// header_doc is not extracted (Mode::Generic's marker is `//`); symbols still
// extract fully.

// (1) keyword declarations: optional modifiers, a declaration keyword, an
// optional Go receiver `(s *T)`, then the name. Captures kw=group1, name=group2.
const QRegularExpression &rxGenericDecl() {
    // ANTS-4902 appends the UnrealScript function modifiers — simulated,
    // singular, latent, exec, native, iterator — to the modifier list. A
    // modifier is consumed only when a declaration keyword follows it, so
    // this cannot change what any other brace-family file outlines.
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^\s*(?:(?:pub|export|default|public|private|protected|internal|static|final|abstract|sealed|async|open|override|suspend|inline|const|unsafe|extern|data|simulated|singular|latent|exec|native|iterator)\s++)*+(fn|fun|func|function|def|class|struct|enum|trait|impl|interface|type|module|object|protocol|extension|namespace|record)\b(?:\s++\([^)]*\))?\s++(?:self\.)?([A-Za-z_$][\w$]*[?!]?))"));
    return rx;
}
// ANTS-4902 — (1b) a `function` whose RETURN TYPE sits between the keyword and
// the name: `function bool CheckReplacement(...)`, which is UnrealScript's
// ordinary shape and the one rule (1) gets wrong rather than misses — it
// captures the type, so the outline gains symbols called `bool` and `int`.
// Tried BEFORE rule (1) for that reason.
//
// Safe for the rest of the family because it requires TWO identifiers between
// `function` and the `(`: a JavaScript or PHP function name is followed
// immediately by the parenthesis, so no valid file in those languages can
// reach this rule. Captures name=group1.
const QRegularExpression &rxGenericFunctionTyped() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^\s*(?:(?:static|final|simulated|singular|latent|exec|native|iterator|public|private|protected)\s++)*+function\s++[A-Za-z_$][\w$<>\[\].]*\s++([A-Za-z_$][\w$]*)\s*\()"));
    return rx;
}

// (2) C-style method definitions (Java / C# / Swift / Kotlin members that lack
// a leading decl keyword): return-type token(s) + name + parens + a body `{`.
// The trailing `{` (not `;`) keeps it a definition, never a call; the negative
// lookahead rejects control-flow keywords. Captures name=group1.
const QRegularExpression &rxGenericMethod() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^\s*(?!(?:return|if|for|while|switch|catch|else|throw|new|await|do|in|of)\b)(?:[A-Za-z_$<>\[\].]+[\s*&]++)++([A-Za-z_$][\w$]*)\s*\([^;{]*\)\s*(?:->\s*[\w$<>\[\].?]+\s*|:\s*[\w$<>\[\].?]+\s*)?\{)"));
    return rx;
}
// ANTS-4826 — the shell set. Three rules, all anchored at column 0 with NO
// leading-whitespace class, for the reason rxGenericBinding gives: indentation
// is the only cheap signal a line-based scanner has for "top level", and a
// script's body locals outnumber its landmarks several times over.
//
// (sh 1) POSIX function definitions: `name() {`. The brace may sit on the next
// line, so it is not required here. Captures name=group1.
const QRegularExpression &rxShFunc() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^([A-Za-z_][A-Za-z0-9_]*)\s*\(\s*\))"));
    return rx;
}
// (sh 2) The keyword spelling, `function name {` / `function name() {`, which
// ksh and bash both accept and which real scripts mix freely with (sh 1). The
// name may carry a `-` here, which the POSIX form does not allow.
const QRegularExpression &rxShFuncKeyword() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^function\s++([A-Za-z_][A-Za-z0-9_-]*))"));
    return rx;
}
// (sh 3) Top-level assignments, with the declaration keywords a script actually
// puts in front of a constant. `local` is deliberately absent: it is only
// legal inside a function, so admitting it would outline exactly the body
// variables rule (sh 1)'s column-0 anchor exists to exclude. Captures name=group1.
const QRegularExpression &rxShBinding() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^(?:(?:export|readonly|declare|typeset)\s++(?:-\w++\s++)*+)?([A-Za-z_][A-Za-z0-9_]*)=)"));
    return rx;
}
// A shader's file-scope constant, `const vec3 kUp = …` or `const float w[3] = …`.
// Captures name=group1.
const QRegularExpression &rxGlslConst() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^const\s++(?:(?:highp|mediump|lowp)\s++)?\w++(?:\s*+\[[^\]]*+\])?\s++(\w++)\s*+(?:\[[^\]]*+\]\s*+)*+=)"));
    return rx;
}
// (3) JS/TS arrow-function assignments: `export const foo = (…) => …`.
// Captures name=group1.
const QRegularExpression &rxGenericArrow() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^\s*(?:export\s++)?(?:default\s++)?(?:const|let|var)\s++([A-Za-z_$][\w$]*)\s*=\s*(?:async\s++)?(?:\([^)]*\)|[A-Za-z_$][\w$]*)\s*=>)"));
    return rx;
}

// (4) ANTS-4090 — top-level data bindings: `const NAME =`, `let`, `var`, with
// or without `export`. Rule (3) only catches the arrow-function form, and
// rxGenericDecl lists `const` as a MODIFIER before a declaration keyword, so a
// binding holding a template literal, object or string matched nothing — and in
// a file that stores payloads that way those are its largest regions.
//
// Anchored at column 0 with NO leading-whitespace class (unlike rules 1-3):
// indentation survives to the match here, and it is the only cheap signal a
// line-based scanner has for "top level". Without it every local inside every
// function body would be outlined. Captures name=group1.
const QRegularExpression &rxGenericBinding() {
    static const QRegularExpression rx = cppre::optimized(QStringLiteral(R"(^(?:export\s++)?(?:default\s++)?(?:const|let|var)\s++([A-Za-z_$][\w$]*)\s*=)"));
    return rx;
}

// Map a brace-family extension to its precise language name for the response
// `language` field (so the map reads "rust"/"typescript", not "generic").
// Returns "" for an extension not in the generic family.
QString genericLangName(const QString &ext) {
    if (ext == QLatin1String("rs"))   return QStringLiteral("rust");
    if (ext == QLatin1String("go"))   return QStringLiteral("go");
    if (ext == QLatin1String("js") || ext == QLatin1String("jsx") ||
        ext == QLatin1String("mjs") || ext == QLatin1String("cjs"))
        return QStringLiteral("javascript");
    if (ext == QLatin1String("ts") || ext == QLatin1String("tsx") ||
        ext == QLatin1String("mts") || ext == QLatin1String("cts"))
        return QStringLiteral("typescript");
    if (ext == QLatin1String("java"))  return QStringLiteral("java");
    if (ext == QLatin1String("cs"))    return QStringLiteral("csharp");
    if (ext == QLatin1String("kt") || ext == QLatin1String("kts"))
        return QStringLiteral("kotlin");
    if (ext == QLatin1String("swift")) return QStringLiteral("swift");
    if (ext == QLatin1String("scala") || ext == QLatin1String("sc"))
        return QStringLiteral("scala");
    if (ext == QLatin1String("php"))   return QStringLiteral("php");
    if (ext == QLatin1String("rb"))    return QStringLiteral("ruby");  // ANTS-2150
    // ANTS-4902 — UnrealScript. Brace-delimited and C-like: `class X extends
    // Y;`, `function`/`struct` bodies. Measured over 190 real .uc files, the
    // rules above already reach 1,237 functions, 190 classes and 4 structs;
    // the 1,194 `var` members are the known gap (no `=`, so no binding to
    // match) and `event`/`state` are deliberately excluded — see spec.md at
    // tests/features/file_outline_unrealscript.
    if (ext == QLatin1String("uc"))    return QStringLiteral("unrealscript");
    return QString();
}

}  // namespace

bool isGenericExt(const QString &ext) { return !genericLangName(ext).isEmpty(); }

// The strings are modeToLanguageString's and genericLangName's: Python is
// "py", not "python".
BodyEnd bodyEndFor(const QString &language) {
    if (language == QLatin1String("py")) return BodyEnd::Indent;
    if (language == QLatin1String("ruby")) return BodyEnd::Keyword;
    if (language == QLatin1String("asm")) return BodyEnd::NextSymbol;   // ANTS-6801
    if (language == QLatin1String("cmake")) return BodyEnd::EndCommand;
    return BodyEnd::Brace;
}

bool isEndCommand(const QString &line) {
    static const QRegularExpression end(QStringLiteral(R"(^\s*end(?:function|macro)\s*\()"),
                                        QRegularExpression::CaseInsensitiveOption);
    return end.match(line).hasMatch();
}

// ANTS-2148 — the C family (`.c`, `.hxx`) outlines fine with the C++ regex
// set (shared surface syntax).
bool isCFamilyExt(const QString &ext) {
    return ext == QLatin1String("cpp") || ext == QLatin1String("cc")
        || ext == QLatin1String("cxx") || ext == QLatin1String("c")
        || ext == QLatin1String("h")   || ext == QLatin1String("hpp")
        || ext == QLatin1String("hh")  || ext == QLatin1String("hxx");
}

namespace {

Mode pickModeByExt(const QString &absPath) {
    const QFileInfo fi(absPath);
    if (isCmakeFileName(fi.fileName())) return Mode::Cmake;  // before `.txt` → md
    if (isContainerFileName(fi.fileName())) return Mode::Dockerfile;
    const QString ext = fi.suffix().toLower();
    if (isCFamilyExt(ext)) return Mode::Cpp;
    if (ext == QLatin1String("py"))  return Mode::Py;
    if (ext == QLatin1String("md")   || ext == QLatin1String("markdown") ||
        ext == QLatin1String("txt")) return Mode::Md;
    if (ext == QLatin1String("json")) return Mode::Json;
    if (isGlslExt(ext)) return Mode::Glsl;        // ANTS-3800 shader stages
    if (isShExt(ext))   return Mode::Sh;          // ANTS-4826
    if (isHtmlExt(ext)) return Mode::Html;       // ANTS-4361 / ANTS-4425
    if (isAsmExt(ext))   return Mode::Asm;       // ANTS-6801
    if (isCmakeExt(ext)) return Mode::Cmake;
    if (isYamlExt(ext))  return Mode::Yaml;
    if (isGenericExt(ext)) return Mode::Generic;  // ANTS-2150 brace family
    return Mode::Auto;  // sentinel meaning "unknown" downstream
}

const char *modeToLanguageString(Mode m) {
    switch (m) {
        case Mode::Cpp:     return "cpp";
        case Mode::Py:      return "py";
        case Mode::Md:      return "md";
        case Mode::Json:    return "json";
        case Mode::Generic: return "generic";  // compute() overrides w/ precise name
        case Mode::Html:    return "html";     // ANTS-4361
        case Mode::Glsl:    return "glsl";     // ANTS-3800
        case Mode::Sh:      return "sh";       // ANTS-4826
        case Mode::Asm:     return "asm";      // ANTS-6801
        case Mode::Cmake:   return "cmake";
        case Mode::Yaml:    return "yaml";
        case Mode::Dockerfile: return "dockerfile";  // ANTS-6804
        case Mode::Auto:    return "unknown";
    }
    return "unknown";
}

QString headerCommentMarker(Mode m) {
    switch (m) {
        // NOLINTNEXTLINE(bugprone-branch-clone): deliberate
        case Mode::Cpp:     return QStringLiteral("//");
        case Mode::Generic: return QStringLiteral("//");  // brace family (ANTS-2150)
        case Mode::Html:    return QStringLiteral("<!--"); // ANTS-4361
        case Mode::Glsl:    return QStringLiteral("//");  // ANTS-3800
        case Mode::Sh:      return QStringLiteral("#");   // ANTS-4826
        case Mode::Asm:     return QStringLiteral(";");   // ANTS-6801
        // NOLINTNEXTLINE(bugprone-branch-clone): deliberate
        case Mode::Cmake:   return QStringLiteral("#");
        case Mode::Yaml:    return QStringLiteral("#");
        case Mode::Dockerfile: return QStringLiteral("#");
        case Mode::Py:      return QStringLiteral("#");
        case Mode::Md:      return QStringLiteral("<!--");
        default:            return QString();
    }
}

void appendSymbol(QJsonArray &arr,
                  int line,
                  const char *kind,
                  const QString &name,
                  const QString &signature) {
    QJsonObject s;
    s["line"]      = line;
    s["kind"]      = QString::fromLatin1(kind);
    s["name"]      = name;
    // ANTS-7368 — without the line's indentation: a class member's
    // signature carried its four or eight leading spaces into every reply.
    qsizetype lead = 0;
    while (lead < signature.size() && signature.at(lead).isSpace()) ++lead;
    s["signature"] = signature.mid(lead);
    arr.append(s);
}

QJsonObject errObj(const char *code, const QString &message) {
    QJsonObject o;
    o["ok"]    = false;
    o["error"] = message;
    o["code"]  = QString::fromLatin1(code);
    return o;
}

// Collects symbols up to `maxSymbols`. `seen` counts every match, kept or
// not, so `truncated` and `symbols_dropped` are exact (INV-5).
struct SymbolSink {
    QJsonArray symbols;
    int  maxSymbols = 0;
    int  seen = 0;
    bool truncated = false;

    // A multi-line header passes its START line (where the name sits), not
    // the closing-paren line, so read_region symbol-mode returns the whole
    // definition (ANTS-2148 follow-up).
    void offer(int line, const char *kind, const QString &name,
               const QString &signature) {
        ++seen;
        if (symbols.size() >= maxSymbols) {
            truncated = true;
            return;
        }
        appendSymbol(symbols, line, kind, name, signature);
    }
};

// A binding's `const` symbol. Its own kind, so a caller can tell a data
// binding from a function, and a signature that stops at the `=`: the value
// may be a 95-line template literal, a 40-line dict or a heredoc opener that
// would otherwise ride along in every outline response (ANTS-4090).
// `m` captures the name in group 1 and ends at the `=`.
void offerBinding(SymbolSink &out, int lineNo, const QString &line,
                  const QRegularExpressionMatch &m) {
    out.offer(lineNo, "const", m.captured(1),
              line.left(m.capturedEnd(0)).trimmed() + QStringLiteral(" …"));
}

// header_doc: the file's leading comment block (ANTS-1249-INV-6, INV-9).
struct HeaderDocCollector {
    bool    active = false;
    Mode    mode = Mode::Auto;
    QString marker;          // headerCommentMarker(mode)
    QString doc;
    int     linesEmitted = 0;

    void feed(const QString &line) {
        const QString stripped = line.trimmed();
        bool isComment = false;
        if (mode == Mode::Md) {
            // Markdown: the first line when it is prose (not blank, not a
            // heading), then each following line that opens an HTML
            // comment. Anything else ends the block, a blank first line
            // included, so a prose lead is one line long.
            isComment = stripped.startsWith(QStringLiteral("<!--")) ||
                        (linesEmitted == 0 && !stripped.isEmpty() &&
                         !stripped.startsWith(QLatin1Char('#')));
            if (!isComment) active = false;
        } else if (stripped.isEmpty() && linesEmitted == 0) {
            // Leading blank line — keep scanning.
        } else if (!marker.isEmpty() && stripped.startsWith(marker)) {
            isComment = true;
        } else {
            active = false;
        }
        if (isComment && linesEmitted < kHeaderDocMaxLines) {
            if (!doc.isEmpty()) doc.append(QLatin1Char('\n'));
            doc.append(line);
            ++linesEmitted;
            const QByteArray utf8 = doc.toUtf8();
            if (utf8.size() > kHeaderDocByteCap) {
                // ANTS-1249-INV-9: 2 KiB header_doc cap, in UTF-8 bytes and
                // on a character boundary.
                doc = QString::fromUtf8(Utf8Cut::prefix(utf8, kHeaderDocByteCap));
                doc.append(QChar(0x2026));  // …
                active = false;
            }
        }
        if (linesEmitted >= kHeaderDocMaxLines) active = false;
    }
};

// ANTS-3399 — the qualified member name (`Class::method`, possibly
// `NS::Class::method`) is the last whitespace-delimited token before '('.
// The old heuristic stripped the return type by locating the space before the
// FIRST `::`, which landed INSIDE a namespace-qualified return type
// (`JPH::BodyID Class::method`) — no space precedes that `::`, so the return
// type stayed glued onto the name and broke read_region symbol-mode lookups
// (Vestige feedback, 2/2 hits). rxCppMember's return type may now be multiple
// tokens (ANTS-3433, `unsigned int Class::method`), but the qualified name is
// still the run after the LAST whitespace, so the extraction is unchanged.
QString qualifiedMemberName(const QString &line) {
    const int lparen = line.indexOf(QLatin1Char('('));
    QString name = (lparen > 0) ? line.left(lparen).trimmed() : line;
    int lastWs = -1;
    for (int i = name.size() - 1; i >= 0; --i) {
        if (name.at(i).isSpace()) { lastWs = i; break; }
    }
    if (lastWs >= 0) name = name.mid(lastWs + 1);
    // ANTS-3433 — a `T &Class::method` / `T *Class::method` form glues the
    // ref/ptr onto the name token; strip it so the emitted symbol is the bare
    // `Class::method` read_region wants.
    while (!name.isEmpty() && (name.at(0) == QLatin1Char('&') ||
                              name.at(0) == QLatin1Char('*'))) {
        name = name.mid(1);
    }
    return name;
}

// C++, and GLSL with it. ANTS-3800 — GLSL rides the Cpp extractor rather than
// getting a lane of its own: shader declarations ARE C declarations in shape,
// and a parallel regex set would drift from this one silently.
//
// ANTS-2159 — scope tracking: a function/member symbol is emitted only at file
// or type-body scope, never inside a code body (so a most-vexing-parse local
// or a `case X: return f();` statement is not mistaken for a function); and a
// definition whose return type and/or `{` sit on adjacent lines is still
// found.
struct CppScanner {
    bool glslConstants = false;     // GLSL only: list file-scope `const`s
    int  braceDepth = 0;            // literal/comment-aware net brace depth
    int  funcOpenAtDepth = -1;      // depth a function body opened at; -1 = file/type scope
    bool funcBodyEntered = false;   // the body's opening '{' has been seen
    bool inBlockComment = false;    // block-comment carry for netBraceDelta
    QString rawClose;               // open raw string's closer, ditto
    QString pendingType;            // prior file-scope line that was a bare return type
    // ANTS-2148 follow-up — wrapped-parameter-list collector state. When a
    // function header opens '(' without closing it on the same line, collect
    // continuation lines until the parens balance, then emit at the header's
    // start line so read_region symbol-mode resolves the whole definition.
    bool    inFuncArgs = false;
    int     funcArgParenDepth = 0;  // running '(' - ')' across the wrapped header
    int     funcArgStartLine = 0;   // 1-based line where the name sits
    QString funcArgName;            // captured function name
    QString funcArgSig;             // accumulated header text → signature
    // ANTS-2228 — typedef-struct capture. A `typedef struct TAG { … } ALIAS;`
    // opens here and emits at its START line when the brace balances back,
    // keyed by BOTH the tag and the alias so read_region symbol-mode (and
    // ANTS-2222's aggregate-body slice) resolve either.
    struct PendingTypedef { int startLine{}; QString tag; int depthAtOpen{}; };
    QVector<PendingTypedef> pendingTypedefs;

    void scan(const QString &line, int lineNo, SymbolSink &out) {
        // ANTS-2148 follow-up — one literal/comment-aware pass yields both the
        // brace delta (scope tracking) and the paren delta (the wrapped-
        // parameter-list collector), so inBlockComment toggles exactly once
        // per line.
        int parenDelta  = 0;
        int lastCodeIdx = -1;
        const bool startsInRawString = !rawClose.isEmpty();
        const int braceDelta = netBraceDelta(line, inBlockComment, rawClose,
                                             &parenDelta, &lastCodeIdx);
        // Text inside a raw string declares nothing. A wrapped parameter list
        // still collects it, as part of a default argument.
        if (startsInRawString && !inFuncArgs) {
            trackScope(line, braceDelta, false);
            closeTypedefs(line, out);
            return;
        }
        // ANTS-3735 — the declaration/definition discriminator. A trailing
        // comment must not hide the ';': `extern "C" int f(char* c);  // n`
        // is a DECLARATION, but `line.trimmed().endsWith(';')` reads it as a
        // definition whose body opens later. The scanner then adopted the
        // next `{` it met — an anonymous `namespace {` 12 lines down in
        // DOOM's r_vulkan.cpp — as that function's body and suppressed every
        // func symbol for the 5,742 lines until the namespace closed.
        const bool endsWithSemicolon =
            lastCodeIdx >= 0 && line.at(lastCodeIdx) == QLatin1Char(';');
        // ANTS-3738 — the same `lastCodeIdx`, reused as a comment-stripped
        // view for MATCHING. The three function anchors all end-anchor, so
        // a trailing comment sat in the way of every one of them:
        // rxCppFuncOpen anchors `\s*$`, rxCppFunc needs `[{;]` right after
        // the qualifier run, and rxCppFuncHeaderOpen needs `\([^)]*$` — so
        // `void CreateInstance()   // set up` matched NONE and the symbol
        // vanished. Same family as ANTS-3735 (raw-line matching against a
        // comment-aware brace scan), one site further on. The old-style
        // pair, rxCppNameArgs and rxCppTypeOnly, end-anchor too (ANTS-6628).
        //
        // Deliberately used for matching ONLY. `offer()` is still handed
        // the raw `line`, because `signature` carries the source text
        // including its trailing comment and changing that is an
        // output-shape decision, not a side effect of this fix. The
        // ANTS-3738 test asserts both halves.
        const QString codeLine =
            lastCodeIdx >= 0 ? line.left(lastCodeIdx + 1) : QString();

        const bool opensBody = matchLine(line, codeLine, lineNo, parenDelta,
                                         endsWithSemicolon, out);
        trackScope(line, braceDelta, opensBody);
        closeTypedefs(line, out);
    }

    // ANTS-6628 — a line over kMaxLineBytes skips the regexes
    // (ANTS-1249-INV-8), not the brace count: a `}` on it still closes its
    // body, so a long line cannot hide every later function. netBraceDelta is
    // a linear scan with no regex.
    void scanBracesOnly(const QString &line, SymbolSink &out) {
        const int braceDelta = netBraceDelta(line, inBlockComment, rawClose);
        trackScope(line, braceDelta, false);
        closeTypedefs(QString(), out);
    }

    // The match chain. First hit wins, so order decides the result:
    // a wrapped header's continuation, a GLSL constant, typedef-struct, type/namespace,
    // qualified member-def, gtest, Catch2 TEST_CASE, Catch2 SECTION,
    // ctor/dtor, single-line func, func whose `{` is on the next line,
    // old-style (return type on the prior line),
    // a wrapped header's first line, Qt marker, bare type (recorded as a
    // pending return type for the next line). The func arms are suppressed
    // inside a code body (funcOpenAtDepth >= 0). Returns whether the line is
    // a definition whose body opens, now or on a later '{'.
    bool matchLine(const QString &line, const QString &codeLine, int lineNo,
                   int parenDelta, bool endsWithSemicolon, SymbolSink &out) {
        const bool inFuncBody = (funcOpenAtDepth >= 0);
        const QString prevPendingType = pendingType;
        pendingType.clear();
        QRegularExpressionMatch m;

        if (inFuncArgs) {
            // Folding continuation lines of a wrapped parameter list into the
            // signature until the parens balance; then emit at the header's
            // start line.
            if (!funcArgSig.isEmpty()) funcArgSig += QLatin1Char(' ');
            funcArgSig += line.trimmed();
            funcArgParenDepth += parenDelta;
            if (funcArgParenDepth > 0) return false;
            out.offer(funcArgStartLine, "func", funcArgName,
                      funcArgSig.simplified());
            inFuncArgs = false;
            funcArgSig.clear();
            return !endsWithSemicolon;
        }
        if (glslConstants && braceDepth == 0 && (m = rxGlslConst().match(line)).hasMatch()) {
            offerBinding(out, lineNo, line, m);
            return false;
        }
        if ((m = rxCppTypedefStructOpen().match(line)).hasMatch()) {
            // ANTS-2228 — `typedef struct [TAG] {`. Record the opening; the
            // symbol(s) emit at the matching close line (where the alias
            // lives). `braceDepth` here is the pre-delta scope depth this
            // struct body sits above.
            pendingTypedefs.append({lineNo, m.captured(1), braceDepth});
            return false;
        }
        if ((m = rxCppType().match(line)).hasMatch()) {
            // ANTS-4101 — a namespace is not a class. Games Hub reported a
            // caller filtering on `kind` ("show me the classes in this file")
            // getting the enclosing namespace back as one of them. rxCppType
            // already captures the keyword, so the accurate kind costs
            // nothing. read_region's aggregate test keys off kind=="class" AND
            // the signature keyword, so a namespace still resolves to its
            // declaration only, exactly as before.
            out.offer(lineNo,
                      m.captured(1) == QLatin1String("namespace") ? "namespace"
                                                                  : "class",
                      m.captured(2), line);   // type/namespace body — never code
            return false;
        }
        if (!inFuncBody && rxCppMember().match(line).hasMatch()) {
            out.offer(lineNo, "func", qualifiedMemberName(line), line);
            return !endsWithSemicolon;
        }
        if (!inFuncBody && (m = rxCppGtest().match(codeLine)).hasMatch()) {
            // ANTS-5019 — named Suite.Case, as gtest itself names it, and
            // marked as opening a body so the locals inside stay inside.
            out.offer(lineNo, "func",
                      m.captured(1) + QLatin1Char('.') + m.captured(2), line);
            return true;
        }
        if (!inFuncBody && (m = rxCppCatch2().match(line)).hasMatch()) {
            // ANTS-5349 — opens a body, like a gtest block, so its locals
            // stay inside. Matched on the raw line: the name is a string.
            out.offer(lineNo, "func", m.captured(1), line);
            return true;
        }
        if (inFuncBody && (m = rxCppCatch2Section().match(line)).hasMatch()) {
            // ANTS-5349 — inside the test's body; opens no new one.
            out.offer(lineNo, "section", m.captured(1), line);
            return false;
        }
        if (!inFuncBody && rxCppCtorDtor().match(codeLine).hasMatch()) {
            // ANTS-5021 — `Class::Class(` / `Class::~Class(`, emitted by its
            // qualified name so read_region resolves `~Class` too.
            const int lparen = line.indexOf(QLatin1Char('('));
            out.offer(lineNo, "func", line.left(lparen).trimmed(), line);
            return !endsWithSemicolon;
        }
        if (!inFuncBody && (m = rxCppFunc().match(codeLine)).hasMatch()) {
            out.offer(lineNo, "func", m.captured(2), line);
            return !endsWithSemicolon;
        }
        if (!inFuncBody && (m = rxCppFuncOpen().match(codeLine)).hasMatch()) {
            out.offer(lineNo, "func", m.captured(2), line);   // body '{' next line
            return true;
        }
        if (!inFuncBody && !prevPendingType.isEmpty()
            && (m = rxCppNameArgs().match(codeLine)).hasMatch()) {
            out.offer(lineNo, "func", m.captured(1), line);   // old-style
            return true;
        }
        if (!inFuncBody
            && (m = rxCppFuncHeaderOpen().match(codeLine)).hasMatch()) {
            // ANTS-2148 follow-up — `ReturnType name(` opens a parameter list
            // that does not close on this line. Start collecting; the closing
            // line emits the symbol at funcArgStartLine.
            funcArgName       = m.captured(2);
            funcArgStartLine  = lineNo;
            funcArgSig        = line.trimmed();
            funcArgParenDepth = parenDelta;   // >= 1 by construction
            inFuncArgs        = true;
            return false;
        }
        if ((m = rxCppQt().match(line)).hasMatch()) {
            out.offer(lineNo, "qt", m.captured(1), line);
            return false;
        }
        if (!inFuncBody && rxCppTypeOnly().match(codeLine).hasMatch())
            pendingType = line;               // candidate return type for the next line
        return false;
    }

    // Brace-scope bookkeeping (runs every line). A definition that opens a
    // body records funcOpenAtDepth; the interior stays suppressed until the
    // matching '}' returns the depth to it.
    void trackScope(const QString &line, int braceDelta, bool opensBody) {
        const int before = braceDepth;
        braceDepth += braceDelta;
        if (opensBody && funcOpenAtDepth < 0) {
            if (braceDepth > before) {                   // body opened on this line
                funcOpenAtDepth = before;
                funcBodyEntered = true;
            } else if (!line.contains(QLatin1Char('{'))) {  // await '{' on a later line
                funcOpenAtDepth = before;
                funcBodyEntered = false;
            }
            // else: single-line body ('{' opened and closed) → stay at file scope
        } else if (funcOpenAtDepth >= 0) {
            if (braceDepth > funcOpenAtDepth) funcBodyEntered = true;
            if (funcBodyEntered && braceDepth <= funcOpenAtDepth) {
                funcOpenAtDepth = -1;
                funcBodyEntered = false;
            }
        }
    }

    // ANTS-2228 — close pending typedef-struct(s) whose brace balanced back on
    // this line. Emit at the recorded start line, keyed by the alias (from
    // `} ALIAS;`) and, when distinct, the tag. The signature begins "struct"
    // so resolveSymbol's aggregate-body path (ANTS-2222) reads the FULL body
    // via brace-match.
    void closeTypedefs(const QString &line, SymbolSink &out) {
        while (!pendingTypedefs.isEmpty() &&
               braceDepth <= pendingTypedefs.last().depthAtOpen) {
            const PendingTypedef pt = pendingTypedefs.takeLast();
            const QRegularExpressionMatch cm =
                rxCppTypedefStructClose().match(line);
            const QString alias = cm.hasMatch() ? cm.captured(1) : QString();
            const QString sig = pt.tag.isEmpty()
                ? QStringLiteral("struct")
                : (QStringLiteral("struct ") + pt.tag);
            if (!alias.isEmpty())
                out.offer(pt.startLine, "class", alias, sig);
            if (!pt.tag.isEmpty() && pt.tag != alias)
                out.offer(pt.startLine, "class", pt.tag, sig);
        }
    }
};

// ANTS-3404 — Python class-method qualification. Enclosing classes are
// tracked by indentation so an indented `def` is emitted as `Class.method`
// (read_region symbol-mode can then address it); a top-level def/class stays
// bare.
struct PyScanner {
    // Each entry = (indent width, dotted class-name prefix so far). Nested
    // classes chain (`Outer.Inner`).
    QVector<QPair<int, QString>> classStack;

    void scan(const QString &line, int lineNo, SymbolSink &out) {
        QRegularExpressionMatch m = rxPy().match(line);
        if (m.hasMatch()) {
            const int indent      = m.captured(1).size();
            const QString keyword = m.captured(3);
            const QString name    = m.captured(4);
            // Dedent: drop any enclosing class we've left. A sibling/outer def
            // or class at ≤ the class's indent is no longer inside it.
            while (!classStack.isEmpty() && classStack.last().first >= indent)
                classStack.removeLast();
            const QString prefix = classStack.isEmpty()
                ? QString()
                : classStack.last().second + QLatin1Char('.');
            const QString qualified = prefix + name;
            if (keyword == QLatin1String("class")) {
                out.offer(lineNo, "class", qualified, line);
                // A method (def at deeper indent) belongs to this class.
                classStack.append(qMakePair(indent, qualified));
            } else {
                out.offer(lineNo, "func", qualified, line);
            }
            return;
        }
        // ANTS-4379 — a module-level constant. Only at column 0, and only
        // outside any class body still on the stack (a top-level assignment
        // after a class has ended is a constant; one inside it is a class
        // attribute).
        const QRegularExpressionMatch cm = rxPyConst().match(line);
        if (cm.hasMatch()) {
            classStack.clear();   // column 0 ⟹ outside every class
            offerBinding(out, lineNo, line, cm);
        }
    }
};

// Markdown headings.
struct MdScanner {
    int maxHeadingLevel = 0;               // ANTS-4396; 0 = no filter
    QHash<int, int> *levelByLine = nullptr;  // heading depth per line, for sizes
    // ANTS-4722 — fence state. Null when outside a fenced block, else the
    // fence character (backtick or tilde) that opened the one we are in.
    QChar fenceChar;
    int   fenceRun = 0;  // ANTS-4820 — the open fence's run length

    void scan(const QString &line, int lineNo, SymbolSink &out) {
        // ANTS-4520 — a heading inside a blockquote is a heading. A plan
        // file whose run-state blocks are `> ## You are here` /
        // `> ## Previously` outlined to the plain headings only, so the
        // blocks a session is told to read FIRST were invisible in the one
        // call meant to answer "what is in this file?". The `>` does not
        // change the depth, so the ANTS-4396 filter treats it as a `##`.
        //
        // ANTS-4722 — fenced code is not document structure. Without this
        // guard a `# src/pkg/mod.py` label at column 0 inside a ```python
        // block is emitted as a level-1 heading, and the SIZING is the
        // damage rather than the phantom row: sizes:true scopes a
        // heading's extent to the next same-or-higher heading, so a
        // level-1 phantom in a document whose real sections are `##`
        // absorbs everything below it to EOF and every real section reads
        // as its child, with its own size wrong. max_heading_level is no
        // escape — the phantom is level 1, and any real filter keeps
        // level 1. Labelling a fenced source listing with a path comment
        // is an ordinary shape in a technical spec, not an edge case.
        //
        // Measured against the blockquote strip, like the heading match
        // below, so a fenced block quoted inside a `>` is tracked too.
        const QString mdLine = MarkdownScan::stripBlockquote(line);
        int openerRun = 0;
        const QChar opener = MarkdownScan::fenceOpenerChar(mdLine, 3, &openerRun);
        if (!fenceChar.isNull()) {
            // Inside a fence. CommonMark § 4.5 closes one on a line opening
            // with the same fence character in a run AT LEAST AS LONG as the
            // opener; either way nothing in here is a heading, the closing
            // line included.
            // ANTS-4820 — the length half was missing, and the comment above
            // used to state the rule without it, so a ``` line ended a ````
            // block and its sample headings became real.
            if (MarkdownScan::fenceCloses(mdLine, fenceChar, fenceRun)) {
                fenceChar = QChar();
                fenceRun  = 0;
            }
            return;
        }
        if (!opener.isNull()) {
            fenceChar = opener;
            fenceRun  = openerRun;
            return;
        }
        // ANTS-7190 — the shared CommonMark rule; an empty heading names nothing.
        const MarkdownScan::AtxHeading h = MarkdownScan::atxHeading(mdLine);
        if (h.level == 0 || h.text.isEmpty()) return;
        const int level = h.level;
        if (levelByLine) levelByLine->insert(lineNo, level);
        // ANTS-4396 — the depth filter. Applied at OFFER time rather than as
        // a post-pass, so a filtered outline is not silently competing with
        // maxSymbols for the same budget: dropping the `###` noise must free
        // room for the `##` headings further down the file, which is the
        // whole point on an append-only log.
        if (maxHeadingLevel <= 0 || level <= maxHeadingLevel)
            out.offer(lineNo, "heading", h.text, line);
    }
};

// ANTS-4361 — LANDMARKS, deliberately not a DOM parse. Scoping to landmarks is
// what keeps this out of the tar pit of parsing HTML properly, and it is
// enough: the questions a caller has about a single-file page are "where does
// the script start", "where is the style block", "where is the element I am
// editing".
//
// The valuable half is the JS, and it is nearly free — the brace family this
// outliner already parses well is exactly what is inside a <script>, so the
// brace-family regexes run over those lines. Only the file's extension ever
// routed it to the fallback.
void scanGenericLine(const QString &line, int lineNo, SymbolSink &out);

struct HtmlScanner {
    bool inScript   = false;
    bool scriptIsJs = true;

    void scan(const QString &line, int lineNo, SymbolSink &out) {
        const QString lower = line.toLower();
        if (lower.contains(QStringLiteral("<script"))) {
            inScript = !lower.contains(QStringLiteral("</script"));
            // A `type=` that is not JavaScript (application/json,
            // text/template) must NOT be handed to the brace parser — its
            // contents are data, and a JSON blob would emit noise.
            scriptIsJs =
                !lower.contains(QStringLiteral("type=\"application/json\"")) &&
                !lower.contains(QStringLiteral("type=\"text/template\""));
            out.offer(lineNo, "region", QStringLiteral("<script>"), line.trimmed());
        } else if (lower.contains(QStringLiteral("</script"))) {
            inScript = false;
        } else if (lower.contains(QStringLiteral("<style"))) {
            out.offer(lineNo, "region", QStringLiteral("<style>"), line.trimmed());
        } else if (inScript && scriptIsJs) {
            scanGenericLine(line, lineNo, out);   // ANTS-5992 — the same rules
        } else {
            // Every element carrying an `id=` is an anchor a caller can
            // navigate to — outside a script, where an `id:` in JS would be a
            // property name rather than a landmark.
            const QRegularExpressionMatch idm = rxHtmlId().match(line);
            if (idm.hasMatch())
                out.offer(lineNo, "anchor", idm.captured(1), line.trimmed());
        }
    }
};

// ANTS-4826 — shell landmarks, not a parse. Functions first, because a
// `name() {` line also matches nothing in the binding rule and the order
// costs nothing; then top-level constants, which is where a script's paths,
// versions and directories are declared.
void scanShLine(const QString &line, int lineNo, SymbolSink &out) {
    QRegularExpressionMatch m = rxShFunc().match(line);
    // NOLINTNEXTLINE(bugprone-branch-clone): deliberate
    if (m.hasMatch()) {
        out.offer(lineNo, "func", m.captured(1), line);
    } else if ((m = rxShFuncKeyword().match(line)).hasMatch()) {
        out.offer(lineNo, "func", m.captured(1), line);
    } else if ((m = rxShBinding().match(line)).hasMatch()) {
        offerBinding(out, lineNo, line, m);
    }
}

// ANTS-6801, ANTS-6804 — the NASM, CMake, YAML and Dockerfile landmarks below. Captures name=group1.
QRegularExpression landmark(const char *pattern, bool caseless) {
    return cppre::optimized(QString::fromLatin1(pattern),
                            caseless ? QRegularExpression::CaseInsensitiveOption
                                     : QRegularExpression::NoPatternOption);
}

// NASM: a `%macro`, an `equ` constant, a global label. A label must start in
// column 0 and end in `:`; a local `.label` belongs to the label above it.
void scanAsmLine(const QString &line, int lineNo, SymbolSink &out) {
    static const QRegularExpression macro =
        landmark(R"(^\s*%i?macro\s+([A-Za-z_?@$][\w$#@~?.]*))", true);
    static const QRegularExpression equ =
        landmark(R"(^([A-Za-z_?@$][\w$#@~?.]*):?\s+equ\b)", true);
    static const QRegularExpression label =
        landmark(R"(^([A-Za-z_?@$][\w$#@~?.]*):)", false);
    QRegularExpressionMatch m;
    // NOLINTNEXTLINE(bugprone-branch-clone): deliberate
    if ((m = macro.match(line)).hasMatch())      out.offer(lineNo, "func", m.captured(1), line);
    else if ((m = equ.match(line)).hasMatch())   out.offer(lineNo, "const", m.captured(1), line);
    else if ((m = label.match(line)).hasMatch()) out.offer(lineNo, "func", m.captured(1), line);
}

// CMake commands ignore letter case. A target named by a variable is skipped:
// its name is not in the file.
void scanCmakeLine(const QString &line, int lineNo, SymbolSink &out) {
    static const QRegularExpression func =
        landmark(R"(^\s*(?:function|macro)\s*\(\s*([A-Za-z_][\w.+-]*))", true);
    static const QRegularExpression target = landmark(
        R"(^\s*add_(?:executable|library|custom_target)\s*\(\s*([A-Za-z_][\w.+-]*))", true);
    QRegularExpressionMatch m;
    if ((m = func.match(line)).hasMatch())        out.offer(lineNo, "func", m.captured(1), line);
    else if ((m = target.match(line)).hasMatch()) out.offer(lineNo, "type", m.captured(1), line);
}

// YAML: the top-level keys, which are a workflow's or a config's sections.
void scanYamlLine(const QString &line, int lineNo, SymbolSink &out) {
    static const QRegularExpression key = landmark(R"(^([A-Za-z_][\w.-]*)\s*:(?:\s|$))", false);
    const QRegularExpressionMatch m = key.match(line);
    if (m.hasMatch()) out.offer(lineNo, "const", m.captured(1), line);
}

// A Dockerfile: each stage, by its AS name or else its image, and the
// ENTRYPOINT. A heredoc's body is skipped: it is another language.
struct DockerfileScanner {
    void scan(const QString &line, int lineNo, SymbolSink &out);

private:
    QStringList m_heredocs;   // the end words still to come, in order
};

void DockerfileScanner::scan(const QString &line, int lineNo, SymbolSink &out) {
    if (!m_heredocs.isEmpty()) {
        // `<<-` lets tabs stand before the end word.
        const bool tabs = m_heredocs.first().startsWith(QLatin1Char('-'));
        qsizetype at = 0;
        while (tabs && at < line.size() && line.at(at) == QLatin1Char('\t')) ++at;
        if (line.mid(at) == m_heredocs.first().mid(tabs ? 1 : 0)) m_heredocs.removeFirst();
        return;
    }
    if (line.trimmed().startsWith(QLatin1Char('#'))) return;
    static const QRegularExpression heredoc(QStringLiteral(R"((?<!<)<<(-?)(["']?)([A-Za-z_]\w*)\2)"));
    for (auto it = heredoc.globalMatch(line); it.hasNext();) {
        const QRegularExpressionMatch h = it.next();
        m_heredocs << h.captured(1) + h.captured(3);
    }
    static const QRegularExpression from =
        landmark(R"(^\s*FROM\s+(?:--\S+\s+)*(\S+)(?:\s+AS\s+(\S+))?\s*$)", true);
    static const QRegularExpression entry = landmark(R"(^\s*ENTRYPOINT\b)", true);
    const QRegularExpressionMatch m = from.match(line);
    if (m.hasMatch())
        out.offer(lineNo, "type", m.captured(m.capturedStart(2) >= 0 ? 2 : 1), line);
    else if (entry.match(line).hasMatch())
        out.offer(lineNo, "const", QStringLiteral("ENTRYPOINT"), line);
}

// The brace family. Try the typed-function form, then keyword decl, then
// C-style method, then arrow assignment, then binding; first hit wins
// (ANTS-2150). ANTS-4902 puts the typed form first: on `function bool Foo(`
// rule (1) MATCHES and captures the return type, so ordering is what decides
// the name rather than which rule fires.
void scanGenericLine(const QString &line, int lineNo, SymbolSink &out) {
    QRegularExpressionMatch m = rxGenericFunctionTyped().match(line);
    // NOLINTNEXTLINE(bugprone-branch-clone): deliberate
    if (m.hasMatch()) {
        out.offer(lineNo, "func", m.captured(1), line);
    } else if ((m = rxGenericDecl().match(line)).hasMatch()) {
        const QString kw = m.captured(1);
        const char *kind =
            (kw == QLatin1String("fn")  || kw == QLatin1String("fun") ||
             kw == QLatin1String("func")|| kw == QLatin1String("function") ||
             kw == QLatin1String("def")) ? "func"
            : (kw == QLatin1String("type") || kw == QLatin1String("module") ||
               kw == QLatin1String("namespace")) ? "type"
            : "class";
        out.offer(lineNo, kind, m.captured(2), line);
    } else if ((m = rxGenericMethod().match(line)).hasMatch()) {
        out.offer(lineNo, "func", m.captured(1), line);
    } else if ((m = rxGenericArrow().match(line)).hasMatch()) {
        out.offer(lineNo, "func", m.captured(1), line);
    } else if ((m = rxGenericBinding().match(line)).hasMatch()) {
        offerBinding(out, lineNo, line, m);
    }
}

// ANTS-4384 — per-symbol extents (`lines`, `bytes`). lineStart[i] is the byte
// offset of line i+1, with a sentinel at the end. levelAt gives heading depth
// in md mode; every other mode is flat, so its symbols are siblings and each
// runs to the next.
//
// Computed in DOCUMENT order, not array order: a symbol can be appended out
// of order (a typedef-struct emits at its START line only once its brace
// balances, by which point later symbols are already in the array), and
// array order would then hand it a negative or whole-file span.
void addExtents(QJsonArray &symbols, const QVector<qint64> &lineStart,
                const QHash<int, int> &mdLevelByLine, int totalLines,
                bool truncated) {
    QVector<QPair<int, int>> order;   // (start line, index into symbols)
    order.reserve(symbols.size());
    for (int i = 0; i < symbols.size(); ++i)
        order.append({symbols.at(i).toObject().value("line").toInt(), i});
    std::stable_sort(order.begin(), order.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });

    const auto levelAt = [&](int line) { return mdLevelByLine.value(line, 1); };
    for (int k = 0; k < order.size(); ++k) {
        const int startLine = order.at(k).first;
        if (startLine < 1 || startLine > totalLines) continue;
        const int level = levelAt(startLine);
        int endLine = totalLines;              // inclusive; EOF by default
        for (int j = k + 1; j < order.size(); ++j) {
            const int nextLine = order.at(j).first;
            if (nextLine <= startLine) continue;   // same-line siblings
            if (levelAt(nextLine) <= level) { endLine = nextLine - 1; break; }
        }
        // ANTS-4374's invariant — a number is only emitted where the walk
        // actually saw the end of the range. `truncated` means symbols were
        // dropped from the tail, so the last retained symbol's extent would
        // silently absorb everything the cap hid.
        if (truncated && k == order.size() - 1) continue;
        if (endLine < startLine) continue;
        QJsonObject s = symbols.at(order.at(k).second).toObject();
        s["lines"] = endLine - startLine + 1;
        s["bytes"] = static_cast<double>(lineStart.at(endLine) -
                                         lineStart.at(startLine - 1));
        symbols[order.at(k).second] = s;
    }
}

}  // namespace

Mode parseMode(const QString &s) {
    if (s.isEmpty() || s == QLatin1String("auto")) return Mode::Auto;
    if (s == QLatin1String("cpp"))  return Mode::Cpp;
    if (s == QLatin1String("py"))   return Mode::Py;
    if (s == QLatin1String("md"))   return Mode::Md;
    if (s == QLatin1String("html")) return Mode::Html;   // ANTS-4361
    if (s == QLatin1String("json")) return Mode::Json;
    if (s == QLatin1String("generic")) return Mode::Generic;
    if (s == QLatin1String("glsl")) return Mode::Glsl;   // ANTS-3800
    if (s == QLatin1String("sh"))   return Mode::Sh;     // ANTS-4826
    if (s == QLatin1String("asm"))   return Mode::Asm;   // ANTS-6801
    if (s == QLatin1String("cmake")) return Mode::Cmake;
    if (s == QLatin1String("yaml"))  return Mode::Yaml;
    if (s == QLatin1String("dockerfile")) return Mode::Dockerfile;
    return Mode::Auto;
}

QJsonObject compute(const QString &absPath,
                    Mode mode,
                    bool includeDocComment,
                    int maxSymbols,
                    bool withSizes,
                    int maxHeadingLevel,
                    const QString &containRoot) {
    if (maxSymbols <= 0)            maxSymbols = 200;
    if (maxSymbols > kMaxSymbolsCap) maxSymbols = kMaxSymbolsCap;

    // ANTS-1249-INV-2: existence + access check. The path-escape
    // guard lives at the call site (cmdFileOutline) so this function
    // can be unit-tested without a project-root harness.
    QFile f(absPath);
    if (!f.exists()) {
        return errObj("not_found",
            QStringLiteral("file_outline: \"%1\" does not exist").arg(absPath));
    }
    // Not Text mode: it drops the `\r` of each `\r\n`, so total_bytes and the
    // sizes would undercount a CRLF file. The read loop strips `\r` itself.
    const bool opened = containRoot.isEmpty()
        ? f.open(QIODevice::ReadOnly)
        : PathValidation::openInsideProject(f, containRoot, absPath);
    if (!opened) {
        return errObj("not_found",
            QStringLiteral("file_outline: cannot open \"%1\"").arg(absPath));
    }

    // Resolve effective mode (auto → ext-based).
    Mode effective = (mode == Mode::Auto) ? pickModeByExt(absPath) : mode;
    // ANTS-4826 — a shell script is routinely EXTENSIONLESS (a git hook, a
    // launcher, a CI gate), and those are the files a session most wants
    // outlined. The extension is the only signal pickModeByExt has, so when it
    // has said nothing, ask the file: a shebang is its own declaration of its
    // language. Only an interpreter with a lane here promotes (ANTS-6352 added
    // Python) — firing on the mere presence of `#!` would run an extensionless
    // Perl file through a scanner written for another language.
    if (effective == Mode::Auto) {
        const QByteArray firstLine = f.readLine(256);
        if (isShShebang(firstLine)) effective = Mode::Sh;
        else if (isPythonShebang(firstLine)) effective = Mode::Py;
        else if (QFileInfo(absPath).suffix().toLower() == QLatin1String("spec")) {
            f.seek(0);
            if (isPyInstallerSpec(f.read(kSpecSniffBytes))) effective = Mode::Py;
        }
    }
    f.seek(0);
    // Mode::Auto still here = unknown extension; treat as "unknown".
    const bool isUnknown = (effective == Mode::Auto);

    SymbolSink sink;
    sink.maxSymbols = maxSymbols;
    HeaderDocCollector header;   // ANTS-1249-INV-6: header_doc starts empty (not null)
    header.active = includeDocComment && !isUnknown && effective != Mode::Json;
    header.mode   = effective;
    header.marker = headerCommentMarker(effective);
    int totalLines = 0;
    qint64 totalBytes = 0;
    // ANTS-4384 — sizing state, filled only when asked for: each line's byte
    // offset, and heading depth for md, the one mode that has levels.
    QVector<qint64> lineStart;
    QHash<int, int> mdLevelByLine;

    // One scanner per mode, each owning its own state.
    CppScanner  cpp;
    cpp.glslConstants = effective == Mode::Glsl;
    PyScanner   py;
    MdScanner   md;
    md.maxHeadingLevel = maxHeadingLevel;
    md.levelByLine     = withSizes ? &mdLevelByLine : nullptr;
    HtmlScanner html;
    DockerfileScanner dockerfile;

    const bool braceScan = effective == Mode::Cpp || effective == Mode::Glsl;
    QByteArray readScratch;
    bool lineWasCut = false;
    // ANTS-7285 — a line longer than the 4 KiB kept below still has its
    // braces counted: the cut hands each piece, head first, to the brace
    // scan, one piece at a time, so the line is never held whole. A string
    // literal split across two pieces can miscount there.
    const auto scanCutPiece = [&](const QByteArray &piece) {
        lineWasCut = true;
        QByteArray body = piece;
        while (!body.isEmpty() && (body.back() == '\n' || body.back() == '\r')) body.chop(1);
        cpp.scanBracesOnly(QString::fromUtf8(body), sink);
    };
    while (!f.atEnd()) {
        // ANTS-5103 — bounded: 4 KiB covers the 2 KiB header_doc cap and
        // the 1 KiB regex-skip test below; the byte count stays exact.
        qint64 rawBytes = 0;
        lineWasCut = false;
        const QByteArray rawLine = BoundedReadLine::readKeep(
            f, 4096, readScratch, &rawBytes,
            braceScan ? std::function<void(const QByteArray &)>(scanCutPiece) : nullptr);
        if (withSizes) lineStart.append(totalBytes);
        totalBytes += rawBytes;
        ++totalLines;

        // Strip CRLF / LF for matching but keep the raw byte count. Leading
        // spaces stay: rxPyConst, rxShFunc, rxShBinding and rxGenericBinding
        // read column 0 as "top level".
        QByteArray withoutEol = rawLine;
        while (!withoutEol.isEmpty() &&
               (withoutEol.back() == '\n' || withoutEol.back() == '\r')) {
            withoutEol.chop(1);
        }

        // Header doc collector — runs only for the leading comment block.
        if (header.active) header.feed(QString::fromUtf8(withoutEol));

        // ANTS-1249-INV-8: skip regex scan on lines exceeding the
        // per-line byte cap (catastrophic-backtracking guard).
        if (withoutEol.size() > kMaxLineBytes) {
            if (braceScan && !lineWasCut)
                cpp.scanBracesOnly(QString::fromUtf8(withoutEol), sink);
            continue;
        }
        if (isUnknown) continue;

        const QString line = QString::fromUtf8(withoutEol);
        switch (effective) {
        case Mode::Cpp:
        case Mode::Glsl:    cpp.scan(line, totalLines, sink);           break;
        case Mode::Py:      py.scan(line, totalLines, sink);            break;
        case Mode::Md:      md.scan(line, totalLines, sink);            break;
        case Mode::Html:    html.scan(line, totalLines, sink);          break;
        case Mode::Sh:      scanShLine(line, totalLines, sink);         break;
        case Mode::Asm:     scanAsmLine(line, totalLines, sink);        break;
        case Mode::Cmake:   scanCmakeLine(line, totalLines, sink);      break;
        case Mode::Yaml:    scanYamlLine(line, totalLines, sink);       break;
        case Mode::Dockerfile: dockerfile.scan(line, totalLines, sink); break;
        case Mode::Generic: scanGenericLine(line, totalLines, sink);    break;
        case Mode::Auto:
        case Mode::Json:                                                break;
        }
    }
    f.close();

    // ANTS-2150 — report the precise brace-family language (rust/go/typescript…)
    // rather than the shared "generic" mode name.
    QString languageStr = QString::fromLatin1(modeToLanguageString(effective));
    if (effective == Mode::Generic) {
        const QString precise = genericLangName(QFileInfo(absPath).suffix().toLower());
        if (!precise.isEmpty()) languageStr = precise;
    }

    if (withSizes && !sink.symbols.isEmpty()) {
        lineStart.append(totalBytes);   // sentinel: start of the line past EOF
        addExtents(sink.symbols, lineStart, mdLevelByLine, totalLines,
                   sink.truncated);
    }

    QJsonObject out;
    out["ok"]          = true;
    out["path"]        = absPath;
    out["language"]    = languageStr;
    out["header_doc"]  = header.doc;
    out["symbols"]     = sink.symbols;
    out["truncated"]   = sink.truncated;
    // ANTS-4472's sibling, ANTS-4469 — a bare `truncated:true` cannot tell a
    // caller whether it missed one symbol or four hundred, which is exactly
    // the fact that decides whether to re-call with a raised cap or accept the
    // outline as effectively complete. The asymmetry was inside this one verb:
    // the max_bytes path already emits `symbols_dropped` (ANTS-1293) and
    // `filter` already emits symbols_considered / symbols_filtered_out
    // (ANTS-4374), leaving max_symbols as the only narrowing mechanism of the
    // three reporting no number — and the only one with a non-zero DEFAULT
    // (200), so also the one most likely to fire unasked. `seen` is
    // incremented on every regex match whether or not the symbol was kept, so
    // the count is exact rather than an estimate; the field name is reused
    // from the max_bytes path deliberately, so one caller branch handles both.
    if (sink.truncated)
        out["symbols_dropped"] = sink.seen - sink.symbols.size();
    out["total_bytes"] = static_cast<double>(totalBytes);
    out["total_lines"] = totalLines;
    // ANTS-4366 — "this file genuinely has no top-level symbols" and "the
    // outliner could not read this file" were byte-identical replies, which is
    // what turned a parser gap into a silently wrong answer: a caller
    // reasonably concluded a 1935-line file had no functions. Emit a truthy
    // marker on the second case only. Truthy on purpose — `compact:true` drops
    // an empty `symbols` array entirely, so the ABSENCE of symbols cannot
    // carry the signal, and a `false` would be dropped too.
    //
    // Deliberately narrow: a recognised language AND a non-trivial file. An
    // unknown extension already reports `language:"unknown"`, and a 3-line
    // header stub having no symbols is not evidence of anything.
    if (sink.symbols.isEmpty() && totalLines > 10
        && languageStr != QLatin1String("unknown")
        && !languageStr.isEmpty()) {
        out["parse_empty"] = true;
        out["hint"] = QStringLiteral(
            "no symbol matched in a recognised %1 file of %2 lines — this is "
            "the outliner finding nothing, which reads the same as a file that "
            "has nothing. If the file plainly declares symbols, it is a parser "
            "gap worth reporting.").arg(languageStr).arg(totalLines);
    }
    return out;
}

}  // namespace FileOutline
