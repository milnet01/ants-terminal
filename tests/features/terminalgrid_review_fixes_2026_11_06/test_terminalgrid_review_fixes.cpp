// Feature test: the smaller terminal-grid fixes from the 2026-11-06 reviews
// (ANTS-6653). See spec.md. Drives TerminalGrid through VtParser, or
// processAction where the parser cannot produce the action.

#include "inlineimagedecode.h"
#include "terminalgrid.h"
#include "vtparser.h"
#include "../../_support/xdg_guard.h"

#include <QBuffer>
#include <QByteArray>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QTemporaryDir>

#include <clocale>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

struct Term {
    explicit Term(int rows = 24, int cols = 80) : grid(rows, cols) {
        grid.setOsc133KeyForTest(QByteArray());  // verifier off, whatever the host has
        grid.setResponseCallback([this](const std::string &r) { replies.push_back(r); });
    }
    void feed(const std::string &bytes) {
        parser.feed(bytes.data(), static_cast<int>(bytes.size()));
    }
    TerminalGrid grid;
    VtParser parser{[this](const VtAction &a) { grid.processAction(a); }};
    std::vector<std::string> replies;
};

QByteArray imageBytes(int w, int h, const char *format) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(qRgb(40, 120, 200));
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, format);
    return bytes;
}

std::string pngBase64(int w, int h) {
    return imageBytes(w, h, "PNG").toBase64().toStdString();
}

std::string apc(const std::string &keys, const std::string &data = "") {
    return "\x1b_G" + keys + ";" + data + "\x1b\\";
}

void ris(TerminalGrid &g) {
    VtAction a;
    a.type = VtAction::EscDispatch;
    a.finalChar = 'c';
    g.processAction(a);
}

}  // namespace

// INV-1 — a CSI with a private marker is not its marker-free namesake.
TEST(TerminalGridReviewFixes, Inv1MarkedCsiIsNotItsNamesake) {
    Term t;
    t.feed("A");
    t.feed("\x1b[?1;1;0S");   // XTSMGRAPHICS, not SU
    t.feed("\x1b[?5;10r");    // XTRESTORE, not DECSTBM (which homes the cursor)
    EXPECT_EQ(t.grid.cellAt(0, 0).codepoint, uint32_t{'A'}) << "CSI ? S scrolled the screen";
    EXPECT_EQ(t.grid.cursorCol(), 1) << "CSI ? r was taken as DECSTBM";
    t.feed("\x1b[?2J");       // DECSED still erases
    EXPECT_EQ(t.grid.cellAt(0, 0).codepoint, uint32_t{' '});
    t.feed("\x1b[1;1HB\x1b[1;1H\x1b[?K");   // DECSEL still erases
    EXPECT_EQ(t.grid.cellAt(0, 0).codepoint, uint32_t{' '}) << "CSI ? K did not erase";
}

// INV-2 — XTGETTCAP (`DCS + q … ST`) is not decoded as Sixel.
TEST(TerminalGridReviewFixes, Inv2XtgettcapIsNotSixel) {
    Term t;
    t.feed("\x1bP+q4d73\x1b\\");
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "XTGETTCAP placed a Sixel image";
}

// INV-3 — Kitty replies only to a command naming its image, and honours q=.
TEST(TerminalGridReviewFixes, Inv3KittyRepliesFollowIAndQ) {
    Term t;
    t.feed(apc("a=q,s=1,v=1,f=24", "AAAA"));
    EXPECT_TRUE(t.replies.empty()) << "a query with no i= was answered";
    t.feed(apc("a=q,i=5,q=1,s=1,v=1,f=24", "AAAA"));
    EXPECT_TRUE(t.replies.empty()) << "q=1 did not silence the OK";
    t.feed(apc("a=q,i=5,s=1,v=1,f=24", "AAAA"));
    ASSERT_EQ(t.replies.size(), 1u);
    EXPECT_EQ(t.replies.back(), "\x1b_Gi=5;OK\x1b\\");
    const std::string junk = QByteArray("not an image").toBase64().toStdString();
    t.feed(apc("a=T,f=100,i=6,q=1", junk));
    ASSERT_EQ(t.replies.size(), 2u) << "q=1 silenced an error";
    EXPECT_EQ(t.replies.back(), "\x1b_Gi=6;ENODATA\x1b\\");
    t.feed(apc("a=T,f=100,i=6,q=2", junk));
    EXPECT_EQ(t.replies.size(), 2u) << "q=2 did not silence the error";
}

// INV-4 — entering the alternate screen leaves no wide or wrap flags behind.
TEST(TerminalGridReviewFixes, Inv4AltScreenEntryClearsCellFlags) {
    std::setlocale(LC_CTYPE, "");
    Term t(24, 10);
    t.feed("\xe4\xbd\xa0" "abcdefghij");  // a wide char, then a wrap
    ASSERT_TRUE(t.grid.cellAt(0, 0).isWideChar) << "setup: no wide char";
    ASSERT_TRUE(t.grid.screenLineWrapped(0)) << "setup: no soft wrap";
    t.feed("\x1b[?1049h");
    EXPECT_FALSE(t.grid.cellAt(0, 0).isWideChar);
    EXPECT_FALSE(t.grid.cellAt(0, 1).isWideCont);
    EXPECT_FALSE(t.grid.screenLineWrapped(0));
}

// INV-5 — a narrowing resize drops blank bottom rows before content.
TEST(TerminalGridReviewFixes, Inv5ReflowDropsBlankRowsFirst) {
    Term t(10, 20);
    t.feed("0123456789abcdefghi\r\n$ ");
    t.grid.resize(5, 10);
    EXPECT_EQ(t.grid.scrollbackSize(), 0) << "content went to scrollback ahead of blank rows";
    EXPECT_EQ(t.grid.cellAt(0, 0).codepoint, uint32_t{'0'});
    EXPECT_EQ(t.grid.cellAt(2, 0).codepoint, uint32_t{'$'});
}

