// The terminal's screen and scrollback: applies what the parser reads, and
// holds the cells, cursor and modes.

#pragma once

#include "vtparser.h"
#include "inlineimagedecode.h"  // ANTS-1061
#include "programstatus.h"      // ANTS-8107
#include "utf16append.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QString>

// ANTS-6971 — a finished command's success and failure colours, shared by
// the prompt-line status stripe, the command-mark gutter and the grid's
// inline error line (writeInlineError).
inline constexpr QRgb kCommandSuccessRgb = 0x9ECE6A;  // green
inline constexpr QRgb kCommandFailureRgb = 0xF7768E;  // red

// Cursor shape for DECSCUSR (CSI Ps SP q)
enum class CursorShape : uint8_t {
    BlinkBlock = 0,
    BlinkBlock1 = 1,
    SteadyBlock = 2,
    BlinkUnderline = 3,
    SteadyUnderline = 4,
    BlinkBar = 5,
    SteadyBar = 6,
};

// Underline style for SGR 4:x
enum class UnderlineStyle : uint8_t {
    None = 0,
    Single = 1,
    Double = 2,
    Curly = 3,    // undercurl
    Dotted = 4,
    Dashed = 5,
};

// ANTS-6702 — a cell's colour in 4 bytes: one RGBA value, or "unset" (an
// invalid QColor, meaning use the default). QColor is 16 bytes and a cell has
// three, so this cuts a Cell from 64 bytes to 28. It converts to and from
// QColor, so call sites read and write QColor as before. 8 bits per channel,
// which is all a terminal colour carries.
//
// ANTS-8013 — one of the 16 ANSI colours also remembers which one it is, so a
// theme change can recolour it. A drawn colour is always opaque, so the alpha
// byte holds that: index + 1 for an ANSI colour, 255 for any other.
//
// ANTS-7204 — palette colours 16-255 share one tag of their own. No two of
// them look alike, so the colour itself gives the index.
class CellColor {
public:
    CellColor() = default;
    static CellColor ansi(int index, const QColor &c) {
        CellColor out;
        out.m_rgba = (static_cast<QRgb>(index + 1) << 24) | (c.rgba() & 0x00ffffffu);
        return out;
    }
    // `c` is one of palette colours 16-255.
    static CellColor palette(const QColor &c) {
        CellColor out;
        out.m_rgba = (kPaletteTag << 24) | (c.rgba() & 0x00ffffffu);
        return out;
    }
    // Which of the 256 palette colours the program named, or -1 when it gave
    // the colour as red, green and blue.
    int paletteIndex() const {
        if ((m_rgba >> 24) != kPaletteTag) return ansiIndex();
        // The grey ramp is 8, 18, ... 238; every cube level ends in 0 or 5.
        const int r = qRed(m_rgba);
        if (r % 10 == 8) return 232 + (r - 8) / 10;
        const auto level = [](int v) { return v ? (v - 55) / 40 : 0; };
        return 16 + 36 * level(r) + 6 * level(qGreen(m_rgba)) + level(qBlue(m_rgba));
    }
    // Which of the 16 ANSI colours this is, or -1.
    int ansiIndex() const {
        const int tag = static_cast<int>(m_rgba >> 24);
        return tag >= 1 && tag <= 16 ? tag - 1 : -1;
    }
    // The same colour from the same source; == compares what is drawn.
    bool identical(CellColor o) const { return m_rgba == o.m_rgba; }
    CellColor(const QColor &c)  // NOLINT(google-explicit-constructor,misc-explicit-constructor) — drop-in for QColor
        : m_rgba(c.isValid() ? encode(c.rgba()) : kUnset) {}
    operator QColor() const {  // NOLINT(google-explicit-constructor,misc-explicit-constructor)
        return isValid() ? QColor::fromRgba(rgba()) : QColor();
    }
    bool isValid() const { return m_rgba != kUnset; }
    // A valid colour's QColor round trip returns the same value (8-bit channels
    // scale by 257 and back), so skip it: the session save calls this twice
    // per cell (ANTS-7323).
    QRgb rgba() const {
        if (!isValid()) return QColor().rgba();
        return hasTag(m_rgba) ? m_rgba | 0xff000000u : m_rgba;
    }
    friend bool operator==(CellColor a, CellColor b) {
        return a.m_rgba == b.m_rgba
            || (a.isValid() && b.isValid() && a.rgba() == b.rgba());
    }
    friend bool operator!=(CellColor a, CellColor b) { return !(a == b); }
    // Exact matches for a QColor operand, so older compilers do not find
    // CellColor == QColor ambiguous (the Qt 6.2 floor build did).
    friend bool operator==(CellColor a, const QColor &b) { return a == CellColor(b); }
    friend bool operator!=(CellColor a, const QColor &b) { return a != CellColor(b); }

private:
    // "Unset" is one fully transparent value. A real colour equal to it is
    // stored as transparent black instead; both draw as nothing. One whose
    // alpha is a tag (only a damaged saved session has one) is opaque.
    static constexpr QRgb kUnset = 0x00010203u;
    static constexpr QRgb kPaletteTag = 17;
    static constexpr bool hasTag(QRgb v) { return (v >> 24) >= 1 && (v >> 24) <= kPaletteTag; }
    static constexpr QRgb encode(QRgb v) {
        if (v == kUnset) return 0u;
        return hasTag(v) ? v | 0xff000000u : v;
    }
    QRgb m_rgba = kUnset;
};

struct CellAttrs {
    CellColor fg;
    CellColor bg;
    CellColor underlineColor;  // CSI 58;2;r;g;b m — invalid means use fg
    bool bold = false;
    bool italic = false;
    bool underline = false;
    UnderlineStyle underlineStyle = UnderlineStyle::None;
    bool inverse = false;
    bool dim = false;
    bool strikethrough = false;
};

struct Cell {
    uint32_t codepoint = ' ';
    CellAttrs attrs;
    bool isWideChar = false;     // true if this cell is a double-width character
    bool isWideCont = false;     // true if this cell is the continuation of a wide char
};

// ANTS-6395 — a line's combining characters, col -> codepoints. Most lines
// have none, so the map lives behind a pointer: an empty table costs 8 bytes
// where an unordered_map header costs 56 on every line. Copying deep-copies,
// so TermLine stays copyable. view() is the map, or a shared empty one.
class CombiningMap {
public:
    using Map = std::unordered_map<int, std::vector<uint32_t>>;

    CombiningMap() = default;
    CombiningMap(const CombiningMap &o) : m_map(cloneOf(o)) {}
    CombiningMap &operator=(const CombiningMap &o) {
        if (this != &o) m_map = cloneOf(o);
        return *this;
    }
    CombiningMap(CombiningMap &&) noexcept = default;
    CombiningMap &operator=(CombiningMap &&) noexcept = default;
    // Takes a whole map, keeping nothing allocated when it is empty.
    CombiningMap &operator=(Map &&m) {
        m_map = m.empty() ? nullptr : std::make_unique<Map>(std::move(m));
        return *this;
    }

    bool empty() const { return !m_map || m_map->empty(); }
    const Map &view() const {
        static const Map s_empty;
        return m_map ? *m_map : s_empty;
    }
    Map::const_iterator begin() const { return view().begin(); }
    Map::const_iterator end() const { return view().end(); }
    // The map itself, allocated on first use — for edits view() cannot make.
    Map &ensure() {
        if (!m_map) m_map = std::make_unique<Map>();
        return *m_map;
    }
    std::vector<uint32_t> &operator[](int col) { return ensure()[col]; }
    void emplace(int col, const std::vector<uint32_t> &cps) { ensure().emplace(col, cps); }
    void erase(int col) {
        if (!m_map) return;
        m_map->erase(col);
        if (m_map->empty()) m_map.reset();
    }
    void clear() { m_map.reset(); }

private:
    static std::unique_ptr<Map> cloneOf(const CombiningMap &o) {
        return o.empty() ? nullptr : std::make_unique<Map>(*o.m_map);
    }
    std::unique_ptr<Map> m_map;
};

// One line's text, padded to `cols` (ANTS-6891): a cell past the stored
// cells, or holding codepoint 0, reads as a space, and a cell's combining
// characters follow it. TerminalWidget::lineText's history path and the
// scrollback exporter build lines through this. ANTS-2000: search builds
// every history line on every query, so it writes through a pointer into a
// buffer sized for the worst case (two units a codepoint) and trims once.
// The space for a wide character's second cell keeps columns lined up;
// `skipWideCont` leaves it out, for text that leaves the terminal.
inline QString cellLineText(const std::vector<Cell> &cells,
                            const CombiningMap::Map &combining, int cols,
                            bool skipWideCont = false) {
    cols = std::max(cols, 0);
    const int stored = std::min(cols, static_cast<int>(cells.size()));
    qsizetype capacity = qsizetype(cols) * 2;
    for (const auto &entry : combining)
        capacity += qsizetype(entry.second.size()) * 2;
    QString text;
    text.resize(capacity);
    const char16_t *const begin = reinterpret_cast<char16_t *>(text.data());
    char16_t *out = reinterpret_cast<char16_t *>(text.data());
    for (int c = 0; c < cols; ++c) {
        if (skipWideCont && c < stored && cells[c].isWideCont) continue;
        uint32_t cp = c < stored ? cells[c].codepoint : ' ';
        if (cp == 0) cp = ' ';
        out = Utf16::put(out, cp);
        if (!combining.empty()) {
            auto it = combining.find(c);
            if (it != combining.end())
                for (uint32_t combCp : it->second)
                    out = Utf16::put(out, combCp);
        }
    }
    text.resize(out - begin);
    return text;
}

