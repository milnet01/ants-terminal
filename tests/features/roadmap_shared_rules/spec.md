# Feature: the roadmap code keeps one copy of each shared rule

## Invariants

**INV-1 — one pass-designator pattern.** `RoadmapParse::passDesignatorRegex()`
spells the `<major>.<minor>[.<SUB>]` shape. The heading pattern, the designator
check, `passIdFromDesignator`, `designatorFromPassId` and the malformed-pass
refusal build from it. `roadmapparse.cpp`, `passheadingwrite.cpp` and
`remotecontrol_roadmap_shared.cpp` spell the SUB class `[A-Za-z][A-Za-z0-9]*`
once between them.

**INV-2 — link keys come from the type.** `RoadmapLinks::keyFor` reports a
link under its type with `_` for `-`, read from the other end under the
reverse name of an authored type. `roadmaplinks.cpp` spells no forward key.
Every type in `RoadmapParse::authoredLinkTypes()` has a reverse name, so a new
authored type cannot report both ends under one key.

**INV-3 — one dialect test.** `RoadmapRender::isPassHeadings()` is the only
place `roadmaprender.cpp`, `roadmapwrite.cpp` and `roadmapsource.cpp` compare
a dialect or a parsed record's format with `"pass-headings"`. `RoadmapRender::itemText()` picks an item's
emitter: `passBlockText()` for pass-headings, `bulletText()` otherwise.

**INV-4 — one section walk.** `RoadmapIndex::SectionWalk` skips quoted
lines and slugs each H2/H3 in document order. `buildIndex`, both bullet
parsers in `roadmapparse.cpp` and the dialog's `headingSlugsInWalkOrder` walk
sections through it, so they give a heading the same slug.

**INV-5 — one dialect lookup.** `RoadmapRender::dialectOf()` reads a project's
stored dialect: an absent row is ants-v1, a failed query is no answer.
`roadmapwrite.cpp` and `roadmapsource.cpp` read it only through that function.
The failed-query branch stays covered by
`RoadmapWriteHalf.Ants5087UnreadableDialectRefusesTheWrite` and
`RoadmapRenderPassHeadings.Ants6648FailedDialectLookupIsAStoreFailure`.

**INV-6 — one trailer-key list.** Every pattern in `roadmapparse.cpp` that
names the trailer keys together builds them from `RoadmapParse::trailerFields()`,
so `roadmapparse.cpp` spells no `Kind|…` alternation by hand. The parse tests
cover what each pattern matches.

**INV-7 — one head scan.** `RoadmapParse::headLineWith()` finds the first of
a file's opening `kGeneratedNoticeWindow` lines holding a needle, or -1.
`roadmaprender.cpp`'s notice and marker helpers and `findIdHighWaterMark` ask
it, so the window is applied in one place.

**INV-8 — one file-head assembly.** `RoadmapRender::assembleFile()` builds a
rendered file's head in one order: the format marker (ants-v1 only), the
generated notice under it (at the top of a pass-headings file), then on the
live file the id mark under the notice. An archive and a pass-headings file
carry no id mark. ANTS-7418.

**INV-9 — the dialog's status glyphs come from the parser.** `roadmapdialog.cpp`
reads every status glyph from `RoadmapParse::kEmoji*`; no string or pattern
in it spells one. ANTS-7420.

**INV-10 — one block end for the blame walk.** `lastTouchFromBlame` finds
where a 🚧 bullet's block ends with `RoadmapIndex::bulletBlockEnd`, so the
"Updated" date covers the same lines the parser reads as the item. Its
behaviour stays covered by `tests/features/roadmap_last_touch_blame_worker`.
ANTS-7420.

**INV-11 — one tab table.** `kTabs` lists the dialog's tabs in order, each
with its preset. Adding the tabs, the tab click and `applyPreset`'s tab sync
all read it, and a compile-time check holds each preset there exactly once.
ANTS-7420.

## Rationale

A roadmap rule written in several places lets a fix reach one copy and miss
the others.

## Test surface

`test_roadmap_shared_rules.cpp` reads the source files named above, located
from the test's own path. The parse, render, write and link tests cover the
behaviour.

## Regression history

- **ANTS-7417:** each copy folded into one. Locked by this spec.
- **ANTS-7420:** the roadmap dialog's copies folded (INV-9 to INV-11).
