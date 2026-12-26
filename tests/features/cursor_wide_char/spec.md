# The cursor covers a double-width character

ANTS-4286.

## Contract

1. **INV-1.** On a double-width character, the block, underline and outline
   cursors and the glow span two cells. On any other cell they span one.
2. **INV-2.** The character under a block cursor keeps its cell's bold and
   italic font.
3. **INV-3.** A blink repaints everything the cursor drew, the glow included.

Right-to-left text is out of scope.

## Test

`test_cursor_wide_char.cpp` drives an offscreen `TerminalWidget`, in
`test_chrome`. The cursor's extent is the area where a render with the cursor
shown differs from one with it hidden.