// OSC 8 hyperlink span stored per-line
struct HyperlinkSpan {
    int startCol = 0;
    int endCol = 0;
    std::string uri;
    std::string id;  // optional link id for grouping
};

// ANTS-6177 — a screen line's OSC 8 spans, held on the line so they move
// with it. Behind a pointer for CombiningMap's reason: most lines have none.
// A scrollback line holds none; TerminalGrid::m_scrollbackHyperlinks does.
class HyperlinkList {
public:
    using Spans = std::vector<HyperlinkSpan>;

    HyperlinkList() = default;
    HyperlinkList(const HyperlinkList &o) : m_spans(cloneOf(o)) {}
    HyperlinkList &operator=(const HyperlinkList &o) {
        if (this != &o) m_spans = cloneOf(o);
        return *this;
    }
    HyperlinkList(HyperlinkList &&) noexcept = default;
    HyperlinkList &operator=(HyperlinkList &&) noexcept = default;

    bool empty() const { return !m_spans || m_spans->empty(); }
    const Spans &view() const {
        static const Spans s_empty;
        return m_spans ? *m_spans : s_empty;
    }
    void push_back(HyperlinkSpan &&s) {
        if (!m_spans) m_spans = std::make_unique<Spans>();
        m_spans->push_back(std::move(s));
    }
    // Drops every span that covers any column in [startCol, endCol).
    void dropOverlapping(int startCol, int endCol) {
        if (!m_spans) return;
        std::erase_if(*m_spans, [startCol, endCol](const HyperlinkSpan &sp) {
            return sp.startCol < endCol && sp.endCol >= startCol;
        });
        if (m_spans->empty()) m_spans.reset();
    }
    // For a character insert or delete at `fromCol`: moves every span that
    // starts there or later by `delta` columns and drops one the edit
    // splits. A span pushed off the row's `cols` is dropped, one pushed
    // partly off is clipped.
    void shiftFrom(int fromCol, int delta, int cols) {
        if (!m_spans) return;
        std::erase_if(*m_spans, [fromCol](const HyperlinkSpan &sp) {
            return sp.startCol < fromCol && sp.endCol >= fromCol;
        });
        for (HyperlinkSpan &sp : *m_spans) {
            if (sp.startCol < fromCol) continue;
            sp.startCol += delta;
            sp.endCol = std::min(sp.endCol + delta, cols - 1);
        }
        std::erase_if(*m_spans, [cols](const HyperlinkSpan &sp) {
            return sp.startCol >= cols || sp.endCol < sp.startCol;
        });
        if (m_spans->empty()) m_spans.reset();
    }
    // Moves the spans out, leaving the list empty.
    Spans take() {
        Spans out = m_spans ? std::move(*m_spans) : Spans{};
        m_spans.reset();
        return out;
    }
    void clear() { m_spans.reset(); }

private:
    static std::unique_ptr<Spans> cloneOf(const HyperlinkList &o) {
        return o.empty() ? nullptr : std::make_unique<Spans>(*o.m_spans);
    }
    std::unique_ptr<Spans> m_spans;
};

// A line stored in scrollback or screen, with wrap metadata
struct TermLine {
    std::vector<Cell> cells;
    bool softWrapped = false; // true if line was wrapped at right edge (not \n)
    // Dirty bit — set whenever this line's cells mutate. Consumers (span caches,
    // future partial-repaint paths) read + clear it to skip re-work on clean
    // lines. Scoped to screen lines only; scrollback is treated as immutable
    // once pushed.
    bool dirty = true;
    // Combining characters: col -> list of combining codepoints.
    CombiningMap combining;
    HyperlinkList hyperlinks;
};

// OSC 9;4 progress state (ConEmu / Microsoft Terminal convention)
// Spec: https://learn.microsoft.com/en-us/windows/terminal/tutorials/progress-bar-sequences
enum class ProgressState : uint8_t {
    None = 0,           // state 0: remove progress
    Normal = 1,         // state 1: progress value (blue bar)
    Error = 2,          // state 2: error state (red bar)
    Indeterminate = 3,  // state 3: indeterminate (animated bar)
    Warning = 4,        // state 4: paused / warning (yellow bar)
};

// ANTS-7203 — a Kitty virtual placement (U=1): the box of cells an image's
// Unicode placeholder cells draw it into. A size of 0 was not given.
struct KittyVirtualPlacement {
    uint32_t placementId = 0;
    int cols = 0;
    int rows = 0;
};

// Inline image placed in the terminal
struct InlineImage {
    // Which display-protocol produced this image. Used by the Kitty
    // graphics protocol's "delete all" action (a=d,d=a) which must
    // only clear Kitty-protocol entries — clearing Sixel / iTerm2
    // cross-protocol would let a hostile PTY frame erase visual
    // context across protocols (ANTS-1166).
    enum class Origin : quint8 { Kitty, Sixel, ITerm2 };

    QImage image;
    int row = 0;        // screen row where image starts; below 0 once it scrolls up
    int col = 0;        // column where image starts
    int cellWidth = 0;  // width in cells (or pixels if pixelSized)
    int cellHeight = 0; // height in cells (or pixels if pixelSized)
    bool pixelSized = false; // true for Sixel/Kitty (dimensions are pixels, not cells)
    Origin origin = Origin::ITerm2;
    uint32_t kittyId = 0;  // a Kitty placement's image id (`i=`), 0 if none
    uint32_t kittyPlacement = 0;  // its placement id (`p=`), 0 if none
    int kittyZ = 0;               // its z-index (`z=`)
};

// Shell integration (OSC 133) prompt region
struct PromptRegion {
    int startLine = 0;   // global line (scrollback + screen)
    int endLine = 0;
    bool hasOutput = false;
    qint64 commandStartMs = 0;  // epoch ms at B while typing, then at C for execution
    qint64 commandEndMs = 0;    // epoch ms when command ended (OSC 133 D)
    bool folded = false;        // whether output is collapsed
    int exitCode = 0;           // parsed from OSC 133 D (0.7.0). Only meaningful when exitCodeKnown.
    bool exitCodeKnown = false; // ANTS-7083 — D carried a readable code; a bare D is "unknown".
    int commandStartCol = 0;    // cursor column at OSC 133 B fire — lets UI extract command text from the prompt line (0.7.0).
    int outputStartLine = -1;   // global line at OSC 133 C — where command output begins, -1 if unset (0.7.0).
    quint64 id = 0;             // ANTS-5078 — unique per grid, from 1; stable while the region lives.
    // ANTS-6107 — the command typed at this prompt, recorded at OSC 133 C, so
    // nothing the command prints or erases can change it. Empty when the
    // markers do not show what was typed; re-run sends this to the shell.
    QString commandText{};
    // ANTS-8037 — the signed prompt id A carried, and whether commandText is
    // the text this tab's own shell sent with C: A carried this tab's id and a
    // prompt id not used before, the first C the same id and a cmd=, and D the same id.
    std::string promptId{};
    bool fromTabShell = false;
};

// Represents the terminal screen buffer and handles all actions from the parser.
// One per tab, so field order follows meaning, not size (ANTS-5454).
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding)
class TerminalGrid {
public:
    // Per-image dimension cap shared by every image-intake path
    // (Sixel, Kitty graphics, iTerm2 OSC 1337, and the
    // background-image setter in TerminalWidget). Exposed so non-grid
    // callers don't drift to a different literal. ANTS-1169.
    static constexpr int MAX_IMAGE_DIM = 4096;

    TerminalGrid(int rows, int cols);

    // ANTS-3792 — handlePrint() measures glyph width with wcwidth(), which
    // answers from LC_CTYPE: under C/POSIX it calls CJK and combining marks
    // unprintable. Switches LC_CTYPE to a UTF-8 locale when it is not one
    // already. Call after QApplication is constructed, which resets the
    // locale from the environment. Returns whether LC_CTYPE is UTF-8 after.
    static bool ensureUtf8CType();

    // ANTS-1061 — `predecoded` is the image VtStream's parse worker already
    // decoded from this action's payload, or null. The image handlers use it
    // when it matches the text they would decode, and decode it themselves
    // otherwise, so passing null is always correct, only slower.
    void processAction(const VtAction &action,
                       const PredecodedImage *predecoded = nullptr);
    // `lines`, when given, holds global lines: each comes back as the line its
    // text is on afterwards, or -1 when that text left the scrollback.
    void resize(int rows, int cols, std::vector<int> *lines = nullptr);

