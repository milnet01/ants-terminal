#include "sessionmanager.h"
#include "configbackup.h"
#include "savedtabslock.h"
#include "secureio.h"
#include "terminalgrid.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QPromise>
#include <QSet>
#include <QThreadPool>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QtEndian>

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>

namespace {
// A session file is <dir>/session_<id>.dat. Every build and parse of that
// name goes through the two helpers below.
constexpr QLatin1String kSessionFilePrefix("session_");
constexpr QLatin1String kSessionFileSuffix(".dat");

QString sessionFileName(const QString &tabId) {
    return QString(kSessionFilePrefix) + tabId + kSessionFileSuffix;
}

// The id inside a session file name, or empty when the name is not exactly
// session_<id>.dat (a ".dat.corrupt-*" copy, say).
QString sessionIdFromFileName(const QString &name) {
    if (!name.startsWith(kSessionFilePrefix) || !name.endsWith(kSessionFileSuffix)) return {};
    return name.mid(kSessionFilePrefix.size(),
                    name.size() - kSessionFilePrefix.size() - kSessionFileSuffix.size());
}

// Path of a tab's session file inside an already-made directory; empty for
// an id that is not alnum + hyphens (path traversal). Touches no disk.
QString sessionPathIn(const QString &dir, const QString &tabId) {
    static const QRegularExpression validId(QStringLiteral("^[a-zA-Z0-9\\-]+$"));
    if (!validId.match(tabId).hasMatch()) return {};
    return dir + "/" + sessionFileName(tabId);
}
}  // namespace

// Creates the directory (0700) if needed, so call it once per operation and
// build further paths from the result.
QString SessionManager::sessionDir() {
    QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                  + "/ants-terminal/sessions";
    // ANTS-1141 — the directory must be 0700: individual session_*.dat
    // files are 0600 (saveSession), but the directory listing leaks
    // active-session timing + scrollback volume to other local users.
    // ANTS-1821 — create it private (no mkpath-then-chmod 0755 window)
    // and surface a failure rather than swallowing the perms-set return.
    if (!ensurePrivateDir(dir)) {
        qWarning("SessionManager::sessionDir: could not secure %s at 0700",
                 qUtf8Printable(dir));
    }
    return dir;
}

QString SessionManager::sessionPath(const QString &tabId) {
    return sessionPathIn(sessionDir(), tabId);
}

// One cell on disk: codepoint, fg, bg, then a flags byte. decode()'s
// readCells lambda reads the same order and bits, and firstLineWithin()
// sizes the stream with kCellBytes.
constexpr qint64 kCellBytes = sizeof(uint32_t) + 2 * sizeof(QRgb) + sizeof(uint8_t);
// ANTS-7323 — a line's cells go to the stream as one raw block, encoded here
// in the big-endian layout QDataStream used per field, so the bytes on disk
// are unchanged and the per-cell stream calls are gone.
static uint8_t cellFlags(const Cell &c) {
    uint8_t flags = 0;
    if (c.attrs.bold) flags |= 0x01;
    if (c.attrs.italic) flags |= 0x02;
    if (c.attrs.underline) flags |= 0x04;
    if (c.attrs.inverse) flags |= 0x08;
    if (c.attrs.dim) flags |= 0x10;
    if (c.attrs.strikethrough) flags |= 0x20;
    if (c.isWideChar) flags |= 0x40;
    if (c.isWideCont) flags |= 0x80;
    return flags;
}

template <typename Cells>
static void writeCells(QDataStream &out, QByteArray &scratch, int count, Cells cellAt) {
    scratch.resize(qsizetype(count) * kCellBytes);
    char *p = scratch.data();
    for (int i = 0; i < count; ++i) {
        const Cell &c = cellAt(i);
        qToBigEndian<uint32_t>(c.codepoint, p);
        qToBigEndian<uint32_t>(c.attrs.fg.rgba(), p + 4);
        qToBigEndian<uint32_t>(c.attrs.bg.rgba(), p + 8);
        p[12] = static_cast<char>(cellFlags(c));
        p += kCellBytes;
    }
    out.writeRawData(scratch.constData(), int(scratch.size()));
}

// One line's combining table: entry count, then each column and its marks.
// decode()'s readCombining lambda reads it back.
static void writeCombining(QDataStream &out, const CombiningMap::Map &combining) {
    out << static_cast<int32_t>(combining.size());
    for (const auto &[col, cps] : combining) {
        out << static_cast<int32_t>(col);
        out << static_cast<int32_t>(cps.size());
        for (uint32_t cp : cps) out << cp;
    }
}

