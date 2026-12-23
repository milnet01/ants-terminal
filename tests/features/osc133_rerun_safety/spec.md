# Feature spec: re-running a command is safe (ANTS-5029)

Re-run Last Command types the newest finished OSC 133 command block into the
shell and presses Enter. Two defects made that unsafe.

1. Program output can print its own OSC 133 markers. The HMAC verifier is off
   unless the terminal has a key (ANTS-6441), so a crafted file could plant a forged
   block, and re-run would type its text unconfirmed.
2. Prompt regions store global line numbers (scrollback index plus screen
   row). Once the scrollback is full, each new line evicts the oldest, and the
   stored numbers were never shifted. A re-run could then read the wrong line.

The user decided on 2026-09-11: re-run asks first, showing the exact
command, only when the markers are unsigned.

## Invariants

- **INV-1 — regions follow eviction.** After the scrollback reaches its cap
  and evicts lines, a prompt region's `endLine` still names the line holding
  its command text.
- **INV-2 — an evicted region is dropped.** A region whose prompt line
  (`startLine`) has been evicted is removed from `promptRegions()`.
- **INV-3 — an unsigned re-run confirms.** `TerminalWidget::rerunCommandAt`
  writes the command straight to the PTY only when
  `osc133HmacEnforced()` is true, the region is `fromTabShell` (INV-12) and
  the command is one line; the text of a
  command typed over several lines also holds the shell's continuation
  prompts (ANTS-6107). Otherwise it shows the command in a
  confirmation dialog and writes it only when the user accepts.
- **INV-4 — a region keeps its id (ANTS-5078).** Every region gets a unique
  non-zero `id`. `TerminalGrid::promptRegionIndexById` finds a region by that
  id after the cap or eviction drops regions in front of it, and returns -1
  once the region itself is dropped.
- **INV-5 — the context menu names a block by id (ANTS-5078).**
  `menu.exec()` and the Share dialog run an event loop, and output arriving
  there can shift or drop regions. So the block actions in
  `TerminalWidget::contextMenuEvent` capture the region's `id` and look it up
  when they run, never an index taken before the menu opened.

## Test scope

INV-1, INV-2 and INV-4 drive `TerminalGrid` through `VtParser`, headless.
INV-3 is a source scrape of `rerunCommandAt`, and INV-5 of
`contextMenuEvent`, because both need a live `TerminalWidget` and a modal
dialog.

## Added 2026-09-26 (code audit)

- **INV-6** — a standalone CSI 3J clears the scrollback and drops every prompt
  region that pointed into it, through the same shift an eviction applies.
  Test: `Inv6ClearScrollbackDropsRegions`.
- **INV-7** — a width change whose reflow pushes screen lines into the
  scrollback leaves it within `setMaxScrollback`'s cap. Test:
  `Inv7ReflowKeepsTheScrollbackCap`.
- **INV-8** (ANTS-7033) — a width change renumbers the prompt regions with
  the lines it re-wraps: in the scrollback, on the screen, and on the saved
  main screen while the alternate screen runs. Each region's `startLine`,
  `endLine` and `outputStartLine` still name its prompt, command and output
  lines. Tests: `Inv8RegionFollowsAReflowedScrollback`,
  `Inv8RegionFollowsAReflowedScreen`, `Inv8RegionFollowsTheSavedMainScreen`.

## Added 2026-12-23 (ANTS-6107)

- **INV-9 — output is never the command.** The grid records the command when
  C arrives, from the cells between B and C, and `commandTextAt` returns that
  record. Nothing the command prints, moves or erases changes it. When C is
  not on a later line than B, or either is missing, it is empty, and the menu
  offers neither re-run nor Copy Command. Test:
  `Inv9OutputIsNeverTheCommand`.
- **INV-10 — the text is what was typed, or empty.** Rows the grid wrapped at
  the right edge are joined with nothing between them and keep their spaces; a
  line break there would run the first part of the command alone. A wide
  character adds no space. The record is empty where the cells do not tell: a
  wrapped row ending in two blanks, or in one before a wide character, and a
  width change after the last B. Tests: `Inv10WrappedCommandIsOneLine`,
  `Inv10AnUnclearCommandIsNotGuessed`.
- **INV-11 — the shell can send the text.** A `cmd=` parameter on C,
  percent-encoded UTF-8 of at most 4096 bytes, is the command, whatever the
  screen shows. One that is longer, not UTF-8, or holds a control character
  other than a line break leaves the record empty. Its writer is
  `tests/features/osc133_prompt_rebuild/spec.md` INV-3. Test:
  `Inv11CommandSentWithC`.

## Added 2026-12-23 (ANTS-8037)

A signature says that a shell with the key made the marker, not when or in
which tab, and nothing about the text on the screen. A recorded session
printed again carries valid markers around whatever its editor put between
them. A file can also leave text to the right of the next prompt, where it
reads as the end of the typed command.

- **INV-12 — re-run asks unless this tab's shell sent the text.** Each tab
  makes an id and gives it to its shell as `ANTS_OSC133_TAB`; the shell
  integration puts it before the prompt id, so the signature covers it. A
  region is `fromTabShell` only when A carries this tab's id with a prompt id
  no A has used before, and the first C carries the same prompt id and a
  `cmd=`. The rest are still drawn as blocks, so a shell with an older hook,
  on a remote machine, or attached from another tab keeps its marks; re-run
  asks first. A terminal reset keeps the id and the used prompts. Tests:
  `Inv12OnlyThisTabsShellIsTrusted`, `Inv12TheShellGetsTheTabsId`. The
  hooks' half is `tests/features/osc133_sign_helper/spec.md` INV-7 and
  `tests/features/osc133_prompt_rebuild/spec.md` INV-3, and Flatpak's
  `tests/features/flatpak_host_shell/spec.md` INV-8.
