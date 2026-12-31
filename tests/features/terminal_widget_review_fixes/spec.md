# Terminal widget: fixes from the 2026-11-06 reviews

ANTS-6654. Small fixes to `TerminalWidget` (and one in `MainWindow`), each
too small for a feature folder of its own. INV-1 to INV-3 and INV-10
to INV-23 build a real widget; the rest read the source, because the code they lock
needs a live PTY, a launched process or a modal dialog.

## Invariants

- **INV-1 — every failed command is reported.** Two commands that each end
  with OSC 133 `D;1`, in two output batches, emit `commandFailed` twice.
  It fires from the grid's command-finished callback, under the same
  budget as `commandFinished`.
- **INV-2 — a bookmark moves with its line.** With scrollback at its cap, a
  bookmarked line pushed further up keeps its bookmark: the stored global
  line is the one that holds the bookmarked text.
- **INV-3 — a rich copy keeps combining marks.** The HTML half of
  `copySelectionRich` holds `e` followed by U+0301 when the cells do.
- **INV-4 — the send preview wraps long lines.** `showSendConfirmation`
  shows the payload in a read-only `QPlainTextEdit` that wraps, and no
  longer cuts a line at 117 characters.
- **INV-5 — an editor launch suits xdg-open and reports failure.**
  `openFileAtPath` drops `--` for `xdg-open` and emits `captureFailed` when
  `QProcess::startDetached` returns false.
- **INV-6 — a recording with no header is not made.** `startRecording`
  checks the header write and the flush; on failure it removes the file and
  emits `captureFailed` before the recording starts.
- **INV-7 — click-to-move counts characters.** `clickToMoveCursor` skips
  wide-character continuation cells when it counts arrows.
- **INV-8 — a plain-text file:// link asks first.** `openHyperlink` asks
  for confirmation on a non-OSC 8 `isLocalFile()` URL before
  `QDesktopServices::openUrl`.
- **INV-9 — reloading settings keeps per-style fonts.**
  `MainWindow::reapplyConfig` does not call `setFontFamily` after
  `applyConfigToTerminal`, which sets the bold and italic families.
