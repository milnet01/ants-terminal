// Feature-conformance test for ANTS-2159 — the file_outline C++ scanner's
// scope-awareness + multi-line signature handling. Drives the pure
// FileOutline::compute against QTemporaryDir fixtures. See spec.md +
// docs/specs / ROADMAP ANTS-2159.
//
// Two coupled defects this locks against:
//   (a) FALSE POSITIVE — `Type name(expr);` locals and `case X: return f();`
//       statements (both inside a function body) tagged kind:func.
//   (b) FALSE NEGATIVE — id-Software / GNU style `void\nName(args)\n{` with
//       the return type on the previous line never matched.

#include "../../_support/expect.h"
#include "fileoutline.h"

#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

ANTS_TEST_SCOPE();

namespace {

QString writeCpp(const QTemporaryDir &dir, const QString &body) {
    const QString path = QFileInfo(dir.path()).canonicalFilePath() + "/f.cpp";
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(body.toUtf8());
    f.close();
    return path;
}

QStringList funcNames(const QString &path) {
    const QJsonObject out =
        FileOutline::compute(path, FileOutline::Mode::Cpp, false, 1000);
    QStringList names;
    for (const QJsonValue &v : out.value(QStringLiteral("symbols")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("kind")).toString() == QLatin1String("func"))
            names << o.value(QStringLiteral("name")).toString();
    }
    return names;
}

}  // namespace

// INV-1 — a most-vexing-parse local `Type name(arg);` inside a function body
// is NOT tagged as a function; the enclosing function still is.
TEST(FileOutlineCppScanner, LocalVarNotTaggedFunc) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "int alpha(const QString &absPath) {\n"
        "    QFile f(absPath);\n"
        "    return 0;\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("alpha")));
    EXPECT_FALSE(fns.contains(QStringLiteral("f")));   // the local, not a func
}

// INV-2 — a statement line after a case-label (`case X: return helper(...)`)
// inside a function body is NOT tagged as a function.
TEST(FileOutlineCppScanner, CaseLabelStatementNotTaggedFunc) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "const char *commentFor(int mode) {\n"
        "    switch (mode) {\n"
        "    case 1: return helper(mode);\n"
        "    }\n"
        "    return \"\";\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("commentFor")));
    EXPECT_FALSE(fns.contains(QStringLiteral("helper")));
}

// INV-3 — an old-style definition with the return type on the previous line
// (`void\nMyOldFunc(int a)\n{`) IS detected.
TEST(FileOutlineCppScanner, OldStyleReturnTypeOnPrevLineDetected) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "void\n"
        "MyOldFunc(int a)\n"
        "{\n"
        "    (void)a;\n"
        "}\n"));
    EXPECT_TRUE(funcNames(path).contains(QStringLiteral("MyOldFunc")));
}

// INV-4 — brace-on-next-line definition (return type same line, body next)
// is detected; and a local inside it is not.
TEST(FileOutlineCppScanner, BraceOnNextLineDef) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "int beta(int n)\n"
        "{\n"
        "    Helper h(n);\n"
        "    return h.v;\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("beta")));
    EXPECT_FALSE(fns.contains(QStringLiteral("h")));
}

// INV-5 — positive controls still work: a same-line free function, a
// qualified member definition, and a class-member declaration.
TEST(FileOutlineCppScanner, PositiveControlsStillDetected) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "int alpha() { return 1; }\n"
        "void Foo::bar(int x) {\n"
        "    int y = x;\n"
        "    (void)y;\n"
        "}\n"
        "class Widget {\n"
        "    void doThing(int z);\n"
        "};\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("alpha")));
    EXPECT_TRUE(fns.contains(QStringLiteral("Foo::bar")));
    EXPECT_TRUE(fns.contains(QStringLiteral("doThing")));   // member decl in class body
}

