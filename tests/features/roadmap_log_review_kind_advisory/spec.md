# Feature: `roadmap_log` keeps a review finding's `Source:` and `Kind:` right

Test contract for ANTS-8038. The rule is `roadmap-format.md` § 3.5.3's:
`Source:` says an item came from a review, and the item takes its natural
`Kind:`. `tests/features/roadmap_source_origin/` holds which names are
reviews.

## Why warnings and not refusals

Both are labelling. A refusal would reject correctly filed work over its
label, and an old kind must stay writable on an old item.

## Invariants under test

- **INV-1** — `op:"append"` with kind `review-fix` or `audit-fix` succeeds and
  carries one `kind_ignores_review_provenance` warning whose
  `suggested_kind` is `fix`. The item is written with the kind as given.
- **INV-2** — a plain `fix` from a review carries no such warning.
- **INV-3** — an exact old spelling in `source` is corrected, its date and tail
  kept, and one `source_normalized` warning gives `from` and `to`. A body
  that repeats the old `Source:` line is corrected with it, under a second
  warning marked `in: "body"`.
- **INV-4** — a review-looking name that is not one of the canonical names is
  written as given with one `unknown_review_source` warning.
- **INV-5** — INV-1 to INV-4 hold on a project the roadmap store serves and on
  one edited as a file, and under `dry_run`.
- **INV-6** — `op:"append_batch"` warns once per distinct finding, and
  `bullets` names the ids it applies to.
- **INV-7** — `op:"amend_field"` and `op:"amend_field_batch"` on `source`
  correct and warn as an append does. Neither warns about a kind.
- **INV-8** — an old name inside a sentence of the body stays as written, and
  does not refuse the append.
- **INV-9** — a body `Source:` line whose value wraps is corrected and keeps its
  line break.

Label: `features;fast`.