QByteArray SessionManager::serializeStream(const TerminalGrid *grid,
                                           const QString &cwd,
                                           const QString &pinnedTitle,
                                           int firstLine, bool keepScreen) {
    QByteArray raw;
    QDataStream out(&raw, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);

    // Header
    out << MAGIC << VERSION;
    out << static_cast<int32_t>(grid->rows());
    out << static_cast<int32_t>(grid->cols());
    out << static_cast<int32_t>(keepScreen ? grid->mainCursorRow() : 0);
    out << static_cast<int32_t>(keepScreen ? grid->mainCursorCol() : 0);

    QByteArray scratch;  // one line's cells, reused (ANTS-7323)

    // Scrollback lines
    int sbSize = grid->scrollbackSize();
    out << static_cast<int32_t>(sbSize - firstLine);

    for (int i = firstLine; i < sbSize; ++i) {
        const auto &cells = grid->scrollbackLine(i);
        bool wrapped = grid->scrollbackLineWrapped(i);
        out << static_cast<int32_t>(cells.size());
        out << wrapped;

        writeCells(out, scratch, int(cells.size()), [&cells](int k) -> const Cell & { return cells[k]; });
        writeCombining(out, grid->scrollbackCombining(i));
    }

    // Screen lines
    // A row's blank tail is left out, so it takes the theme it is restored
    // under; a tail with a background of its own is kept.
    const int screenRows = keepScreen ? grid->rows() : 0;
    out << static_cast<int32_t>(screenRows);
    for (int row = 0; row < screenRows; ++row) {
        const TermLine &line = grid->mainScreenLine(row);
        const int used = grid->usedCells(line);
        out << static_cast<int32_t>(used) << line.softWrapped;
        writeCells(out, scratch, used, [&line](int col) -> const Cell & { return line.cells[col]; });
        writeCombining(out, line.combining.view());
    }

    // Window title
    out << grid->windowTitle();

    // V2: Working directory
    out << cwd;

    // V3: Manual tab rename pin (empty string when user hasn't renamed
    // the tab). Trailing field — V2 readers simply stop here.
    out << pinnedTitle;
    return raw;
}

int SessionManager::firstLineWithin(const TerminalGrid *grid,
                                    const QString &cwd,
                                    const QString &pinnedTitle,
                                    qint64 maxRawBytes, bool keepScreen) {
    // ANTS-5031 — never write what restore() refuses. A line's stream size
    // is exact (int32 cell count, bool wrapped, kCellBytes per cell, int32
    // combining count, 8 + 4n per combining entry), so the newest scrollback
    // lines that fit the uncompressed cap are kept and the oldest are left
    // out first. The sizes follow serializeStream(), writeCells() and
    // writeCombining(); a change to any of them changes these.
    const int sbSize = grid->scrollbackSize();
    auto combiningBytes = [](const CombiningMap::Map &combining) {
        qint64 b = 4;
        for (const auto &entry : combining)
            b += 8 + 4 * qint64(entry.second.size());
        return b;
    };
    auto stringBytes = [](const QString &s) { return 4 + 2 * qint64(s.size()); };
    qint64 fixedBytes = 6 * 4 + 4 + 4;  // header, scrollback count, row count
    for (int row = 0; keepScreen && row < grid->rows(); ++row) {
        const TermLine &line = grid->mainScreenLine(row);
        fixedBytes += 4 + 1 + kCellBytes * grid->usedCells(line)
                      + combiningBytes(line.combining.view());
    }
    fixedBytes += stringBytes(grid->windowTitle()) + stringBytes(cwd)
                  + stringBytes(pinnedTitle);

    int first = sbSize;
    for (qint64 used = fixedBytes; first > 0; --first) {
        const qint64 b = 4 + 1 + kCellBytes * qint64(grid->scrollbackLine(first - 1).size())
                         + combiningBytes(grid->scrollbackCombining(first - 1));
        if (used + b > maxRawBytes) break;
        used += b;
    }
    return first;
}

QByteArray SessionManager::serialize(const TerminalGrid *grid,
                                     const QString &cwd,
                                     const QString &pinnedTitle,
                                     qint64 maxRawBytes,
                                     qint64 maxFileBytes, bool keepScreen) {
    const int sbSize = grid->scrollbackSize();
    int first = firstLineWithin(grid, cwd, pinnedTitle, maxRawBytes, keepScreen);

    // Compress
    QByteArray compressed = qCompress(serializeStream(grid, cwd, pinnedTitle, first, keepScreen), 6);
    // Compression can still leave the file over its cap. Keep fewer lines in
    // proportion to the overshoot and rebuild; each pass keeps strictly
    // fewer, and after eight passes none are kept.
    for (int attempt = 0;
         qint64(ENVELOPE_HEADER_SIZE) + compressed.size() > maxFileBytes && first < sbSize;
         ++attempt) {
        const qint64 kept = sbSize - first;
        const qint64 fileBytes = qint64(ENVELOPE_HEADER_SIZE) + compressed.size();
        const qint64 keep = attempt < 8
            ? qint64(double(kept) * double(maxFileBytes) / double(fileBytes) * 0.9)
            : 0;
        first = sbSize - static_cast<int>(std::min(keep, kept - 1));
        compressed = qCompress(serializeStream(grid, cwd, pinnedTitle, first, keepScreen), 6);
    }
    return seal(compressed);
}

