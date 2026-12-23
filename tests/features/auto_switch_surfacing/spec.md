# auto_switch_surfacing — feature-conformance spec

Tests for ANTS-1893 (switch-event surfacing). See
`docs/specs/ANTS-1893-switch-event-surfacing-toast-chip.md` for the full invariant catalogue
(INV-1..INV-15). Suites: `ConfigSurfacingDefaults`, `SwitchSurfacing`.

## Coverage

The invariants are numbered in the design spec, which names each test.

| Invariant | Test file |
|-----------|-----------|
| INV-3..10, 13..15 | `test_switch_surfacing_controller.cpp` |
| INV-11 (config defaults TRUE) | `test_config_surfacing_defaults.cpp` |
| INV-12 (Undo button order) | `../status_bar_fixed_slots/test_status_bar_fixed_slots.cpp` (`StatusBarFixedSlots.Inv6OccasionalLeftSteadyInOrder`) |
| INV-1, 2 | none: the actuator is parked, so there is nothing to drive |

## Bundle

All tests target `test_claude` per the spec's §7 plan.
