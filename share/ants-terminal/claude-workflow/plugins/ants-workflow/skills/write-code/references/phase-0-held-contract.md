# write-code Phase 0: a held contract

Read this when the run claims a verified contract it already holds, at step 1
of `SKILL.md`'s run path, before the four lookups.

**If you already hold a verified contract for this task, it *is* Phase 0 — do
not re-fetch what you are holding.** Phase 0's lookups exist to assemble one, and
re-running them re-pulls it at full cost. **That is a cost rule and `references/rationale.md`
§ Run housekeeping declares it** — re-fetching a contract you already hold returns
the same contract, so the implementation is exactly as clean either way. The
*never covers lookup 1* rule below, and the two verification bullets under it,
are **not** part of that label: they change coverage.  Four forms count:

- **A `write-spec` plan.**
- **A roadmap item whose body records the design chosen for it**, its claims
  checked this session.
- **A triage or debugging pass earlier *this session* that root-caused each
  item against current source** — stronger, because its claims were checked
  minutes ago rather than in a past session.
- **A task briefing pointing at a specific spec section.** Then fetch it
  directly — `workspace_search` the invariant id, `read_region` the sections it
  names — which beats lookup 1 outright, because `invariant_check` answers
  *which specs govern these files* and you already know. **That is the
  condition, and it is the whole of it: the briefing must name every spec
  governing these files.** Where it names one section and a second spec governs
  them too, the direct fetch returns the first and the verb would have returned
  both — so a partial briefing is lookup 1's case, not form 4's. **Given the
  condition, the preference between the two routes is a cost rule and `references/rationale.md`
  § Run housekeeping declares it** — both return the contract, so the implementation
  is exactly as clean either way. It is NOT covered by the bypass row, which is scoped to the
  do-not-re-fetch half, and form 4 replaces the verb rather than skipping the
  question. 

**The bypass covers lookups 2, 3 and 4 — priors, reuse and convention. It never
covers lookup 1.** A contract you do not hold is exactly what a held contract
cannot have given you. Forms 1 and 2 say nothing about a spec you have not
already read, and form 4 replaces the verb with a direct fetch rather than
skipping the question. So settle which specs govern these files whatever else
you are holding. 

**And it never reaches lookup 2's verify-the-claims half — only the
`task_priors` call.** On a fix pass the roadmap bullet's claims *are* the input
you were handed, so a bypass swallowing them would skip the one check that
catches a wrong repro. Form 4 is the sharp case: a briefing pointing at a spec
section says nothing about a bullet's technical claims. **Scope: the claims
this edit builds on, wherever you hold them from** — not the call, and not
claims the edit does not rest on. 

**What opens the bypass is that the claims were *verified*, not that they were
written down.** A contract from a *past* session is a claim like any other, so
spend the saved budget here instead. **Both bullets below fire only when a held
contract is claimed.**

**Nothing verifies that the earlier pass verified anything.** Forms 1 and 2
rest on the run's own recall of work done before it, and a run holding a
genuinely verified contract produces output identical to one that believes it
does — those lookups are simply absent from both. **Say which form you claimed and when its claims were checked**, so the
bypass leaves a trace at all.

- **Verify the citations you are about to build against still resolve** —
  the symbols, paths, line numbers and versions *this edit touches*. Not
  every citation in the document; that is a sweep, and `check-doc-facts`
  owns it.
- **Verify the acceptance criteria *this edit is meant to satisfy* are
  observable** — not every criterion in the contract. A verify step naming an
  artifact (a capture, a log line, a generated file) is a gate only if that
  artifact can be produced *and* can frame what the criterion describes.
  **Reviewing the whole contract this way is `write-spec`'s gate, run before
  an implementer sees it.** This check is narrower — the slice in hand — and
  it fires whether or not the spec passed that gate.
  **Producing the artifact is mechanical; deciding that it *frames* what the
  criterion describes is judgement, and no tool decides it.** Name the criteria
  you could not settle rather than passing them in silence.
