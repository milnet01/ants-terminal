#include "terminalgrid.h"
#include "osc133keyfile.h"
#include "terminalgrid_internal.h"

#include <QByteArray>
#include <QDateTime>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QRect>
#include <QSet>
#include <QMessageAuthenticationCode>
#include <QCryptographicHash>

#include <algorithm>
#include <cctype>
#include <clocale>
#include <cwchar>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <langinfo.h>
#include <utility>

void TerminalGrid::setDebugLog(bool enabled) {
    m_debugLog = enabled;
    if (enabled && !m_debugFile) {
        QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                      + "/ants-terminal";
        QDir().mkpath(dir);
        QString path = dir + "/debug_sgr.log";
        // Owner only: the log holds text from the screen. fchmod covers a file
        // an older version left readable.
        const int fd = ::open(QFile::encodeName(path).constData(),
                              O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (FILE *f = fd >= 0 && ::fchmod(fd, 0600) == 0 ? ::fdopen(fd, "w") : nullptr) {
            // The last grid holding the handle closes it.
            m_debugFile.reset(f, [](FILE *p) { fclose(p); });
            fprintf(f, "=== Ants Terminal SGR debug log ===\n");
        } else if (fd >= 0) {
            ::close(fd);
        }
    } else if (!enabled && m_debugFile) {
        m_debugFile.reset();
    }
}

QColor TerminalGrid::s_palette256[256] = {};
bool TerminalGrid::s_paletteInitialized = false;

void TerminalGrid::initPalette() {
    if (s_paletteInitialized) return;
    s_paletteInitialized = true;

    // 216-color cube (6x6x6)
    for (int i = 0; i < 216; ++i) {
        int r = (i / 36) % 6;
        int g = (i / 6) % 6;
        int b = i % 6;
        s_palette256[16 + i] = QColor(
            r ? 55 + r * 40 : 0,
            g ? 55 + g * 40 : 0,
            b ? 55 + b * 40 : 0
        );
    }

    // 24 grayscale
    for (int i = 0; i < 24; ++i) {
        int v = 8 + i * 10;
        s_palette256[232 + i] = QColor(v, v, v);
    }
}

bool TerminalGrid::ensureUtf8CType() {
    const auto isUtf8 = [] {
        const char *cs = nl_langinfo(CODESET);
        return cs && (std::strcmp(cs, "UTF-8") == 0 || std::strcmp(cs, "utf8") == 0);
    };
    if (isUtf8()) return true;
    // C.UTF-8 is built into glibc 2.35+; the others cover older or
    // non-glibc systems that ship it as a locale package.
    for (const char *name : {"C.UTF-8", "C.utf8", "en_US.UTF-8"}) {
        if (std::setlocale(LC_CTYPE, name) && isUtf8()) return true;
    }
    return false;
}

namespace {
// ANTS-7405 — the one blank-cell builder: a space in default attributes.
Cell blankCell(const QColor &fg, const QColor &bg) {
    Cell c;
    c.attrs.fg = fg;
    c.attrs.bg = bg;
    return c;
}

std::vector<Cell> makeRow(int cols, const QColor &fg, const QColor &bg) {
    return std::vector<Cell>(cols, blankCell(fg, bg));
}
}  // namespace

CellAttrs TerminalGrid::defaultPen() const {
    CellAttrs pen;
    pen.fg = m_defaultFg;
    pen.bg = m_defaultBg;
    return pen;
}

Cell TerminalGrid::erasedCell() const { return blankCell(m_defaultFg, eraseBg()); }

std::vector<Cell> TerminalGrid::takeBlankedCellsRow() {
    const QColor bg = eraseBg();
    while (!m_freeCellBuffers.empty()) {
        std::vector<Cell> buf = std::move(m_freeCellBuffers.back());
        m_freeCellBuffers.pop_back();
        if (static_cast<int>(buf.size()) == m_cols) {
            std::fill(buf.begin(), buf.end(), blankCell(m_defaultFg, bg));
            return buf;
        }
    }
    return makeRow(m_cols, m_defaultFg, bg);
}

// Only http/https/mailto links are honoured; every hyperlink path calls
// this. A hostile program could otherwise emit `javascript:` / `data:` /
// `vnc:` and get Ctrl+click activation via QDesktopServices. `file:` is
// excluded (`xdg-open file:///foo.desktop` autoexecutes via the desktop's
// .desktop handler), and so is `ftp:` (plaintext-credential exfil).
namespace {
bool isAllowedHyperlinkScheme(const std::string &uri) {
    const auto colonPos = uri.find(':');
    if (colonPos == std::string::npos || colonPos == 0) return false;
    std::string scheme(uri.begin(), uri.begin() + colonPos);
    for (auto &c : scheme) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return scheme == "http" || scheme == "https" || scheme == "mailto";
}
}  // namespace

void TerminalGrid::returnCellsRow(std::vector<Cell> &&cells) {
    if (static_cast<int>(cells.size()) == m_cols &&
        static_cast<int>(m_freeCellBuffers.size()) < kFreePoolCap) {
        m_freeCellBuffers.push_back(std::move(cells));
    }
}

// A plain blank draws exactly like a cell past the row's end, so a scrollback
// row may drop it from its tail.
namespace {
bool isPlainBlank(const Cell &c, CellColor defaultBg) {
    const CellAttrs &a = c.attrs;
    return c.codepoint == ' ' && !c.isWideChar && !c.isWideCont
        && !a.underline && !a.inverse && !a.strikethrough
        && (!a.bg.isValid() || a.bg.identical(defaultBg));
}
}  // namespace

int TerminalGrid::usedCells(const TermLine &line) const {
    const int size = static_cast<int>(line.cells.size());
    if (line.softWrapped) return size;
    const CellColor defaultBg(m_defaultBg);
    int keep = size;
    while (keep > 0 && isPlainBlank(line.cells[keep - 1], defaultBg)) --keep;
    for (const auto &kv : line.combining)
        keep = std::max(keep, std::min(size, kv.first + 1));
    return keep;
}

TermLine TerminalGrid::trimmedForScrollback(TermLine &&line) {
    const int keep = usedCells(line);
    if (keep >= static_cast<int>(line.cells.size())) return std::move(line);

    TermLine out;
    out.cells.assign(line.cells.begin(), line.cells.begin() + keep);
    out.dirty = line.dirty;
    out.combining = std::move(line.combining);
    returnCellsRow(std::move(line.cells));
    return out;
}

// Load the OSC 133 HMAC key at construction: the key file, else
// $ANTS_OSC133_KEY (ANTS-6441). Each new tab builds a grid, so it reads the
// file afresh. Empty key = verifier disabled (legacy behaviour: any process
// inside the terminal can emit OSC 133 markers). Non-empty key = every OSC
// 133 marker must carry a matching ahmac= param (see verifyOsc133Hmac and
// packaging/shell-integration/ants-osc133.{bash,zsh}).
TerminalGrid::TerminalGrid(int rows, int cols)
    : TerminalGrid(rows, cols, osc133KeyFromSetup()) {}

TerminalGrid::TerminalGrid(int rows, int cols, QByteArray osc133Key)
    : m_rows(rows), m_cols(cols)
{
    initPalette();
    for (int i = 0; i < 16; ++i) m_ansi[i] = CellColor::ansi(i, QColor(inlineimage::kAnsi16[i]));
    m_scrollBottom = m_rows - 1;
    // ANTS-1204 — the saved main-screen scroll region also defaults to
    // "full screen", so code that reads it outside an alternate-screen
    // session doesn't read 0/0 (the m_savedMain* members keep their
    // header defaults until the first alternate-screen entry overwrites
    // them).
    m_savedMainScrollBottom = m_rows - 1;
    m_currentAttrs = defaultPen();
    m_screenLines.resize(m_rows);
    for (auto &line : m_screenLines) {
        line.cells = makeRow(m_cols, m_defaultFg, m_defaultBg);
    }
    initTabStops(0);
    m_osc133Key = std::move(osc133Key);
}

// ---------------------------------------------------------------------------
// OSC 133 HMAC verification (0.7.0 shell-integration HMAC item)
// ---------------------------------------------------------------------------
// Threat model: an untrusted process running inside the terminal (e.g. a
// malicious TUI, or `cat malicious.txt`) can otherwise emit its own OSC 133
// A/B/C/D markers and pollute the command-block UI — spoofing prompt
// regions, exit codes, and the command_finished plugin event. With a key
// installed, only OSC 133 markers signed by the user's actual shell
// (whose hook reads the key file, ANTS-6441) are honoured.
//
// Message form (canonical, before HMAC):
//   A → "A|<promptId>"
//   B → "B|<promptId>"
//   C → "C|<promptId>"
//   D → "D|<promptId>|<exitCode>"
//   D with an empty exit-code field ("133;D;;aid=…") → "D|<promptId>"
//
// The promptId binds sequential markers to the same shell-side prompt
// instance — a malicious process can't replay a captured `D|123|0` HMAC
// as `B|123` (different message) or as `D|456|0` (different message).
// A whole recorded prompt printed again still verifies and draws a block;
// PromptRegion::fromTabShell is what tells it from this tab's own.
bool TerminalGrid::verifyOsc133Hmac(char marker,
                                     const std::string &promptId,
                                     const std::string &extra,
                                     const std::string &providedHmacHex) const {
    // Verifier disabled — every marker passes (back-compat).
    if (m_osc133Key.isEmpty()) return true;

    // Verifier active but the marker carries no ahmac= field at all → forge.
    if (providedHmacHex.empty() || promptId.empty()) return false;

    // Reconstruct the canonical message. Bare A/B/C carry no extra; D
    // appends the exit code so the UI can't be tricked by replaying a
    // captured D HMAC under a different exit code.
    std::string msg;
    msg.reserve(promptId.size() + extra.size() + 4);
    msg.push_back(marker);
    msg.push_back('|');
    msg.append(promptId);
    if (marker == 'D' && !extra.empty()) {
        msg.push_back('|');
        msg.append(extra);
    }

    QMessageAuthenticationCode mac(QCryptographicHash::Sha256, m_osc133Key);
    mac.addData(msg.data(), static_cast<qsizetype>(msg.size()));
    const QByteArray expectedHex = mac.result().toHex();

    // Constant-time compare on byte length first, then byte-by-byte. We
    // accept ASCII case-insensitive hex from the shell ("ahmac=ABCD..." or
    // "ahmac=abcd...") so both `openssl dgst -sha256 -hmac` (lower) and
    // shells that uppercase printf %X are accepted.
    if (providedHmacHex.size() != static_cast<size_t>(expectedHex.size()))
        return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < providedHmacHex.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(providedHmacHex[i]);
        unsigned char b = static_cast<unsigned char>(expectedHex.at(static_cast<qsizetype>(i)));
        if (a >= 'A' && a <= 'F') a = static_cast<unsigned char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'F') b = static_cast<unsigned char>(b - 'A' + 'a');
        diff |= static_cast<unsigned char>(a ^ b);
    }
    return diff == 0;
}

// True for a prompt id this tab's shell made, the first time A carries it.
bool TerminalGrid::opensTabPrompt(const std::string &promptId) {
    if (m_osc133Key.isEmpty() || m_osc133TabId.empty()) return false;
    if (!promptId.starts_with(m_osc133TabId + '.')) return false;
    return m_osc133UsedIds.insert(promptId).second;
}

void TerminalGrid::initTabStops(int from) {
    m_tabStops.resize(m_cols, false);
    for (int i = (from + 7) / 8 * 8; i < m_cols; i += 8)
        m_tabStops[i] = true;
}

void TerminalGrid::setResponseCallback(ResponseCallback cb) {
    m_responseCallback = std::move(cb);
}

// ANTS-2192 — throttled query-response write. DA/CPR/DSR/DECRQSS/colour/
// Kitty query replies all funnel through here so a program streaming a
// query (e.g. `\e[6n` in a tight loop) can't force one unbounded PTY
// write per request (amplification). Rolling 1 s window mirroring the
// OSC 52 quota; silently drop once the per-second budget is spent. A
// legitimate synchronous query (one request, then a blocking read for
// the reply) issues a single response and never nears the cap. Response
// CONTENT is fixed/derived, never attacker-controlled — this bounds
// VOLUME only.
void TerminalGrid::sendQueryResponse(const std::string &data) {
    if (!m_responseCallback) return;
    m_queryRespQuota.roll(QDateTime::currentMSecsSinceEpoch(), 1000);
    if (m_queryRespQuota.count >= QUERY_RESP_MAX_PER_SEC) return;
    m_queryRespQuota.count += 1;
    m_responseCallback(data);
}

const std::vector<HyperlinkSpan> &TerminalGrid::screenHyperlinks(int row) const {
    static const std::vector<HyperlinkSpan> s_empty;
    if (row >= 0 && row < static_cast<int>(m_screenLines.size()))
        return m_screenLines[row].hyperlinks.view();
    return s_empty;
}

const std::vector<HyperlinkSpan> &TerminalGrid::scrollbackHyperlinks(int idx) const {
    static const std::vector<HyperlinkSpan> s_empty;
    if (idx < 0 || idx >= static_cast<int>(m_scrollback.size())) return s_empty;
    const auto it = m_scrollbackHyperlinks.find(m_scrollbackHlBase + idx);
    return it != m_scrollbackHyperlinks.end() ? it->second : s_empty;
}

void TerminalGrid::pushToScrollback(TermLine &&line) {
    std::vector<HyperlinkSpan> spans = line.hyperlinks.take();
    m_scrollback.push_back(trimmedForScrollback(std::move(line)));  // ANTS-6703
    m_scrollbackBytes += cellBytes(m_scrollback.back());  // ANTS-4534
    ++m_scrollbackPushed;
    if (spans.empty()) return;
    const qint64 key = m_scrollbackHlBase + static_cast<qint64>(m_scrollback.size()) - 1;
    m_scrollbackHyperlinks.insert_or_assign(key, std::move(spans));
}

void TerminalGrid::setMaxScrollback(int lines) {
    ++m_contentRevision;  // ANTS-5030 — may evict scrollback the blob holds
    // Clamp to the documented [1000, 1M] range. The 1M ceiling is the
    // memory bound the rest of the grid relies on (per-image/per-chunk
    // budgeting is undone if scrollback is unbounded). indie-review-2026-05-21.
    m_maxScrollback = std::clamp(lines, 1000, 1'000'000);
    trimScrollbackToCap();
}

void TerminalGrid::setMaxScrollbackMib(int mib) {
    ++m_contentRevision;  // ANTS-5030 — may evict scrollback the blob holds
    m_maxScrollbackMib = std::clamp(mib, 16, 65536);
    trimScrollbackToCap();
}

// The one place scrollback is evicted down to m_maxScrollback lines and
// m_maxScrollbackMib of cell storage (ANTS-4534).
// Each eviction moves the hyperlink key base up one, so spans stay on their
// lines (ANTS-1999, ANTS-5204). Evicted cells go back to the reuse pool.
void TerminalGrid::trimScrollbackToCap() {
    const qint64 byteCap = static_cast<qint64>(m_maxScrollbackMib) * 1024 * 1024;
    while (static_cast<int>(m_scrollback.size()) > m_maxScrollback
           || (m_scrollbackBytes > byteCap && !m_scrollback.empty())) {
        m_scrollbackBytes -= cellBytes(m_scrollback.front());
        returnCellsRow(std::move(m_scrollback.front().cells));
        m_scrollback.pop_front();
        ++m_promptRegionShift;  // ANTS-5029
        ++m_scrollbackHlBase;
    }
    while (!m_scrollbackHyperlinks.empty()
           && m_scrollbackHyperlinks.begin()->first < m_scrollbackHlBase)
        m_scrollbackHyperlinks.erase(m_scrollbackHyperlinks.begin());
}

// ANTS-5029 — prompt regions hold global line numbers (scrollback index plus
// screen row), so each line evicted from the front of the scrollback moves
// every region up by one. A region whose prompt line was evicted is dropped:
// its command text is gone, and a re-run would read some other line.
void TerminalGrid::applyPromptRegionShift() const {
    if (m_promptRegionShift == 0) return;
    const qint64 n = m_promptRegionShift;
    m_promptRegionShift = 0;
    auto shift = [n](std::vector<PromptRegion> &regions) {
        for (PromptRegion &r : regions) {
            r.startLine = static_cast<int>(std::max<qint64>(r.startLine - n, -1));
            r.endLine   = static_cast<int>(std::max<qint64>(r.endLine - n, -1));
            if (r.outputStartLine >= 0)
                r.outputStartLine =
                    static_cast<int>(std::max<qint64>(r.outputStartLine - n, -1));
        }
        regions.erase(std::remove_if(regions.begin(), regions.end(),
                                     [](const PromptRegion &r) {
                                         return r.startLine < 0;
                                     }),
                      regions.end());
    };
    shift(m_promptRegions);
    shift(m_savedMainPromptRegions);
    if (!m_foldedRegions.empty()) indexFolds();
    // Output whose first lines were evicted now starts at the oldest line left.
    if (m_commandOutputStart >= 0)
        m_commandOutputStart = static_cast<int>(std::max<qint64>(m_commandOutputStart - n, 0));
}

// A shorter screen drops the rows below its cursor, and a region on one of them
// moves to `lastLine`, as renumberLines() moves it when the width changes.
void TerminalGrid::clampPromptRegions(int lastLine) {
    for (auto *regions : {&m_promptRegions, &m_savedMainPromptRegions}) {
        for (PromptRegion &r : *regions) {
            const bool endSet = r.endLine >= r.startLine;  // set at OSC 133 B
            r.startLine = std::min(r.startLine, lastLine);
            r.endLine = std::min(r.endLine, endSet ? lastLine : r.startLine - 1);
            r.outputStartLine = std::min(r.outputStartLine, lastLine);
        }
    }
    m_commandOutputStart = std::min(m_commandOutputStart, lastLine);
}

// ANTS-8067 — an erase of screen rows `top` to `bottom` takes the prompts on
// them too. The last region stays: its command may still be running, or its
// prompt being redrawn.
void TerminalGrid::dropErasedPromptRegions(int top, int bottom) {
    applyPromptRegionShift();
    if (m_promptRegions.size() < 2) return;
    const int screenTop = static_cast<int>(m_scrollback.size());
    m_promptRegions.erase(
        std::remove_if(m_promptRegions.begin(), m_promptRegions.end() - 1,
                       [&](const PromptRegion &r) {
                           return r.startLine >= screenTop + top && r.startLine <= screenTop + bottom;
                       }),
        m_promptRegions.end() - 1);
    if (!m_foldedRegions.empty()) indexFolds();
}

// ANTS-7893 — rebuild on a toggle or removal, never on paint or mouse motion.
void TerminalGrid::indexFolds() const {
    m_foldedRegions.clear();
    for (int i = 0; i < static_cast<int>(m_promptRegions.size()); ++i)
        if (m_promptRegions[i].folded) m_foldedRegions.push_back(i);
}

void TerminalGrid::toggleRegionFold(int index) {
    auto &region = promptRegions()[index];
    region.folded = !region.folded;
    indexFolds();
}

int TerminalGrid::promptRegionIndexById(quint64 id) const {
    if (id == 0) return -1;
    const auto &regions = promptRegions();  // settles any pending shift
    for (size_t i = 0; i < regions.size(); ++i)
        if (regions[i].id == id) return static_cast<int>(i);
    return -1;
}

std::pair<int, int> TerminalGrid::promptRegionOutputLines(int index) const {
    const auto &regions = promptRegions();
    const PromptRegion &pr = regions[index];
    const int first = (pr.outputStartLine >= 0) ? pr.outputStartLine : pr.endLine + 1;
    const int end = (index + 1 < static_cast<int>(regions.size()))
                        ? regions[index + 1].startLine
                        : scrollbackSize() + rows();
    return {first, end};
}

namespace {
// ANTS-7329 — one pass for both colours, compared as CellColor: comparing a
// cell to a QColor converted the QColor once per cell, twice per theme change.
struct ColourSwap {
    CellColor fgFrom, fgTo, bgFrom, bgTo;
    const std::array<CellColor, 16> *ansi;   // null: the ANSI colours stay

    void applyAnsi(CellColor &c) const {
        if (const int i = c.ansiIndex(); i >= 0) c = (*ansi)[i];
    }
    void apply(CellAttrs &a) const {
        // identical, not ==: an ANSI colour that looks like the old default
        // is still that ANSI colour.
        if (a.fg.identical(fgFrom)) a.fg = fgTo;
        else if (ansi) applyAnsi(a.fg);
        if (a.bg.identical(bgFrom)) a.bg = bgTo;
        else if (ansi) applyAnsi(a.bg);
        if (ansi) applyAnsi(a.underlineColor);
    }
};

template <typename Lines>
void swapLineColours(Lines &lines, const ColourSwap &swap) {
    for (auto &line : lines)
        for (auto &cell : line.cells)
            swap.apply(cell.attrs);
}
}  // namespace

// A theme change swaps the old theme's colours for the new one's everywhere a
// cell or pen holds them: the visible screen, scrollback, the main screen saved
// while the alternate screen is up, and every saved pen. Missing one leaves
// the old theme's colour showing once it is restored.
void TerminalGrid::recolourStored(CellColor fgFrom, CellColor bgFrom, bool ansi,
                                  std::vector<std::vector<Cell>> *copied) {
    const ColourSwap swap{fgFrom, m_defaultFg, bgFrom, m_defaultBg, ansi ? &m_ansi : nullptr};
    swapLineColours(m_screenLines, swap);
    swapLineColours(m_scrollback, swap);
    swapLineColours(m_savedMainScreen, swap);
    for (CellAttrs *pen : {&m_currentAttrs, &m_savedCursor.attrs, &m_mainSavedCursor.attrs,
                            &m_savedMainAttrs})
        swap.apply(*pen);
    if (copied)
        for (std::vector<Cell> &row : *copied)
            for (Cell &cell : row) swap.apply(cell.attrs);
}

void TerminalGrid::setDefaultColours(const QColor &fg, const QColor &bg) {
    const CellColor oldFg = std::exchange(m_defaultFg, fg);
    const CellColor oldBg = std::exchange(m_defaultBg, bg);
    recolourStored(oldFg, oldBg, false);
}

void TerminalGrid::setThemeColours(const QColor &fg, const QColor &bg,
                                   const QColor (&ansi)[16],
                                   std::vector<std::vector<Cell>> *copied) {
    const CellColor oldFg = std::exchange(m_defaultFg, fg);
    const CellColor oldBg = std::exchange(m_defaultBg, bg);
    for (int i = 0; i < 16; ++i) m_ansi[i] = CellColor::ansi(i, ansi[i]);
    recolourStored(oldFg, oldBg, true, copied);
}