QByteArray SessionManager::seal(const QByteArray &compressed) {
    // SHEC envelope: SHEC magic + envelope version + SHA-256(compressed)
    // + payload length + compressed payload. ANTS-1778 — this is an
    // UNKEYED hash, so it provides CORRUPTION DETECTION ONLY (bit-rot,
    // truncated writes, version skew): an attacker with write access to
    // the sessions dir can tamper with the payload AND recompute a valid
    // hash, so it is NOT tamper resistance. The actual defense against a
    // write-access adversary is the 0700 sessions-dir perms (ANTS-1141,
    // see sessionDir() above). Real tamper resistance would require
    // a keyed MAC (HMAC over a per-user secret) — deferred. Legacy V1-V3
    // files carried no integrity field at all.
    QByteArray sha = QCryptographicHash::hash(compressed,
                                              QCryptographicHash::Sha256);

    QByteArray envelope;
    envelope.reserve(ENVELOPE_HEADER_SIZE + compressed.size());
    QDataStream env(&envelope, QIODevice::WriteOnly);
    env.setVersion(QDataStream::Qt_6_0);
    env << ENVELOPE_MAGIC << ENVELOPE_VERSION;
    env.writeRawData(sha.constData(), sha.size());
    env << static_cast<uint32_t>(compressed.size());
    env.writeRawData(compressed.constData(), compressed.size());
    return envelope;
}

namespace {
// Bounds-check deserialized dimensions to prevent memory exhaustion.
// ANTS-1658 — raised from (500,1000) to (2000,4000): 4K/8K ultrawide
// setups already exceed 1000 cols at small font sizes, and the old cap
// silently dropped the entire session on a monitor change.
constexpr int kMaxRestoreRows = 2000;
constexpr int kMaxRestoreCols = 4000;
// Per-record caps on the rest of the stream. A line may be wider than
// the grid it was saved from, so its cap stays at or above the column cap.
constexpr int kMaxRestoreLineCells = 10000;
static_assert(kMaxRestoreLineCells >= kMaxRestoreCols);
// Equals the top of Config::scrollbackLines(); raise the two together, or
// restore refuses a tab saved with the larger setting.
constexpr int kMaxRestoreScrollbackLines = 1000000;
constexpr int kMaxRestoreCombiningCells = 10000;  // per line
constexpr int kMaxRestoreCombiningMarks = 8;      // per cell
}  // namespace

bool SessionManager::unpack(const QByteArray &input, QByteArray *raw) {
    // Reject excessively large input (100MB limit)
    if (input.size() > MAX_RESTORE_FILE_BYTES) return false;

    // Detect SHEC envelope: peek the first uint32. qCompress's first 4
    // bytes are the big-endian uncompressed length, which for any real
    // session is well below ENVELOPE_MAGIC (0x53484543 ≈ 1.4 GB), so
    // any byte sequence that starts with our magic is unambiguously a
    // SHEC envelope. Legacy V1-V3 files fall through with `compressed`
    // pointing at the raw qCompress output.
    QByteArray compressed;
    if (input.size() >= ENVELOPE_HEADER_SIZE) {
        QDataStream env(input);
        env.setVersion(QDataStream::Qt_6_0);
        uint32_t envMagic = 0, envVersion = 0;
        env >> envMagic >> envVersion;
        if (envMagic == ENVELOPE_MAGIC) {
            if (envVersion != ENVELOPE_VERSION) return false;
            QByteArray sha(32, Qt::Uninitialized);
            if (env.readRawData(sha.data(), 32) != 32) return false;
            uint32_t payloadLen = 0;
            env >> payloadLen;
            if (env.status() != QDataStream::Ok) return false;
            // Bound payload length to the same 100MB ceiling we apply
            // to legacy files, and require the envelope to declare a
            // length that exactly matches the trailing bytes — refuses
            // truncated or padded files before we hash anything.
            if (qint64(payloadLen) > MAX_RESTORE_FILE_BYTES) return false;
            const qsizetype expectedSize = qsizetype(ENVELOPE_HEADER_SIZE)
                                         + qsizetype(payloadLen);
            if (input.size() != expectedSize) return false;
            // ANTS-5106 — a view into `input`, which outlives it, rather
            // than mid()'s full copy of the payload.
            compressed = QByteArray::fromRawData(
                input.constData() + ENVELOPE_HEADER_SIZE,
                qsizetype(payloadLen));
            // Verify SHA-256. Mismatch ⇒ payload was tampered with or
            // truncated mid-write; refuse to restore rather than feed
            // attacker-controlled bytes into the grid.
            const QByteArray actual = QCryptographicHash::hash(
                compressed, QCryptographicHash::Sha256);
            if (actual != sha) return false;
        }
    }
    if (compressed.isEmpty()) {
        // Legacy V1-V3 file (raw qCompress output, no envelope, no checksum).
        compressed = input;
    }

    // Pre-validate qCompress's 4-byte big-endian uncompressed-length
    // prefix BEFORE qUncompress allocates. A crafted file claiming
    // 500 MB used to trigger a 500 MB allocation that the post-hoc
    // 500 MB cap could only catch after the damage was done; by
    // rejecting the claim up front we never touch the allocator.
    if (compressed.size() < 4) return false;
    const auto *lenBytes = reinterpret_cast<const uint8_t *>(
        compressed.constData());
    const uint32_t claimedUncompressed =
        (uint32_t(lenBytes[0]) << 24) |
        (uint32_t(lenBytes[1]) << 16) |
        (uint32_t(lenBytes[2]) <<  8) |
         uint32_t(lenBytes[3]);
    if (claimedUncompressed > MAX_UNCOMPRESSED) return false;
    // ANTS-1762 — also bound the claim relative to the input size. The
    // 500 MB absolute cap above still lets a tiny 50 KB blob declare a
    // 499 MB length and force a ~499 MB allocation inside qUncompress.
    // DEFLATE's theoretical ceiling is ~1032:1, so any claim exceeding
    // compressed.size()*1032 (plus slack for the small-input case) is
    // unreachable by a legitimate stream and is rejected before we
    // allocate. A genuinely large session compresses from real bytes, so
    // its claim stays under this input-relative ceiling.
    const quint64 ratioBound =
        quint64(compressed.size()) * 1032ull + 64ull * 1024ull;
    if (quint64(claimedUncompressed) > ratioBound) return false;

    *raw = qUncompress(compressed);
    if (raw->isEmpty()) return false;
    // Guard against decompression bombs (zlib can expand ~1000:1).
    // The pre-flight above bounds `claimedUncompressed`, but a payload
    // can still under-claim and over-deliver; keep this defensive cap.
    return raw->size() <= qsizetype(MAX_UNCOMPRESSED);
}

