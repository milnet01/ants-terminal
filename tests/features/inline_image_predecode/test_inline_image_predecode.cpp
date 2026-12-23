// Feature test: inline images decoded off the GUI thread (ANTS-1061).
// See spec.md. Drives inlineimage::Predecoder and TerminalGrid through
// VtParser.

#include "inlineimagedecode.h"
#include "terminalgrid.h"
#include "vtparser.h"

#include <QBuffer>
#include <QByteArray>
#include <QImage>

#include <gtest/gtest.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

std::string pngBase64(int w, int h) {
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(qRgb(200, 40, 90));
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");
    return bytes.toBase64().toStdString();
}

// Valid base64 whose bytes are not an image.
std::string notAnImageBase64() {
    return QByteArray("these bytes are not an image").toBase64().toStdString();
}

std::string iterm2(const std::string &b64) {
    return "\x1b]1337;File=inline=1:" + b64 + "\x07";
}

std::string apc(const std::string &keys, const std::string &data) {
    return "\x1b_G" + keys + ";" + data + "\x1b\\";
}

// Every action the bytes parse to, in order.
std::vector<VtAction> parse(const std::string &bytes) {
    std::vector<VtAction> out;
    VtParser parser([&out](const VtAction &a) {
        VtAction copy = a;
        copy.printRun = nullptr;  // not needed here; never dereferenced
        out.push_back(copy);
    });
    parser.feed(bytes.data(), static_cast<int>(bytes.size()));
    return out;
}

// The predecoder's result for each action, in order.
std::vector<std::shared_ptr<const PredecodedImage>> predecode(const std::string &bytes) {
    inlineimage::Predecoder pre;
    std::vector<std::shared_ptr<const PredecodedImage>> out;
    for (const VtAction &a : parse(bytes)) out.push_back(pre.onAction(a));
    return out;
}

// A pre-decoded image keyed to `b64`, holding `image`.
PredecodedImage keyedTo(const std::string &b64, QImage image) {
    PredecodedImage p;
    p.image      = std::move(image);
    p.sourceSize = b64.size();
    p.sourceHash = std::hash<std::string_view>{}(b64);
    return p;
}

// Apply `bytes` to a fresh grid, handing `pre` with the last action.
std::unique_ptr<TerminalGrid> applyWithLast(const std::string &bytes,
                                            const PredecodedImage *pre) {
    auto grid = std::make_unique<TerminalGrid>(24, 80);
    const std::vector<VtAction> actions = parse(bytes);
    for (size_t i = 0; i < actions.size(); ++i)
        grid->processAction(actions[i], i + 1 == actions.size() ? pre : nullptr);
    return grid;
}

}  // namespace

// INV-1
// ANTS-5823 — "inline=1" is a whole key, not part of one.
TEST(InlineImagePredecode, ReadsInlineAsAWholeKey) {
    std::string keys, b64;
    EXPECT_TRUE(inlineimage::splitITerm2("1337;File=inline=1:QQ==", &keys, &b64));
    EXPECT_TRUE(inlineimage::splitITerm2("1337;File=name=eA==;inline=1;size=1:QQ==", &keys, &b64));
    EXPECT_FALSE(inlineimage::splitITerm2("1337;File=notinline=1:QQ==", &keys, &b64));
    EXPECT_FALSE(inlineimage::splitITerm2("1337;File=inline=10:QQ==", &keys, &b64));
}

TEST(InlineImagePredecode, DecodesAnITerm2Image) {
    const std::string b64 = pngBase64(6, 4);
    const auto results = predecode(iterm2(b64));
    ASSERT_EQ(results.size(), 1u);
    ASSERT_TRUE(results[0]);
    EXPECT_EQ(results[0]->image.size(), QSize(6, 4));
    EXPECT_TRUE(results[0]->matches(b64));
}

// INV-2
TEST(InlineImagePredecode, FollowsKittyChunking) {
    const std::string b64 = pngBase64(7, 3);
    std::string bytes;
    for (size_t off = 0; off < b64.size(); off += 20) {
        const bool last = off + 20 >= b64.size();
        bytes += apc(std::string(off == 0 ? "a=T,f=100,i=4," : "") + (last ? "m=0" : "m=1"),
                     b64.substr(off, 20));
    }
    const auto results = predecode(bytes);
    ASSERT_GE(results.size(), 2u);
    for (size_t i = 0; i + 1 < results.size(); ++i)
        EXPECT_FALSE(results[i]) << "an m=1 frame must not decode (frame " << i << ")";
    ASSERT_TRUE(results.back());
    EXPECT_EQ(results.back()->image.size(), QSize(7, 3));
    EXPECT_TRUE(results.back()->matches(b64));
}

