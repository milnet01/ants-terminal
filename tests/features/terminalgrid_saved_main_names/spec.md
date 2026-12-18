# Feature: terminalgrid's saved-screen fields and row writer say what they do

## Problem

While the alternate screen runs, the `m_alt*` fields in
`src/terminalgrid.h` held the saved *main* screen, so their names said the
opposite of what they held. `screenLine(row)` read like a getter but bumped
the content revision, and had no read-only form.

## Contract

**INV-1 — the saved main screen is named so.** The fields that hold the main
screen while the alternate screen runs are named `m_savedMain*`. With
comments stripped, neither `terminalgrid.h` nor `terminalgrid.cpp` names
`m_altScreen` (as a whole word), `m_altCursorRow`, `m_altCursorCol`,
`m_altScrollTop`, `m_altScrollBottom`, `m_altInlineImages`,
`m_altPromptRegions`, `m_altSavedAttrs`, `m_altSavedOriginMode` or
`m_altSavedAutoWrap`. `m_altScreenActive` and `m_altScreenMode` keep their
names: they describe the alternate screen itself.

**INV-2 — writing a row says so.** `editScreenLine(row)` is the one writable
row accessor, and it bumps the content revision. `screenLine(row) const`
reads a row without bumping it. No non-const `screenLine` remains.

Behaviour is unchanged; the terminalgrid and session-restore tests in
`test_vt` lock it.

## Test

`test_terminalgrid_saved_main_names.cpp` scrapes `terminalgrid.h` and
`terminalgrid.cpp` with comments stripped, one test per invariant.
