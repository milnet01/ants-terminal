#pragma once

// Inline-image decoding shared by TerminalGrid and VtStream (ANTS-1061).
//
// Decoding a large PNG or JPEG takes about 100 ms. TerminalGrid applies
// parsed actions on the GUI thread, so it used to freeze the window for that
// long per image. VtStream's parse worker now decodes iTerm2 (OSC 1337),
// Kitty PNG and raw-pixel (APC, f=100, 24, 32) and Sixel (DCS) images as it
// parses, and ships each decoded image beside the batch. The grid uses it
// when it was decoded from exactly the
// text the grid would have decoded, and otherwise decodes as before. The
// synchronous path (tests, benches, session replay) attaches nothing.
//
// Nothing here touches grid state: the image budget, placement and replies
// stay in TerminalGrid.

#include <QByteArray>
#include <QImage>

#include <atomic>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

struct VtAction;

// ANTS-8042 — a share of the memory all images decoded ahead of the grid may
// hold, in every terminal of the process. The grid's own budget runs only when
// it applies an action, so without this one read of small Sixels could hold
// tens of gigabytes. The share goes back when the image leaves the batch.
class PredecodeShare {
public:
    static constexpr std::size_t kMaxBytes = 256ULL * 1024ULL * 1024ULL;

    PredecodeShare() = default;
    ~PredecodeShare() { s_held -= m_bytes; }
    PredecodeShare(PredecodeShare &&other) noexcept
        : m_bytes(std::exchange(other.m_bytes, 0)) {}
    PredecodeShare &operator=(PredecodeShare &&) = delete;

    // Hold `bytes` in place of what this holds now. False, holding nothing,
    // when all shares together would pass kMaxBytes.
    bool take(std::size_t bytes);
    static std::size_t held() { return s_held; }

private:
    static inline std::atomic<std::size_t> s_held{0};
    std::size_t m_bytes = 0;
};

// An image the parse worker decoded, keyed to the base64 text it came from.
struct PredecodedImage {
    QImage image;               // null when the bytes did not decode
    std::size_t sourceSize = 0;
    std::size_t sourceHash = 0;
    PredecodeShare share;
    bool overWorkBudget = false;  // a Sixel renderSixel gave up on

    // True when this image was decoded from exactly `b64`.
    bool matches(std::string_view b64) const;
};