void TerminalGrid::setDefaultFg(const QColor &c) { setDefaultColours(c, m_defaultBg); }
void TerminalGrid::setDefaultBg(const QColor &c) { setDefaultColours(m_defaultFg, c); }

// ANTS-1061 — the parse worker decodes with the shared limits; the grid's
// own constants must not drift from them.
static_assert(TerminalGrid::MAX_IMAGE_DIM == inlineimage::kMaxImageDim);
static_assert(TerminalGrid::MAX_KITTY_CHUNK_BYTES == inlineimage::kMaxKittyChunkBytes);

void TerminalGrid::processAction(const VtAction &action,
                                 const PredecodedImage *predecoded) {
    m_predecoded = predecoded;
    ++m_contentRevision;  // ANTS-5030 — the one ingress for PTY-driven mutation
    switch (action.type) {
    case VtAction::Print:
        if (action.printRun != nullptr) {
            handlePrintRun(action.printRun, action.printRunLen);
        } else {
            handlePrint(action.codepoint);
        }
        break;
    case VtAction::Execute:
        handleExecute(action.controlChar);
        break;
    case VtAction::CsiDispatch:
        handleCsi(action);
        break;
    case VtAction::EscDispatch:
        handleEsc(action);
        break;
    case VtAction::OscEnd:
        handleOsc(action.payload, action.truncated);
        break;
    case VtAction::DcsEnd:
        handleDcs(action.payload, action.truncated);
        break;
    case VtAction::ApcEnd:
        handleApc(action.payload, action.truncated);
        break;
    }
    m_predecoded = nullptr;
}

void TerminalGrid::breakWidePairsAround(int row, int startCol, int endCol) {
    if (row < 0 || row >= m_rows) return;
    auto &line = m_screenLines[row];
    auto &cells = line.cells;
    // Left edge: the cell at startCol is inside the write region. If it is
    // currently a wide continuation, its mate at startCol-1 sits OUTSIDE
    // the write and would strand with isWideChar=true but no neighbor.
    if (startCol > 0 && startCol < m_cols && cells[startCol].isWideCont) {
        auto &mate = cells[startCol - 1];
        mate.codepoint = ' ';
        mate.isWideChar = false;
        mate.isWideCont = false;
        line.combining.erase(startCol - 1);
    }
    // Right edge: the cell at endCol is OUTSIDE the write region. If it is
    // currently a wide continuation, its mate at endCol-1 is inside the
    // write and about to be overwritten — the continuation at endCol will
    // be orphaned with isWideCont=true but no first-half to its left.
    if (endCol > 0 && endCol < m_cols && cells[endCol].isWideCont) {
        auto &orphan = cells[endCol];
        orphan.codepoint = ' ';
        orphan.isWideChar = false;
        orphan.isWideCont = false;
        line.combining.erase(endCol);
    }
}

void TerminalGrid::handlePrintRun(const char *data, int len) {
    // ANTS-7935 — a run holds printable ASCII and valid UTF-8 at or above
    // U+00A0, and no control or DEL (VtAction::printRun), so each byte below
    // 0x80 is printable ASCII. Its ASCII stretches take the batched path;
    // every other character goes through handlePrint, as its own Print
    // action did.
    const auto *p = reinterpret_cast<const unsigned char *>(data);
    const auto *end = p + len;
    while (p < end) {
        const auto *ascii = p;
        while (ascii < end && *ascii < 0x80) ++ascii;
        if (ascii > p && !lineDrawing()) {
            handleAsciiPrintRun(reinterpret_cast<const char *>(p),
                                static_cast<int>(ascii - p));
            p = ascii;
            continue;
        }
        handlePrint(takeRunCodepoint(p));
    }
}

void TerminalGrid::handleAsciiPrintRun(const char *data, int len) {
    // Precondition: every byte in [data, data+len) is in [0x20..0x7E].
    // handlePrintRun passes only the run's ASCII stretches. The fast
    // path therefore skips per-byte wcwidth(), combining-char checks,
    // wide-char handling, and cell() clamping.
    //
    // Logic mirrors handlePrint() but batches per-row spans so row
    // lookup, markScreenDirty, and the combining.erase scan happen
    // once per row instead of once per byte. Delayed-wrap semantics
    // (m_wrapNext after writing the last column) are preserved
    // byte-for-byte identical with the scalar handlePrint() path.
    int i = 0;
    while (i < len) {
        applyPendingWrap();
        if (m_cursorCol >= m_cols) m_cursorCol = m_cols - 1;

        const int row = std::clamp(m_cursorRow, 0, m_rows - 1);
        const int startCol = m_cursorCol;
        auto &line = m_screenLines[row];
        const int available = m_cols - startCol;
        const int remaining = len - i;
        // How many bytes land on this row before we hit the right edge?
        // Write at least 1 (the left wrap above guarantees cursorCol < cols).
        int span = remaining < available ? remaining : available;
        if (span <= 0) break;  // defensive

        if (m_insertMode) insertBlanks(span);
        prepareCellWrite(row, startCol, startCol + span);
        auto &cells = line.cells;
        const CellAttrs attrs = m_currentAttrs;
        bool rowHasCombining = !line.combining.empty();
        for (int k = 0; k < span; ++k) {
            Cell &c = cells[startCol + k];
            Q_ASSERT(static_cast<unsigned char>(data[i + k]) >= 0x20 &&
                     static_cast<unsigned char>(data[i + k]) <= 0x7E);
            c.codepoint = static_cast<uint8_t>(data[i + k]);
            c.attrs = attrs;
            c.isWideChar = false;
            c.isWideCont = false;
            if (rowHasCombining) {
                line.combining.erase(startCol + k);
            }
        }
        markScreenDirty(row);
        i += span;

        // Advance cursor, matching handlePrint's delayed-wrap semantics:
        // the last column write leaves cursor pinned at cols-1 with
        // m_wrapNext=true; the next iteration above triggers the wrap.
        m_cursorCol = startCol + span;
        if (m_cursorCol >= m_cols) {
            m_cursorCol = m_cols - 1;
            m_wrapNext = true;
        }
    }
}

namespace {
// What the DEC Special Graphics set prints for 0x5F to 0x7E, in rows of eight.
constexpr uint32_t kLineDrawing[] = {
    0x00A0, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0,
    0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C,
    0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534,
    0x252C, 0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7};
static_assert(std::size(kLineDrawing) == 0x7E - 0x5F + 1);
}  // namespace

void TerminalGrid::handlePrint(uint32_t cp) {
    if (cp >= 0x5F && cp <= 0x7E && lineDrawing()) cp = kLineDrawing[cp - 0x5F];
    // Combining character (zero-width) — attach to previous cell.
    // Printable ASCII is always width 1; skip the locale-aware wcwidth()
    // call for it.
    int w = (cp >= 0x20 && cp < 0x7F) ? 1 : wcwidth(static_cast<wchar_t>(cp));
    if (w == 0 && cp > 0x20) {
        int targetCol;
        if (m_wrapNext) {
            targetCol = m_cursorCol;  // cursor on the just-written char (delayed wrap)
        } else if (m_cursorCol > 0) {
            targetCol = m_cursorCol - 1;
        } else {
            return;  // no previous cell to attach to
        }
        // ANTS-1334 — if the resolved target lands on a wide-char
        // continuation cell, step one left to the lead. Common at
        // right-edge delayed-wrap with CJK: lead at cols-2, cont at
        // cols-1, m_cursorCol clamps to cols-1 + m_wrapNext=true →
        // combiner would land on cont, which the renderer ignores.
        if (targetCol > 0 && targetCol < m_cols &&
            m_screenLines[m_cursorRow].cells[targetCol].isWideCont)
            --targetCol;
        auto &comb = m_screenLines[m_cursorRow].combining[targetCol];
        if (static_cast<int>(comb.size()) < MAX_COMBINING_PER_CELL)
            comb.push_back(cp);
        return;
    }

    // handleAsciiPrintRun is this function's fast path for printable ASCII
    // runs: a change to the wrap, write or cursor steps here goes there too.
    applyPendingWrap();

    if (m_cursorCol >= m_cols) {
        m_cursorCol = m_cols - 1;
    }

    // Determine character width (1 or 2 cells)
    int charWidth = 1;
    if (w == 2) charWidth = 2;
    else if (w < 0) charWidth = 1; // non-printable, treat as 1

    // For double-width chars, check if we need to wrap
    if (charWidth == 2 && m_cursorCol >= m_cols - 1) {
        if (m_autoWrap) {
            TermLine &line = m_screenLines[m_cursorRow];
            line.softWrapped = true;
            if (m_cols > 1 && line.cells.back().codepoint == ' ') line.cells.back().codepoint = 0;  // see endsInWrapPad
            m_cursorCol = 0;
            newLine();
        } else {
            return; // Can't fit, ignore
        }
    }

    if (m_insertMode) insertBlanks(charWidth);
    // See tests/features/wide_char_overwrite_mate for the wide-pair contract.
    prepareCellWrite(m_cursorRow, m_cursorCol, m_cursorCol + charWidth);

    auto &c = cell(m_cursorRow, m_cursorCol);
    c.codepoint = cp;
    c.attrs = m_currentAttrs;
    if (m_currentAttrs.underline && m_debugLog)
        DBGLOG("PRINT U+%04X '%c' with underline=1 style=%d row=%d col=%d",
               cp, (cp >= 0x20 && cp < 0x7F) ? (char)cp : '?',
               (int)m_currentAttrs.underlineStyle, m_cursorRow, m_cursorCol);
    c.isWideChar = (charWidth == 2);
    c.isWideCont = false;
    markScreenDirty(m_cursorRow);
    if (!m_screenLines[m_cursorRow].combining.empty())
        m_screenLines[m_cursorRow].combining.erase(m_cursorCol);

    if (charWidth == 2 && m_cursorCol + 1 < m_cols) {
        // Mark next cell as continuation
        auto &c2 = cell(m_cursorRow, m_cursorCol + 1);
        c2.codepoint = 0;
        c2.attrs = m_currentAttrs;
        c2.isWideChar = false;
        c2.isWideCont = true;
        m_screenLines[m_cursorRow].combining.erase(m_cursorCol + 1);
    }

    m_cursorCol += charWidth;
    if (m_cursorCol >= m_cols) {
        m_cursorCol = m_cols - 1;
        m_wrapNext = true;
    }
}

void TerminalGrid::handleExecute(char ch) {
    // ANTS-8047 — BEL, SO and SI move nothing, so a pending wrap stays.
    if (ch >= '\b' && ch <= '\r') m_wrapNext = false;
    switch (ch) {
    case '\n':
    case '\x0B':
    case '\x0C':
        if (m_newLineMode) carriageReturn();
        newLine();
        break;
    case '\r':
        carriageReturn();
        break;
    case '\t':
        tab();
        break;
    case '\b':
        if (m_cursorCol > 0) --m_cursorCol;
        break;
    case '\a':
        if (m_bellCallback) m_bellCallback();
        break;
    case '\x0E': m_charsets |= kG1InUse; break;                          // SO
    case '\x0F': m_charsets &= static_cast<uint8_t>(~kG1InUse); break;   // SI
    default: break;  // unhandled: ignored, as xterm does
    }
}

namespace {
// ANTS-8047 — true for a CSI that neither moves the cursor nor erases or edits
// text, so the wrap a character in the last column left pending still happens,
// as in xterm: colour, modes, reports, tab stops, the saved cursor, REP (which
// prints), and the marked forms of `u` (the Kitty keyboard). Modes that switch
// the screen or DECAWM end it where they are handled.
bool keepsPendingWrap(const VtAction &a) {
    if (a.finalChar == 'u') return !a.intermediate.empty();
    return std::string_view("mhlnctqpgbs").find(a.finalChar) != std::string_view::npos;
}
}  // namespace

void TerminalGrid::handleCsi(const VtAction &a) {
    if (!keepsPendingWrap(a)) m_wrapNext = false;
    // ANTS-1827 — a CSI whose params overflowed the 32-param cap is
    // pathological (no legitimate sequence approaches it); applying the
    // partial chain would set a state the stream never specified. Refuse
    // it, mirroring handleOsc()'s truncated-payload refusal.
    if (a.paramsTruncated) {
        DBGLOG("CSI '%c' dropped: param list exceeded 32-param cap", a.finalChar);
        return;
    }
    const auto &p = a.params;
    auto param = [&](int idx, int def = 1) -> int {
        return (idx < static_cast<int>(p.size()) && p[idx] > 0) ? p[idx] : def;
    };

    // A private marker or intermediate makes a different sequence:
    // `CSI ? Pi;Pa;Pv S` is XTSMGRAPHICS, not SU, and `CSI ? Pm r` / `s`
    // restore and save private modes. Only the finals that read the marker
    // themselves take one. `CSI ? J` / `? K` (DECSED/DECSEL) erase as ED/EL
    // do, since no cell is ever protected here.
    switch (a.finalChar) {
    case 'm': case 'p': case 'h': case 'l': case 'c':
    case 'q': case 'g': case 'n': case 'u':
        break;
    case 'J': case 'K':
        if (!a.intermediate.empty() && a.intermediate != "?") return;
        break;
    default:
        if (!a.intermediate.empty()) return;
        break;
    }

    switch (a.finalChar) {
    case 'A': moveCursor(-param(0), 0); break;
    case 'B': moveCursor(param(0), 0); break;
    case 'C': moveCursor(0, param(0)); break;
    case 'D': moveCursor(0, -param(0)); break;
    case 'E': m_cursorCol = 0; moveCursor(param(0), 0); break;
    case 'F': m_cursorCol = 0; moveCursor(-param(0), 0); break;
    case 'G': m_cursorCol = std::clamp(param(0, 1) - 1, 0, m_cols - 1); break;
    case 'H':
    case 'f': {
        // CUP / HVP. When DECOM (origin mode, ?6) is set, row+col are
        // relative to the scroll region origin and the cursor cannot
        // leave the scroll region. Without this translation, vim/tmux/
        // screen jump to the wrong row after entering origin mode and
        // sending an absolute-looking CUP.
        int row = param(0, 1) - 1;
        int col = p.size() > 1 ? param(1, 1) - 1 : 0;
        if (m_originMode) {
            row += m_scrollTop;
            row = std::clamp(row, m_scrollTop, m_scrollBottom);
        }
        setCursorPos(row, col);
        break;
    }
    case 'J': eraseInDisplay(p.empty() ? 0 : p[0]); break;
    case 'K': eraseInLine(p.empty() ? 0 : p[0]); break;
    case 'L': insertLines(param(0)); break;
    case 'M': deleteLines(param(0)); break;
    case 'P': deleteChars(param(0)); break;
    case '@': insertBlanks(param(0)); break;
    case 'S': scrollUp(param(0)); break;
    case 'T': scrollDown(param(0)); break;
    case 'I': {
        // ANTS-1133 — CSI Pn I (CHT): cursor horizontal forward
        // tabulation. Move cursor to the Pn-th tab stop after
        // the current column. Falls back to last column if no
        // more stops. Default Pn=1.
        int n = std::max(1, param(0, 1));
        for (int i = 0; i < n; ++i) {
            int c = m_cursorCol + 1;
            while (c < m_cols &&
                   (c >= static_cast<int>(m_tabStops.size()) || !m_tabStops[c]))
                ++c;
            m_cursorCol = std::min(c, m_cols - 1);
        }
        break;
    }
    case 'Z': {
        // ANTS-1133 — CSI Pn Z (CBT): cursor backward tabulation.
        // Move cursor to the Pn-th tab stop before the current
        // column. Falls back to column 0. Default Pn=1. Bash emits
        // this from `\t` reverse on completions.
        int n = std::max(1, param(0, 1));
        for (int i = 0; i < n; ++i) {
            int c = m_cursorCol - 1;
            while (c > 0 &&
                   (c >= static_cast<int>(m_tabStops.size()) || !m_tabStops[c]))
                --c;
            m_cursorCol = std::max(c, 0);
        }
        break;
    }
    case '`': {
        // ANTS-1133 — CSI Pn ` (HPA): horizontal position absolute.
        // Same as CSI Pn G (CHA) — move cursor to column Pn,
        // 1-based. ncurses emits this for column-absolute writes.
        m_cursorCol = std::clamp(param(0, 1) - 1, 0, m_cols - 1);
        break;
    }
    case 'b': {
        // ANTS-1133 — CSI Pn b (REP): repeat preceding graphic
        // character Pn times. Common in less, ncurses (`tput rep`),
        // and zsh's reset-prompt path as a bandwidth optimisation
        // for runs of `─` borders, spaces, etc. Pre-fix code
        // dropped this silently (no case in the switch),
        // producing missing border chars in less redraws + blanks
        // in TUI separator lines on high-latency PTYs.
        //
        // Find the source cell. With delayed-wrap (m_wrapNext)
        // the just-written character sits at m_cursorCol on the
        // current row; otherwise look one column to the left.
        int srcCol;
        if (m_wrapNext) {
            srcCol = m_cursorCol;
        } else if (m_cursorCol > 0) {
            srcCol = m_cursorCol - 1;
        } else {
            // No previous character to repeat — bail.
            break;
        }
        if (m_cursorRow < 0 || m_cursorRow >= m_rows) break;
        const auto &row = m_screenLines[m_cursorRow];
        if (srcCol < 0 || srcCol >= static_cast<int>(row.cells.size()))
            break;
        // A wide character's second cell holds no text; its first one does.
        if (row.cells[srcCol].isWideCont && srcCol > 0) --srcCol;
        const uint32_t cp = row.cells[srcCol].codepoint;
        if (cp == 0) break;  // empty cell — nothing to repeat
        // ANTS-1209 — pre-fix cap was m_cols * m_rows (e.g. 16,000 calls
        // into the heavy handlePrint per single CSI byte on a 200×80 grid).
        // A malicious payload `\e[16000b\e[16000b...` could pin the parser
        // thread on a single sequence. Real REP use cases (border drawing
        // in less / `tput rep`) need at most m_cols; cap at 2*m_cols so a
        // legit user emitting a "fill the row twice" gesture still works.
        const int count = std::min(param(0), m_cols * 2);
        for (int i = 0; i < count; ++i) {
            handlePrint(cp);
        }
        break;
    }
    case 'd': {
        // VPA (vertical position absolute). Origin-mode aware, mirroring
        // CUP — see the 'H'/'f' case above.
        int row = param(0, 1) - 1;
        if (m_originMode) {
            row += m_scrollTop;
            row = std::clamp(row, m_scrollTop, m_scrollBottom);
        } else {
            row = std::clamp(row, 0, m_rows - 1);
        }
        m_cursorRow = row;
        break;
    }
    case 'm':
        // ANTS-5215 — only a marker-free `m` is SGR. `CSI > 4;2 m` is
        // XTMODKEYS (Claude Code sends it at startup) and `CSI ? 4 m` its
        // query; read as SGR they applied underline and dim to every later
        // cell the program wrote without its own SGR.
        if (a.intermediate.empty()) handleSGR(p, a.colonSep);
        break;
    case 'p':
        if (a.intermediate == "!") {
            // ANTS-1196 — DECSTR (Soft Terminal Reset) per xterm
            // ctlseqs / VT220 ref. Conformant TUIs (vim, neovim, mc,
            // htop) emit this on startup to recover from a hostile
            // prior shell state. Subset of RIS — does NOT wipe
            // screen, scrollback, hyperlinks, OSC 133, callbacks,
            // m_osc133Key, kitty kbd stack, alt-screen state. See
            // tests/features/decstr_soft_reset/spec.md.
            m_scrollTop = 0;
            m_scrollBottom = m_rows - 1;
            m_originMode = false;
            m_insertMode = false;   // newline mode stays, as in xterm
            m_autoWrap = true;
            m_cursorVisible = true;
            m_currentAttrs = defaultPen();
            m_savedCursor = {};
            m_savedCursor.attrs = defaultPen();
            m_wrapNext = false;
            m_charsets = 0;
        }
        break;
    case 'r':
        setScrollRegion(param(0, 1) - 1, p.size() > 1 ? param(1, m_rows) - 1 : m_rows - 1);
        break;
    case 's': saveCursor(); break;
    case 'h':
        if (a.intermediate == "?") {
            for (int v : p) {
                switch (v) {
                case 1: m_applicationCursorKeys = true; break;
                case 3: columnModeChanged(); break;
                case 6: m_originMode = true; break;
                case 7: m_autoWrap = true; m_wrapNext = false; break;
                case 25: m_cursorVisible = true; break;
                case 40: m_allowColumnMode = true; break;
                case 1049:
                case 47:
                case 1047:
                    enterAltScreen(v);
                    break;
                case 1000: m_mouseButtonMode = true; break;
                case 1002: m_mouseMotionMode = true; break;
                case 1003: m_mouseAnyMode = true; break;
                case 1004: m_focusReporting = true; break;
                case 1006: m_mouseSgrMode = true; break;
                case 2004: m_bracketedPaste = true; break;
                case 2026: m_synchronizedOutput = true; break;
                case 2031: m_colorSchemeNotify = true; break;
                default: break;  // unhandled: ignored, as xterm does
                }
            }
        } else if (a.intermediate.empty()) {
            setAnsiModes(p, true);
        }
        break;
    case 'l':
        if (a.intermediate == "?") {
            for (int v : p) {
                switch (v) {
                case 1: m_applicationCursorKeys = false; break;
                case 3: columnModeChanged(); break;
                case 6: m_originMode = false; break;
                case 7: m_autoWrap = false; m_wrapNext = false; break;
                case 25: m_cursorVisible = false; break;
                case 40: m_allowColumnMode = false; break;
                case 1049:
                case 47:
                case 1047:
                    exitAltScreen();
                    break;
                case 1000: m_mouseButtonMode = false; break;
                case 1002: m_mouseMotionMode = false; break;
                case 1003: m_mouseAnyMode = false; break;
                case 1004: m_focusReporting = false; break;
                case 1006: m_mouseSgrMode = false; break;
                case 2004: m_bracketedPaste = false; break;
                case 2026: m_synchronizedOutput = false; break;
                case 2031: m_colorSchemeNotify = false; break;
                default: break;  // unhandled: ignored, as xterm does
                }
            }
        } else if (a.intermediate.empty()) {
            setAnsiModes(p, false);
        }
        break;
    case 'X': {
        // ECH — Erase Character. xterm reference: clears N cells from
        // cursor without moving cursor. Cells are erased to a SPACE
        // with default attrs except for the BCE bg (Background-Color
        // Erase). ANTS-1210 — pre-fix copied m_currentAttrs verbatim,
        // leaving bold/italic/underline active on the resulting space.
        // Each cell becomes erasedCell(), as in clearRow.
        int count = param(0);
        const Cell erased = erasedCell();
        // The erased cells must reach the span caches (URL detection reads
        // the dirty bit) and lose their OSC 8 links, as clearRow's do.
        markScreenDirty(m_cursorRow);
        dropHyperlinkSpans(m_cursorRow, m_cursorCol,
                           std::min(m_cols, m_cursorCol + count));
        // ANTS-7257 — a wide character cut at either edge loses both halves.
        breakWidePairsAround(m_cursorRow, m_cursorCol, std::min(m_cols, m_cursorCol + count));
        for (int i = 0; i < count && m_cursorCol + i < m_cols; ++i) {
            cell(m_cursorRow, m_cursorCol + i) = erased;
            m_screenLines[m_cursorRow].combining.erase(m_cursorCol + i);
        }
        break;
    }
    case 'c':
        if (a.intermediate.empty()) {
            // DA1: Primary Device Attributes
            int da = p.empty() ? 0 : p[0];
            if (da == 0 && m_responseCallback)
                sendQueryResponse("\x1B[?62;4;22c"); // VT220 + Sixel + ANSI color
        } else if (a.intermediate == ">") {
            // DA2: Secondary Device Attributes
            int da = p.empty() ? 0 : p[0];
            if (da == 0 && m_responseCallback)
                sendQueryResponse("\x1B[>41;0;0c"); // xterm-like
        } else if (a.intermediate == "=") {
            // DA3: Tertiary Device Attributes, a unit id nobody reads. Answered
            // because a program that asks waits for it.
            if ((p.empty() || p[0] == 0) && m_responseCallback)
                sendQueryResponse("\x1BP!|00000000\x1B\\");
        }
        break;
    case 'q':
        // DECSCUSR — Set Cursor Style (CSI Ps SP q)
        if (a.intermediate == " ") {
            int ps = p.empty() ? 0 : p[0];
            if (ps >= 0 && ps <= 6)
                m_cursorShape = static_cast<CursorShape>(ps);
        }
        break;
    case 'g':
        // TBC — Tab Clear
        if (a.intermediate.empty()) {
            int mode = p.empty() ? 0 : p[0];
            if (mode == 0) {
                // Clear tab stop at current position
                if (m_cursorCol >= 0 && m_cursorCol < static_cast<int>(m_tabStops.size()))
                    m_tabStops[m_cursorCol] = false;
            } else if (mode == 3) {
                // Clear all tab stops
                std::fill(m_tabStops.begin(), m_tabStops.end(), false);
            }
        }
        break;
    case 'n':
        if (a.intermediate.empty()) {
            if (!p.empty() && p[0] == 6 && m_responseCallback) {
                // CPR: Cursor Position Report. Under DECOM the row is
                // relative to the scroll region, as CUP reads it.
                const int row = m_originMode ? m_cursorRow - m_scrollTop : m_cursorRow;
                std::string r = "\x1B[" + std::to_string(row + 1)
                              + ";" + std::to_string(m_cursorCol + 1) + "R";
                sendQueryResponse(r);
            } else if (!p.empty() && p[0] == 5 && m_responseCallback) {
                // DSR: Device Status Report — terminal OK
                sendQueryResponse("\x1B[0n");
            }
        } else if (a.intermediate == "?") {
            // CSI ? 996 n — Color scheme query
            if (!p.empty() && p[0] == 996 && m_responseCallback) {
                sendQueryResponse(m_defaultBg.lightness() < 128 ? "\x1B[?997;1n"    // dark
                                                                : "\x1B[?997;2n");  // light
            }
        }
        break;
    case 'x':
        // DECREQTPARM, with xterm's answer: no parity, eight bits, 38400 baud
        // each way. 0 asks and allows unasked reports later, 1 only asks.
        if (const int kind = p.empty() ? 0 : p[0]; kind <= 1 && m_responseCallback)
            sendQueryResponse("\x1B[" + std::to_string(kind + 2) + ";1;1;128;128;1;0x");
        break;
    case 'u':
        if (a.intermediate.empty()) {
            // DECRC — Restore cursor position
            restoreCursor();
        } else if (a.intermediate == ">") {
            // CSI > flags u — Kitty keyboard: push current flags, set new.
            // A full stack loses its oldest entry, as the protocol says. The
            // cap is far above real nesting, a level or two.
            int flags = (!p.empty() && p[0] > 0) ? p[0] : 0;
            if (m_kittyKeyStack.size() >= 256) m_kittyKeyStack.erase(m_kittyKeyStack.begin());
            m_kittyKeyStack.push_back(m_kittyKeyFlags);
            m_kittyKeyFlags = flags & kKittyKeyFlags;
        } else if (a.intermediate == "<") {
            // CSI < number u — Kitty keyboard: pop flags from stack
            int count = (!p.empty() && p[0] > 0) ? p[0] : 1;
            for (int i = 0; i < count && !m_kittyKeyStack.empty(); ++i) {
                m_kittyKeyFlags = m_kittyKeyStack.back();
                m_kittyKeyStack.pop_back();
            }
            // Kitty rule: a pop that empties the stack resets all flags.
            if (m_kittyKeyStack.empty() && count > 0)
                m_kittyKeyFlags = 0;
        } else if (a.intermediate == "?") {
            // CSI ? u — Kitty keyboard: query current flags
            if (m_responseCallback) {
                std::string r = "\x1B[?" + std::to_string(m_kittyKeyFlags) + "u";
                sendQueryResponse(r);
            }
        } else if (a.intermediate == "=") {
            // CSI = flags ; mode u — Kitty keyboard: set/or/not flags
            int flags = (!p.empty() && p[0] > 0) ? p[0] : 0;
            int mode = (p.size() > 1 && p[1] > 0) ? p[1] : 1;
            flags &= kKittyKeyFlags;
            switch (mode) {
            case 1: m_kittyKeyFlags = flags; break;           // set
            case 2: m_kittyKeyFlags |= flags; break;          // or
            case 3: m_kittyKeyFlags &= ~flags; break;         // not
            default: break;  // unhandled: ignored, as xterm does
            }
        }
        break;
    default: break;  // unhandled: ignored, as xterm does
    }
    // SECURITY: CSI 20t/21t (XTWINOPS title reporting) intentionally NOT
    // implemented. Reporting the window title allows escape-sequence
    // injection attacks (CVE-2024-56803, CVE-2003-0063). DECRQSS (DCS $q)
    // IS implemented in handleDcs (ANTS-1213 doc-fix 2026-05-08); its
    // replies are terminal-controlled (DECSTBM `r`, SGR `m`,
    // DECSCUSR `SP q`) and don't echo attacker-supplied bytes, so the
    // CVE-2003-0063 echo-back class doesn't apply.
}

