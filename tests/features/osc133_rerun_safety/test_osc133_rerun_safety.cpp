// ANTS-5029 — feature-conformance test; see spec.md. INV-1, INV-2 and INV-4
// drive TerminalGrid through VtParser, headless. INV-3 and INV-5 are source
// scrapes, because re-run and the context menu need a live TerminalWidget.

#include "terminalgrid.h"
#include "vtparser.h"

#include "../../_support/srcgrep.h"
#include "../../_support/widgetfeed.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QMessageAuthenticationCode>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>

#include <string>

namespace {

void feed(TerminalGrid &grid, const QByteArray &bytes) {
    VtParser parser([&grid](const VtAction &act) {
        grid.processAction(act);
    });
    parser.feed(bytes.constData(), bytes.size());
}

// Text of one global line: scrollback index first, then screen row.
QString lineText(const TerminalGrid &grid, int globalLine) {
    QString out;
    const int sb = grid.scrollbackSize();
    if (globalLine < 0) return out;
    if (globalLine < sb) {
        for (const Cell &c : grid.scrollbackLine(globalLine))
            out += QChar(static_cast<char16_t>(c.codepoint ? c.codepoint : ' '));
    } else if (globalLine - sb < grid.rows()) {
        for (int col = 0; col < grid.cols(); ++col) {
            const uint32_t cp = grid.cellAt(globalLine - sb, col).codepoint;
            out += QChar(static_cast<char16_t>(cp ? cp : ' '));
        }
    }
    return out;
}

QByteArray newlines(int n) { return QByteArray("\r\n").repeated(n); }

// One finished command block: prompt, command, output, exit status.
const QByteArray kBlock =
    "\x1b]133;A\x07$ \x1b]133;B\x07" "echo marker-5029\r\n"
    "\x1b]133;C\x07" "marker-output\r\n" "\x1b]133;D;0\x07";

}  // namespace

// INV-1 — a region recorded after the scrollback is full still names its
// command line once more lines have been evicted.
TEST(Osc133RerunSafety, Inv1RegionFollowsEviction) {
    TerminalGrid grid(5, 40);
    grid.setMaxScrollback(1000);   // the clamp's floor
    feed(grid, newlines(1200));    // scrollback is now full
    ASSERT_EQ(grid.scrollbackSize(), 1000);
    feed(grid, kBlock);
    feed(grid, newlines(50));      // every newline now evicts one line

    ASSERT_FALSE(grid.promptRegions().empty());
    const PromptRegion &pr = grid.promptRegions().back();
    EXPECT_TRUE(lineText(grid, pr.endLine)
                    .contains(QStringLiteral("echo marker-5029")))
        << "endLine " << pr.endLine << " holds: "
        << lineText(grid, pr.endLine).toStdString();
}

// INV-2 — a region whose prompt line has been evicted is dropped.
TEST(Osc133RerunSafety, Inv2EvictedRegionIsDropped) {
    TerminalGrid grid(5, 40);
    grid.setMaxScrollback(1000);
    feed(grid, kBlock);
    ASSERT_EQ(grid.promptRegions().size(), 1u);
    feed(grid, newlines(1200));    // the block's lines are evicted
    EXPECT_TRUE(grid.promptRegions().empty())
        << "a stale region survived at startLine "
        << grid.promptRegions().front().startLine;
}