    int rows() const { return m_rows; }
    int cols() const { return m_cols; }
    int cursorRow() const { return m_cursorRow; }
    int cursorCol() const { return m_cursorCol; }
    bool cursorVisible() const { return m_cursorVisible; }
    // ANTS-1196 — origin mode + autoWrap accessors expose state needed
    // for the DECSTR (soft reset) feature test. Single-thread reads
    // from GUI-thread paint and from the parse-worker, both pointer-
    // sized loads, no atomicity concern.
    bool originMode() const { return m_originMode; }
    // LNM: a line feed also returns the cursor to column 1, and the Return key
    // sends CR LF.
    bool newLineMode() const { return m_newLineMode; }
    bool autoWrap() const { return m_autoWrap; }
    bool bracketedPaste() const { return m_bracketedPaste; }
    CursorShape cursorShape() const { return m_cursorShape; }
    bool cursorBlink() const {
        return m_cursorShape == CursorShape::BlinkBlock ||
               m_cursorShape == CursorShape::BlinkBlock1 ||
               m_cursorShape == CursorShape::BlinkUnderline ||
               m_cursorShape == CursorShape::BlinkBar;
    }
    bool applicationKeypad() const { return m_applicationKeypad; }
    bool applicationCursorKeys() const { return m_applicationCursorKeys; }
    int lastExitCode() const { return m_lastExitCode; }
    bool lastExitCodeKnown() const { return m_lastExitCodeKnown; }  // ANTS-7083
    // Between OSC 133 C and D: the shell said a command started and not yet ended.
    bool commandRunning() const { return m_shellIntegState == 'C'; }
    int commandOutputStartLine() const {
        applyPromptRegionShift();
        return m_commandOutputStart;
    }

    // DECSTBM scroll region — 0-indexed, both inclusive. Defaults to
    // [0, rows()-1] (full screen). Exposed for diagnostics + tests
    // that pin DECSTBM behaviour (ANTS-1187 — long-running output not
    // reaching the bottom row symptom). altScreenActive() already
    // exposed below (legacy alt-screen accessor).
    int scrollTop() const { return m_scrollTop; }
    int scrollBottom() const { return m_scrollBottom; }

    // ANTS-1187 — user escape hatch for stuck DECSTBM. A prior
    // process (claude-code's status footer, ncurses TUI, alt-screen
    // app that crashed without restoring) can leave a non-default
    // DECSTBM region that subsequent plain output is constrained
    // by, producing the "output piles in the middle, bottom rows
    // blank" symptom. By xterm contract this only clears on RIS,
    // DECSTR, DECSTBM-with-no-params, or window resize that drops
    // the prior bottom — none of which the user can easily trigger.
    // This method resets the scroll region to full-screen on both
    // main and alt without touching grid contents, attributes, or
    // modes — the least-destructive recovery. Wired into the
    // Tools → Reset Scroll Region menu action.
    void resetScrollRegion();

    const Cell &cellAt(int row, int col) const;
    const QString &windowTitle() const { return m_windowTitle; }

    // Scrollback
    int scrollbackSize() const { return static_cast<int>(m_scrollback.size()); }
    // Drops every scrollback line, as CSI 3J does; the screen is kept.
    void clearScrollback();
    const std::vector<Cell> &scrollbackLine(int index) const { return m_scrollback[index].cells; }
    const std::vector<Cell> &screenRowCells(int row) const { return m_screenLines[row].cells; }
    bool scrollbackLineWrapped(int index) const { return m_scrollback[index].softWrapped; }
    // The main screen's rows and cursor, also while a full-screen program
    // shows the alternate one.
    const TermLine &mainScreenLine(int row) const {
        return m_altScreenActive ? m_savedMainScreen[row] : m_screenLines[row];
    }
    int mainCursorRow() const { return m_altScreenActive ? m_savedMainCursorRow : m_cursorRow; }
    int mainCursorCol() const { return m_altScreenActive ? m_savedMainCursorCol : m_cursorCol; }
    // How many of a row's cells hold anything: all but its plain-blank tail,
    // or every cell of a soft-wrapped row.
    int usedCells(const TermLine &line) const;
    bool screenLineWrapped(int row) const { return m_screenLines[std::clamp(row, 0, m_rows - 1)].softWrapped; }
    // Monotonic counter of lines ever pushed into scrollback — unlike scrollbackSize()
    // it keeps incrementing after the buffer hits m_maxScrollback (where a push pops a
    // stale line off the front). Scroll-anchor math must diff this, not the size, or
    // the viewport drifts by one content-line per push once the buffer is full.
    uint64_t scrollbackPushed() const { return m_scrollbackPushed; }

    // ANTS-5030 — monotonic counter bumped by every path that can mutate
    // what the session blob records. The bump sits at the INGRESS, not at
    // the individual writes: processAction is the one door every
    // PTY-driven mutation comes through, and many of those writes reach
    // m_screenLines directly rather than via cell(), so per-write bumping
    // would miss them and rot as new writes are added. The restore and
    // host-driven entries (resize, setMaxScrollback, applyRowAttrs, the
    // session-restore setters) bump for the same reason.
    //
    // Conservative by design: an action that mutates nothing, such as a
    // cursor-position report, still bumps. Over-counting costs one
    // redundant save; under-counting drops a save the user needed. An
    // idle tab runs none of these paths at all, which is the case this
    // exists to skip.
    //
    // Not a substitute for the per-line dirty flags: those gate the span
    // caches, while the paint loop redraws every visible row regardless.
    uint64_t contentRevision() const { return m_contentRevision; }

    // Configurable scrollback limit
    void setMaxScrollback(int lines);
    int maxScrollback() const { return m_maxScrollback; }
    // ANTS-4534 — the memory cap beside the line cap: once the scrollback's
    // cell storage passes it, the oldest lines go. Clamped to [16, 65536] MiB.
    void setMaxScrollbackMib(int mib);
    int maxScrollbackMib() const { return m_maxScrollbackMib; }
    // Cell storage the scrollback holds: sizeof(Cell) per stored cell.
    qint64 scrollbackBytes() const { return m_scrollbackBytes; }

    // Default colors (set by theme) -- recolors existing cells
    void setDefaultFg(const QColor &c);
    void setDefaultBg(const QColor &c);
    // ANTS-7329 — both at once, in one walk of the stored cells.
    void setDefaultColours(const QColor &fg, const QColor &bg);
    // ANTS-8013 — those and the theme's 16 ANSI colours, in the same walk.
    // `copied` is rows of cells the caller holds a copy of, recoloured too.
    void setThemeColours(const QColor &fg, const QColor &bg, const QColor (&ansi)[16],
                         std::vector<std::vector<Cell>> *copied = nullptr);
    QColor defaultFg() const { return m_defaultFg; }
    QColor defaultBg() const { return m_defaultBg; }

    // Inline images
    const std::vector<InlineImage> &inlineImages() const { return m_inlineImages; }
    // ANTS-7034 — the widget's cell size in pixels, so a Kitty delete by
    // position knows which cells a pixel-sized image covers. Until it is set,
    // such an image covers its first cell only.
    void setCellPixelSize(int width, int height) {
        m_cellPixelWidth = width;
        m_cellPixelHeight = height;
    }
    // ANTS-7203 — what Kitty Unicode placeholder cells draw. The stored
    // image `id`, or null.
    const QImage *kittyImage(uint32_t id) const;
    // Image `imageId`'s virtual placement `placementId`, or its newest one
    // when `placementId` is 0. Null when there is none.
    const KittyVirtualPlacement *kittyVirtualPlacement(uint32_t imageId,
                                                       uint32_t placementId) const;
    // Changes whenever a Kitty image or virtual placement does, so the widget
    // repaints placeholder cells whose text did not change.
    uint64_t kittyGeneration() const { return m_kittyGeneration; }

    // Response callback (DA, DSR, CPR replies sent back to PTY)
    using ResponseCallback = std::function<void(const std::string &)>;
    void setResponseCallback(ResponseCallback cb);
    // Send a response directly (used for unsolicited reports like color scheme change)
    void sendResponse(const std::string &data) { if (m_responseCallback) m_responseCallback(data); }

    // Clipboard callback (OSC 52 set-clipboard). ANTS-1739 — kept on a
    // SEPARATE channel from the PTY ResponseCallback so untrusted
    // clipboard payloads can never reach the PTY write path. Pre-fix
    // the bytes were muxed through m_responseCallback behind a
    // "\0OSC52:" sentinel; a refactor/headless wiring that pointed the
    // response callback at a raw PTY write would have turned clipboard
    // content into shell injection. selChar is 'c' (system clipboard)
    // or 'p' (primary/X11 selection).
    using ClipboardCallback =
        std::function<void(const std::string &data, char selChar)>;
    void setClipboardCallback(ClipboardCallback cb) {
        m_clipboardCallback = std::move(cb);
    }

    // Bell callback (invoked on BEL character)
    using BellCallback = std::function<void()>;
    void setBellCallback(BellCallback cb) { m_bellCallback = std::move(cb); }

    // ANTS-7219 — each picture sent over the Kitty protocol, with the sender's
    // id for it, or 0.
    using KittyPictureCallback = std::function<void(uint32_t id, const QImage &picture)>;
    void setKittyPictureCallback(KittyPictureCallback cb) { m_kittyPictureCallback = std::move(cb); }

    // Combining character access per line (bounds-checked)
    const std::unordered_map<int, std::vector<uint32_t>> &screenCombining(int row) const {
        static const std::unordered_map<int, std::vector<uint32_t>> s_empty;
        if (row < 0 || row >= m_rows) return s_empty;
        return m_screenLines[row].combining.view();
    }
    const std::unordered_map<int, std::vector<uint32_t>> &scrollbackCombining(int idx) const {
        static const std::unordered_map<int, std::vector<uint32_t>> s_empty;
        if (idx < 0 || idx >= static_cast<int>(m_scrollback.size())) return s_empty;
        return m_scrollback[idx].combining.view();
    }

