# Feature: Settings dialog has Restore Defaults per tab

## Problem

The Keybindings tab has a "Reset to Defaults" button (shipped
0.6.x). The General / Appearance / Terminal / AI tabs did not —
a user who tweaked the dialog and wanted to start over had to
either remember every default or delete `~/.config/ants-terminal/
config.json` and lose unrelated settings (highlight rules,
profiles, etc.) along the way.

The fix gives each substantive tab its own "Restore Defaults"
button that resets ONLY that tab's controls to the schema
defaults defined in `Config::xxx()` getters' default arguments.
Resets land in the dialog widgets only — applySettings still
needs to run for the changes to reach m_config, so Cancel rolls
the reset back the same way it does any other in-dialog edit.

## Contract

### Invariant 1 — General / Appearance / Terminal / AI tabs each have a button

Each setup* method for those four tabs must construct a
QPushButton with the title pattern "Restore Defaults (<TabName>
tab)" and add it to the tab's layout. The button has a stable
objectName (`restoreDefaultsGeneral`, `restoreDefaultsAppearance`,
`restoreDefaultsTerminal`, `restoreDefaultsAi`) so the runtime
test can locate it without depending on the layout structure.

### Invariant 2 — Each button resets the tab's full control set

The slot connected to each button must reset every primary
control on that tab. Each value is read from `Config::defaults()`,
a Config holding no settings, so it is that key's getter default;
the slot holds no copy of its own (ANTS-6297). The controls:

- General: every setting on the tab. The slot calls
  `loadGeneral(Config::defaults())`, the loader that opening the
  dialog uses, so the tab cannot load a setting it does not reset.
  The two add-on switches (reply pages, workflow pack) are actions,
  not settings, and are left alone.
- Appearance: fontSize, theme, opacity, backgroundBlur,
  terminalPadding, badgeText, autoColorScheme, darkTheme,
  lightTheme.
- Terminal: scrollbackLines, showCommandMarks, quakeMode,
  quakeHotkey.
- AI: aiEnabled, aiEndpoint, aiApiKey, aiModel, aiContextLines.

### Invariant 3 — Reset doesn't bypass the OK / Cancel pattern

The reset slot mutates widget state only. It does NOT call
`m_config->setXxx()` directly. applySettings remains the only
path that reaches m_config; Cancel rolls the reset back along
with any other in-dialog edits.

## How this test anchors to reality

Source-grep:

1. Each setup* method declares a `QPushButton` with the matching
   `setObjectName(...)` call.
2. Each reset slot's lambda body sets the documented widgets
   from the `defaults` Config's getters; General's calls
   `loadGeneral(Config::defaults())`.
3. None of the reset slot bodies call `m_config->`. The whole
   block is widget-only.

At runtime, General: the test changes every General-tab control
but the two add-on switches, presses Restore Defaults then Apply,
and checks that nothing was saved, as from an untouched dialog.

Apply saves only the settings changed in the dialog (ANTS-8090). One changed in
another window or by hand while it was open keeps that value. A cleared default
shortcut stays cleared.

At runtime, Plugins: the tab's switch saves a plugin turned off to
`disabled_plugins`, so a plugin added later still loads, and turning it back on
clears it. Where `enabled_plugins` is set, turning one on adds it there
(ANTS-8058). A plugin's description takes the theme's text colour (ANTS-8142).

## Regression history

- **Latent since the original Settings dialog landed in 0.5.x.**
- **Flagged:** ROADMAP "settings dialog: Restore Defaults
  per-tab".
- **Fixed:** 0.7.32.
- **ANTS-6297:** the slots read `Config::defaults()` in place of
  a second hard-coded copy of each default.
