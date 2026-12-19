# Feature: ANTS-1735 actuator wiring INV-14

The autonomous-switcher actuator (`ClaudeStatusBarController::refreshAutoModelSwitch`)
must:

1. **Bail when disabled** — read `Config::claudeAutoModelSwitchEnabled()`
   at the top of the method and `return` immediately when it is false.
   With the default-OFF config, the timer tick costs one config read.
2. **Suppress the Shape A chip when enabled** —
   `refreshModelChip()` must hide `m_modelBtn` and return when
   `claudeAutoModelSwitchEnabled()` is true. The user opted in to autonomy; a
   clickable `→ Opus` chip would reintroduce the manual-decision
   surface that pushed them to autonomy in the first place.
3. **Run on the 2 s status timer** — `mainwindow.cpp` wires the
   actuator to `m_statusTimer::timeout` alongside `refreshModelChip`.
4. **The chip has its own off switch (ANTS-5754)** — config key
   `claude.model_suggestion_chip_enabled`, default true.
   `refreshModelChip()` hides `m_modelBtn` and returns when it is false,
   before `ModelRecommender::score`, whatever `claudeAutoModelSwitchEnabled()` says. The
   Settings dialog loads and saves it. Breaks when: the key defaults
   false, the gate moves after scoring, or Settings drops either half.

Source-grep test — the actuator's `decide()` payload is exercised by
`tests/features/model_auto_switch/`; this test locks the controller-
level wiring + the chip-suppression gate against
`src/claudestatuswidgets.cpp` and `src/mainwindow.cpp`.