// INV-7 — braces inside a raw-string literal (a regex, as this codebase
// uses heavily) must not stick the brace counter: a function defined AFTER
// such a body is still found.
TEST(FileOutlineCppScanner, RawStringBracesDoNotStickScope) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "void withRawRegex() {\n"
        "    const char *p = R\"(^(a|b){1,6}\\s*[{}])\";\n"
        "    (void)p;\n"
        "}\n"
        "int afterRaw() { return 0; }\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("withRawRegex")));
    EXPECT_TRUE(fns.contains(QStringLiteral("afterRaw")));   // not lost to brace drift
}

// INV-6 — a function declaration (prototype, ends in ';') at file scope is
// detected AND does not open a body (so a following local-looking line at
// file scope is still scanned, not suppressed).
TEST(FileOutlineCppScanner, PrototypeDoesNotOpenBody) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "int proto(int a);\n"
        "int gamma() { return 0; }\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("proto")));
    EXPECT_TRUE(fns.contains(QStringLiteral("gamma")));
}

// INV-8 (ANTS-3351) — an `extern "C"` linkage-specifier prefix on a function
// definition must not hide it: the `"C"` string literal was breaking the
// return-type match, so the whole function went undetected and its interior
// most-vexing-parse locals leaked as file-scope funcs. Reproduces DOOM's
// r_vulkan.cpp:108/141 (`RB_VulkanProbe` + `devs`/`exts`).
TEST(FileOutlineCppScanner, ExternCLinkageFunctionDetected) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "extern \"C\" int RB_VulkanProbe(void)\n"
        "{\n"
        "    uint32_t ndev = 0;\n"
        "    std::vector<VkPhysicalDevice> devs(ndev);\n"
        "    (void)devs;\n"
        "    return 0;\n"
        "}\n"
        "extern \"C\" void RB_Vulkan_Init(void)\n"
        "{\n"
        "    std::vector<int> exts(4);\n"
        "    (void)exts;\n"
        "}\n"
        "extern \"C++\" void RB_Cpp_Init(void)\n"
        "{\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("RB_VulkanProbe")));
    EXPECT_TRUE(fns.contains(QStringLiteral("RB_Vulkan_Init")));
    EXPECT_TRUE(fns.contains(QStringLiteral("RB_Cpp_Init")));
    EXPECT_FALSE(fns.contains(QStringLiteral("devs")));   // MVP local, not a func
    EXPECT_FALSE(fns.contains(QStringLiteral("exts")));   // MVP local, not a func
}

// INV-9 (ANTS-3412 defect a) — a method whose parameter type carries an
// EMPTY inner paren pair (`std::function<void()>`) must still be detected.
// The `\([^)]*\)` arg matcher closed on the FIRST ')' — the inner `void()`
// ended the arg list early, then the trailing `>` broke the `[{;]`/`$`
// tail, so the whole line failed to match. A populated inner list
// (`std::function<void(uint32_t,uint32_t)>`) hit the same truncation.
// Vestige's job_system.h: submit / runOnMainThread went missing.
TEST(FileOutlineCppScanner, FunctionalParamEmptyInnerParens) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "void submit(std::function<void()> job) {\n"
        "    job();\n"
        "}\n"
        "void runOnMainThread(std::function<void(uint32_t,uint32_t)> cb);\n"
        "int plain(int n) { return n; }\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("submit")));
    EXPECT_TRUE(fns.contains(QStringLiteral("runOnMainThread")));
    EXPECT_TRUE(fns.contains(QStringLiteral("plain")));   // positive control
}

// INV-10 (ANTS-3412 defect b) — a one-line inline accessor with a trailing
// cv/ref/noexcept qualifier between ')' and '{' (`T f() const { ... }`)
// must be detected. The `\)\s*[{;]` tail forbade any qualifier, so const
// accessors were silently dropped. Vestige's workerCount / isSynchronous.
TEST(FileOutlineCppScanner, InlineConstAccessorDetected) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "int workerCount() const { return n_; }\n"
        "bool isSynchronous() const noexcept { return sync_; }\n"
        "int mutableOne() { return 1; }\n"));   // positive control (no qualifier)
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("workerCount")));
    EXPECT_TRUE(fns.contains(QStringLiteral("isSynchronous")));
    EXPECT_TRUE(fns.contains(QStringLiteral("mutableOne")));
}

