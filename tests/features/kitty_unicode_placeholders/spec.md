# Feature contract — Kitty Unicode placeholders

ANTS-7203.

## Motivation

The Kitty graphics protocol can place an image through text: a program
stores the image with a virtual placement (`U=1`), a box of cells, then
prints U+10EEEE cells. Each cell names its image by its foreground colour,
its placement by its underline colour, and its row and column in the box by
combining marks (<https://sw.kovidgoyal.net/kitty/graphics-protocol/>,
"Unicode placeholders"). Claude Code draws images this way, and the
cc-intelligent-ui plugin needs it. Claude Code also sends an image as a file
path (`t=f`) rather than its bytes.

## Invariants

- **INV-1.** A combining mark maps to its index in kitty's
  rowcolumn-diacritics table (U+0305 is 0, U+030D is 1, U+1D244 is 296);
  any other code point maps to -1.
- **INV-2.** A placeholder cell with a row and a column mark resolves to that
  row and column. Its image id is its 24-bit foreground colour; its placement
  id is its underline colour, or 0 without one. A cell with no foreground
  colour names no image.
- **INV-3.** A cell missing marks inherits from the placeholder cell just left
  of it when both have the same colours: with no marks, the same row and the
  next column; with only a row mark, the next column when the rows match.
  With other colours, or no placeholder to its left, it starts at row 0,
  column 0.
- **INV-4.** A third mark gives the image id's most significant byte, and a
  following two-mark cell of the same row, next column, inherits it.
- **INV-5.** `a=T,U=1` stores the image and records a virtual placement with
  its `c=`, `r=` and `p=`; nothing is placed at the cursor. A lookup with
  placement id 0 returns the newest placement; a placement named by `p=` is
  found by that id. `U=1` naming no stored image replies `ENOENT`.
- **INV-6.** `a=d,d=i` removes the image's virtual placements (with `p=`,
  only that one); `a=d,d=a` leaves them.
- **INV-7.** `t=f` reads the image from the named file. `t=t` does the
  same and deletes the file, only when it lies in a temporary directory and
  its path holds `tty-graphics-protocol`. A path under `/proc` is refused
  with `EBADF`, and so is a file that does not exist, with the same reply.
- **INV-8.** The image is fitted into the box with its aspect ratio kept and
  centred; a run of cells shows the part of the fitted image it covers, and
  nothing when it lies outside it.
- **INV-9.** A placement that gave only `c=` gets its rows from the image's
  aspect ratio; one that gave neither gets both from the image's size in
  cells.
- **INV-10.** Printed to the grid, each placeholder takes one column and keeps
  its marks.
- **INV-11** (ANTS-7204). A colour given as palette index N (`38;5;N`,
  `58;5;N`) stands for id N, not for the RGB value it is drawn in. The same
  RGB value given as `38;2` still stands for its 24-bit id.

## Tests

`test_kitty_unicode_placeholders.cpp`: INV-1 to INV-4, INV-8 and INV-9 call
`kittyph` directly; INV-5 to INV-7 and INV-10 drive `TerminalGrid` through
`VtParser`, and so does INV-11's check of every index.
`test_kitty_placeholder_paint.cpp` draws INV-11's cells in a
`TerminalWidget` and looks for the image's colour.
