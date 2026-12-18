# Shared read cache (for parallel-subagent review skills)

Canonical pattern for the fan-out review skills — § 5 below is the live list,
and it is longer than the three this line used to name. When an orchestrator
dispatches **N sibling subagents** (one per lane / chunk) and every one of them
needs the **same** run-invariant material,
that material should be produced **once** and shared — not regenerated and
re-shipped N times, and not re-read from N different original files by each
subagent.

This is the skill-level answer to "why can't the MCP server just cache the
reads?" — it can't, because each subagent reads inside the harness, which the
MCP layer can't reach (Ants ANTS-3520). The orchestrator *can* reach it, so the
cache lives here, in the skill.

---

## 1. What is shared (cache it) vs unique (don't)

**Shared across every lane in a run — cache it:**

- The base brief / reviewer role / question or dimension list / output
  format — whatever the skill's own `references/` calls it. The two shapes
  differ: `review-contract` ships `brief-core.md` plus one `genre/*.md`
  overlay, `review-code` a dimension checklist. **Cite the skill's
  current file, never a name from here** — this list is an example of the
  *class*, and the two files it used to name were both renamed out from
  under it.
- The false-positive ledger block (identical for every lane).
- The project-context header (name, scope, frameworks, ship version).
- Any file **every** lane reads (e.g. the small cross-reference contracts
  `CLAUDE.md` / `README.md` in a cold review run).
- The sibling block, where the review uses one (`sibling-review.md`).

**Unique per lane — never fold into the shared block:**

- This lane's own source files / doc set / test-file chunk. These are
  *different work*, not duplication — folding them in would bloat every
  sibling's prompt with content it doesn't need.
- The per-lane ROADMAP slice (grepped for *this* lane's basenames).
- Cited-code regions (already narrowed — Ants ANTS-3522).

**Consulted, never bulk-read — leave as a search target:**

- Large append-only logs (`ROADMAP.md`, `CHANGELOG.md`). Search them for the
  specific ID/feature/version; never inline or full-read (Ants ANTS-3526).

---

## 2. The mechanism — write once, reference by path

1. **Assemble the shared block once.** Before the dispatch batch, the
   orchestrator builds the shared material a single time (compose the brief,
   load the FP-ledger, write the context header).
2. **Write it to a run-scoped temp file:**
   `<scratch>/<skill>-<sid>/shared-context.md`, where `<scratch>` is your
   project's scratch folder (`CLAUDE.md` rule 17a; never `/tmp`, which is RAM
   here), and `<sid>` is one literal
   session id minted per run (e.g. `SID=$(date +%Y%m%d-%H%M%S)-<project>-<skill>` —
   **not** `$$`, which resolves per-shell). The project keeps two
   projects' runs apart.