// INV-11 (ANTS-3433) — an out-of-line member definition whose return type is
// a two-word builtin (`unsigned int`, `long long`, `unsigned char`) or a
// `const T&` — with the ref glued to EITHER the type or the name — must be
// detected and emitted as the bare qualified `Class::method` (so read_region
// symbol-mode resolves it). The old single-token return-type regex dropped
// every one of these. Vestige feedback (2026-07-04).
TEST(FileOutlineCppScanner, TwoWordReturnTypeMemberDetected) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "unsigned int Grid::cellCount(int row) const {\n"
        "    return row;\n"
        "}\n"
        "long long Grid::checksum() {\n"
        "    return 0;\n"
        "}\n"
        "unsigned char Grid::flags() const { return 0; }\n"
        "const std::string& Grid::name() const { return name_; }\n"
        "std::string &Grid::mutableName() { return name_; }\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("Grid::cellCount")));
    EXPECT_TRUE(fns.contains(QStringLiteral("Grid::checksum")));
    EXPECT_TRUE(fns.contains(QStringLiteral("Grid::flags")));
    EXPECT_TRUE(fns.contains(QStringLiteral("Grid::name")));       // & glued to type
    EXPECT_TRUE(fns.contains(QStringLiteral("Grid::mutableName")));  // & glued to name
}

// INV-12 (ANTS-3735) — a DECLARATION whose ';' is followed by a trailing
// comment must not be read as a definition that opens a body. The terminator
// test ran on the raw line, so `int f(char* c);   // note` did not "end with
// ';'"; the scanner set funcOpenAtDepth awaiting a '{' and then adopted the
// next brace it met — an anonymous `namespace {` — as that function's body.
// Because clearing the latch requires the depth to first EXCEED the recorded
// depth and then return to it, a namespace brace never releases it: every
// func symbol is suppressed until the namespace closes. In DOOM's
// r_vulkan.cpp that swallowed 5,742 lines (~30 functions), and
// workspace_search enclosing_symbol then attributed every match in that span
// to the last emitted symbol, the struct VulkanState. DOOM feedback
// (2026-07-30).
TEST(FileOutlineCppScanner, TrailingCommentDeclDoesNotOpenBody) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "extern \"C\" int M_CheckParm(const char* check);   // m_argv.c\n"
        "\n"
        "namespace {\n"
        "\n"
        "struct State { int a = 0; };\n"
        "\n"
        "void CreateInstance()\n"
        "{\n"
        "    int x = 0;\n"
        "}\n"
        "\n"
        "bool DeviceHasRT(int d) { return d > 0; }\n"
        "\n"
        "}  // namespace\n"
        "\n"
        "extern \"C\" void RB_Init(void) { CreateInstance(); }\n"));
    const QStringList fns = funcNames(path);
    // The declaration itself is still a symbol — it just must not open a body.
    EXPECT_TRUE(fns.contains(QStringLiteral("M_CheckParm")));
    // The functions INSIDE the anonymous namespace are the ones the latch ate.
    EXPECT_TRUE(fns.contains(QStringLiteral("CreateInstance")));
    EXPECT_TRUE(fns.contains(QStringLiteral("DeviceHasRT")));
    // And the scanner recovers past the namespace close.
    EXPECT_TRUE(fns.contains(QStringLiteral("RB_Init")));
    // The body-local must still be suppressed — the fix must not cost INV-1.
    EXPECT_FALSE(fns.contains(QStringLiteral("x")));
}

// INV-13 (ANTS-3735) — over-reach guard, non-discriminating by design. The
// terminator test must read CODE, not raw text: a ';' inside a string or
// char literal must not be mistaken for the line's terminator, or a genuine
// definition would be misread as a declaration and its body's locals would
// leak as file-scope funcs (the INV-1 failure mode, in reverse). Passes
// before and after the fix — it exists to prove the fix cost nothing.
TEST(FileOutlineCppScanner, TerminatorTestIsLiteralAware) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "void emit(const char* s = \";\") {\n"
        "    int inner = 0;\n"
        "}\n"
        "\n"
        "void semi(char c = ';');\n"
        "\n"
        "void after() { }\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("emit")));
    EXPECT_TRUE(fns.contains(QStringLiteral("semi")));
    EXPECT_TRUE(fns.contains(QStringLiteral("after")));
    // `emit` is a DEFINITION despite the ';' in its default argument, so its
    // body opens and the local is suppressed.
    EXPECT_FALSE(fns.contains(QStringLiteral("inner")));
}

