# Feature: user themes load safely

## Invariants

**INV-1 — a mistyped colour uses the field's fallback.** A user theme whose
`bg_primary` is not a valid colour string loads with `bgPrimary` equal to the
built-in fallback (`#1E1E2E`), not an invalid colour.

A missing or mistyped `ansi` entry takes the standard terminal colour, not the
Dark theme's, which is too pale on a light background (ANTS-8013).

**INV-2 — an oversized theme file is skipped.** A `*.json` file larger than
the size cap in `Themes::loadUserThemes` is not loaded.

**INV-3 — a non-object theme file says why (ANTS-6633).** A `*.json` file
that is valid JSON but not an object (an array) is reported with a warning
that says it is not a JSON object, never a parse error reading "no error
occurred".

## Rationale

`parseColor` returned `QColor(string)` for any string, and an invalid `QColor`
paints as black. `loadUserThemes` read each theme file whole on the GUI thread
with no size limit.

## Test surface

`test_user_theme_loading.cpp` points `XDG_CONFIG_HOME` at a `QTemporaryDir`
through `XdgGuard` (with `QStandardPaths` test mode off, which would ignore
it), writes theme files under `ants-terminal/themes/`, and calls
`Themes::loadUserThemes()`.

## Regression history

- **ANTS-5082:** mistyped colours became black and theme files had no size
  cap. Locked by this spec.
- **ANTS-6633:** a valid non-object theme file was reported as a parse
  error with the text "no error occurred". Locked by INV-3.