namespace inlineimage {

// The decoded-dimension cap; TerminalGrid::MAX_IMAGE_DIM asserts it equals this.
constexpr int kMaxImageDim = 4096;
// The Sixel payload cap. The first pass walks every byte, so a 10 MiB
// payload (the parser's DCS cap) would pin the thread for about 10 M steps.
constexpr std::size_t kMaxSixelBytes = 4ULL * 1024ULL * 1024ULL;
// The 16 ANSI colours (approximate xterm defaults): a TerminalGrid's until a
// theme sets its own, and the start of a Sixel image's palette.
inline constexpr QRgb kAnsi16[16] = {
    0xff000000, 0xffcd0000, 0xff00cd00, 0xffcdcd00,
    0xff0000ee, 0xffcd00cd, 0xff00cdcd, 0xffe5e5e5,
    0xff7f7f7f, 0xffff0000, 0xff00ff00, 0xffffff00,
    0xff5c5cff, 0xffff00ff, 0xff00ffff, 0xffffffff,
};
// OSC 1337 base64 cap, about 9 MiB decoded (ANTS-1829).
constexpr std::size_t kMaxInlineImageB64Bytes = 12ULL * 1024ULL * 1024ULL;
// Kitty base64 cap, about 10 MiB decoded.
constexpr std::size_t kMaxKittyB64Bytes = 15ULL * 1024ULL * 1024ULL;
// Kitty chunk-staging cap; TerminalGrid::MAX_KITTY_CHUNK_BYTES asserts it.
constexpr std::size_t kMaxKittyChunkBytes = 32ULL * 1024ULL * 1024ULL;

using KittyKeys = std::unordered_map<char, std::string>;

// Strict base64 (AbortOnBase64DecodingErrors): a corrupt payload decodes to
// an empty array rather than to a garbage prefix.
QByteArray decodeBase64Strict(std::string_view b64);

// Peek the declared size with QImageReader, decode only when it is within
// `maxDim`, and re-check the result. Null on any failure. A null `format`
// takes PNG, JPEG or GIF from the bytes' signature and refuses anything else.
QImage decodeBytes(const QByteArray &bytes, const char *format, int maxDim);
// The size `bytes` declares, read from its header; invalid when unreadable.
QSize declaredSize(const QByteArray &bytes, const char *format);

// "PNG", "JPEG" or "GIF" when `bytes` opens with that format's signature,
// else null.
const char *sniffAllowedFormat(const QByteArray &bytes);

// ANTS-7329 — Sixel (DCS `[0-9;]*q` …), shared by TerminalGrid and the
// parse worker. The offset just past the introducer's `q`, or npos when
// `payload` is not a Sixel image.
std::size_t sixelDataStart(std::string_view payload);
// The first pass: the image's size, each dimension clamped to kMaxImageDim.
QSize sixelSize(std::string_view payload, std::size_t dataStart);
// The second pass: the pixels, on a transparent ARGB32 image of `size`.
// Null, with *overWorkBudget set, when the payload exceeds its work budget
// (ANTS-4456).
QImage renderSixel(std::string_view payload, std::size_t dataStart, QSize size,
                   bool *overWorkBudget);

// ANTS-7329 — Kitty raw pixels: f=24 (RGB) or f=32 (RGBA), tightly packed,
// `width` × `height`. Null when a dimension is not in 1..kMaxImageDim or
// `bytes` holds fewer than width × height × bytes-per-pixel.
QImage decodeKittyRaw(const QByteArray &bytes, int format, int width, int height);

// Split an OSC 1337 `File=` payload into its key block and base64 text.
// False when it is not an inline (`inline=1`) image.
bool splitITerm2(const std::string &payload, std::string *keys, std::string *b64);

// Parse a Kitty APC key block (`a=T,f=100,m=1`).
KittyKeys parseKittyKeys(std::string_view keys);

// ANTS-7203 — Kitty file transmission (t=f, t=t): the payload is a file's
// path, base64-encoded, and O= and S= give the byte range (0: from the start,
// to the end). The cap on one read.
constexpr std::size_t kMaxKittyFileBytes = 64ULL * 1024ULL * 1024ULL;

// The file's bytes, read the way the Kitty spec allows: a regular file only
// (opened non-blocking, so a path swapped for a FIFO cannot hang the caller),
// never under /proc, /sys or /dev except /dev/shm, at most
// kMaxKittyFileBytes, and the whole range or nothing. Empty on any failure.
QByteArray readKittyFile(std::string_view b64Path, const KittyKeys &keys);

// t=t: delete the file once it has been read, only when it lies in a
// temporary directory and its path holds "tty-graphics-protocol".
void removeKittyTempFile(std::string_view b64Path);

// ANTS-8068 — true when a frame goes on with the transmission whose first chunk
// had `firstChunk` as keys: m and q aside, it repeats them or leaves them out.
bool continuesKittyUpload(const KittyKeys &keys, const KittyKeys &firstChunk);

// ANTS-5676 — a continuation chunk takes the keys its transmission's first
// chunk carried. Any other frame is a command of its own and is left alone.
void mergeContinuationKeys(KittyKeys &keys, const KittyKeys &firstChunk);

// The parse worker's half. Feed it every action in parse order; it returns
// the image an action carries, decoded, or null. It follows Kitty chunking
// the way TerminalGrid does. Where the two disagree (the grid drops staged
// chunks on a resize or a screen switch this cannot see), the image does not
// match and the grid decodes for itself. The grid also decodes for itself,
// behind its own budget, an image that no PredecodeShare was left for.
class Predecoder {
public:
    std::shared_ptr<const PredecodedImage> onAction(const VtAction &action);

private:
    std::shared_ptr<const PredecodedImage> onApc(const std::string &payload);
    void resetKitty();

    std::string m_kittyBuffer;
    KittyKeys m_kittyFirstKeys;
};

}  // namespace inlineimage
