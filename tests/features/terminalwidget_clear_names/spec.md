# Feature: terminalwidget's cell, prompt and quick-select fields say what they hold

## Problem

In `src/terminalwidget.h`, cells were `QPoint`s whose `x()` was the line
and `y()` the column, the opposite of what `x` and `y` suggest. The
newest prompt region the damage harvest compares was a seven-field
`std::tuple`. `QuickSelectLabel::url` also held SHAs, IP addresses and
emails.

## Contract

**INV-1 — a cell is a `CellPos`.** `CellPos` has `line` and `col` fields.
`pixelToCell` returns one, and `m_selStart`, `m_selEnd`, `m_lastMouseCell`,
`m_lastClickCell` and the selection text cache's ends are `CellPos`. None
of them is a `QPoint`.

**INV-2 — the prompt mark is a struct.** `m_damagePromptMark` is a
`PromptMark` with named fields. `terminalwidget.h` holds no `std::tuple`.

**INV-3 — a quick-select label holds match text.** `QuickSelectLabel` names
its text `matchText` and has no `url` field.

Behaviour is unchanged; the selection, quick-select and output-damage tests
lock it.

## Test

`test_terminalwidget_clear_names.cpp` scrapes `terminalwidget.h` with
comments stripped, one test per invariant.
