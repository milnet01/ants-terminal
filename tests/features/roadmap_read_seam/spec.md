# roadmap_read_seam — feature contract

**Covers:** ANTS-3793 (`docs/specs/ANTS-3793-roadmap-consumer-cutover.md`),
INV-1 / INV-2 / INV-3; ANTS-3815 INV-5 / INV-6; and ANTS-3863
(`docs/specs/ANTS-3863-pre-read-dispatch.md`), INV-1 through INV-7.
**Bundle:** `test_core` — the only bundle linking both `ants_core_lib` and
`ants_roadmapstore_lib`.

**Case names carry the id of the spec they serve, not a bare `InvN`.** This file
serves three specs whose invariant numbering collides — ANTS-3793's INV-2 and
INV-3 are unrelated to ANTS-3863's — so everything after the original five is
prefixed `Ants3815` / `Ants3863`. The bare `Inv1…`/`Inv2…`/`Inv3…` names are
ANTS-3793's and stay as they are.

## What this pins

The read seam: `RoadmapSource`'s four functions, which let a consumer take its
`BulletRecord`s from the roadmap store instead of from `ROADMAP.md` without
changing what a record contains.

| Case | Invariant | Asserts |
|---|---|---|
| `Inv1DispatchMarker` | INV-1 | five dispatch outcomes in one process |
| `Inv2BackendsAgree` | INV-2 | record-for-record equality, store vs the rendered file |
| `Inv2Membership` | INV-2's membership half | `dropped` kept, `internal` kept, unfiled kept and last |
| `Inv3Ceiling` | INV-3's refusal | one item over `kItemCeiling` refuses, exactly `kItemCeiling` does not |
| `Inv3Latency` | INV-3's budget | p95 < 50 ms (100 ms on GitHub) on a corpus-sized project, in one of three attempts |
| `Ants3863Inv1DispatchReadsOnlyTheDetectorWindow` | 3863 INV-1 | a migrated dispatch over a 3 MiB roadmap reads only the detector's window (`perf`) |
| `Ants3863Inv1ByteCapBoundsAnAllBlankRoadmap` | 3863 INV-1 | `kDetectorByteCap` bounds a 2 MiB all-blank file the line cap cannot (`perf`) |
| `Ants3863Inv2BothProducersAgree` | 3863 INV-2 | file reader and in-memory helper return the same `QStringList` over five fixtures (`perf`) |
| `Ants3863Inv4UnopenableRoadmapStillRefuses` | 3863 INV-4 | absent / unreadable → empty prefix → `SourceUnrecognised`; `openFailed()` forces the open |
| `Ants3863Inv5FullMatchesReadAll` | 3863 INV-5 | `full()` equals a `ReadOnly \| Text` `readAll()`, cold and after a prefix read |
| `Ants3863Inv6ReadsEveryByteAtMostOnce` | 3863 INV-6 | `bytesRead()` equals the file size in both accessor orders |
| `Ants3863Inv7NoQStringMarkdownOverloadSurvives` | 3863 INV-7 | multiline source scrape: no `const QString &markdown` seam overload remains |
| `Ants4426AppendAdvisoryReadsNoBody` | ANTS-4426 | source scrape: `roadmap_log`'s store path no longer reads `ROADMAP.md` in full |
| `Ants4431RoadmapQueryConstructsOneProvider` | ANTS-4431, ANTS-4433 | source scrape of `cmdRoadmapQuery`, comments stripped: exactly one `RoadmapText::fromFile`, and no `readAll(`, so every branch needing the whole text shares that provider's `full()` |
| `Ants7166AppendBatchReadsRoadmapOnce` | ANTS-7166 | source scrape of `cmdRoadmapLogAppendBatch`, comments stripped: no `RoadmapText::fromFile` and no `readAll(`, so the probe takes the text `rlLocateRoadmap()` already read |

ANTS-3863's INV-3 has no case of its own by design: it asserts that ANTS-3815
INV-6 still holds through the new signature, and
`Ants3815Inv6StoredFormatDisagreeingWithTheFileRefuses` staying green — unedited
but for its argument type — *is* that assertion.