// INV-3
TEST(InlineImagePredecode, SkipsFramesWithNoImageToTransmit) {
    const auto results = predecode(apc("a=p,i=4", "") +
                                   apc("a=q,i=31,f=100", pngBase64(2, 2)));
    ASSERT_EQ(results.size(), 2u);
    for (size_t i = 0; i < results.size(); ++i)
        EXPECT_FALSE(results[i]) << "frame " << i;
}

// INV-4 (iTerm2)
TEST(InlineImagePredecode, GridPlacesAMatchingITerm2Image) {
    const std::string b64 = notAnImageBase64();
    ASSERT_TRUE(applyWithLast(iterm2(b64), nullptr)->inlineImages().empty())
        << "precondition: the grid alone cannot decode this payload";
    const PredecodedImage pre = keyedTo(b64, QImage(3, 2, QImage::Format_ARGB32));
    const auto grid = applyWithLast(iterm2(b64), &pre);
    ASSERT_EQ(grid->inlineImages().size(), 1u)
        << "the grid must use the matching pre-decoded image";
    EXPECT_EQ(grid->inlineImages().back().image.size(), QSize(3, 2));
}

// INV-4 (Kitty)
TEST(InlineImagePredecode, GridPlacesAMatchingKittyImage) {
    const std::string b64 = notAnImageBase64();
    const std::string bytes = apc("a=T,f=100,i=6", b64);
    ASSERT_TRUE(applyWithLast(bytes, nullptr)->inlineImages().empty())
        << "precondition: the grid alone cannot decode this payload";
    const PredecodedImage pre = keyedTo(b64, QImage(4, 2, QImage::Format_ARGB32));
    const auto grid = applyWithLast(bytes, &pre);
    ASSERT_EQ(grid->inlineImages().size(), 1u)
        << "the grid must use the matching pre-decoded image";
    EXPECT_EQ(grid->inlineImages().back().image.size(), QSize(4, 2));
}

// INV-5
TEST(InlineImagePredecode, GridIgnoresAMismatchedImage) {
    const std::string b64 = pngBase64(5, 5);
    const PredecodedImage pre =
        keyedTo(notAnImageBase64(), QImage(3, 2, QImage::Format_ARGB32));
    const auto grid = applyWithLast(iterm2(b64), &pre);
    ASSERT_EQ(grid->inlineImages().size(), 1u);
    EXPECT_EQ(grid->inlineImages().back().image.size(), QSize(5, 5))
        << "a pre-decoded image keyed to other text must be ignored";
}

// INV-6 (ANTS-7329)
TEST(InlineImagePredecode, DecodesKittyRawPixels) {
    const std::string rgb = QByteArray("\x01\x02\x03\x04\x05\x06", 6).toBase64().toStdString();
    const std::string rgba = QByteArray("\x01\x02\x03\x04\x05\x06\x07\x08", 8).toBase64().toStdString();
    const auto results = predecode(apc("a=T,f=24,s=2,v=1", rgb) + apc("a=T,f=32,s=1,v=2", rgba));
    ASSERT_EQ(results.size(), 2u);
    ASSERT_TRUE(results[0] && results[1]);
    EXPECT_EQ(results[0]->image.size(), QSize(2, 1));
    EXPECT_EQ(results[0]->image.format(), QImage::Format_RGB888);
    EXPECT_EQ(results[0]->image.pixel(1, 0), qRgb(4, 5, 6));
    EXPECT_TRUE(results[0]->matches(rgb));
    EXPECT_EQ(results[1]->image.size(), QSize(1, 2));
    EXPECT_EQ(results[1]->image.format(), QImage::Format_RGBA8888);
    EXPECT_TRUE(results[1]->matches(rgba));
}

// INV-7 (ANTS-7329) — data too short for s × v, so the grid alone places nothing.
TEST(InlineImagePredecode, GridPlacesAMatchingKittyRawImage) {
    const std::string b64 = QByteArray("\x01\x02\x03", 3).toBase64().toStdString();
    const std::string bytes = apc("a=T,f=24,s=2,v=1,i=7", b64);
    ASSERT_TRUE(applyWithLast(bytes, nullptr)->inlineImages().empty())
        << "precondition: the grid alone cannot decode this payload";
    QImage rgb(2, 1, QImage::Format_RGB888);
    rgb.fill(qRgb(9, 8, 7));
    const PredecodedImage pre = keyedTo(b64, rgb);
    const auto grid = applyWithLast(bytes, &pre);
    ASSERT_EQ(grid->inlineImages().size(), 1u)
        << "the grid must use the matching pre-decoded raw image";
    EXPECT_EQ(grid->inlineImages().back().image.size(), QSize(2, 1));
}