    // Mouse reporting modes
    bool mouseButtonMode() const { return m_mouseButtonMode; }
    bool mouseMotionMode() const { return m_mouseMotionMode; }
    bool mouseAnyMode() const { return m_mouseAnyMode; }
    bool mouseSgrMode() const { return m_mouseSgrMode; }

    // Focus reporting
    bool focusReporting() const { return m_focusReporting; }

    // Synchronized output
    bool synchronizedOutput() const { return m_synchronizedOutput; }
    // ANTS-1200 — force-clear the DEC mode 2026 BSU/ESU latch from
    // outside the grid. Called by the widget's sync-output safety
    // timer when a BSU has held for >500 ms with no ESU; without
    // this, the next batch's pre-scan re-arms `m_syncOutputActive`
    // (because the grid latch is still set) and the timer fires
    // again ad infinitum, producing a 500-ms flicker loop.
    void forceClearSynchronizedOutput() { m_synchronizedOutput = false; }

    // Alt screen active (vim, htop, etc.)
    bool altScreenActive() const { return m_altScreenActive; }

    // The TerminalWidget suspends the post-full-clear doubling guard
    // (suppressForDoublingGuard in the scroll path) while the user is
    // scrolled up into history, so every line that scrolls off the top still
    // reaches scrollback and none is dropped from under the reader. Grid
    // semantics are otherwise unchanged.
    void setDoublingGuardSuspended(bool suspended) { m_doublingGuardSuspended = suspended; }
    bool doublingGuardSuspended() const { return m_doublingGuardSuspended; }
    // Widens the repaint window so a test does not depend on the clock.
    void setCsiClearRedrawWindowMsForTest(qint64 ms) { m_csiClearRedrawWindowMs = ms; }

    // Kitty keyboard protocol
    int kittyKeyFlags() const { return m_kittyKeyFlags; }

    // Color palette update notifications (CSI ? 2031)
    bool colorSchemeNotify() const { return m_colorSchemeNotify; }

    // ANTS-7239 — OSC 22: the mouse pointer shape the program asked for.
    // nullopt is the terminal's own pointer. RIS and OSC 133 A clear it.
    std::optional<Qt::CursorShape> pointerShape() const { return m_pointerShape; }
    // A CSS or X11 cursor name as a Qt shape; nullopt for a name not known.
    static std::optional<Qt::CursorShape> pointerShapeFromName(std::string_view name);

    // Desktop notification callback (OSC 9/777)
    using NotifyCallback = std::function<void(const QString &title, const QString &body)>;
    void setNotifyCallback(NotifyCallback cb) { m_notifyCallback = std::move(cb); }

    // Per-row completion callback (0.6.13). Fires from newLine() BEFORE the
    // actual cursor/scroll motion, so the callback sees the screen row that
    // the cursor was leaving (and any mutation it applies via
    // applyRowAttrs / addRowHyperlink lands on the right row before that
    // row may be pushed to scrollback). Used by TerminalWidget to run the
    // grid-mutation trigger rules (highlight_line, highlight_text,
    // make_hyperlink) on the just-completed line. Passes the screen row
    // index; the widget computes the global line as needed.
    using LineCompletionCallback = std::function<void(int screenRow)>;
    void setLineCompletionCallback(LineCompletionCallback cb) {
        m_lineCompletionCallback = std::move(cb);
    }

    // Grid mutation helpers for trigger actions (0.6.13).
    // Override fg/bg attrs for cols [startCol..endCol] (inclusive) on screen
    // `row`. A default-constructed (invalid) QColor means "leave unchanged"
    // — so callers can set fg only, bg only, or both.
    void applyRowAttrs(int row, int startCol, int endCol,
                       const QColor &fg, const QColor &bg);
    // Push an OSC 8-equivalent hyperlink span onto screen `row`.
    void addRowHyperlink(int row, int startCol, int endCol, const QString &uri);

    // Progress reporting callback (OSC 9;4 / ConEmu)
    using ProgressCallback = std::function<void(ProgressState state, int percent)>;
    void setProgressCallback(ProgressCallback cb) { m_progressCallback = std::move(cb); }
    ProgressState progressState() const { return m_progressState; }
    int progressValue() const { return m_progressValue; }

    // ANTS-8107 — what programs say they are doing (OSC 7501). While there is
    // any, it decides the progress strip and OSC 9;4 is not read.
    const ProgramStatusBook &programStatus() const { return m_programStatus; }
    void setProgramStatusCallback(std::function<void()> cb) { m_programStatusCallback = std::move(cb); }
    void endProgram() { if (m_programStatus.endProgram()) noteProgramStatus(); }
    void markProgramStatusSeen() { if (m_programStatus.markSeen()) noteProgramStatus(); }

    // Command-finished callback (OSC 133 D). Fires once per shell-emitted
    // command end with the parsed exit code and wall-clock duration in ms
    // (computed from the matching B marker; 0 if no B was seen).
    using CommandFinishedCallback = std::function<void(int exitCode, qint64 durationMs)>;
    void setCommandFinishedCallback(CommandFinishedCallback cb) { m_commandFinishedCallback = std::move(cb); }

    // User-var callback (iTerm2 OSC 1337;SetUserVar=NAME=<base64-value>).
    // Decoded value is forwarded as UTF-8 — non-UTF-8 payloads decode best-
    // effort. Fires once per `SetUserVar=` directive; duplicate sets fire
    // again so the consumer can react to value changes.
    using UserVarCallback = std::function<void(const QString &name, const QString &value)>;
    void setUserVarCallback(UserVarCallback cb) { m_userVarCallback = std::move(cb); }

    // OSC 133 HMAC forgery callback (0.7.0 shell-integration HMAC item).
    // Fires the first time per cooldown window that an OSC 133 marker arrives
    // with a missing or invalid `ahmac=` param while the verifier is active
    // (see m_osc133Key). Lets the UI surface a status-bar warning so the user
    // notices a process running inside the terminal trying to forge prompt
    // markers. `count` is the running total since process start (monotonic).
    using Osc133ForgeryCallback = std::function<void(int count)>;
    void setOsc133ForgeryCallback(Osc133ForgeryCallback cb) { m_osc133ForgeryCallback = std::move(cb); }
    // ANTS-4272 — every OSC 133 marker that passed verifyOsc133Hmac, after
    // its state change. `exitCode` is meaningful for 'D' only.
    using PromptMarkerCallback = std::function<void(char marker, int exitCode)>;
    void setPromptMarkerCallback(PromptMarkerCallback cb) { m_promptMarkerCallback = std::move(cb); }
    int osc133ForgeryCount() const { return m_osc133ForgeryCount; }
    // ANTS-8037 — set before the tab's shell starts; survives a reset.
    void setOsc133TabId(const QByteArray &id) { m_osc133TabId = id.toStdString(); }
    bool osc133HmacEnforced() const { return !m_osc133Key.isEmpty(); }
    // Test-only entry point: override the key read at construction (the key
    // file, else the env var). Production code never calls this.
    void setOsc133KeyForTest(const QByteArray &key) { m_osc133Key = key; }

    // OSC 8 hyperlinks (per screen line)
    const std::vector<HyperlinkSpan> &screenHyperlinks(int row) const;
    const std::vector<HyperlinkSpan> &scrollbackHyperlinks(int idx) const;
    // How many scrollback lines have a stored span list (ANTS-5204).
    int scrollbackHyperlinkEntryCount() const {
        return static_cast<int>(m_scrollbackHyperlinks.size());
    }

    // Test-only: current size of the Kitty APC chunk-accumulation buffer.
    // Locked by tests/features/osc8_apc_memory_caps to confirm
    // MAX_KITTY_CHUNK_BYTES drops stale frames on cap breach.
    size_t kittyChunkBufferSizeForTest() const { return m_kittyChunkBuffer.size(); }
    // Test-only: decoded image bytes charged against the per-terminal cap,
    // and whether a budget already at `used` bytes would admit `bytes`.
    size_t imageBytesUsedForTest() const { return m_imageBudget.used; }
    static bool imageBudgetCanFitForTest(size_t used, size_t bytes) {
        ImageBudget b;
        b.used = used;
        return b.canFit(bytes);
    }
    static constexpr size_t imageBudgetMaxBytesForTest() { return ImageBudget::MAX_BYTES; }

    // OSC 8 URI: real URLs are <2 KiB (browsers/servers cap similarly).
    // A hostile program could otherwise emit a ~10 MB URI (bounded only
    // by the VT parser's per-OSC cap) per open-close pair, then copy it
    // into every row-span and into scrollback — N rows × ~10 MB = tens
    // of GB. Reject the open entirely when the URI exceeds this cap;
    // following text prints unlinked. Aligns with the scheme-allowlist
    // drop path.
    static constexpr size_t MAX_OSC8_URI_BYTES = 2048;
    // Kitty APC chunked-transmission buffer: a single image chunked
    // across frames with `m=1` accumulates into m_kittyChunkBuffer until
    // `m=0`. Without a cap an attacker can keep sending `m=1` chunks
    // forever and exhaust RAM before the image budget (which runs after
    // the final chunk) gets a say. The final decode refuses more than
    // inlineimage::kMaxKittyB64Bytes of base64 anyway, so this cap only
    // bounds staging. Past it we drop the buffer and reset chunk state; a
    // later `m=0` frame is then processed on its own, as if no chunks
    // came before it.
    static constexpr size_t MAX_KITTY_CHUNK_BYTES = 32ULL * 1024ULL * 1024ULL;

