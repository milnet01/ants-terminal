# Screenshots

UI captures referenced by `packaging/linux/za.co.antsprojectshub.AntsTerminal.metainfo.xml`
and rendered by GNOME Software / KDE Discover / Flathub's store tile.

## Current set

| File | Caption |
|------|---------|
| `01-main-terminal.png` | A Claude Code session, with its status, model and memory use in the bottom bar |
| `02-review-changes.png` | Review Changes — what changed in the project's files, in one coloured view |
| `03-project-audit.png`  | Project Audit — pick the code checks to run |

## Replacement policy

- Keep filenames numeric-prefixed (`NN-name.png`) so the ordering
  survives sort; the metainfo block renders in file order.
- Width ≈ 1920px is the Flathub sweet spot (small enough for the
  store tile at ~620px, large enough for hi-DPI detail-view).
- Show a made-up project and user, never a real one: these files are public.
- A new picture changes the metainfo caption, `width` and `height` too.
- Update the metainfo `<screenshots>` block in the same commit as
  any file rename — URLs are baked in literally.
