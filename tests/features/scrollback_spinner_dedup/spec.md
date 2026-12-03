# scrollback_spinner_dedup — ANTS-1188

> **Status:** Locked. Ants keeps scrollback clean for Claude Code's inline
> spinner redraw; ANTS-1188 is closed as not reproducible.

## Problem

User report 2026-05-08: Claude Code's `Tempering…` spinner lines piled up
in scrollback instead of updating in place. The live view was fine; the
history held one copy per frame.

## What Claude Code sends

The test uses Ink's log-update redraw. Each frame erases the previous one
upward, line by line (`CSI 2K`, then `CSI 1A`), returns to column 1
(`CSI G`) and writes the new frame, each line ending in a line feed. The
cursor moves up before any new line feed, so at the bottom of the screen a
redraw scrolls nothing into history.

**Unverified:** that Claude Code's inline style sends exactly this. Its
bundle is compiled, and no capture in that style has been taken.

In its full-screen style (`"tui": "fullscreen"`) it positions the cursor
absolutely and sends no line feed at all, so nothing reaches scrollback
either.

## Invariants

- **INV-1 — an inline redraw at the bottom leaves history clean.** On a
  10 × 40 grid filled to the bottom, the first frame, then twenty redraws as
  above, leave `scrollbackSize()` where the first frame left it, with no
  `Tempering` row in scrollback, and live row 7 shows the last frame's
  `(20s)`. *Test:* `ScrollbackSpinnerDedup.InkRedrawAtBottomLeavesHistoryClean`.
- **INV-2 — plain lines still scroll.** Five lines written at the bottom of
  a full screen add five rows to scrollback. *Test:*
  `ScrollbackSpinnerDedup.PlainLinesStillScroll`.

**Control.** The same frames written with no erase put at least ten
`Tempering` rows into scrollback
(`ScrollbackSpinnerDedup.FramesWithoutEraseDoPileUp`). It shows INV-1's
assertions see the pile-up the report describes.

## Reopen when

Someone sees the pile-up again. Then capture the raw bytes with Claude Code
in its inline style and add them to this test as a replay. A spinner line
wider than the window wraps into two rows that Ink counts as one, so Ink
erases one row too few; that happens in any terminal and is Claude Code's to
fix, not Ants's.

## Test surface

`test_scrollback_spinner_dedup.cpp` feeds byte strings through `VtParser`
into a `TerminalGrid` (`test_vt` bundle). No GUI.