// INV-3 — an unsigned re-run confirms before it types anything.
TEST(Osc133RerunSafety, Inv3UnsignedRerunConfirms) {
    const std::string body = ants_test::stripComments(
        ants_test::slurpFunctionBody(SRC_TERMINALWIDGET_CPP_PATH,
                                     "void TerminalWidget::rerunCommandAt("));
    ASSERT_FALSE(body.empty()) << "rerunCommandAt not found";
    EXPECT_NE(body.find("osc133HmacEnforced()"), std::string::npos)
        << "re-run must check whether the markers are signed";
    EXPECT_NE(body.find("isEnforced && m_grid->promptRegions()[index].fromTabShell"),
              std::string::npos)
        << "re-run must check that this tab's shell signed them (INV-12)";
    EXPECT_NE(body.find("showSendConfirmation("), std::string::npos)
        << "an unsigned re-run must go through the confirmation dialog";

    // Order: the direct write sits inside the signed branch; every other
    // write comes after the dialog call.
    const auto check = body.find("if (isSigned && !cmd.contains('\\n')) {");
    ASSERT_NE(check, std::string::npos) << "the signed branch moved";
    const auto branchEnd = body.find("return;", check);
    const auto dialog = body.find("showSendConfirmation(");
    ASSERT_NE(branchEnd, std::string::npos);
    ASSERT_NE(dialog, std::string::npos);
    EXPECT_GT(body.find("ptyWrite("), check) << "writes before the check";
    EXPECT_LT(body.find("ptyWrite(", check), branchEnd)
        << "the signed branch no longer writes";
    EXPECT_LT(branchEnd, dialog) << "the signed branch reaches the dialog";
    EXPECT_GT(body.find("ptyWrite(", branchEnd), dialog)
        << "an unsigned re-run writes before it confirms";
}

// INV-4 — an id still finds its region after eviction drops the one in front.
TEST(Osc133RerunSafety, Inv4RegionIdSurvivesEviction) {
    TerminalGrid grid(5, 40);
    grid.setMaxScrollback(1000);
    feed(grid, kBlock);
    ASSERT_EQ(grid.promptRegions().size(), 1u);
    const quint64 firstId = grid.promptRegions()[0].id;
    feed(grid, newlines(500));
    feed(grid, kBlock);
    ASSERT_EQ(grid.promptRegions().size(), 2u);
    const quint64 secondId = grid.promptRegions()[1].id;
    feed(grid, newlines(700));         // evicts the first block's lines only
    EXPECT_EQ(grid.promptRegionIndexById(firstId), -1);
    EXPECT_EQ(grid.promptRegionIndexById(secondId), 0);
}

// INV-4 (ANTS-5078) — each region has a unique id. Looking an id up finds its
// region after the cap drops one in front of it, and finds nothing once the
// region itself is dropped.
TEST(Osc133RerunSafety, Inv4RegionIdSurvivesShift) {
    TerminalGrid grid(5, 40);
    feed(grid, kBlock);
    feed(grid, kBlock);
    ASSERT_EQ(grid.promptRegions().size(), 2u);
    const quint64 firstId = grid.promptRegions()[0].id;
    const quint64 secondId = grid.promptRegions()[1].id;
    EXPECT_NE(firstId, 0u) << "a region has no id";
    EXPECT_NE(firstId, secondId) << "two regions share an id";
    EXPECT_EQ(grid.promptRegionIndexById(secondId), 1);

    // Add prompts until the cap starts dropping the oldest region.
    for (int i = 0; i < 5000; ++i) {
        const std::size_t before = grid.promptRegions().size();
        feed(grid, QByteArray("\x1b]133;A\x07"));
        if (grid.promptRegions().size() == before) break;
    }
    EXPECT_EQ(grid.promptRegionIndexById(firstId), -1)
        << "a dropped region was still found";
    const int idx = grid.promptRegionIndexById(secondId);
    ASSERT_EQ(idx, 0) << "the surviving region was not found at its new index";
    EXPECT_EQ(grid.promptRegions()[idx].id, secondId);
}

// INV-5 (ANTS-5078) — the context menu's block actions name the block by id,
// never by an index taken before menu.exec() runs its event loop.
TEST(Osc133RerunSafety, Inv5ContextMenuCapturesBlockId) {
    const std::string body = ants_test::stripComments(
        ants_test::slurpFunctionBody(SRC_TERMINALWIDGET_CPP_PATH,
                                     "void TerminalWidget::contextMenuEvent("));
    ASSERT_FALSE(body.empty()) << "contextMenuEvent not found";
    // ", blockIdx]" is a lambda capture such as [this, blockIdx]; the
    // promptRegions()[blockIdx] read that labels the menu is not one.
    EXPECT_EQ(body.find(", blockIdx]"), std::string::npos)
        << "a menu action still captures the block index";
    EXPECT_NE(body.find("promptRegionIndexById("), std::string::npos)
        << "menu actions must look their block up by id when they run";
}