// ANTS-4366 — a space between the function name and its `(` made the whole
// signature invisible, so 52 of 67 .c files in a 1997-style C tree outlined
// to nothing while `ok:true` said the file simply had no symbols.
//
// The cause is NOT the space itself — `\s*\(` always allowed it — and it is
// not the Allman brace, which the reporter first blamed and then disproved.
// It is the POSSESSIVE `++` on the return-type group: given `byte* I_ZoneBase
// (int* size)` the group consumes `byte* ` and then `I_ZoneBase ` too, because
// a name followed by a space looks like another return-type token, and a
// possessive quantifier cannot give it back. With `name(` there is no trailing
// space, so the name survives — which is exactly the observed split.
TEST(FileOutlineCppScanner, SpaceBeforeParenStillResolves) {
    QTemporaryDir dir;
    // The five lines below are i_system.c's real shapes. The first three are
    // the forms that already worked; they are the control, and they must keep
    // working or the fix has traded one blind spot for another.
    const QString path = writeCpp(dir, QStringLiteral(
        "ticcmd_t*\tI_BaseTiccmd(void)\n"
        "{\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "void I_WaitVBL(int count)\n"
        "{\n"
        "}\n"
        "\n"
        "byte*\tI_AllocLow(int length)\n"
        "{\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "byte* I_ZoneBase (int*\tsize)\n"
        "{\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "int  I_GetTime (void)\n"
        "{\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "unsigned int I_Spaced (int a)\n"
        "{\n"
        "    return 0;\n"
        "}\n"));
    const QStringList names = funcNames(path);

    // Control — the forms that already resolved.
    EXPECT_TRUE(names.contains(QStringLiteral("I_BaseTiccmd")));
    EXPECT_TRUE(names.contains(QStringLiteral("I_WaitVBL")));
    EXPECT_TRUE(names.contains(QStringLiteral("I_AllocLow")));

    // The reported misses, same file, same brace style, differing only by
    // the space.
    EXPECT_TRUE(names.contains(QStringLiteral("I_ZoneBase")))
        << "space before the paren: " << names.join(QLatin1Char(',')).toStdString();
    EXPECT_TRUE(names.contains(QStringLiteral("I_GetTime")))
        << "two spaces after the return type: "
        << names.join(QLatin1Char(',')).toStdString();
    // A multi-token return type AND a space — the return-type group must
    // still consume `unsigned int ` while leaving the name.
    EXPECT_TRUE(names.contains(QStringLiteral("I_Spaced")))
        << names.join(QLatin1Char(',')).toStdString();
}

// ANTS-4366 second half — a recognised, non-trivial source file that matched
// nothing says so. The reporter argued this is the more valuable half, and
// they are right: the resolver gap above was one dialect, but "found nothing"
// reading identically to "could not look" is the shape that turns any future
// gap into a silently wrong answer.
TEST(FileOutlineCppScanner, EmptyParseOfARecognisedFileIsFlagged) {
    QTemporaryDir dir;
    QString body;
    for (int i = 0; i < 20; ++i)
        body += QStringLiteral("    someStatement(%1);\n").arg(i);
    const QJsonObject out = FileOutline::compute(
        writeCpp(dir, body), FileOutline::Mode::Cpp, false, 1000);

    EXPECT_TRUE(out.value(QStringLiteral("symbols")).toArray().isEmpty());
    EXPECT_TRUE(out.value(QStringLiteral("parse_empty")).toBool())
        << "a 20-line recognised C++ file matching nothing must say so";
    EXPECT_FALSE(out.value(QStringLiteral("hint")).toString().isEmpty());

    // And it must NOT fire where symbols were found — otherwise it is noise
    // on every healthy call.
    const QString ok = writeCpp(dir, QStringLiteral(
        "void realFunction (int a)\n{\n    return;\n}\n"));
    const QJsonObject good =
        FileOutline::compute(ok, FileOutline::Mode::Cpp, false, 1000);
    EXPECT_FALSE(good.contains(QStringLiteral("parse_empty")));
}