// INV-6 — DCH and ICH move OSC 8 links with their text; DCH breaks a wide pair.
TEST(TerminalGridReviewFixes, Inv6CharEditsMoveLinksAndBreakPairs) {
    {
        Term t;
        t.feed("ab\x1b]8;;http://x\x1b\\link\x1b]8;;\x1b\\");
        ASSERT_EQ(t.grid.screenHyperlinks(0).size(), 1u);
        t.feed("\x1b[1;1H\x1b[1P");   // DCH 1 at column 0
        ASSERT_EQ(t.grid.screenHyperlinks(0).size(), 1u);
        EXPECT_EQ(t.grid.screenHyperlinks(0)[0].startCol, 1);
        EXPECT_EQ(t.grid.screenHyperlinks(0)[0].endCol, 4);
        t.feed("\x1b[2@");            // ICH 2 at column 0
        ASSERT_EQ(t.grid.screenHyperlinks(0).size(), 1u);
        EXPECT_EQ(t.grid.screenHyperlinks(0)[0].startCol, 3);
        EXPECT_EQ(t.grid.screenHyperlinks(0)[0].endCol, 6);
    }
    {
        Term t;
        t.feed("ab\x1b]8;;http://x\x1b\\link\x1b]8;;\x1b\\");
        t.feed("\x1b[1;4H\x1b[1P");   // DCH inside the link splits it
        EXPECT_TRUE(t.grid.screenHyperlinks(0).empty()) << "the split link survived";
    }
    {
        std::setlocale(LC_CTYPE, "");
        Term t;
        t.feed("a\xe4\xbd\xa0" "b");
        ASSERT_TRUE(t.grid.cellAt(0, 1).isWideChar) << "setup: no wide char";
        t.feed("\x1b[1;3H\x1b[1P");   // delete the continuation half
        EXPECT_FALSE(t.grid.cellAt(0, 1).isWideChar) << "the lead kept its wide flag";
    }
}

// INV-7 — a truncated OSC 1337 image is refused.
TEST(TerminalGridReviewFixes, Inv7TruncatedOsc1337IsRefused) {
    TerminalGrid grid(24, 80);
    VtAction a;
    a.type = VtAction::OscEnd;
    a.payload = "1337;File=inline=1:" + pngBase64(16, 16);
    a.truncated = true;
    grid.processAction(a);
    EXPECT_TRUE(grid.inlineImages().empty());
}

// INV-8 — command output starting on line 0 is read from line 0.
TEST(TerminalGridReviewFixes, Inv8OutputAtLineZero) {
    Term t;
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07\x1b]133;C\x07");
    ASSERT_EQ(t.grid.promptRegions().size(), 1u);
    EXPECT_EQ(t.grid.promptRegionOutputLines(0).first, 0);
}

// INV-9 — Kitty delete: lowercase removes placements, uppercase frees data.
TEST(TerminalGridReviewFixes, Inv9KittyDeleteSelectors) {
    Term t;
    const std::string png = pngBase64(4, 4);
    t.feed(apc("a=T,f=100,i=7,q=2", png));
    ASSERT_EQ(t.grid.inlineImages().size(), 1u);
    t.feed(apc("a=d,d=i,i=7,q=2"));
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "d=i left the placement";
    t.feed(apc("a=p,i=7,q=2"));
    EXPECT_EQ(t.grid.inlineImages().size(), 1u) << "d=i freed the image data";
    t.feed(apc("a=d,d=I,i=7,q=2"));
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "d=I left the placement";
    t.feed(apc("a=p,i=7,q=2"));
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "d=I kept the image data";
    t.feed(apc("a=T,f=100,i=8,q=2", png));
    t.feed(apc("a=d,d=A,q=2"));
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "d=A did nothing";
    t.feed(apc("a=p,i=8,q=2"));
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "d=A kept the image data";
    t.feed(apc("a=T,f=100,i=9,q=2", png));
    t.feed(apc("a=d,d=a,q=2"));
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "d=a left the placement";
    t.feed(apc("a=p,i=9,q=2"));
    EXPECT_EQ(t.grid.inlineImages().size(), 1u) << "d=a freed the image data";
}

// INV-10 — each screen keeps its own Kitty keyboard flag stack.
TEST(TerminalGridReviewFixes, Inv10KittyKeyboardStackPerScreen) {
    Term t;
    t.feed("\x1b[>1u");
    ASSERT_EQ(t.grid.kittyKeyFlags(), 1);
    t.feed("\x1b[?1049h");
    EXPECT_EQ(t.grid.kittyKeyFlags(), 0) << "the alternate screen took the main stack";
    t.feed("\x1b[>3u");
    t.feed("\x1b[?1049l");
    EXPECT_EQ(t.grid.kittyKeyFlags(), 1) << "the main screen's flags were lost";
    t.feed("\x1b[<u");
    EXPECT_EQ(t.grid.kittyKeyFlags(), 0);
}

// INV-11 — ConEmu OSC 9;N subcommands are not desktop notifications.
TEST(TerminalGridReviewFixes, Inv11ConEmuSubcommandsAreNotNotifications) {
    Term t;
    int fired = 0;
    t.grid.setNotifyCallback([&fired](const QString &, const QString &) { ++fired; });
    t.feed("\x1b]9;9;/home/someone\x1b\\");
    EXPECT_EQ(fired, 0) << "ConEmu's cwd report became a notification";
    t.feed("\x1b]9;42\x1b\\");
    EXPECT_EQ(fired, 1) << "a numeric message stopped notifying";
}

// INV-12 — an iTerm2 width that is not a bare cell count keeps the default.
TEST(TerminalGridReviewFixes, Inv12ITerm2WidthUnits) {
    Term t;
    t.feed("\x1b]1337;File=inline=1;width=100px:" + pngBase64(16, 16) + "\x07");
    ASSERT_EQ(t.grid.inlineImages().size(), 1u);
    EXPECT_EQ(t.grid.inlineImages().back().cellWidth, 2) << "100px read as 100 cells";
    t.feed("\x1b]1337;File=inline=1;width=5:" + pngBase64(16, 16) + "\x07");
    ASSERT_EQ(t.grid.inlineImages().size(), 2u);
    EXPECT_EQ(t.grid.inlineImages().back().cellWidth, 5);
    // Other units, and height= too, keep the default 2x1 for 16x16 pixels.
    for (const char *key : {"width=50%", "width=auto", "height=100px"}) {
        t.feed(std::string("\x1b]1337;File=inline=1;") + key + ":"
               + pngBase64(16, 16) + "\x07");
        EXPECT_EQ(t.grid.inlineImages().back().cellWidth, 2) << key;
        EXPECT_EQ(t.grid.inlineImages().back().cellHeight, 1) << key;
    }
}

// INV-13 — CPR reports the row relative to the scroll region under DECOM.
TEST(TerminalGridReviewFixes, Inv13CprHonoursOriginMode) {
    Term t;
    t.feed("\x1b[5;20r\x1b[?6h\x1b[2;1H\x1b[6n");
    ASSERT_EQ(t.replies.size(), 1u);
    EXPECT_EQ(t.replies.back(), "\x1b[2;1R");
}

