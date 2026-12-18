# Feature: the main window's setup, focus and event-filter code is split by what it does

## Problem

In `src/mainwindow.cpp`, `setupStatusBarChrome` also created
ClaudeIntegration, its listeners, watchers and MCP providers. The
constructor held a long focus-redirect lambda that wrote its popup and
visible-dialog checks twice. `eventFilter` opened with a long block of
debug tracing before its real work. The snippets dialog's
`selectedSnippet` returned an index into the snippet list, not a table
row.

## Contract

**INV-1 — Claude setup has its own name.** `setupClaudeServices`
creates `ClaudeIntegration` and calls `setupClaudeMcpProviders`;
`setupStatusBarChrome` does neither. The constructor calls
`setupClaudeServices` and then `setupStatusBarChrome`.

**INV-2 — the focus redirect is a named function with shared checks.**
The constructor connects `QApplication::focusChanged` to
`redirectChromeFocus`. That function asks `dialogfocus::menuEngaged()`
and `dialogfocus::visibleDialogBesides()` both when the redirect is queued
and when it fires. No main-window source walks `widgetAt(QCursor::pos())`
itself.

**INV-3 — eventFilter does its work, not its tracing.** `eventFilter`
calls `traceFilteredEvent` and `swallowIntraMenuMotion` and logs nothing
itself.

**INV-4 — the snippet index says so.** The snippets dialog's helper is
`selectedSnippetIndex`; no `selectedSnippet` remains.

Behaviour is unchanged; the focus-redirect, dialog-focus, MCP-order and
config-move tests lock it.

## Test

`test_mainwindow_named_setups.cpp` scrapes the main-window sources and
`dialogfocus.h` with comments stripped, one test per invariant.
