# Feature: the roadmap dialog's rebuild reads only what moved, and says when it cannot read

## Invariants

**INV-1 — an oversized live roadmap is reported, not cut.**
`RoadmapDialog::loadMarkdown(path, false, &err)` on a live file larger than
the 64 MiB assembled cap returns empty text and sets `err` to a sentence
naming the path.

**INV-2 — an unreadable live roadmap is reported, not blank.** The same call
on a path that does not open returns empty text and sets `err` naming the
path. The dialog shows "Could not read this roadmap." with that sentence.

**INV-3 — the source is read once per change.** Two rebuilds with no input
file changed read the roadmap source once. Changing the live file makes the
next rebuild read it again. Observed through `sourceReadsForTest()`.

**INV-4 — an empty shipped-date answer is kept.** A sibling `CHANGELOG.md`
with no dated release is parsed once across rebuilds, not once per rebuild.
Observed through `shippedDateParsesForTest()`.

**INV-5 — the recent-commit `git log` does not hold the GUI thread.** Right
after the dialog is constructed in a repository, the run is in flight and no
subjects are in hand. After the event loop runs, the fixture commit's subject
is.

**INV-6 — the current-work tint follows the ToolUse colour.**
`src/roadmapdialog.cpp` carries no `rgba(229,194,74` literal, and the card
stylesheet still renders `.rm-cur{background:rgba(229,194,74,0.08);}`.

**INV-7 — searching and clearing read each variant once.** The first search
character switches to the live roadmap plus its archives and reads them.
Clearing the box goes back to the live roadmap without reading it again, and
searching again reuses the archive read. Observed through
`sourceReadsForTest()`, with an archive heading on screen as the control.

**INV-8 — a filter toggle reuses the source walk.** The line split, masks,
slugs, section index and contents entries are built once per read and sort
order, and the contents pane is refilled only when one of those changes.
Observed through `sourcePrepsForTest()` and `tocFillsForTest()`; changing the
file builds and refills once each, as the control.

**INV-9 — current-work matches are worked out once per read and signal set.**
Rebuilds with the same read and signals do not match the records again; a
new `[Unreleased]` line does, once. Observed through
`currentFlagBuildsForTest()`.

**INV-10 — a render looks the matches up.** `renderCardsHtml` given
`currentFlags()` renders what it renders without them; given flags saying
"not current", it tints no card; given flags for another number of records,
it ignores them.

**INV-11 — the plain search finds a word in one field and a match across
two.** A search without a space matches any one field, in any case; a search
spanning the headline and the layman line still matches.

## Rationale

The ANTS-5088 performance pass found these costs in the roadmap dialog.
`rebuild()` runs per debounced keystroke and per filter toggle, so each one
was paid while typing.

## Test surface

`test_roadmap_dialog_rebuild_cost.cpp`, in the `test_dialogs` bundle. INV-1
uses a sparse file, so nothing large is written. INV-5 builds a one-commit
repository and skips when git is absent.

## Regression history

- **ANTS-5088:** the defects above. Locked by this spec.
- **ANTS-7341:** every render matched each record against every current-work
  signal, and the search joined four fields per record. INV-9 to INV-11.
