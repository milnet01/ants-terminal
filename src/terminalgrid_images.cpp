// TerminalGrid's picture decoders: iTerm2 inline images (OSC 1337 File=),
// Sixel (DCS q) and the Kitty graphics protocol (APC G). The grid's
// emulation is in terminalgrid.cpp; both include terminalgrid.h.

#include "terminalgrid.h"
#include "terminalgrid_internal.h"

#include <QByteArray>
#include <QDateTime>

#include <algorithm>
#include <cstdlib>
#include <cstring>

// --- iTerm2 inline images (OSC 1337 File=) ---

void TerminalGrid::handleOscImage(const std::string &payload) {
    // Format: 1337;File=[params]:BASE64DATA
    // Params: name=..., size=..., width=..., height=..., inline=1
    std::string params, b64data;
    if (!inlineimage::splitITerm2(payload, &params, &b64data)) return;

    // ANTS-1829 — bound the base64 BEFORE decoding and strict-decode, matching
    // OSC 52 (SetUserVar bounds its input too, but decodes leniently). The 10 MiB OSC payload cap is the
    // only other backstop; an explicit local ceiling keeps this path bounded
    // even if that changes, and decodeBase64Strict (AbortOnBase64DecodingErrors)
    // rejects a corrupt payload outright rather than feeding a garbage prefix
    // to the image loader.
    if (b64data.size() > inlineimage::kMaxInlineImageB64Bytes) return;
    // ANTS-1061 — the parse worker usually decoded it already. Otherwise
    // decodeBytes peeks the declared size before a full decode, so a
    // compression-bomb header cannot force a huge allocation.
    QImage img = (m_predecoded && m_predecoded->matches(b64data))
        ? m_predecoded->image
        : inlineimage::decodeBytes(inlineimage::decodeBase64Strict(b64data),
                                   nullptr, MAX_IMAGE_DIM);
    if (img.isNull()) return;

    // Image-bomb defense: reject post-decode if the decoded bitmap would
    // push us over the per-terminal byte budget. We measure here (after
    // loadFromData) because OSC 1337 doesn't carry pixel dimensions in the
    // params block — we only learn the true size from QImage.
    size_t imgBytes = imageByteCost(img);
    if (!m_imageBudget.canFit(imgBytes)) {
        writeInlineError(QString("[ants: image %1×%2 (%3 MB) exceeds %4 MB image budget]")
                             .arg(img.width()).arg(img.height())
                             .arg(imgBytes / kMiB)
                             .arg(ImageBudget::MAX_BYTES / kMiB));
        return;
    }

    // Default size in cells. The grid does not know the font's cell size
    // (the widget does), so it assumes an 8x16-pixel cell; a width= or
    // height= argument below overrides the result. The default height is
    // capped at half the screen, so an image never fills it.
    constexpr int kAssumedCellPxW = 8;
    constexpr int kAssumedCellPxH = 16;
    int cellW = std::min(img.width() / kAssumedCellPxW, m_cols - m_cursorCol);
    int cellH = std::min(img.height() / kAssumedCellPxH, m_rows / 2);
    if (cellW < 1) cellW = 1;
    if (cellH < 1) cellH = 1;

    // Check for explicit width=Nc (cells) in params
    auto parseParam = [&](const std::string &key) -> int {
        auto pos = params.find(key + "=");
        if (pos == std::string::npos) return -1;
        pos += key.size() + 1;
        auto end = params.find(';', pos);
        std::string val = (end != std::string::npos) ? params.substr(pos, end - pos) : params.substr(pos);
        // A bare number is cells; `100px`, `50%` and `auto` are not, and
        // leave the default size.
        if (val.empty() || val.find_first_not_of("0123456789") != std::string::npos)
            return -1;
        try { return std::stoi(val); }
        catch (...) { DBGLOG("OSC 1337 param '%s' int-parse failed: '%s'", key.c_str(), val.c_str()); return -1; }
    };

    int pw = parseParam("width");
    int ph = parseParam("height");
    if (pw > 0) cellW = std::min(pw, m_cols);
    if (ph > 0) cellH = std::min(ph, m_rows);

    InlineImage iimg;
    iimg.image = std::move(img);
    iimg.row = m_cursorRow;
    iimg.col = m_cursorCol;
    iimg.cellWidth = cellW;
    iimg.cellHeight = cellH;
    iimg.origin = InlineImage::Origin::ITerm2;
    placeInlineImage(std::move(iimg));

    // The cursor goes to the start of the line below, scrolling as text does.
    m_wrapNext = false;
    for (int i = 0; i < cellH; ++i) newLine();
    m_cursorCol = 0;
}

