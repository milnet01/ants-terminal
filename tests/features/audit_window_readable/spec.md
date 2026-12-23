# Feature: the Project Audit window can be read whole, in every theme (ANTS-8019)

## Contract

- **INV-1.** After a run, at the size the window opens with and at any font
  size, every button on the Audit tab is at least as wide as its label needs,
  inside the window and clear of the others.
- **INV-2.** The check list is no wider than its scroll area, so every switch
  is in view. A description that does not fit is shortened with "…" and shows
  whole in its tooltip.
- **INV-3.** In every built-in theme, all text in the results, a finding's
  opened details included, stands 4.5:1 or more from what is behind it, and so
  do the "Detected" line and the check descriptions. The theme is the one on
  show, switched to while the window is open or not, whatever the config
  names. The words of a finding are shown as they are, a colour named in them
  included.
- **INV-4.** A pressed severity pill's label, and the progress bar's
  percentage over the empty and the filled bar, stand 4.5:1 or more from
  their fill.
- **INV-5** (ANTS-5841). When a switch flips, its accessibility event names
  `checked` as the state that changed, so a screen reader is told.

## Test

`test_audit_window_readable.cpp` opens the real window offscreen, with the
app's stylesheet, and runs one check per severity.
