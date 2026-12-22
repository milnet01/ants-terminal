#include "coloredtabbar.h"
#include "opaquefill.h"

#include <QApplication>
#include <QIcon>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QStyle>
#include <QToolButton>

#include <cmath>
#include <iterator>

namespace {

// Object name tagging our custom close buttons so installCloseButton can
// tell its own button (re-tint path) from Qt's built-in one / nothing.
constexpr QLatin1String kCloseBtnName("antsTabClose");
// The colour wash's alpha at the tab's bottom edge (paintEvent).
constexpr int kWashAlpha = 140;

// Build a two-line × close glyph as a QIcon with a Normal (resting) and
// Active (hover) tint. Rendered at the widget's device-pixel-ratio so the
// strokes stay crisp on HiDPI. The glyph is a 16-logical-px box with a
// ~3px inset; setIconSize(12) on the button trims the visual to ~10px.
QIcon makeCloseIcon(const QColor &normal, const QColor &hover) {
    const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
    auto draw = [dpr](const QColor &c) {
        QPixmap pm(QSize(16, 16) * dpr);
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        QPen pen(c, 1.6);
        pen.setCapStyle(Qt::RoundCap);
        p.setPen(pen);
        // Logical coords (QPainter scales by the pixmap's dpr).
        p.drawLine(4, 4, 12, 12);
        p.drawLine(12, 4, 4, 12);
        return pm;
    };
    QIcon ic;
    ic.addPixmap(draw(normal), QIcon::Normal);
    ic.addPixmap(draw(hover), QIcon::Active);
    return ic;
}

// WCAG 2.x relative luminance + contrast ratio. Drives the light-theme
// contrast adaptation of the Claude state dots (ANTS-1847): the fixed
// dark-tuned palette washes out on near-white tab backgrounds, so the
// dot/label lightness is lowered until it clears the 3:1 non-text floor.
double wcagLuminance(const QColor &c) {
    auto lin = [](int v8) {
        const double v = v8 / 255.0;
        return v <= 0.03928 ? v / 12.92
                            : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(c.red()) + 0.7152 * lin(c.green()) +
           0.0722 * lin(c.blue());
}
double wcagContrast(const QColor &a, const QColor &b) {
    const double la = wcagLuminance(a) + 0.05;
    const double lb = wcagLuminance(b) + 0.05;
    return la > lb ? la / lb : lb / la;
}
constexpr double kMinContrast = 3.0;  // WCAG 1.4.11 non-text contrast.
}  // namespace

// Single source of truth for the per-state Claude palette. Hex values
// match `tests/features/claude_state_dot_palette/spec.md` and are
// theme-independent — state identity is the contract, not the
// surrounding theme. AwaitingInput is red, the one hue no other state
// is near: orange read as the ToolUse yellow (user decision 2026-10-15,
// ANTS-5718).
QColor ClaudeTabIndicator::color(Glyph g) {
    switch (g) {
        case Glyph::None:           return QColor();             // invalid → callers skip
        case Glyph::Idle:           return QColor("#888888");    // grey
        case Glyph::Thinking:       return QColor("#5BA0E5");    // blue
        case Glyph::ToolUse:        return QColor("#E5C24A");    // yellow
        case Glyph::Bash:           return QColor("#6FCF50");    // green
        case Glyph::Planning:       return QColor("#5DCFCF");    // cyan
        case Glyph::Auditing:       return QColor("#C76DC7");    // magenta
        case Glyph::Compacting:     return QColor("#A87FE0");    // violet
        case Glyph::AwaitingInput:  return QColor("#F04848");    // red
        // ANTS-5773 — pink (user, 2026-10-19): never the prompt red or the
        // idle grey, and orange read as the ToolUse yellow.
        case Glyph::Background:     return QColor("#F07AB4");    // pink
    }
    return QColor();
}

double ClaudeTabIndicator::contrastRatio(const QColor &a, const QColor &b) {
    return wcagContrast(a, b);
}

QColor ClaudeTabIndicator::contrastColor(Glyph g, const QColor &background) {
    const QColor base = color(g);
    if (!base.isValid() || !background.isValid()) return base;
    if (wcagContrast(base, background) >= kMinContrast) return base;

    // The base palette is dark-tuned; on a light theme the dot is too
    // pale. Preserve hue + saturation (state identity) and only lower HSL
    // lightness until the dot clears the 3:1 floor. Contrast is monotonic
    // in lightness against a light background, so binary-search the
    // highest (least-darkened) lightness <= the original that still
    // passes. State hue is unchanged, so "red = needs me" still holds.
    const int h = qMax(0, base.hslHue());  // -1 (achromatic grey) -> 0
    const int s = base.hslSaturation();
    const int a = base.alpha();

    // Black clears 3:1 only against a background of luminance above 0.1.
    // A darker one (a user theme's bgSecondary can be any colour) needs the
    // dot lightened instead: the lowest lightness above the original that
    // is lighter than the background and clears the floor. White always
    // does there, and lightness only raises luminance, so the search holds.
    if (wcagContrast(QColor::fromHsl(h, s, 0, a), background) < kMinContrast) {
        const double bgLum = wcagLuminance(background);
        int lo = base.lightness(), hi = 255, best = 255;
        while (lo <= hi) {
            const int mid = (lo + hi) / 2;
            const QColor c = QColor::fromHsl(h, s, mid, a);
            if (wcagLuminance(c) > bgLum && wcagContrast(c, background) >= kMinContrast) {
                best = mid;
                hi = mid - 1;
            } else {
                lo = mid + 1;
            }
        }
        return QColor::fromHsl(h, s, best, a);
    }

    int lo = 0, hi = base.lightness(), best = 0;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (wcagContrast(QColor::fromHsl(h, s, mid, a), background) >=
            kMinContrast) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return QColor::fromHsl(h, s, best, a);
}

QColor ClaudeTabIndicator::ringColor(const QColor &background) {
    if (!background.isValid()) return QColor(0, 0, 0, 160);
    // Theme-tinted, theme-adapted edge: keep the background's own hue +
    // saturation but push its lightness to the opposite end of the range,
    // so the ring is dark on a light theme and light on a dark theme while
    // still reading as part of the selected palette (ANTS-1847). Alpha
    // keeps it a subtle outline, not a hard stroke. State-independent —
    // the same ring wraps every dot.
    const int h = qMax(0, background.hslHue());
    const int s = background.hslSaturation();
    const int l = wcagLuminance(background) > 0.4 ? 40 : 220;
    QColor ring = QColor::fromHsl(h, s, l);
    ring.setAlpha(160);
    return ring;
}

ColoredTabBar::ColoredTabBar(QWidget *parent) : QTabBar(parent) {}

ColoredTabWidget::ColoredTabWidget(QWidget *parent)
    : QTabWidget(parent), m_bar(new ColoredTabBar(this)) {
    setTabBar(m_bar);
    // Document mode drops the frame round the page. It also switches on a base
    // line beside the tabs, drawn in the desktop's palette: a white line on a
    // dark theme (ANTS-8014). So turn that off again, after it.
    setDocumentMode(true);
    m_bar->setDrawBase(false);
}

void ColoredTabWidget::tabInserted(int index) {
    QTabWidget::tabInserted(index);
    emit tabsChanged();
}

void ColoredTabWidget::tabRemoved(int index) {
    QTabWidget::tabRemoved(index);
    emit tabsChanged();
}

void ColoredTabBar::setBackgroundFill(const QColor &c) {
    setOpaqueFill(this, m_bg, c);
}

void ColoredTabBar::setHoverFill(const QColor &c) {
    if (m_hoverFill != c) {
        m_hoverFill = c;
        update();
    }
}

void ColoredTabBar::setTabColor(int index, const QColor &color) {
    if (index < 0 || index >= count()) return;
    // An invalid QColor is Qt's idiom for "no colour" — store it so
    // tabData() round-trips correctly (and clears any prior value).
    setTabData(index, color.isValid() ? QVariant::fromValue(color) : QVariant());
    // The whole tab rect is dirty (the wash covers it); a conservative
    // update() suffices — QTabBar coalesces these.
    update();
    emit tabColorChanged(index);
}

const QList<ColoredTabBar::PaletteEntry> &ColoredTabBar::palette() {
    // ANTS-1374 / ANTS-4689 — see MainWindow::showTabColorMenu for the
    // palette's history and its contrast measurement.
    static const QList<PaletteEntry> entries = {
        {QStringLiteral("Rosewater"), QColor(0xF5, 0xE0, 0xDC), 0},
        {QStringLiteral("Flamingo"),  QColor(0xF2, 0xCD, 0xCD), 0},
        {QStringLiteral("Pink"),      QColor(0xF5, 0xC2, 0xE7), 0},
        {QStringLiteral("Orchid"),    QColor(0xE8, 0xA9, 0xE0), 1},
        {QStringLiteral("Purple"),    QColor(0xCB, 0xA6, 0xF7), 1},
        {QStringLiteral("Indigo"),    QColor(0xA8, 0xA4, 0xF7), 1},
        {QStringLiteral("Lavender"),  QColor(0xB4, 0xBE, 0xFE), 2},
        {QStringLiteral("Red"),       QColor(0xF3, 0x8B, 0xA8), 0},
        {QStringLiteral("Maroon"),    QColor(0xEB, 0xA0, 0xAC), 0},
        {QStringLiteral("Orange"),    QColor(0xFA, 0xB3, 0x87), 3},
        {QStringLiteral("Sand"),      QColor(0xD9, 0xC2, 0xA4), 3},
        {QStringLiteral("Yellow"),    QColor(0xF9, 0xE2, 0xAF), 3},
        {QStringLiteral("Olive"),     QColor(0xD5, 0xD0, 0x8A), 3},
        {QStringLiteral("Lime"),      QColor(0xC6, 0xE8, 0x8C), 4},
        {QStringLiteral("Green"),     QColor(0xA6, 0xE3, 0xA1), 4},
        {QStringLiteral("Mint"),      QColor(0xA9, 0xE8, 0xC8), 4},
        {QStringLiteral("Teal"),      QColor(0x94, 0xE2, 0xD5), 4},
        {QStringLiteral("Sky"),       QColor(0x89, 0xDC, 0xEB), 2},
        {QStringLiteral("Sapphire"),  QColor(0x74, 0xC7, 0xEC), 2},
        {QStringLiteral("Blue"),      QColor(0x89, 0xB4, 0xFA), 2},
        {QStringLiteral("Silver"),    QColor(0xA6, 0xAD, 0xC8), 5},
        {QStringLiteral("Gray"),      QColor(0x6C, 0x70, 0x86), 5},
        {QStringLiteral("Slate"),     QColor(0x58, 0x5B, 0x70), 5},
        {QStringLiteral("Charcoal"),  QColor(0x45, 0x47, 0x5A), 5},
        {QStringLiteral("Black"),     QColor(0x11, 0x11, 0x1B), 5},
    };
    return entries;
}

QList<QColor> ColoredTabBar::distinctColors(int count) {
    // Far-apart hues follow each other: red, green, blue, yellow, purple,
    // then grey before red comes round again.
    static constexpr int kFamilyOrder[] = {0, 4, 2, 3, 1, 5};
    static_assert(std::size(kFamilyOrder) == kFamilyCount, "one entry per family");
    QList<QList<QColor>> byFamily(kFamilyCount);
    for (const PaletteEntry &e : palette())
        byFamily[e.family].append(e.color);

    QList<QColor> cycle;
    for (int round = 0; cycle.size() < palette().size(); ++round)
        for (const int f : kFamilyOrder)
            if (round < byFamily.at(f).size())
                cycle.append(byFamily.at(f).at(round));

    QList<QColor> out;
    for (int i = 0; i < count; ++i)
        out.append(cycle.at(i % cycle.size()));
    return out;
}

QColor ColoredTabBar::tabColor(int index) const {
    if (index < 0 || index >= count()) return QColor();
    const QVariant v = tabData(index);
    if (!v.isValid()) return QColor();
    return v.value<QColor>();
}

int ColoredTabBar::labelWashAlpha(const QColor &tab, const QColor &background,
                                  const QColor &text, int maxAlpha) {
    const auto over = [&](int alpha) {
        const auto ch = [alpha](int b, int t) { return qRound(b + (t - b) * alpha / 255.0); };
        return QColor(ch(background.red(), tab.red()), ch(background.green(), tab.green()),
                      ch(background.blue(), tab.blue()));
    };
    const double floor = qMin(4.5, ClaudeTabIndicator::contrastRatio(text, background));
    // Luminance moves one way along the wash, so contrast does too:
    // bisect for the last alpha that still clears the floor.
    if (ClaudeTabIndicator::contrastRatio(text, over(maxAlpha)) >= floor) return maxAlpha;
    int lo = 0, hi = maxAlpha;
    while (hi - lo > 1) {
        const int mid = (lo + hi) / 2;
        (ClaudeTabIndicator::contrastRatio(text, over(mid)) >= floor ? lo : hi) = mid;
    }
    return lo;
}

int ColoredTabBar::nameWashAlpha(const QColor &tab, const QColor &surface,
                                 const QColor &resting, const QColor &selected,
                                 const QColor &hover) {
    const std::array<QRgb, 5> key{tab.rgba(), surface.rgba(), resting.rgba(),
                                  selected.rgba(), hover.rgba()};
    for (const auto &[k, alpha] : std::as_const(m_nameWashAlpha))
        if (k == key) return alpha;
    const int alpha = std::min({labelWashAlpha(tab, surface, resting, kWashAlpha),
                                labelWashAlpha(tab, surface, selected, kWashAlpha),
                                labelWashAlpha(tab, hover, selected, kWashAlpha)});
    // A handful of tab colours per theme; a theme switch strands old keys.
    if (m_nameWashAlpha.size() >= 64) m_nameWashAlpha.clear();
    m_nameWashAlpha.append({key, alpha});
    return alpha;
}

void ColoredTabBar::setTabTextColors(const QColor &resting,
                                     const QColor &selected,
                                     const QColor &closeHoverBg) {
    m_textResting = resting;
    m_textSelected = selected;
    m_closeIcon = makeCloseIcon(resting, selected);
    m_closeSheet = QStringLiteral(
        "QToolButton { border: none; background: transparent; padding: 0; }"
        "QToolButton:hover { background: %1; border-radius: 3px; }")
        .arg(closeHoverBg.name());
    for (int i = 0; i < count(); ++i) installCloseButton(i);
}

void ColoredTabBar::tabInserted(int index) {
    QTabBar::tabInserted(index);
    installCloseButton(index);
}

void ColoredTabBar::installCloseButton(int index) {
    if (index < 0 || index >= count()) return;
    const auto side = static_cast<QTabBar::ButtonPosition>(style()->styleHint(
        QStyle::SH_TabBar_CloseButtonPosition, nullptr, this));

    // Reuse our button if it's already there (theme re-tint path); only
    // construct one when Qt's built-in close button (or nothing) sits in
    // the slot. setTabButton() only hides the widget it displaces, so that
    // one is deleted below (ANTS-5775).
    QWidget *const displaced = tabButton(index, side);
    auto *btn = qobject_cast<QToolButton *>(displaced);
    if (!btn || btn->objectName() != kCloseBtnName) {
        btn = new QToolButton(this);
        btn->setObjectName(kCloseBtnName);
        btn->setAutoRaise(true);
        btn->setCursor(Qt::ArrowCursor);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setFixedSize(16, 16);
        btn->setIconSize(QSize(12, 12));
        // a11y: Qt's built-in close button carried a translated "Close
        // Tab" accessible name (see a11y_chrome_names spec); preserve it
        // for AT-SPI / Orca now that we own the widget.
        btn->setAccessibleName(tr("Close Tab"));
        btn->setToolTip(tr("Close Tab"));
        connect(btn, &QToolButton::clicked, this, [this, btn]() {
            // Resolve the button's CURRENT tab at click time — tab moves
            // and closes reshuffle indices, and Qt keeps the button paired
            // with its tab, so a captured index would go stale.
            const auto s = static_cast<QTabBar::ButtonPosition>(
                style()->styleHint(QStyle::SH_TabBar_CloseButtonPosition,
                                   nullptr, this));
            for (int i = 0; i < count(); ++i)
                if (tabButton(i, s) == btn) {
                    emit tabCloseRequested(i);
                    return;
                }
        });
        setTabButton(index, side, btn);
        if (displaced) displaced->deleteLater();
    }

    // Tint only once colours have been supplied (applyTheme runs at
    // startup, so a tab added before the first theme apply is briefly
    // icon-less, then picked up by setTabTextColors).
    if (m_textResting.isValid()) {
        btn->setIcon(m_closeIcon);
        // Restyling repolishes the button, so skip it when nothing changed.
        if (btn->styleSheet() != m_closeSheet) btn->setStyleSheet(m_closeSheet);
    }
}

void ColoredTabBar::paintEvent(QPaintEvent *event) {
    // Opaque background fill — must run BEFORE the base class so the
    // tabs paint over the fill, not under it. It guarantees the bar
    // strip to the right of the last tab is opaque even when the QSS
    // `QTabBar { background-color: ... }` rule is dropped by Qt's
    // stylesheet engine on translucent-parent stacks. See
    // setBackgroundFill comment in the header for why QSS alone is
    // not enough here.
    paintOpaqueFill(this, m_bg);

    // Let the base class draw the themed tabs — shape, text, selection
    // state, hover highlight all come from the current style + the
    // app's stylesheet. We only contribute the gradient overlay.
    QTabBar::paintEvent(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, false);
    // SourceOver (default) lets the alpha-gradient composite over the
    // already-painted tab background without destroying the text the
    // base class rendered.

    for (int i = 0; i < count(); ++i) {
        const QColor c = tabColor(i);
        if (!c.isValid()) continue;

        const QRect r = tabRect(i);
        if (!event->region().intersects(r)) continue;

        // The wash is a full-height gradient from transparent (top) to the
        // chosen colour (bottom), capped where the tab name ends (ANTS-4690,
        // below). It must leave the active-tab line underneath alone.
        //
        // The app stylesheet (themedstylesheet.cpp, `QTabBar::tab`) gives every tab a
        // 2px transparent bottom border and the *selected* tab a 2px
        // accent-colour bottom border. That 2px strip is the "line
        // underneath" that signals the active tab, so we exclude it from
        // the gradient area — painting into it would either overwrite
        // the accent line (selected tab) or manufacture a fake one on
        // non-selected tabs.
        //
        // Top alpha 0 makes the top edge of the tab look untinted so the
        // gradient reads as an intentional wash rather than a full fill;
        // it reaches 140/255 at the bottom.
        //
        // ANTS-4690 — the wash is capped where the name ends, at the alpha
        // that keeps the name readable in both its resting and its selected
        // colour, and reaches full strength only in the band below the name.
        constexpr int kActiveUnderlineReserve = 2;
        constexpr int kNameMargin = 2;  // px below the name the cap still holds
        const QRect gradRect(r.left(), r.top(),
                             r.width(), r.height() - kActiveUnderlineReserve);
        if (gradRect.height() <= 0) continue;

        const QColor surface = m_bg.isValid() ? m_bg : QWidget::palette().color(QPalette::Window);
        const QColor fallbackText = QWidget::palette().color(QPalette::WindowText);
        const QColor resting = m_textResting.isValid() ? m_textResting : fallbackText;
        const QColor selected = m_textSelected.isValid() ? m_textSelected : fallbackText;
        const double nameBottom = r.height() / 2.0 + fontMetrics().height() / 2.0 + kNameMargin;
        const double nameEnd = qBound(0.0, nameBottom / gradRect.height(), 1.0);
        // A hovered tab shows the selected text colour on the hover fill.
        const QColor hover = m_hoverFill.isValid() ? m_hoverFill : surface;
        const int nameAlpha = std::min(qRound(kWashAlpha * nameEnd),
                                       nameWashAlpha(c, surface, resting, selected, hover));

        QLinearGradient g(gradRect.topLeft(), gradRect.bottomLeft());
        QColor topStop = c; topStop.setAlpha(0);
        QColor nameStop = c; nameStop.setAlpha(nameAlpha);
        QColor botStop = c; botStop.setAlpha(kWashAlpha);
        g.setColorAt(0.0, topStop);
        g.setColorAt(nameEnd, nameStop);
        g.setColorAt(1.0, botStop);
        painter.fillRect(gradRect, g);
    }

    // Second pass: Claude Code per-tab state dot. Drawn on top of the
    // gradient, ~8 px circle at the leading edge of each tab. Provider
    // returns Glyph::None for tabs with no Claude process — those tabs
    // pay nothing here beyond the callback roundtrip. Colour is the
    // ONLY differentiator between states (no outlines, no per-state
    // radius variation, no badges) — see
    // `tests/features/claude_state_dot_palette/spec.md`.
    if (!m_indicatorProvider) return;
    painter.setRenderHint(QPainter::Antialiasing, true);
    constexpr int kDotRadius = 4;
    for (int i = 0; i < count(); ++i) {
        const QRect r = tabRect(i);
        if (!event->region().intersects(r)) continue;
        const ClaudeTabIndicator ind = m_indicatorProvider(i);
        // ANTS-5081 — the tab tooltip (the screen-reader surface, ANTS-1185)
        // has one writer, ClaudeStatusBarController, which names the tool in
        // use. Writing a coarser "Claude: <state>" here on every paint
        // overwrote it.

        // ANTS-1847 — contrast-adapt the fill against the tab background
        // so the hue stays perceptible on light themes (the base palette
        // is dark-tuned). m_bg is theme.bgSecondary, the surface the dot
        // sits on.
        const QColor fill = ClaudeTabIndicator::contrastColor(ind.glyph, m_bg);
        if (!fill.isValid()) continue;  // None / unrecognised → no dot

        // Centre the dot in the tab's left padding (kTabLeftPadding, bumped
        // in 0.7.48 after user feedback the dot crowded the text), so it
        // clears the first character of the tab text.
        const int cx = r.left() + kTabLeftPadding / 2;
        const int cy = r.center().y();
        // ANTS-1847 — uniform theme-adapted ring on every dot (same for
        // all states), so the dot keeps a crisp edge on any background.
        painter.setPen(QPen(ClaudeTabIndicator::ringColor(m_bg), 1));
        painter.setBrush(fill);
        painter.drawEllipse(QPoint(cx, cy), kDotRadius, kDotRadius);
    }
}
