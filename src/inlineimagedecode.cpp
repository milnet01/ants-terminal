#include "inlineimagedecode.h"

#include "vtparser.h"

#include <QBuffer>
#include <QImageReader>

#include <QColor>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

bool PredecodedImage::matches(std::string_view b64) const {
    return b64.size() == sourceSize &&
           std::hash<std::string_view>{}(b64) == sourceHash;
}

bool PredecodeShare::take(std::size_t bytes) {
    s_held -= std::exchange(m_bytes, 0);
    if (s_held.fetch_add(bytes) + bytes > kMaxBytes) {
        s_held -= bytes;
        return false;
    }
    m_bytes = bytes;
    return true;
}

namespace inlineimage {

namespace {

// `decode`'s image, keyed to `b64`. Null, with nothing decoded, when no
// PredecodeShare is left for an image of `size` (ANTS-8042).
template <typename Decode>
std::shared_ptr<const PredecodedImage> predecoded(std::string_view b64, QSize size,
                                                  Decode decode,
                                                  const bool *overWorkBudget = nullptr) {
    const auto shareOf = [](qint64 bytes) {
        return static_cast<std::size_t>(std::max<qint64>(bytes, 0));
    };
    const QSize capped = size.boundedTo(QSize(kMaxImageDim, kMaxImageDim));
    auto out = std::make_shared<PredecodedImage>();
    if (!out->share.take(size.isEmpty() ? 0 : shareOf(4LL * capped.width() * capped.height())))
        return nullptr;
    out->image = decode();
    out->overWorkBudget = overWorkBudget && *overWorkBudget;
    // A 16-bit PNG holds more than four bytes a pixel.
    if (!out->share.take(shareOf(out->image.sizeInBytes()))) return nullptr;
    out->sourceSize = b64.size();
    out->sourceHash = std::hash<std::string_view>{}(b64);
    return out;
}

// The resolved absolute path, or empty when `path` is not absolute or does
// not resolve.
std::string canonicalPath(const QByteArray &path) {
    if (path.isEmpty() || path.front() != '/' || path.contains('\0')) return {};
    char buf[PATH_MAX];
    return ::realpath(path.constData(), buf) ? std::string(buf) : std::string();
}

// True when `path` is `dir` or lies below it.
bool isUnder(const std::string &path, const std::string &dir) {
    return !dir.empty() && path.compare(0, dir.size(), dir) == 0 &&
           (path.size() == dir.size() || path[dir.size()] == '/');
}

// A numeric key, 0 when absent, nullopt when it is not a number.
std::optional<std::uint64_t> keyNumber(const KittyKeys &keys, char k) {
    const auto it = keys.find(k);
    if (it == keys.end()) return 0;
    std::uint64_t v = 0;
    const std::string &s = it->second;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || end != s.data() + s.size()) return std::nullopt;
    return v;
}

}  // namespace

QByteArray readKittyFile(std::string_view b64Path, const KittyKeys &keys) {
    const std::string path = canonicalPath(decodeBase64Strict(b64Path));
    if (path.empty()) return {};
    if ((isUnder(path, "/proc") || isUnder(path, "/sys") || isUnder(path, "/dev")) &&
        !isUnder(path, "/dev/shm"))
        return {};
    const auto offset = keyNumber(keys, 'O');
    const auto size = keyNumber(keys, 'S');
    if (!offset || !size) return {};

    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) return {};
    QByteArray out;
    struct stat st {};
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        const auto total = static_cast<std::uint64_t>(st.st_size);
        const std::uint64_t left = *offset <= total ? total - *offset : 0;
        const std::uint64_t want = *size ? *size : left;
        if (want > 0 && want <= left && want <= kMaxKittyFileBytes) {
            out.resize(static_cast<qsizetype>(want));
            std::uint64_t got = 0;
            while (got < want) {
                const ssize_t n = ::pread(fd, out.data() + got, want - got,
                                          static_cast<off_t>(*offset + got));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                got += static_cast<std::uint64_t>(n);
            }
            if (got != want) out.clear();
        }
    }
    ::close(fd);
    return out;
}

void removeKittyTempFile(std::string_view b64Path) {
    const std::string path = canonicalPath(decodeBase64Strict(b64Path));
    if (path.find("tty-graphics-protocol") == std::string::npos) return;
    std::vector<std::string> dirs{canonicalPath("/tmp"), canonicalPath("/dev/shm")};
    if (const char *tmp = std::getenv("TMPDIR"); tmp && *tmp)
        dirs.push_back(canonicalPath(QByteArray(tmp)));
    for (const std::string &dir : dirs) {
        if (path != dir && isUnder(path, dir)) {
            ::unlink(path.c_str());
            return;
        }
    }
}

