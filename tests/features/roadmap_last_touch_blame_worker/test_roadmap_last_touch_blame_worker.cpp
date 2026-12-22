// ANTS-5047 — the last-touch blame's FINISHED handler still parses on the
// GUI thread, still re-reads ROADMAP.md with no size cap (racing a
// concurrent write), and still spawns --line-porcelain (tens of MB at
// today's file size) rather than --porcelain.
// Contract: spec.md beside this file.
//
// INV-1, INV-2 and INV-5 are pure-function tests: no git process, no
// RoadmapDialog construction. INV-3 and INV-4 are source scrapes over
// src/roadmapdialog.cpp.
//
// INV-1 through INV-4 are expected to FAIL against the code as filed —
// that is the point of this contract. INV-5 is a green regression guard.
//
// Blame payloads are built as plain QByteArray concatenation, never
// through QStringLiteral(...).arg(...)/QLatin1String — that path does NOT
// decode a multi-byte UTF-8 sequence (QStringLiteral's QT_UNICODE_LITERAL
// is a literal `u"" str` concatenation: each raw byte of a non-ASCII
// character is zero-extended into its own UTF-16 code unit instead of
// being UTF-8-decoded). See the project memory note
// feedback_qstringliteral_utf8_emoji_trap.md. Byte-for-byte QByteArray
// concatenation sidesteps it entirely: the bytes below are 🚧's real UTF-8
// encoding (f0 9f 9a a7, confirmed against the sibling test's fixture),
// verbatim, so a future correct implementation that QString::fromUtf8()s
// blame's own content lines sees the real glyph rather than mangled bytes.

#include "config.h"
#include "roadmapdialog.h"

#include "../../_support/srcgrep.h"

#include <QByteArray>
#include <QString>

#include <gtest/gtest.h>

namespace {

// One --line-porcelain-style record: "<40-hex> <line> <line>\nauthor-time
// <when>\n\t<text>\n". `text` is raw UTF-8 bytes (a plain narrow literal is
// fine — the source file itself is UTF-8 and QByteArray copies bytes
// verbatim, no re-encoding).
QByteArray blameRecord(int line, qint64 when, const char *text) {
    QByteArray out(40, 'a');
    out += ' ';
    out += QByteArray::number(line);
    out += ' ';
    out += QByteArray::number(line);
    out += '\n';
    out += "author-time ";
    out += QByteArray::number(when);
    out += '\n';
    out += '\t';
    out += text;
    out += '\n';
    return out;
}

}  // namespace

// INV-1 — the date belongs to what blame's own text says, not to a re-read
// of the file taken after blame already finished.
TEST(RoadmapLastTouchBlameWorker, Inv1DateComesFromBlameTextNotAFileReread) {
    // Blame's own line 5 names ANTS-7001.
    QByteArray blame;
    blame += blameRecord(1, 1000, "# ROADMAP");
    blame += blameRecord(2, 1000, "");
    blame += blameRecord(3, 1000, "## Now");
    blame += blameRecord(4, 1000, "");
    blame += blameRecord(5, 5000,
        "- \xF0\x9F\x9A\xA7 [ANTS-7001] **A thing blame actually saw.**");
    blame += blameRecord(6, 5000, "  Kind: implement.");
    blame += blameRecord(7, 1000, "");

    const auto out = RoadmapDialog::lastTouchFromBlame(blame);

    EXPECT_TRUE(out.contains(QStringLiteral("ANTS-7001")))
        << "blame's own text names ANTS-7001 with a \xF0\x9F\x9A\xA7 bullet at "
           "author-time 5000 -- the date must come from blame's text, not "
           "from a re-read of the file that changed in between";
    EXPECT_EQ(out.value(QStringLiteral("ANTS-7001")), 5000);
    EXPECT_FALSE(out.contains(QStringLiteral("ANTS-8002")))
        << "ANTS-8002 is not named anywhere in blame's own content lines -- "
           "it exists only in a LATER write to the file. Dating it is the "
           "ANTS-5047 write-race: blame's date landed on whatever id a "
           "later write happened to put at the same line number.";
}

