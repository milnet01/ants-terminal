# Review loop log — `docs/specs/ANTS-4909-colony-spawn.md`

## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|---|---|---|---|---|---|---|---|
| 1 | 2026-12-23 | 2 | 4 | 2 | 4 | 1 | 11 verified, 0 dismissed, all 11 fixed. Six were found while building the packet, before dispatch, three of them by running the quoted line in real shells: `fish` reads a backslash inside single quotes, so a prompt could run a command; a DEL erases the typed opening, with the same result; and a cap on the prompt let quotes push the line past what a terminal keeps. The other three: restored tabs, split panes and other windows missing from the count; an outer folder with `repo_root`; and INV-5's test, which could not reach the caller check. Both lanes held every question. Both found that a new shell has not changed folder when the tab opens (296 of 300 immediate reads showed the old folder), so a second spawn could miss it. One lane found two contradictions: a second spawn for one task promised `worktree_busy`, and the order of that code against `worker_limit`. Two more came from its open questions: the thread the verb runs on, and a `cwd` spelled through a symlink. Three open questions resolved clean. |
