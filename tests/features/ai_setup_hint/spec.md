# AI Assistant setup hint (ANTS-7300)

The AI Assistant dialog tells a user with no usable endpoint where to set
one.

## Invariants

- **INV-1 — the hint names the Settings tab.** With no endpoint, or one
  whose scheme is refused, the dialog's status names Settings and its AI
  Assistant tab, and does not send the user to `config.json`.

## Test

`test_ai_setup_hint.cpp`, suite `AiSetupHint`, in the `test_claude`
bundle, on an offscreen dialog.
