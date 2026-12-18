# write-code Phase 0: a new file, a roadmap item, an external library

Read this when the edit creates or renames a file, works a roadmap item, or
writes against an external library, at step 1 of `SKILL.md`'s run path. Each
section below applies only on its own trigger.

## A new file or a rename — at lookup 1

   **A new file has no path a spec can cite yet**: run lookup 1 on the existing
   files it joins — its callers and its directory's neighbours. **On a rename,
   the old name's `files_only` search, run over the specs directory too, is
   the stem-search fallback in `references/phase-0-empty-contract.md`**; one call serves both.

## A roadmap item — at lookup 2

   **On a roadmap item, first check whether the code it cites changed after
   the item was filed**: `git log -L :<function>:<file>`, or `git log -S
   <symbol>`, on upstream too where the project syncs one. Skip it when the
   item is newer than the file's last commit (`git log -1 --format=%cs
   <file>`). A cited line number has usually moved, so check the function.
   Reported 2026-10-01 by RetroArch: RETR-S0068 had already been fixed
   upstream, and a planned build and push came down to one flip.

## An external library — before the first edit

If this edit writes against an external library, confirm the version the project
actually pins **before** writing to the idiom you remember (`dependencies.md`).
**Scope: the libraries this edit writes against**, not every library the task
calls. **Nothing records whether the lookup came before the edit** — the call
is on the transcript and its position is not.
