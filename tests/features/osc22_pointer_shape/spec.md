# Feature: a program sets the mouse pointer shape with OSC 22

A program running in the terminal sends `ESC ] 22 ; <name> ST` to choose the
mouse pointer shown over the terminal, as xterm and kitty accept. ANTS-7239.

## Invariants

**INV-1 — names map to shapes.** `TerminalGrid::pointerShapeFromName` maps
CSS cursor names and X11 cursor-font names to Qt shapes: `pointer` and
`hand2` to `Qt::PointingHandCursor`, `text` and `xterm` to
`Qt::IBeamCursor`, `default` to `Qt::ArrowCursor`. A name it does not
know gives `std::nullopt`.

**INV-2 — OSC 22 sets the shape.** `OSC 22 ; pointer`, ended by ST or BEL,
makes `pointerShape()` return `Qt::PointingHandCursor`. A leading `=` is
accepted. A comma list takes its first known name.

**INV-3 — an empty name restores the terminal's pointer.** `OSC 22 ;` and
`OSC 22` reset `pointerShape()` to `std::nullopt`.

**INV-4 — what is not understood changes nothing.** A name not known, a
kitty push, pop or query form (`>pointer`, `<`, `?pointer`), and a spec
longer than 256 bytes leave `pointerShape()` as it was.

**INV-5 — a reset or a new prompt clears it.** RIS (`ESC c`) and OSC 133 A
reset `pointerShape()` to `std::nullopt`, so a program that exits without
restoring the pointer leaves no hand behind at the next prompt.

**INV-6 — the widget shows it without a mouse move.** In `TerminalWidget`,
`restingCursor()` returns `m_grid->pointerShape()` or the I-beam, and
`noteBatchOutput`, an `onVtBatch` phase, applies it. What a mouse move shows is
`tests/features/terminal_pointer_shape` INV-5.

## Test surface

`test_osc22_pointer_shape.cpp` feeds bytes through `VtParser` into a
`TerminalGrid` for INV-1 to INV-5. INV-6 is a source-scrape of
`src/terminalwidget.cpp` (`SRC_TERMINALWIDGET_CPP_PATH`): a `TerminalWidget`
needs a live PTY.

## Regression history

None yet.
