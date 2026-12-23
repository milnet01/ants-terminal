# Feature: one reading of what a `Source:` says about a review

Test contract for ANTS-8038. The names are `roadmap-format.md` § 3.5.3's.

## Problem

A finding is told by its `Source:`, not by its `Kind:`. One review had many
spellings, so every reader needs the same answer to "did this come from a
review, and which one".

## Invariants under test

`RoadmapParse::sourceOrigin` reads the text before the first space, comma,
bracket, colon, plus or date, lower-cased. The tail never decides.

- **INV-1** — each canonical name, dated or not, is from a review and is its
  own canonical name. It is neither an alias nor unrecognised.
  `review-external-<who>` is canonical; `review-external-` alone is not.
- **INV-2** — each exact old spelling is from a review, names its canonical
  name, and is an alias to correct.
- **INV-3** — a review's name with no one canonical name, any `<who>-review`,
  and a canonical or old name with a tail are from a review, are not aliases,
  and are unrecognised. A tailed name's canonical name is its base's.
- **INV-4** — every other name is not from a review, `upstream-*` and
  `external-CVE-*` included whatever they end in. One that holds the word
  `review` or `audit` is unrecognised, so a write can say so.
- **INV-5** — `correctedSource` replaces the leading old name and keeps the
  date and the tail. It changes nothing else.

Label: `features;fast`.