    // Shell integration (OSC 133). ANTS-5029 — both accessors apply any
    // pending eviction shift first, so a region's line numbers always match
    // the scrollback as it is now.
    const std::vector<PromptRegion> &promptRegions() const {
        applyPromptRegionShift();
        return m_promptRegions;
    }
    std::vector<PromptRegion> &promptRegions() {
        applyPromptRegionShift();
        return m_promptRegions;
    }
    // ANTS-5078 — index of the region with `id` in promptRegions(), or -1
    // once it has been dropped (the cap, eviction, or the other screen's
    // list). A stored index can name a different region after regions
    // shift; an id cannot.
    int promptRegionIndexById(quint64 id) const;
    // ANTS-7893 — only folded regions need visiting to lay out a view.
    const std::vector<int> &foldedRegions() const {
        if (!m_foldedRegions.empty()) applyPromptRegionShift();
        return m_foldedRegions;
    }
    void toggleRegionFold(int index);
    // The output lines of region `index`, as global lines [first, end):
    // from the OSC 133 C line (or the line after the prompt when C never
    // fired) up to the next region's start, or the grid's end.
    std::pair<int, int> promptRegionOutputLines(int index) const;

    // Session restore: direct access for SessionManager (respects max scrollback)
    void pushScrollbackLine(TermLine &&line) {
        ++m_contentRevision;  // ANTS-5030
        // ANTS-2119 M1 — restore counts as "pushed" too, so a restored session's
        // scrollbackPushed() reflects its scrollback depth (the get_scrollback
        // since_cursor cursor is this counter).
        pushToScrollback(std::move(line));
        trimScrollbackToCap();
    }
    // A row to write into; bumps the content revision (ANTS-5030).
    TermLine &editScreenLine(int row) { ++m_contentRevision; return m_screenLines[row]; }
    const TermLine &screenLine(int row) const { return m_screenLines[row]; }
    void setCursorPosition(int row, int col) { ++m_contentRevision; m_cursorRow = row; m_cursorCol = col; }  // ANTS-5030
    // ANTS-4456 — the one choke point for the window title, so both ways
    // in are bounded: handleOsc's OSC 0/2 ingress, and SessionManager's
    // restore. An OSC title rides VtParser's multi-megabyte accumulator,
    // reaches the window manager and the tab bar, and is written into the
    // session blob — so an uncapped one comes back at every launch until
    // the session is discarded. Capping only the OSC side would leave a
    // blob written by an earlier build free to reintroduce a title no OSC
    // could set any more. 1024 is far past any real title (the sibling
    // OSC 777 notification title caps at 256) and far below a size that
    // costs anything. Contract: tests/features/osc_title_cap/spec.md.
    static constexpr int kMaxWindowTitleChars = 1024;
    void setTitle(const QString &title) {
        ++m_contentRevision;  // ANTS-5030
        m_windowTitle = title.left(kMaxWindowTitleChars);
        // Cutting at a code-unit boundary can split a surrogate pair, and
        // half a pair is not a character — drop it rather than hand an
        // unpaired code unit to the window manager.
        if (!m_windowTitle.isEmpty() && m_windowTitle.back().isHighSurrogate())
            m_windowTitle.chop(1);
    }

    // Move the screen's text into scrollback and leave a blank screen with the
    // cursor at the top, so a restored tab's new shell starts below its old
    // output. Blank rows at the bottom of the screen are dropped.
    void moveScreenToScrollback();

    // Per-line dirty tracking. Callers (span caches, partial-paint paths) can
    // query which screen lines have been mutated since the last render, then
    // clear the flags to acknowledge. Scrollback lines are treated as
    // immutable once pushed and are not tracked.
    bool screenLineDirty(int row) const {
        return (row >= 0 && row < m_rows) ? m_screenLines[row].dirty : false;
    }
    void clearScreenLineDirty(int row) {
        if (row >= 0 && row < m_rows) m_screenLines[row].dirty = false;
    }
    void clearAllScreenDirty() {
        for (auto &line : m_screenLines) line.dirty = false;
    }
    void markScreenDirty(int row) {
        if (row >= 0 && row < m_rows) m_screenLines[row].dirty = true;
    }
    void markAllScreenDirty() {
        for (auto &line : m_screenLines) line.dirty = true;
    }

    // Debug logging — writes SGR/underline state to a log file
    void setDebugLog(bool enabled);
    bool debugLog() const { return m_debugLog; }

private:
    // ANTS-7329 — the constructor body with the OSC 133 key given, so RIS
    // keeps the key it holds without reading the key file again.
    TerminalGrid(int rows, int cols, QByteArray osc133Key);
    // In every stored cell and pen, a foreground of fgFrom becomes the default
    // foreground, a background of bgFrom the default background, and with
    // `ansi` each ANSI colour takes its value from m_ansi.
    void recolourStored(CellColor fgFrom, CellColor bgFrom, bool ansi,
                        std::vector<std::vector<Cell>> *copied = nullptr);
    void handlePrint(uint32_t cp);
    // ANTS-7935 — a coalesced Print run (VtAction::printRun): its ASCII
    // stretches go to handleAsciiPrintRun, each other character to
    // handlePrint.
    void handlePrintRun(const char *data, int len);
    // Fast path for an ASCII stretch of a Print run. Every byte in
    // [data, data+len) is in [0x20..0x7E] (handlePrintRun splits the run
    // there), so width=1, no combining, no UTF-8 decode. Avoids the
    // wcwidth() call and cell() clamping overhead per byte; splits the
    // run into per-row spans so markScreenDirty / combining.erase fire
    // once per row instead of once per byte.
    void handleAsciiPrintRun(const char *data, int len);
    // Zero the stranded mate when a write at [startCol, endCol) splits a
    // wide-char pair at either edge. Must be called BEFORE the write so we
    // can still tell the neighbor's pre-write state. See
    // tests/features/wide_char_overwrite_mate for the contract.
    void breakWidePairsAround(int row, int startCol, int endCol);
    // The two steps handlePrint and handleAsciiPrintRun share. Inline:
    // both run per printed character or run.
    // A wrap is pending and DECAWM is on: soft-wrap to the next line.
    void applyPendingWrap() {
        if (m_wrapNext && m_autoWrap) {
            m_screenLines[m_cursorRow].softWrapped = true;
            m_cursorCol = 0;
            newLine();
            m_wrapNext = false;
        }
    }
    // Before a write at [startCol, endCol): break any wide pair it splits,
    // and drop the links it overprints (ANTS-5076). The active link's own
    // span is pushed only when it closes, so it is not touched here.
    void prepareCellWrite(int row, int startCol, int endCol) {
        breakWidePairsAround(row, startCol, endCol);
        dropHyperlinkSpans(row, startCol, endCol);
    }
    void handleExecute(char ch);
    void handleCsi(const VtAction &a);
    void handleEsc(const VtAction &a);
    void handleOsc(const std::string &payload, bool truncated = false);
    void handleOsc8(const std::string &rest);  // OSC 8 hyperlink open/close
    // handleOsc's families, one function each (ANTS-7086).
    void oscSetTitle(const char *utf8);                     // OSC 0 / 2
    void oscReplyDefaultColour(const std::string &oscNum);  // OSC 10 / 11 / 12 query
    void oscClipboard(const std::string &rest);             // OSC 52
    void oscShellIntegration(const std::string &rest);      // OSC 133
    void oscSetUserVar(const std::string &rest);            // OSC 1337 SetUserVar
    void oscProgress(const std::string &rest);              // OSC 9;4
    void oscNotify(const std::string &text);                // OSC 9
    void oscNotify777(std::string rest);                    // OSC 777
    // resize()'s steps (ANTS-7085). ResizeMap records where each old line
    // lands, so the prompt regions are renumbered once at the end.
    struct ResizeMap;
    struct ResizeRowDest;
    void reflowScrollback(int cols, ResizeMap &map);
    void reflowScreen(std::vector<TermLine> &lines, int &curRow, int &curCol,
                      int rows, int cols, ResizeMap &map,
                      std::vector<ResizeRowDest> *dest);
    std::vector<TermLine> copyScreen(std::vector<TermLine> &lines, int first,
                                     int copyRows, int copyCols,
                                     int rows, int cols) const;
    void resizeLiveScreen(int rows, int cols, ResizeMap &map);
    void resizeSavedMainScreen(int rows, int cols, int oldCols, ResizeMap &map);
    // The Kitty keyboard flags encodeKittyKey implements: 1 (disambiguate) and
    // 8 (every key as an escape code). Only these are stored, so a query never
    // claims one of the others.
    static constexpr int kKittyKeyFlags = 0x09;
    void renumberLines(int rows, const ResizeMap &map, std::vector<int> *lines);
    void handleDcs(const std::string &payload, bool truncated = false);  // Sixel graphics and DECRQSS
    void handleSixel(const std::string &payload);  // terminalgrid_images.cpp, as are the other decoders
    void handleApc(const std::string &payload, bool truncated = false);  // Kitty graphics

    // CSI helpers
    void handleSGR(const std::vector<int> &params, const std::vector<bool> &colonSep = {});
    void setAnsiModes(const std::vector<int> &params, bool on);
    void eraseInDisplay(int mode);
    void eraseInLine(int mode);
    void insertLines(int count);
    void deleteLines(int count);
    void deleteChars(int count);
    void insertBlanks(int count);
    void screenAlignmentPattern();
    void columnModeChanged();
    void scrollUp(int count);
    void scrollDown(int count);
    void setCursorPos(int row, int col);
    void moveCursor(int dRow, int dCol);
    void setScrollRegion(int top, int bottom);
    void saveCursor();
    void restoreCursor();

