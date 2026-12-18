# <ID> — <topic> — build plan

**Spec:** [docs/specs/<ID>-<topic>.md](../specs/<ID>-<topic>.md)
**Status:** not started | in progress | done (YYYY-MM-DD).
<!-- A plan's own vocabulary — not the spec Status lifecycle. -->

<!-- A plan holds build steps only. Design rationale lives in the spec —
     documentation.md §3.2 owns that rule and says why. -->

## Steps

<Every step needs an observable verification. A step whose completion
 cannot be observed is a step nobody can tell you finished.
 Cite the invariant a step satisfies where it is not obvious.>

1. <action> → **verify:** <the observable check that it worked>
2. <action> → **verify:** <…> (satisfies INV-2)
3. <action> → **verify:** <…>

## Definition of done

<The whole-item check: the command you run, and what it prints when this
 is finished.>

## Cold-eyes loop log

Rows live in `../reviews/<ID>-<topic>-plan-loop-log.md`.

<Replace that path with this plan's own filename plus `-plan-loop-log`.
 Delete this section unless the user asks for a review; `review-contract`
 then writes the record's rows.
 `spec-format.md` §8 owns the rule and §6 the record's shape.>
