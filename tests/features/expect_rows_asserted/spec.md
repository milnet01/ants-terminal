# A feature test that calls expect() asserts the failure count

`expect()` from `tests/_support/expect.h` only counts a failure. A test file
that never reads the count passes whatever its rows found (ANTS-6377).

## Invariants

- **INV-1** — every `.cpp` under `tests/features/` that includes
  `_support/expect.h` and calls `expect(` also names `expect_failures`,
  `expect_finish` or `expect_scope_`, outside comments.
- **INV-2** — the check reports a file that breaks INV-1.

Test: `test_expect_rows_asserted.py`. It judges a file, not each `TEST` in it.
