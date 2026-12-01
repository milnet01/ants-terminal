# ANTS-3504 — ship-date stamp on shipped feedback findings (stale-binary self-check)

**Status:** shipped (0.7.100, 2026-07-22) — cold-eyes clean (4 loops); shipped as
`FeedbackFile::shipDateFromRoadmapBody` + the `compactResolved` (removed in
ANTS-4513) dated stub + `cmdFeedbackQuery` `shipped_date`, tests
`tests/features/feedback_log_compact_resolved/` (`FeedbackShipDate.*`; the stub
cases went with the retired op, the extractor and query cases remain).
Goes live in a session once its MCP server is relaunched onto this build.
**Kind:** enhancement
**Source:** user-request-2026-07-12 (stamp the shipping build into feedback files so other CC sessions self-check before re-reporting)

## 1. Problem

The dominant failure mode in the `*_Ants_MCP_Feedback.md` corpus is the
**stale-binary re-report**: a contributor session running an old MCP-server
binary re-files a bug that already shipped, because it cannot tell
"not fixed yet" from "fixed — you just need to relaunch." The 2026-07-10 triage
batch alone had **8 of ~14** external findings be re-reports of already-shipped
fixes (ROADMAP ANTS-3499 tallies them); the 2026-07-12 finbreak batch added
three more (ANTS-3468 re-confirmations).

The information needed to self-check already exists on both sides but is never
joined:

- Each session's `session_orient` returns `server_build.build_commit` +
  `server_build.build_date` — *when the running binary was built*.
- A fix's ship date is recorded in its `ROADMAP.md` bullet's `Resolved <date>`
  line (parentheses optional — see §2.1) — *when the fix shipped*.

If a shipped finding carried its fix's ship-date, a contributor could compare
`build_date < shipped_date ⟹ relaunch before re-reporting`. ANTS-3499 proposed
solving this binary-side (the server computes how far behind HEAD it is), but
that needs the running binary to know where its own source repo lives — brittle
for the home-copy, location-independent binary. This spec is the simpler
feedback-file-side half: **record the ship-date where the fix is marked shipped**,
so the contributor's normal read path surfaces it.

The anchor is the **date**, not the version string: `ANTS_VERSION` (e.g.
`0.7.99`) spans many commits and cannot distinguish a pre-fix from a post-fix
build, whereas `build_date` is directly comparable to a `Resolved` date. A
short commit is intentionally NOT stamped: mapping an id → its shipping commit
is not reliably mechanical (an id may appear in several commits, or none), while
the `Resolved` date is a single, mechanically-parseable field the maintainer
already writes.

## 2. Surface

Two touch-points, both fed from the same ship-date source.

### 2.1 Ship-date source

