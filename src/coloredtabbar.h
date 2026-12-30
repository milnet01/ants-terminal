// The tab bar: each tab's colour, and a dot for what Claude Code is doing in
// it.

#pragma once

#include <QColor>
#include <QIcon>
#include <QList>
#include <QTabBar>
#include <QTabWidget>

#include <array>
#include <functional>
#include <utility>

class QPaintEvent;

// Per-tab Claude Code state overlay. Read by ColoredTabBar::paintEvent
// via a caller-supplied provider callback — the bar itself stores
// nothing, so tab reorder / close don't need to update any tab-bar
// side-table (the provider just returns the current value for the
// tab's underlying session identity, whatever the caller uses).
//
// Palette is uniform across both the per-tab dot and the bottom
// status-bar Claude label: callers retrieve the canonical colour for a
// state via `ClaudeTabIndicator::color(Glyph)` so the two surfaces stay
// in sync. See `tests/features/claude_state_dot_palette/spec.md` for
// the contract.
struct ClaudeTabIndicator {
    // Which dot to draw. None means "no glyph" — paint skipped.
    // Bash is split out from generic ToolUse because Bash is the tool
    // most likely to be running long-lived commands; the bottom status
    // bar already distinguishes "Claude: bash" from "Claude: reading a
    // file" / "Claude: editing a file" / etc., and the per-tab dot
    // mirrors that.
    enum class Glyph {
        None,            // no Claude process under this tab's shell
        Idle,            // grey
        Thinking,        // blue
        ToolUse,         // yellow — Read/Write/Edit/Grep/Glob/Task/…
        Bash,            // green — Bash tool specifically
        Planning,        // cyan — plan-mode active
        Auditing,        // magenta — /audit skill in flight
        Compacting,      // violet — /compact in flight
        AwaitingInput,   // red — permission prompt, question or plan approval
        Background,      // pink — idle, background work still running (ANTS-5773)
    };
    Glyph glyph = Glyph::None;
    // ANTS-8107 — what another program than Claude says it is doing. The dot
    // then has the colour of the Claude state that asks the same of the user.
    // From the program: never markup.
    QString program;

    // Single source of truth for the state→colour palette. Same hex
    // values drive both the tab-bar dot fill and the bottom status-bar
    // "Claude: …" label colour. None / unrecognised input returns an
    // invalid QColor so callers can suppress paint with `isValid()`.
    // This is the dark-tuned BASE palette; see contrastColor() for the
    // light-theme adaptation.
    static QColor color(Glyph g);

    // ANTS-1847 — contrast-adapted dot/label colour. Returns color(g)
    // unchanged when it already clears WCAG 3:1 against `background`
    // (every dark theme); on a light theme it lowers only the HSL
    // lightness (hue + saturation preserved, so state identity holds)
    // until the 3:1 non-text-contrast floor is met. The contract is a
    // fixed HUE identity, not a fixed RGB triple — one RGB value cannot
    // clear 3:1 against both a near-black and a near-white background.
    static QColor contrastColor(Glyph g, const QColor &background);

    // ANTS-1847 — uniform dot ring colour (state-independent; takes no
    // Glyph). A semi-transparent stroke, dark on light backgrounds and
    // light on dark ones, so every dot keeps a crisp edge on any theme.
    static QColor ringColor(const QColor &background);

    // WCAG 2.x contrast ratio, 1 to 21 — the measure contrastColor() uses.
    static double contrastRatio(const QColor &a, const QColor &b);
};

// QTabBar subclass that renders an optional per-tab colour wash. Used for
// visually tagging tabs into groups (red = prod, green = dev, …) à la
// Chrome.
//
// Storage lives in Qt's per-tab user data (setTabData / tabData) — this
// survives tab reorder (drag-and-drop) and close without manual
// bookkeeping, which a MainWindow-held QHash<index, QColor> does not.
//
// Painting is additive: the base class paints the themed tab (shape +
// text + selection state) first, then paintEvent() overlays a
// full-height gradient wash in the stored colour for any tab that has
// one, capped where the name sits so it stays readable. This
// approach sidesteps the stylesheet-vs-setTabTextColor precedence
// problem where QTabBar::tab { color: … } in the window stylesheet
// wins over a call to setTabTextColor and a user's choice never
// renders.
class ColoredTabBar : public QTabBar {
    Q_OBJECT

public:
    explicit ColoredTabBar(QWidget *parent = nullptr);

    // Set (or clear, when `color` is invalid) the colour wash on the
    // tab at `index`. Safe to call with an out-of-range index (no-op).
    void setTabColor(int index, const QColor &color);

    // Opaque background fill painted at the start of paintEvent, before
    // the base class draws tabs and before the colour-group gradient
    // overlay. Matches the OpaqueMenuBar pattern — under a translucent
    // parent (WA_TranslucentBackground on the top-level), the QSS
    // `QTabBar { background-color: ... }` rule is unreliable: KWin +
    // Breeze + Qt 6 silently drops the empty-area fill once
    // WA_OpaquePaintEvent is set on the widget, leaving the desktop
    // showing through the bar strip to the right of the last tab. The
    // explicit fill (paintOpaqueFill, opaquefill.h) is the only path Qt
    // actually honors. See opaquemenubar.h for the long-form rationale.
    void setBackgroundFill(const QColor &c);

    // ANTS-4690 — the hovered tab's background (the app style sheet's
    // `QTabBar::tab:hover`, theme bgPrimary). The colour wash is capped so
    // the tab's name stays readable on it too.
    void setHoverFill(const QColor &c);