bool SessionManager::readHeader(QDataStream &in, StreamHeader *h) {
    uint32_t magic;
    in >> magic >> h->version;
    if (magic != MAGIC || h->version > VERSION) return false;

    in >> h->rows >> h->cols >> h->curRow >> h->curCol;
    if (in.status() != QDataStream::Ok) return false;

    // qWarning so the rejection is diagnosable instead of a silent empty
    // restore.
    if (h->rows <= 0 || h->rows > kMaxRestoreRows || h->cols <= 0 || h->cols > kMaxRestoreCols) {
        qWarning("sessionmanager: refusing restore with out-of-range dimensions %dx%d (max %dx%d)",
                 h->rows, h->cols, kMaxRestoreRows, kMaxRestoreCols);
        return false;
    }
    return true;
}

bool SessionManager::readTrailer(QDataStream &in, uint32_t version, SessionPeek *out) {
    in >> out->title;

    // V2: Read working directory if present
    if (version >= 2 && !in.atEnd())
        in >> out->cwd;

    // V3: Read pinned tab title if present. Older V2 files end after
    // cwd; atEnd() gates so the stream-status check below doesn't flip
    // to ReadPastEnd and fail the restore for pre-V3 files.
    if (version >= 3 && !in.atEnd())
        in >> out->pinnedTitle;

    return in.status() == QDataStream::Ok;
}

// A screen row saved before V4 is full width, its blank tail coloured by the
// theme of that day. Which theme is not recorded, so a tail goes whatever its
// background is.
static void dropBlankTail(TermLine &line) {
    const auto isBlank = [](const Cell &c) {
        return (c.codepoint == ' ' || c.codepoint == 0) && !c.isWideChar && !c.isWideCont
            && !c.attrs.underline && !c.attrs.inverse && !c.attrs.strikethrough;
    };
    size_t keep = line.cells.size();
    while (keep > 0 && isBlank(line.cells[keep - 1])) --keep;
    for (const auto &kv : line.combining) keep = std::max(keep, size_t(kv.first) + 1);
    line.cells.resize(keep);
}

struct SessionManager::DecodedSession {
    int rows = 0, cols = 0, curRow = 0, curCol = 0;
    std::vector<TermLine> scrollback;
    std::vector<TermLine> screen;  // at most rows lines, each at most cols cells
    SessionPeek tail;
};

bool SessionManager::restore(TerminalGrid *grid, const QByteArray &input,
                             QString *cwd, QString *pinnedTitle) {
    // Clear optional out-params up front so callers reading them after
    // a V1/V2 file don't see stale bytes. readTrailer leaves a field empty
    // when the on-disk format lacks it.
    if (cwd) *cwd = QString();
    if (pinnedTitle) *pinnedTitle = QString();
    Decoded session = decode(input);
    if (!session) return false;
    commit(grid, std::move(session), cwd, pinnedTitle);
    return true;
}

