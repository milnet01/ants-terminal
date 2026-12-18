# Feature: cold-eyes and indie-review share one copy of each partition rule

## Invariants

**INV-1 — one path filter.** `.cold-eyes/partition.json` and
`.indie-review/partition.json` keep the same entries from the same list. An
absolute path, a path that escapes the project, and anything under `.git/`
are dropped by both. Both readers call `PathValidation::isSafeOverrideEntry`.

**INV-2 — one count cap.** `indiereviewengine.cpp` declares
`kLaneCountCap = 5000` once, and no lane count passes its own cap.

**INV-3 — one standards walk.** The name-based standards fallback
(`docs/*STANDARD*|*DESIGN*|*STYLE*|*GUIDE*.md`) is walked by
`ProjectLayoutEngine::standardsByNameFallback`. `coldeyesengine.cpp` calls
it and does not match `standardsNameRegex()` itself.

## Rationale

Each rule was copied between the two review tools, and the copies drifted:
cold-eyes kept `.git/` entries that indie-review dropped.

## Test surface

`test_review_override_shared_rules.cpp` writes the same hostile override to
both files and reads the source files named above, located from the test's
own path.

## Regression history

- **ANTS-7401:** each copy folded into one. Locked by this spec.