void TerminalGrid::handleEsc(const VtAction &a) {
    // ANTS-8047 — only the escapes that move the cursor end a pending wrap: not
    // a charset (`ESC ( B`), a keypad mode or the `ESC \` that ends a string.
    if (a.intermediate == "(" || a.intermediate == ")") {
        const uint8_t set = a.intermediate == "(" ? kG0Lines : kG1Lines;
        m_charsets = static_cast<uint8_t>(a.finalChar == '0' ? m_charsets | set
                                                             : m_charsets & ~set);
        return;
    }
    if (a.intermediate == "#") {
        if (a.finalChar == '8') screenAlignmentPattern();
        return;
    }
    if (a.intermediate.empty()) {
        switch (a.finalChar) {
        case 'M': m_wrapNext = false; reverseIndex(); break;
        case 'D': m_wrapNext = false; newLine(); break;
        case 'E': m_wrapNext = false; carriageReturn(); newLine(); break;
        case '7': saveCursor(); break;
        case '8': restoreCursor(); break;
        case 'H': // HTS — Horizontal Tab Set
            if (m_cursorCol >= 0 && m_cursorCol < static_cast<int>(m_tabStops.size()))
                m_tabStops[m_cursorCol] = true;
            break;
        case '=': // DECKPAM — Application Keypad Mode
            m_applicationKeypad = true;
            break;
        case '>': // DECKPNM — Normal Keypad Mode
            m_applicationKeypad = false;
            break;
        case 'c': {
            // RIS — Reset to Initial State (ESC c). Wipes grid, cursor,
            // attrs, modes, scrollback. Integration callbacks (installed
            // by TerminalWidget, shell-integration, plugins, audit) MUST
            // survive the reset — otherwise a timed `tput reset` /
            // `reset(1)` from the running shell silently kills desktop
            // notifications, progress bars, command-finished hooks,
            // line-completion triggers, user-var reporting, and the
            // OSC 133 forgery alarm. `m_osc133Key` is a security
            // configuration (key file, else environment) and also survives.
            // Documented ROADMAP § Tier 2 (2026-04-23 re-review).
            auto responseCb        = std::move(m_responseCallback);
            auto clipboardCb       = std::move(m_clipboardCallback);
            auto bellCb            = std::move(m_bellCallback);
            auto notifyCb          = std::move(m_notifyCallback);
            auto lineCompletionCb  = std::move(m_lineCompletionCallback);
            auto progressCb        = std::move(m_progressCallback);
            auto commandFinishedCb = std::move(m_commandFinishedCallback);
            auto userVarCb         = std::move(m_userVarCallback);
            auto osc133ForgeryCb   = std::move(m_osc133ForgeryCallback);
            auto promptMarkerCb    = std::move(m_promptMarkerCallback);
            auto programStatusCb   = std::move(m_programStatusCallback);
            // ANTS-5033, ANTS-5122 — the per-minute quotas survive, window
            // starts included: a zeroed start reads as an expired window and
            // would reset the count on the next write.
            const MinuteQuotas quotas = m_quotas;
            // The reply budget and the forgery alarm's cooldown bound what
            // the stream can cause, and ids and the pushed-line count are
            // held by callers across a reset.
            const RateWindow queryRespQuota = m_queryRespQuota;
            const qint64 forgeryNotifyMs = m_osc133LastForgeryNotifyMs;
            const quint64 nextRegionId = m_nextPromptRegionId;
            // ANTS-8037 — the shell keeps its tab id across a reset.
            std::string osc133TabId = std::move(m_osc133TabId);
            auto osc133UsedIds      = std::move(m_osc133UsedIds);
            const uint64_t scrollbackPushed = m_scrollbackPushed;
            // Both only ever rise: a repeated value would read as "unchanged".
            const uint64_t contentRevision = m_contentRevision;
            const int forgeryCount = m_osc133ForgeryCount;
            const bool hadProgress = m_progressState != ProgressState::None;
            const bool hadProgramStatus = !m_programStatus.empty();
            // ANTS-4456 — configuration pushed onto the grid from outside is
            // part of the INITIAL state RIS returns to, not something it
            // discards. xterm re-reads its resources on RIS rather than
            // falling back to values compiled into the binary; the theme's
            // default colours (TerminalWidget::applyThemeColors) and the
            // configured scrollback depth (MainWindow, per terminal) are this
            // terminal's equivalent. Without these, `reset(1)` in a shell
            // reverted to the colours in this class's own declaration and
            // shrank the scrollback cap — and since the cursor and selection
            // colours live on TerminalWidget and survive, the result was one
            // theme's text on another theme's furniture.
            const QColor cfgFg     = m_defaultFg;
            const QColor cfgBg     = m_defaultBg;
            const std::array<CellColor, 16> cfgAnsi = m_ansi;
            const int cfgScrollback = m_maxScrollback;
            const int cfgScrollbackMib = m_maxScrollbackMib;  // ANTS-4534 INV-4
            // ANTS-7257 — the cell size describes the widget's font.
            const int cellPxW = m_cellPixelWidth, cellPxH = m_cellPixelHeight;
            // The opt-in SGR debug log, and the pause the widget sets while
            // the user is scrolled up, belong to the terminal, not the stream.
            auto debugFile = m_debugFile;
            const bool debugLog = m_debugLog;
            const bool guardSuspended = m_doublingGuardSuspended;
            *this = TerminalGrid(m_rows, m_cols, std::move(m_osc133Key));
            m_debugFile = std::move(debugFile);
            m_debugLog = debugLog;
            m_doublingGuardSuspended = guardSuspended;
            m_responseCallback        = std::move(responseCb);
            m_clipboardCallback       = std::move(clipboardCb);
            m_bellCallback            = std::move(bellCb);
            m_notifyCallback          = std::move(notifyCb);
            m_lineCompletionCallback  = std::move(lineCompletionCb);
            m_progressCallback        = std::move(progressCb);
            m_commandFinishedCallback = std::move(commandFinishedCb);
            m_userVarCallback         = std::move(userVarCb);
            m_osc133ForgeryCallback   = std::move(osc133ForgeryCb);
            m_promptMarkerCallback    = std::move(promptMarkerCb);
            m_programStatusCallback   = std::move(programStatusCb);
            m_quotas                  = quotas;
            m_queryRespQuota          = queryRespQuota;
            m_osc133LastForgeryNotifyMs = forgeryNotifyMs;
            m_nextPromptRegionId      = nextRegionId;
            m_osc133TabId             = std::move(osc133TabId);
            m_osc133UsedIds           = std::move(osc133UsedIds);
            m_scrollbackPushed        = scrollbackPushed;
            m_contentRevision         = contentRevision;
            m_osc133ForgeryCount      = forgeryCount;
            // Through the setters, not by assigning the members back: they
            // also re-point cells still carrying the constructor's default
            // colour, which a bare assignment would leave at the
            // compiled-in value.
            setDefaultFg(cfgFg);
            setDefaultBg(cfgBg);
            m_ansi = cfgAnsi;   // no cell of the new grid holds one yet
            setMaxScrollback(cfgScrollback);
            setMaxScrollbackMib(cfgScrollbackMib);
            setCellPixelSize(cellPxW, cellPxH);
            if (hadProgress && m_progressCallback) m_progressCallback(ProgressState::None, 0);
            if (hadProgramStatus && m_programStatusCallback) m_programStatusCallback();
            break;
        }
        default: break;  // unhandled: ignored, as xterm does
        }
    }
}

// Strip C1 control bytes (0x80–0x9F) from a string bound for a desktop
// notification. C1 controls carry terminal-control semantics and have no place
// in a notification daemon's title/body. C0 controls are left intact so a
// legitimately multi-line body keeps its newlines. ANTS-1667.
namespace {
QString stripC1Controls(const QString &in) {
    QString out;
    out.reserve(in.size());
    for (const QChar &ch : in) {
        const ushort u = ch.unicode();
        if (!(u >= 0x80 && u <= 0x9F))
            out += ch;
    }
    return out;
}
}  // namespace

void TerminalGrid::handleOsc(const std::string &payload, bool truncated) {
    if (payload.empty()) return;

    // Find the OSC number (everything before the first ';')
    size_t semi = payload.find(';');
    std::string oscNum = (semi != std::string::npos) ? payload.substr(0, semi) : payload;

    // ANTS-1663 — a payload that overflowed the parser's 10 MiB accumulator was
    // silently truncated. The byte-exact consumers (OSC 8 hyperlink URI, OSC 52
    // base64 clipboard, OSC 1337 inline image) would otherwise act on a corrupt
    // prefix: a half URI, garbage clipboard bytes, or half an image, which the
    // parse worker already refuses. Refuse the directive outright. Other OSC numbers
    // (title, colour query, progress) degrade gracefully on truncation.
    if (truncated && (oscNum == "8" || oscNum == "52" || oscNum == "1337")) return;

    const bool hasArg = semi != std::string::npos;
    // OSC 0 or OSC 2 — window title
    if ((oscNum == "0" || oscNum == "2") && hasArg)
        oscSetTitle(payload.c_str() + semi + 1);
    // OSC 10/11/12 — default colour, the query form ("?") only
    else if ((oscNum == "10" || oscNum == "11" || oscNum == "12") && hasArg &&
             payload.compare(semi + 1, std::string::npos, "?") == 0)
        oscReplyDefaultColour(oscNum);
    // OSC 8 — Hyperlinks: OSC 8 ; params ; uri ST (open) or OSC 8 ; ; ST (close)
    else if (oscNum == "8" && hasArg)
        handleOsc8(payload.substr(semi + 1));
    // OSC 52 — Clipboard access
    else if (oscNum == "52" && hasArg)
        oscClipboard(payload.substr(semi + 1));
    // OSC 133 — Shell integration
    else if (oscNum == "133" && hasArg && semi + 1 < payload.size())
        oscShellIntegration(payload.substr(semi + 1));
    // OSC 1337 — iTerm2 multi-purpose channel.
    //   ESC ] 1337 ; File=<params>:<base64>      → inline image
    //   ESC ] 1337 ; SetUserVar=<NAME>=<base64>  → user-var (WezTerm/iTerm2)
    // Disambiguate by the byte after "1337;": 'F' (File=...) vs 'S' (SetUserVar=...).
    // Cheap prefix peek avoids running the image-decode path on user-var traffic
    // and vice versa.
    else if (payload.compare(0, 5, "1337;") == 0) {
        if (payload.compare(5, 11, "SetUserVar=") == 0 && m_userVarCallback)
            oscSetUserVar(payload.substr(16));  // strip "1337;SetUserVar="
        else
            handleOscImage(payload);
    }
    // OSC 9;4 — ConEmu / Microsoft Terminal progress reporting
    // Spec: https://learn.microsoft.com/en-us/windows/terminal/tutorials/progress-bar-sequences
    // Payload: "9;4" or "9;4;<state>" or "9;4;<state>;<percent>".
    //
    // ANTS-1197 — discriminator must accept the minimal "9;4" form
    // (ConEmu state-0 / "remove progress"). Pre-fix required the
    // trailing ";" + state byte (length >= semi+3 + payload[semi+2]
    // == ';'), so a shell emitting `\e]9;4\e\\` to clear progress
    // landed in the notification fall-through branch with body "4".
    // The byte after `4` must be `;` OR end-of-payload — anything
    // else (`9;42`, `9;4Hello`) is a notification.
    else if (oscNum == "9" && hasArg &&
             payload.size() >= semi + 2 &&
             payload[semi + 1] == '4' &&
             (payload.size() == semi + 2 || payload[semi + 2] == ';'))
        oscProgress(payload.size() > semi + 2 ? payload.substr(semi + 3) : std::string{});
    // OSC 9 — Desktop notification (body only, iTerm2/Ghostty style)
    else if (oscNum == "9" && hasArg && m_notifyCallback)
        oscNotify(payload.substr(semi + 1));
    // ANTS-7239 — OSC 22: the mouse pointer shape. No ';' is an empty name.
    else if (oscNum == "22") {
        setPointerShapeFromOsc(semi == std::string::npos
            ? std::string_view{} : std::string_view(payload).substr(semi + 1));
    }
    // ANTS-8107 — OSC 7501: what the program is doing.
    else if (oscNum == "7501" && hasArg)
        oscProgramStatus(std::string_view(payload).substr(semi + 1));
    // OSC 777 — Desktop notification (notify;title;body, foot/Ghostty/WezTerm style)
    else if (oscNum == "777" && hasArg && m_notifyCallback)
        oscNotify777(payload.substr(semi + 1));
}

// OSC 0 / 2 — the window title, control characters stripped.
void TerminalGrid::oscSetTitle(const char *utf8) {
    QString title = QString::fromUtf8(utf8);
    QString sanitized;
    sanitized.reserve(title.size());
    for (const QChar &ch : title) {
        const ushort u = ch.unicode();
        // Strip C0 (< 0x20), DEL (0x7F) and — ANTS-1667 — C1 controls
        // (0x80–0x9F), which would otherwise reach the window-manager
        // title surface as raw control bytes.
        if (u >= 0x20 && u != 0x7F && !(u >= 0x80 && u <= 0x9F))
            sanitized += ch;
    }
    // ANTS-4456 — through setTitle, which owns the length bound, so
    // this ingress and the session-restore path cannot drift apart.
    setTitle(sanitized);
}

// OSC 10/11/12 — default fg/bg/cursor color query (xterm convention).
// Apps (delta, neovim, bat, lazygit, fzf, jj, …) use the query form to
// auto-detect dark vs light theme without relying on COLORFGBG, which is
// unreliable across terminals. Only the query form ("?") is handled; we
// deliberately ignore the set form since the default fg/bg/cursor are
// theme-driven and writable by any in-terminal process would be a theme
// injection vector. Response: OSC <num> ; rgb:RRRR/GGGG/BBBB ST (16-bit
// per channel, xterm format).
void TerminalGrid::oscReplyDefaultColour(const std::string &oscNum) {
    QColor c;
    // NOLINTNEXTLINE(bugprone-branch-clone): deliberate
    if (oscNum == "10")      c = m_defaultFg;
    else if (oscNum == "11") c = m_defaultBg;
    else                     c = m_defaultFg;  // OSC 12: fall back to fg (grid has no separate cursor color)
    if (c.isValid() && m_responseCallback) {
        char buf[64];
        std::snprintf(buf, sizeof(buf),
                      "\x1B]%s;rgb:%04x/%04x/%04x\x1B\\",
                      oscNum.c_str(),
                      c.red()   * 0x0101,
                      c.green() * 0x0101,
                      c.blue()  * 0x0101);
        sendQueryResponse(buf);
    }
}

