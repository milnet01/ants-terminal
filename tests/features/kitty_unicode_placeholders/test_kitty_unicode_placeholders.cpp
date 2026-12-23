// Feature test: Kitty Unicode placeholders and file transmission.
// See spec.md (ANTS-7203).

#include "kittyplaceholder.h"
#include "terminalgrid.h"
#include "vtparser.h"

#include <QBuffer>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>

#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

void feed(VtParser &parser, const std::string &bytes) {
    parser.feed(bytes.data(), static_cast<int>(bytes.size()));
}

std::string apc(const std::string &keys, const std::string &data) {
    return "\x1b_G" + keys + ";" + data + "\x1b\\";
}

QByteArray pngBytes(int w, int h) {
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(qRgb(10, 200, 30));
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return bytes;
}

std::string b64(const QByteArray &bytes) { return bytes.toBase64().toStdString(); }

struct Fixture {
    TerminalGrid grid{24, 80};
    VtParser parser{[this](const VtAction &a) { grid.processAction(a); }};
    std::vector<std::string> replies;
    Fixture() {
        grid.setResponseCallback([this](const std::string &r) { replies.push_back(r); });
    }
};

constexpr QRgb kFg = 0x000042;        // image id 0x42
constexpr QRgb kOtherFg = 0x000043;
const std::vector<uint32_t> kRow2Col3{0x030E, 0x0310};      // row 2, column 3
const std::vector<uint32_t> kRow2{0x030E};

kittyph::Cell cell(const kittyph::Cell &left, QRgb fg, const std::vector<uint32_t> *marks,
                   bool hasUnderline = false, QRgb underline = 0) {
    return kittyph::resolve(left, true, fg, hasUnderline, underline, marks);
}

}  // namespace

// INV-1
TEST(KittyUnicodePlaceholders, DiacriticIndex) {
    EXPECT_EQ(kittyph::diacriticIndex(0x0305), 0);
    EXPECT_EQ(kittyph::diacriticIndex(0x030D), 1);
    EXPECT_EQ(kittyph::diacriticIndex(0x030E), 2);
    EXPECT_EQ(kittyph::diacriticIndex(0x1D244), 296);
    EXPECT_EQ(kittyph::diacriticIndex('a'), -1);
    EXPECT_EQ(kittyph::diacriticIndex(0x0301), -1);
}

// INV-2
TEST(KittyUnicodePlaceholders, RowColumnImageAndPlacement) {
    const kittyph::Cell c = cell({}, kFg, &kRow2Col3, true, 0x000007);
    ASSERT_TRUE(c.valid);
    EXPECT_EQ(c.row, 2);
    EXPECT_EQ(c.col, 3);
    EXPECT_EQ(c.imageId, 0x42u);
    EXPECT_EQ(c.placementId, 7u);
    EXPECT_EQ(cell({}, kFg, &kRow2Col3).placementId, 0u);
    EXPECT_FALSE(kittyph::resolve({}, false, 0, false, 0, &kRow2Col3).valid);
}

// INV-3
TEST(KittyUnicodePlaceholders, MissingMarksInherit) {
    const kittyph::Cell first = cell({}, kFg, &kRow2Col3);
    const kittyph::Cell bare = cell(first, kFg, nullptr);
    EXPECT_EQ(bare.row, 2);
    EXPECT_EQ(bare.col, 4);
    const kittyph::Cell rowOnly = cell(bare, kFg, &kRow2);
    EXPECT_EQ(rowOnly.row, 2);
    EXPECT_EQ(rowOnly.col, 5);
    const kittyph::Cell otherColour = cell(first, kOtherFg, nullptr);
    EXPECT_EQ(otherColour.row, 0);
    EXPECT_EQ(otherColour.col, 0);
    const kittyph::Cell noLeft = cell({}, kFg, &kRow2);
    EXPECT_EQ(noLeft.row, 2);
    EXPECT_EQ(noLeft.col, 0);
}

// INV-4
TEST(KittyUnicodePlaceholders, ThirdMarkIsTheHighByte) {
    const std::vector<uint32_t> withMsb{0x0305, 0x0305, 0x030E};  // row 0, col 0, msb 2
    const kittyph::Cell first = cell({}, kFg, &withMsb);
    EXPECT_EQ(first.imageId, 0x42u | (2u << 24));
    const std::vector<uint32_t> next{0x0305, 0x030D};  // row 0, col 1
    EXPECT_EQ(cell(first, kFg, &next).imageId, 0x42u | (2u << 24));
}

