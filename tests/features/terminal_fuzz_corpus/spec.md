# Feature: any bytes a program prints leave the terminal in a sound state

## Contract (ANTS-1005)

`tests/fuzz/terminal_input_check.h` runs one input through `VtParser` and
`TerminalGrid`, with resizes between any two bytes.

- **INV-1** — the bounds hold: the cursor and scroll region lie on the screen,
  scrollback stays under its cap, every row has the screen's width, no wide
  character lacks its other half, and combining marks, links and prompt regions
  lie inside the lines they belong to.
- **INV-2** — the same input fed whole and one byte at a time leaves the same
  screen, scrollback, wraps, marks and cursor.
- **INV-3** — every file in `tests/fuzz/corpus/` passes both.

`tools/fuzz-terminal.sh` searches for inputs that break INV-1 or INV-2. Each
one it finds becomes a test by saving its file to `tests/fuzz/corpus/`.

## Test

`test_terminal_fuzz_corpus.cpp` replays the corpus.