// ANTS-3738 — a definition HEADER carrying a trailing comment is not detected
// at all. The C++ regexes match the raw line, so the comment sits in the way
// of their end anchors: rxCppFuncOpen anchors `\s*$`, rxCppFunc needs `[{;]`
// right after the qualifier run, and rxCppFuncHeaderOpen needs `\([^)]*$`.
//
// Same family as ANTS-3735 (the scanner matches raw lines while only
// netBraceDelta is comment-aware), different site. ANTS-3735 fixed the
// declaration/definition discriminator, whose failure suppressed 5,742 lines;
// this one drops the single symbol whose header carries the comment, and was
// deliberately left out of that fix rather than widening its blast radius.
TEST(FileOutlineCppScanner, Ants3738DefinitionHeaderWithTrailingComment) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        // Form 1 — brace on the next line, `//` comment (rxCppFuncOpen).
        "void CreateInstance()   // set up the instance\n"
        "{\n"
        "    int x = 1;\n"
        "}\n"
        // Form 2 — brace on the next line, block comment (rxCppFuncOpen).
        "static int helper(int a)  /* note */\n"
        "{\n"
        "    return a;\n"
        "}\n"
        // Form 3 — parameter list opens and does not close, plus a comment
        // that itself contains a ')' (rxCppFuncHeaderOpen's `\\([^)]*$`).
        "int wrapped(int a,   // first (of two)\n"
        "            int b)\n"
        "{\n"
        "    return a + b;\n"
        "}\n"
        // Control from the item: a comment AFTER the brace already worked.
        "void braceThenComment() {   // already fine\n"
        "    int z = 3;\n"
        "}\n"
        // Control: no comment at all.
        "void plainDefinition()\n"
        "{\n"
        "    int y = 2;\n"
        "}\n"));

    const QStringList names = funcNames(path);
    EXPECT_TRUE(names.contains(QStringLiteral("CreateInstance")))
        << "ANTS-3738: `void f()   // c` with the brace on the next line";
    EXPECT_TRUE(names.contains(QStringLiteral("helper")))
        << "ANTS-3738: a /* block */ trailing comment behaves the same";
    EXPECT_TRUE(names.contains(QStringLiteral("wrapped")))
        << "ANTS-3738: a wrapped parameter list whose comment contains ')'";
    EXPECT_TRUE(names.contains(QStringLiteral("braceThenComment")))
        << "control: a comment after the brace was always fine";
    EXPECT_TRUE(names.contains(QStringLiteral("plainDefinition")))
        << "control: no comment at all";

    // The item flags this explicitly: `signature` deliberately carries the RAW
    // line including the trailing comment. Matching against a stripped view
    // must not change the emitted output shape as a side effect.
    const QJsonObject out =
        FileOutline::compute(path, FileOutline::Mode::Cpp, false, 1000);
    QString sig;
    for (const QJsonValue &v : out.value(QStringLiteral("symbols")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("name")).toString()
            == QLatin1String("CreateInstance"))
            sig = o.value(QStringLiteral("signature")).toString();
    }
    EXPECT_TRUE(sig.contains(QStringLiteral("set up the instance")))
        << "ANTS-3738: the signature keeps the raw line, comment included — "
           "stripping is for MATCHING only, not for output";
}

