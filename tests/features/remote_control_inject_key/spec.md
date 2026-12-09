# Feature spec: remote-control inject-key reaches shortcuts (ANTS-7307)

`inject-key` (ANTS-2049, `--e2e` only) posts a synthetic key press and
release to the resolved window's focus widget. Real key input first offers
the chord to the application's shortcut map, so a window's `QAction` or
`QShortcut` fires; posting straight to the widget skipped that step.

## Invariants

- **INV-1 / a chord triggers a window shortcut.** With a `QAction` bound to
  Ctrl+Shift+F on the window, `inject-key` with `key: Qt::Key_F` and
  `modifiers: ["ctrl", "shift"]` triggers the action once.
- **INV-2 / an unbound key still reaches the focus widget.** A plain
  printable key no shortcut claims is delivered to the focused widget, and
  triggers no action.