    // ANTS-1202 — Emit hyperlink spans for the currently-active OSC 8
    // open (m_hyperlinkUri / m_hyperlinkStartRow / m_hyperlinkStartCol).
    // Called from BOTH the close path and the reopen-without-close
    // path so multi-row wrap shape stays correct in both. Pre-fix
    // the reopen path used the legacy single-row emission and re-
    // introduced the bug 0.7.55 was supposed to close (multi-row
    // hyperlinks across the reopen point lost intermediate rows).
    void pushHyperlinkSpansForActive();
    // Forget the active OSC 8 link without emitting its spans.
    void dropActiveHyperlink();
    // ANTS-5076, ANTS-5218 — rows [top, bottom] moved by `delta` (negative is
    // up); an open link's start row moves with its text.
    void moveOpenHyperlinkStart(int top, int bottom, int delta);

    // SGR color parsing helpers
    // Colour `index` (0-255) of the 256-colour palette, under this theme.
    CellColor paletteColour(int index) const {
        return index < 16 ? m_ansi[index] : CellColor::palette(s_palette256[index]);
    }
    // Both return `current` for a colour that cannot be read, so a cut-off
    // sequence changes nothing.
    CellColor parse256Color(const std::vector<int> &params, size_t &i, CellColor current);
    // colonSep added so we can
    // detect the ITU/ECMA-48 colon-RGB form `38:2::r:g:b`. The empty
    // colorspace slot becomes a colon-separated zero param, shifting
    // R/G/B by 1 vs the legacy semicolon form `38;2;r;g;b`.
    CellColor parseRGBColor(const std::vector<int> &params,
                            const std::vector<bool> &colonSep, size_t &i, CellColor current);

    void newLine();
    void carriageReturn();
    void tab();
    void reverseIndex();
    Cell &cell(int row, int col);
    void clearRow(int row, int startCol = 0, int endCol = -1);
    // ANTS-5076 — remove the OSC 8 spans on `row` that cover any column in
    // [startCol, endCol). Called when those cells are cleared or overprinted.
    void dropHyperlinkSpans(int row, int startCol, int endCol);

    // OSC 1337 (iTerm2 inline images)
    void handleOscImage(const std::string &payload);

    int m_rows, m_cols;
    int m_cursorRow = 0, m_cursorCol = 0;
    bool m_cursorVisible = true;
    CellAttrs m_currentAttrs;

    // Screen lines with wrap metadata
    std::vector<TermLine> m_screenLines;
    // Convenience accessor for cell grid (delegates to m_screenLines)
    std::vector<Cell> &screenRow(int row) { return m_screenLines[row].cells; }
    const std::vector<Cell> &screenRow(int row) const { return m_screenLines[row].cells; }

    std::deque<TermLine> m_scrollback;
    int m_maxScrollback = 50000;
    // ANTS-4534 — kept equal to the sum of cellBytes() over m_scrollback by
    // every push, pop, clear and reassignment of it.
    int m_maxScrollbackMib = 256;
    qint64 m_scrollbackBytes = 0;
    static qint64 cellBytes(const TermLine &line) {
        return static_cast<qint64>(line.cells.size()) * static_cast<qint64>(sizeof(Cell));
    }
    // Monotonic — total lines ever pushed (for scroll-anchor drift correction when capped)
    uint64_t m_scrollbackPushed = 0;
    uint64_t m_contentRevision = 0;  // ANTS-5030

    // Free-list of m_cols-sized cell buffers salvaged from discarded rows
    // (scrollback eviction, insertLines/deleteLines erase, scrollDown erase).
    // Recycled into new bottom/top rows on scrollUp/scrollDown/insert/delete,
    // avoiding the per-scroll vector<Cell>(m_cols) heap allocation that
    // dominates the newline_stream hot path. Capped to kFreePoolCap entries
    // so memory stays bounded when scrolls outpace consumption.
    std::vector<std::vector<Cell>> m_freeCellBuffers;
    // ANTS-1362 — was 4 in 0.7.x. Raised to 32 to bridge typical
    // burst paths (24-row `clear`, dmesg flood, tmux split redraw)
    // that previously paid fresh allocations for the rows past 4.
    // The pool is small beside m_scrollback, capped by m_maxScrollbackMib.
    // See docs/specs/ANTS-1362-cell-buffer-free-pool-cap.md.
    static constexpr int kFreePoolCap = 32;
    // Pulls a blanked m_cols-wide cells row from the pool, or allocates fresh.
    std::vector<Cell> takeBlankedCellsRow();
    // Returns a cells buffer to the pool if it's the right size and the pool
    // isn't full. Otherwise discards (letting the vector destruct naturally).
    void returnCellsRow(std::vector<Cell> &&cells);
    // ANTS-6703 — a row as scrollback stores it: a row that ends a line loses
    // its plain-blank tail (see tests/features/scrollback_trim_blank_tails);
    // a soft-wrapped row is kept whole so reflow can rejoin it. The
    // full-width buffer a trimmed row leaves goes back to the row pool.
    TermLine trimmedForScrollback(TermLine &&line);
    void trimScrollbackToCap();
    // Background-Color Erase (BCE): the colour newly-exposed/cleared cells
    // pick up. xterm-compatible — current SGR bg if set, default otherwise.
    // Used by clearRow / insertLines / deleteLines / scrollUp / scrollDown /
    // deleteChars / insertBlanks so `\e[44mCSI L` leaves a blue gap, not
    // default-bg (vim/less/tmux depend on this).
    // ANTS-7405 — the SGR 0 pen: default attributes in the default colours.
    CellAttrs defaultPen() const;
    // ANTS-7405 — the blank an erase leaves: the default pen on eraseBg().
    Cell erasedCell() const;
    QColor eraseBg() const {
        return m_currentAttrs.bg.isValid() ? QColor(m_currentAttrs.bg) : m_defaultBg;
    }

    std::array<CellColor, 16> m_ansi;      // the theme's, else kAnsi16
    QColor m_defaultFg{0xCD, 0xD6, 0xF4};  // Light text
    QColor m_defaultBg{0x1E, 0x1E, 0x2E};  // Dark bg

    // Scroll region (1-based inclusive in VT, stored as 0-based)
    int m_scrollTop = 0;
    int m_scrollBottom = 0; // inclusive last row; the constructor sets m_rows - 1

    // Saved cursor (DECSC / CSI s). Per VT420 spec, DECSC saves not just
    // the cursor position + SGR but also origin mode (DECOM) and auto-wrap
    // (DECAWM); DECRC restores all of them. Required for nested
    // save/restore patterns used by tmux/screen — without it, a program
    // that flips DECOM, scrolls, and DECRCs ends up with the wrong
    // coordinate space active. See tests/features/origin_mode_correctness.
    struct SavedCursor {
        int row = 0, col = 0;
        CellAttrs attrs;
        bool originMode = false;
        bool autoWrap = true;
        bool wrapNext = false;
        uint8_t charsets = 0;   // m_charsets
    };
    SavedCursor m_savedCursor;
    // Each screen has its own: the main one waits here while the alternate
    // screen is up.
    SavedCursor m_mainSavedCursor;

    // Modes
    bool m_originMode = false;
    bool m_autoWrap = true;
    bool m_insertMode = false;  // IRM: a printed character pushes the rest along
    bool m_newLineMode = false;  // LNM: see newLineMode()
    bool m_allowColumnMode = false;  // CSI ? 40 h: see columnModeChanged()
    bool m_wrapNext = false;  // delayed wrap
    // ANTS-8049 — which character sets print ASCII as DEC line drawing
    // (ESC ( 0, ESC ) 0), and which of the two is in use (SO, SI).
    static constexpr uint8_t kG0Lines = 1, kG1Lines = 2, kG1InUse = 4;
    uint8_t m_charsets = 0;
    bool lineDrawing() const {
        return m_charsets & (m_charsets & kG1InUse ? kG1Lines : kG0Lines);
    }
    bool m_bracketedPaste = false;  // CSI ?2004h/l

    // Cursor shape (DECSCUSR)
    CursorShape m_cursorShape = CursorShape::BlinkBlock;

    // Application keypad mode (DECKPAM/DECKPNM)
    bool m_applicationKeypad = false;
    // Application cursor keys (DECCKM, ?1)
    bool m_applicationCursorKeys = false;

    // Tab stops (customizable via HTS/TBC)
    std::vector<bool> m_tabStops;
    // The default stops, every eighth column, from column `from` on; those
    // before it stay as they are.
    void initTabStops(int from);

    // Last command exit code (OSC 133 D)
    int m_lastExitCode = 0;
    bool m_lastExitCodeKnown = false;  // ANTS-7083
    // Global line where command output starts; shifted and re-wrapped with the
    // prompt regions (ANTS-8067).
    mutable int m_commandOutputStart = -1;

    // Mouse reporting modes
    bool m_mouseButtonMode = false;   // ?1000 — report button press/release
    bool m_mouseMotionMode = false;   // ?1002 — report button+motion
    bool m_mouseAnyMode = false;      // ?1003 — report all motion
    bool m_mouseSgrMode = false;      // ?1006 — SGR encoding

    // Focus reporting
    bool m_focusReporting = false;    // ?1004