// INV-5
TEST(KittyUnicodePlaceholders, VirtualPlacementIsRecordedNotPlaced) {
    Fixture f;
    feed(f.parser, apc("a=T,f=100,U=1,i=66,c=8,r=3,q=1", b64(pngBytes(16, 6))));
    EXPECT_TRUE(f.grid.inlineImages().empty()) << "U=1 must not place at the cursor";
    ASSERT_NE(f.grid.kittyImage(66), nullptr);
    const KittyVirtualPlacement *v = f.grid.kittyVirtualPlacement(66, 0);
    ASSERT_NE(v, nullptr);
    EXPECT_EQ(v->cols, 8);
    EXPECT_EQ(v->rows, 3);
    feed(f.parser, apc("a=p,U=1,i=66,p=5,c=4,r=2,q=1", ""));
    ASSERT_NE(f.grid.kittyVirtualPlacement(66, 0), nullptr);
    EXPECT_EQ(f.grid.kittyVirtualPlacement(66, 0)->placementId, 5u) << "id 0 takes the newest";
    ASSERT_NE(f.grid.kittyVirtualPlacement(66, 5), nullptr);
    EXPECT_EQ(f.grid.kittyVirtualPlacement(66, 5)->cols, 4);
    EXPECT_EQ(f.grid.kittyVirtualPlacement(66, 9), nullptr);
    f.replies.clear();
    feed(f.parser, apc("a=p,U=1,i=99,c=1,r=1", ""));
    ASSERT_EQ(f.replies.size(), 1u);
    EXPECT_NE(f.replies.front().find("ENOENT"), std::string::npos) << f.replies.front();
}

// INV-6
TEST(KittyUnicodePlaceholders, DeleteByImageReachesVirtualPlacements) {
    Fixture f;
    feed(f.parser, apc("a=T,f=100,U=1,i=7,p=1,c=2,r=2,q=2", b64(pngBytes(4, 4))));
    feed(f.parser, apc("a=p,U=1,i=7,p=2,c=2,r=2,q=2", ""));
    feed(f.parser, apc("a=d,d=a,q=2", ""));
    EXPECT_NE(f.grid.kittyVirtualPlacement(7, 1), nullptr) << "d=a leaves virtual placements";
    feed(f.parser, apc("a=d,d=i,i=7,p=1,q=2", ""));
    EXPECT_EQ(f.grid.kittyVirtualPlacement(7, 1), nullptr);
    EXPECT_NE(f.grid.kittyVirtualPlacement(7, 2), nullptr) << "p= narrows d=i to one";
    feed(f.parser, apc("a=d,d=i,i=7,q=2", ""));
    EXPECT_EQ(f.grid.kittyVirtualPlacement(7, 0), nullptr);
    EXPECT_NE(f.grid.kittyImage(7), nullptr) << "lower-case d keeps the image";
}

// INV-7
TEST(KittyUnicodePlaceholders, FileTransmission) {
    QTemporaryDir dir(QDir::tempPath() + "/ants-tty-graphics-protocol-XXXXXX");
    ASSERT_TRUE(dir.isValid());
    const QString kept = dir.filePath("kept.png");
    const QString temp = dir.filePath("temp.png");
    for (const QString &path : {kept, temp}) {
        QFile out(path);
        ASSERT_TRUE(out.open(QIODevice::WriteOnly));
        out.write(pngBytes(5, 3));
    }
    Fixture f;
    feed(f.parser, apc("a=t,t=f,f=100,i=11,q=1", b64(kept.toUtf8())));
    ASSERT_NE(f.grid.kittyImage(11), nullptr);
    EXPECT_EQ(f.grid.kittyImage(11)->width(), 5);
    EXPECT_TRUE(QFile::exists(kept)) << "t=f leaves the file";

    feed(f.parser, apc("a=t,t=t,f=100,i=12,q=1", b64(temp.toUtf8())));
    ASSERT_NE(f.grid.kittyImage(12), nullptr);
    EXPECT_FALSE(QFile::exists(temp)) << "t=t deletes a temp file named for the protocol";

    f.replies.clear();
    feed(f.parser, apc("a=t,t=f,f=100,i=13", b64("/proc/self/status")));
    feed(f.parser, apc("a=t,t=f,f=100,i=14", b64(dir.filePath("missing.png").toUtf8())));
    ASSERT_EQ(f.replies.size(), 2u);
    EXPECT_NE(f.replies[0].find("EBADF"), std::string::npos) << f.replies[0];
    EXPECT_EQ(f.replies[0].substr(f.replies[0].find(';')),
              f.replies[1].substr(f.replies[1].find(';')))
        << "every unreadable file gets the same reply";
    EXPECT_EQ(f.grid.kittyImage(13), nullptr);
}