    // Current stored colour for the tab at `index`, or an invalid QColor
    // if none is set or `index` is out of range.
    QColor tabColor(int index) const;

    // ANTS-4690 — the strongest alpha, at most `maxAlpha`, at which `tab`
    // can wash over `background` with `text` still at 4.5:1 on it, or no
    // less readable than on the bare background where that is below 4.5:1.
    static int labelWashAlpha(const QColor &tab, const QColor &background,
                              const QColor &text, int maxAlpha);

    // ANTS-5238 — the tab-tag palette, in the order the tab's right-click
    // menu lists it (warm to cool, neutrals last; "None" is the menu's own).
    // `family` groups the hues: 0 red/pink, 1 purple, 2 blue,
    // 3 yellow/orange, 4 green, 5 grey.
    struct PaletteEntry { QString name; QColor color; int family; };
    static constexpr int kFamilyCount = 6;  // the families listed above
    // ANTS-7411 — the tab's left padding in px: themedstylesheet.cpp's
    // `QTabBar::tab` padding-left. The Claude dot is centred in it.
    static constexpr int kTabLeftPadding = 22;
    static const QList<PaletteEntry> &palette();

    // ANTS-5238 — `count` colours for tabs laid side by side. Families are
    // visited in turn (red, green, blue, yellow, purple, grey), each giving
    // its next unused colour, so neighbouring tabs are always in different
    // families and no colour repeats until the palette is used up. Past that
    // the sequence starts again.
    static QList<QColor> distinctColors(int count);

    // Supply a provider callback invoked during paintEvent for every
    // tab. Returning a Glyph other than `None` renders a small dot at
    // the tab's leading edge. The bar stores no state — invalidate via
    // QWidget::update() when the underlying state changes.
    using IndicatorProvider = std::function<ClaudeTabIndicator(int)>;
    void setClaudeIndicatorProvider(IndicatorProvider provider) {
        m_indicatorProvider = std::move(provider);
    }

    // ANTS-5645 — the same indicator the tab's dot paints, for the side
    // tab list. Glyph::None when no provider is installed.
    ClaudeTabIndicator indicatorAt(int index) const {
        return m_indicatorProvider ? m_indicatorProvider(index) : ClaudeTabIndicator{};
    }

    // The tab text colours, resting and selected. paintEvent caps each tab's
    // colour wash so a name in either stays readable, and the close (×)
    // glyph is drawn in them, resting and moused-over (QIcon::Active).
    // `closeHoverBg` is the round-rect that lights up behind the × on hover
    // (the will-click cue). We draw the × ourselves on a real QToolButton
    // installed via setTabButton() rather than relying on a QSS
    // `QTabBar::close-button { image: ... }` rule, because Qt6's QSS engine
    // renders neither a `data:` URI (its loader is QPixmap(path), which has
    // no data-scheme support) NOR a setIcon() on Qt's private CloseButton —
    // both verified to draw nothing (ANTS-2098). Re-tints every existing
    // tab; tabs added later pick the colours up through tabInserted(). Call
    // from MainWindow::applyTheme.
    void setTabTextColors(const QColor &resting, const QColor &selected,
                          const QColor &closeHoverBg);

signals:
    // ANTS-5645 — a tab's colour was set or cleared, by any writer.
    void tabColorChanged(int index);

protected:
    void paintEvent(QPaintEvent *event) override;
    // Install our themed close button on each newly-added tab.
    void tabInserted(int index) override;

private:
    // Create (or re-tint, if already ours) the custom close button for
    // the tab at `index`. No-op for an out-of-range index.
    void installCloseButton(int index);

    IndicatorProvider m_indicatorProvider;
    QColor m_bg;  // opaque fill, see setBackgroundFill comment
    QColor m_hoverFill;  // hovered tab background, see setHoverFill
    // The tab name's resting and selected text colours
    // (themedstylesheet::mutedText / theme textPrimary). paintEvent's wash
    // cap reads them; the × glyph also uses them, resting and moused-over. A
    // separate × colour needs its own members, or it changes every wash's
    // strength.
    QColor m_textResting;
    QColor m_textSelected;
    // ANTS-7334 — the × icon (the two colours above) and the button style
    // (its hover background, theme ansi-red, the will-click cue), built once
    // per setTabTextColors and shared by every tab's button.
    QIcon m_closeIcon;
    QString m_closeSheet;
    // ANTS-7334 — the name-wash alpha per (tab, surface, resting, selected,
    // hover) colour, so paintEvent bisects once per colour, not per paint.
    int nameWashAlpha(const QColor &tab, const QColor &surface, const QColor &resting,
                      const QColor &selected, const QColor &hover);
    QVector<std::pair<std::array<QRgb, 5>, int>> m_nameWashAlpha;
};

// Trivial QTabWidget subclass that installs a ColoredTabBar at
// construction time — QTabWidget::setTabBar() is protected, so MainWindow
// can't pass the custom bar in directly. The bar pointer is cached and
// exposed via coloredTabBar() so callers can invoke setTabColor() without
// an extra dynamic_cast on every use. It also emits tabsChanged() when a
// tab is added or removed.
class ColoredTabWidget : public QTabWidget {
    Q_OBJECT

public:
    explicit ColoredTabWidget(QWidget *parent = nullptr);

    ColoredTabBar *coloredTabBar() const { return m_bar; }

signals:
    // ANTS-5645 — a tab was added or removed, by any path.
    void tabsChanged();

protected:
    void tabInserted(int index) override;
    void tabRemoved(int index) override;

private:
    ColoredTabBar *m_bar;
};