SessionManager::Decoded SessionManager::decode(const QByteArray &input) {
    QByteArray raw;
    if (!unpack(input, &raw)) return {};

    QDataStream in(&raw, QIODevice::ReadOnly);
    in.setVersion(QDataStream::Qt_6_0);
    StreamHeader h;
    if (!readHeader(in, &h)) return {};
    const int rows = h.rows, cols = h.cols;

    // ANTS-5031 — parse everything into locals first; the grid is touched
    // only once the whole stream has been read (commit). Resizing up front
    // left a refused stream's tab part-restored.

    // Decode one cell from writeCells()' block — same order and flag bits.
    // ANTS-7323 — a line's cells arrive as one raw read, so a truncated stream
    // fails that read and nothing half-decoded reaches the grid.
    auto decodeCell = [](const char *p, Cell &c) {
        c.codepoint = qFromBigEndian<uint32_t>(p);
        c.attrs.fg = QColor::fromRgba(qFromBigEndian<uint32_t>(p + 4));
        c.attrs.bg = QColor::fromRgba(qFromBigEndian<uint32_t>(p + 8));
        const auto flags = static_cast<uint8_t>(p[12]);
        c.attrs.bold = flags & 0x01;
        c.attrs.italic = flags & 0x02;
        c.attrs.underline = flags & 0x04;
        c.attrs.inverse = flags & 0x08;
        c.attrs.dim = flags & 0x10;
        c.attrs.strikethrough = flags & 0x20;
        c.isWideChar = flags & 0x40;
        c.isWideCont = flags & 0x80;
    };
    QByteArray cellBlock;
    auto readCells = [&in, &cellBlock, &decodeCell](std::vector<Cell> &cells, int32_t count) -> bool {
        const qsizetype blockBytes = qsizetype(count) * kCellBytes;
        cellBlock.resize(blockBytes);
        if (in.readRawData(cellBlock.data(), int(blockBytes)) != blockBytes ||
            in.status() != QDataStream::Ok) return false;
        cells.resize(count);
        for (int k = 0; k < count; ++k)
            decodeCell(cellBlock.constData() + k * kCellBytes, cells[k]);
        return true;
    };

    // Helper to read combining characters
    auto readCombining = [&in](std::unordered_map<int, std::vector<uint32_t>> &combining) -> bool {
        int32_t combCount;
        in >> combCount;
        if (in.status() != QDataStream::Ok || combCount < 0 || combCount > kMaxRestoreCombiningCells) return false;
        for (int j = 0; j < combCount; ++j) {
            int32_t col, cpCount;
            in >> col >> cpCount;
            if (in.status() != QDataStream::Ok || cpCount < 0 || cpCount > kMaxRestoreCombiningMarks) return false;
            std::vector<uint32_t> cps;
            cps.reserve(cpCount);
            for (int k = 0; k < cpCount; ++k) {
                uint32_t cp;
                in >> cp;
                if (in.status() != QDataStream::Ok) return false;
                cps.push_back(cp);
            }
            if (!cps.empty())
                combining[col] = std::move(cps);
        }
        return true;
    };

    // One line: cell count, the wrapped flag (scrollback lines, and screen
    // rows from V4 on), the cells, then the combining table —
    // serializeStream()'s order. Every line in the stream is read here; cells
    // past keepCols are read and dropped, for a line saved wider than this grid.
    auto readLine = [&](TermLine &line, bool hasWrapped, int keepCols) -> bool {
        int32_t cellCount;
        in >> cellCount;
        if (hasWrapped) in >> line.softWrapped;
        if (in.status() != QDataStream::Ok || cellCount < 0 || cellCount > kMaxRestoreLineCells) return false;
        if (!readCells(line.cells, cellCount)) return false;
        if (cellCount > keepCols) line.cells.resize(keepCols);
        CombiningMap::Map comb;  // ANTS-6395 — an empty table stays unallocated.
        if (!readCombining(comb)) return false;
        // ANTS-6629 — keep only marks on a cell this line kept.
        std::erase_if(comb, [&line](const auto &e) {
            return e.first < 0 || e.first >= static_cast<int>(line.cells.size());
        });
        line.combining = std::move(comb);
        return true;
    };

    // Read and restore scrollback lines
    int32_t sbSize;
    in >> sbSize;
    if (in.status() != QDataStream::Ok || sbSize < 0 || sbSize > kMaxRestoreScrollbackLines) return {};

    auto out = std::make_shared<DecodedSession>();
    std::vector<TermLine> &scrollback = out->scrollback;
    // ANTS-7323 — a scrollback line takes at least 9 stream bytes (cell count,
    // wrapped flag, combining count), which bounds the reserve for a lying count.
    scrollback.reserve(std::min<qint64>(sbSize, (raw.size() - in.device()->pos()) / 9));
    for (int i = 0; i < sbSize; ++i) {
        TermLine line;
        if (!readLine(line, /*hasWrapped=*/true, kMaxRestoreLineCells)) return {};
        scrollback.push_back(std::move(line));
    }

    // Read and restore screen lines
    int32_t screenRows;
    in >> screenRows;
    // ANTS-1800 — cap screen rows at the same ceiling as the grid dimensions
    // (kMaxRestoreRows). The old hardcoded 500 silently failed to restore any
    // session saved from a >500-row grid — exactly the tall 4K/ultrawide setups
    // the ANTS-1658 dimension bump (2000) was meant to support.
    if (in.status() != QDataStream::Ok || screenRows < 0 ||
        screenRows > kMaxRestoreRows) return {};

    // Rows past this grid's height are read and dropped, for a grid saved taller.
    for (int row = 0; row < screenRows; ++row) {
        TermLine line;
        if (!readLine(line, /*hasWrapped=*/h.version >= 4, cols)) return {};
        if (h.version < 4) dropBlankTail(line);
        if (row < rows) out->screen.push_back(std::move(line));
    }

    if (!readTrailer(in, h.version, &out->tail)) return {};
    out->rows = rows;
    out->cols = cols;
    out->curRow = h.curRow;
    out->curCol = h.curCol;
    return out;
}

