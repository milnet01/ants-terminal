# Feature: open pull requests and issues on the status bar

## Contract (ANTS-6295)

Beside the Public/Private badge, a chip shows how much is open on the focused
tab's GitHub repository, such as "2 PRs · 5 issues".

- **INV-1** — one `gh` query returns the visibility and both counts, so the
  chip adds no GitHub request and shares the badge's cache time. The owner and
  name travel as query variables: no part of a hostile clone's address reaches
  `gh` as a flag or as query text.
- **INV-2** — a count of zero is left out, one is singular, and with nothing
  open the chip is hidden.
- **INV-3** — each count links to its own list on GitHub, opened in the browser.
- **INV-4** — the chip hides wherever the badge does: no GitHub remote, no
  `gh`, a failed query, or a tab in another folder.

The chip uses the theme's text colour. The colours beside it carry a meaning,
and open work is not a state.

## Test

`test_repo_open_work.cpp`: the helpers in `src/repobadge.h`, and a real window
with a stand-in `gh`.
