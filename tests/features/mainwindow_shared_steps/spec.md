# Feature: the main window's tab lookup, pane teardown and peer fold each have one copy

## Problem

`connectTerminal`'s title, progress and shell-exit handlers each walked the
tabs by hand to find the one holding a terminal, and the copies had already
drifted. Closing a pane by shortcut and by shell exit each spelled out the
same teardown. `foldTokenSavingsIntoConfig` and `foldDeadPeers` each spelled
out the same claim, fold, save and settle steps.

## Contract

**INV-1 — one tab lookup.** `connectTerminal` finds a terminal's tab with
`tabPageOf(m_tabWidget, terminal)` and walks no tab list itself.

**INV-2 — one pane teardown.** `removePane` releases the pane's shell, fires
`tab_closed`, unparents and deletes the pane, and removes empty splitters.
`closeFocusedPane` and the shell-exit handler both call it and delete no pane
themselves.

**INV-3 — one peer fold.** `foldTokenSavingsIntoConfig` reads no snapshot and
saves nothing itself. It ends with `foldDeadPeers(dirty)`, which claims the
snapshots, folds them, saves once and settles the claims.

Behaviour is unchanged; the split-pane, plugin-event, tab-pin, progress-icon
and usage-snapshot tests lock it.

## Test

`test_mainwindow_shared_steps.cpp` scrapes the main-window sources with
comments stripped, one test per invariant.