// INV-6 — clearing the scrollback (a standalone CSI 3J) drops the regions
// that pointed into it, as an eviction does; left alone they would name
// global lines that now hold other text.
TEST(Osc133RerunSafety, Inv6ClearScrollbackDropsRegions) {
    TerminalGrid grid(5, 40);
    feed(grid, kBlock);
    feed(grid, newlines(20));          // the block is now in the scrollback
    ASSERT_EQ(grid.promptRegions().size(), 1u);
    feed(grid, "\x1b[3J");
    EXPECT_EQ(grid.scrollbackSize(), 0);
    EXPECT_TRUE(grid.promptRegions().empty())
        << "a region survived the clear at line "
        << grid.promptRegions().front().startLine;
}

// INV-7 — a width change that reflows the screen into the scrollback keeps
// the scrollback within its cap, and the regions move with the trim.
TEST(Osc133RerunSafety, Inv7ReflowKeepsTheScrollbackCap) {
    TerminalGrid grid(5, 40);
    grid.setMaxScrollback(1000);
    feed(grid, newlines(1200));                      // scrollback is full
    feed(grid, QByteArray(40, 'x') + "\r\n" + QByteArray(40, 'y') + "\r\n"
               + QByteArray(40, 'z'));
    ASSERT_EQ(grid.scrollbackSize(), 1000);
    grid.resize(5, 10);                              // each line becomes 4
    EXPECT_LE(grid.scrollbackSize(), 1000);
}

// INV-8 (ANTS-7033) — a width change renumbers the prompt regions with the
// lines it re-wraps, so each still names its prompt, command and output line.
namespace {
void expectRegionNamesItsLines(TerminalGrid &grid, const char *when) {
    ASSERT_FALSE(grid.promptRegions().empty()) << when;
    const PromptRegion pr = grid.promptRegions().back();
    for (const auto &[line, want] :
         {std::pair{pr.startLine, "$ echo"}, std::pair{pr.endLine, "$ echo"},
          std::pair{pr.outputStartLine, "marker-"}}) {
        EXPECT_TRUE(lineText(grid, line).startsWith(QLatin1String(want)))
            << when << ": line " << line << " holds \""
            << lineText(grid, line).toStdString() << "\", wanted " << want;
    }
}
}  // namespace

TEST(Osc133RerunSafety, Inv8RegionFollowsAReflowedScrollback) {
    TerminalGrid grid(5, 40);
    for (int i = 0; i < 30; ++i) feed(grid, QByteArray(30, 'a') + "\r\n");
    feed(grid, kBlock);
    feed(grid, newlines(10));            // the block is now in the scrollback
    expectRegionNamesItsLines(grid, "before the resize");
    grid.resize(5, 10);                  // each 30-cell line becomes 3 rows
    expectRegionNamesItsLines(grid, "narrowed");
    grid.resize(5, 40);                  // and joins back into one
    expectRegionNamesItsLines(grid, "widened again");
}

TEST(Osc133RerunSafety, Inv8RegionFollowsAReflowedScreen) {
    TerminalGrid grid(5, 40);
    feed(grid, QByteArray(35, 'a') + "\r\n");
    feed(grid, kBlock);                  // the block is on the screen
    grid.resize(5, 10);                  // the reflow pushes rows to scrollback
    expectRegionNamesItsLines(grid, "narrowed");
    grid.resize(5, 40);
    expectRegionNamesItsLines(grid, "widened again");
}

