# The auto model switch's on/off is read through one accessor — ANTS-7427 (F232)

**Bundle:** `test_core` · **Suite:** `AutoModelSwitchAccessor` · **Label:** `features;fast`

## Contract

Whether the auto model switch is on is stored as `claude.auto_model_switch`
in `config.json`. Code reads it through `Config::claudeAutoModelSwitchEnabled()`.
`Config::claudeAutoModel()` still reports it as `switch_enabled`, built from
that accessor, for the callers that read the whole object.

| # | Statement | Test |
|---|-----------|------|
| 1 | No `.cpp` under `src/` reads `"switch_enabled"` out of a JSON object with `.value(`. | `Inv1NoRawKeyRead` |
| 2 | The accessor and `claudeAutoModel()`'s `switch_enabled` agree, for both values, after a reload. | `Inv2AccessorMatchesEnvelope` |
| 3 | `claudeAutoModel()` reports `debug`, false on a fresh config and true when `claude.auto_model_debug` is set (ANTS-1976). | `DebugSurfacesAndDefaultsFalse` |

## How it was shown red

INV-1 failed on the tree before the accessor, naming the files that read the
key raw. INV-2 was written with the accessor.
