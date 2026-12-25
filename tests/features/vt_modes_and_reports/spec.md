# Feature: terminal modes and reports that xterm and kitty have

## Contract

Found by comparing Ants' screens with xterm's and kitty's (ANTS-1004), and by
vttest (ANTS-1003).

- **INV-1** — after `CSI 4 h` a printed character moves the rest of its line
  right by its own width; what passes the last column is lost. `CSI 4 l`, a
  soft reset and a full reset end it. The private mode `CSI ? 4 h` is another
  mode and does not start it.
- **INV-2** — `ESC # 8` fills the screen with `E` in plain colours, whatever
  was there or in use, sets the scroll region to the whole screen and puts the
  cursor at the top left.
- **INV-3** — after `CSI 20 h` a line feed also returns the cursor to the first
  column, and the Return key sends CR LF. `CSI 20 l` and a full reset end it.
- **INV-4** — `CSI 0 x`, `CSI 1 x` and `CSI = c` are answered as xterm answers
  them. With INV-3 this passes vttest's terminal-reports group (SIGN-4).
- **INV-5** — cursor up and down (`CSI A`, `B`, `E`, `F`) stop at the scroll
  region's edge. A cursor already beyond that edge goes on to the screen's.
- **INV-6** — once a program has sent `CSI ? 40 h`, switching between 80 and 132
  columns (`CSI ? 3 h`, `l`) clears the screen, frees the scroll region and
  homes the cursor. The tab keeps its width. Without that opt-in the switch
  does nothing: `tput init` sends it.

## Test

`test_vt_modes_and_reports.cpp`; the Return key is in `legacy_key_modifiers`.
`tools/compare-terminals.sh` covers the rest again, against the two other
terminals and vttest.
