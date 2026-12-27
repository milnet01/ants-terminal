# The Claude panel's Drawings page

ANTS-7219. The panel's Drawings page keeps the diagrams Claude draws in a
terminal, to page back through. It shows one at a time, with its place, its
time, and buttons for the older one, the newer one and the full size.

Ants does not draw the diagrams. Claude Code, with a plugin such as
cc-intelligent-ui, sends them as Kitty pictures, and such a plugin can send
every reply as pictures. So the chat's transcript says which pictures to keep.

Drawings are kept in memory while their terminal lives and are gone after a
relaunch. A reply the plugin cuts into several pictures gives several drawings,
some of them text.

## Invariants

- **INV-1** — a picture belongs to the newest reply text written before it. It
  is kept when that text holds a `typst` or `mermaid` block, is at most 30
  seconds older, and was first drawn at most 2 seconds before: a later picture
  is a redraw. The text may reach the transcript shortly after its picture.
- **INV-2** — a picture sent again within that time under its own id, or with
  the same content under another, is kept once.
- **INV-3** — a terminal's drawings take at most `kMostBytes`; the oldest go
  first. They go with their terminal. Pictures waiting to be judged are
  bounded too, and one past the bound is not kept.
- **INV-4** — the page shows the current terminal's newest drawing, and moves
  to a newer one only from the newest. A picture is scaled down to fit, never
  up. Full Size opens it unscaled. The page does not hold the panel wide, and a
  click in it leaves the keyboard with the terminal.
- **INV-5** — the grid reports each picture a program sends over the Kitty
  protocol, never a query or a stored picture shown again. The window offers
  each to the store.
- **INV-6** — drawings are collected only while `claude_panel` is on. A text
  written before it was last switched on is not collected.
