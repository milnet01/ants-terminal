// Feature-conformance test for tests/features/shellutils_whitelist/spec.md.
//
// INV-1 empty input → ''
// INV-2 whitelist (`[A-Za-z0-9_\-./:@%+,]`) returns input unchanged
// INV-3 anything outside the whitelist forces single-quote wrapping
// INV-4 embedded single quote round-trips as the POSIX `'\''` form
//
// Pure unit test against shellutils.h; links Qt6::Core only.

#include "shellutils.h"

#include <gtest/gtest.h>
#include <QProcess>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <cstdio>

namespace {

int fail(const char *label, const QString &got, const char *expected) {
    std::fprintf(stderr, "[%s] FAIL: got=\"%s\" expected=\"%s\"\n",
                 label, qUtf8Printable(got), expected);
    return 1;
}

int expectEq(const char *label, const QString &got, const char *expected) {
    if (got == QString::fromUtf8(expected)) return 0;
    return fail(label, got, expected);
}

}  // namespace

TEST(ShellutilsWhitelist, Main) {

    int rc = 0;

    // INV-1: empty input
    rc |= expectEq("INV-1", shellQuote(QStringLiteral("")), "''");

    // INV-2: safe-character whitelist passes through unchanged
    rc |= expectEq("INV-2/a", shellQuote(QStringLiteral("/home/user/project")),
                   "/home/user/project");
    rc |= expectEq("INV-2/b", shellQuote(QStringLiteral("foo-bar.txt")),
                   "foo-bar.txt");
    rc |= expectEq("INV-2/c", shellQuote(QStringLiteral("user@host.com:22")),
                   "user@host.com:22");
    rc |= expectEq("INV-2/d", shellQuote(QStringLiteral("value%20enc+stuff,more")),
                   "value%20enc+stuff,more");
    rc |= expectEq("INV-2/e", shellQuote(QStringLiteral("plain")), "plain");

    // INV-3: characters NOT in the whitelist force quoting. Each of
    // these would have slipped through the pre-0.7.57 denylist.
    rc |= expectEq("INV-3/star",   shellQuote(QStringLiteral("/tmp/foo*")),
                   "'/tmp/foo*'");
    rc |= expectEq("INV-3/qmark",  shellQuote(QStringLiteral("/tmp/?ar")),
                   "'/tmp/?ar'");
    rc |= expectEq("INV-3/lbrack", shellQuote(QStringLiteral("/tmp/[a-z]")),
                   "'/tmp/[a-z]'");
    rc |= expectEq("INV-3/lt",     shellQuote(QStringLiteral("name<input.txt")),
                   "'name<input.txt'");
    rc |= expectEq("INV-3/gt",     shellQuote(QStringLiteral("name>output.txt")),
                   "'name>output.txt'");

    // INV-3 (existing-class): characters the old denylist DID catch
    // still get quoted in the new whitelist.
    rc |= expectEq("INV-3/space", shellQuote(QStringLiteral("a b")), "'a b'");
    rc |= expectEq("INV-3/dollar", shellQuote(QStringLiteral("$HOME")),
                   "'$HOME'");
    rc |= expectEq("INV-3/pipe", shellQuote(QStringLiteral("a|b")), "'a|b'");
    // `=` forces quoting: a leading `name=` is a shell assignment.
    rc |= expectEq("INV-2/equals", shellQuote(QStringLiteral("a=b")), "'a=b'");

    // INV-4: embedded single quote → POSIX 'X'\''Y' shape
    rc |= expectEq("INV-4", shellQuote(QStringLiteral("it's")), "'it'\\''s'");

    if (rc) FAIL();
}

// INV-5 (ANTS-5060): a trailing newline forces quoting. A pattern anchored
// with `$` also matches before a final newline, which returned the token
// unquoted and split the joined command into two shell lines.
TEST(ShellutilsWhitelist, Inv5TrailingNewlineIsQuoted) {
    EXPECT_EQ(shellQuote(QStringLiteral("host\n")), QStringLiteral("'host\n'"));
    EXPECT_EQ(shellQuote(QStringLiteral("-p\n")), QStringLiteral("'-p\n'"));
}

// INV-6 — the quoted word comes back as it went in, in fish too, which reads
// \\ and \' inside single quotes. A shell that is not installed is left out.
TEST(ShellutilsWhitelist, Inv6QuotedWordRoundTripsInEveryShell) {
    const QStringList words{QStringLiteral("a\\'; echo out; '"), QStringLiteral("ends\\"),
                            QStringLiteral("two\\\\back \"q\" $x"), QStringLiteral("it's")};
    int ran = 0;
    for (const char *shell : {"sh", "bash", "zsh", "fish"}) {
        const QString program = QStandardPaths::findExecutable(QString::fromLatin1(shell));
        if (program.isEmpty()) continue;
        ++ran;
        for (const QString &word : words) {
            QProcess p;
            p.start(program, QStringList{QStringLiteral("-c"),
                                         QStringLiteral("printf %s ") + singleQuote(word)});
            ASSERT_TRUE(p.waitForFinished(20000)) << shell;
            EXPECT_EQ(QString::fromUtf8(p.readAllStandardOutput()).toStdString(),
                      word.toStdString()) << shell;
        }
    }
    EXPECT_GT(ran, 0);
}