// INV-2 — a --porcelain-shaped group that omits its header (because the
// commit already printed one earlier) must still get that commit's OWN
// author-time, not whatever commit's header most recently appeared.
TEST(RoadmapLastTouchBlameWorker, Inv2ReusedPorcelainCommitKeepsItsOwnTime) {
    const QByteArray shaA(40, 'a');
    const QByteArray shaB(40, 'b');

    QByteArray blame;
    // Line 1 — commit A's first appearance: full group, author-time 1111.
    blame += shaA + " 1 1 3\nauthor-time 1111\n\t# ROADMAP\n";
    // Line 2 — commit B's only appearance: author-time 8888. Under a
    // parser holding one running "current author-time" variable, this is
    // what lines 3-6 (commit A again, header omitted) are left reading.
    blame += shaB + " 2 2 1\nauthor-time 8888\n\t\n";
    // Lines 3-6 — commit A again, non-contiguous with line 1, so
    // --porcelain omits the header block entirely: just the
    // sha/orig/final line, then the content line straight after.
    blame += shaA + " 3 3\n\t## Now\n";
    blame += shaA + " 4 4\n\t\n";
    blame += shaA + " 5 5\n\t- \xF0\x9F\x9A\xA7 [ANTS-3001] **thing**\n";
    blame += shaA + " 6 6\n\t  Kind: implement.\n";

    const auto out = RoadmapDialog::lastTouchFromBlame(blame);

    ASSERT_TRUE(out.contains(QStringLiteral("ANTS-3001")));
    EXPECT_EQ(out.value(QStringLiteral("ANTS-3001")), 1111)
        << "lines 5-6 belong to commit " << shaA.left(8).constData()
        << "..., whose own author-time is 1111. A parser tracking one "
           "running \"current author-time\" instead of a per-sha lookup is "
           "left holding commit " << shaB.left(8).constData()
        << "...'s 8888 (from line 2's header) once headers stop repeating "
           "for a reused commit under --porcelain.";
}

// INV-3 — lastTouchBlameArgs() must pass --porcelain, never --line-porcelain.
TEST(RoadmapLastTouchBlameWorker, Inv3BlameArgsUsePorcelainNotLinePorcelain) {
    const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
    ASSERT_FALSE(src.empty()) << "could not read " << ROADMAPDIALOG_CPP;

    const std::string body = ants_test::stripComments(ants_test::slurpFunctionBody(
        src, "QStringList RoadmapDialog::lastTouchBlameArgs("));
    ASSERT_FALSE(body.empty())
        << "could not locate RoadmapDialog::lastTouchBlameArgs(...) in "
        << ROADMAPDIALOG_CPP;

    EXPECT_NE(body.find("--porcelain"), std::string::npos)
        << "lastTouchBlameArgs() must pass --porcelain (header block once "
           "per commit, looked up per sha) rather than --line-porcelain "
           "(header repeated on every line) -- the whole-file output is "
           "tens of MB at today's ROADMAP.md size against the ~4 MB "
           "transient docs/specs/ANTS-1237-roadmapdialog-updated-n-days-ago.md section 6 budgets.\n"
           "function body:\n" << body;
    EXPECT_EQ(body.find("--line-porcelain"), std::string::npos)
        << "still passing --line-porcelain -- the whole-file blame is "
           "exactly the size problem ANTS-5047 reports.\nfunction body:\n"
        << body;
}