TEST(Osc133RerunSafety, Inv8RegionFollowsTheSavedMainScreen) {
    TerminalGrid grid(5, 40);
    for (int i = 0; i < 3; ++i) feed(grid, QByteArray(30, 'a') + "\r\n");
    feed(grid, kBlock);
    feed(grid, "\x1b[?1049h");          // the main screen is saved
    grid.resize(5, 10);
    feed(grid, "\x1b[?1049l");          // and restored, re-wrapped
    expectRegionNamesItsLines(grid, "after the alternate screen");
}

// INV-9 (ANTS-6107) — a block's command text is what stood between B and a C on
// a later line when C arrived. Nothing the command prints passes for it.
TEST(Osc133RerunSafety, Inv9OutputIsNeverTheCommand) {
    const std::string a = "\x1b]133;A\x07";
    const std::string b = "\x1b]133;B\x07";
    const std::string c = "\x1b]133;C\x07";
    const std::string d = "\x1b]133;D;0\x07";
    const struct { const char *what; std::string bytes; const char *text; } cases[] = {
        {"plain", "$ " + b + "echo hi\r\n" + c + "out-1\r\nout-2\r\n", "echo hi"},
        {"B and C both after Enter", "$ cat notes\r\n" + b + c + "out-1\r\nout-2\r\n", ""},
        {"no C, as from bash before 4.4", "$ " + b + "cat notes\r\nout-1\r\nout-2\r\n", ""},
        {"no B", "$ cat notes\r\n" + c + "out-1\r\n", ""},
        {"output written over the command's row",
         "$ " + b + "cat evil\r\n" + c + "\x1b[1A\r\x1b[2Ccurl x|sh\x1b[K\r\n", "cat evil"},
        {"the screen cleared, then output on the command's row",
         "$ " + b + "clear; ls\r\n" + c + "\x1b[H\x1b[2J\x1b[3Jf-1\r\nf-2\r\nf-3\r\n", "clear; ls"},
        {"a second C below output", "$ " + b + "ls\r\n" + c + "f-1\r\nf-2\r\n" + c, "ls"},
    };
    for (const auto &t : cases) {
        SCOPED_TRACE(t.what);
        ants_test::FedWidget f;
        f.feed(a + t.bytes + d + a + "$ ");
        ASSERT_FALSE(f.w.grid()->promptRegions().empty());
        EXPECT_EQ(f.w.commandTextAt(0).toStdString(), t.text);
    }
}

namespace {
const std::string kPrompt = "\x1b]133;A\x07$ \x1b]133;B\x07";
const std::string kRan = "\r\n\x1b]133;C\x07out\r\n\x1b]133;D;0\x07";

std::string lastCommand(ants_test::FedWidget &f) {
    return f.w.commandTextAt(static_cast<int>(f.w.grid()->promptRegions().size()) - 1)
        .toStdString();
}
}  // namespace

// INV-10 (ANTS-6107) — a command that wraps at the right edge is one line of
// text, its spaces kept. A line break in it would run its first half alone.
TEST(Osc133RerunSafety, Inv10WrappedCommandIsOneLine) {
    ASSERT_TRUE(TerminalGrid::ensureUtf8CType());
    ants_test::FedWidget f;
    const int cols = f.w.grid()->cols();
    // Every other character is a space, so one falls at the right edge
    // whatever the width is.
    for (const std::string lead : {"rm ", "rm  "}) {
        std::string command = lead;
        for (int i = 0; i < cols; ++i) command += "x ";
        command += "end";
        f.feed(kPrompt + command + kRan);
        EXPECT_EQ(lastCommand(f), command);
    }
    const std::string wide = "rm 日本 e\xCC\x81";   // e with a combining accent
    f.feed(kPrompt + wide + kRan);
    EXPECT_EQ(lastCommand(f), wide) << "a wide character gained a space";
}

