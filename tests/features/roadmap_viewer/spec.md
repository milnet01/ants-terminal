# Feature: Status-bar Roadmap viewer

User request 2026-04-27: "Add a button on the status bar to view the
roadmap. So, it brings up a dialog showing the roadmap. It should
have filters as well to show what is outstanding and what is
completed if the user wants to use the filters. If at all possible,
it should also highlight what item is being done currently."
Follow-up clarification: "The roadmap button should only show if
there is roadmap documentation. Let's simplify that to requiring a
roadmap.md file only. The user should follow norms for the roadmap
button to show."

## Contract

A status-bar button labelled "Roadmap" appears whenever the **active
tab's working directory** contains a file matching `ROADMAP.md`
(case-insensitive). Clicking opens a dialog rendering the file with
filter controls and a current-work highlight. The button is hidden
otherwise — terminals open in directories without a roadmap pay
nothing.

## Trigger / visibility

- The button is owned by `MainWindow`. `refreshStatusBarForActiveTab`
  (the existing tab-switch hook) calls a new helper
  `refreshRoadmapButton()` which:
  1. Reads the active tab's terminal's current working directory
     (via the existing `TerminalWidget::currentWorkingDirectory()`
     accessor used by Review Changes).
  2. Probes the directory for a file whose basename, lowercased,
     equals `roadmap.md`. If found, retains the canonical path.
  3. Shows the button when found, hides otherwise.
- The button title is constant ("Roadmap") — no badge / count, since
  the roadmap is not a counter.
- Per-tab cwd: tab A may show the button while tab B doesn't, even
  in the same window. The label is fixed-width so no layout shift.

## Dialog

### Layout

- `QDialog`, non-modal (so the user can read while typing in the
  terminal). After each fresh read its title names the source (ANTS-5368):
  "Roadmap — from the roadmap store" on a store-served project, else
  "Roadmap — from <basename of canonical path>". Contract and test:
  `tests/features/roadmap_dialog_source_title/`.
- Top row: five `QCheckBox` filters in a `QHBoxLayout`. All
  default-checked. They are *peer categories* combined inclusively
  (a bullet renders iff ANY of its category memberships is enabled):
  - "✅ Done"
  - "📋 Planned"
  - "🚧 In progress"
  - "💭 Considered"
  - "Currently being tackled" — derived from CHANGELOG.md
    `[Unreleased]` + recent commit subjects.

  Plain narration bullets without a status emoji always render —
  they carry document context, not status, and can't reasonably be
  toggled off.

  All filter checkboxes have stable `objectName`s for testing.
- Body: `QSplitter(Qt::Horizontal)` with two children —
  - **Left:** `QListWidget` (`objectName "roadmap-toc"`) listing every
    `# `..`#### ` heading parsed from the markdown. Indented by two
    spaces per level above 1; level-1 headings rendered bold. The
    list is **dynamic per project** — it's rebuilt from whatever
    headings the active ROADMAP.md happens to have, no hardcoded
    section names. Selecting / clicking an entry calls
    `m_viewer->scrollToAnchor(<anchor>)`.
  - **Right:** `QTextBrowser` (read-only, rich-text). `QTextBrowser`
    instead of plain `QTextEdit` for `scrollToAnchor` support; links
    are *not* navigable (`setOpenLinks(false)` /
    `setOpenExternalLinks(false)`) so a stray markdown link can't
    replace the document. Same scroll-preservation shape as
    `ReviewChangesDialog` / `ClaudeBgTasksDialog`.