// INV-4 — the finished handler's parse must run on a worker thread, never
// directly on the GUI thread.
TEST(RoadmapLastTouchBlameWorker, Inv4ParseRunsOnAWorkerThreadNotTheGuiThread) {
    const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
    ASSERT_FALSE(src.empty()) << "could not read " << ROADMAPDIALOG_CPP;

    const std::string body = ants_test::stripComments(ants_test::slurpFunctionBody(
        src, "void RoadmapDialog::refreshLastTouchDatesIfStale("));
    ASSERT_FALSE(body.empty())
        << "could not locate RoadmapDialog::refreshLastTouchDatesIfStale(...) "
           "in " << ROADMAPDIALOG_CPP;

    // ANTS-7995 — a global-pool worker, which ~QCoreApplication waits for.
    const auto threadPos = body.find("runOnGlobalPool(");
    ASSERT_NE(threadPos, std::string::npos)
        << "refreshLastTouchDatesIfStale() has no "
           "runOnGlobalPool(...) worker anywhere in its body -- the blame parse still runs "
           "inline in the finished handler, on the GUI thread.\n"
           "function body:\n" << body;

    const auto callPos = body.find("lastTouchFromBlame(");
    ASSERT_NE(callPos, std::string::npos)
        << "lastTouchFromBlame(...) is no longer called from "
           "refreshLastTouchDatesIfStale() at all.\nfunction body:\n" << body;

    // The worker call's argument span, by matching its parentheses.
    std::size_t end = body.find('(', threadPos);
    for (int depth = 0; end < body.size(); ++end) {
        if (body[end] == '(') ++depth;
        else if (body[end] == ')' && --depth == 0) break;
    }
    ASSERT_LT(end, body.size()) << "runOnGlobalPool( is never closed";
    EXPECT_NE(body.substr(threadPos, end - threadPos).find("lastTouchFromBlame("),
              std::string::npos)
        << "lastTouchFromBlame(...) must be called from INSIDE the "
           "runOnGlobalPool(...) worker lambda, not on the GUI thread.\n"
           "function body:\n" << body;
}

// INV-5 (GUARD) — the block rule: bullet line + every contiguous 2-space-
// indented continuation, MAX, stopping at blank / new bullet / EOF.
TEST(RoadmapLastTouchBlameWorker, Inv5GuardBlockRuleSurvivesEitherTextSource) {
    QByteArray blame;
    blame += blameRecord(1, 1000, "# ROADMAP");
    blame += blameRecord(2, 1000, "");
    blame += blameRecord(3, 1000, "## Now");
    blame += blameRecord(4, 1000, "");
    blame += blameRecord(5, 2000,
        "- \xF0\x9F\x9A\xA7 [ANTS-4001] **First, block ends at a new bullet.**");
    blame += blameRecord(6, 9000, "  Kind: implement.");   // MAX for ANTS-4001
    blame += blameRecord(7, 3000, "  Source: fixture.");
    blame += blameRecord(8, 4000,
        "- \xF0\x9F\x9A\xA7 [ANTS-4002] **Second, block ends at EOF.**");
    blame += blameRecord(9, 9500, "  Kind: fix.");          // MAX for ANTS-4002

    // EOF with neither a blank line nor a final newline.
    blame.chop(1);

    const auto out = RoadmapDialog::lastTouchFromBlame(blame);

    ASSERT_TRUE(out.contains(QStringLiteral("ANTS-4001")));
    EXPECT_EQ(out.value(QStringLiteral("ANTS-4001")), 9000)
        << "must take MAX over lines 5-7 and stop at line 8's new bullet, "
           "not run past it";
    ASSERT_TRUE(out.contains(QStringLiteral("ANTS-4002")));
    EXPECT_EQ(out.value(QStringLiteral("ANTS-4002")), 9500)
        << "block ending at EOF (no trailing blank line after line 9) must "
           "still take MAX up to the file's last line";
}