// --- Sixel Graphics (DCS q ... ST) ---

// The image half of handleDcs: any DCS that is not a DECRQSS query.
void TerminalGrid::handleSixel(const std::string &payload) {
    const size_t dataStart = inlineimage::sixelDataStart(payload);
    if (dataStart == std::string_view::npos) return;

    // ANTS-1366 — Pre-budget at raster Pv;Ph. If the payload opens with
    // a raster header `"Pan;Pad;Ph;Pv`, read the declared dimensions
    // before the first-pass walk. Reject early if either exceeds
    // MAX_IMAGE_DIM (4096) — the existing first-pass clamps each param
    // to MAX_IMAGE_DIM mid-parse, which silently *accepts* an over-cap
    // declaration as 4096 and proceeds to allocate. Pre-budget reads
    // the RAW declared values and refuses.
    if (dataStart < payload.size() && payload[dataStart] == '"') {
        size_t i = dataStart + 1;
        int raw[4] = {0, 0, 0, 0};
        int rp = 0;
        bool overflow = false;
        while (i < payload.size() && rp < 4) {
            char ch = payload[i];
            if (ch >= '0' && ch <= '9') {
                // Use 64-bit accumulation so we detect overflow rather
                // than letting it wrap. MAX_IMAGE_DIM=4096 fits in 13 bits;
                // any value > MAX_IMAGE_DIM is an early-reject signal.
                long long acc = static_cast<long long>(raw[rp]) * 10 +
                                (ch - '0');
                if (acc > MAX_IMAGE_DIM) {
                    overflow = true;
                    break;
                }
                raw[rp] = static_cast<int>(acc);
            } else if (ch == ';') {
                ++rp;
            } else {
                break;
            }
            ++i;
        }
        const int declaredPh = raw[2];
        const int declaredPv = raw[3];
        if (overflow ||
            declaredPh > MAX_IMAGE_DIM ||
            declaredPv > MAX_IMAGE_DIM) {
            writeInlineError(
                QString("[ants: sixel declared %1×%2 exceeds %3 dim cap]")
                    .arg(declaredPh).arg(declaredPv).arg(MAX_IMAGE_DIM));
            return;
        }
        if (declaredPh > 0 && declaredPv > 0) {
            const size_t projected =
                static_cast<size_t>(declaredPh) * declaredPv * 4;
            if (!m_imageBudget.canFit(projected)) {
                writeInlineError(
                    QString("[ants: sixel %1×%2 (%3 MB) exceeds %4 MB image budget]")
                        .arg(declaredPh).arg(declaredPv)
                        .arg(projected / kMiB)
                        .arg(ImageBudget::MAX_BYTES / kMiB));
                return;
            }
        }
    }

    // First pass: determine image dimensions
    const QSize sixelDims = inlineimage::sixelSize(payload, dataStart);
    const int imgWidth = sixelDims.width();
    const int imgHeight = sixelDims.height();
    if (imgWidth <= 0 || imgHeight <= 0 || imgWidth > MAX_IMAGE_DIM || imgHeight > MAX_IMAGE_DIM) return;

    // Budget check before allocating — Sixel is ARGB32 (4 bytes/pixel).
    // Reject up front so a large declared "Pv" / repeat count can't drive
    // the decode toward 256 MB before we notice.
    size_t projectedBytes = static_cast<size_t>(imgWidth) * imgHeight * 4;
    if (!m_imageBudget.canFit(projectedBytes)) {
        writeInlineError(QString("[ants: sixel %1×%2 (%3 MB) exceeds %4 MB image budget]")
                             .arg(imgWidth).arg(imgHeight)
                             .arg(projectedBytes / kMiB)
                             .arg(ImageBudget::MAX_BYTES / kMiB));
        return;
    }

    // ANTS-7329 — the parse worker usually rendered it already; the size
    // check guards an image it rendered from other dimensions.
    const bool ahead = m_predecoded && m_predecoded->matches(payload);
    bool overWorkBudget = ahead && m_predecoded->overWorkBudget;
    QImage image = ahead && (overWorkBudget || m_predecoded->image.size() == sixelDims)
        ? m_predecoded->image
        : inlineimage::renderSixel(payload, dataStart, sixelDims, &overWorkBudget);
    if (overWorkBudget) {
        writeInlineError(QStringLiteral("[ants: sixel decode exceeded its work budget]"));
        return;
    }

    // Place image at cursor position
    InlineImage img;
    img.image = std::move(image);
    img.row = m_cursorRow;
    img.col = m_cursorCol;
    img.cellWidth = imgWidth;
    img.cellHeight = imgHeight;
    img.pixelSized = true;
    img.origin = InlineImage::Origin::Sixel;
    placeInlineImage(std::move(img));

    // ANTS-8044 — the cursor keeps its column and goes to the row holding the
    // image's last line of pixels, or the next one down when the data ends
    // with a graphics new line, as in xterm. Until the widget has said how
    // tall a cell is, it stays.
    if (m_cellPixelHeight <= 0) return;
    m_wrapNext = false;
    const int lastLine = payload.back() == '-' ? imgHeight : imgHeight - 1;
    for (int i = lastLine / m_cellPixelHeight; i > 0; --i) newLine();
}