void SessionManager::commit(TerminalGrid *grid, Decoded session,
                            QString *cwd, QString *pinnedTitle) {
    DecodedSession &s = *session;
    grid->resize(s.rows, s.cols);
    for (TermLine &line : s.scrollback)
        grid->pushScrollbackLine(std::move(line));
    for (int row = 0; row < static_cast<int>(s.screen.size()); ++row) {
        TermLine &dst = grid->editScreenLine(row);
        for (int col = 0; col < static_cast<int>(s.screen[row].cells.size()); ++col)
            dst.cells[col] = s.screen[row].cells[col];
        dst.softWrapped = s.screen[row].softWrapped;
        dst.combining = std::move(s.screen[row].combining);
    }
    grid->setCursorPosition(std::clamp(s.curRow, 0, s.rows - 1),
                            std::clamp(s.curCol, 0, s.cols - 1));
    if (!s.tail.title.isEmpty())
        grid->setTitle(s.tail.title);
    if (cwd)
        *cwd = std::move(s.tail.cwd);
    if (pinnedTitle)
        *pinnedTitle = std::move(s.tail.pinnedTitle);
}

bool SessionManager::peek(const QByteArray &data, SessionPeek *out) {
    *out = SessionPeek();
    QByteArray raw;
    if (!unpack(data, &raw)) return false;

    QDataStream in(&raw, QIODevice::ReadOnly);
    in.setVersion(QDataStream::Qt_6_0);
    StreamHeader h;
    if (!readHeader(in, &h)) return false;

    // decode()'s readLine and readCombining, with the same caps, skipping
    // the bytes they would decode. A skip cut short is a truncated stream.
    auto skip = [&in](int bytes) { return in.skipRawData(bytes) == bytes; };
    auto skipLine = [&](bool hasWrapped) -> bool {
        int32_t cellCount;
        bool wrapped;
        in >> cellCount;
        if (hasWrapped) in >> wrapped;
        if (in.status() != QDataStream::Ok || cellCount < 0 || cellCount > kMaxRestoreLineCells) return false;
        if (!skip(int(kCellBytes) * cellCount)) return false;
        int32_t combCount;
        in >> combCount;
        if (in.status() != QDataStream::Ok || combCount < 0 || combCount > kMaxRestoreCombiningCells) return false;
        for (int j = 0; j < combCount; ++j) {
            int32_t col, cpCount;
            in >> col >> cpCount;
            if (in.status() != QDataStream::Ok || cpCount < 0 || cpCount > kMaxRestoreCombiningMarks) return false;
            if (!skip(int(sizeof(uint32_t)) * cpCount)) return false;
        }
        return true;
    };

    int32_t sbSize;
    in >> sbSize;
    if (in.status() != QDataStream::Ok || sbSize < 0 || sbSize > kMaxRestoreScrollbackLines) return false;
    for (int i = 0; i < sbSize; ++i)
        if (!skipLine(/*hasWrapped=*/true)) return false;

    int32_t screenRows;
    in >> screenRows;
    if (in.status() != QDataStream::Ok || screenRows < 0 || screenRows > kMaxRestoreRows) return false;
    for (int row = 0; row < screenRows; ++row)
        if (!skipLine(/*hasWrapped=*/h.version >= 4)) return false;

    return readTrailer(in, h.version, out);
}

namespace {

// ANTS-5131 — one worker, so saves run one at a time and in call order: two
// saves of one tab never share a temp file or land out of order.
QThreadPool &savePool() {
    static QThreadPool pool;
    static const bool configured = [] {
        pool.setMaxThreadCount(1);
        pool.setExpiryTimeout(-1);
        return true;
    }();
    (void)configured;
    return pool;
}

// ANTS-7934 — one worker for readSessionAsync, so at most one decoded
// history is held beside the grids at a time, as when decodes ran on the GUI
// thread. Its own pool, so a read the GUI thread waits for (wakeRestoredTab)
// never queues behind unrelated global-pool work.
QThreadPool &wakePool() {
    static QThreadPool pool;
    static const bool configured = [] {
        pool.setMaxThreadCount(1);
        return true;
    }();
    (void)configured;
    return pool;
}

QMutex s_overshootMutex;
QSet<QString> s_overshot;
std::atomic<int> s_savesInFlight{0};   // queued or running (ANTS-7323)

}  // namespace

void SessionManager::saveSession(const QString &tabId, const TerminalGrid *grid,
                                 const QString &cwd,
                                 const QString &pinnedTitle,
                                 bool keepScreen) {
    // ANTS-5131 — an async save of this tab may still be writing.
    waitForPendingSaves();
    QByteArray data = serialize(grid, cwd, pinnedTitle, MAX_RESTORE_RAW_BYTES,
                                MAX_RESTORE_FILE_BYTES, keepScreen);
    QString path = sessionPath(tabId);
    if (path.isEmpty()) return;
    // ANTS-5106 — the temp name carries the pid. Two running copies shared
    // <name>.tmp, so one's write could land in the file the other renamed
    // into place, tearing a blob that then failed its hash on restore.
    QString tmpPath = path + QStringLiteral(".%1.tmp").arg(QCoreApplication::applicationPid());
    writeBlob(path, tmpPath, data);
}