    // Synchronized output
    bool m_synchronizedOutput = false; // ?2026

    // Color palette update notifications
    bool m_colorSchemeNotify = false; // ?2031

    // Kitty keyboard protocol
    int m_kittyKeyFlags = 0;              // Current enhancement flags
    std::vector<int> m_kittyKeyStack;     // Push/pop stack of flag levels
    // The main screen's flags and stack, held while the alternate screen is
    // up: the protocol gives each screen its own.
    int m_mainKittyKeyFlags = 0;
    std::vector<int> m_mainKittyKeyStack;

    // Desktop notification callback (OSC 9/777)
    NotifyCallback m_notifyCallback;
    std::optional<Qt::CursorShape> m_pointerShape;

    // Line-completion callback (0.6.13, trigger system grid-mutation actions)
    LineCompletionCallback m_lineCompletionCallback;

    // Progress reporting (OSC 9;4)
    ProgressCallback m_progressCallback;
    ProgressState m_progressState = ProgressState::None;
    int m_progressValue = 0;  // 0-100

    // OSC 7501 (ANTS-8107)
    void oscProgramStatus(std::string_view pairs);
    void noteProgramStatus();
    ProgramStatusBook m_programStatus;
    std::function<void()> m_programStatusCallback;

    // Command-finished + user-var callbacks (0.6.9 trigger system bundle).
    // Both are owned-by-grid functions invoked synchronously from the OSC
    // dispatch path; consumers (TerminalWidget) translate to Qt signals.
    CommandFinishedCallback m_commandFinishedCallback;
    UserVarCallback m_userVarCallback;

    // One rolling rate-limit window. roll() starts a fresh window, counters
    // zeroed, once windowMs has passed since startMs.
    struct RateWindow {
        qint64 startMs = 0;
        int count = 0;
        qint64 bytes = 0;  // only the OSC 52 quota counts bytes
        void roll(qint64 now, qint64 windowMs) {
            // A clock set back starts a new window too (ANTS-8067).
            if (now < startMs || now - startMs >= windowMs) {
                startMs = now;
                count = 0;
                bytes = 0;
            }
        }
        // ANTS-7405 — rolls a one-minute window and spends one write of
        // `size` bytes. False, spending nothing, once that would pass
        // maxCount writes or, when maxBytes is set, maxBytes bytes.
        bool takeMinute(qint64 now, int maxCount, qint64 size = 0, qint64 maxBytes = 0) {
            roll(now, 60'000);
            if (count >= maxCount) return false;
            if (maxBytes > 0 && bytes + size > maxBytes) return false;
            ++count;
            bytes += size;
            return true;
        }
    };
    // The per-minute quotas. RIS (ESC c) keeps this struct whole, window
    // starts included, so a stream that resets before each write cannot
    // refill a budget (ANTS-5033, ANTS-5122): a quota added here survives
    // RIS with no further edit.
    struct MinuteQuotas {
        // OSC 52 clipboard writes: 32/min and 1 MB/min, independent of the
        // 1 MB per-string cap.
        RateWindow osc52;
        // ANTS-5033 — desktop notifications, one budget shared by OSC 9 and
        // OSC 777. Each can start a notify-send process.
        RateWindow notify;
        // OSC 1337 SetUserVar writes. Each value is already capped at 4 KiB;
        // this bounds spam. ANTS-1655.
        RateWindow userVar;
    };
    MinuteQuotas m_quotas;
    static constexpr int OSC52_MAX_WRITES_PER_MIN = 32;
    static constexpr qint64 OSC52_MAX_BYTES_PER_MIN = 1 * 1024 * 1024;
    static constexpr int NOTIFY_MAX_PER_MIN = 10;
    static constexpr int USERVAR_MAX_WRITES_PER_MIN = 64;
    bool takeNotifyQuota();
    void setPointerShapeFromOsc(std::string_view spec);

    // ANTS-2192 — query-response amplification cap (see
    // QUERY_RESP_MAX_PER_SEC). Rolling 1 s window. Every DA/CPR/DSR/DECRQSS/
    // colour/Kitty reply funnels through sendQueryResponse(), which drops
    // silently once the per-second budget is spent so a streamed query can't
    // force unbounded PTY writes. RIS keeps it, as it does m_quotas.
    RateWindow m_queryRespQuota;
    static constexpr int QUERY_RESP_MAX_PER_SEC = 256;
    void sendQueryResponse(const std::string &data);

    // Response callback. Every callback member (here and in the groups
    // above and below) must also be in RIS's save-and-restore list
    // (the ESC c case in terminalgrid.cpp), or `reset` drops it.
    ResponseCallback m_responseCallback;
    // Clipboard callback (OSC 52) — separate channel, see ANTS-1739.
    ClipboardCallback m_clipboardCallback;

    // Bell callback
    BellCallback m_bellCallback;
    KittyPictureCallback m_kittyPictureCallback;

    // True while the user is scrolled up: the post-full-clear doubling guard
    // is off (see setDoublingGuardSuspended). False = normal terminal
    // behaviour.
    bool m_doublingGuardSuspended = false;

    // 0.6.22 — CSI 2J "redraw window" suppression. Main-screen full-display
    // erase (CSI 2J) almost always precedes a TUI full-screen re-paint
    // (Claude Code v2.1+ is the motivating case — it clears+repaints its
    // entire transcript view on *every* internal state update, not just
    // /compact). Without this suppression, each scroll-off line produced
    // by the re-paint is pushed into scrollback, producing N× duplicates
    // after N repaints.
    //
    // Policy: when eraseInDisplay(2) fires on the main screen, open a
    // time window. While the window is open, scrollUp() drops the
    // push-to-scrollback step instead of appending. Each scrollUp during
    // the window *extends* it (kCsiClearRedrawWindowMs from last scrollUp),
    // so the window survives the entire repaint burst regardless of its
    // length, but closes promptly when the app goes quiet. Alt-screen is
    // unaffected (already bypasses scrollback).
    //
    // 0.6.26 — Ink-repaint handling. Claude Code (Ink/React TUI) v2.1+
    // emits `CSI 2J + CSI 3J + CSI H + fullStaticOutput + output` from
    // renderInteractiveFrame when the rendered frame overflows the
    // viewport (Ink's own build/ink.js and ansi-escapes' base.js:
    // clearTerminal = eraseScreen + "\x1B[3J" + "\x1B[H"). Naive
    // handling of that sequence destroys the user's scrollback (mode 3
    // clear) AND still leaves subsequent duplicates if the suppression
    // window closes mid-repaint. The `m_recentMode2Timer` tracks whether
    // CSI 2J just fired; if CSI 3J arrives inside that window it's
    // treated as Ink's overflow-repaint marker — scrollback clear is
    // *skipped* (preserving history) and the suppression window is
    // re-armed (preventing duplicates as the replay streams in).
    // Standalone CSI 3J (e.g. `printf '\e[3J'` at a shell prompt, no
    // recent CSI 2J) still clears scrollback as the user requested.
    bool m_csiClearRedrawActive = false;
    QElapsedTimer m_csiClearRedrawTimer;
    QElapsedTimer m_recentMode2Timer;
    static constexpr qint64 kCsiClearRedrawWindowMs = 250;
    qint64 m_csiClearRedrawWindowMs = kCsiClearRedrawWindowMs;
    static constexpr qint64 kMode2FollowupWindowMs = 50;

    // Alternate screen. While it is active, the m_savedMain* fields hold
    // the main screen's state (lines, cursor, scroll region, links, images,
    // prompts, and the 1049 DECSC pen and modes); the live fields hold the
    // alternate screen's. m_savedMainScreen is empty otherwise.
    bool m_altScreenActive = false;
    std::vector<TermLine> m_savedMainScreen;
    int m_savedMainCursorRow = 0, m_savedMainCursorCol = 0;
    int m_savedMainScrollTop = 0, m_savedMainScrollBottom = 0;
    std::vector<InlineImage> m_savedMainInlineImages;
    mutable std::vector<PromptRegion> m_savedMainPromptRegions;  // ANTS-5029: see m_promptRegionShift
    // DECSC state checkpointed on 1049 entry, restored on 1049 exit.
    // 47 / 1047 do NOT save or restore the cursor / SGR / origin / wrap —
    // per xterm ctlseqs, only 1049 carries DECSC semantics. ANTS-1130
    // (0.7.65) split the three modes; m_altScreenMode tracks which mode
    // entered alt-screen so exit can do the right thing.
    CellAttrs m_savedMainAttrs;
    bool m_savedMainOriginMode = false;
    bool m_savedMainAutoWrap = true;
    // ANTS-1130 — mode that entered alt-screen (47, 1047, 1049, or 0
    // when not on alt screen). Consulted on exit to decide whether to
    // restore DECSC. xterm semantics: only 1049 restores cursor; 47
    // and 1047 leave the cursor / SGR / origin / wrap unchanged on exit.
    int m_altScreenMode = 0;

    QString m_windowTitle;

    // Inline images
    std::vector<InlineImage> m_inlineImages;

