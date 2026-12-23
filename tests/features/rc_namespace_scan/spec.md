# rc-namespace-scan: a seam is judged against the named namespaces

`tools/rc-namespace-scan.py` says whether a proposed translation-unit cut
falls inside a namespace block. A cut inside one splits it across two files,
and the tree does not compile (ANTS-3848).

## Invariants

- **INV-1 — every block is found with its extent**: anonymous, named and
  nested.
- **INV-2 — `using namespace` and a namespace alias open no block.**
- **INV-3 — braces in string literals, character literals and comments do not
  shift the depth.**
- **INV-4 — the exit status judges the seams**: 0 in open code, 1 inside a
  block.
- **INV-5 — `--ns` selects the namespaces that count.**
- **INV-6 — a selection that matches no block judges nothing**: with
  `--seams` it exits 2, never 0.

Test: `test_rc_namespace_scan.py` runs the tool on small files it writes.