// --- Kitty Graphics Protocol (APC G ... ST) ---

// Safe integer parsing helpers (returns defaultVal on failure). Used in
// the Kitty graphics APC-parameter loop which fires per chunk of a paste
// and would flood any log attached here — kept intentionally silent.
namespace {
int safeStoi(const std::string &s, int defaultVal = 0) {
    try { return std::stoi(s); }
    catch (...) { return defaultVal; }
}
uint32_t safeStoul(const std::string &s, uint32_t defaultVal = 0) {
    try { return static_cast<uint32_t>(std::stoul(s)); }
    catch (...) { return defaultVal; }
}
}  // namespace

// ANTS-7034 — a Kitty `a=d` whose selector picks placements by where they
// are: `c` the cursor's cell, `p` cell `x`,`y` (1-based), `q` that cell at
// z-index `z`, `x` a column, `y` a row, `z` a z-index; or `r` the images
// with ids `x` to `y`, virtual placements included, as `d=i` takes them.
// With `freeData`, each image left with no placement loses its data too.
void TerminalGrid::deleteKittyPlacements(char kind, bool freeData,
                                         inlineimage::KittyKeys &params) {
    const int x = params.count('x') ? safeStoi(params['x']) : 0;
    const int y = params.count('y') ? safeStoi(params['y']) : 0;
    const int z = params.count('z') ? safeStoi(params['z']) : 0;
    // The same keys as ids, which take all 32 bits.
    const uint32_t firstId = params.count('x') ? safeStoul(params['x']) : 0;
    const uint32_t lastId = params.count('y') ? safeStoul(params['y']) : 0;
    const auto inRange = [&](uint32_t id) { return firstId > 0 && id >= firstId && id <= lastId; };
    const auto cells = [this](const InlineImage &im) { return imageCells(im); };
    std::function<bool(const InlineImage &)> picks;
    switch (kind) {
    case 'c': picks = [&](const InlineImage &im) {
                  return cells(im).contains(m_cursorCol, m_cursorRow); }; break;
    case 'p': picks = [&](const InlineImage &im) {
                  return cells(im).contains(x - 1, y - 1); }; break;
    case 'q': picks = [&](const InlineImage &im) {
                  return im.kittyZ == z && cells(im).contains(x - 1, y - 1); }; break;
    case 'x': picks = [&](const InlineImage &im) {
                  const QRect r = cells(im);
                  return x - 1 >= r.left() && x - 1 <= r.right(); }; break;
    case 'y': picks = [&](const InlineImage &im) {
                  const QRect r = cells(im);
                  return y - 1 >= r.top() && y - 1 <= r.bottom(); }; break;
    case 'z': picks = [&](const InlineImage &im) { return im.kittyZ == z; }; break;
    case 'r': picks = [&](const InlineImage &im) {
                  return inRange(im.kittyId); }; break;
    default: return;
    }
    QSet<uint32_t> touched;
    std::erase_if(m_inlineImages, [&](const InlineImage &im) {
        if (im.origin != InlineImage::Origin::Kitty || !picks(im)) return false;
        touched.insert(im.kittyId);
        return true;
    });
    if (kind == 'r') {
        for (auto it = m_kittyVirtual.begin(); it != m_kittyVirtual.end();) {
            if (inRange(it->first)) {
                touched.insert(it->first);
                it = m_kittyVirtual.erase(it);
            } else {
                ++it;
            }
        }
        // An image stored with no placement is in the range too.
        for (const auto &[id, image] : m_kittyImages)
            if (inRange(id)) touched.insert(id);
    }
    if (freeData) {
        for (const uint32_t id : touched) {
            if (id == 0 || kittyImagePlaced(id)) continue;
            m_kittyImages.erase(id);
            std::erase(m_kittyImageOrder, id);
        }
    }
    ++m_kittyGeneration;
    recomputeImageBudget();
}

