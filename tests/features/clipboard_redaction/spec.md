# Clipboard-write redaction funnel (ANTS-1014)

7th-audit memory flagged the lack of a central funnel for
clipboard writes. 15 raw `QApplication::clipboard()->setText(...)`
sites lived in tree, two of which (OSC 52 callback, Lua plugin
`ants.clipboard.write` glue) come from untrusted sources.

Companion to `docs/specs/ANTS-1014-clipboard-write-redaction-helper.md`. The full design / threat
model lives there; this file is the test contract.

## Invariants

Source-grep + behavioural drive of the pure `sanitize` helper.

- **INV-1** Header `src/clipboardguard.h` declares the
  `clipboardguard` namespace, a `Source` enum class with the three
  documented values (`Trusted`, `UntrustedPty`, `UntrustedPlugin`),
  and a `sanitize(QString text, Source source) -> QString` free
  function. Asserted by source-grep.
- **INV-2** `sanitize(text, Trusted)` strips embedded `QChar(0)`
  (NUL) characters. Behavioural drive: feed `"a\0b\0c"`, expect
  `"abc"`.
- **INV-3** `sanitize(text, UntrustedPty)` truncates input
  exceeding `kUntrustedMaxChars` (1,048,576 QString chars, not
  bytes — ≈1 MiB for ASCII). Behavioural drive: feed 2 Mi `'A'`,
  expect exactly `kUntrustedMaxChars` out.
- **INV-4** `sanitize(text, UntrustedPlugin)` applies the same
  `kUntrustedMaxChars` cap as `UntrustedPty`. Behavioural drive.
- **INV-5** `sanitize(text, Trusted)` does NOT truncate large
  inputs — a 2 MiB feed comes through unchanged. The user
  pasting a large file dump from the context menu is a legitimate
  flow. Behavioural drive.
- **INV-6** No raw `QApplication::clipboard()->setText(` call
  survives in `src/terminalwidget.cpp`. Asserted by negative
  source-grep.
- **INV-7** No raw `QApplication::clipboard()->setText(` call
  survives in `src/mainwindow.cpp`. Asserted by negative
  source-grep.
- **INV-8** Each migrated call site declares an appropriate
  `Source`: the OSC 52 callback uses `Source::UntrustedPty`;
  the Lua plugin glue uses `Source::UntrustedPlugin`. Asserted
  by source-grep that both `clipboardguard::Source::UntrustedPty`
  and `clipboardguard::Source::UntrustedPlugin` appear in the
  codebase (each at a single call site, which is enough).
- **INV-9** (ANTS-6650) The untrusted cap never keeps half of a
  surrogate pair: a pair straddling `kUntrustedMaxChars` is dropped
  whole. Behavioural drive.
- **INV-10** (ANTS-6650) The rich copy in `src/terminalwidget.cpp`,
  which writes through `setMimeData`, passes its text through
  `clipboardguard::sanitize`. Asserted by source-grep.
- **INV-11** (ANTS-8108) An OSC 52 write from a pane without the keyboard
  focus leaves the clipboard as it was and emits `clipboardWriteBlocked`,
  once until the pane next gains the focus.
  With `background_clipboard_writes` on, it goes through. Behavioural drive
  of a real `TerminalWidget`.

## CMake wiring

The test source is in the `test_chrome` bundle's `SOURCES`
(`ants_add_gui_bundle`), label `features;fast`. `CLIPBOARDGUARD_H` is a
per-source compile definition and `TERMINALWIDGET_CPP` comes from the
bundle's; the `MainWindow` sources are read through
`ants_test::slurpMainWindow()` (INV-6 / 7 / 8).

## How to verify pre-fix code fails

```bash
# Replace <impl-sha> with the commit that lands ANTS-1014.
git checkout <impl-sha>~1 -- src/terminalwidget.cpp src/mainwindow.cpp
cmake --build build --target test_chrome
ctest --test-dir build -R ClipboardRedaction
# Expect every INV to fail: helper namespace doesn't exist,
# raw setText sites are still in tree.
```