// OSC 52 — Clipboard access: OSC 52 ; selection ; base64-data ST. `rest` is
// what follows "52;".
void TerminalGrid::oscClipboard(const std::string &rest) {
    size_t semi2 = rest.find(';');
    if (semi2 != std::string::npos) {
        // ANTS-1201 — collapse the multi-char selection field
        // (per xterm: any of c=clipboard, p=primary, s=select,
        // q=cut-buffer-0, 0-7=cut-buffers, plus combinations like
        // `s0`) down to a single shipping char {'c','p'}: the
        // widget routes it to QClipboard::Clipboard or
        // QClipboard::Selection. Empty selection per xterm spec
        // defaults to `s0` (=primary); we follow modern OSC52
        // implementations (xterm.js, kitty) and default to
        // clipboard ('c') instead — primary's middle-click paste
        // behaviour surprises users who didn't explicitly request
        // it.
        const std::string selectionField = rest.substr(0, semi2);
        char selChar = 'c';
        for (char s : selectionField) {
            if (s == 'p' || s == 's') { selChar = 'p'; break; }
            if (s == 'c') { selChar = 'c'; break; }
        }
        std::string b64 = rest.substr(semi2 + 1);
        if (b64 == "?") {
            // Query — not supported for security (terminal exfil vector)
        } else {
            // Cap clipboard writes at 1MB decoded (base64 expands ~4/3, so
            // ~1.33MB encoded). Larger pastes are almost certainly abuse;
            // real user copy operations are well below this.
            constexpr int kMaxClipboardBytes = 1 * 1024 * 1024;
            if (b64.size() > static_cast<size_t>(kMaxClipboardBytes) * 4 / 3 + 16) {
                // Silently drop oversized payload
                return;
            }
            // Strict decode: malformed base64 decodes to nothing rather
            // than writing corrupt bytes to the clipboard.
            // indie-review-2026-05-21.
            QByteArray decoded = inlineimage::decodeBase64Strict(b64);
            if (decoded.size() > kMaxClipboardBytes) {
                return;
            }
            if (!decoded.isEmpty()) {
                // Per-terminal rolling 60s write quota (independent of the
                // per-string cap). Protects against drip-feed exfiltration
                // and against runaway programs. Silently drop once the
                // window's budget is exhausted.
                if (!m_quotas.osc52.takeMinute(QDateTime::currentMSecsSinceEpoch(),
                                               OSC52_MAX_WRITES_PER_MIN, decoded.size(),
                                               OSC52_MAX_BYTES_PER_MIN))
                    return;

                // ANTS-1739 — emit clipboard set on the DEDICATED
                // clipboard channel, never the PTY response callback.
                // selChar is 'c' (system clipboard) or 'p' (primary/
                // X11 selection); the widget maps it to
                // QClipboard::Clipboard / QClipboard::Selection.
                // (Pre-fix this muxed through m_responseCallback
                // behind a "\0OSC52:" sentinel — see header rationale.)
                if (m_clipboardCallback) {
                    m_clipboardCallback(
                        std::string(decoded.constData(), decoded.size()),
                        selChar);
                }
            }
        }
    }
}

namespace {
constexpr int kMaxCommandBytes = 4096;

// The C marker's cmd= value: percent-encoded UTF-8. Re-run types it into the
// shell, so of the control characters only a line break is accepted.
QString decodeCommandParam(const std::string &value) {
    if (value.empty() || value.size() > kMaxCommandBytes) return {};
    const QByteArray raw = QByteArray::fromPercentEncoding(
        QByteArray(value.data(), static_cast<qsizetype>(value.size())));
    const QString text = QString::fromUtf8(raw);
    if (text.toUtf8() != raw) return {};
    for (const QChar ch : text)
        if (ch.category() == QChar::Other_Control && ch != '\n') return {};
    return text;
}
}  // namespace

QString TerminalGrid::typedCommand(const PromptRegion &pr, int outputLine) const {
    // Enter puts C on a later line. A shell hook that sends both after Enter
    // gives no way to tell the command from what stood there before.
    if (!m_commandStartKnown || pr.endLine < 0 || outputLine <= pr.endLine) return {};
    const int history = static_cast<int>(m_scrollback.size());
    const auto rowAt = [&](int line) -> const TermLine & {
        return line < history ? m_scrollback[line] : m_screenLines[line - history];
    };
    const auto isBlank = [](const TermLine &row, int col) {
        return row.cells[col].codepoint == ' ' || row.cells[col].codepoint == 0;
    };
    QString text;
    for (int line = pr.endLine; line < outputLine; ++line) {
        const TermLine &row = rowAt(line);
        const int cols = static_cast<int>(row.cells.size());
        const auto &combining = row.combining.view();
        for (int col = line == pr.endLine ? pr.commandStartCol : 0; col < cols; ++col) {
            const Cell &cell = row.cells[col];
            if (cell.isWideCont) continue;  // the glyph's second half
            Utf16::append(text, cell.codepoint == 0 ? U' ' : cell.codepoint);
            const auto marks = combining.find(col);
            if (marks == combining.end()) continue;
            for (const uint32_t mark : marks->second) Utf16::append(text, mark);
        }
        if (text.size() > kMaxCommandBytes) return {};
        if (row.softWrapped && line + 1 < outputLine) {
            // The row runs on. A blank at its edge is a typed space, except
            // where a wide glyph did not fit, or an edit shortened the row
            // and left its wrap mark: then the cells cannot tell.
            const bool wideNext = !rowAt(line + 1).cells.empty() &&
                                  rowAt(line + 1).cells[0].isWideChar;
            if (cols < 2 || (isBlank(row, cols - 1) && !row.cells[cols - 1].isWideCont &&
                             (wideNext || isBlank(row, cols - 2))))
                return {};
            continue;
        }
        while (text.endsWith(' ')) text.chop(1);  // the padding cells
        if (line + 1 < outputLine) text += '\n';
    }
    return text;
}

// OSC 133 — Shell integration: OSC 133 ; A/B/C/D [ ; key=value ]* ST
//
// 0.7.0: parse extends from the legacy `OSC 133;<marker>[;<exitCode>]`
// form to also accept trailing `key=value` params separated by ';'.
// Recognised params: `aid=<promptId>` and `ahmac=<hex>` (HMAC-SHA256
// over the canonical message — see verifyOsc133Hmac). With a key
// (osc133KeyFromSetup), missing/invalid HMACs cause the marker to be
// dropped so printed output can't forge prompt regions or exit codes.
// Without one the legacy permissive behaviour is unchanged.
//
// `rest` is what follows "133;": the marker letter first.
// ANTS-6107 — C may carry the typed command as cmd=<percent-encoded UTF-8>,
// from a shell whose screen does not show it exactly, as zsh with a right
// prompt. The signature does not cover it: whoever can produce a valid C for
// a prompt could as well write the command on the screen.
void TerminalGrid::oscShellIntegration(const std::string &rest) {
    const char marker = rest[0];
    // ANTS-1209 — bound the marker set BEFORE the HMAC verifier
    // path runs. With m_osc133Key set, every received `OSC 133;X;...`
    // triggers a SHA-256 verification round; an attacker can pin
    // a parse-thread CPU by spamming markers we don't recognize
    // (`OSC 133;Z;ahmac=<hex>` repeats). Drop early — only A/B/C/D
    // are spec'd, and unknown markers fall through with no useful
    // side effect anyway.
    if (marker != 'A' && marker != 'B' && marker != 'C' && marker != 'D') {
        return;
    }

    // Split rest on ';'. parts[0] = marker letter (single char),
    // parts[1] (D only) = exit code, then any key=value pairs.
    std::vector<std::string> parts;
    {
        size_t pos = 0;
        while (pos <= rest.size()) {
            size_t next = rest.find(';', pos);
            if (next == std::string::npos) {
                parts.emplace_back(rest.substr(pos));
                break;
            }
            parts.emplace_back(rest.substr(pos, next - pos));
            pos = next + 1;
        }
    }

    std::string promptId;
    std::string providedHmacHex;
    std::string exitCodeStr;
    std::string commandParam;
    // For D, parts[1] is the bare exit code (legacy positional form).
    // Trailing key=value pairs start at parts[2] for D, parts[1] for A/B/C.
    const size_t kvStart = (marker == 'D' && parts.size() >= 2) ? 2 : 1;
    if (marker == 'D' && parts.size() >= 2) exitCodeStr = parts[1];
    for (size_t i = kvStart; i < parts.size(); ++i) {
        const std::string &p = parts[i];
        const size_t eq = p.find('=');
        if (eq == std::string::npos) continue;
        std::string k = p.substr(0, eq);
        std::string v = p.substr(eq + 1);
        // Every region keeps its id, so its length is capped (ANTS-8067).
        if (k == "aid" && v.size() <= 256) promptId = v;
        else if (k == "ahmac") providedHmacHex = v;
        else if (k == "cmd") commandParam = v;
    }

    // Verify before mutating any state. On failure: increment the
    // forgery counter, fire the throttled callback, and return without
    // touching m_promptRegions / m_lastExitCode / callbacks. The
    // forging process must not be able to side-effect the UI even
    // partially.
    if (!verifyOsc133Hmac(marker, promptId, exitCodeStr, providedHmacHex)) {
        ++m_osc133ForgeryCount;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (m_osc133ForgeryCallback &&
            (m_osc133LastForgeryNotifyMs == 0 ||
             nowMs - m_osc133LastForgeryNotifyMs >= OSC133_FORGERY_COOLDOWN_MS)) {
            m_osc133LastForgeryNotifyMs = nowMs;
            m_osc133ForgeryCallback(m_osc133ForgeryCount);
        }
        DBGLOG("OSC 133 HMAC verification failed: marker=%c aid='%s' ahmac='%s'",
               marker, promptId.c_str(), providedHmacHex.c_str());
        return;
    }

    // zsh PROMPT_SP-style guard: if the previous command's last
    // output didn't end with a newline, the prompt would render
    // partway through the last output line (e.g. `cat file.json`
    // whose tail is `}` with no trailing newline — the next
    // `$ ` prompt appears right after the `}`). Nudge the cursor
    // to column 0 of the next line before recording the prompt
    // region so the prompt always starts on its own line. User
    // report 2026-04-20. zsh does this shell-side via its
    // PROMPT_SP option; bash / fish don't, but they all emit
    // OSC 133 A at prompt-start when shell integration is
    // installed, so the terminal can do it instead.
    if (marker == 'A' && m_cursorCol > 0) {
        carriageReturn();
        newLine();
    }
    // ANTS-5029 — settle pending eviction before `globalLine` is compared
    // with, or written beside, the stored regions' line numbers.
    applyPromptRegionShift();
    const int globalLine = static_cast<int>(m_scrollback.size()) + m_cursorRow;
    switch (marker) {
    case 'A': // Prompt start
        m_shellIntegState = 'A';
        m_commandStartKnown = false;
        // ANTS-7239 — the program that set a pointer shape has ended.
        m_pointerShape.reset();
        endProgram();
        // Regions are kept in line order; one below this prompt was erased.
        while (!m_promptRegions.empty() && m_promptRegions.back().startLine > globalLine) {
            if (m_promptRegions.back().folded) m_foldedRegions.pop_back();
            m_promptRegions.pop_back();
        }
        m_promptRegions.push_back({.startLine = globalLine,
                                   .endLine = globalLine,
                                   .id = m_nextPromptRegionId++,
                                   .promptId = promptId,
                                   .fromTabShell = opensTabPrompt(promptId)});
        break;
    case 'B': // Command start (end of prompt)
        m_shellIntegState = 'B';
        if (!m_promptRegions.empty()) {
            m_promptRegions.back().endLine = globalLine;
            m_promptRegions.back().commandStartMs = QDateTime::currentMSecsSinceEpoch();
            // Record the cursor column at B fire — this is where the PS1
            // ends and the user's command text begins on the prompt line.
            // Block UI uses this to extract just the command (strip PS1).
            m_promptRegions.back().commandStartCol = m_cursorCol;
            // With a wrap pending, the text starts on the next row instead.
            m_commandStartKnown = !m_wrapNext;
        }
        break;
    case 'C': // Command output start
        m_shellIntegState = 'C';
        if (!m_promptRegions.empty()) {
            PromptRegion &pr = m_promptRegions.back();
            // The first C ends the typing; a second one stands below output.
            if (!pr.hasOutput) {
                // Bash sends B before the user starts typing.
                pr.commandStartMs = QDateTime::currentMSecsSinceEpoch();
                pr.commandText = commandParam.empty() ? typedCommand(pr, globalLine)
                                                      : decodeCommandParam(commandParam);
                // ANTS-8037 — text read off the screen may have been there
                // before the prompt; only the shell can say what was typed.
                if (commandParam.empty() || promptId != pr.promptId) pr.fromTabShell = false;
            }
            m_commandStartKnown = false;
            pr.hasOutput = true;
            pr.outputStartLine = globalLine;
        }
        m_commandOutputStart = globalLine;
        break;
    case 'D': { // Command finished
        m_shellIntegState = 0;
        qint64 endMs = QDateTime::currentMSecsSinceEpoch();
        qint64 durationMs = 0;
        if (!m_promptRegions.empty()) {
            auto &pr = m_promptRegions.back();
            if (promptId != pr.promptId) pr.fromTabShell = false;
            pr.commandEndMs = endMs;
            qint64 startMs = pr.commandStartMs;
            // ANTS-5077 — wall-clock stamps; clamp a backwards clock step.
            if (startMs > 0) durationMs = qMax<qint64>(0, endMs - startMs);
        }
        // ANTS-7083 — a D with no code, or one that does not parse, means
        // the status is unknown, as other terminals read it (Windows
        // Terminal sends a bare D when no command ran): no pass/fail mark
        // and no exit number. m_lastExitCode stays 0 so readers that only
        // act on a failure stay quiet.
        m_lastExitCode = 0;
        m_lastExitCodeKnown = false;
        if (!exitCodeStr.empty()) {
            try {
                m_lastExitCode = std::stoi(exitCodeStr);
                m_lastExitCodeKnown = true;
            } catch (...) {
                DBGLOG("OSC 133 D exit-code parse failed: '%s'", exitCodeStr.c_str());
            }
        }
        // Record the exit code on the closing region (0.7.0 block UI reads
        // region.exitCode directly so it can paint per-block pass/fail
        // indicators without relying on the grid-global most-recent value).
        if (!m_promptRegions.empty()) {
            m_promptRegions.back().exitCode = m_lastExitCode;
            m_promptRegions.back().exitCodeKnown = m_lastExitCodeKnown;
        }
        // Notify consumers (TerminalWidget → MainWindow → PluginManager
        // command_finished event). Fires after exit code is parsed so the
        // payload is complete.
        if (m_commandFinishedCallback)
            m_commandFinishedCallback(m_lastExitCode, durationMs);
        break;
    }
    default: break;  // unhandled: ignored, as xterm does
    }
    // ANTS-4272 — after the state change, so a plugin sees the marker the
    // grid has already applied. A forged marker returned above.
    if (m_promptMarkerCallback)
        m_promptMarkerCallback(marker, marker == 'D' ? m_lastExitCode : 0);
    // Cap stored prompt regions
    while (static_cast<int>(m_promptRegions.size()) > MAX_PROMPT_REGIONS) {
        m_promptRegions.erase(m_promptRegions.begin());
        if (!m_foldedRegions.empty()) indexFolds();
    }
}

// OSC 1337 ; SetUserVar=<NAME>=<base64> — a user variable (WezTerm/iTerm2).
// `rest` is what follows "SetUserVar=".
void TerminalGrid::oscSetUserVar(const std::string &rest) {
    size_t eq = rest.find('=');
    if (eq != std::string::npos) {
        std::string name = rest.substr(0, eq);
        std::string b64  = rest.substr(eq + 1);
        // Reject empty / overlong names. iTerm2 caps NAME to identifier-
        // ish; we match that pragmatically (≤128 chars, non-empty).
        if (!name.empty() && name.size() <= 128) {
            constexpr int kMaxUserVarBytes = 4096;
            // ANTS-1655 — bound the base64 input BEFORE decoding so a
            // hostile multi-MB payload can't force a ~7.5 MB transient
            // allocation only to be truncated to 4 KiB. base64 inflates
            // 4:3, so 4 KiB of value needs ≤ ~5.5 KiB of base64; the
            // small slack covers padding.
            constexpr int kMaxUserVarB64 = (kMaxUserVarBytes / 3 + 1) * 4 + 4;
            if (b64.size() > static_cast<size_t>(kMaxUserVarB64))
                b64.resize(kMaxUserVarB64);
            // Per-terminal rolling 60s write quota mirroring OSC 52 —
            // bounds drip-spam of the user-var surface. ANTS-1655.
            if (!m_quotas.userVar.takeMinute(QDateTime::currentMSecsSinceEpoch(),
                                             USERVAR_MAX_WRITES_PER_MIN))
                return;
            // Lenient decode, unlike OSC 52 and the image paths: the
            // cut above can split the text mid-group, and invalid
            // bytes are skipped rather than refusing the value.
            QByteArray decoded = QByteArray::fromBase64(
                QByteArray::fromRawData(b64.data(), static_cast<int>(b64.size())));
            // Cap decoded value at 4 KiB — this is a status payload, not
            // a transport. Anything larger is hostile or buggy.
            if (decoded.size() > kMaxUserVarBytes)
                decoded.truncate(kMaxUserVarBytes);
            m_userVarCallback(QString::fromUtf8(name.c_str(), static_cast<int>(name.size())),
                               QString::fromUtf8(decoded));
        }
    }
}

// OSC 9;4 — progress. `rest` is "<state>[;<percent>]", or empty for the
// bare "9;4" that removes progress.
void TerminalGrid::oscProgress(const std::string &rest) {
    size_t semi2 = rest.find(';');
    int stateNum = 0;
    int percent = 0;
    if (!rest.empty()) {
        try {
            stateNum = std::stoi(semi2 == std::string::npos ? rest : rest.substr(0, semi2));
            if (semi2 != std::string::npos) {
                percent = std::stoi(rest.substr(semi2 + 1));
            }
        } catch (...) {
            DBGLOG("OSC 9;4 progress parse failed: '%s'", rest.c_str());
            return;  // malformed — ignore
        }
    }
    if (stateNum < 0 || stateNum > 4) return;
    // OSC 7501 says more, and a program may send both.
    if (const auto status = m_programStatus.foremost();
        status && (status->state == ProgramStatus::State::Working || status->state == ProgramStatus::State::Blocked))
        return;
    percent = std::clamp(percent, 0, 100);
    m_progressState = static_cast<ProgressState>(stateNum);
    m_progressValue = (stateNum == 0 || stateNum == 3) ? 0 : percent;
    if (m_progressCallback) m_progressCallback(m_progressState, m_progressValue);
}

void TerminalGrid::oscProgramStatus(std::string_view pairs) {
    if (pairs == "?") sendQueryResponse(std::string(ProgramStatusBook::kAnswer));
    else if (m_programStatus.report(pairs, QDateTime::currentMSecsSinceEpoch())) noteProgramStatus();
}

void TerminalGrid::noteProgramStatus() {
    const std::optional<ProgramStatus> status = m_programStatus.foremost();
    const int percent = status ? std::max(status->percent, 0) : 0;
    const ProgressState progress = !status || status->percent < 0                 ? ProgressState::None
                                   : status->state == ProgramStatus::State::Blocked ? ProgressState::Warning
                                                                                    : ProgressState::Normal;
    const bool moved = progress != m_progressState || percent != m_progressValue;
    m_progressState = progress;
    m_progressValue = percent;
    if (moved && m_progressCallback) m_progressCallback(m_progressState, m_progressValue);
    if (m_programStatusCallback) m_programStatusCallback();
}

// OSC 9 — Desktop notification. `text` is what follows "9;".
//
// The VT parser caps OSC payloads at 10MB (kMaxStringBytes in vtparser.cpp) to cover
// inline-image escape sequences. Notifications are short by nature; a
// multi-MB body here is either a mistake or an attempt to spam the
// freedesktop notification daemon. Clamp aggressively before forwarding.
void TerminalGrid::oscNotify(const std::string &text) {
    // ConEmu's other subcommands, 1 to 12 then `;` or the end (9;9 is
    // its cwd report), are not messages. `9;42` still is.
    const size_t numEnd = text.find_first_not_of("0123456789");
    const size_t digits = numEnd == std::string::npos ? text.size() : numEnd;
    if (digits >= 1 && digits <= 2 &&
        (numEnd == std::string::npos || text[numEnd] == ';')) {
        const int sub = std::stoi(text.substr(0, digits));
        if (sub >= 1 && sub <= 12) return;
    }
    if (!takeNotifyQuota()) return;
    constexpr int kMaxNotifyBody = 1024;
    QString body = stripC1Controls(QString::fromUtf8(text.c_str()).left(kMaxNotifyBody));
    m_notifyCallback(QString(), body);
}

// OSC 777 — Desktop notification. `rest` is what follows "777;":
// notify;title;body.
void TerminalGrid::oscNotify777(std::string rest) {
    constexpr int kMaxNotifyTitle = 256;
    constexpr int kMaxNotifyBody = 1024;
    if (rest.compare(0, 7, "notify;") == 0) {
        if (!takeNotifyQuota()) return;
        rest = rest.substr(7);
        size_t semi2 = rest.find(';');
        if (semi2 != std::string::npos) {
            QString title = stripC1Controls(QString::fromUtf8(rest.c_str(), static_cast<int>(semi2)).left(kMaxNotifyTitle));
            QString body = stripC1Controls(QString::fromUtf8(rest.c_str() + semi2 + 1).left(kMaxNotifyBody));
            m_notifyCallback(title, body);
        } else {
            m_notifyCallback(QString(), stripC1Controls(QString::fromUtf8(rest.c_str()).left(kMaxNotifyBody)));
        }
    }
}

// ANTS-7239 — the names OSC 22 senders use: CSS cursor names (kitty, foot,
// ghostty) and the X11 cursor-font names xterm takes.
std::optional<Qt::CursorShape> TerminalGrid::pointerShapeFromName(std::string_view name) {
    struct Entry { std::string_view name; Qt::CursorShape shape; };
    static constexpr Entry kShapes[] = {
        {"default", Qt::ArrowCursor},        {"left_ptr", Qt::ArrowCursor},
        {"arrow", Qt::ArrowCursor},          {"text", Qt::IBeamCursor},
        {"xterm", Qt::IBeamCursor},          {"pointer", Qt::PointingHandCursor},
        {"hand", Qt::PointingHandCursor},    {"hand1", Qt::PointingHandCursor},
        {"hand2", Qt::PointingHandCursor},   {"crosshair", Qt::CrossCursor},
        {"cross", Qt::CrossCursor},          {"wait", Qt::WaitCursor},
        {"watch", Qt::WaitCursor},           {"progress", Qt::BusyCursor},
        {"help", Qt::WhatsThisCursor},       {"question_arrow", Qt::WhatsThisCursor},
        {"move", Qt::SizeAllCursor},         {"all-scroll", Qt::SizeAllCursor},
        {"fleur", Qt::SizeAllCursor},        {"not-allowed", Qt::ForbiddenCursor},
        {"no-drop", Qt::ForbiddenCursor},    {"grab", Qt::OpenHandCursor},
        {"grabbing", Qt::ClosedHandCursor},  {"ew-resize", Qt::SizeHorCursor},
        {"col-resize", Qt::SizeHorCursor},   {"e-resize", Qt::SizeHorCursor},
        {"w-resize", Qt::SizeHorCursor},     {"ns-resize", Qt::SizeVerCursor},
        {"row-resize", Qt::SizeVerCursor},   {"n-resize", Qt::SizeVerCursor},
        {"s-resize", Qt::SizeVerCursor},     {"nesw-resize", Qt::SizeBDiagCursor},
        {"ne-resize", Qt::SizeBDiagCursor},  {"sw-resize", Qt::SizeBDiagCursor},
        {"nwse-resize", Qt::SizeFDiagCursor}, {"nw-resize", Qt::SizeFDiagCursor},
        {"se-resize", Qt::SizeFDiagCursor},
    };
    for (const Entry &e : kShapes)
        if (e.name == name) return e.shape;
    return std::nullopt;
}

