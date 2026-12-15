// Feature-conformance test for spec.md (ANTS-2210) — locks the per-language
// comment/string lexer that ANTS-1270 added, now extracted to the pure
// AuditHygiene::lineHasCode surface so it is regression-testable without
// linking the AuditDialog QDialog TU.
//
// Headless: pure (source string, path, line) -> bool, no QApplication.

#include "audithygiene.h"

#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <gtest/gtest.h>

#include <string>

using AuditHygiene::lineHasCode;

// AL-1 — Python `#` comment is non-code; the secret inside is masked.
TEST(AuditLineLexer, PythonHashComment) {
    const QString py =
        "x = 1\n"                       // 1 — real assignment
        "# password = \"10.0.0.1\"\n";  // 2 — comment (IP/secret masked)
    EXPECT_TRUE(lineHasCode(py, "f.py", 1));
    EXPECT_FALSE(lineHasCode(py, "f.py", 2));
}

// AL-2 — shell `#` comment is non-code.
TEST(AuditLineLexer, ShellHashComment) {
    const QString sh =
        "echo deploying\n"   // 1
        "# secret token\n";  // 2 — comment
    EXPECT_FALSE(lineHasCode(sh, "deploy.sh", 2));
}

// AL-3 — Lua `--` line comment, `--[[ ]]` block, and `[[ ]]` long string.
TEST(AuditLineLexer, LuaCommentsAndLongString) {
    const QString lua =
        "local x = 1\n"        // 1 — code
        "-- note here\n"       // 2 — line comment
        "--[[ block\n"         // 3 — block-comment open
        "still comment ]]\n"   // 4 — inside --[[ ]]
        "y = [[ longstr\n"     // 5 — `y =` code, opens long string
        "inside string ]]\n";  // 6 — inside [[ ]]
    EXPECT_TRUE(lineHasCode(lua, "a.lua", 1));
    EXPECT_FALSE(lineHasCode(lua, "a.lua", 2));
    EXPECT_FALSE(lineHasCode(lua, "a.lua", 4));
    EXPECT_FALSE(lineHasCode(lua, "a.lua", 6));
}

// AL-4 — C-style `//` line comment and `/* */` block interior are non-code.
// ANTS-2230 — the `//` and `/*` introducers are now excluded from
// code-detection (the C-style analogue of ANTS-1270's `#`/`--` exclusion), so
// a finding inside a comment-only C/C++ line is dropped, not kept.
TEST(AuditLineLexer, CStyleComments) {
    const QString cpp =
        "int x;\n"               // 1 — code
        "// a note\n"            // 2 — line comment (ANTS-2230: non-code)
        "/* block\n"             // 3 — block open
        "still in block */\n";   // 4 — inside /* */
    EXPECT_TRUE(lineHasCode(cpp, "a.cpp", 1));
    EXPECT_FALSE(lineHasCode(cpp, "a.cpp", 2));  // ANTS-2230 — comment, non-code
    EXPECT_FALSE(lineHasCode(cpp, "a.cpp", 4));  // block interior: non-code
}

// AL-4b (ANTS-2230) — a bare division `/` still reads as code; only the
// comment-opening `//` and `/*` are excluded.
TEST(AuditLineLexer, CStyleDivisionStillCode) {
    EXPECT_TRUE(lineHasCode("a = b / c;\n", "a.cpp", 1));
}

// AL-5 — a C++ raw string body does not desync the lexer for later lines.
TEST(AuditLineLexer, RawStringNoDesync) {
    const QString raw =
        "const char *p = R\"(a//b\"c)\";\n"  // 1 — code + raw string
        "int y;\n";                          // 2 — still code (not desynced)
    EXPECT_TRUE(lineHasCode(raw, "a.cpp", 1));
    EXPECT_TRUE(lineHasCode(raw, "a.cpp", 2));
}

// AL-6 — lines wholly inside a Python triple-quoted docstring are non-code.
TEST(AuditLineLexer, PythonTripleQuote) {
    const QString doc =
        "x = 1\n"                // 1 — code
        "s = \"\"\"\n"           // 2 — `s =` code, opens triple
        "secret in docstring\n"  // 3 — inside """ """
        "\"\"\"\n";              // 4 — closes triple
    EXPECT_FALSE(lineHasCode(doc, "a.py", 3));
}

// AL-7 — an unknown/empty extension falls back to the C-style lexer, where
// `#` is NOT a comment introducer. Proven by contrast: the same `# note`
// line is non-code under the Hash lexer (.py) but code under the default.
TEST(AuditLineLexer, UnknownExtensionDefaultsCStyle) {
    const QString src =
        "v = 1\n"     // 1 — code
        "# note\n";   // 2 — `#` comment under Hash, bare `#` under C-style
    EXPECT_FALSE(lineHasCode(src, "f.py", 2));    // Hash lexer: comment
    EXPECT_TRUE(lineHasCode(src, "noext", 2));    // default C-style: not a comment
}

// AL-8 — line <= 0 returns true (safe default: treat as code).
TEST(AuditLineLexer, NonPositiveLineIsSafeDefault) {
    EXPECT_TRUE(lineHasCode("whatever\n", "a.py", 0));
    EXPECT_TRUE(lineHasCode("whatever\n", "a.py", -5));
}

