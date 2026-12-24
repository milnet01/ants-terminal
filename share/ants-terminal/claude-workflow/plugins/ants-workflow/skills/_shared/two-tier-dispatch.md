# Two-tier dispatch — cheap breadth, then strong depth

A token-saving dispatch pattern for the multi-agent review skills
(`review-code`, `review-tests`). **Both make it opt-in rather than default**,
and each states its own reason — read that section before assuming the pattern
is on. Most review units (lanes /
chunks) come back clean — a 2026-06-26 `review-code` run had 11 of 13 lanes
with zero CRITICAL/HIGH — so dispatching every unit at full model pays
strong-model cost on units with nothing to find. Route attention instead: a
cheap model scans everything for breadth; the strong model deep-reads only the
units that showed signal.

Origin: `review-code` ANTS-2208 (two-tier) + ANTS-2209 (corroboration-driven
depth). Ported to `/test-audit` by ANTS-3529 — that skill was replaced by
`review-tests` on 2026-08-18, which kept the pattern behind `--two-tier` — and
to `/cold-eyes-tree`, since retired. Not used by
`review-contract`, whose 1–3 lanes over one document give the router no subset to
find — see its Phase 2.

## The three sub-passes

**Pass A — breadth (cheap model, ALL units, one parallel batch).** Dispatch
every unit on a cheap model (`Agent(..., model: "haiku")`), breadth-only: the
brief asks each agent to LOCATE suspect spots and name the review dimension —
not to write the full adversarial analysis or propose fixes. Severity floor
MEDIUM. Same cold-read discipline as the strong pass (no author intent, no
prior-loop findings). One parallel batch; only serialise if you hit a platform
concurrency cap.

**Doc lanes have no severity scale — read "MEDIUM+" as "any suspect".** A doc
lane answers four questions and every finding that answers one changes what
gets built, so there is no floor to set and nothing to under-rate. A doc unit escalates on one suspect answering any of Q1–Q4. The
severity language below is the code path (`review-code`).

**Pass B — select the escalation set.** A unit escalates iff it surfaced ≥1
MEDIUM+ suspect spot in Pass A. Where the skill supports corroboration
(`review-code`'s `indie_review_corroborate`), every `(file,line)` cited by ≥2
units is gold signal and always escalates. Units with zero MEDIUM+ suspects are
DONE — they keep their cheap-pass "no findings" verdict and are not
re-dispatched. Log escalated-vs-accepted-clean units so coverage is visible —
never silently drop a unit.

**Pass C — depth (strong model, escalated units only).** Re-dispatch only the
escalation set to the strong model (`--model opus`; `review-lane` pins
Sonnet) for the full cold-read: the complete base
brief, no severity floor. This is where the authoritative verdicts come from;
Pass A only routes attention. Corroborated findings get the deepest scrutiny.

## Rigor tradeoff and mitigations

A cheap breadth model CAN false-clean a subtle finding it never escalates —
that is the cost of the pattern.

> **Nothing downstream catches a false-clean, and this section said otherwise
> until 2026-08-15.** It offered orchestrator verification as the reason the
> tradeoff is acceptable. Verification opens a finding that came back and
> checks it, so it catches a finding that is **wrong**. The risk here is a
> finding that is **absent**, and no amount of checking what returned tells
> you what did not. **The only controls are the two below** — the escalation
> floor and the no-certification rule — and both act at Pass A, before
> anything is dropped.

Hold the tradeoff down with:

- **Escalate on ANY suspicion.** The threshold is deliberately low — a unit
  that flags even one uncertain spot escalates. When unsure, escalate; the
  strong pass is the filter, not the cheap one.
- **MEDIUM floor, not HIGH.** A cheap model under-rates severity; flooring at
  MEDIUM (not HIGH) keeps borderline spots in the escalation set.
- **Corroboration escalates unconditionally.** Any spot two units independently
  name escalates regardless of its cheap-pass severity.
- **A breadth pass reports; it does not certify.** "Escalate on ANY suspicion"
  has no answer for a unit that suspects nothing *because it cannot see* — zero
  suspicion and a clean unit are the same signal. So a cheap unit may write
  "nothing found", and may not write "verified sound". Measured 2026-07-28
  (cold-eyes-tree): three cheap lanes returned zero suspects and confident soundness
  paragraphs; the depth pass on the same lanes and the same brief returned 3
  CRITICAL, each falsifying one of those paragraphs. **Put the rule in the Pass
  A prompt text, not just here** — a rule the orchestrator has read binds no
  lane. Mark the brief as a breadth pass, quote the rule (`review-contract`
  does, via its `references/brief-core.md` § RULES), and drop any output
  heading that asks a lane to certify ("Covered by spec and looks correct" and
  friends invite exactly the paragraph the rule forbids — replace with a
  files-scanned list). Re-measured 2026-08-03 on `review-code`: 3 of 14
  breadth lanes certified soundness with the rule left out of the prompt.
  Skills that loop should also refuse to let a cheap-only pass carry a done
  verdict.
- **Graceful degradation.** On a dirty unit-set where most units flag, the
  pattern degrades to near the old single-tier cost (the breadth pass becomes
  overhead) — acceptable, because a dirty codebase is exactly when you want
  every unit deep-read.

## Cost model

For U units of which E escalate, with a cheap model ≈ ⅛ the strong tier: cost ≈
`U/8 + E` strong-unit-equivalents vs. `U` for single-tier. A 13-unit set with 2
escalating pays ≈ `13/8 + 2 ≈ 3.6` vs. 13 — a ~70% cut on a clean sweep,
scaling down to ~0 saving as E→U.

## Not for

- **Single-agent skills** (`check-code`, `/debt-sweep`) — no breadth/depth split
  with one agent.
- **`--quick` modes** that are already a single cheap pass — they skip Pass C
  by definition; report the cheap-pass MEDIUM+ findings as provisional.