// ANTS-7239 — OSC 22 ; spec. A comma list takes its first known name, as
// kitty does; an empty spec restores the terminal's own pointer; a spec with
// no known name changes nothing. Kitty's push, pop and query forms (`>`,
// `<`, `?`) name nothing known, so they change nothing either.
void TerminalGrid::setPointerShapeFromOsc(std::string_view spec) {
    if (!spec.empty() && spec.front() == '=') spec.remove_prefix(1);
    // Names are short; a longer spec is not worth a scan on the GUI thread.
    constexpr size_t kMaxSpecBytes = 256;
    if (spec.size() > kMaxSpecBytes) return;
    if (spec.empty()) {
        m_pointerShape.reset();
        return;
    }
    while (!spec.empty()) {
        const size_t comma = spec.find(',');
        if (const auto shape = pointerShapeFromName(spec.substr(0, comma))) {
            m_pointerShape = shape;
            return;
        }
        if (comma == std::string_view::npos) return;
        spec.remove_prefix(comma + 1);
    }
}

// ANTS-5033 — spend one desktop notification from the shared OSC 9 / OSC 777
// budget. False once the minute's budget is gone; the caller drops it.
bool TerminalGrid::takeNotifyQuota() {
    return m_quotas.notify.takeMinute(QDateTime::currentMSecsSinceEpoch(), NOTIFY_MAX_PER_MIN);
}

// CSI Pm h and CSI Pm l without a "?". The other ANSI modes are ignored.
void TerminalGrid::setAnsiModes(const std::vector<int> &params, bool on) {
    for (const int mode : params) {
        if (mode == 4) m_insertMode = on;     // IRM
        if (mode == 20) m_newLineMode = on;   // LNM
    }
}

void TerminalGrid::handleSGR(const std::vector<int> &params, const std::vector<bool> &colonSep) {
    if (params.empty()) {
        m_currentAttrs = defaultPen();
        return;
    }

    // Helper: is params[i] a colon sub-parameter of the previous param?
    auto isSubParam = [&](size_t idx) -> bool {
        return idx < colonSep.size() && colonSep[idx];
    };

    for (size_t i = 0; i < params.size(); ++i) {
        int code = params[i];
        switch (code) {
        case 0:
            if (m_currentAttrs.underline)
                DBGLOG("SGR 0 (reset) -> underline OFF (was on) row=%d col=%d", m_cursorRow, m_cursorCol);
            m_currentAttrs = defaultPen();
            break;
        case 1: m_currentAttrs.bold = true; break;
        case 2: m_currentAttrs.dim = true; break;
        case 3: m_currentAttrs.italic = true; break;
        case 4:
            // SGR 4 — plain underline, or 4:x colon sub-param for underline style.
            // Only consume next param as sub-param if it was colon-separated.
            if (i + 1 < params.size() && isSubParam(i + 1) &&
                params[i + 1] >= 0 && params[i + 1] <= 5) {
                int style = params[++i];
                m_currentAttrs.underlineStyle = static_cast<UnderlineStyle>(style);
                m_currentAttrs.underline = (style != 0);
                DBGLOG("SGR 4:%d -> underline=%d style=%d row=%d col=%d",
                       style, m_currentAttrs.underline, style, m_cursorRow, m_cursorCol);
            } else {
                m_currentAttrs.underline = true;
                m_currentAttrs.underlineStyle = UnderlineStyle::Single;
                DBGLOG("SGR 4 (plain) -> underline=1 row=%d col=%d", m_cursorRow, m_cursorCol);
            }
            break;
        case 7: m_currentAttrs.inverse = true; break;
        case 8:  // SGR 8 — conceal. Not stored as a cell attr (would need a
                 // render-side hide); acknowledged here so it doesn't fall
                 // through to `default:` silently. Rare in practice (mutt is
                 // the main consumer).
            break;
        case 9: m_currentAttrs.strikethrough = true; break;
        case 21:
            // SGR 21 — double underline (also used as bold off)
            m_currentAttrs.underline = true;
            m_currentAttrs.underlineStyle = UnderlineStyle::Double;
            break;
        case 22: m_currentAttrs.bold = false; m_currentAttrs.dim = false; break;
        case 23: m_currentAttrs.italic = false; break;
        case 24:
            DBGLOG("SGR 24 -> underline OFF row=%d col=%d", m_cursorRow, m_cursorCol);
            m_currentAttrs.underline = false;
            m_currentAttrs.underlineStyle = UnderlineStyle::None;
            break;
        case 27: m_currentAttrs.inverse = false; break;
        case 28:  // SGR 28 — reveal (no-conceal). Mirror of case 8; no state.
            break;
        case 29: m_currentAttrs.strikethrough = false; break;

        // SGR 53 / 55 — overline / no-overline. Rarely requested but standard
        // per ECMA-48. Acknowledged as no-ops (we don't store an overline
        // attr) so Claude Code / other TUI apps using them don't get their
        // codes reinterpreted by `default:` fall-through. If future demand
        // surfaces we'll add an UnderlineStyle::Overline or separate flag.
        case 53: case 55: break;

        // Underline color: CSI 58;2;r;g;b m or CSI 58;5;idx m
        //
        // Indie-review-2026-05-14 lane-1 H4: route the 2-introducer
        // branch through parseRGBColor so the ITU/ECMA-48 colon form
        // (CSI 58:2::r:g:b m — empty-colorspace slot) parses
        // correctly. Pre-fix, the 58 branch read params[i+2..i+4]
        // directly with no colonSep awareness, so an emitter using
        // the colon form got r=0, g=R, b=G (missing B and producing a
        // wrong color). Neovim and Kitty docs canonicalise this form
        // for underline color same as fg/bg.
        case 58:
            if (i + 1 < params.size()) {
                if (params[i + 1] == 2) {
                    m_currentAttrs.underlineColor =
                        parseRGBColor(params, colonSep, i, m_currentAttrs.underlineColor);
                } else if (params[i + 1] == 5 && i + 2 < params.size()) {
                    int idx = params[i + 2];
                    if (idx >= 0 && idx < 256)
                        m_currentAttrs.underlineColor = paletteColour(idx);
                    i += 2;
                } else {
                    // ANTS-5136 — an unrecognised selector, or a `5` with no
                    // index, cannot be read. Abandon the rest of the sequence
                    // so no operand runs as an attribute code.
                    i = params.size();
                }
            }
            break;
        case 59:
            m_currentAttrs.underlineColor = QColor(); // reset to invalid (use fg)
            break;

        case 30: case 31: case 32: case 33:
        case 34: case 35: case 36: case 37:
            m_currentAttrs.fg = paletteColour(code - 30);
            break;
        case 38:
            if (i + 1 < params.size()) {
                CellColor &fg = m_currentAttrs.fg;
                if (params[i + 1] == 5) fg = parse256Color(params, i, fg);
                else if (params[i + 1] == 2) fg = parseRGBColor(params, colonSep, i, fg);
                // ANTS-5136 — an unrecognised selector cannot be read; abandon
                // the rest so it does not run as an attribute code.
                else i = params.size();
            }
            break;
        case 39: m_currentAttrs.fg = m_defaultFg; break;

        case 40: case 41: case 42: case 43:
        case 44: case 45: case 46: case 47:
            m_currentAttrs.bg = paletteColour(code - 40);
            break;
        case 48:
            if (i + 1 < params.size()) {
                CellColor &bg = m_currentAttrs.bg;
                if (params[i + 1] == 5) bg = parse256Color(params, i, bg);
                else if (params[i + 1] == 2) bg = parseRGBColor(params, colonSep, i, bg);
                // ANTS-5136 — as case 38.
                else i = params.size();
            }
            break;
        case 49: m_currentAttrs.bg = m_defaultBg; break;

        case 90: case 91: case 92: case 93:
        case 94: case 95: case 96: case 97:
            m_currentAttrs.fg = paletteColour(code - 90 + 8);
            break;

        case 100: case 101: case 102: case 103:
        case 104: case 105: case 106: case 107:
            m_currentAttrs.bg = paletteColour(code - 100 + 8);
            break;
        default: break;  // unhandled: ignored, as xterm does
        }
    }
}

CellColor TerminalGrid::parse256Color(const std::vector<int> &params, size_t &i,
                                      CellColor current) {
    if (i + 2 < params.size()) {
        int idx = params[i + 2];
        i += 2;
        return idx >= 0 && idx < 256 ? paletteColour(idx) : current;
    }
    // ANTS-5130 — the index operand is missing, so the colour cannot be
    // read. Consume the rest of the sequence rather than returning with `i`
    // still on the introducer: the caller's loop would otherwise step onto
    // the `5` that selected this form and execute it as an attribute code.
    i = params.size();
    return current;
}

CellColor TerminalGrid::parseRGBColor(const std::vector<int> &params,
                                      const std::vector<bool> &colonSep,
                                      size_t &i, CellColor current) {
    // Three forms accepted:
    //
    //   1. Legacy semicolon: `38;2;r;g;b`
    //      → params[i..i+4] = [38, 2, r, g, b], no colonSep on slots.
    //   2. Colon, no colorspace: `38:2:r:g:b`
    //      → params[i..i+4] = [38, 2, r, g, b], colonSep true for i+1..i+4.
    //   3. ITU/ECMA-48 with empty colorspace: `38:2::r:g:b`
    //      → params[i..i+5] = [38, 2, 0, r, g, b], colonSep true for
    //        i+1..i+5. The vtparser produces a zero-valued param for the
    //        empty colorspace slot.
    //
    // Detect form 3 by checking whether the colon group after `2`
    // extends to 4 sub-parameters (colorspace + R + G + B) instead of
    // 3 (R + G + B). Without this branch, form 3 mis-reads the
    // colorspace as red and shifts G/B off the end (or to whatever
    // garbage follows in the SGR stream).
    auto colonAt = [&](size_t k) {
        return k < colonSep.size() && colonSep[k];
    };
    const bool ituForm = (i + 5 < params.size())
        && colonAt(i + 1) && colonAt(i + 2)
        && colonAt(i + 3) && colonAt(i + 4) && colonAt(i + 5);
    if (ituForm) {
        const int r = std::clamp(params[i + 3], 0, 255);
        const int g = std::clamp(params[i + 4], 0, 255);
        const int b = std::clamp(params[i + 5], 0, 255);
        i += 5;
        return QColor(r, g, b);
    }
    if (i + 4 < params.size()) {
        const int r = std::clamp(params[i + 2], 0, 255);
        const int g = std::clamp(params[i + 3], 0, 255);
        const int b = std::clamp(params[i + 4], 0, 255);
        i += 4;
        return QColor(r, g, b);
    }
    // ANTS-5130 — the triple is short, so the colour cannot be read.
    // Consume the rest of the sequence rather than returning with `i` still
    // on the introducer: the caller's loop would otherwise step onto the `2`
    // that selected this form and execute it as SGR 2 (dim), leaving every
    // later cell dim until the next SGR 0 or 22.
    i = params.size();
    return current;
}

void TerminalGrid::eraseInDisplay(int mode) {
    // Full-clear detection — a mode-0 erase from (0,0) or a mode-1 erase
    // from the bottom-right corner produces the same post-state as mode 2
    // (every visible cell cleared). Some TUIs emit `CSI H; CSI 0J` instead
    // of the canonical `CSI 2J; CSI H` and hit the same scrollback-doubling
    // pattern on redraw. The 0.6.22 suppression window is armed for all
    // three equivalent-effect shapes.
    const bool fullClearLikeMode2 =
        mode == 2 ||
        (mode == 0 && m_cursorRow == 0 && m_cursorCol == 0) ||
        (mode == 1 && m_cursorRow == m_rows - 1 && m_cursorCol == m_cols - 1);

    // 0.6.26 — detect Ink's overflow-repaint: CSI 2J CSI 3J CSI H
    // (clearTerminal in ansi-escapes). The CSI 3J in that sequence is NOT
    // the user asking to wipe scrollback — it's Ink forcing a viewport
    // reset before it replays its fullStaticOutput + dynamic frame (Ink's
    // own build/ink.js, not a file of this project). When we see mode 3
    // within a few ms of mode 2 on main screen, preserve the scrollback (conversation history is
    // what the user cares about) and extend the suppression window so the
    // replay's scrollUps don't duplicate into scrollback.
    //
    // 0.6.27 disambiguator — the user's `clear` command on
    // xterm-256color (via ncurses with E3 capability) emits the SAME
    // 2J/3J pair, just in the opposite order relative to the cursor-home
    // operation: `clear` is `\E[H\E[2J\E[3J` whereas Ink is
    // `\E[2J\E[3J\E[H`. When 3J arrives after 2J, the cursor position
    // distinguishes them: for `clear`, the H ran first so cursor sits at
    // (0,0); for Ink the H hasn't run yet so cursor is still wherever it
    // was before the overflow (typically at the bottom of the screen,
    // because that's where output was landing when the overflow
    // triggered). Treating cursor-at-origin as "user-initiated clear"
    // wipes scrollback on `clear` while still preserving it for Ink's
    // overflow repaint.
    const bool cursorAtOrigin = (m_cursorRow == 0 && m_cursorCol == 0);
    const bool isInkOverflowRepaint =
        mode == 3 &&
        m_recentMode2Timer.isValid() &&
        m_recentMode2Timer.elapsed() < kMode2FollowupWindowMs &&
        !m_altScreenActive &&
        !cursorAtOrigin;

    switch (mode) {
    case 0:
        eraseInLine(0);
        for (int r = m_cursorRow + 1; r < m_rows; ++r) clearRow(r);
        dropErasedPromptRegions(m_cursorRow + (m_cursorCol > 0 ? 1 : 0), m_rows - 1);
        break;
    case 1:
        for (int r = 0; r < m_cursorRow; ++r) clearRow(r);
        eraseInLine(1);
        dropErasedPromptRegions(0, m_cursorRow - 1);
        break;
    case 2:
        for (int r = 0; r < m_rows; ++r) clearRow(r);
        dropErasedPromptRegions(0, m_rows - 1);
        break;
    case 3:
        // Mode 3 clears scrollback *unless* it's the Ink-repaint pattern.
        // Standalone `\e[3J` (no recent 2J, or on alt screen) is the
        // explicit user-asked clear-scrollback semantics. The screen is
        // kept, as in xterm (ANTS-8067).
        if (!isInkOverflowRepaint) clearScrollback();
        break;
    default: break;  // unhandled: ignored, as xterm does
    }
    // ANTS-8043 — erasing the text under an image erases the image.
    dropImages([&](const QRect &c) {
        if (c.bottom() < 0) return false;   // in the scrollback
        if (mode == 0)
            return c.top() > m_cursorRow || (c.top() == m_cursorRow && c.left() >= m_cursorCol);
        if (mode == 1) return c.bottom() < m_cursorRow;
        return mode == 2;
    });

    // Record the mode-2 time so a follow-up mode-3 in the same byte-burst
    // can be classified as Ink-repaint instead of user-clear.
    if (mode == 2) {
        m_recentMode2Timer.start();
    }

    // 0.6.22 (extended 0.6.24, 0.6.26) — open the scrollback-push
    // suppression window on any main-screen full-clear. The window is
    // armed for mode 2 canonically; mode 0 from (0,0); mode 1 from
    // bottom-right; AND mode 3 when it's part of Ink's overflow repaint
    // (because that sequence is followed by a fullStaticOutput replay
    // whose overflow lines would otherwise duplicate into scrollback).
    // Standalone mode 3 (user-initiated clear) still gets no window —
    // the user explicitly asked for scrollback to be wiped and anything
    // that follows is normal shell output they want to keep. It also closes
    // the window its own 2J opened: `clear` sends H, 2J, 3J (ANTS-8048).
    if (mode == 3 && !isInkOverflowRepaint) m_csiClearRedrawActive = false;
    const bool armWindow =
        (fullClearLikeMode2 && mode != 3 && !m_altScreenActive) ||
        isInkOverflowRepaint;
    if (armWindow) {
        m_csiClearRedrawActive = true;
        m_csiClearRedrawTimer.start();
    }
}

void TerminalGrid::clearScrollback() {
    // Every scrollback line leaves, so every prompt region moves up by that
    // many and those that pointed into it are dropped — the same bookkeeping
    // an eviction does (ANTS-5029).
    m_promptRegionShift += static_cast<qint64>(m_scrollback.size());
    m_scrollback.clear();
    m_scrollbackBytes = 0;  // ANTS-4534
    // ANTS-1799 — clear the hyperlink side-table too, or stale OSC 8 spans
    // re-attach to unrelated post-clear rows.
    m_scrollbackHyperlinks.clear();
    m_scrollbackHlBase = 0;
    dropImages([](const QRect &cells) { return cells.bottom() < 0; });
}

void TerminalGrid::eraseInLine(int mode) {
    switch (mode) {
    case 0: clearRow(m_cursorRow, m_cursorCol, m_cols); break;
    case 1: clearRow(m_cursorRow, 0, m_cursorCol + 1); break;
    case 2: clearRow(m_cursorRow); break;
    default: break;  // unhandled: ignored, as xterm does
    }
}

void TerminalGrid::insertLines(int count) {
    int bottom = m_scrollBottom;
    if (m_cursorRow < m_scrollTop || m_cursorRow > bottom) return;
    markAllScreenDirty();
    count = std::min(count, bottom - m_cursorRow + 1);
    if (count <= 0) return;
    moveOpenHyperlinkStart(m_cursorRow, bottom, count);  // ANTS-5218
    // One rotate of [cursorRow, bottom] instead of an erase + insert per
    // line, which shifted the region `count` times. The bottom `count`
    // rows are discarded; they rotate to the cursor row and are re-blanked.
    for (int i = 0; i < count; ++i)
        returnCellsRow(std::move(m_screenLines[bottom - count + 1 + i].cells));
    std::rotate(m_screenLines.begin() + m_cursorRow,
                m_screenLines.begin() + bottom + 1 - count,
                m_screenLines.begin() + bottom + 1);
    for (int i = 0; i < count; ++i) {
        TermLine tl;
        tl.cells = takeBlankedCellsRow();
        m_screenLines[m_cursorRow + i] = std::move(tl);
    }
    scrollImages(m_cursorRow, bottom, count);
}

void TerminalGrid::deleteLines(int count) {
    int bottom = m_scrollBottom;
    if (m_cursorRow < m_scrollTop || m_cursorRow > bottom) return;
    markAllScreenDirty();
    count = std::min(count, bottom - m_cursorRow + 1);
    if (count <= 0) return;
    // ANTS-5218 — a start on a deleted row moves above the cursor row and is
    // clamped to it, where the link's surviving text now begins.
    moveOpenHyperlinkStart(m_cursorRow, bottom, -count);
    // One rotate of [cursorRow, bottom], as insertLines: the `count` rows
    // at the cursor are discarded, rotate to the bottom and are re-blanked.
    for (int i = 0; i < count; ++i)
        returnCellsRow(std::move(m_screenLines[m_cursorRow + i].cells));
    std::rotate(m_screenLines.begin() + m_cursorRow,
                m_screenLines.begin() + m_cursorRow + count,
                m_screenLines.begin() + bottom + 1);
    for (int i = 0; i < count; ++i) {
        TermLine tl;
        tl.cells = takeBlankedCellsRow();
        m_screenLines[bottom - count + 1 + i] = std::move(tl);
    }
    scrollImages(m_cursorRow, bottom, -count);
}

void TerminalGrid::deleteChars(int count) {
    markScreenDirty(m_cursorRow);
    auto &row = screenRow(m_cursorRow);
    count = std::min(count, m_cols - m_cursorCol);
    // A wide pair cut by either edge of the deleted run loses its other half;
    // links on the deleted cells go, links to their right move left with
    // their text.
    breakWidePairsAround(m_cursorRow, m_cursorCol, m_cursorCol + count);
    dropHyperlinkSpans(m_cursorRow, m_cursorCol, m_cursorCol + count);
    m_screenLines[m_cursorRow].hyperlinks.shiftFrom(m_cursorCol + count, -count, m_cols);
    row.erase(row.begin() + m_cursorCol, row.begin() + m_cursorCol + count);
    row.resize(m_cols, erasedCell());
    // Shift combining chars in place via node-handle extract/insert —
    // avoids rebuilding the map (and re-hashing surviving entries) when
    // combining is populated (emoji / IM input rows). Empty map → no-op.
    auto &comb = m_screenLines[m_cursorRow].combining;
    if (!comb.empty()) {
        std::vector<int> toErase;
        std::vector<int> toShift;
        for (auto &kv : comb) {
            if (kv.first >= m_cursorCol && kv.first < m_cursorCol + count)
                toErase.push_back(kv.first);
            else if (kv.first >= m_cursorCol + count)
                toShift.push_back(kv.first);
        }
        for (int k : toErase) comb.erase(k);
        // Ascending order: new keys (old - count) don't collide with
        // yet-to-be-processed old keys since shift is strictly leftward.
        std::sort(toShift.begin(), toShift.end());
        for (int oldKey : toShift) {
            auto nh = comb.ensure().extract(oldKey);
            if (!nh.empty()) {
                nh.key() = oldKey - count;
                comb.ensure().insert(std::move(nh));
            }
        }
    }
}

// DECALN: the whole screen becomes 'E' in plain colours, the scroll region
// covers it all, and the cursor goes home. vttest draws its frames over it.
void TerminalGrid::screenAlignmentPattern() {
    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
    m_wrapNext = false;
    setCursorPos(0, 0);
    dropErasedPromptRegions(0, m_rows - 1);
    for (int r = 0; r < m_rows; ++r) {
        clearRow(r);
        for (Cell &c : screenRow(r)) {
            c.codepoint = 'E';
            c.attrs = defaultPen();
        }
    }
}

