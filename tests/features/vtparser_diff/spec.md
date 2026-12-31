# Compare parser actions (ANTS-5788)

## Invariants

- The tool reads the base parser from Git and leaves the source files alone.
- Both parsers read the same seeded bytes, whole and in pieces. The tool
  compares every field of every action in order, including the print bytes.
  Adding an action field requires updating the comparison.
- The default streams cross the length limit for OSC, DCS and APC strings.
  Replay a difference with its printed seed and byte count.
- A match prints the base commit and input counts and exits 0. A difference
  prints the seed, input position, nearby bytes and both actions and exits 1.
  An unavailable comparison or an empty action stream exits 2.
- The self-test finds three independent changes in temporary parser copies.
