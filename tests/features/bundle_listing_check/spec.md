# Feature: a cut-short test list stops ctest

CMake saves each gtest bundle's test list in the build folder, in chunks. A
ctest stopped part-way leaves the first chunks, and later runs load them as the
whole list. Such a run passed with about half of one bundle's tests
(ANTS-6286). `tests/bundle_listing_check.cmake` runs after every list loads.

## Invariants

- **INV-1** — a built bundle whose list does not set `<bundle>_TESTS`, its last
  line, stops the run, and the message names the bundle.
- **INV-2** — a list that sets it passes.
- **INV-3** — a bundle that is not built passes: ctest already reports it as
  `<bundle>_NOT_BUILT`.
- **INV-4** — the file CMake generates for ctest names at least one built bundle
  in its folder, so the check has something to read.

Test: `test_bundle_listing_check.sh`, which drives the check through
`cmake -P`.