void SessionManager::saveSessionAsync(const QString &tabId, const TerminalGrid *grid,
                                      const QString &cwd,
                                      const QString &pinnedTitle,
                                      qint64 maxFileBytes, bool keepScreen) {
    const QString path = sessionPath(tabId);
    if (path.isEmpty()) return;
    const QString tmpPath =
        path + QStringLiteral(".%1.tmp").arg(QCoreApplication::applicationPid());
    // The grid walk reads the live grid, so it stays on this thread.
    const int first = firstLineWithin(grid, cwd, pinnedTitle, MAX_RESTORE_RAW_BYTES,
                                      keepScreen);
    const bool keptScrollback = first < grid->scrollbackSize();
    QByteArray raw = serializeStream(grid, cwd, pinnedTitle, first, keepScreen);
    // At most one stream waits for the worker, so memory stays at two
    // streams however many tabs changed.
    waitForPendingSaves();
    s_savesInFlight.fetch_add(1);
    savePool().start([tabId, path, tmpPath, maxFileBytes, keptScrollback,
                      raw = std::move(raw)]() mutable {
        struct Done { ~Done() { s_savesInFlight.fetch_sub(1); } } done;
        if (g_saveWorkerHoldForTest) g_saveWorkerHoldForTest();
        QByteArray compressed = qCompress(raw, 6);
        raw = QByteArray();  // release the stream before hashing and writing
        if (keptScrollback
            && qint64(ENVELOPE_HEADER_SIZE) + compressed.size() > maxFileBytes) {
            // serialize() trims by re-reading the grid, which this thread
            // cannot touch. Leave the prior blob and let the caller redo it.
            QMutexLocker lock(&s_overshootMutex);
            s_overshot.insert(tabId);
            return;
        }
        // ANTS-7323 — a failed write is reported like an overshoot, so the
        // caller redoes it rather than trusting its unchanged-tab key.
        if (!writeBlob(path, tmpPath, seal(compressed))) {
            QMutexLocker lock(&s_overshootMutex);
            s_overshot.insert(tabId);
        }
    });
}

bool SessionManager::saveInFlight() {
    return s_savesInFlight.load() > 0;
}

bool SessionManager::takeOvershoot(const QString &tabId) {
    QMutexLocker lock(&s_overshootMutex);
    return s_overshot.remove(tabId);
}

void SessionManager::waitForPendingSaves() {
    savePool().waitForDone();
}

bool SessionManager::writeBlob(const QString &path, const QString &tmpPath,
                               const QByteArray &data) {
    // ANTS-5151 — scrollback: the temp blob is private or not written, and
    // the previous blob stays in place. O_TRUNC keeps the mode of a temp file
    // a killed save left behind, so the check still matters.
    return writeFileAtomicOwnerOnly(path, tmpPath, data, "session",
                                    TempPerms::Refuse);
}

bool SessionManager::loadSession(const QString &tabId, TerminalGrid *grid,
                                 QString *cwd, QString *pinnedTitle) {
    Decoded session = readSession(tabId);
    if (!session) return false;
    commit(grid, std::move(session), cwd, pinnedTitle);
    return true;
}

SessionManager::Decoded SessionManager::readSession(const QString &tabId) {
    const QString path = sessionPath(tabId);
    if (path.isEmpty()) return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    // ANTS-5031 — keep a file decode() refuses. The caller still opens the
    // tab under this id, so its next save would overwrite the only copy.
    Decoded session;
    if (file.size() <= MAX_RESTORE_FILE_BYTES)  // before reading
        session = decode(file.readAll());
    if (!session) {
        const QString aside = rotateCorruptFileAside(path);
        if (aside.isEmpty())
            qWarning("SessionManager::readSession: %s was refused and could "
                     "not be copied aside", qUtf8Printable(path));
        else
            qWarning("SessionManager::readSession: %s was refused; kept as %s",
                     qUtf8Printable(path), qUtf8Printable(aside));
    }
    return session;
}

QFuture<SessionManager::Decoded> SessionManager::readSessionAsync(const QString &tabId) {
    auto promise = std::make_shared<QPromise<Decoded>>();
    QFuture<Decoded> future = promise->future();
    promise->start();
    wakePool().start([promise, tabId]() {
        promise->addResult(readSession(tabId));
        promise->finish();
    });
    return future;
}

bool SessionManager::peekSession(const QString &tabId, SessionPeek *out) {
    *out = SessionPeek();
    const QString path = sessionPath(tabId);
    if (path.isEmpty()) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    return file.size() <= MAX_RESTORE_FILE_BYTES  // before reading
           && peek(file.readAll(), out);
}

void SessionManager::removeSession(const QString &tabId) {
    // ANTS-5131 — a save still in flight would put the file back.
    waitForPendingSaves();
    QFile::remove(sessionPath(tabId));
}

QStringList SessionManager::savedSessions() {
    QDir dir(sessionDir());
    QStringList files = dir.entryList({QString(kSessionFilePrefix) + QLatin1Char('*') + kSessionFileSuffix}, QDir::Files,
                                      QDir::Time | QDir::Reversed);
    QStringList ids;
    for (const QString &f : files) ids.append(sessionIdFromFileName(f));
    return ids;
}

void SessionManager::saveTabOrder(const QStringList &tabIds, int activeIndex) {
    QString path = sessionDir() + "/tab_order.txt";
    // ANTS-5106 — per-process temp name; see saveSession.
    QString tmpPath = path + QStringLiteral(".%1.tmp").arg(QCoreApplication::applicationPid());
    // First line: active tab index
    QByteArray body = QStringLiteral("active:%1\n").arg(activeIndex).toUtf8();
    for (const QString &id : tabIds) {
        body += id.toUtf8();
        body += '\n';
    }
    // ANTS-7962 — the 30 s autosave calls this every time; an order already
    // on disk needs no rewrite and no fsync on the GUI thread.
    QFile current(path);
    if (current.open(QIODevice::ReadOnly) && current.readAll() == body) return;
    // tab_order.txt anchors restore order: lost after a crash, every saved
    // session blob is orphaned.
    (void)writeFileAtomicOwnerOnly(path, tmpPath, body, "session tab order",
                                   TempPerms::Warn);
}