// INV-6 (ANTS-5607) — a blank line followed by an indented line is still the
// item's body, so an edit in a later paragraph counts toward the date.
// Why this exists: the walk stopped at the first blank line, so a card could
// say it was updated longer ago than it was.
TEST(RoadmapLastTouchBlameWorker, Inv6LaterParagraphAfterBlankLineCounts) {
    QByteArray blame;
    blame += blameRecord(1, 1000, "## Now");
    blame += blameRecord(2, 1000, "");
    blame += blameRecord(3, 2000,
        "- \xF0\x9F\x9A\xA7 [ANTS-6001] **Two paragraphs.**");
    blame += blameRecord(4, 2000, "  First paragraph.");
    blame += blameRecord(5, 2000, "");
    blame += blameRecord(6, 9000, "  Second paragraph, the newest edit.");
    blame += blameRecord(7, 2000, "  Kind: fix.");
    blame += blameRecord(8, 2000, "");
    blame += blameRecord(9, 2000, "");
    blame += blameRecord(10, 9700, "  Third paragraph, after two blank lines.");

    const auto out = RoadmapDialog::lastTouchFromBlame(blame);

    ASSERT_TRUE(out.contains(QStringLiteral("ANTS-6001")));
    EXPECT_EQ(out.value(QStringLiteral("ANTS-6001")), 9700)
        << "the indented paragraphs after the blank lines (author-times 9000 "
           "and 9700) are part of ANTS-6001's body; the date must be the "
           "newest of them, not the first paragraph's 2000";
}

// INV-6, the other half — a blank line NOT followed by an indented line
// still ends the block, and nothing after it counts.
TEST(RoadmapLastTouchBlameWorker, Inv6BlankLineBeforeUnindentedTextEndsBlock) {
    QByteArray blame;
    blame += blameRecord(1, 2000,
        "- \xF0\x9F\x9A\xA7 [ANTS-6002] **Then column-0 prose.**");
    blame += blameRecord(2, 3000, "  Kind: fix.");
    blame += blameRecord(3, 3000, "");
    blame += blameRecord(4, 9000, "Prose at column 0, not this item's.");
    blame += blameRecord(5, 9000, "  Indented, but under the prose.");
    blame += blameRecord(6, 2000,
        "- \xF0\x9F\x9A\xA7 [ANTS-6003] **Then a new bullet.**");
    blame += blameRecord(7, 4000, "  Kind: fix.");
    blame += blameRecord(8, 4000, "");
    blame += blameRecord(9, 9500,
        "- \xF0\x9F\x9A\xA7 [ANTS-6004] **Newer neighbour, block ends at EOF.**");
    blame += blameRecord(10, 5000, "");

    const auto out = RoadmapDialog::lastTouchFromBlame(blame);

    EXPECT_EQ(out.value(QStringLiteral("ANTS-6002")), 3000)
        << "column-0 prose after a blank line ends ANTS-6002's block; its "
           "9000 must not count";
    EXPECT_EQ(out.value(QStringLiteral("ANTS-6003")), 4000)
        << "a new bullet after a blank line ends ANTS-6003's block; the "
           "neighbour's 9500 must not count";
    EXPECT_EQ(out.value(QStringLiteral("ANTS-6004")), 9500)
        << "a trailing blank line at EOF ends the block without changing "
           "the date";
}

// INV-7 (ANTS-7268) — a `* ` bullet is a bullet to the parser and the card
// walk, so a `* 🚧 [ID]` item gets its date like a `- ` one.
TEST(RoadmapLastTouchBlameWorker, Inv7AsteriskBulletGetsADate) {
    QByteArray blame;
    blame += blameRecord(1, 1000, "## Now");
    blame += blameRecord(2, 1000, "");
    blame += blameRecord(3, 2000,
        "* \xF0\x9F\x9A\xA7 [ANTS-6101] **An asterisk bullet.**");
    blame += blameRecord(4, 7000, "  Kind: fix.");
    blame += blameRecord(5, 1000, "");
    blame += blameRecord(6, 3000,
        "- \xF0\x9F\x9A\xA7 [ANTS-6102] **A dash bullet after it.**");

    const auto out = RoadmapDialog::lastTouchFromBlame(blame);

    EXPECT_EQ(out.value(QStringLiteral("ANTS-6101")), 7000)
        << "a `* ` in-progress bullet must be dated from its own block";
    EXPECT_EQ(out.value(QStringLiteral("ANTS-6102")), 3000);
}