// INV-14 — RIS keeps the SGR debug log on and the scrollback-insert pause.
TEST(TerminalGridReviewFixes, Inv14RisKeepsTerminalState) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ants_test::XdgGuard env;
    env.setEnv("XDG_DATA_HOME", dir.path().toLocal8Bit());
    TerminalGrid grid(24, 80);
    grid.setDebugLog(true);
    grid.setDoublingGuardSuspended(true);
    ris(grid);
    EXPECT_TRUE(grid.debugLog()) << "RIS turned the debug log off";
    EXPECT_TRUE(grid.doublingGuardSuspended()) << "RIS cleared the scroll-up pause";
    // An underlined non-ASCII character is logged, if the handle survived.
    ASSERT_TRUE(TerminalGrid::ensureUtf8CType());
    VtParser parser([&grid](const VtAction &a) { grid.processAction(a); });
    parser.feed("\x1b[4m\xc3\xa9", 6);
    grid.setDebugLog(false);
    QFile log(dir.filePath(QStringLiteral("ants-terminal/debug_sgr.log")));
    ASSERT_TRUE(log.open(QIODevice::ReadOnly));
    EXPECT_TRUE(log.readAll().contains("PRINT U+00E9"))
        << "nothing was logged after RIS";
}

// INV-15 — an untyped inline image decodes only as PNG, JPEG or GIF.
TEST(TerminalGridReviewFixes, Inv15UntypedDecodeAllowlist) {
    EXPECT_FALSE(inlineimage::decodeBytes(imageBytes(4, 4, "PNG"), nullptr, 4096).isNull());
    const QByteArray bmp = imageBytes(4, 4, "BMP");
    ASSERT_FALSE(bmp.isEmpty()) << "setup: no BMP writer";
    EXPECT_TRUE(inlineimage::decodeBytes(bmp, nullptr, 4096).isNull())
        << "a BMP reached Qt's format guessing";

    // Qt writes no GIF, so a checked-in 1x1 one.
    const QByteArray gif = QByteArray::fromBase64(
        "R0lGODlhAQABAIAAAP///wAAACH5BAEAAAAALAAAAAABAAEAAAICRAEAOw==");
    const bool haveGif = QImageReader::supportedImageFormats().contains("gif");
    if (haveGif) {
        EXPECT_FALSE(inlineimage::decodeBytes(gif, nullptr, 4096).isNull());
    }
    const QByteArray jpeg = imageBytes(4, 4, "JPEG");  // empty without the JPEG plugin
    if (jpeg.isEmpty() || !haveGif)
        GTEST_SKIP() << "no Qt JPEG or GIF plugin: that half of INV-15 did not run";
    EXPECT_FALSE(inlineimage::decodeBytes(jpeg, nullptr, 4096).isNull());
}

// INV-16 (ANTS-7034) — the positional, z-index and id-range Kitty delete
// selectors. Three placements: image 1 at (row 0, col 0) over 3x2 cells with
// z=1; image 2 at (4, 10) over 2x1 cells with z=-1; image 3, 25x30 pixels at
// (8, 20), which with 10x20-pixel cells covers 3x2 cells.
namespace {
struct KittyScene : Term {
    KittyScene() {
        grid.setCellPixelSize(10, 20);
        const std::string small = pngBase64(4, 4);
        feed("\x1b[1;1H" + apc("a=T,f=100,i=1,c=3,r=2,z=1,q=2", small));
        feed("\x1b[5;11H" + apc("a=T,f=100,i=2,c=2,r=1,z=-1,q=2", small));
        feed("\x1b[9;21H" + apc("a=T,f=100,i=3,q=2", pngBase64(25, 30)));
    }
    std::vector<uint32_t> ids() const {
        std::vector<uint32_t> out;
        for (const InlineImage &im : grid.inlineImages()) out.push_back(im.kittyId);
        return out;
    }
    bool hasData(uint32_t id) {   // a=p places a stored image again
        const size_t before = grid.inlineImages().size();
        feed(apc("a=p,i=" + std::to_string(id) + ",q=2"));
        return grid.inlineImages().size() > before;
    }
};
using Ids = std::vector<uint32_t>;
}  // namespace

TEST(TerminalGridReviewFixes, Inv16KittyPositionalDeleteSelectors) {
    { KittyScene s; ASSERT_EQ(s.ids(), (Ids{1, 2, 3})); }
    { KittyScene s; s.feed(apc("a=d,d=p,x=2,y=2,q=2"));
      EXPECT_EQ(s.ids(), (Ids{2, 3})) << "d=p: the cell (2,2) is image 1's"; }
    { KittyScene s; s.feed(apc("a=d,d=q,x=2,y=2,z=0,q=2"));
      EXPECT_EQ(s.ids(), (Ids{1, 2, 3})) << "d=q: image 1 is at z=1, not 0";
      s.feed(apc("a=d,d=q,x=2,y=2,z=1,q=2"));
      EXPECT_EQ(s.ids(), (Ids{2, 3})); }
    { KittyScene s; s.feed(apc("a=d,d=x,x=12,q=2"));
      EXPECT_EQ(s.ids(), (Ids{1, 3})) << "d=x: column 12 is image 2's"; }
    { KittyScene s; s.feed(apc("a=d,d=x,x=23,q=2"));
      EXPECT_EQ(s.ids(), (Ids{1, 2})) << "d=x: 25 px reach column 23 at 10 px a cell"; }
    { KittyScene s; s.feed(apc("a=d,d=y,y=10,q=2"));
      EXPECT_EQ(s.ids(), (Ids{1, 2})) << "d=y: 30 px reach row 10 at 20 px a cell"; }
    { KittyScene s; s.feed(apc("a=d,d=z,z=-1,q=2"));
      EXPECT_EQ(s.ids(), (Ids{1, 3})) << "d=z: image 2 is at z=-1"; }
    { KittyScene s; s.feed("\x1b[2;3H" + apc("a=d,d=c,q=2"));
      EXPECT_EQ(s.ids(), (Ids{2, 3})) << "d=c: the cursor is on image 1"; }
    { KittyScene s; s.feed(apc("a=d,d=r,x=2,y=3,q=2"));
      EXPECT_EQ(s.ids(), (Ids{1})) << "d=r: ids 2 to 3";
      EXPECT_TRUE(s.hasData(2)) << "d=r kept the data"; }
    { KittyScene s; s.feed(apc("a=d,d=R,x=2,y=3,q=2"));
      EXPECT_EQ(s.ids(), (Ids{1}));
      EXPECT_FALSE(s.hasData(2)) << "d=R kept the data"; }
}

