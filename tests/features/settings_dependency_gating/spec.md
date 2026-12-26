# Feature: Settings dialog dependency-UI gating

## Problem

Three master checkboxes in the Settings dialog gate sibling
controls whose values are irrelevant when the master is off:

- **AI tab** — `m_aiEnabled` (off by default) gates `m_aiEndpoint`,
  `m_aiApiKey`, `m_aiModel`, `m_aiContextLines`. Pre-fix, the user
  could type an endpoint or paste an API key into a feature-
  disabled dialog with no visible feedback that the value would
  be ignored.
- **Appearance tab** — `m_autoColorScheme` (off by default) gates
  `m_darkThemeCombo` + `m_lightThemeCombo`. Pre-fix, those two
  combos were always live; selecting "Solarized" as the
  light-mode theme appeared to do nothing because auto-switch was
  off — a silent ignored interaction.
- **Terminal tab** — `m_quakeMode` (off by default) gates
  `m_quakeHotkey` and the portal-status label. Pre-fix, typing a
  hotkey into the field had no effect when Quake was disabled.

The fix wires `QCheckBox::toggled → setEnabled(true/false)` on
the dependent siblings, plus a one-shot sync at construction so
the initial state matches the just-loaded config (without
relying on `setChecked()` always emitting `toggled` — it only
emits when the state actually changes).

## Contract

### Invariant 1 — AI tab fields disabled when m_aiEnabled is unchecked

After Settings opens with `ai_enabled=false`, `m_aiEndpoint`,
`m_aiApiKey`, `m_aiModel`, `m_aiContextLines` all return
`isEnabled() == false`. Toggling `m_aiEnabled` to checked
re-enables all four. Toggling back disables them again.

### Invariant 2 — Auto-color-scheme combos gated

After Settings opens with `auto_color_scheme=false`,
`m_darkThemeCombo` and `m_lightThemeCombo` are disabled. Toggling
`m_autoColorScheme` to checked enables both.

While it is checked the system's light or dark mode decides the theme, so
`m_themeCombo` is greyed and `m_themeNote` under it says why (ANTS-7047).
Before Qt 6.5 Ants cannot read the system's mode, so there the main picker
stays enabled.

### Invariant 3 — Quake hotkey gated

After Settings opens with `quake_mode=false`, `m_quakeHotkey` is
disabled. Toggling `m_quakeMode` to checked enables it.

### Invariant 4 — Initial state matches loaded config

If the user saved `ai_enabled=true` last session, the AI fields
must be ENABLED on next dialog open (not disabled-then-enabled-by-
late-toggle). The sync lambda's one-shot call at construction is
what makes this work; without it, the dialog would briefly show
the AI tab fields disabled until the user toggled the master
checkbox or applied something.

## How this test anchors to reality

A source scrape of `src/settingsdialog.cpp`, comments stripped. For each
master checkbox: the dependents' `setEnabled(on)` calls sit inside its sync
lambda, `on` is the master's checked state, the master's `toggled` signal is
connected to that lambda, and the lambda is called once after the connect. No
dialog is constructed, so the widgets' live state is not asserted.

## Regression history

- **Latent since 0.6.x** when each tab landed.
- **Flagged:** ROADMAP audit list — "settings dialog: dependency-
  UI enable gating" at lines `268-286`, `204`, `234-238`.
- **Fixed:** 0.7.32.