- **INV-10 — a block folds only where its fold triangle is drawn.** A
  finished block with output and no later region does not fold through
  `toggleFoldAt` (the right-click menu's action) or `toggleFoldAtCursor`;
  once a later prompt follows it, it does. Paint, click, menu and shortcut
  share one `canFold(regions, index)` rule.
- **INV-11 — Clear Scrollback clears the grid, not the shell's input.**
  `clearScrollback` (the right-click menu's action) empties the scrollback
  and keeps the screen. A bookmark on a cleared line goes; one on the screen
  moves with its line.
- **INV-12 — a recording that cannot open its file says so.**
  `startRecording` on a path it cannot open emits `captureFailed` once and
  does not start.
- **INV-13 — a plain copy skips a wide character's second cell.** Selecting
  `中a` copies `中a`, not `中 a`, as the HTML copy does.
- **INV-14 — a double-click selects a whole word of wide characters.**
  Double-clicking either column of `中` in `中文 x` selects `中文`.
- **INV-15 — the fold shortcut folds the nearest block.** With the cursor
  below two finished blocks, `toggleFoldAtCursor` folds the newer one.
- **INV-16 — a theme change keeps the search bar's look.** With the bar
  open and an invalid regex typed, `applyThemeColors` keeps the toggle
  buttons' checked style and the invalid-pattern border, and gives the box
  and its stored base style the new colours.
- **INV-17 — a triple-click selects the line.** A press, a double-click
  (Qt's second press), then a press select the whole line.
- **INV-18 — folded output is not drawn.** After `toggleFoldAt` folds a
  block, the next prompt paints directly below the fold bar (ANTS-7893).
- **INV-19 — Kitty images on screen are scaled once.** Nine images shown
  through placeholder cells are scaled for the first paint, and a second
  paint of the same screen scales none of them again.
- **INV-20 — scaled Kitty images hold at most 64 MiB.** A copy that would pass
  the limit pushes out the ones drawn longest ago; one over it alone is drawn
  from the source image.
- **INV-21 — a running command raises no "Command Failed".**
  `finishedCommandFailure` is 0 between OSC 133 C and D.
- **INV-22 — a recording starts at zero.** Its times count from
  `startRecording`, not from the opening of the tab.
- **INV-23 — an image partly scrolled off the top shows its rest.**
- **INV-24 — a wheel glide ends.** One notch moves three lines, and the timer
  then stops.
- **INV-25 — a jump stops a glide.** Shift+End, Shift+Home, Shift+PageUp and
  PageDown, a jump to a line and the jump to the bottom each drop what is left
  of a wheel glide.
- **INV-26 — a frame finished inside a batch is shown.** When one batch ends a
  synchronized-output block (mode 2026) and opens the next, the screen shows
  the frame just finished.
- **INV-27 — a selection moves with its lines** when old lines leave the full
  scrollback, and goes when all its lines have left.
- **INV-28 — a session log that cannot be opened turns logging off** and emits
  `captureFailed` once.
- **INV-29 — a recording that cannot be written stops and says so**, also when
  the failure shows only at the last flush.
- **INV-30 — a selection started with Shift keeps the mouse** until the button
  is up, though Shift is let go first and the program takes the mouse.
- **INV-31 — a right-click the program takes opens no menu.** Shift+right-click
  and the menu key do.
- **INV-32 — a cancelled scratchpad send keeps the text.** The pad is emptied
  once the text is sent.
- **INV-33 — a held view keeps its links.** While the screen is held for a
  scrolled-up view, its links are the held rows', as its text is.
- **INV-34 — a file goes to its default application only once agreed.** Only
  `xdg-open` asks; a named editor opens at once.
- **INV-35 — a trigger matches a line without its padding**, so `done$` fires.
- **INV-36 — a reopened search bar searches for the text it shows.**
- **INV-37 — a new width keeps bookmarks and search matches on their text.** A
  selection is cleared, since a re-wrap moves its columns.
- **INV-38 — only a bare Right arrow takes the suggestion.** Alt+Right reaches
  the shell.
- **INV-39 — a risky paste is seen in every form.** The shell after the pipe
  may be named by its path, or started by `env` or `sudo`, and the pipe may be
  `|&`. The one-character controls U+0080 to U+009F count as controls.
- **INV-40 — a session log that filled up or failed stays off** until logging
  is switched off and on. A failed write says so once.
- **INV-41 — a picture folder need not exist yet.** Its nearest existing parent,
  links followed, must be inside the home folder.
- **INV-42 — Enter searches the text just typed**, and a closed search bar
  searches nothing.
- **INV-43 — the second of two fast middle-clicks pastes too.**
- **INV-44 — a link template keeps a reference to a group its pattern lacks.**
- **INV-45 — the search bar and the scratchpad follow a resize.**

## Regression history

- **ANTS-8078:** INV-38 to INV-45, from the 2026-12-24 full review.
- **ANTS-8069:** INV-24 to INV-37, from the 2026-12-24 full review.

- **ANTS-6654:** each invariant above was a finding of the 2026-11-06
  reviews (`docs/reviews/close-findings-2026-11-06.md`).
- **ANTS-6969:** INV-10. The right-click menu and the fold shortcut folded
  the newest block, which shows no fold triangle (review row 517).
- **ANTS-7039:** INV-11. The action wrote CSI 3J to the PTY, which the shell
  read as typed input, so the scrollback was never cleared.
- **ANTS-7040:** INV-12. A failed open returned with no message.
- **ANTS-7045:** INV-13. The continuation cell was copied as a space (the
  user chose to skip it, 2026-11-28).
- **ANTS-7241:** INV-14. A wide character's second cell counted as a word
  break, so the selection stopped after the first character.
- **ANTS-7110:** INV-15. The shortcut scanned from the oldest block and
  folded it.
- **ANTS-7253:** INV-16 to INV-18. The search bar was styled in two places
  that disagreed; the double-click press was not counted as a click; paint
  never checked `folded`.
- **ANTS-7381:** INV-19. The scaled-copy cache kept eight copies and
  evicted the oldest, so nine images on screen were rescaled every frame.
- **ANTS-8046, ANTS-8055, ANTS-8054, ANTS-8043:** INV-20 to INV-23, from the
  2026-12-23 full review.