// An uppercase positional selector frees an image's data only when no
// placement of it is left.
TEST(TerminalGridReviewFixes, Inv16KittyUppercaseFreesUnreferencedData) {
    KittyScene s;
    s.feed("\x1b[20;1H" + apc("a=p,i=1,c=1,r=1,q=2"));   // a second placement of 1
    s.feed(apc("a=d,d=P,x=1,y=1,q=2"));
    EXPECT_EQ(s.ids(), (Ids{2, 3, 1})) << "d=P removed the placement at (1,1) only";
    EXPECT_TRUE(s.hasData(1)) << "d=P freed data another placement still uses";
    s.feed(apc("a=d,d=P,x=11,y=5,q=2"));
    EXPECT_FALSE(s.hasData(2)) << "d=P kept the data of an image left unplaced";
}

// INV-17 (ANTS-7035) — Kitty image numbers. A transmission naming only I=
// gets a fresh id, and its reply carries both; a later command naming only
// I= acts on the newest image with that number.
namespace {
// The id in a reply `ESC _G i=<id>,...;<status> ESC \` ends at , or ;.
uint32_t replyId(const std::string &reply) {
    return static_cast<uint32_t>(std::stoul(reply.substr(5, reply.find_first_of(",;") - 5)));
}
}  // namespace

TEST(TerminalGridReviewFixes, Inv17KittyImageNumbers) {
    Term t;
    const std::string small = pngBase64(4, 4);
    t.feed(apc("a=t,f=100,I=13", small));
    ASSERT_EQ(t.replies.size(), 1u);
    const std::string first = t.replies.back();
    EXPECT_EQ(first.substr(first.find_first_of(",;")), ",I=13;OK\x1b\\") << first;
    EXPECT_NE(replyId(first), 0u) << "the image got no id";
    t.feed(apc("a=t,f=100,I=13", small));
    ASSERT_EQ(t.replies.size(), 2u);
    const uint32_t newest = replyId(t.replies.back());
    EXPECT_NE(newest, replyId(first)) << "a second image of number 13 reused the id";
    t.feed(apc("a=p,I=13,q=2"));
    ASSERT_EQ(t.grid.inlineImages().size(), 1u);
    EXPECT_EQ(t.grid.inlineImages().back().kittyId, newest) << "a=p did not take the newest";
    t.feed(apc("a=d,d=n,I=13,q=2"));
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "d=n left the placement";
    t.feed(apc("a=t,f=100,I=7,m=1", small.substr(0, 8)));
    t.feed(apc("m=0", small.substr(8)));
    ASSERT_EQ(t.replies.size(), 3u);
    EXPECT_EQ(t.replies.back().substr(t.replies.back().find_first_of(",;")), ",I=7;OK\x1b\\")
        << "a chunked transmission lost its number";
    t.feed(apc("a=T,f=100,I=21,q=2", small));
    t.feed(apc("a=d,d=N,I=21,q=2"));
    t.feed(apc("a=p,I=21,q=2"));
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "d=N kept the image data";
    t.feed(apc("a=t,f=100,i=4,I=5", small));
    EXPECT_EQ(t.replies.back().rfind("\x1b_Gi=4,I=5;EINVAL", 0), 0u) << t.replies.back();
}

// INV-19 (ANTS-7234) — a reply to a command that gives p= carries it after
// i= and I=, as Kitty's own replies do.
TEST(TerminalGridReviewFixes, Inv19KittyReplyEchoesPlacementId) {
    Term t;
    t.feed(apc("a=T,f=100,i=9,p=3", pngBase64(4, 4)));
    ASSERT_EQ(t.replies.size(), 1u);
    EXPECT_EQ(t.replies.back(), "\x1b_Gi=9,p=3;OK\x1b\\");
    t.feed(apc("a=p,i=9,I=0,p=4"));
    ASSERT_EQ(t.replies.size(), 2u);
    EXPECT_EQ(t.replies.back(), "\x1b_Gi=9,p=4;OK\x1b\\");
    t.feed(apc("a=p,i=9"));
    ASSERT_EQ(t.replies.size(), 3u);
    EXPECT_EQ(t.replies.back(), "\x1b_Gi=9;OK\x1b\\") << "no p= given, none echoed";
}

// INV-18 (ANTS-7232) — a Kitty placement given one side in cells takes the
// other from the image's aspect ratio. With 10x20-pixel cells, a 40x20-pixel
// image given r=2 is 40 px tall, so 80 px (8 cells) wide; given c=4 it is
// 40 px wide, so 20 px (1 cell) tall.
TEST(TerminalGridReviewFixes, Inv18KittyOneSideFollowsAspectRatio) {
    const auto placed = [](const std::string &keys, bool cellKnown) {
        Term t;
        if (cellKnown) t.grid.setCellPixelSize(10, 20);
        t.feed(apc("a=T,f=100,q=2," + keys, pngBase64(40, 20)));
        EXPECT_EQ(t.grid.inlineImages().size(), 1u);
        const InlineImage im = t.grid.inlineImages().empty() ? InlineImage{} : t.grid.inlineImages().back();
        return std::tuple(im.cellWidth, im.cellHeight, im.pixelSized);
    };
    EXPECT_EQ(placed("r=2", true), std::tuple(8, 2, false)) << "r= alone";
    EXPECT_EQ(placed("c=4", true), std::tuple(4, 1, false)) << "c= alone";
    EXPECT_EQ(placed("c=5", true), std::tuple(5, 2, false)) << "1.25 cells round up";
    EXPECT_EQ(placed("c=3,r=5", true), std::tuple(3, 5, false)) << "both given";
    EXPECT_EQ(placed("r=2", false), std::tuple(40, 20, true)) << "no cell size: pixel size kept";
}

// INV-20 (ANTS-7257) — a reset (ESC c) keeps the cell size the widget
// reported: it describes the font, not the stream. With 10x20-pixel cells a
// 40x20-pixel image given r=2 is 8 cells wide, as INV-18 measures.
TEST(TerminalGridReviewFixes, Inv20RisKeepsCellPixelSize) {
    Term t;
    t.grid.setCellPixelSize(10, 20);
    ris(t.grid);
    t.feed(apc("a=T,f=100,q=2,r=2", pngBase64(40, 20)));
    ASSERT_EQ(t.grid.inlineImages().size(), 1u);
    const InlineImage &im = t.grid.inlineImages().back();
    EXPECT_EQ(std::tuple(im.cellWidth, im.cellHeight, im.pixelSized), std::tuple(8, 2, false))
        << "after RIS the grid no longer knew the cell size";
}