QByteArray decodeBase64Strict(std::string_view b64) {
    auto res = QByteArray::fromBase64Encoding(
        QByteArray::fromRawData(b64.data(), static_cast<qsizetype>(b64.size())),
        QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
    if (res.decodingStatus != QByteArray::Base64DecodingStatus::Ok) return QByteArray();
    return res.decoded;
}

const char *sniffAllowedFormat(const QByteArray &bytes) {
    if (bytes.startsWith("\x89PNG\r\n\x1a\n")) return "PNG";
    if (bytes.startsWith("\xFF\xD8\xFF")) return "JPEG";
    if (bytes.startsWith("GIF87a") || bytes.startsWith("GIF89a")) return "GIF";
    return nullptr;
}

QSize declaredSize(const QByteArray &bytes, const char *format) {
    if (!format) format = sniffAllowedFormat(bytes);
    if (!format) return QSize();
    QByteArray copy = bytes;  // QBuffer needs a non-const array; shares data
    QBuffer buf(&copy);
    buf.open(QIODevice::ReadOnly);
    return QImageReader(&buf, format).size();
}

QImage decodeBytes(const QByteArray &bytes, const char *format, int maxDim) {
    if (bytes.isEmpty()) return QImage();
    // Untrusted bytes never reach Qt's format guessing, which would hand them
    // to every installed image plugin (TIFF, SVG, kimageformats).
    if (!format) format = sniffAllowedFormat(bytes);
    if (!format) return QImage();
    // A "compression bomb" can declare 100k x 100k in a header under 1 KB;
    // QImage::loadFromData would allocate for that before any check ran.
    // declaredSize() reads the header only.
    const QSize declared = declaredSize(bytes, format);
    if (declared.width() > maxDim || declared.height() > maxDim) return QImage();
    QImage image;
    if (!image.loadFromData(bytes, format)) return QImage();  // image-peek-ok: size peeked above
    if (image.width() > maxDim || image.height() > maxDim) return QImage();
    return image;
}

bool splitITerm2(const std::string &payload, std::string *keys, std::string *b64) {
    // Format: 1337;File=[keys]:BASE64
    if (payload.compare(0, 5, "1337;") != 0) return false;
    const auto colon = payload.find(':', 5);
    if (colon == std::string::npos) return false;
    *keys = payload.substr(5, colon - 5);
    // A whole key: the first follows "File=", the rest a ';'.
    const std::string list = ';' + keys->substr(keys->rfind("File=", 0) == 0 ? 5 : 0) + ';';
    if (list.find(";inline=1;") == std::string::npos) return false;
    *b64 = payload.substr(colon + 1);
    return true;
}

KittyKeys parseKittyKeys(std::string_view keys) {
    KittyKeys out;
    size_t pos = 0;
    while (pos < keys.size()) {
        const char key = keys[pos];
        if (pos + 1 >= keys.size() || keys[pos + 1] != '=') break;
        pos += 2;
        std::string value;
        while (pos < keys.size() && keys[pos] != ',') {
            value += keys[pos];
            ++pos;
        }
        out[key] = value;
        if (pos < keys.size() && keys[pos] == ',') ++pos;
    }
    return out;
}

bool continuesKittyUpload(const KittyKeys &keys, const KittyKeys &firstChunk) {
    return std::all_of(keys.begin(), keys.end(), [&firstChunk](const auto &kv) {
        if (kv.first == 'm' || kv.first == 'q') return true;
        const auto it = firstChunk.find(kv.first);
        return it != firstChunk.end() && it->second == kv.second;
    });
}

void mergeContinuationKeys(KittyKeys &keys, const KittyKeys &firstChunk) {
    if (!continuesKittyUpload(keys, firstChunk)) return;
    for (const auto &[key, value] : firstChunk) keys.emplace(key, value);
}

std::size_t sixelDataStart(std::string_view payload) {
    // Only `[0-9;]*q` opens Sixel; any other DCS with a `q` in it (XTGETTCAP
    // `+q`, DECRQSS `$q`) is not an image.
    const std::size_t qpos = payload.find('q');
    if (qpos == std::string_view::npos) return std::string_view::npos;
    if (payload.find_first_not_of("0123456789;") != qpos) return std::string_view::npos;
    return qpos + 1;
}

QSize sixelSize(std::string_view payload, std::size_t dataStart) {
    int imgWidth = 0, imgHeight = 0;
    {
        int x = 0, y = 0, maxX = 0;
        for (size_t i = dataStart; i < payload.size(); ++i) {
            char ch = payload[i];
            if (ch >= '?' && ch <= '~') {
                ++x;
                if (x > maxX) maxX = x;
            } else if (ch == '$') {
                x = 0;
            } else if (ch == '-') {
                x = 0;
                y += 6;
            } else if (ch == '!') {
                // Repeat: !<count><char>
                int count = 0;
                ++i;
                while (i < payload.size() && payload[i] >= '0' && payload[i] <= '9') {
                    count = std::min(count * 10 + (payload[i] - '0'), kMaxImageDim);
                    ++i;
                }
                if (i < payload.size() && payload[i] >= '?' && payload[i] <= '~') {
                    // One past the limit is as wrong as a billion past it,
                    // and an int holds it.
                    x = std::min(x + count, kMaxImageDim + 1);
                    if (x > maxX) maxX = x;
                }
            } else if (ch == '#') {
                // Skip color command
                ++i;
                while (i < payload.size() && ((payload[i] >= '0' && payload[i] <= '9') || payload[i] == ';'))
                    ++i;
                --i;
            } else if (ch == '"') {
                // Raster attributes: "Pan;Pad;Ph;Pv
                ++i;
                int rasterParams[4] = {0, 0, 0, 0};
                int rp = 0;
                while (i < payload.size() && rp < 4) {
                    if (payload[i] >= '0' && payload[i] <= '9') {
                        rasterParams[rp] = std::min(rasterParams[rp] * 10 + (payload[i] - '0'), kMaxImageDim);
                    } else if (payload[i] == ';') {
                        ++rp;
                    } else {
                        break;
                    }
                    ++i;
                }
                --i;
                if (rasterParams[2] > 0) maxX = rasterParams[2];
                if (rasterParams[3] > 0) { y = 0; imgHeight = rasterParams[3]; }
            }
        }
        imgWidth = maxX;
        if (imgHeight == 0) imgHeight = y + 6;
    }
    return QSize(imgWidth, imgHeight);
}

QImage renderSixel(std::string_view payload, std::size_t dataStart, QSize size,
                   bool *overWorkBudget) {
    constexpr std::size_t kMiB = 1024 * 1024;
    const int imgWidth = size.width();
    const int imgHeight = size.height();
    *overWorkBudget = false;
    // Sixel color palette (up to 256 entries)
    QRgb palette[256];
    for (int i = 0; i < 16; ++i) palette[i] = kAnsi16[i];
    for (int i = 16; i < 256; ++i) palette[i] = qRgb(0, 0, 0);
    int currentColor = 0;

    QImage image(imgWidth, imgHeight, QImage::Format_ARGB32);
    image.fill(Qt::transparent);

    // ANTS-4456 — whole-payload work budget. The repeat introducer `!`
    // clamps its count per group, but nothing bounds the SUM across
    // groups, and `$` rewinds x without advancing the band. So a
    // repeat/`$` alternation keeps every write in bounds and scales the
    // decode with payload length rather than image area, clearing the
    // dimension cap and the image budget on the way. Bound the decode
    // itself: a well-formed Sixel rescans a band once per palette entry,
    // so one full-width pass per colour is generous headroom, with an
    // absolute backstop so a max-size image cannot spend minutes here.
    const size_t sixelBands = (static_cast<size_t>(imgHeight) + 5) / 6;
    constexpr size_t kSixelColumnCeiling = 128 * kMiB;
    const size_t maxColumnSteps =
        std::min(static_cast<size_t>(imgWidth) * sixelBands * 256,
                 kSixelColumnCeiling);
    size_t columnSteps = 0;

    // Second pass: render pixels
    int x = 0, y = 0;
    for (size_t i = dataStart; i < payload.size(); ++i) {
        char ch = payload[i];
        if (ch >= '?' && ch <= '~') {
            int sixel = ch - '?';
            // ANTS-5076 — one QRgb per sixel and a direct scanLine write;
            // setPixelColor per pixel dominated a crafted image's decode.
            const QRgb rgb = palette[currentColor];
            if (x < imgWidth) {
                for (int bit = 0; bit < 6; ++bit) {
                    int py = y + bit;
                    if ((sixel & (1 << bit)) && py < imgHeight)
                        reinterpret_cast<QRgb *>(image.scanLine(py))[x] = rgb;
                }
            }
            ++x;
            if (++columnSteps > maxColumnSteps) {
                *overWorkBudget = true;
                return QImage();
            }
        } else if (ch == '$') {
            x = 0;
        } else if (ch == '-') {
            x = 0;
            y += 6;
        } else if (ch == '!') {
            // Repeat
            int count = 0;
            ++i;
            while (i < payload.size() && payload[i] >= '0' && payload[i] <= '9') {
                count = std::min(count * 10 + (payload[i] - '0'), kMaxImageDim);
                ++i;
            }
            if (i < payload.size() && payload[i] >= '?' && payload[i] <= '~') {
                int sixel = payload[i] - '?';
                const QRgb rgb = palette[currentColor];
                if (columnSteps + static_cast<size_t>(count) > maxColumnSteps) {
                    *overWorkBudget = true;
                return QImage();
                }
                // The budget charges the whole group (ANTS-4456 INV-4);
                // only the columns inside the image are drawn (ANTS-5076).
                columnSteps += static_cast<size_t>(count);
                const int drawEnd = std::min(x + count, imgWidth);
                for (int bit = 0; bit < 6; ++bit) {
                    int py = y + bit;
                    if (!(sixel & (1 << bit)) || py >= imgHeight) continue;
                    auto *line = reinterpret_cast<QRgb *>(image.scanLine(py));
                    for (int px = x; px < drawEnd; ++px) line[px] = rgb;
                }
                x += count;
            }
        } else if (ch == '#') {
            // Color command: #idx or #idx;2;r;g;b
            ++i;
            int idx = 0;
            while (i < payload.size() && payload[i] >= '0' && payload[i] <= '9') {
                idx = std::min(idx * 10 + (payload[i] - '0'), 255);
                ++i;
            }
            if (i < payload.size() && payload[i] == ';') {
                // Color definition
                ++i;
                int colorParams[5] = {0, 0, 0, 0, 0};
                int cp = 0;
                while (i < payload.size() && cp < 5) {
                    if (payload[i] >= '0' && payload[i] <= '9') {
                        // 360 is the largest value any of them has, the hue.
                        colorParams[cp] = std::min(colorParams[cp] * 10 + (payload[i] - '0'), 360);
                    } else if (payload[i] == ';') {
                        ++cp;
                    } else {
                        break;
                    }
                    ++i;
                }
                --i;
                if (colorParams[0] == 2) {
                    // RGB (0-100 percentage)
                    int r = colorParams[1] * 255 / 100;
                    int g = colorParams[2] * 255 / 100;
                    int b = colorParams[3] * 255 / 100;
                    palette[idx] = qRgb(std::clamp(r, 0, 255), std::clamp(g, 0, 255),
                                        std::clamp(b, 0, 255));
                } else if (colorParams[0] == 1) {
                    // Hue 0-360, lightness and saturation as percentages.
                    // Sixel counts the hue from blue, Qt from red.
                    const auto percent = [](int v) { return std::min(v, 100) / 100.f; };
                    palette[idx] = QColor::fromHslF(((colorParams[1] + 240) % 360) / 360.f,
                                                    percent(colorParams[3]),
                                                    percent(colorParams[2])).rgb();
                }
            } else {
                --i;  // ANTS-7936 — a bare select: the loop reads the next character
            }
            currentColor = idx;
        }
    }
    return image;
}

QImage decodeKittyRaw(const QByteArray &bytes, int format, int width, int height) {
    if (width <= 0 || height <= 0 || width > kMaxImageDim || height > kMaxImageDim)
        return QImage();
    const int bytesPerPixel = format == 32 ? 4 : 3;
    // int64 so the product stays exact if kMaxImageDim is ever raised.
    const std::int64_t required = static_cast<std::int64_t>(width) * height * bytesPerPixel;
    if (static_cast<std::int64_t>(bytes.size()) < required) return QImage();
    // ANTS-1740 — an explicit tightly-packed stride, so QImage reads exactly
    // w*h*bpp bytes. The default-stride ctor rounds bytesPerLine up to a
    // 32-bit boundary, so an odd-width Format_RGB888 image (3-byte rows) would
    // read past `bytes` on the last row before .copy().
    const qsizetype stride = static_cast<qsizetype>(width) * bytesPerPixel;
    const QImage::Format fmt = format == 32 ? QImage::Format_RGBA8888 : QImage::Format_RGB888;
    return QImage(reinterpret_cast<const uchar *>(bytes.constData()), width, height, stride, fmt)
        .copy();  // own the pixels
}

std::shared_ptr<const PredecodedImage> Predecoder::onAction(const VtAction &action) {
    if (action.type == VtAction::OscEnd) {
        if (action.truncated) return nullptr;
        std::string keys, b64;
        if (!splitITerm2(action.payload, &keys, &b64)) return nullptr;
        if (b64.size() > kMaxInlineImageB64Bytes) return nullptr;
        const QByteArray bytes = decodeBase64Strict(b64);
        return predecoded(b64, declaredSize(bytes, nullptr),
                          [&] { return decodeBytes(bytes, nullptr, kMaxImageDim); });
    }
    if (action.type == VtAction::ApcEnd) {
        if (action.truncated) return nullptr;  // the grid refuses it outright
        return onApc(action.payload);
    }
    if (action.type == VtAction::DcsEnd) {  // ANTS-7329 — Sixel
        if (action.truncated || action.payload.size() > kMaxSixelBytes) return nullptr;
        const std::size_t start = sixelDataStart(action.payload);
        if (start == std::string_view::npos) return nullptr;
        const QSize size = sixelSize(action.payload, start);
        if (size.width() <= 0 || size.height() <= 0 ||
            size.width() > kMaxImageDim || size.height() > kMaxImageDim)
            return nullptr;
        bool overWorkBudget = false;
        return predecoded(action.payload, size, [&] {
            return renderSixel(action.payload, start, size, &overWorkBudget);
        }, &overWorkBudget);
    }
    return nullptr;
}

std::shared_ptr<const PredecodedImage> Predecoder::onApc(const std::string &payload) {
    if (payload.empty() || payload[0] != 'G') return nullptr;
    const auto semicolon = payload.find(';');
    const std::string_view all(payload);
    KittyKeys keys = parseKittyKeys(semicolon != std::string::npos
                                        ? all.substr(1, semicolon - 1) : all.substr(1));
    const std::string_view data =
        semicolon != std::string::npos ? all.substr(semicolon + 1) : std::string_view();
    const bool continues = continuesKittyUpload(keys, m_kittyFirstKeys);
    mergeContinuationKeys(keys, m_kittyFirstKeys);

    const auto value = [&keys](char k) {
        const auto it = keys.find(k);
        return it == keys.end() ? std::string() : it->second;
    };
    // As in TerminalGrid::handleApc.
    const std::string action = value('a');
    const bool transmits = action.empty() || action == "T" || action == "t";
    if (!continues) {
        if (transmits || value('m') == "1") resetKitty();
        else return nullptr;
    }
    if (value('m') == "1") {
        if (m_kittyFirstKeys.empty()) {
            m_kittyFirstKeys = keys;
            m_kittyFirstKeys.erase('m');
        }
        if (m_kittyBuffer.size() + data.size() > kMaxKittyChunkBytes) {
            resetKitty();
            return nullptr;
        }
        m_kittyBuffer.append(data);
        return nullptr;
    }

    std::string full = std::move(m_kittyBuffer);
    full.append(data);
    resetKitty();
    // Only a transmission carries an image: a PNG (f=100), or raw pixels
    // (f=24, f=32, ANTS-7329). Every other action is cheap.
    const std::string format = value('f');
    if (format != "100" && format != "24" && format != "32") return nullptr;
    if (!transmits || !value('o').empty()) return nullptr;
    if (full.empty() || full.size() > kMaxKittyB64Bytes) return nullptr;
    // ANTS-7203 — t=f and t=t name a file; the grid deletes a t=t one.
    const std::string medium = value('t');
    if (medium == "f" && format != "100") return nullptr;  // the grid refuses it
    const QByteArray bytes = medium == "f" || medium == "t"
        ? readKittyFile(full, keys) : decodeBase64Strict(full);
    if (format == "100")
        return predecoded(full, declaredSize(bytes, "PNG"),
                          [&] { return decodeBytes(bytes, "PNG", kMaxImageDim); });
    const auto dim = [&value](char k) {
        const std::string v = value(k);
        int n = 0;
        const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
        return ec == std::errc() && end == v.data() + v.size() ? n : 0;
    };
    const QSize size(dim('s'), dim('v'));
    return predecoded(full, size, [&] {
        return decodeKittyRaw(bytes, format == "32" ? 32 : 24, size.width(), size.height());
    });
}

void Predecoder::resetKitty() {
    m_kittyBuffer.clear();
    m_kittyBuffer.shrink_to_fit();
    m_kittyFirstKeys.clear();
}

}  // namespace inlineimage
