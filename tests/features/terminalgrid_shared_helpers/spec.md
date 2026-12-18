# Feature: terminalgrid builds blanks, resets the pen and spends quotas in one place each

## Problem

`src/terminalgrid.cpp` built a blank cell by hand at each erase, insert,
delete, resize and alternate-screen site. It reset the pen to defaults by
hand in the constructor, DECSTR and both SGR 0 forms. It also wrote the
one-minute quota check out three times (OSC 52, SetUserVar, notifications).
A fix to one copy could miss the others.

## Contract

**INV-1 — one blank-cell builder.** `blankCell(fg, bg)` in
`terminalgrid.cpp` builds every blank. `TerminalGrid::erasedCell()` is the
blank an erase leaves (the default pen on `eraseBg()`). No other code in
the file writes `CellAttrs{}`.

**INV-2 — one pen reset.** `TerminalGrid::defaultPen()` is the SGR 0 pen;
the constructor, DECSTR and SGR 0 assign it.

**INV-3 — one minute quota.** `RateWindow::takeMinute` in
`terminalgrid.h` rolls the one-minute window and spends from it.
`terminalgrid.cpp` spells no one-minute window (`60'000`) of its own.

Behaviour is unchanged; the terminalgrid tests in `test_vt` lock it.

## Test

`test_terminalgrid_shared_helpers.cpp` scrapes `terminalgrid.cpp` with
comments stripped, one test per invariant.