// INV-21 (ANTS-7257) — ECH and EL leave no half of a wide character: an erase
// that takes one half clears the other. Two wide characters fill columns 0-3.
namespace {
// Every wide first half has its continuation to its right, and every
// continuation has its first half to its left.
std::string widePairFault(const TerminalGrid &g) {
    for (int c = 0; c < g.cols(); ++c) {
        const Cell &cell = g.cellAt(0, c);
        if (cell.isWideChar && (c + 1 >= g.cols() || !g.cellAt(0, c + 1).isWideCont))
            return "column " + std::to_string(c) + " is a first half with no continuation";
        if (cell.isWideCont && (c == 0 || !g.cellAt(0, c - 1).isWideChar))
            return "column " + std::to_string(c) + " is a continuation with no first half";
    }
    return {};
}
}  // namespace

TEST(TerminalGridReviewFixes, Inv21EraseBreaksWidePairs) {
    std::setlocale(LC_CTYPE, "");
    const std::string twoWide = "\xe4\xbd\xa0\xe4\xbd\xa0";
    const auto after = [&](const std::string &erase) {
        Term t;
        t.feed(twoWide + erase);
        return widePairFault(t.grid);
    };
    EXPECT_EQ(after("\x1b[1;2H\x1b[X"), "") << "ECH from a continuation";
    EXPECT_EQ(after("\x1b[1;1H\x1b[3X"), "") << "ECH ending on a first half";
    EXPECT_EQ(after("\x1b[1;2H\x1b[K"), "") << "EL 0 from a continuation";
    EXPECT_EQ(after("\x1b[1;3H\x1b[1K"), "") << "EL 1 ending on a first half";
}

// INV-22
TEST(TerminalGridReviewFixes, Inv22OnlyMovesAndErasesEndAPendingWrap) {
    const auto secondRow = [](const std::string &between) {
        Term t(3, 5);
        t.feed("abcde" + between + "f");
        std::string row;
        for (int c = 0; c < 5; ++c) row += static_cast<char>(t.grid.cellAt(0, c).codepoint);
        row += t.grid.screenLineWrapped(0) ? "+" : "|";
        return row + static_cast<char>(t.grid.cellAt(1, 0).codepoint);
    };
    for (const char *keep : {"", "\x1b[m", "\x1b[31m", "\x1b(B", "\x1b[?25l", "\x1b[6n", "\x07",
                             "\x1b]0;title\x1b\\", "\x1b=", "\x1b[>1u", "\x1b""7\x1b[H\x1b""8"})
        EXPECT_EQ(secondRow(keep), "abcde+f") << "after ESC" << std::string(keep).substr(keep[0] ? 1 : 0);
    EXPECT_EQ(secondRow("\x1b[D"), "abcfe| ") << "a cursor move";
    EXPECT_EQ(secondRow("\x1b[K"), "abcdf| ") << "an erase";
    EXPECT_EQ(secondRow("\x1b[?7l\x1b[?7h"), "abcdf| ") << "DECAWM";
}

namespace {

// A 10x20 screen of 8x16-pixel cells, with a 2x2-cell Kitty image at the row
// (1-based) given and the cursor left on it.
struct ImageTerm : Term {
    explicit ImageTerm(int row = 5) : Term(10, 20) {
        grid.setCellPixelSize(8, 16);
        feed("\x1b[" + std::to_string(row) + ";1H" + image());
    }
    static std::string image() { return apc("a=T,f=100,i=1,C=1,q=2", pngBase64(16, 32)); }
    // The image's screen row, or 99 when it is gone.
    int row() const {
        return grid.inlineImages().empty() ? 99 : grid.inlineImages().front().row;
    }
};

}  // namespace

// INV-23
TEST(TerminalGridReviewFixes, Inv23ImagesMoveWithTheirText) {
    ImageTerm t;
    ASSERT_EQ(t.row(), 4);
    t.feed("\x1b[10;1H\n\n");
    EXPECT_EQ(t.row(), 2) << "two lines scrolled";
    t.feed("\x1b[1;1H\x1b[L");
    EXPECT_EQ(t.row(), 3) << "a line was inserted above";
    t.feed("\x1b[M");
    EXPECT_EQ(t.row(), 2) << "that line was deleted";
    t.feed("\x1b[T");
    EXPECT_EQ(t.row(), 3) << "the screen scrolled down";
    t.feed("\x1b[10;1H" + std::string(6, '\n'));
    EXPECT_EQ(t.row(), -3) << "it stays with its text in the scrollback";
    t.grid.clearScrollback();
    EXPECT_EQ(t.row(), 99) << "its text is gone";

    ImageTerm region;
    region.feed("\x1b[3;8r\x1b[8;1H\n\n");
    EXPECT_EQ(region.row(), 2);
    region.feed("\x1b[8;1H\n");
    EXPECT_EQ(region.row(), 99) << "it left the scroll region";

    ImageTerm alt;
    alt.feed("\x1b[?1049h\x1b[2;1H" + ImageTerm::image() + "\x1b[10;1H\n\n");
    EXPECT_EQ(alt.row(), -1) << "its lower half is still on the screen";
    alt.feed("\n");
    EXPECT_EQ(alt.row(), 99) << "the alternate screen has no scrollback to keep it in";
    alt.feed("\x1b[?1049l");
    EXPECT_EQ(alt.row(), 4) << "the main screen's image did not move";
}

TEST(TerminalGridReviewFixes, Inv23ErasingTheTextErasesTheImage) {
    const auto rowAfter = [](const std::string &bytes) {
        ImageTerm t;
        t.feed(bytes);
        return t.row();
    };
    EXPECT_EQ(rowAfter("\x1b[2J"), 99);
    EXPECT_EQ(rowAfter("\x1b[5;1H\x1b[J"), 99);
    EXPECT_EQ(rowAfter("\x1b[7;1H\x1b[J"), 4) << "only what is below was erased";
    EXPECT_EQ(rowAfter("\x1b[7;1H\x1b[1J"), 99);
    EXPECT_EQ(rowAfter("\x1b[4;1H\x1b[1J"), 4) << "only what is above was erased";
    EXPECT_EQ(rowAfter("\x1b[10;1H" + std::string(8, '\n') + "\x1b[2J"), -4)
        << "it was in the scrollback";
}

TEST(TerminalGridReviewFixes, Inv23ResizingKeepsTheImageOnItsText) {
    ImageTerm shorter;
    shorter.feed("\x1b[10;1Hx");
    shorter.grid.resize(6, 20);
    EXPECT_EQ(shorter.row(), 0) << "four lines went to the scrollback";

    Term narrower(10, 20);
    narrower.grid.setCellPixelSize(8, 16);
    narrower.feed("0123456789abcde\r\nx" + ImageTerm::image() + "\r\ny");
    narrower.grid.resize(10, 10);
    ASSERT_EQ(narrower.grid.inlineImages().size(), 1u);
    EXPECT_EQ(narrower.grid.cellAt(2, 0).codepoint, uint32_t{'x'}) << "setup: the line above wraps";
    EXPECT_EQ(narrower.grid.inlineImages().front().row, 2);
}

