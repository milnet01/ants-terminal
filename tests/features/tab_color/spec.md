# Feature: Per-tab colour groups (ColoredTabBar)

## Contract

The tab context menu's "Red / Green / Blue / …" colour picker MUST
produce a visible, persistent colour tag on the tab that:

1. **Renders independently of the window stylesheet.** The pre-0.6.23
   code stored the user's choice in `m_tabColors[idx]` and called
   `QTabBar::setTabTextColor`, but the window-level stylesheet rule
   `QTabBar::tab { color: %6; }` wins over `setTabTextColor` with
   higher QSS specificity — so the colour never displayed. The bar
   MUST render the colour via a path the stylesheet can't pre-empt
   (overpainting a bottom strip after the base class has drawn).

2. **Survives tab reorder (drag-and-drop).** Storage keyed by tab
   *index* (as the old `m_tabColors[int]` was) goes stale the moment
   the user drags a tab to a new position. Qt's per-tab user data
   (`QTabBar::tabData(int)` + `setTabData`) is maintained by the
   tab bar through moves/inserts/removals; the colour must follow the
   tab it was attached to, not the index.

3. **Auto-drops when a tab closes.** Removing a tab must remove its
   colour metadata with it — no leaked entries that could mis-target
   a future tab that re-uses the vacated slot. Again a consequence
   of using `tabData()`: QTabBar clears per-tab data on `removeTab`.

4. **Round-trips exactly.** `bar.setTabColor(i, c)` followed by
   `bar.tabColor(i)` returns `c` when `c` is valid, and an invalid
   `QColor()` after `bar.setTabColor(i, QColor())` clears it.

5. **Persists across app restart.** The user picks a colour from the
   context menu, quits ants-terminal, relaunches — the tab (restored
   via `SessionManager` by its stable UUID) comes back with the same
   colour strip. Storage lives in the `tab_groups` config key as a
   JSON object mapping tab UUID → `"#rrggbbaa"` hex string. Keying by
   UUID rather than index means drag-reorder survives trivially;
   keying by UUID rather than title means rename survives too. Persisted
   entries are auto-pruned on `closeTab` so the config doesn't
   accumulate orphans for tabs that will never re-exist.

6. **Offers a rich palette plus an arbitrary custom colour (ANTS-1374).**
   The picker MUST expose a broad set of named preset swatches (≥25 — the
   full Catppuccin accent row, six pastels filling its hue gaps, and the
   Mocha neutral ramp Silver/Gray/Slate/Charcoal/Black; ANTS-4689) so users
   aren't limited to a handful, AND a
   "Custom colour…" entry that opens `QColorDialog` for a fully arbitrary
   per-tab colour. The custom pick MUST flow through the *same*
   `ColoredTabBar::setTabColor` + `MainWindow::persistTabColor` path as the
   presets, so it renders, survives drag-reorder, and persists across
   restart identically (`persistTabColor` already stores `#rrggbbaa`
   HexArgb, so an arbitrary colour round-trips losslessly). The added
   presets stay within the same pastel-lightness band as the original 7,
   so tab-label contrast is unchanged.

7. **Colours every tab apart in one action (ANTS-5238).**
   View > Give Each Tab a Different Colour gives the open tabs
   `ColoredTabBar::distinctColors(count)`, stored in the same `tab_groups`
   and `tab_color_sequence` keys as a manual pick, behind one config.json
   save for the whole batch (ANTS-7333). The first
   palette-size tabs each get a different colour, and neighbouring tabs are
   never in the same colour family, across the wrap too.

8. **A tagged tab's name stays readable (ANTS-4690).** The colour wash is
   capped where the name ends, so the name keeps 4.5:1 against the washed
   background, resting, selected and hovered. Where the theme's own text
   is below 4.5:1 on a bare tab, the wash makes it no worse. Below the
   name the wash reaches its full strength.

## Rationale

The context-menu feature was implemented in 0.6.x but silently broken
by the time themes gained explicit tab-colour stylesheet rules —
`setTabTextColor` lost the specificity fight. Users reported "right-
click, choose a colour, nothing happens" because the choice was
stored but never rendered. The fix moves both storage (into
`tabData`) and rendering (into a `paintEvent` override that overlays
a strip on top of the base-class paint) out of the stylesheet's reach.

## Scope

### In scope
- Colour storage round-trip through `setTabColor` / `tabColor`.
- Survival across `QTabBar::moveTab` (drag reorder).
- Cleanup on `QTabBar::removeTab`.
- Clearing via invalid `QColor()`.
- Cross-session persistence via `Config::tabGroups()`: write hex under
  a UUID, construct a fresh `Config` (simulates relaunch), read back,
  assert the colour still parses to the original `QColor`. Driven
  with `XDG_CONFIG_HOME` pointed at a temporary directory so the real user
  config is never written.

- **Picker menu surface (ANTS-1374, §6):** `ColoredTabBar::palette()`
  holds ≥25 named swatches (checked at run time), and a source-grep contract
  over `MainWindow::showTabColorMenu` in `mainwindow.cpp` asserts it builds
  from that list, offers a "Custom" entry opening `QColorDialog`, and reuses
  `persistTabColor`. Source-grep (not runtime) because driving the live
  menu needs a full MainWindow harness; the same approach as
  `help_about_menu`.

### Out of scope
- Pixel-level paint verification. `paintEvent` draws a 3-px strip at
  a fixed location; correctness of pixel coordinates is trivial
  (fixed integer arithmetic on `tabRect`) and changes with the style,
  so we don't snapshot it.
- *Runtime* interaction with the colour-picker context menu (clicking a
  swatch, driving `QColorDialog`) — requires a full MainWindow GUI
  harness. The menu's *structure* is locked by the source-grep contract
  above; a live menu → ColoredTabBar click-through is left for when such
  a harness exists.

## Regression history

- **0.6.x → 0.6.22:** the context menu built the colour list and
  stored the user's pick into `MainWindow::m_tabColors[int]`, then
  called `setTabTextColor`. The window stylesheet's
  `QTabBar::tab { color: %6; }` rule outranked the call, producing
  no visible colour. The index-keyed map also went stale on drag
  reorder. User-reported: "Right-click a tab, choose a colour,
  nothing happens."
- **0.6.23:** introduce `ColoredTabBar` (QTabBar subclass) +
  `ColoredTabWidget` (trivial QTabWidget wrapper to install it).
  Storage moves into `QTabBar::tabData`; rendering moves into
  `paintEvent` as a 3-px bottom strip drawn after the base class,
  outside stylesheet influence.
- **Post-0.6.30:** `tabData` storage is process-lifetime only — colours
  vanished on relaunch. User report: "I set a tab colour, close the
  app, re-open, the colour is gone." Fix: persist a UUID → hex map
  under the `tab_groups` config key, re-apply on session restore via
  `MainWindow::applyPersistedTabColor`, and prune entries on
  `closeTab` so orphans don't accumulate.
- **ANTS-1374 (user-request 2026-05-14):** the picker only offered 7
  colours and no way to pick an arbitrary one. Expanded to the full
  14-colour Catppuccin accent row and added a "Custom colour…" entry
  (`QColorDialog`) that reuses the existing persist path. §6 above +
  the `runPickerMenuSourceContract` source-grep lock the surface.