3. **Each per-lane prompt is then just:** `Read <shared-context path>` +
   the lane-unique tail (this lane's files/scope + a one-line "your lane is X").
4. **Tell each subagent not to re-fetch the shared files:** end the shared
   block with a line like *"The shared block above is provided in full — do
   NOT read its files again with your Read tool. Your lane's own files are
   not in it; read those as your steps say."* Otherwise a diligent subagent
   re-opens `CLAUDE.md` anyway and the read cache buys nothing. Say "the
   shared block", not "the files above": lanes read the latter as forbidding
   their own source.

### The file is not guaranteed to still be there

> **This subsection is NOT a token-cost rule, and its callers label the rest
> of this file as one.** A missing block does not cost tokens — it dispatches
> lanes with no brief, or fails several loops in. That changes what the run
> finds, so it is a purpose rule of whichever skill loaded this file, and a
> caller's housekeeping row must not cover it.

**Every read of the shared block is `rebuild if absent`, not `read`.** The run
directory is not durable for the length of a multi-loop run: a session restart, a scratchpad
cleanup or a reboot erases the run directory, and the procedure above reads as
though writing it once makes it permanent. That is a silent trap, because the
loss surfaces as a dispatch failing on a missing path several loops in, when the
material is most expensive to reconstruct.

So treat `<scratch>/<skill>-<sid>/` as a **cache, never a store**: before each
dispatch batch, check the block exists and rebuild it from its sources if it
does not. The same applies to every other run artifact the orchestrator parked
there — scrubbed lane copies, ledgers, per-lane state. Anything that cannot be
rebuilt from files still on disk does not belong in the run directory at all; it belongs in
a committed artifact (see `review-contract/references/run-mechanics.md` § Surfacing,
message 4, for that split).

Measured 2026-07-30: a restart mid-run destroyed a shared block *and* an
870-line redacted lane copy, and loop 4 could not dispatch until both were
rebuilt by hand.

### Byte-stability (unlocks the harness prompt cache)

Keep the shared block — and each lane's unique tail — **byte-identical across
loops**. Loop 2's brief for lane X must equal loop 1's, character for
character (this is also why cold-read independence forbids injecting
prior-loop findings). An identical leading prefix is what lets the harness's
prompt cache serve it to sibling and loop-N subagents at a fraction of the
cost. The orchestrator can't force a cache hit — it can only make the prefix
*eligible* by keeping it stable.

---

## 3. What this saves (and what it doesn't)

- **Orchestrator output — unconditional.** Producing the shared block once
  instead of re-emitting it into N prompts saves ~`(N−1) × block-size`
  orchestrator output tokens. Vetted on an 11-lane `review-code` sweep
  (2026-05-19): ~37 k output tokens saved by moving a 3.5 KB brief off-prompt.
- **Subagent input — a bonus, harness-dependent.** If the prompt cache serves
  the stable prefix, siblings/loops pay ~10 % for the shared block instead of
  full price. Claude Code normally caches, but the skill can't *guarantee* the
  hit — treat it as upside, not a promise.
- **Fewer disk reads / tool calls** — each subagent does one `Read` of the
  consolidated file instead of chasing N scattered originals.

**Honest bound:** this dedupes the **shared overhead** (brief, checklist,
ledger, context) — which is *small* relative to each lane's own files. The
per-lane source/doc/test reads dominate total cost and are genuinely unique,
so they can't be shared. Expect a real but bounded win, biggest when the
shared block is large (big dimension checklist + ledger + context) and the
lane count / loop count is high.

---

## 4. Cleanup / RAM

The temp dir is run-scoped: one shared file plus any per-lane scratch, all
under `<scratch>/<skill>-<sid>/`. Delete it at the end of the run (or on the next
run of the same skill). Bounded by one run's shared block — kilobytes, not
megabytes.

---

## 5. Applicability

| Skill | Fan-out? | Shared-read cache |
|---|---|---|
| `review-contract` | 1–3 lanes, parallel | **Marginal** — one doc, few lanes; the scrubbed doc copy still goes in the run dir |
| `review-code` | N lanes, single-tier by default | **Yes** — base brief + FP-ledger (+ per-lane roadmap slice stays unique) |
| `review-contract-set` | one lane per topic, parallel | **Yes** — the two questions + § Scope's exclusions are identical per lane |
| `review-skill` | `--lanes N`, parallel | **Yes** — the Purpose sentence, questions, exemptions, § Scope exclusions and both lane instructions are identical; only the enumeration slice is unique. Measured 2026-08-20: six lanes within ~300 tokens of one another at ~63.7 K each, so the shared part dominates (CFG-0164) |
| `review-code` | N lanes, two-tier | **Yes** — the predecessor `review-code` replaces |
| `review-tests` | N chunks, parallel | **Yes** — the lane brief + active dimension subset + framework context |
| `check-code` | **none** — it dispatches no agent at all | **N/A** — nothing to share |
| `/debt-sweep` | single sweep agent | **N/A** — no siblings to share across |

Single-agent skills gain nothing from a *shared* cache (there's no second
reader) — their token discipline is elsewhere (scope narrowing, grep
pre-pass, capped output).
