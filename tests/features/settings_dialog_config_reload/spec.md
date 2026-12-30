# Feature: Settings dialog discarded on external config reload

## Problem

`MainWindow` caches the `SettingsDialog` across Preferences... opens so
subsequent opens are instant. The dialog is constructed with a pointer
to `MainWindow::m_config` and populates every tab's widgets from the
then-current `m_config` values at construction time.

When the user edits `~/.config/ants-terminal/config.json` out of band
(text editor, `jq` pipeline, sync tool), the `QFileSystemWatcher` at
`m_configWatcher` fires and `onConfigFileChanged` runs:

```cpp
m_config = Config();   // whole struct reassigned from disk
```

The `&m_config` pointer handed to the cached dialog is *not* dangling
— `m_config` is a value-member and keeps a stable address. But the
dialog's widgets still hold the pre-reload values. A subsequent
Preferences... open shows a dialog whose font spinbox, theme combo,
keybindings table, and trigger/highlight grids all show what the
config *was* before the external edit. If the user then clicks OK,
`settingsChanged` fires and `applyTheme`/`applyFontSizeToAll` replay those
stale values over the just-reloaded fresh ones — the external edit
is silently undone.

This is the "cached dialog + dangling `&m_config`" item from the
0.7.12 /indie-review hardening sweep. The fix is the simplest and
safest: destroy the cached dialog on config reload so the next open
rebuilds it from the fresh `m_config`.

## External anchors

- [CWE-672 — Operation on a Resource after Expiration or Release](https://cwe.mitre.org/data/definitions/672.html):
  close analogue — the dialog operates on widget state that has
  logically expired (its Config view became stale).
- [Qt docs — QFileSystemWatcher](https://doc.qt.io/qt-6/qfilesystemwatcher.html):
  documents the external-edit reload mechanism but makes no
  guarantees about observers of the reloaded state. Callers must
  invalidate their own caches.
- 0.7.12 /indie-review Tier 2 finding: *"Cached dialog + dangling
  `&m_config`. `mainwindow.cpp:1479` constructs
  `SettingsDialog(&m_config, this)` once; `onConfigFileChanged`
  reassigns `m_config = Config()`. Reopening Settings after an
  external edit of `config.json` dereferences a dangling reference.
  Fix: destroy cached dialog on config reload."*

## Contract

### Invariant 1 — `onConfigFileChanged` invalidates the cached dialog

After `onConfigFileChanged` reloads `m_config`, the cached
`m_settingsDialog` pointer is nulled (or the dialog is destroyed)
so the next `settingsAction` open rebuilds it from the fresh
`m_config`.

### Invariant 2 — an open dialog stays open on reload

Another Ants window's save reaches `onConfigFileChanged` too, so a dialog that
is *visible* when it fires is left alone (ANTS-8090). It is marked stale and
dropped when it closes. Its Apply saves only the settings changed in it
(`settings_restore_defaults`), so a value it still shows from before the reload
is not written back.

### Invariant 3 — destruction routes through deleteLater, not raw delete

The dialog is scheduled for deletion via `deleteLater()`, not
`delete`. A raw delete would double-free if the dialog's own
`finished` signal handler (or any still-in-flight slot invocation)
re-enters. `deleteLater()` defers destruction until the next event-
loop tick, after any already-queued slots drain.

### Invariant 4 — one function drops the cached dialog

`dropSettingsDialog` is the only place that clears `m_settingsDialog`.
`retireSettingsDialog` calls it for a hidden dialog, and the dialog's `finished`
handler for a stale or a cancelled one, so the next open shows the saved
settings and not what was cancelled. A plugin switch still running then shows
its result in the status bar. `onConfigFileChanged` retires the dialog, and so does a
theme the system's light or dark mode picks (ANTS-7047). Any other in-app config
change drops nothing: the dialog's own Apply wrote those values.

### Invariant 5 — one function re-applies the settings on both paths

`onConfigFileChanged` and the Settings dialog's `settingsChanged`
handler both call `MainWindow::reapplyConfig`. It republishes the MCP
response settings, sets the context window, applies font, per-terminal
config and rules, clears the Claude tab tooltips when the tab indicator
is off, turns Quake mode on, applies the tab list panel and the fixed
window size, fires the plugins' `WindowConfigReloaded` event, and sets
the MCP master toggle. Neither caller writes one of those steps out
itself, so a hand edit of `config.json` and Apply do the same things
(user decision, 2026-11-20). Three differences stay in the callers: the
hand-edit path discards the cached dialog (Invariants 1 to 4), applies
the theme only when the saved theme changed, and shows its own status
message.

## How this test anchors to reality

`CancelForgetsWhatWasChanged` opens a real window for Invariant 4's cancelled
half, and for a plugin switch whose result comes after its dialog is dropped.
`Main` source-greps `src/mainwindow.cpp` for the rest:

1. `onConfigFileChanged` calls `retireSettingsDialog()`, which calls
   `dropSettingsDialog()` for a hidden dialog.
2. Neither closes the dialog, `retireSettingsDialog` sets
   `m_settingsDialogStale`, and the
   `finished` handler drops a stale or cancelled one.
3. `dropSettingsDialog` uses `deleteLater`, and no `delete m_settingsDialog`
   exists.
4. `m_settingsDialog = nullptr` appears once in the MainWindow sources.

## Regression history

- **Introduced:** 0.6.x when `SettingsDialog` caching landed
  (removing the per-open re-construction to avoid Settings-dialog
  boot latency).
- **Flagged:** 2026-04-23 /indie-review Tier 2 hardening sweep.
- **Fixed:** 0.7.20 — `onConfigFileChanged` closes (if visible),
  `deleteLater()`s, and nulls `m_settingsDialog` before re-applying
  settings, so the next Preferences... open rebuilds the dialog
  from the freshly reloaded `m_config`.
