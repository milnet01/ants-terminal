# Feature spec: ANTS-1713 — `audit_dismiss` MCP verb

ANTS-1708 shipped the fingerprint-keyed learned-false-positive ledger
(`<root>/.audit_cache/learned-fp.jsonl`) and the Audit dialog's recording
path. ANTS-1820 then taught the headless `audit_run` engine to read it. What
was missing was the write side for a Claude Code session: a session that had
just reasoned a finding to be a false positive had no way to say so, so only
the GUI could teach the ledger.

`audit_dismiss` closes that. One dismissal suppresses the finding on every
later sweep — GUI and headless alike — and survives edits that shift its line,
because the fingerprint is line-independent.

Distinct from `audit_falsepos_log` (ANTS-2129), which writes the **prose**
ledger `.ants_review_falsepos.jsonl` that the review *skills* read. This
writes the **fingerprint** ledger the audit *engine* filters on.

## Invariants under test

- **INV-1 / `file` + `message` is the preferred input.** The server computes
  the fingerprint via `ants::auditfp::computeFingerprint(file, rule, message)`
  — the same hash the engine looks up — and reports `computed:true`. The
  entry lands in `<root>/.audit_cache/learned-fp.jsonl`.
- **INV-2 / an explicit `fingerprint` is accepted.** 16 lowercase hex chars,
  reported with `computed:false`. A malformed value refuses `bad_args` rather
  than writing an entry nothing will ever match.
- **INV-3 / required inputs are enforced.** A missing/blank `rule`, or
  neither `fingerprint` nor `file`+`message`, refuses `bad_args`. An
  unresolvable `caller_cwd` refuses `no_project`.
- **INV-4 / `dry_run` writes nothing.** It validates, computes the
  fingerprint, and reports the would-be record; the ledger file is not
  created.
- **INV-5 / the dismissal actually suppresses.** After `audit_dismiss`, the
  headless parse path (`parseWithSuppression` fed from
  `ants::auditfp::Ledger::load`, as `runAudit` does) drops that finding from `afterFilterCount` while `rawCount` keeps the
  tool's true raw total. This is the end-to-end proof, not just that a line
  was appended.
- **INV-6 / re-dismissing is a no-op, not an error.** Recording the same
  fingerprint twice returns `ok` and does not duplicate the entry. The reply
  says `outcome:"already_recorded"` and carries the `reason` the ledger holds.
  Where the caller's reason differs, a `hint` names `replace_reason`.
- **INV-7 / `entries[]` records many in one call (ANTS-5603).** Each entry
  takes `fingerprint` or `file`+`message`. `rule`, `reason` and
  `replace_reason` fall back to the call's values. The reply lists `applied[]`
  and `skipped[]`, each row carrying its `index`.
- **INV-8 / one bad entry costs only itself.** It lands in `skipped[]` with its
  `code`, and the others are written. A batch with nothing applied refuses
  `bad_args`, so a caller reading only `ok` cannot take it for success.
- **INV-9 / a batch cannot share an identity.** `fingerprint`, `file` or
  `message` at the top level beside `entries` refuses `bad_args`. An empty or
  non-array `entries` refuses too, and so does one over 200 entries
  (ANTS-6637), before anything is written.
- **INV-10 / `replace_reason` replaces a stored reason.** The reply says
  `outcome:"reason_replaced"`, later reads see the new reason, and the rule
  stays the stored one. On an unrecorded finding it records as usual. Without
  a non-empty `reason` it refuses `bad_args`. The same reason again is
  `already_recorded` and writes nothing.
- **INV-11 / `dry_run` covers both new forms.** It reports the outcomes a real
  call would, and leaves the ledger's bytes alone.
- **INV-12 / `op:"revoke"` lifts a dismissal (ANTS-5410).** It takes the same
  identity, singly or in `entries[]`, and appends a row marked `revoked`.
  `audit_run`'s filter then reports the finding again, the dismissal stays on
  disk, and a later dismissal takes hold again. `rule` is optional beside a
  `fingerprint`; the reply carries the stored rule. With no dismissal in force
  the outcome is `not_recorded`, with a `hint` and nothing written.
  Where `<root>/.audit_suppress` is not empty, a reply that revoked something
  carries a `hint`: the Audit dialog hides its own suppressions by that file
  too, and the verb does not edit it.
- **INV-13 / revoke's refusals.** An unknown `op`, or one that is not a string,
  refuses `bad_mode`, and `replace_reason` on a revoke `bad_op_combo`. `op`
  applies to the call, so one inside an entry is refused as that entry's
  `bad_args`.
- **INV-14 / an unreadable ledger is not an empty one.** A revoke that cannot
  open an existing ledger refuses `read_failed`, not `not_recorded`.
- **INV-15 / a finding of the last run needs no message (ANTS-7923).** With
  `file` and no `message`, the finding is the one the last `audit_run` recorded
  for that file whose rule, tool or bracketed id is `rule`, on `line` when it is
  given. Its fingerprint and rule are recorded, and the reply carries its
  `message`. None, or several different ones, refuses `bad_args`; several are
  listed with their lines.
- **INV-16 / a class of findings (ANTS-6363).** `rule`, `path_glob`,
  `line_regex` and `reason` add one entry to `<root>/.audit_allowlist.json`,
  which `audit_run` and the Audit dialog apply, and write no ledger row. Every
  other entry and field of the file stays. The same rule, glob and regex again
  is `already_recorded` and writes nothing. `covers_last_run` counts the
  findings of the last `audit_run` the entry matches, and `cut_short` those of the
  same rule and files whose saved message was shortened, so may match. For a
  new entry that covers none, a `hint` says to check the spelling.
- **INV-17 / the class form's refusals.** A missing or blank one of the four, a
  `line_regex` the loader would drop, or an argument naming one finding
  refuses `bad_args`. `op:"revoke"` refuses `bad_op_combo`: an entry is
  lifted by editing the file. A file that is not the JSON the loader reads,
  or a link that leaves the project, refuses `read_failed`, and one another writer holds `write_failed`. Each
  leaves the file as it was.
- **INV-18 / a dismissal lapses when its code changes (ANTS-7976).** The row
  keeps `Ledger::contextAt` of each place dismissed, and hides the finding only
  where one still matches. With `line` it covers that place; without it, every
  place the last `audit_run` reported the fingerprint. The code is the run's
  own reading (`ctx` in its saved findings), else `file` at `line` as it is
  now. Where one place's code is not known, a new row covers every place: the
  reply's `lapses_on_change` is false and it carries a `hint`. A repeat whose
  code is not known leaves a held row as it is, with a `hint`.