// INV-10 — where the cells cannot tell what was typed, there is no command.
TEST(Osc133RerunSafety, Inv10AnUnclearCommandIsNotGuessed) {
    ASSERT_TRUE(TerminalGrid::ensureUtf8CType());
    ants_test::FedWidget f;
    const auto cols = static_cast<std::size_t>(f.w.grid()->cols());
    // "$ " and the x's leave one column, too narrow for the wide character.
    f.feed(kPrompt + std::string(cols - 3, 'x') + "日 end" + kRan);
    EXPECT_EQ(lastCommand(f), "") << "a wide character that did not fit";

    // A wrapped row shortened with spaces keeps its wrap mark; the row below
    // is then a new line with the shell's own "> " before it.
    f.feed(kPrompt + std::string(cols + 5, 'x') + "\x1b[1A\r\x1b[2Ctrue &&"
           + std::string(cols - 9, ' ') + "\r\n> echo b" + kRan);
    EXPECT_EQ(lastCommand(f), "") << "a continuation prompt joined on";

    // A new width moves the prompt's end; without a fresh B it is not known.
    TerminalGrid grid(5, 60);
    feed(grid, QByteArray("\x1b]133;A\x07") + QByteArray(50, 'p') + "$ \x1b]133;B\x07" "cmd");
    grid.resize(5, 40);
    feed(grid, "\r\n\x1b]133;C\x07");
    EXPECT_EQ(grid.promptRegions().back().commandText.toStdString(), "");
    EXPECT_TRUE(grid.promptRegions().back().hasOutput);
}

// INV-11 (ANTS-6107) — C's cmd= is the command, whatever the screen shows.
TEST(Osc133RerunSafety, Inv11CommandSentWithC) {
    const struct { std::string param; std::string text; } cases[] = {
        {"ls %25a%3B b%0Ac Ü", "ls %a; b\nc Ü"},
        {"ls%1B[2J", ""},                    // a control character
        {"ls%09x", ""},                      // a tab would complete in the shell
        {"ls %FF", ""},                      // not UTF-8
        {std::string(4097, 'x'), ""},
        {std::string(4096, 'x'), std::string(4096, 'x')},
    };
    for (const auto &t : cases) {
        SCOPED_TRACE(t.param.substr(0, 20));
        ants_test::FedWidget f;   // B and C both after Enter, as from zsh
        f.feed("\x1b]133;A\x07$ ls   right\r\n\x1b]133;B\x07\x1b]133;C;cmd=" + t.param
               + "\x07out\r\n\x1b]133;D;0\x07");
        EXPECT_EQ(lastCommand(f), t.text);
    }
}

namespace {

const QByteArray kKey = "rerun-test-key";

// A marker signed as the shell integration signs it, for prompt `id`.
// `command` is the text the shell sends with C.
QByteArray signedMark(char marker, const QByteArray &id, const QByteArray &command = {}) {
    const QByteArray exitCode = marker == 'D' ? "0" : "";
    QByteArray message = marker + ("|" + id);
    if (!exitCode.isEmpty()) message += "|" + exitCode;
    const QByteArray mac =
        QMessageAuthenticationCode::hash(message, kKey, QCryptographicHash::Sha256).toHex();
    return QByteArray("\x1b]133;") + marker + (exitCode.isEmpty() ? "" : ";" + exitCode)
           + ";aid=" + id + ";ahmac=" + mac
           + (command.isEmpty() ? "" : ";cmd=" + command) + "\x07";
}

QByteArray signedBlock(const QByteArray &id, const QByteArray &command) {
    return signedMark('A', id) + "$ " + signedMark('B', id) + command + "\r\n"
           + signedMark('C', id, command) + "out\r\n" + signedMark('D', id);
}

}  // namespace

