# write-code Phase 0: an empty lookup

Read this when lookup 1 comes back empty, or `task_priors` returns a zero
count, at step 1 of `SKILL.md`'s run path.

## Lookup 1 came back empty

   **A zero that is NOT `scanned_nothing` does not mean no spec governs the
   file.** Every tier of this verb's matching is on the PATH, so a spec citing the
   module by SYMBOL carries nothing it can match. **Read `path_match_only` and
   `basename_matches` before trusting any zero** — the verb sets the first with a
   hint, and names in the second any spec citing the module by basename. **This is
   the dangerous direction and the verb's own schema says so**: Phase 0 makes this
   the first lookup, so a false zero sends the session to write against no contract
   at all. The fallback the hint names is a `workspace_search` for the module's
   stem across the specs directory.

   **Read `scanned_nothing` before reading `matched_count`.** The verb scans
   `docs/specs/` and tells you whether it scanned anything: `scanned_nothing:
   true`, beside a `specs_dir` field and a hint, means the directory is not
   there. That is not the same answer as "no spec matches". **From a linked
   worktree it says only that this branch lacks the directory**: re-run from
   a checkout that holds the specs (`git worktree list` names them). **Scope: fires on
   every empty lookup 1, ahead of any branch that assumes specs were read.** **Where the project keeps its contracts elsewhere,
   follow its own declared layout** — `.ants/project.json`'s `specs_dir` and
   `docs_dir` keys, which the verb's own hint names — and read them directly.
   **Scope: the contracts bearing on the files this edit touches**; reading the
   whole directory is a sweep.
   

   **A project may have NO specs directory by design, and that is a third
   answer.** `specs_dir` can be absent or point at nothing because the
   contracts are numbered design documents, ADRs or a single architecture
   file — not because the project is uncontracted. Read those instead — **the ones
   bearing on the files this edit touches**, reading the whole set being a
   sweep, the same line the other branches draw. Name what you read, and **do
   not record the edit as uncontracted**: that verdict belongs to a project
   whose contracts you looked for and did not find. **Deciding which documents
   are the contracts has no determinate output — say which you dismissed and
   why**, as `SKILL.md` Phase 0 requires.
   

   **A zero can be the path form rather than the project.** The verb
   substring-matches the string you pass against spec *bodies* — its own
   schema says so — and a spec cites a module however its author wrote it. So
   a correct project-relative path matches nothing whenever the spec spells it
   shorter, and nothing in the envelope says so. **Retry with the path's
   suffixes, dropping leading directories one at a time**, and only then
   search the module's own name across the specs directory. **Scope the
   retry with a `lane` or a `glob`.** Unscoped it walks the whole tree, and
   on a large one it hard-kills and returns `rg_failed` — which reads as an
   absence of contracts rather than a search that never finished. **Scope: an empty
   lookup 1 that scanned specs.** Every hit a retry produces goes to the
   non-empty branch in `SKILL.md` lookup 1 and is read there — a shorter string collides more
   easily, which is why the verb's schema warns against bare basenames.
   

   **A contract can sit beside its test rather than under `docs/specs/`.** A
   per-feature `tests/features/<name>/spec.md` is a contract the lookup 1 scan
   never reaches, and on a project that keeps them there it holds much of what
   governs an edit — so lookup 1 returns zero and the code reads as
   uncontracted. **Scope: an empty lookup 1, and the feature directories
   bearing on the files this edit touches**; reading the whole tree is a sweep,
   the same line the other branches draw. **Name the feature contracts you
   read and why you dismissed each** — a run that opened them and concluded the
   code was free is otherwise indistinguishable from one that never looked.

   **An empty result is not "nothing governs this".** `invariant_check` reads
   *specs*. A decision record carries no `INV-N` ids and is invisible to it, so
   a file whose real contract is an ADR comes back with zero matches and reads
   as uncontracted. **Scope: fires only on an empty lookup 1, and only on the decision records
   bearing on the files this edit touches** — reading every ADR in the project
   is a sweep, the same line `SKILL.md`'s non-empty branch draws for specs. Check them
   (`docs/decisions/`, or wherever its `documentation.md` puts them) before
   concluding the code is free. **Whether a decision record governs THIS change
   is judgement and no tool decides it**, so name the records you read and why
   you dismissed each — a run that opened them and concluded the code was free
   is otherwise indistinguishable from one that never looked. 

## `task_priors` returned a zero

   **An empty return is a fact about the parse, not about the project.**
   `task_priors` composes over `docs/specs/*.md`, the roadmap and
   `docs/decisions/`, so a project keeping any of the three elsewhere gets
   zeroes with no hint (measured 2026-08-22 on a project;
   `references/rationale.md`).
   **Where a count is zero, say so and go to the project's own layout**, the
   same route lookup 1 takes. **Scope: the specs, decision records and roadmap
   items bearing on the files this edit touches** — stated here rather than
   imported, because lookup 1's scope is about contracts and does not reach the
   roadmap half. Reading any of the three whole is a sweep.
