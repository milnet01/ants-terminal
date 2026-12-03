# Feature: ANTS-1920 — output-driven model-switch confirm

The model-switch actuator confirms Claude Code's "Switch model?" dialog by
*watching the terminal output*, not by a blind timer. Replaces the original
ANTS-1924 sequence (`ESC@250ms` + `\r@400ms` + continuation`@1500ms`) whose
blind `\r@400ms` fired whether or not the dialog had rendered — when CC was slow
to draw it, the CR landed in the wrong place and left `/model <tier>` stranded
in the composer (user report 2026-05-29: model stayed on Sonnet).

## Detection signature

Verified against a live CC session (2026-06-01); the exact text is not in CC's
docs nor previously captured in this repo:

```
Switch model?
Your next response will be slower and use more tokens

This conversation is cached for the current model. Switching to Sonnet 4.6
means the full history gets re-read on your next message.

❯ 1. Yes, switch to Sonnet 4.6
  2. No, go back
```

The pre-highlighted `❯ 1.` row means a plain ENTER (`\r`) confirms — matching
the handshake's existing terminator. There is **no** "Esc to cancel" footer.

## Invariants

- **INV-1 — title+option detection.** `ModelAutoSwitch::switchConfirmVisible`
  returns true for output containing the title `"Switch model?"` AND at least
  one option line (`"Yes, switch to"` or `"No, go back"`). Verified against both
  the Sonnet and a generic variant of the real dialog.
- **INV-2 — no false positive on prose.** Returns false for normal terminal
  output (code, a shell prompt, unrelated text) and for empty input.
- **INV-3 — title alone is not enough.** Output that mentions `"Switch model?"`
  in prose but has no option line returns false (so a transcript quoting the
  phrase cannot trip a confirm).
- **INV-4 — case-insensitive.** Detection matches regardless of case.
- **INV-5 — actuator polls, never blind-confirms.** In
  `ClaudeStatusBarController`, the confirm `\r` is sent only from inside the
  `switchConfirmVisible(...)`-guarded branch of `pollModelSwitchConfirm`; the
  budget-exhaustion branch sends `ESC` (`\x1b`), never a bare `\r`. The
  handshake no longer contains the blind `QTimer::singleShot(400, ...)` →
  `sendToPty("\r")` pattern.
- **INV-6 — bounded poll.** The poll re-arms at most `kSwitchConfirmMaxPolls`
  times so a dialog that never renders cannot loop forever.
- **INV-7 — user-typed /model auto-confirm gate (ANTS-1951).**
  `ModelAutoSwitch::shouldAutoConfirmUnarmedSwitch(dialogVisible, enabled,
  handshakeInFlight, alreadyConfirmed, claudeRunning, permissionPending,
  userTypedModel)` returns true *only* when all seven hold:
  a dialog is visible, the feature is enabled, no Ants-initiated handshake is
  already polling it (`handshakeInFlight` false), ENTER has not yet been
  pressed for the current dialog instance (`alreadyConfirmed` false), Claude
  Code runs in the focused tab (`claudeRunning`), and no permission prompt is
  pending there (`permissionPending` false; ANTS-6433), and the user
  submitted a line starting with `/mo` in that tab within
  `kUserModelCommandWindowMs` (`userTypedModel`; ANTS-6437). Any output can
  show the dialog's words, and ENTER on a permission prompt approves the
  command. Both callers ask it through `unarmedConfirmDue`, which passes the
  focused shell's tracked state and `userTypedModelRecently(focused)`. This is
  the gate
  `maybeAutoConfirmUserModelSwitch` uses to confirm a dialog the user raised
  by typing `/model` directly, without double-pressing over an
  auto-switch/chip/undo handshake.
- **INV-8 — continuation after a user-typed confirm (ANTS-1969).**
  `ModelAutoSwitch::shouldContinueAfterUnarmedConfirm(autoModeOn, activeTurn)`
  returns true *only* when auto mode is on AND a turn is active. The confirm
  path (`sendUnarmedConfirm`) sends ENTER unconditionally, then injects the
  continuation prompt (after `kSwitchContinuationDelayMs`) only when the gate
  holds. Rationale: with auto mode on, a mid-work `/model` is a "bump the model,
  keep going" action and should resume the task; at idle the turn already
  finished, so a continuation would start unrequested billable work (ANTS-1959);
  with auto mode off the user typed `/model` as a one-off and has their own next
  message ready (ANTS-1958). The active-turn read mirrors
  `performModelSwitchHandshake`.
- **INV-9 — direct `/model <tier>` (no-dialog) path (ANTS-1975 / 2020 / 2186 / 2197).**
  When the user types `/model <tier>` with an explicit tier, CC switches without a
  "Switch model?" dialog and prints a banner; `directModelSwitchVisible` is the
  only signal. It matches the banner as one sentence (ANTS-6754): `Set model
  to`, a model name with or without backticks, then `and saved as your default`.
  Any model name is accepted, so a new family needs no change; a bare quoted
  fragment, or the two phrases apart, cannot trip it (ANTS-2197). *Test:*
  `DirectSwitchBannerNamesAnyModel`, `DirectSwitchTitleAndTailMustBeOneSentence`. The budget-exhausted
  `pollUnarmedSwitchConfirm` branch fires a continuation only when
  `shouldContinueAfterDirectSwitch(autoModeOn, activeTurn)` holds — auto mode on
  AND a turn active. ANTS-2186 added the `activeTurn` gate: `/model` typed at idle
  to pre-pick a model is not consent to start a billable turn (ANTS-1959), so it
  now mirrors INV-8 exactly.
- **INV-10 — typed `/model` tracker (ANTS-6437).**
  `ModelAutoSwitch::feedModelCommandKey` (`src/modelcommandtracker.h`)
  reports a submitted line only when Enter ends a typed line starting with
  `/mo`. Backspace erases, Tab keeps the line, and any other key makes it
  unknown. It stores no typed text. `TerminalWidget::sendKeyData` feeds it
  and stamps `lastModelCommandMs()`.
- **INV-11 — the burst follows a typed `/model` (ANTS-4944).**
  `ModelAutoSwitch::shouldArmUnarmedPoll(dialogVisible, alreadyConfirmed,
  handshakeInFlight, userTypedModel)` returns true *only* when no dialog is
  visible, none is confirmed, no Ants handshake is polling, and the user
  submitted `/model` in the focused tab within `kUserModelCommandWindowMs`.
  `maybeAutoConfirmUserModelSwitch` starts a `pollUnarmedSwitchConfirm` burst
  only when it holds, passing `userTypedModelRecently(focused)`. Without the
  stamp the tick reads the tail once and arms nothing. So INV-9's continuation
  also runs only after a `/model <tier>` the INV-10 tracker saw.

## Tests

- `test_switch_confirm_visible.cpp` (pure, on the core bundle) — INV-1..INV-4.
- `test_switch_confirm_actuator.cpp` (source-grep on
  `src/claudestatuswidgets.cpp` + `src/modelautoswitch.h`) — INV-5, INV-6.
- `test_unarmed_confirm.cpp` (pure, on the core bundle) — INV-7, INV-8, INV-10,
  INV-11 (`BurstArmsOnlyAfterATypedModelCommand`, `BurstStartIsGatedOnTheStamp`).

To confirm the source-grep test would catch a real regression: reverting
`performModelSwitchHandshake` to the blind `\r@400` sequence reintroduces the
`singleShot(400` + unguarded `sendToPty("\r")` pattern INV-5 forbids, and drops
the `switchConfirmVisible` call the test requires — so the grep flips red.
