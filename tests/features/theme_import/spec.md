# Feature: import a theme file (ANTS-7878)

View → Themes → Import Theme… takes a theme file someone shared, says in plain
words what Ants's checks found, and adds it to the Themes menu once the user
agrees. The file format is in [`docs/themes.md`](../../../docs/themes.md).

## Invariants

- **INV-1** — The report names each colour that is not one, or is see-through, and
  a missing `bg_primary`, `text_primary` or `accent`, with what Ants uses instead. It says how many of the 16 terminal colours are set, each part
  Ants does not use, and text that is hard to read. A sound file gives none.
- **INV-2** — A file that cannot be read, is over 1 MB, is no JSON object, or has a name a
  menu cannot show is refused with its reason, and nothing is written.
- **INV-3** — The report says when the theme takes the place of one that comes
  with Ants, or overwrites the user's own. Nothing changes before the user agrees.
- **INV-4** — Adding writes one file to the user's themes folder. It overwrites the file of the
  user's theme of the same name, and no other file. A theme without a name gets the name of
  the file it came from.
- **INV-5** — The theme is in every window's menu at once, with no restart. "Use it now"
  switches to it.
- **INV-6** — Reading the themes again also repaints the theme on screen, where
  its file has changed. It does not save it as the user's choice, and leaves each
  terminal's opacity alone.

## Reload

A relaunch brings the menu entry. After that a theme needs none. It has no
stop or start control: nothing runs between one import and the next.