// AL-10 — ANTS-7162: codeTextOfLine blanks a trailing comment and a string
// literal on a code line, and keeps every column where it was.
TEST(AuditLineLexer, CodeTextBlanksCommentsAndStrings) {
    using AuditHygiene::codeTextOfLine;
    const QString cpp = QStringLiteral(
        "int x;\n"
        "auto *p = make(); // new Foo()\n"
        "log(\"new Foo()\"); run();\n");
    const QString l2 = codeTextOfLine(cpp, "a.cpp", 2);
    EXPECT_EQ(l2.size(), QStringLiteral("auto *p = make(); // new Foo()").size());
    EXPECT_TRUE(l2.startsWith(QStringLiteral("auto *p = make();"))) << l2.toStdString();
    EXPECT_FALSE(l2.contains(QStringLiteral("new"))) << l2.toStdString();
    const QString l3 = codeTextOfLine(cpp, "a.cpp", 3);
    EXPECT_FALSE(l3.contains(QStringLiteral("new"))) << l3.toStdString();
    EXPECT_TRUE(l3.contains(QStringLiteral("run();"))) << l3.toStdString();
    EXPECT_FALSE(codeTextOfLine(QStringLiteral("x = f()  # new Foo()\n"), "a.py", 1)
                     .contains(QStringLiteral("new")));
    EXPECT_TRUE(codeTextOfLine(cpp, "a.cpp", 9).isEmpty()) << "past the last line";
}

// AL-11 — ANTS-7162: matchIsInCode keeps a match in code and drops one that
// sits only in a trailing comment, a string, or a comment-only line.
TEST(AuditLineLexer, MatchIsInCodeJudgesThePosition) {
    using AuditHygiene::matchIsInCode;
    const QRegularExpression re(QStringLiteral("\\bnew [A-Za-z_]+\\s*\\("));
    const QString cpp = QStringLiteral(
        "auto *p = new Foo();\n"            // 1 — a real allocation
        "auto *q = make(); // new Foo()\n"  // 2 — in a trailing comment
        "log(\"new Foo()\"); run();\n"       // 3 — in a string
        "// new Foo()\n");                   // 4 — a comment-only line
    EXPECT_TRUE(matchIsInCode(cpp, "a.cpp", 1, re));
    EXPECT_FALSE(matchIsInCode(cpp, "a.cpp", 2, re));
    EXPECT_FALSE(matchIsInCode(cpp, "a.cpp", 3, re));
    EXPECT_FALSE(matchIsInCode(cpp, "a.cpp", 4, re));
}

// ANTS-7336 — CodeLines answers as the one-line functions do, whatever order
// the lines are asked in, and says whether a line starts in code as
// planRepair's old probe did (the line replaced by a bare token).
TEST(AuditLineLexer, Ants7336CodeLinesMatchesTheFunctionsInAnyOrder) {
    struct Case { const char *path; QString src; };
    const Case cases[] = {
        {"a.cpp", QStringLiteral("int a; // note\n/* block\n still */ int b;\n"
                                 "const char *p = R\"x(a//b\"c\n)x\"; int c;\n"
                                 "auto s = \"q // not\"; x = a / b;\n\n// tail")},
        {"b.py", QStringLiteral("x = 1  # c\n\"\"\"doc\nstill doc\n\"\"\"\ny = '#'\n")},
        {"c.lua", QStringLiteral("local a = 1 -- c\n--[[ block\nin ]] b = [[ long\nstr ]]\n")},
        {"d.sh", QStringLiteral("echo hi # c\n# only\nx=\"#\"")},
    };
    for (const Case &c : cases) {
        const QString path = QString::fromLatin1(c.path);
        const QStringList lines = c.src.split(QLatin1Char('\n'));
        const int n = int(lines.size());
        auto probe = [&](int l) {
            QStringList p = lines;
            p[l - 1] = QStringLiteral("x");
            return AuditHygiene::lineHasCode(p.join(QLatin1Char('\n')), path, l);
        };
        for (bool backwards : {false, true}) {
            AuditHygiene::CodeLines cl(c.src, path);
            EXPECT_EQ(cl.lineCount(), n) << c.path;
            for (int k = 0; k <= n + 1; ++k) {
                const int l = backwards ? n + 1 - k : k;
                const std::string at = std::string(c.path) + ":" + std::to_string(l)
                                     + (backwards ? " backwards" : "");
                EXPECT_EQ(cl.hasCode(l), AuditHygiene::lineHasCode(c.src, path, l)) << at;
                EXPECT_EQ(cl.codeText(l), AuditHygiene::codeTextOfLine(c.src, path, l)) << at;
                if (l >= 1 && l <= n) {
                    EXPECT_EQ(cl.startsInCode(l), probe(l)) << at;
                    EXPECT_EQ(cl.lineText(l), lines.at(l - 1)) << at;
                }
            }
        }
    }
}

// ANTS-7336 — a backslash before a newline inside a string leaves the lexer
// a line behind; the code text of a short line then stays its own length
// rather than taking the next, longer line's characters past its end.
TEST(AuditLineLexer, Ants7336EscapedNewlineKeepsTheCodeTextInsideItsLine) {
    const QString src = QStringLiteral(
        "s = \"a\\\nb\";\nint y = 1; int z = 2; int w = 3; int v = 4;\n");
    const QStringList lines = src.split(QLatin1Char('\n'));
    for (int l = 1; l <= int(lines.size()); ++l)
        EXPECT_EQ(AuditHygiene::codeTextOfLine(src, QStringLiteral("e.cpp"), l).size(),
                  lines.at(l - 1).size()) << "line " << l;
}