    // OSC 8 hyperlinks. A screen line holds its own (TermLine::hyperlinks).
    // ANTS-5204 — spans only for scrollback lines that have any, keyed by
    // m_scrollbackHlBase + scrollback index, so a front eviction moves no key.
    std::map<qint64, std::vector<HyperlinkSpan>> m_scrollbackHyperlinks;
    qint64 m_scrollbackHlBase = 0;
    // The one way a line enters the back of m_scrollback: trimmed, counted,
    // and its spans moved into m_scrollbackHyperlinks.
    void pushToScrollback(TermLine &&line);
    // Active hyperlink state (between open and close OSC 8)
    bool m_hyperlinkActive = false;
    std::string m_hyperlinkUri;
    std::string m_hyperlinkId;
    int m_hyperlinkStartCol = 0;
    int m_hyperlinkStartRow = 0;

    // Shell integration (OSC 133)
    mutable std::vector<PromptRegion> m_promptRegions;
    mutable std::vector<int> m_foldedRegions;
    void indexFolds() const;
    // ANTS-5029 — lines evicted from the front of the scrollback since the
    // regions' line numbers were last shifted. The evicting paths only add
    // to it, so the hot scroll path stays O(1); applyPromptRegionShift()
    // settles it before any region is read or written.
    mutable qint64 m_promptRegionShift = 0;
    void applyPromptRegionShift() const;
    void dropErasedPromptRegions(int top, int bottom);
    void clampPromptRegions(int lastLine);
    // True from OSC 133 B until the prompt ends or a new width re-wraps it,
    // which leaves the region's commandStartCol pointing elsewhere.
    bool m_commandStartKnown = false;
    // The command as it stands on the screen between B and `outputLine`, or
    // empty when the cells cannot tell what was typed.
    QString typedCommand(const PromptRegion &pr, int outputLine) const;
    int m_shellIntegState = 0; // 0=none, 'A'=prompt start, 'B'=command start, 'C'=output start
    quint64 m_nextPromptRegionId = 1;  // ANTS-5078 — next PromptRegion::id; never reused

    // OSC 133 HMAC verifier state (0.7.0 shell-integration HMAC item).
    // ANTS-8037 — the id this tab's shell puts before the dot in every prompt
    // id (ANTS_OSC133_TAB), and the prompt ids A has already used. A signed
    // marker with another tab's id, none, or a used one is still drawn; its
    // region is just not fromTabShell.
    std::string m_osc133TabId;
    std::unordered_set<std::string> m_osc133UsedIds;
    bool opensTabPrompt(const std::string &promptId);

    // m_osc133Key is read once at construction (osc133KeyFromSetup). When
    // empty, verification is disabled and OSC 133 markers are processed as
    // before (backward-compatible behaviour for users without the shell
    // hook installed). When non-empty, every OSC 133 marker must carry a
    // matching `ahmac=` param computed as
    //   HMAC-SHA256(key, "<marker>|<promptId>[|<exitCode>]")
    // — markers without it (or with a mismatched HMAC) are dropped and
    // m_osc133ForgeryCount increments. The forgery callback fires at most
    // once per OSC133_FORGERY_COOLDOWN_MS so a tight forgery loop can't
    // spam the status-bar.
    QByteArray m_osc133Key;
    int m_osc133ForgeryCount = 0;
    qint64 m_osc133LastForgeryNotifyMs = 0;
    Osc133ForgeryCallback m_osc133ForgeryCallback;
    PromptMarkerCallback m_promptMarkerCallback;
    static constexpr qint64 OSC133_FORGERY_COOLDOWN_MS = 5000;
    // Helper: returns true iff the OSC 133 payload is acceptable. When the
    // verifier is disabled (no key) always returns true. Fed the marker
    // letter, the parsed payload params, and the optional `extra` field
    // (exit code for D markers, empty for A/B/C). Constant-time compare.
    bool verifyOsc133Hmac(char marker,
                          const std::string &promptId,
                          const std::string &extra,
                          const std::string &providedHmacHex) const;

    // Kitty graphics image cache (id -> QImage); FIFO eviction via m_kittyImageOrder
    std::unordered_map<uint32_t, QImage> m_kittyImages;
    std::deque<uint32_t> m_kittyImageOrder; // insertion order, oldest at front
    std::string m_kittyChunkBuffer; // For multi-chunk transmissions
    uint32_t m_kittyChunkId = 0;
    // ANTS-7035 — image number (I=) -> the newest image given it, and the
    // last id the terminal picked for one.
    std::unordered_map<uint32_t, uint32_t> m_kittyNumbers;
    uint32_t m_kittyLastAutoId = 0;
    // ANTS-5676 — the first chunk's control keys; later chunks omit them.
    inlineimage::KittyKeys m_kittyChunkParams;
    // ANTS-7203 — each stored image's virtual placements, oldest first.
    std::unordered_map<uint32_t, std::vector<KittyVirtualPlacement>> m_kittyVirtual;
    uint64_t m_kittyGeneration = 0;
    int m_cellPixelWidth = 0;   // ANTS-7034 — see setCellPixelSize
    int m_cellPixelHeight = 0;
    // Record a U=1 placement of image `imageId` from its c=, r= and p= keys.
    void addKittyVirtualPlacement(uint32_t imageId, inlineimage::KittyKeys &params);
    void deleteKittyPlacements(char kind, bool freeData, inlineimage::KittyKeys &params);
    // ANTS-1061 — processAction's `predecoded`, for the length of that call.
    const PredecodedImage *m_predecoded = nullptr;

    // Image-bomb defense (0.6.11). Tracks total decoded image bytes held by
    // this terminal across both the inline-display vector (m_inlineImages)
    // and the Kitty cache (m_kittyImages). canFit() is consulted before a
    // decode allocates a QImage; on overflow the decoder rejects with an
    // inline error so the user sees the cap was hit (instead of OOM-ing the
    // process). 256 MB matches the per-terminal upper bound called out in
    // ROADMAP.md §0.7.0 → "Image-bomb defenses". `used` is set only by
    // recomputeImageBudget(), which counts a pixel buffer shared by several
    // containers once. MAX_IMAGE_DIM (4096) remains the per-image dimension cap.
    struct ImageBudget {
        static constexpr size_t MAX_BYTES = 256ULL * 1024ULL * 1024ULL;
        size_t used = 0;
        // The first test keeps `MAX_BYTES - used` from wrapping.
        bool canFit(size_t bytes) const {
            return used <= MAX_BYTES && bytes <= MAX_BYTES - used;
        }
        void reset() { used = 0; }
    };
    ImageBudget m_imageBudget;
    // Helper: estimate decoded byte cost of a QImage. QImage::sizeInBytes()
    // is the canonical Qt API but only available since 5.10; we always have
    // it on Qt6 — kept as a wrapper so the call site reads intentionally.
    static size_t imageByteCost(const QImage &img) {
        return img.isNull() ? 0 : static_cast<size_t>(img.sizeInBytes());
    }
    // Print a short error message at the cursor in the warning color.
    // Used by the Sixel and iTerm2 image-bomb guards to signal rejection
    // (Kitty replies ENODATA instead) without surfacing
    // a desktop notification (which would be more disruptive than the
    // failed image).
    void writeInlineError(const QString &text);
    // Add a decoded image at its position, evicting the oldest past
    // MAX_INLINE_IMAGES and charging the budget.
    void placeInlineImage(InlineImage &&img);
    // The cells an image covers. A pixel-sized one rounds up to whole cells
    // once the widget has said how big a cell is, and counts as one until then.
    QRect imageCells(const InlineImage &img) const;
    // Move the images on rows [top, bottom] `by` rows, as their text just
    // moved, and drop those that left it (ANTS-8043). `intoScrollback`: the
    // rows that went off the top are in the scrollback now.
    void scrollImages(int top, int bottom, int by, bool intoScrollback = false);
    // Drop the images `gone` picks and give their memory back to the budget.
    void dropImages(const std::function<bool(const QRect &cells)> &gone);
    // Drop the staged Kitty chunk transfer (buffer, id, first-chunk keys).
    void resetKittyChunk();
    bool kittyImagePlaced(uint32_t id) const;
    uint32_t freeKittyImageId();
    // DEC private modes 47 / 1047 / 1049, set and reset. `mode` is the one
    // that entered; only 1049 saves and restores the cursor, SGR, origin
    // and wrap. Both are no-ops when already in the requested state.
    void enterAltScreen(int mode);
    void exitAltScreen();
    // Recompute the image-budget counter from scratch. Used on alt-screen
    // enter/exit where m_inlineImages is swapped/cleared in bulk and
    // tracking each individual move would be brittle. O(N) where N ≤
    // MAX_INLINE_IMAGES + MAX_KITTY_CACHE so cost is bounded.
    void recomputeImageBudget();

    // Debug logging
    bool m_debugLog = false;
    // Shared, not owned outright: the grid is copyable, and the last copy
    // closes the file.
    std::shared_ptr<FILE> m_debugFile;

    // Buffer/resource limits
    static constexpr int MAX_INLINE_IMAGES = 100;
    static constexpr int MAX_KITTY_CACHE = 200;
    // ANTS-7203 — virtual placements kept per image; the oldest goes first.
    static constexpr int MAX_KITTY_VIRTUAL_PER_IMAGE = 16;
    // MAX_IMAGE_DIM is declared public above (ANTS-1169) so non-grid
    // image-intake sites (TerminalWidget background image) can share
    // the cap. The class scope means the original literal stays put.
    static constexpr int MAX_COMBINING_PER_CELL = 8;
    static constexpr int MAX_PROMPT_REGIONS = 1000;

    // 256-color palette
    static QColor s_palette256[256];
    static bool s_paletteInitialized;
    static void initPalette();
};