bool SessionManager::hasTabOrder() {
    return QFile::exists(sessionDir() + "/tab_order.txt");
}

QStringList SessionManager::loadTabOrder(int *activeIndex) {
    const QString dir = sessionDir();  // made once; the ids below only build paths
    QString path = dir + "/tab_order.txt";
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};

    QStringList ids;
    while (!file.atEnd()) {
        QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.isEmpty()) continue;
        // Parse active tab index line
        if (line.startsWith(QLatin1String("active:"))) {
            if (activeIndex)
                *activeIndex = line.mid(7).toInt();
            continue;
        }
        ids.append(line);
    }

    // ANTS-1141 — do NOT remove the manifest on read. Pre-fix
    // code unconditionally deleted tab_order.txt before
    // saveAllSessions had a chance to overwrite it, so a crash
    // within the 5-second uptime floor on
    // MainWindow::saveAllSessions would lose the tab order
    // permanently (the per-session .dat blobs survive but
    // ordering reverts to mtime-based fallback). Atomic-write
    // on save overwrites this file each time, so leaving it in
    // place across reads is safe.
    file.close();

    // Only return IDs whose session files actually exist,
    // adjusting active index to account for filtered-out entries
    QStringList valid;
    int adjustedActive = 0;
    int savedActive = activeIndex ? *activeIndex : 0;

    for (int i = 0; i < ids.size(); ++i) {
        if (QFile::exists(sessionPathIn(dir, ids[i]))) {
            if (i == savedActive)
                adjustedActive = valid.size();
            valid.append(ids[i]);
        }
    }

    if (activeIndex) {
        if (valid.isEmpty())
            *activeIndex = 0;
        else
            *activeIndex = std::clamp(adjustedActive, 0, static_cast<int>(valid.size()) - 1);
    }

    return valid;
}

// ANTS-8089 — empty until first asked for; null once released.
static std::optional<std::unique_ptr<SavedTabsLock>> s_savedTabs;

bool SessionManager::ownsSavedTabs() {
    if (!s_savedTabs)
        s_savedTabs = std::make_unique<SavedTabsLock>(sessionDir() + "/owner.lock");
    return *s_savedTabs && (*s_savedTabs)->held();
}

void SessionManager::markSavedTabsClosing() {
    if (ownsSavedTabs()) (*s_savedTabs)->markClosing();
}

void SessionManager::releaseSavedTabs() {
    waitForPendingSaves();
    s_savedTabs = nullptr;
}

void SessionManager::cleanupOldSessions(int maxAgeDays) {
    QDir dir(sessionDir());
    // ANTS-6508 — a refused file kept aside (loadSession) ages out with the
    // rest; each copy can be as large as the file it was taken from.
    QFileInfoList files =
        dir.entryInfoList({QString(kSessionFilePrefix) + QLatin1Char('*') + kSessionFileSuffix,
                           QString(kSessionFilePrefix) + QLatin1Char('*') + kSessionFileSuffix
                               + QLatin1String(".corrupt-*")},
                          QDir::Files);
    QDateTime cutoff = QDateTime::currentDateTime().addDays(-maxAgeDays);
    // ANTS-5225 — a tab that sleeps until opened keeps its file's old mtime,
    // so a file tab_order.txt names is kept whatever its age.
    const QStringList listed = loadTabOrder();
    const QSet<QString> keep(listed.cbegin(), listed.cend());
    for (const QFileInfo &fi : files) {
        if (fi.lastModified() >= cutoff) continue;
        if (keep.contains(sessionIdFromFileName(fi.fileName()))) continue;
        QFile::remove(fi.absoluteFilePath());
    }
    // ANTS-1141 — sweep orphan .tmp files older than 1 day.
    // saveSession, saveSessionAsync and saveTabOrder write to <name>.<pid>.tmp and
    // rename(2) onto the canonical path; on rename failure
    // (ENOSPC, EROFS, EBUSY etc.) the tmp is QFile::removed in
    // the failure branch. But a hard kill mid-rename can leave
    // the tmp behind. Without this sweep they'd accumulate.
    // ANTS-1822 — scope the glob to the temp names we own: today's
    // <name>.<pid>.tmp and the older <name>.tmp. A bare `*.tmp`
    // would also delete a foreign or in-flight temp another tool
    // dropped in the sessions dir.
    QFileInfoList tmps = dir.entryInfoList(
        {"session_*.dat.tmp", "tab_order.txt.tmp",          // pre-ANTS-5106 names
         "session_*.dat.*.tmp", "tab_order.txt.*.tmp"}, QDir::Files);
    QDateTime tmpCutoff = QDateTime::currentDateTime().addDays(-1);
    for (const QFileInfo &fi : tmps) {
        if (fi.lastModified() < tmpCutoff)
            QFile::remove(fi.absoluteFilePath());
    }
}