void TerminalGrid::insertBlanks(int count) {
    markScreenDirty(m_cursorRow);
    auto &row = screenRow(m_cursorRow);
    count = std::min(count, m_cols - m_cursorCol);
    const Cell blank = erasedCell();
    // Blanks inserted inside a wide pair split it: both halves go. Links to
    // the right move with their text; one the insert splits goes.
    breakWidePairsAround(m_cursorRow, m_cursorCol, m_cursorCol);
    m_screenLines[m_cursorRow].hyperlinks.shiftFrom(m_cursorCol, count, m_cols);
    row.insert(row.begin() + m_cursorCol, count, blank);
    row.resize(m_cols);
    // Shift combining chars — see deleteChars() for rationale.
    auto &comb = m_screenLines[m_cursorRow].combining;
    if (!comb.empty()) {
        std::vector<int> toErase;
        std::vector<int> toShift;
        for (auto &kv : comb) {
            if (kv.first >= m_cursorCol && kv.first + count >= m_cols)
                toErase.push_back(kv.first);
            else if (kv.first >= m_cursorCol)
                toShift.push_back(kv.first);
        }
        for (int k : toErase) comb.erase(k);
        // Descending order: new keys (old + count) don't collide with
        // yet-to-be-processed old keys since shift is strictly rightward.
        std::sort(toShift.begin(), toShift.end(), std::greater<int>());
        for (int oldKey : toShift) {
            auto nh = comb.ensure().extract(oldKey);
            if (!nh.empty()) {
                nh.key() = oldKey + count;
                comb.ensure().insert(std::move(nh));
            }
        }
    }
    // A wide lead pushed into the last column has lost its continuation.
    if (row[m_cols - 1].isWideChar) {
        row[m_cols - 1].codepoint = ' ';
        row[m_cols - 1].isWideChar = false;
        comb.erase(m_cols - 1);
    }
}

void TerminalGrid::scrollUp(int count) {
    markAllScreenDirty();
    const int regionSize = m_scrollBottom - m_scrollTop + 1;
    if (count <= 0 || regionSize <= 0) return;
    // INV-8 of scroll_region_rotate/spec.md: count > regionSize clamps
    // to regionSize (the whole region goes blank; no extra rows leak
    // into scrollback).
    count = std::min(count, regionSize);

    // ANTS-5076 — left in place, a link that wraps off the bottom row closes
    // with its start on the cursor row and an end column before its start
    // column, and pushHyperlinkSpansForActive drops it.
    moveOpenHyperlinkStart(m_scrollTop, m_scrollBottom, -count);

    // 0.6.22 — sliding-window check for the CSI 2J redraw suppression.
    // The whole batch of `count` shifts happens in microseconds within
    // a single CSI S call, so the window-extend / window-close decision
    // is made once for the batch, not per-iteration. Same observable
    // behavior as the prior loop because elapsed() doesn't grow
    // appreciably across the batch.
    bool inCsiClearWindow = false;
    if (m_csiClearRedrawActive) {
        if (m_csiClearRedrawTimer.isValid() &&
            m_csiClearRedrawTimer.elapsed() < m_csiClearRedrawWindowMs) {
            inCsiClearWindow = true;
            m_csiClearRedrawTimer.restart();
        } else {
            m_csiClearRedrawActive = false;
        }
    }

    // Preserve the top screen line in scrollback when:
    //   - we're on the real (main) screen, not the alt screen,
    //   - the scroll region starts at row 0 (DECSTBM), AND
    //   - we're not inside the post-full-clear suppression window
    //     *with the user at the bottom*. See the long rationale block
    //     in 0.6.25's commit + scrollback_redraw spec — preserved here
    //     verbatim from the per-iteration loop.
    const bool suppressForDoublingGuard =
        inCsiClearWindow && !m_doublingGuardSuspended;
    const bool keepInScrollback =
        (m_scrollTop == 0) && !m_altScreenActive && !suppressForDoublingGuard;

    // Push (or salvage) the top `count` rows. Order preserved — the
    // push loop walks scrollTop..scrollTop+count-1 left-to-right, same
    // as the prior per-iteration shape (which kept consuming row
    // [scrollTop] after each erase, naturally walking the same range).
    for (int i = 0; i < count; ++i) {
        const int srcRow = m_scrollTop + i;
        if (keepInScrollback) {
            pushToScrollback(std::move(m_screenLines[srcRow]));
        } else {
            returnCellsRow(std::move(m_screenLines[srcRow].cells));
        }
    }
    // Cap scrollback once after the batch, not once per pushed row.
    trimScrollbackToCap();

    // O(regionSize) rotate: shifts rows [top+count..bottom] up to
    // [top..bottom-count]; the moved-from TermLines (cells already
    // emptied above) end up at [bottom-count+1..bottom] and get
    // overwritten with fresh blanks below.
    std::rotate(m_screenLines.begin() + m_scrollTop,
                m_screenLines.begin() + m_scrollTop + count,
                m_screenLines.begin() + m_scrollBottom + 1);

    // Re-blank the now-bottom `count` rows. Default-construct fresh
    // TermLine to reset softWrapped / dirty / combining / hyperlinks (the
    // moved-from TermLine carries those fields from its previous role
    // as one of the top rows); refill cells from the pool.
    for (int i = 0; i < count; ++i) {
        const int dstRow = m_scrollBottom - count + 1 + i;
        TermLine tl;
        tl.cells = takeBlankedCellsRow();
        m_screenLines[dstRow] = std::move(tl);
    }
    scrollImages(m_scrollTop, m_scrollBottom, -count, keepInScrollback);
}

void TerminalGrid::scrollDown(int count) {
    markAllScreenDirty();
    const int regionSize = m_scrollBottom - m_scrollTop + 1;
    if (count <= 0 || regionSize <= 0) return;
    count = std::min(count, regionSize);

    moveOpenHyperlinkStart(m_scrollTop, m_scrollBottom, count);  // ANTS-5218

    // Salvage the bottom `count` rows' cells into the pool so they can
    // feed the new top rows. Walk top-to-bottom of the doomed range
    // for cache-friendly access.
    for (int i = 0; i < count; ++i) {
        const int srcRow = m_scrollBottom - count + 1 + i;
        returnCellsRow(std::move(m_screenLines[srcRow].cells));
    }

    // Rotate the region down by `count`: with the new-first iterator
    // pointing at (bottom + 1 - count), elements shift right by
    // `count`. The moved-from TermLines land at [top..top+count-1] and
    // get overwritten with fresh blanks below.
    std::rotate(m_screenLines.begin() + m_scrollTop,
                m_screenLines.begin() + m_scrollBottom + 1 - count,
                m_screenLines.begin() + m_scrollBottom + 1);

    for (int i = 0; i < count; ++i) {
        const int dstRow = m_scrollTop + i;
        TermLine tl;
        tl.cells = takeBlankedCellsRow();
        m_screenLines[dstRow] = std::move(tl);
    }
    scrollImages(m_scrollTop, m_scrollBottom, count);
}

void TerminalGrid::setCursorPos(int row, int col) {
    m_cursorRow = std::clamp(row, 0, m_rows - 1);
    m_cursorCol = std::clamp(col, 0, m_cols - 1);
}

// CUU, CUD, CUF, CUB and their line variants. Moving up or down stops at the
// scroll region's edge, unless the cursor started beyond it.
void TerminalGrid::moveCursor(int dRow, int dCol) {
    int row = m_cursorRow + dRow;
    if (dRow < 0 && m_cursorRow >= m_scrollTop) row = std::max(row, m_scrollTop);
    if (dRow > 0 && m_cursorRow <= m_scrollBottom) row = std::min(row, m_scrollBottom);
    setCursorPos(row, m_cursorCol + dCol);
}

// DECCOLM asks for 132 columns or 80. The tab keeps its width, but the screen
// is cleared as the program expects. Like xterm, only once the program has sent
// CSI ? 40 h: `tput init` sends CSI ? 3 l, and must not clear the screen.
void TerminalGrid::columnModeChanged() {
    if (!m_allowColumnMode) return;
    setScrollRegion(0, m_rows - 1);
    eraseInDisplay(2);
    m_wrapNext = false;
}

void TerminalGrid::setScrollRegion(int top, int bottom) {
    top = std::clamp(top, 0, m_rows - 1);
    bottom = std::clamp(bottom, 0, m_rows - 1);
    if (top < bottom) {
        m_scrollTop = top;
        m_scrollBottom = bottom;
    }
    // DECSTBM moves the cursor to home. When DECOM is active, "home" is
    // (scrollTop, 0) — the top-left of the scroll region — not absolute
    // origin. Matches xterm.
    setCursorPos(m_originMode ? m_scrollTop : 0, 0);
}

void TerminalGrid::resetScrollRegion() {
    // ANTS-1187 user escape hatch — reset DECSTBM to full screen on
    // both main + alt scroll-region pairs without disturbing grid
    // contents, attributes, modes, or scrollback. Same observable
    // effect as the running shell sending CSI r, but the user can
    // trigger it from the menu without poking the running process.
    m_scrollTop = 0;
    m_scrollBottom = m_rows - 1;
    m_savedMainScrollTop = 0;
    m_savedMainScrollBottom = m_rows - 1;
}

// OSC 8 — `params ; uri`: an empty uri closes the active link, any other
// opens one.
void TerminalGrid::handleOsc8(const std::string &rest) {
    const size_t semi = rest.find(';');
    if (semi == std::string::npos) return;
    const std::string params = rest.substr(0, semi);
    const std::string uri = rest.substr(semi + 1);

    if (uri.empty()) {
        // Close — emit spans via the helper the close and reopen paths
        // share (ANTS-1202).
        pushHyperlinkSpansForActive();
        dropActiveHyperlink();
        return;
    }
    // An oversized URI or a disallowed scheme drops the link; the text
    // after it still prints, un-linked. The size cap stops hostile output
    // wedging tens of GB of URI bytes into per-row spans and scrollback.
    if (uri.size() > MAX_OSC8_URI_BYTES || !isAllowedHyperlinkScheme(uri)) {
        dropActiveHyperlink();
        return;
    }

    // Open. Close the previous link first via the shared helper
    // (ANTS-1202 — this path once used a single-row emission and lost
    // the middle rows of a wrapped link).
    pushHyperlinkSpansForActive();
    m_hyperlinkActive = true;
    m_hyperlinkUri = uri;
    m_hyperlinkStartCol = m_cursorCol;
    m_hyperlinkStartRow = m_cursorRow;
    // ANTS-1202 — params are `:`-separated `key=value` pairs; take the
    // id only from a token that starts with `id=`, so an `id=` embedded
    // in another value (params="x=id=trick") is not read as the id.
    m_hyperlinkId.clear();
    size_t tokenStart = 0;
    while (tokenStart < params.size()) {
        size_t tokenEnd = params.find(':', tokenStart);
        if (tokenEnd == std::string::npos) tokenEnd = params.size();
        const std::string token = params.substr(tokenStart, tokenEnd - tokenStart);
        if (token.size() > 3 && token.compare(0, 3, "id=") == 0) {
            // The id is copied into every row's span, so it is capped like
            // the URI. 256 bytes covers every legitimate use.
            constexpr size_t kMaxOsc8IdBytes = 256;
            std::string id = token.substr(3);
            if (id.size() <= kMaxOsc8IdBytes)
                m_hyperlinkId = std::move(id);
            break;
        }
        tokenStart = tokenEnd + 1;
    }
}

void TerminalGrid::dropActiveHyperlink() {
    m_hyperlinkActive = false;
    m_hyperlinkUri.clear();
    m_hyperlinkId.clear();
    m_hyperlinkStartRow = 0;
    m_hyperlinkStartCol = 0;
}

// A start that moves above `top` had its text scrolled or deleted away; the
// link's remaining text begins at `top`, column 0. A start that moves below
// `bottom` had its text discarded; the link restarts at the cursor, so only
// text printed from now on is linked.
void TerminalGrid::moveOpenHyperlinkStart(int top, int bottom, int delta) {
    if (!m_hyperlinkActive || m_hyperlinkStartRow < top || m_hyperlinkStartRow > bottom)
        return;
    m_hyperlinkStartRow += delta;
    if (m_hyperlinkStartRow < top) {
        m_hyperlinkStartRow = top;
        m_hyperlinkStartCol = 0;
    } else if (m_hyperlinkStartRow > bottom) {
        m_hyperlinkStartRow = m_cursorRow;
        m_hyperlinkStartCol = m_cursorCol;
    }
}

void TerminalGrid::pushHyperlinkSpansForActive() {
    // 0.7.55 + ANTS-1202 — single shared multi-row span emitter for
    // OSC 8 close AND reopen-without-close paths. Pre-1202 only the
    // close path had this; reopen used legacy single-row emission so
    // a wrapped hyperlink followed by a new OSC 8 open without
    // intervening close lost intermediate rows.
    //
    // Defense-in-depth: scheme allowlist re-checked here. The open
    // path validates and rejects bad schemes, so m_hyperlinkUri
    // SHOULD never carry an unvalidated scheme — but session
    // restore / future paths that mutate m_hyperlinkUri without
    // validation would leak otherwise.
    if (!m_hyperlinkActive || !isAllowedHyperlinkScheme(m_hyperlinkUri))
        return;
    const int startRow = m_hyperlinkStartRow;
    const int endRow = m_cursorRow;
    const int cols = m_cols;
    // With a wrap pending the cursor still stands on the last character.
    const int endCol = m_wrapNext ? m_cursorCol : std::max(m_cursorCol - 1, 0);
    if (startRow >= endRow) {
        // startRow == endRow: single-row span.
        // startRow >  endRow: the cursor moved up while the link was open
        //   (cursor up, cursor position, reverse index). A resize cannot
        //   reach here: it drops the open link. The forward-wrap math
        //   doesn't apply; preserve the pre-0.7.55 single-row-at-startRow
        //   shape so the hyperlink_resize_clamp invariants stay green.
        HyperlinkSpan s;
        s.startCol = m_hyperlinkStartCol;
        s.endCol = endCol;
        s.uri = m_hyperlinkUri;
        s.id = m_hyperlinkId;
        // ANTS-5076 — a link closed with no text covers no column; storing
        // it let repeated empty links grow the row's span list unbounded.
        if (startRow >= 0 && startRow < m_rows && s.endCol >= s.startCol) {
            // ANTS-6491 — a link closed after a cursor move printed nothing
            // that would drop the old spans, so the new one replaces them.
            dropHyperlinkSpans(startRow, s.startCol, s.endCol + 1);
            m_screenLines[startRow].hyperlinks.push_back(std::move(s));
        }
    } else {
        // Forward wrap (startRow < endRow) — emit per-row spans so
        // each wrapped row is independently clickable.
        auto pushSpan = [&](int row, int sCol, int eCol) {
            if (row < 0 || row >= m_rows) return;
            if (eCol < sCol) return;
            dropHyperlinkSpans(row, sCol, eCol + 1);  // ANTS-6491, as above
            HyperlinkSpan s;
            s.startCol = sCol;
            s.endCol = eCol;
            s.uri = m_hyperlinkUri;
            s.id = m_hyperlinkId;
            m_screenLines[row].hyperlinks.push_back(std::move(s));
        };
        pushSpan(startRow, m_hyperlinkStartCol, cols - 1);
        for (int r = startRow + 1; r < endRow; ++r)
            pushSpan(r, 0, cols - 1);
        pushSpan(endRow, 0, endCol);
    }
}

void TerminalGrid::saveCursor() {
    m_savedCursor = {m_cursorRow, m_cursorCol, m_currentAttrs, m_originMode,
                     m_autoWrap, m_wrapNext, m_charsets};
}

void TerminalGrid::restoreCursor() {
    m_cursorRow = std::clamp(m_savedCursor.row, 0, m_rows - 1);
    m_cursorCol = std::clamp(m_savedCursor.col, 0, m_cols - 1);
    m_currentAttrs = m_savedCursor.attrs;
    m_originMode = m_savedCursor.originMode;
    m_autoWrap = m_savedCursor.autoWrap;
    m_wrapNext = m_savedCursor.wrapNext && m_cursorCol == m_cols - 1;
    m_charsets = m_savedCursor.charsets;
}

void TerminalGrid::newLine() {
    // 0.6.13 — fire the line-completion callback BEFORE any cursor/scroll
    // motion so the callback sees (and can mutate) the row the cursor was
    // leaving. If we're at scrollBottom and about to scroll, the mutation
    // still lands on the right cells — scrollUp moves the row into
    // scrollback via std::move, preserving the just-applied attrs. Used
    // by the trigger-system grid-mutation actions (highlight_line,
    // highlight_text, make_hyperlink).
    if (m_lineCompletionCallback && m_cursorRow >= 0 && m_cursorRow < m_rows) {
        m_lineCompletionCallback(m_cursorRow);
    }
    if (m_cursorRow == m_scrollBottom) {
        scrollUp(1);
    } else if (m_cursorRow < m_rows - 1) {
        ++m_cursorRow;
    }
}

// 0.6.13 — grid mutation helpers for trigger-system HighlightLine /
// HighlightText / MakeHyperlink action types. Operate on screen rows (not
// scrollback) because these fire from the line-completion callback while
// the row is still active. Both clamp inputs so the caller can pass
// untrusted column ranges (e.g. from regex matches on text that may be
// wider than the grid after line wrap).
void TerminalGrid::applyRowAttrs(int row, int startCol, int endCol,
                                 const QColor &fg, const QColor &bg) {
    ++m_contentRevision;  // ANTS-5030
    if (row < 0 || row >= m_rows) return;
    auto &line = m_screenLines[row];
    int maxCol = static_cast<int>(line.cells.size());
    int start = std::max(0, startCol);
    int end   = std::min(maxCol - 1, endCol);
    if (end < start) return;
    for (int c = start; c <= end; ++c) {
        if (fg.isValid()) line.cells[c].attrs.fg = fg;
        if (bg.isValid()) line.cells[c].attrs.bg = bg;
    }
    line.dirty = true;
}

void TerminalGrid::addRowHyperlink(int row, int startCol, int endCol,
                                   const QString &uri) {
    if (row < 0 || row >= m_rows) return;
    if (uri.isEmpty()) return;
    // ANTS-1169: cap trigger-expanded URI length. The make_hyperlink
    // template expands attacker-controllable $1..$9 backrefs from
    // PTY output, so a single matching line carrying multi-megabyte
    // captured groups would otherwise allocate a multi-GB span URI
    // before the scheme check below ever ran.
    constexpr int kMaxHyperlinkUriLen = 4096;
    if (uri.size() > kMaxHyperlinkUriLen) return;

    // 0.6.14 security — enforce the same URI scheme allowlist OSC 8 uses.
    // make_hyperlink trigger rules
    // expand $1..$9 backrefs from the PTY output into the URL template,
    // and the output is attacker-controllable (SSH, remote shell, any
    // inner-tty process). Without this check, an innocent template like
    // `https://example.com/$1` can be weaponized when the pattern matches
    // an attacker-supplied string containing `javascript:` or `data:`.
    // Drop the hyperlink silently on unknown scheme — matches OSC 8
    // behavior (text still prints, just isn't clickable).
    if (!isAllowedHyperlinkScheme(uri.toStdString())) return;

    int maxCol = static_cast<int>(m_screenLines[row].cells.size());
    int start = std::max(0, startCol);
    int end   = std::min(maxCol - 1, endCol);
    if (end < start) return;
    HyperlinkSpan span;
    span.startCol = start;
    span.endCol   = end;
    span.uri      = uri.toStdString();
    // A row completed again matches its trigger again (ANTS-8067).
    for (const HyperlinkSpan &have : m_screenLines[row].hyperlinks.view())
        if (have.startCol == start && have.endCol == end && have.uri == span.uri) return;
    m_screenLines[row].hyperlinks.push_back(std::move(span));
    m_screenLines[row].dirty = true;
}

void TerminalGrid::carriageReturn() {
    m_cursorCol = 0;
}

// 0.6.11 — image-bomb defense. Writes a short red diagnostic line into the
// grid at the cursor (followed by CR+LF so subsequent output starts fresh).
// Used by the Sixel and iTerm2 decoders when ImageBudget::canFit returns
// false; an over-budget Kitty image gets an ENODATA reply instead.
// Each UTF-16 unit goes to handlePrint as a codepoint. The text is not only
// ASCII (callers pass ×), so a byte-wise ASCII path would break it.
void TerminalGrid::writeInlineError(const QString &text) {
    CellAttrs saved = m_currentAttrs;
    CellAttrs warn = m_currentAttrs;
    warn.fg = QColor(kCommandFailureRgb);
    m_currentAttrs = warn;
    for (QChar ch : text) handlePrint(static_cast<uint32_t>(ch.unicode()));
    m_currentAttrs = saved;
    carriageReturn();
    newLine();
}

void TerminalGrid::enterAltScreen(int mode) {
    if (m_altScreenActive) return;
    // A link belongs to the screen it was opened on (ANTS-8067).
    pushHyperlinkSpansForActive();
    dropActiveHyperlink();
    m_altScreenActive = true;
    m_wrapNext = false;
    // ANTS-1130 — track the mode that entered so
    // exit can do the right DECSC handling. Only
    // 1049 saves+restores cursor/SGR/origin/wrap;
    // 47 and 1047 leave those alone on exit per
    // xterm ctlseqs.
    m_altScreenMode = mode;
    // 0.6.22 — alt-screen doesn't touch scrollback; make sure
    // a stale redraw window doesn't leak across the boundary.
    m_csiClearRedrawActive = false;
    // Drop any half-staged Kitty `m=1` chunked
    // image transfer. Otherwise a subsequent
    // legitimate APC `m=0` from a different
    // sender prepends our stale bytes and
    // produces a poisoned image attributed to
    // the new sender.
    resetKittyChunk();
    markAllScreenDirty();
    m_savedMainCursorRow = m_cursorRow;
    m_savedMainCursorCol = m_cursorCol;
    m_savedMainScrollTop = m_scrollTop;
    m_savedMainScrollBottom = m_scrollBottom;
    m_savedMainScreen = m_screenLines;
    m_savedMainInlineImages = m_inlineImages;
    applyPromptRegionShift();  // ANTS-5029
    m_savedMainPromptRegions = m_promptRegions;
    // DECSC-equivalent: save SGR + origin + wrap
    // alongside cursor — only meaningful for mode
    // 1049, but cheap to always snapshot.
    m_savedMainAttrs = m_currentAttrs;
    m_savedMainOriginMode = m_originMode;
    m_savedMainAutoWrap = m_autoWrap;
    const Cell blank = blankCell(m_defaultFg, m_defaultBg);
    for (auto &line : m_screenLines) {
        std::fill(line.cells.begin(), line.cells.end(), blank);
        line.softWrapped = false;
        line.combining.clear();
        line.hyperlinks.clear();
    }
    m_inlineImages.clear();
    m_promptRegions.clear();
    m_foldedRegions.clear();
    // Each screen has its own Kitty keyboard stack; the alternate one
    // starts empty.
    SavedCursor fresh;
    fresh.attrs = defaultPen();
    m_mainSavedCursor = std::exchange(m_savedCursor, fresh);
    m_mainKittyKeyFlags = std::exchange(m_kittyKeyFlags, 0);
    m_mainKittyKeyStack = std::exchange(m_kittyKeyStack, {});
    // Bytes for the just-cleared images are still
    // referenced by m_savedMainInlineImages (saved above) so
    // they remain allocated until alt-screen exit;
    // recompute keeps the budget counter in sync with
    // both containers.
    recomputeImageBudget();
    m_cursorRow = 0;
    m_cursorCol = 0;
}

