# Feature: the status bar's model suggestion chip

`ClaudeStatusBarController::refreshModelChip()` shows a clickable "→ Haiku"
chip when `ModelRecommender::score` suggests another model than the one the
focused tab runs. Nothing switches until the user clicks.

## Invariants

- **INV-1 — off switch (ANTS-5754).** Config key
  `claude.model_suggestion_chip_enabled`, default true. When it is false,
  `refreshModelChip()` hides `m_modelBtn` and returns before
  `ModelRecommender::score`. The Settings dialog loads and saves it.
  *Test:* `Inv1HasOwnOffSwitch`.
- **INV-2 — the tooltip says what a switch costs.** The new model re-reads the
  whole conversation, so a switch costs tokens; it is best done right after
  `/clear`. *Test:* `Inv2TooltipSaysWhatASwitchCosts`.
- **INV-3 — the home model follows the chip.** The Settings home-model list
  tunes the suggestion, so it is greyed while the suggestions are off, at
  opening and on each toggle. *Test:* `Inv3HomeModelGreyedWithTheChip`.

Source-grep tests: a live chip needs a terminal with a Claude transcript.
What a click does is covered by `model_switch_deferred_chip` and
`model_switch_confirm`; the scorer by `model_recommender`.