## Cases

### `Inv1DispatchMarker`

Five outcomes, and the two that protect every *unmigrated* project belong to
`storeFor()` rather than to `bulletsFor()` — an absent store never reaches the
seam at all, which is why that decision is a free function this case can drive
directly.

1. **No store file** → `storeFor()` returns `nullptr`, `why == None`. Serve
   markdown. This is the case that protects every machine that has never
   migrated anything.
2. **Queried before and after loading** → the same project, same process:
   `nullopt` / `why == None` before the migration commits, engaged after. The
   marker is resolved per CALL; a cached one would serve markdown for the rest
   of a session to a project migrated in between.
3. **A loaded github-task-list project** → markdown, `why == None`. A store
   row existing does not imply this path can serve the project: the store
   backend serves only the dialects it can render back (`ants-v1` and
   pass-headings). Refusing here would break every migrated GFM project.
4. **A store file that will not open** → refuse, `why == StoreFailed`. A
   corrupted store that quietly falls back is a store nobody notices is corrupt.
5. **A loaded project whose roadmap text is empty** → refuse,
   `why == SourceUnrecognised`, *not* markdown. `detectRoadmapFormat()` answers
   `"ants-v1"` for input it does not recognise, so the returned dialect cannot
   separate this from case 3 — `sawSignal` is what does.

Case 5's error is deliberately not `StoreFailed`: the store is fine and the
*file* is not, and the two send the user to different places.

Canonicalisation is asserted alongside: a project registered under its real path
resolves from a non-normalised spelling of the same path (`…/proj/.`), because
`readProjectByRoot()` is keyed on the canonical root and a raw-path lookup would
miss and report "not migrated" — the silent fallback INV-1 forbids, arriving
through the one door the invariant does not watch.

### `Inv2BackendsAgree`

Migrate a fixture's markdown, render that store back to markdown, parse **the
live rendered file**, and compare record-for-record against
`bulletsFromStore(…, includeArchive = false, …)`.

The comparison is against the *rendered* text and not the source fixture, and
that is the invariant's substance rather than a testing convenience: a migrated
project's `ROADMAP.md` **is** the render's output, so the rendered text is what
the markdown backend will actually be handed.

Equality over every compared field; `firstLine` and `lastLine` are asserted to
be **0** on the store path rather than compared — a store has no lines to number
and no walk can invent them.

