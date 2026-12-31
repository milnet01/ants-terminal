# Feature: import, try and save colour themes (ANTS-7878, ANTS-7879, ANTS-7881, ANTS-7880)

View → Themes → Import Theme… takes a theme file someone shared, says in plain
words what Ants's checks found, and adds it to the Themes menu once the user
agrees. The file format is in [`docs/themes.md`](../../../docs/themes.md).
The report links to that guide. Save Current Theme As… makes a file to edit or share.

## Invariants

- **INV-1** — The report names each colour that is not one, or is see-through, and
  a missing `bg_primary`, `text_primary` or `accent`, with what Ants uses instead. It says how many of the 16 terminal colours are set, each part
  Ants does not use, and text that is hard to read. A sound file gives none.
- **INV-2** — A file that cannot be read, is over 1 MB, is no JSON object, or has a name a
  menu cannot show is refused with its reason, and nothing is written.
- **INV-3** — The report says when the theme takes the place of one that comes
  with Ants, or overwrites the user's own. Nothing is added before the user agrees.
- **INV-4** — Adding writes one file to the user's themes folder. It overwrites the file of the
  user's theme of the same name, and no other file. A theme without a name gets the name of
  the file it came from.
- **INV-5** — The theme is in every window's menu at once, with no restart. "Use it now"
  switches to it.
- **INV-6** — Reading the themes again also repaints the theme on screen, where
  its file has changed. It does not save it as the user's choice, and leaves each
  terminal's opacity alone.
- **INV-7** — Saving starts in the home folder with `<current theme> copy.json`.
  The saved file has all the colours and the 16 terminal colours. Its name is the
  file's base name and follows the import name rule. It reads back with the same
  colours and no new notes. A failed write says why.
- **INV-8** — Saving adds `.json` before checking for an overwrite. Saving in the
  user's themes folder uses the same reload as Reload User Themes.
- **INV-9** — Try It shows the candidate in the importing window alone, with
  each terminal's opacity left as it was. Turning it off or closing the report
  in any way restores the theme. A refused file cannot be tried.
- **INV-10** — Trying writes nothing and makes no entry in the Themes menu.
  The tried colours stay out of saved sessions. A newer theme choice wins.
  Adding still follows the Use it now checkbox.

## Reload

A relaunch into the updated app brings the menu entries and the guide link.
Adding or saving in the themes folder reloads the menus at once. Try It repaints
at once and ends with the report. The guide opens from the report or README.
There is no running state between uses.