const QImage *TerminalGrid::kittyImage(uint32_t id) const {
    const auto it = m_kittyImages.find(id);
    return it == m_kittyImages.end() ? nullptr : &it->second;
}

const KittyVirtualPlacement *TerminalGrid::kittyVirtualPlacement(uint32_t imageId,
                                                                 uint32_t placementId) const {
    const auto it = m_kittyVirtual.find(imageId);
    if (it == m_kittyVirtual.end() || it->second.empty()) return nullptr;
    if (placementId == 0) return &it->second.back();
    for (const KittyVirtualPlacement &v : it->second)
        if (v.placementId == placementId) return &v;
    return nullptr;
}

void TerminalGrid::addKittyVirtualPlacement(uint32_t imageId, inlineimage::KittyKeys &params) {
    KittyVirtualPlacement v;
    if (params.count('p')) v.placementId = safeStoul(params['p']);
    if (params.count('c')) v.cols = std::clamp(safeStoi(params['c']), 0, MAX_IMAGE_DIM);
    if (params.count('r')) v.rows = std::clamp(safeStoi(params['r']), 0, MAX_IMAGE_DIM);
    // A placement re-sent under the same id replaces the old one and becomes
    // the newest.
    auto &list = m_kittyVirtual[imageId];
    std::erase_if(list, [&v](const KittyVirtualPlacement &o) {
        return o.placementId == v.placementId;
    });
    if (static_cast<int>(list.size()) >= MAX_KITTY_VIRTUAL_PER_IMAGE) list.erase(list.begin());
    list.push_back(v);
    ++m_kittyGeneration;
}

// True while a placement, on screen or virtual, shows image `id`.
bool TerminalGrid::kittyImagePlaced(uint32_t id) const {
    return m_kittyVirtual.count(id) ||
           std::any_of(m_inlineImages.begin(), m_inlineImages.end(), [id](const InlineImage &im) {
               return im.origin == InlineImage::Origin::Kitty && im.kittyId == id;
           });
}

// ANTS-7035 — an id no stored image or placement holds, for an image the
// client named only by number.
uint32_t TerminalGrid::freeKittyImageId() {
    const auto inUse = [this](uint32_t id) {
        return id == 0 || m_kittyImages.count(id) || kittyImagePlaced(id);
    };
    do ++m_kittyLastAutoId; while (inUse(m_kittyLastAutoId));
    return m_kittyLastAutoId;
}

