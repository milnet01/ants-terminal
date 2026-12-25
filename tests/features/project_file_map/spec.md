# Feature: the project file map

ANTS-7900. A **File Map** button in the status bar, and Tools → Project File
Map, open a window with every file and folder of the active tab's git
repository: lines, size and, for a folder, totals.

## Contract

Files are the ones git tracks plus new ones it does not ignore. They are read
on a worker, so the window opens at once; closing it stops the reading. A
listing that stops early says so in the window. A click on a column heading
sorts by it, and open folders stay open.

## Invariants

**INV-1 — the listing.** Ignored and deleted files are left out. Each file is
listed once, also in a merge conflict. A name with a space or a non-ASCII
letter reads as it is.

**INV-2 — the numbers.** A last line with no newline counts. A binary file has
a size and no line count. A link has neither, and its target is not read. A
FIFO does not hang the reading.

**INV-3 — a folder's numbers are the totals of what is below it.**

**INV-4 — folders come first in every order.** By lines, files with no count
come last, whichever way the sort runs.

**INV-5 — sorting keeps an open folder open.**

**INV-6 — a folder that is not a git repository gives an error, not an empty
map.**

**INV-7 — the list is painted in the theme's colours.**

## Not tested

The button's place in the status bar, and the limits on files and time.