void TerminalGrid::exitAltScreen() {
    if (!m_altScreenActive) return;
    m_altScreenActive = false;
    m_wrapNext = false;
    dropActiveHyperlink();  // see enterAltScreen
    // ANTS-1130 — entry mode determines exit
    // semantics, NOT the exit code that arrived.
    // Programs sometimes enter with 1049 and exit
    // with a different code; xterm uses entry-mode
    // to decide DECSC restore.
    const int enteredMode = m_altScreenMode;
    m_altScreenMode = 0;
    markAllScreenDirty();
    // Moved, not copied: the saved buffers are cleared just below anyway.
    m_screenLines = std::move(m_savedMainScreen);
    m_inlineImages = std::move(m_savedMainInlineImages);
    applyPromptRegionShift();  // ANTS-5029
    m_promptRegions = std::move(m_savedMainPromptRegions);
    indexFolds();
    m_scrollTop = m_savedMainScrollTop;
    m_scrollBottom = m_savedMainScrollBottom;
    if (enteredMode == 1049) {
        // 1049: full DECSC restore — cursor + SGR
        // + origin + wrap.
        m_cursorRow = m_savedMainCursorRow;
        m_cursorCol = m_savedMainCursorCol;
        m_currentAttrs = m_savedMainAttrs;
        m_originMode = m_savedMainOriginMode;
        m_autoWrap = m_savedMainAutoWrap;
    }
    // 47 / 1047: per xterm ctlseqs, leave cursor /
    // SGR / origin / wrap as the alt-screen
    // application left them. The cells are restored
    // to main-screen content (above), so the cursor
    // may now point at a non-cleared cell — that's
    // intentional (matches xterm behaviour).
    m_savedMainScreen.clear();
    m_savedMainInlineImages.clear();
    m_savedMainPromptRegions.clear();
    // The alternate screen's half-sent image must not join a main-screen one.
    resetKittyChunk();
    m_savedCursor = m_mainSavedCursor;
    m_kittyKeyFlags = std::exchange(m_mainKittyKeyFlags, 0);
    m_kittyKeyStack = std::exchange(m_mainKittyKeyStack, {});
    // Restored m_inlineImages above; recompute so the
    // budget reflects only the images still referenced.
    recomputeImageBudget();
}

// Every decoder (iTerm2, Sixel, Kitty) places an image here: the oldest
// image goes first once MAX_INLINE_IMAGES are held, so memory stays bounded.
void TerminalGrid::placeInlineImage(InlineImage &&img) {
    if (static_cast<int>(m_inlineImages.size()) >= MAX_INLINE_IMAGES)
        m_inlineImages.erase(m_inlineImages.begin());
    m_inlineImages.push_back(std::move(img));
    // A Kitty `a=T` image shares its pixel buffer with the cache copy, so a
    // running add would charge it twice (ANTS-6529).
    recomputeImageBudget();
}

QRect TerminalGrid::imageCells(const InlineImage &img) const {
    const auto span = [&img](int size, int cellPx) {
        if (!img.pixelSized) return std::max(size, 1);
        return cellPx > 0 ? std::max((size + cellPx - 1) / cellPx, 1) : 1;
    };
    return QRect(img.col, img.row, span(img.cellWidth, m_cellPixelWidth),
                 span(img.cellHeight, m_cellPixelHeight));
}

void TerminalGrid::dropImages(const std::function<bool(const QRect &)> &gone) {
    if (std::erase_if(m_inlineImages, [&](const InlineImage &img) {
            return gone(imageCells(img));
        }) > 0)
        recomputeImageBudget();
}

void TerminalGrid::scrollImages(int top, int bottom, int by, bool intoScrollback) {
    if (m_inlineImages.empty()) return;
    const int scrollback = intoScrollback ? static_cast<int>(m_scrollback.size()) : 0;
    bool dropped = false;
    for (auto it = m_inlineImages.begin(); it != m_inlineImages.end();) {
        const QRect cells = imageCells(*it);
        // One that is partly off the top moves on with the rest of its text;
        // one wholly in the scrollback moves only when the scrollback grows.
        const bool offTop = cells.top() < 0 && top == 0 &&
                            (intoScrollback || cells.bottom() >= 0);
        if (cells.top() > bottom || (cells.top() < top && !offTop)) {
            ++it;
            continue;
        }
        it->row += by;
        const bool gone = by > 0    ? it->row > bottom
                          : top > 0 ? it->row < top
                                    : cells.bottom() + by < -scrollback;
        dropped = dropped || gone;
        it = gone ? m_inlineImages.erase(it) : it + 1;
    }
    if (dropped) recomputeImageBudget();
}

// Drop a half-staged Kitty `m=1` chunked transfer and the keys its first
// chunk carried.
void TerminalGrid::resetKittyChunk() {
    m_kittyChunkBuffer.clear();
    m_kittyChunkBuffer.shrink_to_fit();
    m_kittyChunkId = 0;
    m_kittyChunkParams.clear();
}

void TerminalGrid::recomputeImageBudget() {
    // ANTS-1265 — m_inlineImages / m_savedMainInlineImages / m_kittyImages
    // can hold COW copies of the SAME QImage: a Kitty `T` (transmit+display)
    // stores the image in m_kittyImages AND pushes a shared copy into m_inlineImages
    // (terminalgrid.cpp Kitty path). Those share one pixel buffer in RAM, so
    // summing each container independently over-counts real usage (~2×),
    // filling the budget early and rejecting legitimate later transfers. Count
    // each distinct pixel buffer once, keyed on the shared-data pointer
    // constBits() returns — the non-detaching accessor, so the COW link is
    // preserved (inline/cached images are never mutated after intake, so the
    // pointer stays stable and shared).
    size_t total = 0;
    QSet<const uchar *> seen;
    auto addOnce = [&](const QImage &img) {
        if (img.isNull()) return;
        const uchar *bits = img.constBits();
        if (bits && seen.contains(bits)) return;
        if (bits) seen.insert(bits);
        total += imageByteCost(img);
    };
    for (const auto &img : m_inlineImages)    addOnce(img.image);
    // ANTS-1828 — the saved other-buffer images (held in m_savedMainInlineImages
    // across a 1049 alt-screen swap) still occupy RAM, so they count toward
    // the per-terminal cap. Omitting them let a program breach the 256 MB
    // budget ~2× by filling both the main and alt buffers.
    for (const auto &img : m_savedMainInlineImages) addOnce(img.image);
    for (const auto &kv  : m_kittyImages)     addOnce(kv.second);
    m_imageBudget.used = total;
}

void TerminalGrid::tab() {
    // Advance to next tab stop (or end of line)
    for (int c = m_cursorCol + 1; c < m_cols; ++c) {
        if (c < static_cast<int>(m_tabStops.size()) && m_tabStops[c]) {
            m_cursorCol = c;
            return;
        }
    }
    m_cursorCol = m_cols - 1;
}

void TerminalGrid::reverseIndex() {
    if (m_cursorRow == m_scrollTop) {
        scrollDown(1);
    } else if (m_cursorRow > 0) {
        --m_cursorRow;
    }
}

Cell &TerminalGrid::cell(int row, int col) {
    return m_screenLines[std::clamp(row, 0, m_rows - 1)].cells[std::clamp(col, 0, m_cols - 1)];
}

const Cell &TerminalGrid::cellAt(int row, int col) const {
    return m_screenLines[std::clamp(row, 0, m_rows - 1)].cells[std::clamp(col, 0, m_cols - 1)];
}

void TerminalGrid::clearRow(int row, int startCol, int endCol) {
    if (endCol < 0) endCol = m_cols;
    breakWidePairsAround(row, startCol, std::min(endCol, m_cols));   // ANTS-7257
    auto &cells = screenRow(row);
    const Cell blank = erasedCell();
    for (int c = startCol; c < endCol && c < m_cols; ++c) cells[c] = blank;
    m_screenLines[row].softWrapped = false;
    markScreenDirty(row);
    // Clear combining characters
    if (startCol == 0 && endCol >= m_cols) {
        m_screenLines[row].combining.clear();
    } else {
        for (int c = startCol; c < endCol && c < m_cols; ++c)
            m_screenLines[row].combining.erase(c);
    }
    // ANTS-5076 — cleared text loses its links too.
    dropHyperlinkSpans(row, startCol, std::min(endCol, m_cols));
}

void TerminalGrid::dropHyperlinkSpans(int row, int startCol, int endCol) {
    if (row < 0 || row >= static_cast<int>(m_screenLines.size())) return;
    m_screenLines[row].hyperlinks.dropOverlapping(startCol, endCol);
}

void TerminalGrid::moveScreenToScrollback() {
    ++m_contentRevision;  // ANTS-5030
    // By glyph alone: rows saved under another theme carry its background.
    const auto isBlank = [](const TermLine &line) {
        return line.combining.empty()
            && std::all_of(line.cells.cbegin(), line.cells.cend(), [](const Cell &c) {
                   return c.codepoint == ' ' || c.codepoint == 0;
               });
    };
    int used = m_rows;
    while (used > 0 && isBlank(m_screenLines[used - 1])) --used;
    for (int r = 0; r < used; ++r) pushScrollbackLine(TermLine(m_screenLines[r]));
    // Whatever is printed next starts a line of its own. A last line left
    // marked as wrapped would be joined to it by recentLogicalOutput, and
    // re-wrapped on a width change as a line that is still running on.
    if (!m_scrollback.empty()) m_scrollback.back().softWrapped = false;
    for (int r = 0; r < m_rows; ++r)
        clearRow(r);
    m_cursorRow = 0;
    m_cursorCol = 0;
    m_wrapNext = false;
}

namespace {
// A "logical line" is a join of all cells from one or more soft-wrapped
// lines, plus a parallel combining map and link spans keyed by
// position-in-the-join.
struct LogicalLine {
    std::vector<Cell> cells;
    std::unordered_map<int, std::vector<uint32_t>> combining;
    std::vector<HyperlinkSpan> spans;
};

// ANTS-8067 — a wide character that did not fit leaves the last column empty.
// The wrap marks that cell with codepoint 0, so a re-wrap does not take it for
// a printed space.
bool endsInWrapPad(const TermLine &tl) {
    return tl.softWrapped && !tl.cells.empty() && tl.cells.back().codepoint == 0
        && !tl.cells.back().isWideCont;
}

std::vector<LogicalLine> joinLogical(const std::vector<TermLine> &lines, CellColor defaultBg) {
    std::vector<LogicalLine> out;
    LogicalLine cur;
    for (size_t i = 0; i < lines.size(); ++i) {
        auto &sl = lines[i];
        // ANTS-6851 — size the join once, so it is never re-copied as it grows.
        if (cur.cells.empty()) {
            size_t total = 0;
            for (size_t j = i; j < lines.size(); ++j) {
                total += lines[j].cells.size();
                if (!lines[j].softWrapped) break;
            }
            cur.cells.reserve(total);
        }
        auto &cells = sl.cells;
        int len = static_cast<int>(cells.size());
        // ANTS-5076 — trim only the row that ends a logical line. A
        // space in a soft-wrapped row's last column is content, and
        // dropping it glued the words either side together on re-wrap.
        // ANTS-7235 — only plain blanks go; a coloured blank tail is kept,
        // and rewrap stops it at the end of its row.
        if (!sl.softWrapped)
            while (len > 0 && isPlainBlank(cells[len - 1], defaultBg)) --len;
        else if (endsInWrapPad(sl))
            --len;
        int before = static_cast<int>(cur.cells.size());
        cur.cells.insert(cur.cells.end(), cells.begin(), cells.begin() + len);
        // Merge combining entries, shifted by the logical-line offset.
        // Drop any entry whose source col fell inside the trimmed trailing
        // spaces (its base cell is gone).
        for (auto &kv : sl.combining) {
            if (kv.first < len)
                cur.combining[before + kv.first] = kv.second;
        }
        // ANTS-6177 — link spans shift the same way, clipped to the kept
        // cells. Only screen lines hold spans; scrollback's are in a map.
        for (const HyperlinkSpan &sp : sl.hyperlinks.view()) {
            if (sp.startCol >= len) continue;
            HyperlinkSpan s = sp;
            s.startCol += before;
            s.endCol = before + std::min(sp.endCol, len - 1);
            cur.spans.push_back(std::move(s));
        }
        if (!sl.softWrapped) {
            out.push_back(std::move(cur));
            cur = {};
        }
    }
    if (!cur.cells.empty() || !cur.combining.empty()) out.push_back(std::move(cur));
    return out;
}

// ANTS-6851 — each row is built once at its final size: the chunk's cells,
// then default blanks out to `cols`. With `forScrollback`, the row ending
// a logical line stops where trimmedForScrollback would cut it, so it is
// never allocated full width only to be copied again shorter.
struct Rewrap {
    int cols;
    QColor fg, bg;
    Cell blank;
    CellColor defaultBg;

    Rewrap(int c, const QColor &f, const QColor &b)
        : cols(c), fg(f), bg(b), blank(blankCell(f, b)), defaultBg(b) {}

    // ANTS-1220 — `rowStarts`, when given, receives each emitted row's first
    // position in the logical line, so the caller can find the cursor's row.
    void operator()(LogicalLine &logical, std::vector<TermLine> &out,
                    bool forScrollback, std::vector<int> *rowStarts = nullptr) const {
        if (logical.cells.empty()) {
            if (rowStarts) rowStarts->push_back(0);
            TermLine tl;
            if (!forScrollback) tl.cells = makeRow(cols, fg, bg);
            out.push_back(std::move(tl));
            return;
        }
        int pos = 0;
        int total = static_cast<int>(logical.cells.size());
        // ANTS-7235 — a blank tail (kept only when coloured) fills out the row
        // its text ends on, and never starts a row of its own.
        int contentEnd = total;
        while (contentEnd > 0 && logical.cells[contentEnd - 1].codepoint == ' '
               && !logical.cells[contentEnd - 1].isWideChar
               && !logical.cells[contentEnd - 1].isWideCont)
            --contentEnd;
        // Sorted, so each row takes the next few instead of reading them all.
        std::vector<int> marks;
        marks.reserve(logical.combining.size());
        for (const auto &kv : logical.combining) marks.push_back(kv.first);
        std::sort(marks.begin(), marks.end());
        size_t mark = 0;
        while (pos < total) {
            int chunk = std::min(cols, total - pos);
            // ANTS-1203 — never split a wide character across a wrap.
            // If the last cell of this chunk is a wide-char lead and
            // its continuation cell falls in the next chunk, push the
            // lead to the next line so the pair stays together.
            // Pre-fix code happily orphaned the lead, leaving an
            // isWideChar cell whose isWideCont partner was on the
            // next reflowed line — visual corruption under CJK / emoji
            // resize. The min-1 guard ensures forward progress (a
            // chunk of 1 always emits at least the trailing lead).
            const bool pushedDown = chunk > 1 && pos + chunk < total &&
                                    logical.cells[pos + chunk - 1].isWideChar;
            if (pushedDown) --chunk;
            TermLine tl;
            // Redistribute combining entries that fall in [pos, pos+chunk).
            int lastCombining = -1;
            for (; mark < marks.size() && marks[mark] < pos + chunk; ++mark) {
                lastCombining = marks[mark] - pos;
                tl.combining[lastCombining] = std::move(logical.combining[marks[mark]]);
            }
            const auto first = logical.cells.begin() + pos;
            int width = cols;
            if (forScrollback && pos + chunk == total) {
                int keep = chunk;
                while (keep > 0 && isPlainBlank(first[keep - 1], defaultBg)) --keep;
                width = std::max(keep, lastCombining + 1);  // never past chunk
            }
            tl.cells.reserve(width);
            tl.cells.insert(tl.cells.end(), first, first + std::min(chunk, width));
            tl.cells.resize(width, blank);
            if (pushedDown && width == cols) tl.cells.back().codepoint = 0;  // see endsInWrapPad
            // A span split by the wrap keeps one piece per row.
            for (const HyperlinkSpan &sp : logical.spans) {
                if (sp.endCol < pos || sp.startCol >= pos + chunk) continue;
                HyperlinkSpan s = sp;
                s.startCol = std::max(sp.startCol, pos) - pos;
                s.endCol = std::min(sp.endCol, pos + chunk - 1) - pos;
                tl.hyperlinks.push_back(std::move(s));
            }
            if (rowStarts) rowStarts->push_back(pos);
            pos += chunk;
            const bool lastRow = pos >= total || pos >= contentEnd;
            tl.softWrapped = !lastRow;
            out.push_back(std::move(tl));
            if (lastRow) break;
        }
    }
};

// Each row's logical line and its first cell's offset into it, as
// joinLogical joins them, plus one entry for a row past the last.
std::vector<std::pair<int, int>> rowPositions(const std::vector<TermLine> &lines) {
    std::vector<std::pair<int, int>> pos;
    pos.reserve(lines.size() + 1);
    int logical = 0;
    int offset = 0;
    for (const TermLine &tl : lines) {
        pos.emplace_back(logical, offset);
        if (tl.softWrapped) {
            offset += static_cast<int>(tl.cells.size()) - (endsInWrapPad(tl) ? 1 : 0);
        } else {
            ++logical;
            offset = 0;
        }
    }
    pos.emplace_back(logical, offset);
    return pos;
}

// The row of a re-wrapped logical line that holds `offset`, given the
// rows' starts from rewrap.
int rowHolding(const std::vector<int> &starts, int offset) {
    int i = static_cast<int>(starts.size()) - 1;
    while (i > 0 && starts[i] > offset) --i;
    return i;
}

// A row's width once its trailing spaces are left out.
int contentWidth(const TermLine &tl) {
    int len = static_cast<int>(tl.cells.size());
    while (len > 0 && tl.cells[len - 1].codepoint == ' ') --len;
    return len;
}

std::vector<HyperlinkSpan> clipSpansToCols(std::vector<HyperlinkSpan> spans, int cols) {
    // INV-2 clipping: drop spans starting past new cols, clamp
    // endCol into range.
    std::vector<HyperlinkSpan> out;
    out.reserve(spans.size());
    for (auto &s : spans) {
        if (s.startCol >= cols) continue;
        if (s.endCol >= cols) s.endCol = cols - 1;
        out.push_back(std::move(s));
    }
    return out;
}

// Pad or cut a row to `cols` in place, new cells in the default colours.
void inPlaceResize(TermLine &tl, int cols, const QColor &fg, const QColor &bg) {
    int oldSize = static_cast<int>(tl.cells.size());
    if (oldSize == cols) return;
    if (cols > oldSize) {
        tl.cells.resize(cols, blankCell(fg, bg));
    } else {
        tl.cells.resize(cols);
        // Drop combining entries at now-removed columns to match
        // joinLogical's trim-tail semantics.
        std::vector<int> toDrop;
        for (auto &kv : tl.combining) {
            if (kv.first >= cols) toDrop.push_back(kv.first);
        }
        for (int k : toDrop) tl.combining.erase(k);
    }
}
// Fit a scroll region to `rows` rows: one that filled the screen still
// does, and an explicit DECSTBM region is clamped (ANTS-1130, ANTS-1194).
void fitScrollRegion(int &top, int &bottom, bool wasFullScreen, int rows) {
    if (wasFullScreen) {
        top = 0;
        bottom = rows - 1;
    } else {
        top = std::clamp(top, 0, rows - 1);
        bottom = std::clamp(bottom, top, rows - 1);
    }
}
}  // namespace

// ANTS-7033 — prompt regions hold global line numbers (scrollback index
// plus screen row), which a width change re-wraps. The reflows below
// record where each old line lands, and the regions are renumbered once
// at the end.
// Where an old screen row went: the n-th row pushed to the scrollback,
// or a screen row.
struct TerminalGrid::ResizeRowDest { bool pushed = false; int index = 0; };

struct TerminalGrid::ResizeMap {
    bool remapRegions = false;
    int oldScrollback = 0;
    std::vector<int> scrollbackDest;   // old scrollback row → new, before any trim
    int reflowedScrollback = 0;        // the scrollback's size before any trim
    int pushedAfter = 0;               // screen rows the reflows push after it
    std::vector<ResizeRowDest> liveDest, savedDest;
};

