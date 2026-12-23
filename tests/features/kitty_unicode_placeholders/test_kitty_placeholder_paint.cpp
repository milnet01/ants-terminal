// Feature test: what Kitty Unicode placeholder cells draw. See spec.md
// (ANTS-7204, INV-11).

#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"

#include <QBuffer>
#include <QByteArray>
#include <QImage>

#include <gtest/gtest.h>
#include <string>

namespace {

const QColor kImageColour(10, 200, 30);

// How many pixels show image 42 (placements 7 and 200, both 4x2 cells) when
// four placeholder cells are printed with the colours in `sgr`.
int imagePixels(const std::string &sgr) {
    TerminalWidget w;
    w.resize(640, 400);
    VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
    const auto feed = [&parser](const std::string &bytes) {
        parser.feed(bytes.data(), static_cast<int>(bytes.size()));
    };
    QImage image(8, 8, QImage::Format_ARGB32);
    image.fill(kImageColour);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    feed("\x1b_Ga=T,f=100,U=1,i=42,p=7,c=4,r=2,q=2;" + png.toBase64().toStdString() + "\x1b\\");
    feed("\x1b_Ga=p,U=1,i=42,p=200,c=4,r=2,q=2;\x1b\\");
    EXPECT_NE(w.grid()->kittyVirtualPlacement(42, 200), nullptr);

    // Row 0, column 0, then three cells that take theirs from the left.
    const std::string cell = "\xF4\x8E\xBB\xAE";
    feed("\x1b[" + sgr + "m" + cell + "\xCC\x85\xCC\x85" + cell + cell + cell + "\x1b[0m");
    const QImage shown = w.grab().toImage();
    int found = 0;
    for (int y = 0; y < shown.height(); ++y)
        for (int x = 0; x < shown.width(); ++x)
            if (shown.pixelColor(x, y) == kImageColour) ++found;
    return found;
}

}  // namespace

// INV-11
TEST(KittyPlaceholderPaint, APaletteColourNamesAnImageByItsIndex) {
    ASSERT_TRUE(TerminalGrid::ensureUtf8CType());
    EXPECT_GT(imagePixels("38;2;0;0;42"), 0) << "the 24-bit form";
    EXPECT_GT(imagePixels("38;5;42"), 0) << "the 256-colour form";
    EXPECT_GT(imagePixels("38;5;42;58;5;200"), 0) << "a placement named by palette index";
    // Palette colour 42 is drawn as 0,215,135: that value as RGB is another id.
    EXPECT_EQ(imagePixels("38;2;0;215;135"), 0);
}
