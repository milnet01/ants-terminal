# Feature: terminalgrid's picture decoders live in their own file

## Problem

`src/terminalgrid.cpp` held both the grid emulation and the three picture
decoders (iTerm2 OSC 1337, Sixel, Kitty graphics), so it had two reasons
to change.

## Contract

**INV-1 — the decoders have their own file.** `src/terminalgrid_images.cpp`
defines `TerminalGrid::handleOscImage`, `TerminalGrid::handleSixel` and
`TerminalGrid::handleApc`. With comments stripped, `terminalgrid.cpp`
defines none of them.

**INV-2 — DCS hands Sixel over.** `TerminalGrid::handleDcs` stays in
`terminalgrid.cpp`, answers DECRQSS there, and passes any other payload to
`handleSixel`.

Behaviour is unchanged; the image, Sixel, Kitty and iTerm2 tests lock it.

## Test

`test_terminalgrid_image_decoders_file.cpp` scrapes both files with
comments stripped, one test per invariant.