void TerminalGrid::resize(int rows, int cols, std::vector<int> *lines) {
    ++m_contentRevision;  // ANTS-5030
    if (rows == m_rows && cols == m_cols) return;

    // Drop any half-staged Kitty m=1 chunked transfer — the chunk
    // sequence is keyed to the grid dimensions in the sender's
    // mental model; mixing pre/post-resize chunks risks producing
    // a poisoned image attributed to the new dimensions.
    resetKittyChunk();

    // Capture "scroll region was at full screen" before any mutation;
    // fitScrollRegion, called below, uses it.
    //
    // ANTS-1204 (indie-review #3 Lane A M1) — naming: m_scrollTop /
    // m_scrollBottom are LIVE values (whichever buffer is active);
    // m_savedMainScrollTop / m_savedMainScrollBottom hold the main
    // screen's region while the alternate screen runs (saved in
    // enterAltScreen, restored in exitAltScreen). The conditional-
    // widen logic applies the same way to whichever pair is "live"
    // (auto-grow if user hadn't carved out an explicit DECSTBM).
    const bool liveWasFullScreen =
        (m_scrollTop == 0 && m_scrollBottom == m_rows - 1);
    const bool savedWasFullScreen =
        (m_savedMainScrollTop == 0 && m_savedMainScrollBottom == m_rows - 1);
    // ANTS-1207 — m_cols updates mid-function, so the post-update
    // pool-clear can't tell pure-rows-resize from cols-resize.
    // Snapshot old cols here.
    const int oldCols = m_cols;

    applyPromptRegionShift();
    ResizeMap map;
    map.remapRegions = cols != m_cols &&
        ((lines && !lines->empty()) || m_commandOutputStart >= 0 || !m_promptRegions.empty() || !m_savedMainPromptRegions.empty() ||
         !m_inlineImages.empty() || !m_savedMainInlineImages.empty());
    map.oldScrollback = static_cast<int>(m_scrollback.size());
    map.reflowedScrollback = map.oldScrollback;

    if (cols != m_cols && !m_scrollback.empty()) reflowScrollback(cols, map);
    resizeLiveScreen(rows, cols, map);
    resizeSavedMainScreen(rows, cols, oldCols, map);

    // The reflow overflow above pushes up to a screen of lines after the
    // scrollback was trimmed, so trim again: the cap is a hard bound.
    trimScrollbackToCap();

    if (map.remapRegions) renumberLines(rows, map, lines);
    // applyPromptRegionShift above left the count at zero, so it now holds
    // this resize's evictions.
    if (lines)
        for (int &line : *lines)
            line = static_cast<int>(std::max<qint64>(-1, line - m_promptRegionShift));
    applyPromptRegionShift();
    clampPromptRegions(static_cast<int>(m_scrollback.size()) + rows - 1);

    m_rows = rows;
    m_cols = cols;
    fitScrollRegion(m_scrollTop, m_scrollBottom, liveWasFullScreen, m_rows);
    // The saved main-screen region too: a bottom past m_rows-1 would make a
    // scrollUp after exit-from-alt read past m_screenLines.
    fitScrollRegion(m_savedMainScrollTop, m_savedMainScrollBottom, savedWasFullScreen, m_rows);
    // ANTS-1207 — pool entries are sized to old m_cols, so they only
    // need invalidation when cols actually changes. Pre-fix cleared
    // unconditionally; a pure rows-resize lost the pool's cached
    // allocations for no reason. (m_cols was already updated above,
    // so we compare to the snapshotted oldCols.)
    if (cols != oldCols) {
        m_freeCellBuffers.clear();
        // The shell redraws its prompt, with B, for the new width.
        m_commandStartKnown = false;
    }
    m_cursorRow = std::clamp(m_cursorRow, 0, m_rows - 1);
    m_cursorCol = std::clamp(m_cursorCol, 0, m_cols - 1);
    // An OSC 8 hyperlink opened before resize holds a (row, col) pair that
    // may now lie outside the new grid. Without clamp, the terminal either
    // silently drops the span (safe) or attaches it to a row whose content
    // no longer matches the clickable text (visual-correctness bug when the
    // grid grows back).
    //
    // Rule: close the active hyperlink on any resize, as xterm does. Clamping
    // the start coords instead would point the link at a different row.
    dropActiveHyperlink();

    // Reinitialize tab stops for new width
    initTabStops(static_cast<int>(m_tabStops.size()));  // a program's own stops stay

    // Layout changed — force span caches + full repaint.
    markAllScreenDirty();
}


    // --- Reflow scrollback when width changes (0.6.15 — incremental) ---
    //
    // Most scrollback lines are standalone: `softWrapped == false` AND they
    // aren't the middle of a prior soft-wrap sequence. For such lines whose
    // content width fits the new `cols`, we can just resize the cells vector
    // in place — no join-into-logical, no rewrap-into-TermLines, no
    // allocation of scratch vectors, no cell-by-cell copy. Soft-wrap
    // sequences (multi-line logical lines) and standalone lines that DON'T
    // fit still go through the slow join/rewrap path so their existing
    // correctness guarantees (combining-char position merging, wide-char
    // boundary respect, trailing-space trim) are preserved verbatim.
    //
    // Win scales with scrollback size — a 50k-line scrollback where most
    // lines are ≤ the new cols reduces from O(N) allocations / cell copies
    // to O(N) cheap in-place resizes.
void TerminalGrid::reflowScrollback(int cols, ResizeMap &map) {
    const Rewrap rewrap(cols, m_defaultFg, m_defaultBg);
    std::deque<TermLine> newScrollback;
    if (map.remapRegions) map.scrollbackDest.reserve(map.oldScrollback);
    // ANTS-1333 — rebuild the hyperlink table against the new scrollback,
    // keyed from 0. INV-2 (fast-path) carries the source row's spans
    // across with column clipping; INV-3 (slow-path) rows get none, to
    // match joinLogical's combining-char drop semantics.
    std::map<qint64, std::vector<HyperlinkSpan>> newScrollbackHyperlinks;
    std::vector<TermLine> pending; // current soft-wrap sequence

    auto flushPending = [&]() {
        if (pending.empty()) return;
        const auto pos = map.remapRegions ? rowPositions(pending)
                                      : std::vector<std::pair<int, int>>{};
        auto logicals = joinLogical(pending, CellColor(m_defaultBg));
        std::vector<TermLine> reflowed;
        size_t row = 0;
        for (int k = 0; k < static_cast<int>(logicals.size()); ++k) {
            const int first = static_cast<int>(newScrollback.size() + reflowed.size());
            std::vector<int> starts;
            rewrap(logicals[k], reflowed, /*forScrollback=*/true,
                   map.remapRegions ? &starts : nullptr);
            for (; map.remapRegions && row < pending.size() && pos[row].first == k; ++row)
                map.scrollbackDest.push_back(first + rowHolding(starts, pos[row].second));
        }
        for (; map.remapRegions && row < pending.size(); ++row)
            map.scrollbackDest.push_back(
                std::max(0, static_cast<int>(newScrollback.size() + reflowed.size()) - 1));
        for (auto &tl : reflowed)
            newScrollback.push_back(trimmedForScrollback(std::move(tl)));  // INV-3
        pending.clear();
    };

    qint64 srcKey = m_scrollbackHlBase;
    for (auto &tl : m_scrollback) {
        bool inSequence = !pending.empty() || tl.softWrapped;
        if (inSequence) {
            bool willEnd = !tl.softWrapped; // read before move
            pending.push_back(std::move(tl));
            if (willEnd) flushPending();
        } else {
            int cw = contentWidth(tl);
            if (cw <= cols) {
                // ANTS-6703 — narrow a row that is too wide; never pad
                // one out to a wider screen.
                if (static_cast<int>(tl.cells.size()) > cols) inPlaceResize(tl, cols, m_defaultFg, m_defaultBg);
                newScrollback.push_back(trimmedForScrollback(std::move(tl)));
                if (map.remapRegions)
                    map.scrollbackDest.push_back(static_cast<int>(newScrollback.size()) - 1);
                // INV-2: carry spans across with clipping.
                const auto src = m_scrollbackHyperlinks.find(srcKey);
                if (src != m_scrollbackHyperlinks.end()) {
                    auto clipped = clipSpansToCols(std::move(src->second), cols);
                    if (!clipped.empty())
                        newScrollbackHyperlinks.emplace_hint(
                            newScrollbackHyperlinks.end(),
                            static_cast<qint64>(newScrollback.size()) - 1,
                            std::move(clipped));
                }
            } else {
                // Doesn't fit — fall through to slow path as a 1-line
                // sequence so rewrap() handles the split exactly as
                // before.
                pending.push_back(std::move(tl));
                flushPending();
            }
        }
        ++srcKey;
    }
    // Flush any pending remainder. Defensive — the last scrollback line
    // should have softWrapped=false so this is usually a no-op.
    flushPending();

    map.reflowedScrollback = static_cast<int>(newScrollback.size());
    m_scrollback = std::move(newScrollback);
    m_scrollbackHyperlinks = std::move(newScrollbackHyperlinks);
    m_scrollbackHlBase = 0;
    m_scrollbackBytes = 0;  // ANTS-4534 — reflow rebuilt every line
    for (const TermLine &tl : m_scrollback)
        m_scrollbackBytes += cellBytes(tl);

    trimScrollbackToCap();  // ANTS-1333 INV-5
}

// Reflow one screen (the live one, or the saved main one) to the new
// width and `rows`. Rows that no longer fit go to the main scrollback;
// the saved main screen and the main scrollback together are the
// primary screen's history.
//
// ANTS-1220 — the cursor moves with its line: it keeps its offset into
// its logical line, so an app that redraws upward from the cursor after
// a resize (Claude Code does) erases its own rows, not older output.
//
// ANTS-7033 — `dest`, when given, receives where each old row went.
void TerminalGrid::reflowScreen(std::vector<TermLine> &lines, int &curRow, int &curCol,
                                int rows, int cols, ResizeMap &map,
                                std::vector<ResizeRowDest> *dest) {
    const Rewrap rewrap(cols, m_defaultFg, m_defaultBg);
    // Which logical line holds the cursor, and how far into it.
    const auto pos = rowPositions(lines);
    const auto [curLogical, curRowOffset] =
        pos[std::clamp(curRow, 0, static_cast<int>(lines.size()))];
    const int curOffset = curRowOffset + curCol;

    auto logicals = joinLogical(lines, CellColor(m_defaultBg));
    std::vector<TermLine> reflowed;
    std::vector<int> rowDest;   // old row → its row in `reflowed`
    int curReflowRow = -1;
    size_t row = 0;
    for (int k = 0; k < static_cast<int>(logicals.size()); ++k) {
        const int first = static_cast<int>(reflowed.size());
        std::vector<int> starts;
        rewrap(logicals[k], reflowed, /*forScrollback=*/false, &starts);
        if (k == curLogical) {
            const int i = rowHolding(starts, curOffset);
            curReflowRow = first + i;
            curCol = curOffset - starts[i];
        }
        for (; dest && row < lines.size() && pos[row].first == k; ++row)
            rowDest.push_back(first + rowHolding(starts, pos[row].second));
    }
    for (; dest && row < lines.size(); ++row)
        rowDest.push_back(std::max(0, static_cast<int>(reflowed.size()) - 1));

    // Skip entirely-blank overflow lines — pushing them just pollutes
    // scrollback with empty rows the user sees as "scrollable blank lines
    // above the prompt" after a restore where the saved screen was blank
    // (e.g. cleared tabs from the previous session). User report
    // 2026-04-18.
    auto isBlankLine = [](const TermLine &tl) {
        for (const Cell &c : tl.cells)
            if (c.codepoint != ' ' && c.codepoint != 0) return false;
        return tl.combining.empty();
    };
    // Blank rows at the bottom give way first, so a shrink does not push
    // the prompt into scrollback to keep empty rows below it.
    // The cursor's own row is never one of them.
    while (static_cast<int>(reflowed.size()) > rows &&
           static_cast<int>(reflowed.size()) - 1 > curReflowRow &&
           isBlankLine(reflowed.back()))
        reflowed.pop_back();
    // The overflow is moved out front-to-back and erased in one call;
    // erasing the front one line at a time was quadratic in the
    // overflow, which a narrowing resize makes large.
    const int overflow = std::max(0, static_cast<int>(reflowed.size()) - rows);
    // A blank row left out takes the place of the next row pushed.
    std::vector<int> pushOrdinal(dest ? overflow : 0);
    for (int k = 0; k < overflow; ++k) {
        if (dest) pushOrdinal[k] = map.pushedAfter;
        TermLine front = std::move(reflowed[k]);
        if (!isBlankLine(front)) {
            // ANTS-2119 M1 — count reflow overflow as "pushed" so the
            // scrollbackPushed() contract holds (get_scrollback's
            // since_cursor diff must see these lines).
            // ANTS-1333 INV-4 — a reflowed row reaches scrollback with
            // no spans.
            front.hyperlinks.clear();
            pushToScrollback(std::move(front));
            ++map.pushedAfter;
        }
    }
    reflowed.erase(reflowed.begin(), reflowed.begin() + overflow);
    if (curReflowRow >= 0) curRow = curReflowRow - overflow;
    if (dest) {
        // A blank bottom row dropped above lands on the last row kept.
        const int lastRow = std::max(0, std::min(static_cast<int>(reflowed.size()), rows) - 1);
        dest->clear();
        for (const int k : rowDest)
            dest->push_back(k < overflow
                                ? ResizeRowDest{.pushed = true, .index = pushOrdinal[k]}
                                : ResizeRowDest{.index = std::min(k - overflow, lastRow)});
    }

    std::vector<TermLine> newLines(rows);
    for (auto &line : newLines)
        line.cells = makeRow(cols, m_defaultFg, m_defaultBg);
    for (int r = 0; r < static_cast<int>(reflowed.size()) && r < rows; ++r)
        newLines[r] = std::move(reflowed[r]);
    lines = std::move(newLines);
}

// The copy without reflow, for the live screen and the saved main screen
// alike: `copyRows` lines of `lines` from row `first` go into a fresh
// rows x cols screen, each clipped to `copyCols`. 0.6.28 — combining
// marks are kept, filtered to the columns that remain; link spans move
// with their line, clipped like it. A wide character cut in half goes
// (ANTS-1005).
std::vector<TermLine> TerminalGrid::copyScreen(std::vector<TermLine> &lines, int first,
                                               int copyRows, int copyCols,
                                               int rows, int cols) const {
    std::vector<TermLine> out(rows);
    for (auto &line : out)
        line.cells = makeRow(cols, m_defaultFg, m_defaultBg);
    for (int r = 0; r < copyRows; ++r) {
        TermLine &src = lines[r + first];
        const int n = std::min(copyCols, static_cast<int>(src.cells.size()));
        for (int c = 0; c < n; ++c)
            out[r].cells[c] = src.cells[c];
        out[r].softWrapped = src.softWrapped;
        for (const auto &kv : src.combining) {
            if (kv.first < copyCols)
                out[r].combining.emplace(kv.first, kv.second);
        }
        if (n > 0 && n < static_cast<int>(src.cells.size()) && src.cells[n].isWideCont) {
            out[r].cells[n - 1].codepoint = ' ';
            out[r].cells[n - 1].isWideChar = false;
            out[r].combining.erase(n - 1);
        }
        out[r].hyperlinks = std::move(src.hyperlinks);
        out[r].hyperlinks.shiftFrom(0, 0, cols);
    }
    return out;
}

// The live screen: re-wrapped on a width change on the main screen, else
// copied.
void TerminalGrid::resizeLiveScreen(int rows, int cols, ResizeMap &map) {
    // Reflow screen lines when width changes
    if (cols != m_cols && !m_altScreenActive) {
        reflowScreen(m_screenLines, m_cursorRow, m_cursorCol, rows, cols, map,
                     map.remapRegions ? &map.liveDest : nullptr);
        m_cursorRow = std::clamp(m_cursorRow, 0, rows - 1);
        m_cursorCol = std::clamp(m_cursorCol, 0, cols - 1);
    } else {
        // No reflow needed (same width or alt screen) — simple copy.
        // ANTS-6530 — on the main screen, a shrink that would cut off the
        // cursor row moves the rows above it into scrollback, as xterm
        // does, so the cursor line and the newest output stay on screen.
        int shift = 0;
        if (!m_altScreenActive)
            shift = std::max(0, m_cursorRow - rows + 1);
        for (int r = 0; r < shift; ++r)
            pushToScrollback(std::move(m_screenLines[r]));
        m_cursorRow -= shift;
        for (InlineImage &img : m_inlineImages) img.row -= shift;

        m_screenLines = copyScreen(m_screenLines, shift,
                                   std::min(rows, m_rows - shift),
                                   std::min(cols, m_cols), rows, cols);
    }
}

// The saved main screen, held while the alternate screen runs.
void TerminalGrid::resizeSavedMainScreen(int rows, int cols, int oldCols, ResizeMap &map) {
    // m_savedMainScreen holds the main screen while the alternate screen
    // is active (empty otherwise), so on
    // a width change it MUST reflow soft-wrap boundaries through the same
    // join/rewrap path as the live screen — otherwise exiting alt-screen
    // (1049 l) restores a main buffer whose wrapped lines are corrupted.
    // ANTS-1654. Pre-fix this branch did a column-clip simple-copy for all
    // resizes, which broke every wrapped line in the restored buffer.
    if (!m_savedMainScreen.empty()) {
        if (cols != oldCols) {
            // Width changed — reflow the saved main buffer, pushing overflow to
            // the (already-reflowed) main scrollback.
            reflowScreen(m_savedMainScreen, m_savedMainCursorRow, m_savedMainCursorCol,
                         rows, cols, map, map.remapRegions ? &map.savedDest : nullptr);
        } else {
            // Rows-only resize — no soft-wrap boundary change, so the same
            // copyScreen as the live screen.
            // ANTS-6812 — the saved main screen keeps its cursor line as the
            // live one does (ANTS-6530): rows above it go to the main
            // scrollback, which is this screen's while the alt screen runs.
            const int altRows = static_cast<int>(m_savedMainScreen.size());
            const int altShift = std::clamp(m_savedMainCursorRow - rows + 1, 0, altRows);
            for (int r = 0; r < altShift; ++r)
                pushToScrollback(std::move(m_savedMainScreen[r]));
            m_savedMainCursorRow -= altShift;
            for (InlineImage &img : m_savedMainInlineImages) img.row -= altShift;

            m_savedMainScreen = copyScreen(m_savedMainScreen, altShift,
                                     std::min(rows, altRows - altShift),
                                     std::min(cols, oldCols), rows, cols);
        }
        m_savedMainCursorRow = std::clamp(m_savedMainCursorRow, 0, rows - 1);
        m_savedMainCursorCol = std::clamp(m_savedMainCursorCol, 0, cols - 1);
    }
}

// ANTS-7033 — renumber the regions in the re-wrapped layout as if no line
// had been evicted: the trims above counted their evictions in
// m_promptRegionShift, which the next read settles (ANTS-5029). An image's
// row counts from the top of the screen, which an eviction does not move
// (ANTS-8043).
void TerminalGrid::renumberLines(int rows, const ResizeMap &map, std::vector<int> *lines) {
    const int screenTop = map.reflowedScrollback + map.pushedAfter;
    auto renumber = [&](std::vector<PromptRegion> &regions,
                        std::vector<InlineImage> &images,
                        const std::vector<ResizeRowDest> *screen,
                        int *outputStart, std::vector<int> *extra) {
        auto line = [&](int g) {
            if (g < 0) return g;
            if (g < map.oldScrollback)
                return g < static_cast<int>(map.scrollbackDest.size()) ? map.scrollbackDest[g] : g;
            const int r = g - map.oldScrollback;
            if (!screen || r >= static_cast<int>(screen->size()))
                return screenTop + std::min(r, rows - 1);
            const ResizeRowDest d = (*screen)[r];
            return d.pushed ? map.reflowedScrollback + d.index : screenTop + d.index;
        };
        for (PromptRegion &pr : regions) {
            const bool endSet = pr.endLine >= pr.startLine;  // set at OSC 133 B
            pr.startLine = line(pr.startLine);
            if (endSet) pr.endLine = line(pr.endLine);
            pr.outputStartLine = line(pr.outputStartLine);
        }
        if (outputStart) *outputStart = line(*outputStart);
        if (extra)
            for (int &l : *extra) l = line(l);
        for (InlineImage &img : images)
            img.row = line(map.oldScrollback + img.row) - screenTop;
    };
    // While the alternate screen runs, the saved members hold the main screen's
    // regions and images, and the alternate screen is copied, not re-wrapped.
    if (m_altScreenActive) {
        renumber(m_promptRegions, m_inlineImages, nullptr, nullptr, lines);
        renumber(m_savedMainPromptRegions, m_savedMainInlineImages, &map.savedDest,
                 &m_commandOutputStart, nullptr);
    } else {
        renumber(m_promptRegions, m_inlineImages, &map.liveDest, &m_commandOutputStart, lines);
    }
}

// --- DCS: DECRQSS here; Sixel graphics in terminalgrid_images.cpp ---

void TerminalGrid::handleDcs(const std::string &payload, bool truncated) {
    if (payload.empty()) return;

    // ANTS-1663 — a DCS body that overflowed the parser's 10 MiB accumulator was
    // silently truncated. Sixel is a byte-exact consumer: decoding a corrupt
    // prefix renders garbage pixels. Refuse the directive, mirroring handleOsc's
    // byte-exact-consumer discipline (a legitimate DECRQSS reply is never 10 MiB).
    if (truncated) return;

    // Well above any realistic terminal Sixel transfer (see kMaxSixelBytes).
    if (payload.size() > inlineimage::kMaxSixelBytes) return;

    // DECRQSS — Request Status String: DCS $ q Pt ST
    //
    // Apps (neovim, tmux, kitty's kitten, libvterm-based TUIs) probe the
    // terminal to discover its current SGR / scroll-region / cursor-shape
    // so they can save-and-restore state around their own output. The reply
    // is DCS 1 $ r <Pt> ST on success, DCS 0 $ r ST on invalid request.
    //
    // Covered requests: r (DECSTBM), m (SGR), SP q (DECSCUSR). Anything
    // else, DECSCA ("q) included, replies "invalid" (0$r) rather than
    // silently dropping — apps use the 0 reply to fall back to defaults.
    if (payload.size() >= 2 && payload[0] == '$' && payload[1] == 'q') {
        if (!m_responseCallback) return;
        std::string req = payload.substr(2);  // Pt (the setting being queried)
        std::string reply;  // contents of the Pt field in the reply

        if (req == "r") {
            // DECSTBM — top ; bottom margins (1-indexed)
            reply = std::to_string(m_scrollTop + 1) + ";" +
                    std::to_string(m_scrollBottom + 1) + "r";
        } else if (req == "m") {
            // SGR — rebuild from m_currentAttrs. Leading "0" resets; flags
            // follow, then the colours that are not the defaults: a program
            // sets one and asks for it back to learn whether truecolor works.
            const auto colour = [&reply](const char *code, CellColor c, CellColor plain) {
                if (!c.isValid() || c.identical(plain)) return;
                const int index = c.paletteIndex();
                const QRgb rgb = c.rgba();
                reply += std::string(";") + code
                       + (index >= 0 ? ";5;" + std::to_string(index)
                                     : ";2;" + std::to_string(qRed(rgb)) + ";"
                                           + std::to_string(qGreen(rgb)) + ";"
                                           + std::to_string(qBlue(rgb)));
            };
            reply = "0";
            if (m_currentAttrs.bold)          reply += ";1";
            if (m_currentAttrs.dim)           reply += ";2";
            if (m_currentAttrs.italic)        reply += ";3";
            if (m_currentAttrs.underline)     reply += ";4";
            if (m_currentAttrs.inverse)       reply += ";7";
            if (m_currentAttrs.strikethrough) reply += ";9";
            colour("38", m_currentAttrs.fg, m_defaultFg);
            colour("48", m_currentAttrs.bg, m_defaultBg);
            colour("58", m_currentAttrs.underlineColor, CellColor());
            reply += 'm';
        } else if (req == " q") {
            // DECSCUSR — cursor shape 0-6 + trailing " q" (space + q)
            reply = std::to_string(static_cast<int>(m_cursorShape)) + " q";
        } else {
            // Unknown / unsupported setting — reply "invalid" per spec
            sendQueryResponse("\x1BP0$r\x1B\\");
            return;
        }

        std::string out = "\x1BP1$r" + reply + "\x1B\\";
        sendQueryResponse(out);
        return;
    }

    handleSixel(payload);
}