// ANTS-5021 — out-of-line constructors and destructors have no return type,
// so they never reached the outline and read_region symbol= could not find
// them. A constructor-shaped call inside a body is still not a definition.
TEST(FileOutlineCppScanner, Ants5021OutOfLineCtorDtorOutlined) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "LlmClient::LlmClient(QObject *parent) : QObject(parent) {}\n"
        "\n"
        "LlmClient::~LlmClient() {\n"
        "    abort();\n"
        "}\n"
        "\n"
        "ns::Widget::Widget(int a)\n"
        "    : m_a(a)\n"
        "{\n"
        "}\n"
        "\n"
        "void LlmClient::abort() {\n"
        "    LlmClient::LlmClient(nullptr);\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("LlmClient::LlmClient")))
        << "fns = [" << fns.join(", ").toStdString() << "]";
    EXPECT_TRUE(fns.contains(QStringLiteral("LlmClient::~LlmClient")))
        << "fns = [" << fns.join(", ").toStdString() << "]";
    EXPECT_TRUE(fns.contains(QStringLiteral("ns::Widget::Widget")))
        << "a constructor whose initializer list wraps is still outlined";
    EXPECT_TRUE(fns.contains(QStringLiteral("LlmClient::abort")));
    EXPECT_EQ(fns.count(QStringLiteral("LlmClient::LlmClient")), 1)
        << "a call inside a body is not a second constructor";
}

// ANTS-5019 — gtest blocks are outlined as Suite.Case, and the locals inside
// them are not. The block had no return type, so it was never outlined and
// never opened a body, and its locals read as file-scope functions.
TEST(FileOutlineCppScanner, Ants5019GtestBlocksOutlinedAndTheirLocalsNot) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "namespace {\n"
        "int helper() { return 1; }\n"
        "}  // namespace\n"
        "\n"
        "TEST(LlmClient, INV2_EndpointAllowlist) {\n"
        "    FakeHttpServer server(FakeHttpServer::Mode::Hold);\n"
        "    const QByteArray chunk(kChunkBytes, 'x');\n"
        "    EXPECT_TRUE(server.isListening());\n"
        "}\n"
        "\n"
        "TEST_F(Fixture, UsesFixture) {\n"
        "    QFile f(path);\n"
        "}\n"
        "\n"
        "TEST_P(Param, Each)\n"
        "{\n"
        "    int x(3);\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    const std::string all = fns.join(", ").toStdString();
    EXPECT_TRUE(fns.contains(QStringLiteral("LlmClient.INV2_EndpointAllowlist"))) << all;
    EXPECT_TRUE(fns.contains(QStringLiteral("Fixture.UsesFixture"))) << all;
    EXPECT_TRUE(fns.contains(QStringLiteral("Param.Each")))
        << "a TEST_P whose brace is on the next line; fns = " << all;
    EXPECT_TRUE(fns.contains(QStringLiteral("helper"))) << all;
    for (const char *local : {"server", "chunk", "f", "x"})
        EXPECT_FALSE(fns.contains(QString::fromUtf8(local)))
            << "a local inside a test body is not a function: " << local
            << "; fns = " << all;
}

// ANTS-5349 — Catch2 test blocks are outlined by their quoted names, and each
// SECTION inside one as a `section`. A Catch2 file used to outline as empty
// (parse_empty:true): TEST_CASE("...") has no return type, like gtest's TEST.
TEST(FileOutlineCppScanner, Ants5349Catch2BlocksAndSectionsOutlined) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "TEST_CASE(\"render offscreen\", \"[render][device]\") {\n"
        "    Image img(64, 64);\n"
        "    SECTION(\"first frame\") {\n"
        "        REQUIRE(img.valid());\n"
        "    }\n"
        "    SECTION(\"say \\\"hi\\\"\") {\n"
        "        REQUIRE(true);\n"
        "    }\n"
        "}\n"
        "\n"
        "TEST_CASE_METHOD(Fixture, \"fixture case\", \"[fx]\")\n"
        "{\n"
        "    QFile f(path);\n"
        "}\n"
        "\n"
        "SCENARIO(\"a scenario\") {\n"
        "    int x(3);\n"
        "}\n"
        "\n"
        "int after() { return 1; }\n"));
    const QStringList fns = funcNames(path);
    const std::string all = fns.join(", ").toStdString();
    for (const char *name : {"render offscreen", "fixture case", "a scenario", "after"})
        EXPECT_TRUE(fns.contains(QString::fromUtf8(name))) << name << "; fns = " << all;
    for (const char *local : {"img", "f", "x"})
        EXPECT_FALSE(fns.contains(QString::fromUtf8(local)))
            << "a local inside a test body is not a function: " << local
            << "; fns = " << all;

    QStringList sections;
    QList<int> sectionLines;
    for (const QJsonValue &v : FileOutline::compute(path, FileOutline::Mode::Cpp,
                                                    false, 1000)
                                   .value(QStringLiteral("symbols")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("kind")).toString() == QLatin1String("section")) {
            sections << o.value(QStringLiteral("name")).toString();
            sectionLines << o.value(QStringLiteral("line")).toInt();
        }
    }
    EXPECT_EQ(sections, (QStringList{QStringLiteral("first frame"),
                                     QStringLiteral("say \\\"hi\\\"")}));
    EXPECT_EQ(sectionLines, (QList<int>{3, 6}));
}