// INV-24
TEST(TerminalGridReviewFixes, Inv24TheCursorMovesPastAnImage) {
    struct Case { const char *name; std::string bytes; int row, col; };
    const std::string sixel = "\x1bPq\"1;1;16;32#0;2;0;0;0#0!16~";
    const std::string kitty = "a=T,f=100,i=1,q=2";
    for (const Case &c : {
             Case{"sixel", sixel + "\x1b\\", 3, 5},
             Case{"sixel, new line at its end", sixel + "-\x1b\\", 4, 5},
             Case{"kitty", apc(kitty, pngBase64(16, 32)), 3, 7},
             Case{"kitty, C=1", apc(kitty + ",C=1", pngBase64(16, 32)), 2, 5},
             Case{"kitty to the last column", apc(kitty, pngBase64(120, 32)), 4, 0},
             Case{"iterm2", "\x1b]1337;File=inline=1;height=3:" + pngBase64(16, 32) + "\x07", 5, 0}}) {
        Term t(10, 20);
        t.grid.setCellPixelSize(8, 16);
        t.feed("\x1b[3;6H" + c.bytes);
        ASSERT_EQ(t.grid.inlineImages().size(), 1u) << c.name;
        EXPECT_EQ(t.grid.cursorRow(), c.row) << c.name;
        EXPECT_EQ(t.grid.cursorCol(), c.col) << c.name;
        EXPECT_EQ(t.grid.inlineImages().front().row, 2) << c.name;

        // On the last row the screen scrolls, and the image with it.
        Term b(10, 20);
        b.grid.setCellPixelSize(8, 16);
        b.feed("\x1b[10;6H" + c.bytes);
        EXPECT_EQ(b.grid.cursorRow(), 9) << c.name;
        EXPECT_EQ(b.grid.inlineImages().front().row, 9 - (c.row - 2)) << c.name;
    }
}

// INV-25
TEST(TerminalGridReviewFixes, Inv25AKittyQueryIsAnsweredByTryingIt) {
    Term t;
    const auto reply = [&t](const std::string &keys, const std::string &data) {
        t.replies.clear();
        t.feed(apc("a=q,i=5," + keys, data));
        return t.replies.empty() ? std::string() : t.replies.back();
    };
    EXPECT_EQ(reply("s=1,v=1,f=24", "AAAA"), "\x1b_Gi=5;OK\x1b\\");
    EXPECT_EQ(t.grid.kittyImage(5), nullptr) << "a query stored its image";
    EXPECT_NE(reply("s=1,v=1,f=24", "").find(";ENODATA"), std::string::npos);
    const std::string path = QByteArray("/nonexistent-ants-8045.png").toBase64().toStdString();
    EXPECT_NE(reply("f=100,t=f", path).find(";EBADF"), std::string::npos);
    EXPECT_NE(reply("s=1,v=1,f=24,t=s", path).find(";EINVAL"), std::string::npos)
        << "shared memory is not supported";
}

// INV-26
TEST(TerminalGridReviewFixes, Inv26DecLineDrawingPrintsBoxes) {
    std::setlocale(LC_CTYPE, "");
    const auto printed = [](const std::string &bytes) {
        Term t(4, 40);
        t.feed(bytes);
        QString row;
        for (int c = 0; c < t.grid.cursorCol(); ++c)
            row += QChar(static_cast<ushort>(t.grid.cellAt(0, c).codepoint));
        return row.toStdString();
    };
    EXPECT_EQ(printed("\x1b(0lqqk\x1b(Bq"), "┌──┐q");
    EXPECT_EQ(printed("\x1b(0A x~\x1b(B"), "A │·") << "only 0x5F to 0x7E are drawn";
    EXPECT_EQ(printed("\x1b)0q\x0eq\x0fq"), "q─q") << "G1, picked by SO and dropped by SI";
    EXPECT_EQ(printed("\x1b(0\x1b" "7\x1b(Bq\x1b" "8qq"), "──") << "DECRC brings it back";
    EXPECT_EQ(printed("\x1b(0\x1b[!pq"), "q") << "a soft reset ends it";
    EXPECT_EQ(printed("\x1b(0\x1b" "cq"), "q") << "a full reset ends it";
    EXPECT_EQ(printed("\x1b(0\xc3\xa9q\x1b[2b"), "é───") << "text and REP";
}

// INV-27
TEST(TerminalGridReviewFixes, Inv27PromptsStayInLineOrder) {
    const std::string prompt = "\x1b]133;A\x07$ \x1b]133;B\x07";
    const std::string run = prompt + "x\r\n\x1b]133;C\x07out\r\n\x1b]133;D;1\x07";
    Term t(10, 20);
    t.feed(run + run + prompt + "\x1b[H\x1b[2J" + prompt);
    ASSERT_EQ(t.grid.promptRegions().size(), 1u) << "the erased prompts are gone";
    EXPECT_EQ(t.grid.promptRegions()[0].startLine, 0);

    // The running command's own region outlives its erase, for the D to come.
    Term c(10, 20);
    c.feed(run + prompt + "clear\r\n\x1b]133;C\x07\x1b[H\x1b[2J");
    ASSERT_EQ(c.grid.promptRegions().size(), 1u);
    c.feed("\x1b]133;D;3\x07");
    EXPECT_EQ(c.grid.promptRegions()[0].exitCode, 3);

    // The output start follows the text through eviction and a re-wrap.
    Term s(5, 20);
    s.grid.setMaxScrollback(1000);
    s.feed(run);
    for (int i = 0; i < 1200; ++i) s.feed("old\r\n");
    s.feed(prompt + "y\r\n\x1b]133;C\x07");
    for (int i = 0; i < 10; ++i) s.feed("a longer line of text\r\n");
    s.feed("\x1b]133;D;1\x07");
    ASSERT_FALSE(s.grid.promptRegions().empty());
    EXPECT_EQ(s.grid.commandOutputStartLine(), s.grid.promptRegions().back().outputStartLine);
    s.grid.resize(5, 12);
    EXPECT_EQ(s.grid.commandOutputStartLine(), s.grid.promptRegions().back().outputStartLine);
    for (int i = 0; i < 1200; ++i) s.feed("more\r\n");
    EXPECT_EQ(s.grid.commandOutputStartLine(), 0) << "its first lines were evicted";
}