// INV-8
TEST(KittyUnicodePlaceholders, FitAndSlice) {
    // A 4x2 box of 10x20 cells is 40x40; an 80x20 image fits as 40x10, centred.
    const QRectF fit = kittyph::fitRect(QSizeF(80, 20), QSizeF(40, 40));
    EXPECT_EQ(fit, QRectF(0, 15, 40, 10));
    const kittyph::Slice top = kittyph::slice(QSizeF(10, 20), fit, 0, 1, 2);
    EXPECT_EQ(top.dst, QRectF(10, 15, 20, 5));
    EXPECT_EQ(top.src, QRectF(10, 0, 20, 5));
    // Row 1 holds the rest of the image; a box row past it shows nothing.
    EXPECT_EQ(kittyph::slice(QSizeF(10, 20), fit, 1, 0, 4).src, QRectF(0, 5, 40, 5));
    // In a 4x3 box (40x60) the same image sits at y 25..35: row 0 is letterbox.
    EXPECT_TRUE(kittyph::slice(QSizeF(10, 20), kittyph::fitRect(QSizeF(80, 20), QSizeF(40, 60)),
                               0, 0, 4).dst.isEmpty());
    // A smaller image is enlarged to the box.
    EXPECT_EQ(kittyph::fitRect(QSizeF(10, 10), QSizeF(40, 40)), QRectF(0, 0, 40, 40));
}

// INV-9
TEST(KittyUnicodePlaceholders, BoxFromImageSize) {
    EXPECT_EQ(kittyph::boxCells(4, 0, QSize(80, 40), QSizeF(10, 20)), QSize(4, 1));
    EXPECT_EQ(kittyph::boxCells(0, 0, QSize(25, 41), QSizeF(10, 20)), QSize(3, 3));
    EXPECT_EQ(kittyph::boxCells(5, 6, QSize(1, 1), QSizeF(10, 20)), QSize(5, 6));
}

// INV-10
TEST(KittyUnicodePlaceholders, PlaceholderTakesOneColumnAndKeepsMarks) {
    ASSERT_TRUE(TerminalGrid::ensureUtf8CType());
    Fixture f;
    // Two cells: row 2 column 3, then a bare cell.
    feed(f.parser, "\x1b[38;2;0;0;66m\xF4\x8E\xBB\xAE\xCC\x8E\xCC\x90\xF4\x8E\xBB\xAEX");
    EXPECT_EQ(f.grid.cursorCol(), 3) << "each placeholder takes one column";
    EXPECT_EQ(f.grid.cellAt(0, 0).codepoint, kittyph::kPlaceholder);
    EXPECT_EQ(f.grid.cellAt(0, 1).codepoint, kittyph::kPlaceholder);
    const auto &comb = f.grid.screenCombining(0);
    ASSERT_TRUE(comb.count(0));
    EXPECT_EQ(comb.at(0), kRow2Col3);
    EXPECT_FALSE(comb.count(1));
}

// INV-11
TEST(KittyUnicodePlaceholders, APaletteColourKeepsItsIndex) {
    Fixture f;
    for (int n = 0; n < 256; ++n) {
        const std::string index = std::to_string(n);
        feed(f.parser, "\x1b[H\x1b[38;5;" + index + ";58;5;" + index + "mX");
        const CellAttrs named = f.grid.cellAt(0, 0).attrs;
        ASSERT_EQ(named.fg.paletteIndex(), n);
        ASSERT_EQ(named.underlineColor.paletteIndex(), n);
        const QColor drawn = named.fg;
        EXPECT_EQ(drawn.alpha(), 255) << n;
        feed(f.parser, "\x1b[H\x1b[38;2;" + std::to_string(drawn.red()) + ';' +
                           std::to_string(drawn.green()) + ';' +
                           std::to_string(drawn.blue()) + "mX");
        const CellColor rgb = f.grid.cellAt(0, 0).attrs.fg;
        EXPECT_EQ(rgb.paletteIndex(), -1) << n;
        EXPECT_TRUE(rgb == named.fg) << n << " is drawn in a different colour";
    }
}