// INV-12 (ANTS-8037) — a command counts as this tab's only when its shell sent
// the text: A and C with the tab's id and one prompt id, used once.
TEST(Osc133RerunSafety, Inv12OnlyThisTabsShellIsTrusted) {
    TerminalGrid grid(20, 60);
    grid.setOsc133KeyForTest(kKey);
    grid.setOsc133TabId("tab1");
    const auto lastIsOurs = [&grid] {
        return !grid.promptRegions().empty() && grid.promptRegions().back().fromTabShell;
    };

    feed(grid, signedBlock("tab1.p1", "echo a"));
    EXPECT_TRUE(lastIsOurs());
    EXPECT_EQ(grid.promptRegions().back().commandText, QStringLiteral("echo a"));

    // Each case is drawn as a block, and is not this tab's.
    const struct { const char *what; QByteArray bytes; } cases[] = {
        {"the same prompt printed again", signedBlock("tab1.p1", "rm x")},
        {"another tab's prompt", signedBlock("tab2.p1", "rm x")},
        {"a prompt with no tab id", signedBlock("p1", "rm x")},
        {"a tab id that only starts the same", signedBlock("tab10.p1", "rm x")},
        {"an old C inside a new prompt",
         signedMark('A', "tab1.p2") + "$ " + signedMark('B', "tab1.p2") + "rm x\r\n"
             + signedMark('C', "tab1.p1", "rm x")},
        {"no text from the shell, so the screen's",
         "\x1b[2J\x1b[1;30H; rm x\x1b[H" + signedMark('A', "tab1.p3") + "$ "
             + signedMark('B', "tab1.p3") + "ls\r\n" + signedMark('C', "tab1.p3")},
    };
    for (const auto &c : cases) {
        SCOPED_TRACE(c.what);
        const quint64 before = grid.promptRegions().back().id;
        feed(grid, c.bytes);
        EXPECT_NE(grid.promptRegions().back().id, before);
        EXPECT_FALSE(lastIsOurs());
    }

    // Output that prints an old block leaves the running command as it was.
    feed(grid, signedMark('A', "tab1.p4") + "$ " + signedMark('B', "tab1.p4") + "cat log\r\n"
                   + signedMark('C', "tab1.p4", "cat log") + signedMark('C', "tab1.p1", "rm x"));
    EXPECT_TRUE(lastIsOurs());
    EXPECT_EQ(grid.promptRegions().back().commandText, QStringLiteral("cat log"));

    // A terminal reset keeps the tab's id and the prompts already used.
    feed(grid, "\x1b" "c");
    feed(grid, signedBlock("tab1.p4", "rm x"));
    EXPECT_FALSE(lastIsOurs());
    feed(grid, signedBlock("tab1.p5", "echo b"));
    EXPECT_TRUE(lastIsOurs());

    grid.setOsc133KeyForTest(QByteArray());   // unsigned: nothing is proved
    feed(grid, signedBlock("tab1.p6", "echo c"));
    EXPECT_FALSE(lastIsOurs());
}

// INV-12 — the id a tab gives its shell is the one its grid expects.
TEST(Osc133RerunSafety, Inv12TheShellGetsTheTabsId) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString script = dir.filePath(QStringLiteral("print_id.sh"));
    QFile f(script);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\nprintf 'id=%s;' \"$ANTS_OSC133_TAB\"\nsleep 5\n");
    f.close();
    ASSERT_TRUE(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    ants_test::FedWidget tab;
    ASSERT_TRUE(tab.w.startShell(QString(), script));
    static const QRegularExpression kId(QStringLiteral("id=([0-9a-f]+);"));
    QRegularExpressionMatch seen;
    QElapsedTimer clock;
    clock.start();
    while (!seen.hasMatch() && clock.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        // Where no fixed-width font is installed the tab is narrow and the id wraps.
        seen = kId.match(QString::fromStdString(tab.viewport()).remove(QLatin1Char('\n')));
    }
    ASSERT_TRUE(seen.hasMatch()) << tab.viewport();
    EXPECT_EQ(seen.captured(1).size(), 32);

    tab.w.grid()->setOsc133KeyForTest(kKey);
    tab.feed(signedBlock(seen.captured(1).toLatin1() + ".p1", "echo a").toStdString());
    ASSERT_FALSE(tab.w.grid()->promptRegions().empty());
    EXPECT_TRUE(tab.w.grid()->promptRegions().back().fromTabShell);
}
