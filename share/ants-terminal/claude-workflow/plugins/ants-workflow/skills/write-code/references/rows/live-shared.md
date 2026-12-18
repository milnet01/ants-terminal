# write-code Phase 1 row: live-shared

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**the check needs perturbing something LIVE and SHARED** — a running system daemon, a user session, a mounted device, a service another process depends on

## Check

**that the perturbation was real, and that you put it back.** Reading the reconnect path is not checking it; the only evidence a retry works is a connection that actually dropped

## Verb → fallback

**Record the state before you touch it, restore it after, and VERIFY the restore rather than assuming it.** `systemctl --user is-active <unit>`, a `pgrep`, whatever names the thing — run it before, and run it again at the end, and put both in the report. **Scope: something you did not start and do not own.** It does not fire on a container you created, a process you launched, a temp file, or a fixture.  **The restore half is safety, not a purpose rule** — see `references/rationale.md` § Run housekeeping's note — and it is not tradeable against coverage

**Neither check shows the perturbed state**, so the report does not show that the perturbation was real.