The fixture carries the shapes the field table says a naive implementation gets
wrong: an item whose `id` column is empty (renders no bracket, so `id`,
`idToken` and `boldId` all come off the head line instead), a duplicated heading
title (the parser's slugger is stateful, so the second gets `-2`), preamble
bullets under the level-0 synthetic root (which emits no heading, so their
`sectionHeading` and `sectionSlug` are empty), and an over-long headline (which
truncates at 120 characters and then appends `…`).

### `Inv2Membership`

INV-2 scopes its equality to the renderable, filed subset, which excludes
`internal` and unfiled items *by definition* — so the three membership rules
that decide what `bulletsFromStore()` returns would otherwise ship with no case
at all.

Populates a store **directly**, not via migration, because migration cannot
produce an `internal` or an unfiled item: `visibility` defaults to `public` and
no migration path writes it, and every migrated item is filed. One `internal`,
one `dropped` and one unfiled item beside two ordinary ones, at
`includeArchive == false`:

- the `dropped` item is **present** — `emojiFor()` gives it 🚫 (ANTS-4977), so
  its head line carries a status marker and the parser reads it as a record;
- the `internal` item is **present** — `BulletRecord` has no visibility field,
  so the record is well-formed, and filtering here would give `roadmap_query` a
  visibility concept it has never had;
- the unfiled item is **present**, with an empty `sectionSlug`, sorted after
  every filed item. Running at `includeArchive == false` is also what pins that
  unfiled items survive the live-only scope: they have no section, therefore no
  `sourcePath` for the flag to test.

### `Inv3Ceiling`

Two generated projects sized **from the ceiling**: `kItemCeiling + 1` items must
refuse with `TooLarge`, and `kItemCeiling` must not — which is what pins `>`
rather than `>=`. The
refusal fires on `listItems().size()`, before any `readItem()` runs, so a
project over the ceiling never materialises the bodies the ceiling exists to
bound.

The count is a deliberately over-inclusive proxy for ANTS-3793 § 4's record
budget: it counts every item row, including the `internal` ones
the reader does not return. No case measures resident bytes — the budget is a
sizing input, not
something this invariant asserts.

### `Inv3Latency`

Warm p95 over repeated whole-project reads of a corpus-sized project, against
the 50 ms budget, or 100 ms on GitHub's shared runner (user, 2026-12-23). Each
timed read builds its records again; none is served from memory. It measures up to three times and fails only when every
attempt misses: runner noise misses one attempt, a read-path regression
misses all three.

**A timing assertion on a loaded host is a flake generator**, so this case
carries the `perf` label and the ceiling assertions do not — which is what § 6
means by "one ctest registration cannot be half-labelled".

The label is applied in `tests/slow_test_timeouts.cmake` rather than in
`CMakeLists.txt`, because bundle cases are discovered with
`gtest_discover_tests(DISCOVERY_MODE PRE_TEST)` and no test exists at configure
time for `set_tests_properties` to name. CTest reads `TEST_INCLUDE_FILES` after
discovery, which is the seam ANTS-3658 already built for its own per-case
`TIMEOUT`. Setting `LABELS` there *replaces* the bundle's `features;fast`, so
the case leaves the default presets and the pre-push gate — both filter
`-LE 'e2e|perf'` — and joins `ctest --preset=perf`.

Naming a test that does not exist in that file is **silently ignored**, so a
rename of `Inv3Latency` would quietly put a timing assertion back into the
pre-push gate. `Ants3793LatencyCaseIsPerfLabelled` is the guard for that.

### `Ants4426AppendAdvisoryReadsNoBody`

ANTS-3863 bounded the dispatch; ANTS-4426 is the follow-on that removes the one
remaining body read on `roadmap_log op:append`'s migrated path — the ANTS-2043
near-duplicate advisory, which parsed the whole of `ROADMAP.md` and now takes
its records from the store.

It is a **scrape rather than a behavioural case, and deliberately so**: the two
backends cannot disagree on a successful append, so re-introducing the file read
would change no answer and no assertion — only 3.8 MiB of read-and-parse per
append. `roadmap_log_possible_duplicates` INV-6 and INV-7 own the behaviour;
this owns the cost. Comments are stripped before matching, so the prose
explaining the removal cannot satisfy the scrape it is explaining.

## Mutations these fail against

Per this project's convention every case is verified RED against its *Breaks
when* mutation before the implementation is restored.

| Case | Mutation |
|---|---|
| `Inv1DispatchMarker` | resolve the marker once and cache it; fall back silently when the store will not open; refuse a recognisable foreign dialect instead of serving it markdown; look the project up by its raw path instead of its canonical one |
| `Inv2BackendsAgree` | order by `item_pk` instead of § 2.1.3's walk; return `item.body` raw; fill `id`/`idToken` from the `id` column; copy `status` verbatim instead of the emoji; drop `headline`'s 120-character ellipsis; copy a `level == 0` root's title into `sectionHeading`; slug sections statelessly |
| `Inv2Membership` | drop `dropped` items; filter `internal` ones; drop unfiled items, or emit them before the filed ones |
| `Inv3Ceiling` | test `>=` instead of `>`; (the ceiling tested after the item bodies are resident passes: nothing here observes the order) |
| `Ants4426AppendAdvisoryReadsNoBody` | re-introduce a `storeText.full()` read in `roadmap_log`'s store block — verified red 2026-08-18 |
| `Ants4431RoadmapQueryConstructsOneProvider` | construct a second `RoadmapText` in a branch; read `ROADMAP.md` with a raw `QFile` + `readAll()` — the second verified red 2026-10-01 against the four such reads it replaced |
| `Ants7166AppendBatchReadsRoadmapOnce` | read `ROADMAP.md` a second time for the write-target probe — verified red 2026-12-01 against the `fromFile` read it replaced |
