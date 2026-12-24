// Feature-conformance test for ANTS-5685 — see spec.md.

#include "shellhistory.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <gtest/gtest.h>

namespace {

void writeFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(bytes);
}

QString readSource(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

// Brace-balanced body from the first `{` after the signature.
QString functionBody(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int braceStart = src.indexOf(QChar('{'), start);
    if (braceStart < 0) return QString();
    int depth = 1;
    int i = braceStart + 1;
    while (i < src.size() && depth > 0) {
        if (src.at(i) == QChar('{')) ++depth;
        else if (src.at(i) == QChar('}')) --depth;
        ++i;
    }
    return src.mid(braceStart, i - braceStart);
}

}  // namespace

// INV-1 — a file over the cap is read from its tail, cut at a line start.
TEST(ShellHistoryTail, Inv1ReadsOnlyTheTail) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath("hist");
    QByteArray bytes;
    for (int i = 0; i < 1000; ++i) bytes += "command-" + QByteArray::number(i) + '\n';
    writeFile(path, bytes);

    const QByteArray tail = shellhistory::readTail(path, 100);
    EXPECT_LE(tail.size(), 100);
    EXPECT_TRUE(tail.startsWith("command-")) << tail.left(20).constData();
    EXPECT_TRUE(tail.endsWith("command-999\n"));
    EXPECT_FALSE(tail.contains("command-0\n"));

    EXPECT_EQ(shellhistory::readTail(path, bytes.size()), bytes);
    EXPECT_EQ(shellhistory::readTail(path, bytes.size() + 10), bytes);
    EXPECT_TRUE(shellhistory::readTail(dir.filePath("absent"), 100).isEmpty());
}

// INV-2 — the parse is the one loadHistory did before ANTS-5685.
TEST(ShellHistoryTail, Inv2ParseIsUnchanged) {
    const QByteArray zsh =
        ": 1700000000:0;git status\n"
        ": 1700000001:0;make\n"
        ": no-semicolon\n"
        ": 1700000002:0;make\n"
        "\n"
        "  ls -la  \n";
    EXPECT_EQ(shellhistory::parse(zsh),
              (QStringList{"ls -la", "make", "git status"}));

    const QByteArray fish = "- cmd: cargo build\n- cmd: cargo test\n";
    EXPECT_EQ(shellhistory::parse(fish), (QStringList{"cargo test", "cargo build"}));
}

// INV-3 — zsh wins over bash; an empty zsh file falls through to bash.
TEST(ShellHistoryTail, Inv3ShellOrder) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    writeFile(home.filePath(".bash_history"), "from-bash\n");
    writeFile(home.filePath(".local/share/fish/fish_history"), "- cmd: from-fish\n");
    writeFile(home.filePath(".zsh_history"), "\n");
    EXPECT_EQ(shellhistory::load(home.path()), QStringList{"from-bash"});

    writeFile(home.filePath(".zsh_history"), ": 1:0;from-zsh\n");
    EXPECT_EQ(shellhistory::load(home.path()), QStringList{"from-zsh"});

    QFile::remove(home.filePath(".zsh_history"));
    QFile::remove(home.filePath(".bash_history"));
    EXPECT_EQ(shellhistory::load(home.path()), QStringList{"from-fish"});
}

// INV-5 (ANTS-6654) — a fish file's metadata lines are not commands.
TEST(ShellHistoryTail, Inv5FishKeepsOnlyCommands) {
    const QByteArray fish =
        "- cmd: cargo build\n"
        "  when: 1700000000\n"
        "- cmd: vim notes.md\n"
        "  when: 1700000001\n"
        "  paths:\n"
        "    - notes.md\n";
    EXPECT_EQ(shellhistory::parseFish(fish), (QStringList{"vim notes.md", "cargo build"}));

    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    writeFile(home.filePath(".local/share/fish/fish_history"), fish);
    EXPECT_EQ(shellhistory::load(home.path()), (QStringList{"vim notes.md", "cargo build"}));
}

// INV-7 (ANTS-8078) — zsh's own coding of a history file is undone.
TEST(ShellHistoryTail, Inv7ZshFileIsDecoded) {
    // zsh writes the 0xa9 of an e-acute as 0x83 0x89, and a newline inside a
    // command as backslash, newline.
    const QByteArray zsh = ": 1:0;echo caf\xc3\x83\x89\n"
                           ": 2:0;for i in 1 2\\\ndo echo $i\\\ndone\n"
                           ": 3:0;make\n";
    const QStringList want{QStringLiteral("make"), QString::fromUtf8("echo caf\xc3\xa9")};
    EXPECT_EQ(shellhistory::parseZsh(zsh), want);

    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    writeFile(home.filePath(".zsh_history"), zsh);
    EXPECT_EQ(shellhistory::load(home.path()), want);
}

// INV-6 (ANTS-6815) — a repeated command ranks by its most recent use, so
// autocomplete's first prefix match is the command run last.
TEST(ShellHistoryTail, Inv6RepeatRanksByLatestUse) {
    EXPECT_EQ(shellhistory::parse("a\nb\na\n"), (QStringList{"a", "b"}));
    EXPECT_EQ(shellhistory::parse(": 1:0;make test\n: 2:0;make\n: 3:0;make test\n"),
              (QStringList{"make test", "make"}));
    EXPECT_EQ(shellhistory::parseFish("- cmd: a\n  when: 1\n- cmd: b\n  when: 2\n"
                                      "- cmd: a\n  when: 3\n"),
              (QStringList{"a", "b"}));
}

// INV-4 — the widget hands the read to a worker.
TEST(ShellHistoryTail, Inv4WidgetLoadsOnAWorker) {
    const QString body = functionBody(readSource(QStringLiteral(SRC_TERMINALWIDGET_CPP_PATH)),
                                      QStringLiteral("void TerminalWidget::loadHistory()"));
    ASSERT_FALSE(body.isEmpty()) << "loadHistory not found";
    EXPECT_TRUE(body.contains(QStringLiteral("runOnGlobalPool(")))
        << "loadHistory does not hand the read to the global pool, whose threads "
           "the application joins at exit (ANTS-7995)";
    EXPECT_TRUE(body.contains(QStringLiteral("shellhistory::load(")))
        << "loadHistory does not read through shellhistory::load";
    EXPECT_FALSE(body.contains(QStringLiteral("readAll")))
        << "loadHistory still reads the history file on the GUI thread";
    EXPECT_FALSE(body.contains(QStringLiteral("QFile")))
        << "loadHistory still opens the history file itself";
}