`shipDateFromRoadmapBody` (the id's ship-date) = the ISO date captured by the **last** line of the id's
`ROADMAP.md` bullet body (`RoadmapDialog::BulletRecord::body`, which carries the
bullet's continuation lines — the parser stores them with leading indent
trimmed) matching the anchored regex

```
^\s*Resolved\s+\(?(\d{4}-\d{2}-\d{2})
```

— a line-leading `Resolved` marker, then the ISO date **with or without**
surrounding parentheses. This both-forms rule is load-bearing: the live corpus
mixes `Resolved (2026-07-09):` **and** un-parenthesized `Resolved 2026-05-29:` /
`Resolved 2026-05-26 (in-session …).`, so a parens-only matcher would silently
emit no ship-date for most shipped bullets and the feature would no-op.

The `^\s*Resolved\s+\(?\d` shape is deliberately narrow: it matches only a
**line-leading** `Resolved` immediately followed by the (optionally
parenthesised) date. This excludes prose (`Resolved the deadlock` — no date
follows) AND the less-common corpus variants `… .** Resolved 2026-05-08 by …`
(mid-line, not line-leading) and `Resolved as of 2026-04-28` (a word between
`Resolved` and the date). Those variants therefore yield **no** ship-date and
fall back to the dateless stub — an accepted graceful miss, not a
correctness bug; the canonical resolution note (§ below) is line-leading.

"Last" because a bullet may carry `Progress (date)` lines and earlier
`Resolved`/`Progress` updates before its final `Resolved` line; the final
resolution is the ship date. This intra-bullet rule is **positional-last** (the
last matching line, by design), which is distinct from the cross-id rule when a
finding maps to several ids — there the date `compact_resolved` (removed in ANTS-4513) stamped is the **max** across the
per-id dates (§2.2, INV-3). When no body line matches, the id has **no**
ship-date (graceful — never fabricated). `shipDateFromRoadmapBody` is the single helper
both surfaces below (§2.2 compaction, §2.3 query) consume; it applies the regex
per body line (the `body` is one `\n`-joined string, so split on `\n` or use
`QRegularExpression::MultilineOption`) and takes the **last** match.

The `Resolved <date>:` resolution note is the established maintainer convention,
written via `roadmap_log op:flip` / `op:annotate` `note=` (it is a de-facto
habit, not yet a `roadmap-format.md` rule). ANTS-3504 reads it opportunistically
and degrades to the dateless form when absent, so it imposes no new authoring
obligation.

### 2.2 `compact_resolved` (removed in ANTS-4513) stub carries the date

When `compact_resolved` (removed in ANTS-4513) collapses a shipped finding, its provenance stub gains
the ship-date:

```
→ shipped ✅ 2026-07-12 (write-up compacted, ANTS-3443)
```

When no ship-date is resolvable for the finding's id(s), the stub is the
pre-3504 dateless form (`→ shipped ✅ (write-up compacted, ANTS-3443)`) — no
regression. A finding with multiple shipped ids stamps the **latest** (max) of
their ship-dates (conservative: "relaunch if your build predates the newest fix
folded in here").

**Plumbing.** The pure `FeedbackFile::compactResolved(content, opts)` (removed in ANTS-4513) renders the
stub but receives the roadmap only as the `ResolveOptions.roadmapIds` /
`.shippedIds` (`ResolveOptions` removed in ANTS-4513) *sets*. ANTS-3504 adds one `ResolveOptions` field — an id→ship-date
map — that the `cmdFeedbackLog` wrapper fills from the **same**
`RoadmapDialog::parseBullets` pass that already fills those sets (running the
§2.1 regex over each ✅ bullet's `body`). The pure helper only looks the date up
per collapsed finding and picks the max; it never parses roadmap text itself, so
INV-5 (no synthesis) is tested at the wrapper's extraction and the helper's
lookup, not inside a roadmap parser.

The first-collapse date is **frozen** by INV-2's never-re-collapse rule: if the
maintainer later amends the bullet's `Resolved` date, the already-stubbed finding
keeps the date captured at collapse time (a re-run is a no-op — the `hasStub` (removed in ANTS-4513)
probe skips it). This is by design and consistent with the ANTS-3443
never-re-collapse contract; git retains the bullet's history.

### 2.3 `feedback_query.mapped_id_status` carries the date

Each `mapped_id_status` entry gains an optional `shipped_date`:

```json
{"id": "ANTS-3468", "status": "✅", "shipped_date": "2026-07-09"}
```

`shipped_date` is present **only** when `status == "✅"` and a `Resolved` date is
parseable for that id. This is the actionable surface: a contributor's normal
`feedback_query` read gets both the live status and the ship-date, so the
`build_date < shipped_date ⟹ relaunch` check needs no raw-file read.

**Plumbing.** `cmdFeedbackQuery` already resolves each mapped id's live status
against `ROADMAP.md` (the `mapped_id_status` builder, ANTS-3478). ANTS-3504
extends that same resolution to also run `shipDateFromRoadmapBody` (§2.1) over the id's
`RoadmapDialog::parseBullets` `body` and attach the result as `shipped_date` on
the ✅ entries. The existing builder's id→status map keeps only `status` (it
discards `body`), so the companion id→ship-date capture is added to that same
`parseBullets` loop — the query surface's own path, distinct from §2.2's
`ResolveOptions` map but sharing the one `shipDateFromRoadmapBody` extraction rule.

### 2.4 Contributor convention (documented, not enforced)

A contributor, before re-reporting a finding whose `mapped_id_status` is ✅,
compares its `shipped_date` against their own `session_orient`
`server_build.build_date`. If the build predates the ship-date, the running
binary is stale — relaunch before assuming the fix did not land. Advisory only;
no verb blocks on it.

## 3. Invariants

- **INV-1** — `compact_resolved` (removed in ANTS-4513)'s collapse stub carries the ship-date captured
  by the §2.1 regex (the ✅ bullet's last `Resolved` line, parentheses optional)
  when one is parseable; otherwise the dateless pre-3504 stub is emitted verbatim
  (no regression for a bullet with no `Resolved` line).
- **INV-2** — idempotent: re-running `compact_resolved` (removed in ANTS-4513) on a file whose stubs
  already carry dates is a byte-identical no-op. The `→ shipped` already-stub
  probe still matches the dated stub, so a collapsed finding is never
  re-collapsed or double-stamped.
- **INV-3** — `compact_resolved` (removed in ANTS-4513): a finding with multiple shipped ids stamps the **maximum**
  (latest, lexicographic == chronological for `YYYY-MM-DD`) ship-date among its
  ids that have one; ids without a ship-date do not lower the max.
- **INV-4** — `feedback_query.mapped_id_status[i].shipped_date` is present iff
  that id's `status == "✅"` and a `Resolved` date is parseable; it is absent
  for non-✅ ids and for ✅ ids whose bullet has no `Resolved` line. No
  fabrication.
- **INV-5** — the stamped/echoed date is copied verbatim from the §2.1 regex's
  ISO-date capture on the bullet's `Resolved` line; the verbs never synthesise a
  date (e.g. the compaction wall-clock) when the source is absent.

## 4. Tests

**Amended 2026-08-15 (ANTS-4135) — the new bundle was never created, and the
rows below all landed in `tests/features/feedback_log_compact_resolved/`
instead.** That is the right home in hindsight: every row drives
`op:"compact_resolved"` (removed in ANTS-4513), so a second bundle would have split one verb's
conformance across two directories. Recorded rather than repaired, because
the tests exist and pass — what was false was this paragraph, which named a
directory no reader could open while the spec's status said *Implemented*.

Originally planned as `tests/features/feedback_ship_date/` (not built) +
extensions to the existing `feedback_log_compact_resolved` / `feedback_query`
conformance:

1. **Stub carries the date** — a ✅ finding whose ROADMAP bullet body contains
   `Resolved (2026-07-12): …` collapses to `→ shipped ✅ 2026-07-12 (write-up
   compacted, ANTS-3443)`. (removed in ANTS-4513)
2. **Dateless fallback + no synthesis** — a ✅ finding whose bullet has no
   `Resolved` line collapses to the pre-3504 dateless stub, and the stub carries
   **no** date at all — the compaction wall-clock is never substituted (INV-1,
   INV-5). (removed in ANTS-4513)
3. **Idempotent** — re-running `compact_resolved` on the dated output is a
   byte-identical no-op (INV-2). (removed in ANTS-4513)
4. **Multi-id max (incl. a dateless id)** — a finding mapped to two ✅ ids with
   `Resolved` dates `2026-07-05` and `2026-07-12` stamps `2026-07-12`; and a
   finding mapped to one dated (`2026-07-12`) + one dateless ✅ id still stamps
   `2026-07-12` — the dateless id does not lower the max (INV-3). (removed in ANTS-4513)
5. **Progress-then-Resolved** — a bullet with `Progress (2026-07-01)` then
   `Resolved (2026-07-09)` stamps `2026-07-09`, not the Progress date (§2.1). Now asserted on
   `FeedbackFile::shipDateFromRoadmapBody` in `FeedbackShipDate.ExtractorBothFormsAndMisses`.
6. **Un-parenthesized form** — a bullet whose only date line is the no-paren
   `Resolved 2026-07-12: …` (and a second case `Resolved 2026-07-12 (note).`)
   stamps `2026-07-12`, proving the §2.1 both-forms regex (this is the corpus's
   majority form — C1). Now in `FeedbackShipDate.ExtractorBothFormsAndMisses`.
7. **Prose is not a date** — a bullet body line `Resolved the deadlock in …`
   (no ISO date) yields no ship-date → dateless stub (§2.1 anchor). Now in
   `FeedbackShipDate.ExtractorBothFormsAndMisses`.
8. **feedback_query shipped_date** — `mapped_id_status` carries `shipped_date`
   for a ✅ id with a `Resolved` date and omits it for a non-✅ id and for a ✅
   id without a `Resolved` line (INV-4). Test: `FeedbackShipDate.LiveQueryEmitsShippedDate`.
9. **Wiring** — source-scrape that `cmdFeedbackLog op:compact_resolved` (removed in ANTS-4513) and
   `cmdFeedbackQuery` both populate the ship-date from the parsed bullets, and
   the `feedback_query` schema/description documents `shipped_date`.
   Test: `FeedbackShipDate.WiringSharedExtractor`.

## 5. Cold-eyes loop log

Rows live in [`../reviews/ANTS-3504-ship-date-stamp-shipped-feedback-loop-log.md`](../reviews/ANTS-3504-ship-date-stamp-shipped-feedback-loop-log.md).
