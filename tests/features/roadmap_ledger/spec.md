# Feature: roadmap_query mode:"ledger" (ANTS-5516)

`mode:"ledger"` reports in-progress items nobody has touched for
`stale_days` (default 14) and commits in `range` (default: newest stable
tag..HEAD) whose subject and body name no roadmap id (ANTS-7184). The pure
half lives in `src/roadmapledger.cpp`. The `RoadmapLedger` tests cover it; the
`RoadmapLedgerVerb` tests drive the verb.

- **`RoadmapLedger.StaleIsAtLeastStaleDaysUntouchedOldestFirstUndatedFirst`**
  — an item untouched exactly `stale_days` days is stale, one day fewer is
  not; an item with no date is stale and listed first; the rest run oldest
  first.
- **`RoadmapLedger.CommitsWithoutIdMatchTheWholeIdOnly`** — an id anywhere in
  the subject or the body counts; an id inside a longer word (`XANTS-12`,
  `ANTS-12a`) does not.
- **`RoadmapLedger.Ants5874SynthesisedIdsCount`** — a synthesised id
  (`DEMO-S0001`) names an item, apart from `DEMO-0001`.
- **`RoadmapLedger.Ants7868CitedIdsCarryFirstLastAndCount`** — each id the
  commits name comes back once, in id-number order, with the dates of its
  oldest and newest commit and how many commits name it; a commit naming an
  id twice counts once; another project's id is not ours. `oldestDate` is the
  log's oldest commit date. The verb reports these as `cited_ids`, lists
  the ones the store lacks in `ids_not_in_store`, and lists items shipped
  from `shipped_since` (the day after that oldest date, which the commit cap
  or the range start can cut part-way) that no commit names in
  `shipped_without_commit`.
- **`RoadmapLedger.NewestStableTagComparesNumbersAndSkipsSuffixes`** —
  `v0.7.114` beats `v0.7.99`; a suffixed tag is not a release; no stable tag
  gives an empty name.
- **`RoadmapLedger.Ants7245GitFailureAlwaysHasAReason`** — when the commit
  half's `git log` fails, `commits_skipped` names why through
  `GitWrap::failureReason`: it did not start, ran past its time limit,
  crashed, or exited with a code and git's message.
- **`RoadmapLedgerVerb.Ants7808LedgerRefusesABadRange`** — inside a git
  repository, a `range` git rejects is refused `bad_args` naming the range
  and git's message;
  a good range in the same repository answers. Outside a repository the
  commit half is still skipped and said, not refused. The commit half's
  `git log` has a 30 s budget rather than GitWrap's 5 s default (ANTS-7808).
- **`RoadmapLedgerVerb.Ants8143MigratedProjectsIdsAreFound`** — in a project
  migrated in with no item allocated since, the store holds no id prefix; the
  commits are still read for the project's own ids.