void TerminalGrid::handleApc(const std::string &payload, bool truncated) {
    if (payload.empty() || payload[0] != 'G') return;

    // ANTS-1663 — refuse a truncated APC (Kitty/iTerm2) payload: the base64 image
    // body decoded from a 10 MiB-truncated prefix is garbage. Byte-exact consumer,
    // same discipline as handleOsc's OSC 8/52 refusal.
    if (truncated) return;

    // Parse key=value pairs (comma-separated) before the semicolon
    size_t semicolon = payload.find(';');
    std::string params_str = (semicolon != std::string::npos)
        ? payload.substr(1, semicolon - 1) : payload.substr(1);
    std::string data_str = (semicolon != std::string::npos)
        ? payload.substr(semicolon + 1) : "";

    // Parse parameters. ANTS-5676 — a chunked transmission carries its
    // control keys on the first chunk; later chunks may leave them out.
    // A continuation chunk takes the first chunk's keys; any other frame is a
    // command of its own (a query sent mid-transmission, say) and keeps only
    // its own keys.
    inlineimage::KittyKeys params = inlineimage::parseKittyKeys(params_str);
    const bool continues = inlineimage::continuesKittyUpload(params, m_kittyChunkParams);
    inlineimage::mergeContinuationKeys(params, m_kittyChunkParams);

    // Extract common parameters
    char action = 't';  // the protocol's default: store, do not display
    if (params.count('a')) action = params['a'][0];

    int format = 32; // Default: RGBA
    if (params.count('f')) format = safeStoi(params['f'], 32);

    uint32_t imageId = 0;
    if (params.count('i')) imageId = safeStoul(params['i']);

    int more = 0; // Chunking: 1 = more data coming
    if (params.count('m')) more = safeStoi(params['m']);

    // ANTS-7035 — I= names an image by number rather than by id.
    const uint32_t imageNumber = params.count('I') ? safeStoul(params['I']) : 0;

    // A reply goes only to a command that named its image (`i=` or `I=`),
    // and echoes the number and placement id; `q=1` silences the OK replies and `q=2` the
    // errors too.
    const int quiet = params.count('q') ? safeStoi(params['q']) : 0;
    const bool named = params.count('i') || params.count('I');
    auto reply = [&](const char *status) {
        const bool ok = std::strcmp(status, "OK") == 0;
        if (!m_responseCallback || !named || quiet >= (ok ? 1 : 2)) return;
        std::string keys = "i=" + std::to_string(imageId);
        if (imageNumber > 0) keys += ",I=" + std::to_string(imageNumber);
        // ANTS-7234 — and the placement id, as Kitty's replies carry it.
        if (const uint32_t p = params.count('p') ? safeStoul(params['p']) : 0; p > 0)
            keys += ",p=" + std::to_string(p);
        sendQueryResponse("\x1B_G" + keys + ";" + status + "\x1B\\");
    };

    const bool transmits = action == 't' || action == 'T';
    // ANTS-8068 — a new upload ends one that never finished; its data must not
    // run into this one's.
    if (!continues && (transmits || more == 1)) resetKittyChunk();

    // Handle chunked transmission
    if (more == 1) {
        if (m_kittyChunkBuffer.empty()) m_kittyChunkId = imageId;
        if (m_kittyChunkParams.empty()) {
            m_kittyChunkParams = params;
            m_kittyChunkParams.erase('m');
        }
        // Reject if the accumulated buffer would exceed the cap. The image
        // budget cannot defend here — it only runs after the final `m=0`
        // chunk, so without this guard an attacker can keep sending `m=1`
        // frames and grow the staging buffer without bound.
        if (m_kittyChunkBuffer.size() + data_str.size() > MAX_KITTY_CHUNK_BYTES) {
            // Drop everything staged so far and reset chunk state. A
            // follow-up `m=0` will see an empty buffer and fall through
            // the normal rejection paths (format/size) as if no prior
            // chunks existed.
            resetKittyChunk();
            return;
        }
        m_kittyChunkBuffer += data_str;
        return; // Wait for more chunks
    }

    std::string fullData;
    if (continues || transmits) {
        // Final chunk (or single transmission). Same cap applies here — a
        // well-formed multi-chunk upload where the final frame pushes the
        // buffer over the cap must also be rejected.
        if (m_kittyChunkBuffer.size() + data_str.size() > MAX_KITTY_CHUNK_BYTES) {
            resetKittyChunk();
            return;
        }
        // Moved, not copied: the staging buffer (up to MAX_KITTY_CHUNK_BYTES)
        // is reset below anyway.
        fullData = std::move(m_kittyChunkBuffer);
        fullData += data_str;
        if (imageId == 0 && m_kittyChunkId != 0) imageId = m_kittyChunkId;
        resetKittyChunk();
    } else {
        fullData = data_str;  // an upload under way goes on after this command
    }

    // Animation (a=f, a, c) is not supported; a frame stored as an image would
    // replace the picture it belongs to.
    if (!transmits && action != 'q' && action != 'p' && action != 'd') {
        reply("EINVAL:unsupported action");
        return;
    }

    // ANTS-7035 — a transmission naming only a number gets a fresh id; any
    // other command naming one acts on the newest image given it.
    if (imageNumber > 0) {
        if (params.count('i')) {
            reply("EINVAL:i and I given together");
            return;
        }
        if (transmits) {
            imageId = freeKittyImageId();
        } else if (action != 'q') {
            const auto it = m_kittyNumbers.find(imageNumber);
            if (it != m_kittyNumbers.end() && m_kittyImages.count(it->second))
                imageId = it->second;
        }
    }

    // Handle actions
    if (action == 'd') {
        // Delete. A lowercase selector removes placements and keeps the
        // image data; uppercase frees the data as well. `a`/`A` take every
        // placement, `i`/`I` those of image `i=`, `n`/`N` those of the
        // newest image numbered `I=`. ANTS-7034 — the rest but `f` (no
        // frames here) pick placements by cell, z-index or id range; see
        // deleteKittyPlacements.
        char deleteType = 'a';
        if (params.count('d')) deleteType = params['d'][0];
        char kind = static_cast<char>(std::tolower(static_cast<unsigned char>(deleteType)));
        if (kind == 'n') kind = 'i';   // ANTS-7035 — I= already chose the image
        const bool freeData = deleteType != kind;
        if (kind != 'a' && kind != 'i') {
            deleteKittyPlacements(kind, freeData, params);
        } else if (kind == 'a' || imageId > 0) {
            // ANTS-1166: Kitty's "delete all" must only remove
            // Kitty-protocol display entries. Wiping m_inlineImages
            // wholesale would let a hostile PTY frame
            // (`\e_Ga=d,d=a;\e\\`) erase Sixel + iTerm2 images
            // cross-protocol — visual-context redaction.
            const bool all = kind == 'a';
            // p= narrows d=i to one placement.
            const uint32_t placementId =
                !all && params.count('p') ? safeStoul(params['p']) : 0;
            std::erase_if(m_inlineImages, [&](const InlineImage &i) {
                return i.origin == InlineImage::Origin::Kitty &&
                       (all || (i.kittyId == imageId &&
                                (placementId == 0 || i.kittyPlacement == placementId)));
            });
            // ANTS-7203 — d=i also removes the image's virtual placements;
            // d=a leaves them, as the spec says.
            if (kind == 'i') {
                if (placementId == 0) {
                    m_kittyVirtual.erase(imageId);
                } else if (auto it = m_kittyVirtual.find(imageId); it != m_kittyVirtual.end()) {
                    std::erase_if(it->second, [placementId](const KittyVirtualPlacement &v) {
                        return v.placementId == placementId;
                    });
                    if (it->second.empty()) m_kittyVirtual.erase(it);
                }
            }
            if (freeData && all) {
                m_kittyImages.clear();
                m_kittyImageOrder.clear();
                m_kittyVirtual.clear();
            } else if (freeData && (placementId == 0 || !kittyImagePlaced(imageId))) {
                m_kittyImages.erase(imageId);
                std::erase(m_kittyImageOrder, imageId);
                m_kittyVirtual.erase(imageId);
            }
            ++m_kittyGeneration;
            // Recompute budget rather than reset(); Sixel + iTerm2
            // entries that survived still own their bytes.
            recomputeImageBudget();
        }
        reply("OK");
        return;
    }

    // ANTS-7203 — t=f and t=t send a file's path in place of its bytes. A
    // client asks which ways work with a query, so one that does not, such as
    // shared memory (t=s), must say so (ANTS-8045).
    const char medium = params.count('t') && !params['t'].empty() ? params['t'][0] : 'd';
    const bool fromFile = medium == 'f' || medium == 't';
    if (action != 'p' && medium != 'd' && !fromFile) {
        reply("EINVAL:unsupported transmission medium");
        return;
    }
    if (action != 'p' && params.count('o')) {
        reply("EINVAL:unsupported compression");
        return;
    }
    if (action == 'p' && !m_kittyImages.count(imageId)) {
        reply("ENOENT:No such image");
        return;
    }
    // ANTS-8068 — every file that gives no picture gets one answer, whether it
    // is missing, unreadable or something else, and raw pixels come only from
    // t=t: any file at all passes for raw pixels, so t=f would say which exist.
    const char *const noImage = fromFile ? "EBADF:Failed to read image file" : "ENODATA";

    // Decode image data (cap at 10MB decoded to prevent DoS)
    QImage image;
    if (!fullData.empty() && fullData.size() <= inlineimage::kMaxKittyB64Bytes) {
        // ANTS-1061 — a PNG the parse worker already decoded from exactly
        // this text needs no base64 or PNG decode here. ANTS-7329 — nor do raw
        // pixels whose decoded size and format match this command's s, v, f.
        const int pixelW = params.count('s') ? safeStoi(params['s']) : 0;
        const int pixelH = params.count('v') ? safeStoi(params['v']) : 0;
        const bool raw = format == 32 || format == 24;
        const QImage::Format rawFormat =
            format == 32 ? QImage::Format_RGBA8888 : QImage::Format_RGB888;
        const bool predecodedHit = m_predecoded && m_predecoded->matches(fullData) &&
            (format == 100 ||
             (raw && !m_predecoded->image.isNull() &&
              m_predecoded->image.size() == QSize(pixelW, pixelH) &&
              m_predecoded->image.format() == rawFormat));
        // ANTS-2119 M2 — strict decode, matching the OSC 52 and OSC 1337
        // image paths: decodeBase64Strict rejects a corrupt payload outright
        // instead of silently skipping invalid bytes and feeding a
        // garbage-prefixed byte stream to the image loader / raw-pixel .copy().
        // A failed decode leaves `decoded` empty, so the image stays null and
        // falls through to the ENODATA protocol response below — the right
        // Kitty-protocol signal, which an early return would skip.
        const QByteArray decoded = predecodedHit || (medium == 'f' && raw) ? QByteArray()
            : fromFile ? inlineimage::readKittyFile(fullData, params)
                       : inlineimage::decodeBase64Strict(fullData);
        if (medium == 't') inlineimage::removeKittyTempFile(fullData);

        if (format == 100) {
            // PNG format. decodeBytes peeks the declared size before a full
            // decode, so a declared-huge / actually-tiny compression bomb
            // can't force a multi-GB allocation before the size check fires.
            image = predecodedHit
                ? m_predecoded->image
                : inlineimage::decodeBytes(decoded, "PNG", MAX_IMAGE_DIM);
            // Image-bomb defense: PNGs can decode to far more bytes than
            // their compressed payload — measure post-decode and reject if
            // it would push us past the 256 MB per-terminal cap.
            if (!image.isNull() && !m_imageBudget.canFit(imageByteCost(image)))
                image = QImage();
        } else if (raw) {
            // Image-bomb defense: refuse before allocating when the image would
            // not fit the budget (Format_RGBA8888 is 4 bytes a pixel,
            // Format_RGB888 3). decodeKittyRaw refuses out-of-range dimensions
            // and data too short for them.
            const bool inRange = pixelW > 0 && pixelH > 0 &&
                                 pixelW <= MAX_IMAGE_DIM && pixelH <= MAX_IMAGE_DIM;
            const size_t projected =
                inRange ? static_cast<size_t>(pixelW) * pixelH * (format == 32 ? 4 : 3) : 0;
            if (inRange && m_imageBudget.canFit(projected))
                image = predecodedHit
                    ? m_predecoded->image
                    : inlineimage::decodeKittyRaw(decoded, format, pixelW, pixelH);
        }
    }

    if (image.isNull() && action != 'p') {
        reply(noImage);
        return;
    }
    // A query is a transmission that keeps nothing.
    if (action == 'q') {
        reply("OK");
        return;
    }
    if (!image.isNull() && m_kittyPictureCallback) m_kittyPictureCallback(imageId, image);

    // Store image if it has an ID. Evict the oldest single entry on overflow
    // rather than clearing the whole cache (avoids thrashing warm images).
    if (imageId > 0 && !image.isNull()) {
        auto existing = m_kittyImages.find(imageId);
        if (existing != m_kittyImages.end()) {
            // Replacing: drop old position in the FIFO so it's re-appended as newest.
            auto it = std::find(m_kittyImageOrder.begin(), m_kittyImageOrder.end(), imageId);
            if (it != m_kittyImageOrder.end()) m_kittyImageOrder.erase(it);
            // Out of the count too, so a full cache need not evict another.
            m_kittyImages.erase(existing);
        }
        while (static_cast<int>(m_kittyImages.size()) >= MAX_KITTY_CACHE
               && !m_kittyImageOrder.empty()) {
            uint32_t oldest = m_kittyImageOrder.front();
            m_kittyImageOrder.pop_front();
            auto evictIt = m_kittyImages.find(oldest);
            if (evictIt != m_kittyImages.end())
                m_kittyImages.erase(evictIt);
            m_kittyVirtual.erase(oldest);
        }
        m_kittyImages[imageId] = image;
        m_kittyImageOrder.push_back(imageId);
        // Numbers follow their images out of the cache, so the map stays
        // as small as it.
        std::erase_if(m_kittyNumbers, [this](const auto &kv) {
            return !m_kittyImages.count(kv.second);
        });
        if (imageNumber > 0) m_kittyNumbers[imageNumber] = imageId;
        ++m_kittyGeneration;
        recomputeImageBudget();
    }

    // ANTS-7203 — U=1 makes a virtual placement: nothing is drawn at the
    // cursor; Unicode placeholder cells draw the image instead.
    if ((action == 'T' || action == 'p') && params.count('U') && params['U'] == "1") {
        if (imageId == 0 || !m_kittyImages.count(imageId)) {
            reply("ENOENT:No such image");
            return;
        }
        addKittyVirtualPlacement(imageId, params);
        reply("OK");
        return;
    }

    // Display if action is T (transmit+display) or p (display stored)
    if (action == 'T' || action == 'p') {
        QImage displayImg = image;
        if (action == 'p') displayImg = m_kittyImages[imageId];
        if (!displayImg.isNull()) {
            InlineImage img;
            img.image = displayImg;
            img.row = m_cursorRow;
            img.col = m_cursorCol;
            img.cellWidth = displayImg.width();
            img.cellHeight = displayImg.height();
            img.pixelSized = true;
            img.origin = InlineImage::Origin::Kitty;
            img.kittyId = imageId;
            if (params.count('p')) img.kittyPlacement = safeStoul(params['p']);
            // A placement sent again under its id replaces the old one.
            if (imageId > 0 && img.kittyPlacement > 0)
                std::erase_if(m_inlineImages, [&img](const InlineImage &o) {
                    return o.origin == InlineImage::Origin::Kitty && o.kittyId == img.kittyId &&
                           o.kittyPlacement == img.kittyPlacement;
                });
            if (params.count('z')) img.kittyZ = safeStoi(params['z']);   // ANTS-7034

            // Use cols/rows if specified (cell units override pixel
            // sizing). ANTS-1169: clamp to MAX_IMAGE_DIM so a hostile
            // PTY frame can't request a 2-billion-cell image and
            // overflow downstream pixel-byte math. Negative values
            // also collapse to 0 — safeStoi already returns the
            // default on parse failure, but the upper bound was open.
            const int c = params.count('c') ? std::clamp(safeStoi(params['c']), 0, MAX_IMAGE_DIM) : 0;
            const int r = params.count('r') ? std::clamp(safeStoi(params['r']), 0, MAX_IMAGE_DIM) : 0;
            const bool hasC = c > 0, hasR = r > 0;  // 0 is the protocol's "not given"
            // ANTS-7232 — given one side in cells, the other follows the
            // image's aspect ratio, rounded up to whole cells, as in Kitty.
            // That needs the cell size in pixels; until the widget reports
            // it, the image keeps its pixel size.
            const int64_t cellW = m_cellPixelWidth, cellH = m_cellPixelHeight;
            const int64_t imgW = displayImg.width(), imgH = displayImg.height();
            const auto cellsFor = [](int64_t num, int64_t den) {
                return static_cast<int>(std::clamp<int64_t>((num + den - 1) / den, 1, MAX_IMAGE_DIM));
            };
            if (hasC && hasR) {
                img.cellWidth = c;
                img.cellHeight = r;
                img.pixelSized = false;
            } else if ((hasC || hasR) && cellW > 0 && cellH > 0) {
                img.cellWidth = hasC ? c : cellsFor(r * cellH * imgW, imgH * cellW);
                img.cellHeight = hasR ? r : cellsFor(c * cellW * imgH, imgW * cellH);
                img.pixelSized = false;
            }

            // ANTS-8044 — the cursor goes to the cell after the image's last
            // row, unless C=1 asks for it to stay or the cell size is unknown.
            const QRect cells = imageCells(img);
            const bool sized = !img.pixelSized || (cellW > 0 && cellH > 0);
            placeInlineImage(std::move(img));
            if (sized && !(params.count('C') && params['C'] == "1")) {
                m_wrapNext = false;
                for (int i = 1; i < cells.height(); ++i) newLine();
                m_cursorCol += cells.width();
                if (m_cursorCol >= m_cols) {
                    newLine();
                    m_cursorCol = 0;
                }
            }
        }
    }

    reply("OK");
}