// INV-28
TEST(TerminalGridReviewFixes, Inv28RewrapAddsNoSpaceToWideText) {
    std::setlocale(LC_CTYPE, "");
    const std::string text = "漢字仮名交文章例題";
    const auto joined = [](const TerminalGrid &g) {
        QString out;
        const auto add = [&out](const std::vector<Cell> &cells) {
            for (const Cell &c : cells)
                if (!c.isWideCont && c.codepoint != 0) out += QChar(static_cast<ushort>(c.codepoint));
        };
        for (int i = 0; i < g.scrollbackSize(); ++i) add(g.scrollbackLine(i));
        for (int r = 0; r < g.rows(); ++r) add(g.screenRowCells(r));
        return out.trimmed().toStdString();
    };
    Term t(6, 9);   // an odd width: every wrap leaves its last column empty
    t.feed(text);
    EXPECT_EQ(joined(t.grid), text);
    for (const int cols : {10, 7, 12, 5, 18}) {
        t.grid.resize(6, cols);
        EXPECT_EQ(joined(t.grid), text) << cols << " columns";
    }
    EXPECT_EQ(t.grid.cellAt(0, 16).codepoint, uint32_t{U'題'}) << "all on one row again";

    // A space the program printed there is kept.
    Term sp(4, 5);
    sp.feed("漢漢 漢");
    sp.grid.resize(4, 10);
    EXPECT_EQ(sp.grid.cellAt(0, 4).codepoint, uint32_t{' '});
    EXPECT_EQ(sp.grid.cellAt(0, 5).codepoint, uint32_t{U'漢'});
}

// INV-29
TEST(TerminalGridReviewFixes, Inv29LinksCoverTheirTextOnly) {
    const std::string open = "\x1b]8;;https://example.com\x07", close = "\x1b]8;;\x07";
    Term edge(4, 10);
    edge.feed(open + "0123456789" + close);
    ASSERT_EQ(edge.grid.screenHyperlinks(0).size(), 1u);
    EXPECT_EQ(edge.grid.screenHyperlinks(0)[0].endCol, 9);

    Term alt(12, 20);
    alt.feed("\x1b[11;1H\x1b[?1049h\x1b[3;1H" + open + "x\x1b[?1049l" + close);
    for (int r = 0; r < 12; ++r) EXPECT_TRUE(alt.grid.screenHyperlinks(r).empty()) << r;

    Term rep(4, 20);
    rep.feed("abc");
    for (int i = 0; i < 100; ++i) rep.grid.addRowHyperlink(0, 0, 2, "https://example.com");
    EXPECT_EQ(rep.grid.screenHyperlinks(0).size(), 1u);
}

// INV-30
TEST(TerminalGridReviewFixes, Inv30ReportsSayWhatIsTrue) {
    Term t;
    t.feed("\x1b[c\x1b[?996n");
    t.grid.setDefaultBg(QColor(Qt::white));
    t.feed("\x1b[?996n");
    ASSERT_EQ(t.replies.size(), 3u);
    EXPECT_EQ(t.replies[0], "\x1b[?62;4;22c") << "4 is Sixel";
    EXPECT_EQ(t.replies[1], "\x1b[?997;1n") << "dark";
    EXPECT_EQ(t.replies[2], "\x1b[?997;2n") << "light";
}

// INV-31
TEST(TerminalGridReviewFixes, Inv31EraseScrollbackKeepsTheScreen) {
    Term t(3, 20);
    t.feed("1\r\n2\r\n3\r\n4\r\nabc");
    ASSERT_GT(t.grid.scrollbackSize(), 0);
    t.feed("\x1b[3J");
    EXPECT_EQ(t.grid.scrollbackSize(), 0);
    EXPECT_EQ(t.grid.cellAt(2, 0).codepoint, uint32_t{'a'});
}

// INV-32
TEST(TerminalGridReviewFixes, Inv32LongPromptIdIsNotKept) {
    Term t;
    t.feed("\x1b]133;A;aid=" + std::string(100000, 'x') + "\x07");
    ASSERT_EQ(t.grid.promptRegions().size(), 1u);
    EXPECT_LE(t.grid.promptRegions()[0].promptId.size(), 256u);
}

// INV-33
TEST(TerminalGridReviewFixes, Inv33KittyCommandsAnswerForWhatTheyDid) {
    Term t;
    const auto reply = [&t](const std::string &keys, const std::string &data = "") {
        t.replies.clear();
        t.feed(apc(keys, data));
        return t.replies.empty() ? std::string() : t.replies.back();
    };
    EXPECT_NE(reply("a=p,i=99").find(";ENOENT"), std::string::npos);
    EXPECT_NE(reply("i=1,f=100", pngBase64(4, 4)).find(";OK"), std::string::npos);
    EXPECT_TRUE(t.grid.inlineImages().empty()) << "with no a=, an image is stored, not shown";
    for (const char *action : {"f", "a", "c"})
        EXPECT_NE(reply(std::string("i=1,f=100,a=") + action, pngBase64(9, 9)).find(";EINVAL"),
                  std::string::npos) << action;
    ASSERT_NE(t.grid.kittyImage(1), nullptr);
    EXPECT_EQ(t.grid.kittyImage(1)->size(), QSize(4, 4)) << "a frame replaced the picture";
    EXPECT_NE(reply("i=2,a=t,f=24,s=1,v=1,o=z", "AAAA").find(";EINVAL"), std::string::npos);

    // A picture placed again under its placement id moves; d=i,p= takes one.
    reply("a=p,i=1,p=1");
    reply("a=p,i=1,p=2");
    reply("a=p,i=1,p=2");
    EXPECT_EQ(t.grid.inlineImages().size(), 2u);
    reply("a=d,d=I,i=1,p=2");
    ASSERT_EQ(t.grid.inlineImages().size(), 1u);
    EXPECT_EQ(t.grid.inlineImages()[0].kittyPlacement, 1u);
    EXPECT_NE(t.grid.kittyImage(1), nullptr) << "a placement still shows it";
    reply("a=d,d=I,i=1,p=1");
    EXPECT_EQ(t.grid.kittyImage(1), nullptr);

    // A file that is no picture answers as a missing one does.
    QTemporaryDir dir;
    const QString path = dir.filePath("notes.txt");
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("some text");
    f.close();
    const std::string there = path.toUtf8().toBase64().toStdString();
    const std::string gone = dir.filePath("gone").toUtf8().toBase64().toStdString();
    for (const char *keys : {"a=q,i=3,t=f,f=24,s=1,v=1", "a=q,i=3,t=f,f=100"})
        EXPECT_EQ(reply(keys, there), reply(keys, gone)) << keys;
    EXPECT_NE(reply("a=q,i=3,t=f,f=100", gone).find(";EBADF"), std::string::npos);
}

