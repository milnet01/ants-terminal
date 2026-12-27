# Feature: open work and the latest checks on the status bar

## Contract (ANTS-6295, ANTS-7221)

Beside the Public/Private badge, a chip shows how much is open on the focused
tab's GitHub repository, such as "2 PRs · 5 issues". A second one shows how the
branch's latest checks went: "Checks running", "Checks passed" or
"✗ Checks failed". Checks are CI runs, deploys and whatever else reports to
GitHub.

- **INV-1** — one `gh` query returns the visibility, both counts and the checks,
  so the chips add no GitHub request and share the badge's cache time. The
  owner, name and branch travel as query variables: no part of a hostile clone
  reaches `gh` as a flag or as query text.
- **INV-2** — a count of zero is left out, one is singular, and with nothing
  open the chip is hidden.
- **INV-3** — each count links to its own list on GitHub, opened in the browser.
- **INV-4** — the chips hide wherever the badge does: no GitHub remote, no
  `gh`, a failed query, or a tab in another folder. A query that could not read
  only the checks is not a failed one.
- **INV-5** — the checks are those of the newest commit on the branch that has
  any, since a push can run none. Where no recent commit has checks, or GitHub
  does not have the branch, the chip hides. Another branch is asked about anew, with the badge and the
  counts left up.
- **INV-6** — the checks chip opens the page of a check that failed, else the
  commit's. A check can name any address as its own, so one outside the
  repository on GitHub opens the commit's page instead.
- **INV-7** — its hover text names the commit, and the check that failed.

The chips use the theme's text colour, since the colours beside them carry a
meaning. Failed checks are the exception, in the theme's red.

## Test

`test_repo_open_work.cpp`: the helpers in `src/repobadge.h`, and a real window
with a stand-in `gh`.
