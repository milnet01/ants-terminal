# Feature: coloured text uses the theme's own 16 colours (ANTS-8013)

## Contract

- **INV-1.** Text a program prints in ANSI colour `n` (0-15), as foreground,
  background or underline, by any of the SGR forms that name it, is drawn in
  the theme's `ansi[n]`.
- **INV-2.** A theme change recolours the text already printed: on the screen,
  in the scrollback, on the main screen behind the alternate one, in the pen,
  and in the copy of the screen shown while the view is scrolled up. It goes by which colour it is, not by its value: two that look alike in
  one theme part in the next.
- **INV-3.** A theme change leaves a colour given as red, green and blue, and
  colours 16-255, as they are, though one may look like an ANSI colour. An
  ANSI colour that looks like the old default text colour stays that ANSI
  colour.
- **INV-4.** RIS (`ESC c`) keeps the theme's 16 colours.
- **INV-5.** Bright black, which programs print quiet text in, stands 4:1 or
  more from the background in every built-in theme.

A saved session stores the drawn colours, so text restored from one keeps the
colours it was saved with.

## Test

`test_terminal_theme_colours.cpp` feeds escape sequences to a real
`TerminalWidget`'s grid and reads the cells.