// INV-7 (ANTS-7329)
TEST(InlineImagePredecode, GridIgnoresARawImageOfAnotherSizeOrFormat) {
    const std::string b64 = QByteArray("\x01\x02\x03", 3).toBase64().toStdString();
    const std::string bytes = apc("a=T,f=24,s=2,v=1,i=7", b64);
    const PredecodedImage wrongSize = keyedTo(b64, QImage(3, 1, QImage::Format_RGB888));
    EXPECT_TRUE(applyWithLast(bytes, &wrongSize)->inlineImages().empty())
        << "a raw image whose size is not s × v must be ignored";
    const PredecodedImage wrongFormat = keyedTo(b64, QImage(2, 1, QImage::Format_RGBA8888));
    EXPECT_TRUE(applyWithLast(bytes, &wrongFormat)->inlineImages().empty())
        << "a raw image whose format is not f's must be ignored";
}

// A Sixel image two columns wide, six rows tall, in default colour 0.
std::string sixelPayload() { return "q~~"; }
std::string sixel() { return "\x1bP" + sixelPayload() + "\x1b\\"; }

// INV-8 (ANTS-7329)
TEST(InlineImagePredecode, RendersASixelImage) {
    const auto results = predecode(sixel());
    ASSERT_EQ(results.size(), 1u);
    ASSERT_TRUE(results[0]);
    EXPECT_EQ(results[0]->image.size(), QSize(2, 6));
    EXPECT_EQ(results[0]->image.pixel(1, 5), inlineimage::kAnsi16[0]);
    EXPECT_TRUE(results[0]->matches(sixelPayload()));
}

// INV-9 (ANTS-7329) — a green pre-rendered image shows the grid did not
// render the black payload itself.
TEST(InlineImagePredecode, GridPlacesAMatchingSixelImageOfItsSize) {
    QImage green(2, 6, QImage::Format_ARGB32);
    green.fill(qRgb(0, 200, 0));
    const PredecodedImage pre = keyedTo(sixelPayload(), green);
    const auto grid = applyWithLast(sixel(), &pre);
    ASSERT_EQ(grid->inlineImages().size(), 1u);
    EXPECT_EQ(grid->inlineImages().back().image.pixel(0, 0), qRgb(0, 200, 0))
        << "the grid must use the matching pre-rendered Sixel image";
}

// INV-9 (ANTS-7329)
TEST(InlineImagePredecode, GridRendersASixelWhenThePreRenderedSizeDiffers) {
    QImage green(3, 6, QImage::Format_ARGB32);
    green.fill(qRgb(0, 200, 0));
    const PredecodedImage pre = keyedTo(sixelPayload(), green);
    const auto grid = applyWithLast(sixel(), &pre);
    ASSERT_EQ(grid->inlineImages().size(), 1u);
    EXPECT_EQ(grid->inlineImages().back().image.size(), QSize(2, 6));
    EXPECT_EQ(grid->inlineImages().back().image.pixel(1, 5), inlineimage::kAnsi16[0])
        << "a pre-rendered image of another size must be ignored";
}

// INV-10 (ANTS-8042) — every protocol asks for its share before it decodes.
TEST(InlineImagePredecode, Inv10PredecodedImagesShareOneMemoryLimit) {
    const std::string png = pngBase64(1024, 1024);
    const std::string raw = QByteArray(1024 * 1024 * 4, 'x').toBase64().toStdString();
    const std::string images[] = {
        "\x1bPq\"1;1;1024;1024\x1b\\", iterm2(png), apc("a=T,f=100", png),
        apc("a=T,f=32,s=1024,v=1024", raw)};
    const std::size_t before = PredecodeShare::held();
    for (const std::string &image : images) {
        PredecodeShare rest;
        ASSERT_TRUE(rest.take(PredecodeShare::kMaxBytes - before - 1024 * 1024));
        EXPECT_FALSE(predecode(image).back()) << image.substr(0, 20);
        ASSERT_TRUE(rest.take(0));
        const auto decoded = predecode(image);
        ASSERT_TRUE(decoded.back()) << image.substr(0, 20);
        EXPECT_GE(PredecodeShare::held(), before + 1024 * 1024 * 4);
    }
    EXPECT_EQ(PredecodeShare::held(), before) << "a dropped batch gives its share back";
}

// INV-9
TEST(InlineImagePredecode, OverBudgetSixelIsNotRenderedAgain) {
    const std::string sixel = "\x1bP0;1;0q#1;2;0;0;0!10~-!10~\x1b\\";
    const auto actions = parse(sixel);
    ASSERT_FALSE(actions.empty());
    std::string payload;
    for (const VtAction &a : actions)
        if (a.type == VtAction::DcsEnd) payload = a.payload;
    PredecodedImage gaveUp = keyedTo(payload, QImage());
    ASSERT_TRUE(applyWithLast(sixel, &gaveUp)->inlineImages().size() == 1)
        << "setup: with nothing pre-rendered the grid draws it";
    gaveUp.overWorkBudget = true;
    EXPECT_TRUE(applyWithLast(sixel, &gaveUp)->inlineImages().empty());
}
