#include "inlineimagedecode.h"

#include "vtparser.h"

#include <QBuffer>
#include <QImageReader>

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

namespace inlineimage {

namespace {

std::shared_ptr<const PredecodedImage> predecoded(std::string_view b64, QImage image) {
    auto out = std::make_shared<PredecodedImage>();
    out->image      = std::move(image);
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

QImage decodeBytes(const QByteArray &bytes, const char *format, int maxDim) {
    if (bytes.isEmpty()) return QImage();
    // Untrusted bytes never reach Qt's format guessing, which would hand them
    // to every installed image plugin (TIFF, SVG, kimageformats).
    if (!format) format = sniffAllowedFormat(bytes);
    if (!format) return QImage();
    // A "compression bomb" can declare 100k x 100k in a header under 1 KB;
    // QImage::loadFromData would allocate for that before any check ran.
    // QImageReader::size() reads the header only.
    QByteArray copy = bytes;  // QBuffer needs a non-const array; shares data
    QBuffer buf(&copy);
    buf.open(QIODevice::ReadOnly);
    QImageReader reader(&buf, format);
    const QSize declared = reader.size();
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
    if (keys->find("inline=1") == std::string::npos) return false;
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

void mergeContinuationKeys(KittyKeys &keys, const KittyKeys &firstChunk) {
    const bool continuation = std::all_of(keys.begin(), keys.end(),
        [](const auto &kv) { return kv.first == 'm' || kv.first == 'q'; });
    if (!continuation) return;
    for (const auto &[key, value] : firstChunk) keys.emplace(key, value);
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
        return predecoded(b64, decodeBytes(decodeBase64Strict(b64), nullptr, kMaxImageDim));
    }
    if (action.type == VtAction::ApcEnd) {
        if (action.truncated) return nullptr;  // the grid refuses it outright
        return onApc(action.payload);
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
    mergeContinuationKeys(keys, m_kittyFirstKeys);

    const auto value = [&keys](char k) {
        const auto it = keys.find(k);
        return it == keys.end() ? std::string() : it->second;
    };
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
    const std::string action = value('a');
    const std::string format = value('f');
    if (format != "100" && format != "24" && format != "32") return nullptr;
    if (!action.empty() && action != "T" && action != "t") return nullptr;
    if (full.empty() || full.size() > kMaxKittyB64Bytes) return nullptr;
    // ANTS-7203 — t=f and t=t name a file; the grid deletes a t=t one.
    const std::string medium = value('t');
    const QByteArray bytes = medium == "f" || medium == "t"
        ? readKittyFile(full, keys) : decodeBase64Strict(full);
    if (format == "100") return predecoded(full, decodeBytes(bytes, "PNG", kMaxImageDim));
    const auto dim = [&value](char k) {
        const std::string v = value(k);
        int n = 0;
        const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
        return ec == std::errc() && end == v.data() + v.size() ? n : 0;
    };
    return predecoded(full, decodeKittyRaw(bytes, format == "32" ? 32 : 24, dim('s'), dim('v')));
}

void Predecoder::resetKitty() {
    m_kittyBuffer.clear();
    m_kittyBuffer.shrink_to_fit();
    m_kittyFirstKeys.clear();
}

}  // namespace inlineimage
