# Feature: the switch-confirm poll constructs no Config

## Problem

`cachedConfig()` in `claudestatuswidgets.cpp` exists because each `Config()`
constructor opens, reads and parses `config.json` (ANTS-2116). It reloads only
when the file's mtime or size changes.

`maybeAutoConfirmUserModelSwitch` runs on the 2 s status tick, and a typed
`/model` makes it arm a burst of `pollUnarmedSwitchConfirm` calls,
`kSwitchConfirmPollMs` apart. Both once built a fresh `Config` on every call,
which put back the cost `cachedConfig()` removed (ANTS-4457). Neither reads a
setting today; one that needs to must go through `cachedConfig()`.

## Invariants

- **INV-1** — `maybeAutoConfirmUserModelSwitch` constructs no `Config`.
- **INV-2** — `pollUnarmedSwitchConfirm` constructs no `Config`.
- **INV-3** — `cachedConfig` still exists and is mtime-and-size guarded.

*Test:* `SwitchConfirmConfigReuse.Main`, a source scrape.
