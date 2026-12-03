# ANTS-6905 — cutting a QString without splitting a surrogate pair

`Utf16Cut` in `src/utf8cut.h` is the one place a QString is cut to a budget
of UTF-16 units. Every clip that shortens text for display or storage calls
it, so none keeps its own copy of the surrogate check.

## Invariants

- **INV-1 — a prefix never ends on half a pair.** `prefix(s, n)` and
  `prefixLength(s, n)` keep `n` units, or `n - 1` where unit `n - 1` is a
  high surrogate.
- **INV-2 — a suffix never starts on half a pair.** `suffix(s, n)` keeps the
  last `n` units, or `n - 1` where the first of them is a low surrogate.
- **INV-3 — the edges.** A budget at or past the string's length keeps the
  whole string; a budget of 0 or less keeps nothing.

## Tests

`test_utf16_cut.cpp` (pure, on the core bundle) — INV-1 to INV-3.
