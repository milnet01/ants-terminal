# Feature: open a commit or a roadmap item from terminal text

ANTS-7882. Ctrl+click, or a context-menu entry, on a commit hash opens that
commit; on an id such as ANTS-1234 it opens that roadmap item.

## Contract

Text is not underlined or recoloured, because a word shaped like a hash may
name nothing. The pointer becomes a hand while Ctrl is held. Whether the
commit or item exists is checked when it is opened, against the folder of the
tab's shell; when it does not, the status bar says so. A link or a file path
at the same place wins. While a program reads the mouse, Shift is needed too,
as it is for links.

## Invariants

**INV-1 — only a word standing alone is a reference.** 7 to 40 lower-case hex
digits with at least one 0-9, or a capital-letter prefix, a dash and a number.
Part of a UUID, a path, a branch or a longer word is not one. Each end of a
range such as `9a9d19d..f43ae21` is.

**INV-2 — Ctrl+click on a reference reports it, and a plain click does not.**
A web link at the same place is opened as a link.

**INV-3 — an item is found in the roadmap or its archives, by its own line.**
An id that is only mentioned in another item is not an item.

**INV-4 — the commit window shows one commit:** its message, its files and its
diff, and nothing of the working tree. A program the repository's settings
name is not run.

**INV-5 — the roadmap window shows the item whatever filters were saved,** and
leaves those saved filters as they were. A search by id opens the section
holding the item and leaves the others out.

## Not tested

The main window's lookup between the click and the two windows.