// ANTS-6628 — a line over the 1 KiB regex cap still counts its braces, so a
// `}` on it closes the body it ends and later functions stay visible.
TEST(FileOutlineCppScanner, Ants6628LongLineStillClosesItsBraces) {
    QTemporaryDir dir;
    const QString longLine =
        QStringLiteral("        ") + QString(1100, QLatin1Char('7')) + QStringLiteral(" };\n");
    const QString path = writeCpp(dir, QStringLiteral(
        "void first() {\n"
        "    static const int table[] = {\n") + longLine + QStringLiteral(
        "}\n"
        "void second() {\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("first")));
    EXPECT_TRUE(fns.contains(QStringLiteral("second"))) << fns.join(", ").toStdString();
}

// ANTS-6628 — the old-style pair (return type on the line above the name)
// matches with a trailing comment on either line, as ANTS-3738's anchors do.
TEST(FileOutlineCppScanner, Ants6628OldStyleDefinitionWithTrailingComments) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "static int // the count\n"
        "CountThings(int a)\n"
        "{\n"
        "    return a;\n"
        "}\n"
        "static int\n"
        "OtherThing(int a) // note\n"
        "{\n"
        "    return a;\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("CountThings"))) << fns.join(", ").toStdString();
    EXPECT_TRUE(fns.contains(QStringLiteral("OtherThing"))) << fns.join(", ").toStdString();
}

// ANTS-7368 — a member's signature comes without the line's indentation.
TEST(FileOutlineCppScanner, Ants7368SignatureHasNoLeadingIndent) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "class Box {\n"
        "public:\n"
        "    int width() const;\n"
        "};\n"));
    const QJsonObject out = FileOutline::compute(path, FileOutline::Mode::Cpp, false, 1000);
    QString sig;
    for (const QJsonValue &v : out.value(QStringLiteral("symbols")).toArray())
        if (v.toObject().value(QStringLiteral("name")).toString().endsWith(QLatin1String("width")))
            sig = v.toObject().value(QStringLiteral("signature")).toString();
    EXPECT_EQ(sig, QStringLiteral("int width() const;"));
}

// ANTS-5995 — a raw string spanning lines: its braces move no depth and its
// text declares nothing.
TEST(FileOutlineCppScanner, Ants5995MultiLineRawStringBracesAreLiteral) {
    QTemporaryDir dir;
    const QString path = writeCpp(dir, QStringLiteral(
        "void h() {\n"
        "    auto s = R\"x(\n"
        "{\n"
        ")\"\n"
        ")x\";\n"
        "}\n"
        "static const char *kFixture = u8R\"(\n"
        "void inside() {\n"
        ")\";\n"
        "void after() {\n"
        "}\n"));
    const QStringList fns = funcNames(path);
    EXPECT_TRUE(fns.contains(QStringLiteral("h")));
    EXPECT_TRUE(fns.contains(QStringLiteral("after"))) << fns.join(", ").toStdString();
    EXPECT_FALSE(fns.contains(QStringLiteral("inside"))) << fns.join(", ").toStdString();
}