// INV-34
TEST(TerminalGridReviewFixes, Inv34AnUnreadableColourChangesNothing) {
    for (const char *cut : {"\x1b[48;5m", "\x1b[48;2;9m", "\x1b[48;5;300m"}) {
        Term t;
        t.feed(std::string(cut) + "X");
        EXPECT_EQ(QColor(t.grid.cellAt(0, 0).attrs.bg), t.grid.defaultBg()) << cut + 1;
    }
    Term t;
    t.feed("\x1b[38;2;1;2;3m\x1b[38;5mX");
    EXPECT_EQ(QColor(t.grid.cellAt(0, 0).attrs.fg), QColor(1, 2, 3));
}

// INV-35
TEST(TerminalGridReviewFixes, Inv35RepeatRepeatsAWideCharacter) {
    std::setlocale(LC_CTYPE, "");
    Term t;
    t.feed("\xe4\xbd\xa0\x1b[2b");
    for (int col : {0, 2, 4})
        EXPECT_EQ(t.grid.cellAt(0, col).codepoint, uint32_t{0x4f60}) << "column " << col;
}

// INV-36
TEST(TerminalGridReviewFixes, Inv36AFullKittyKeyStackDropsItsOldest) {
    Term t;
    for (int i = 0; i < 256; ++i) t.feed("\x1b[>1u");
    t.feed("\x1b[>8u");
    EXPECT_EQ(t.grid.kittyKeyFlags(), 8) << "the push was refused";
    t.feed("\x1b[<1u");
    EXPECT_EQ(t.grid.kittyKeyFlags(), 1);
}

// INV-37
TEST(TerminalGridReviewFixes, Inv37ResetKeepsCountersAndEndsProgress) {
    Term t;
    std::vector<ProgressState> seen;
    t.grid.setProgressCallback([&seen](ProgressState s, int) { seen.push_back(s); });
    t.feed("\x1b]9;4;1;50\x07");
    ASSERT_EQ(seen.size(), 1u);
    const uint64_t before = t.grid.contentRevision();
    t.feed("\x1b" "c");
    EXPECT_GT(t.grid.contentRevision(), before) << "an old value could be seen again";
    ASSERT_EQ(seen.size(), 2u) << "the tab still shows progress";
    EXPECT_EQ(seen.back(), ProgressState::None);
    t.feed("\x1b" "c");
    EXPECT_EQ(seen.size(), 2u) << "there was no progress to end";
}

// INV-38
TEST(TerminalGridReviewFixes, Inv38TabStopsSurviveAResize) {
    Term t(24, 80);
    t.feed("\x1b[1;4H\x1bH\r");   // a stop at column 3
    t.grid.resize(20, 100);
    t.feed("\t");
    EXPECT_EQ(t.grid.cursorCol(), 3);
    t.feed("\x1b[1;81H\t");
    EXPECT_EQ(t.grid.cursorCol(), 88) << "the new columns have the usual stops";
}

// INV-39
TEST(TerminalGridReviewFixes, Inv39EachScreenHasItsOwnSavedCursor) {
    Term t;
    t.feed("\x1b[5;6H\x1b" "7\x1b[?1049h\x1b[10;11H\x1b" "7\x1b[?1049l\x1b" "8");
    EXPECT_EQ(t.grid.cursorRow(), 4);
    EXPECT_EQ(t.grid.cursorCol(), 5);
}

// INV-40
TEST(TerminalGridReviewFixes, Inv40TheAttributeReportHasTheColours) {
    Term t;
    t.feed("\x1b[1;38;5;200;48;2;1;2;3m\x1bP$qm\x1b\\");
    ASSERT_EQ(t.replies.size(), 1u);
    EXPECT_EQ(t.replies[0], "\x1bP1$r0;1;38;5;200;48;2;1;2;3m\x1b\\");
    t.feed("\x1b[0m\x1bP$qm\x1b\\");
    EXPECT_EQ(t.replies.back(), "\x1bP1$r0m\x1b\\") << "the default colours are not listed";
}

// INV-41
TEST(TerminalGridReviewFixes, Inv41TheDebugLogIsForItsOwnerOnly) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ants_test::XdgGuard env;
    env.setEnv("XDG_DATA_HOME", dir.path().toLocal8Bit());
    TerminalGrid grid(24, 80);
    grid.setDebugLog(true);
    const auto others = QFile::permissions(dir.filePath("ants-terminal/debug_sgr.log"))
                        & (QFile::ReadGroup | QFile::ReadOther | QFile::WriteGroup | QFile::WriteOther);
    EXPECT_EQ(int(others), 0);
    EXPECT_TRUE(QFile::exists(dir.filePath("ants-terminal/debug_sgr.log")));
}

// INV-42
TEST(TerminalGridReviewFixes, Inv42KittyCacheIdsAndSizes) {
    Term t;
    const std::string png = pngBase64(4, 4);
    for (int id = 1; id <= 200; ++id) t.feed(apc("a=t,q=2,f=100,i=" + std::to_string(id), png));
    ASSERT_NE(t.grid.kittyImage(1), nullptr) << "setup: 200 images fit";
    t.feed(apc("a=t,q=2,f=100,i=200", png));
    EXPECT_NE(t.grid.kittyImage(1), nullptr) << "sending an image again pushed another out";

    t.feed(apc("a=t,q=2,f=100,i=3000000000", png));
    t.feed(apc("a=d,d=R,x=3000000000,y=3000000001"));
    EXPECT_EQ(t.grid.kittyImage(3000000000u), nullptr);

    t.feed(apc("a=T,q=2,f=100,i=7,c=0,r=0", png));
    ASSERT_EQ(t.grid.inlineImages().size(), 1u);
    EXPECT_GT(t.grid.inlineImages()[0].cellWidth, 0);
    EXPECT_GT(t.grid.inlineImages()[0].cellHeight, 0);
}

// INV-43
TEST(TerminalGridReviewFixes, Inv43SixelHueAndLongRepeats) {
    Term t;
    t.feed("\x1bPq#20;1;120;50;100#20~\x1b\\");
    ASSERT_EQ(t.grid.inlineImages().size(), 1u);
    EXPECT_EQ(QColor(t.grid.inlineImages()[0].image.pixel(0, 0)), QColor(Qt::red))
        << "Sixel's hue 120 is red";
    // Enough repeats to pass an int's end; the sanitizer build sees it.
    std::string wide;
    for (int i = 0; i < 600000; ++i) wide += "!4096?";
    EXPECT_GT(inlineimage::sixelSize(wide, 0).width(), 4096);
}