- Bottom row: a plain `QPushButton` labelled "Close" inside an
  `QHBoxLayout`, NOT a `QDialogButtonBox`. The button's `clicked()`
  signal is wired directly to `QDialog::close`. 0.7.43 used
  `QDialogButtonBox::Close` with both the role-based `rejected()`
  signal and a direct `clicked()` connection on the button itself,
  but user reports against 0.7.49 confirmed the click was still
  being dropped. Per [QTBUG-79126](https://bugreports.qt.io/browse/QTBUG-79126)
  the role-dispatch path interacts badly with KWin/Wayland's
  modal-grab routing; switching to a plain `QPushButton` avoids
  the role-dispatch path entirely. The button has
  `objectName "roadmap-close-button"` for testing.

### Parsing & rendering

- Pure helper `RoadmapDialog::renderCardsHtml(...)` renders the view;
  its HTML shape is `tests/features/roadmap_dialog_cards/spec.md`'s
  contract. ANTS-1263 deleted the v1 `renderHtml` this section once
  described. Pure + static so tests drive it without a Qt widget.
- Pure helper `RoadmapDialog::extractToc(const QString &markdownText)
  → QVector<TocEntry>`. The N-th entry's `anchor` equals the anchor
  emitted before the N-th heading in the rendered HTML
  (`roadmap-toc-N`), shown or hidden (ANTS-5597).

### Current-work highlight

A bullet is "current work" iff its leaf line contains a substring
that matches *any* line in the in-flight signal set, normalised
(lowercase, `-`/`_` collapsed to space, stripped of punctuation,
boundary-trimmed).

Signal set is built from two sources:

1. **`CHANGELOG.md` `[Unreleased]` block.** Read the file from the
   same project root as ROADMAP.md. Extract everything between
   `^## \[Unreleased\]` and the next `^## ` line. Each non-empty
   markdown bullet under it (`^- ` or `^  - `) contributes its first
   80 characters as a signal phrase.
2. **Recent commit subjects.** `git log --oneline -n 5
   --format=%s` from the project root. Skip subjects whose body
   matches `^\d+\.\d+\.\d+:` (release commits) or `^Merge ` /
   `^Revert ` (mechanical). Keep subject up to first `—` /  `:` so
   long descriptive titles get the meaningful slice.

"Currently being tackled" is a **peer category** filter, treated
the same way as the four emoji categories: a bullet renders iff
ANY of its enabled category memberships matches (inclusive OR).
A current-work bullet whose emoji category is filtered off still
renders if "Currently being tackled" is checked, and vice versa.

The yellow left-border highlight (4 px, ToolUse palette `#E5C24A`)
is applied to every rendered bullet whose payload matches a signal
phrase — independent of which checkbox kept the bullet visible.
A bullet that matches no signal phrase is *not* a current-work
candidate. If the signal set is empty (Unreleased block absent, no
recent commits), no highlights are shown — the feature is silent
when there's nothing to point at.

### Live update

`QFileSystemWatcher` on the canonical roadmap path *and* the local
`CHANGELOG.md` (if present). 200 ms debounce timer (matches the
0.7.37 / 0.7.38 dialog pattern). Reuses the same scroll-preservation
shape:

- `m_lastHtml` (a `QString`) holds the last rendered
  HTML; identical regenerated HTML short-circuits before `setHtml`.
- Capture vbar position before `setHtml`, restore with
  `qMin(saved, vbar->maximum())` after.
- "Was at bottom" pin: if the user was within 4 px of the maximum
  scroll position before refresh, snap to the new maximum after.

### Theme

Body text colour, link colour, h-tag colour pulled from
`Themes::byName(currentTheme)`. The current-work yellow border is
fixed (`ClaudeTabIndicator::color(Glyph::ToolUse)`) since it must
read as "this is the active item" regardless of theme — same
rationale as the dot palette.

## Out of scope

- Editing the roadmap from the dialog. Read-only.
- Markdown linting / structure warnings. The dialog renders whatever
  the file contains.
- Watching commits for live current-work updates. The signal set is
  recomputed on dialog open + on `ROADMAP.md` / `CHANGELOG.md` change
  events; new commits don't trigger a refresh until one of those two
  files changes (cheap and good enough).
- Per-tab roadmap dialogs. One dialog per `MainWindow` (raised on
  re-click).
- Cross-tab coordination. Each `MainWindow` has its own button +
  dialog scoped to its active tab.

## Architectural invariants enforced by tests

`tests/features/roadmap_viewer/test_roadmap_viewer.cpp` —
source-grep + pure-helper harness, no full Qt widget tree.

- INV-1 `RoadmapDialog::renderCardsHtml` exists as a static method on
  `RoadmapDialog` (header source-grep).
- INV-2 Filter behaviour: feeding `renderCardsHtml` a multi-bullet
  input with one of each emoji (`✅ shipped`, `📋 planned`, `🚧 in
  flight`, `💭 considered`), every section expanded — toggling each
  category bit off drops only that category's card and keeps the
  rest; all bits off keeps none. (A bullet with no status emoji is
  not a card; ANTS-1263 dropped the v1 "always rendered" clause.)
- INV-3 Status emojis + filter bits recognised: source-grep on the
  renderer for the four ROADMAP-legend emojis (`✅`, `📋`, `🚧`, `💭`)
  so a future emoji change doesn't silently misclassify lines, plus
  the five filter bits (`ShowDone`, `ShowPlanned`, `ShowInProgress`,
  `ShowConsidered`, `ShowCurrent`) — four map to emoji categories
  and the fifth is the CHANGELOG-derived "currently being tackled"
  signal.
- INV-4 Current-work highlight: rendering with a `currentWorkSignals` set
  whose phrase matches a bullet puts `rm-current` on that card's row.
- INV-5 Empty signal set means no highlight: the same input with empty
  `currentWorkSignals` produces no `rm-current` row.
- INV-6 Button hide-when-no-roadmap: `MainWindow::refreshRoadmapButton`
  source-grep — must contain a path-probe before any
  `m_roadmapBtn->show()` call, must `hide()` on the absence branch.
- INV-7 Live-update reuse: `RoadmapDialog::rebuild` / paint method
  source-grep contains the scroll-preservation triple
  (`maximum`, `qMin`, capture-before-setHtml).
- INV-8 Case-insensitive filename match: button-probe source contains
  `Qt::CaseInsensitive` (via `QDir::entryList` filter or
  `compare(..., Qt::CaseInsensitive)`).
- INV-9 Wired into MainWindow: `mainwindow.cpp` constructs an
  `m_roadmapBtn` and wires its `clicked` signal to a slot that
  instantiates `RoadmapDialog`.
- INV-10 Tab-switch refresh: `refreshStatusBarForActiveTab` calls
  `refreshRoadmapButton()`.
- INV-11 `extractToc` returns the headings in document order with
  matching levels, raw text, and anchor names of the form
  `roadmap-toc-N` — verified against a known multi-level input.
- INV-12 moved to `roadmap_dialog_cards` INV-27, which checks every
  heading's `<a name="roadmap-toc-N">` anchor against its TOC entry
  (ANTS-1263).
- INV-13 The dialog wires a TOC list widget (`m_toc` + objectName
  `roadmap-toc`) into a `QSplitter` next to the viewer, and connects
  list-item activation to `scrollToAnchor` (source-grep on
  `roadmapdialog.cpp`).
- INV-14 The Close button is a plain `QPushButton` (no
  `QDialogButtonBox`) wired directly via `&QPushButton::clicked` →
  `&QDialog::close`. 0.7.43 used `QDialogButtonBox::Close` with a
  defensive direct-clicked connection, but the click was still
  dropped on KWin/Wayland (user report 2026-04-28). 0.7.50
  retired QDialogButtonBox here entirely — per QTBUG-79126 the
  role-dispatch path is itself an aggravator. Source-grep ensures
  `QDialogButtonBox` does not reappear and `QPushButton::clicked`/
  `QDialog::close` are present.
- INV-15 `renderCardsHtml` draws no HTML comment and no `---` rule as
  text on the Full tab. A comment is a block that starts a line with
  `<!--` and runs to the line holding `-->`, as in Markdown. A comment
  quoted inside a sentence stays.
- INV-16 (ANTS-5611) On the Full tab, a prose line of `renderCardsHtml`
  shows no Markdown quote marker and no link markup. A leading `>` is
  dropped, and a quote line holding nothing else draws no row.
  `[text](target)` shows as `text` alone; the link stays unclickable
  (see *Dialog*). Link markup inside a backtick code span is kept as
  written, and a bare `[ID]` with no `(target)` is untouched.
- INV-17 (ANTS-7010) A heading or bullet inside an INV-15 comment is
  neither a section nor an item: `parseBullets`, `RoadmapIndex::buildIndex`,
  `extractToc` and `renderCardsHtml` all skip it, so a later heading with
  the same title keeps the slug and anchor it would have without the
  comment. A `<!--` in a bullet's body opens no comment, and a comment
  never closed hides nothing.
- INV-18 (ANTS-7023) A heading or bullet inside a fenced code block
  (`RoadmapIndex::bulletScopedFenceMask`) is neither a section nor an item
  to the same walks, nor to the History tab's section reversal, so slugs
  and anchors agree in both sort orders. A `<!--` inside a fence opens no
  comment. The fenced lines still show as text on the Full tab. A fence
  opened in an item's body and never closed ends with that item, so the
  sections and items after it are still read.

## Rationale

The ROADMAP.md is the canonical record of where the project is
heading and where it's been. Today the only way to consult it is to
type `cat ROADMAP.md` in a terminal — which (a) defeats the
ant-terminal's-own-features story, and (b) doesn't surface "what's
in progress now" without scanning 2 000+ lines.

A status-bar button + filterable dialog turns the document into a
first-class navigation surface, the same way `Background Tasks` and
`Review Changes` did for their respective signals. Re-using the
0.7.37 / 0.7.38 scroll-preservation pattern keeps the dialog's live-
update UX consistent with its siblings.

Visibility gating on `ROADMAP.md` presence keeps the chrome clean for
terminals running outside any project root — the user's morning
"open terminal in `/tmp` to scratch" session shouldn't show a Roadmap
button pointing at nothing.
