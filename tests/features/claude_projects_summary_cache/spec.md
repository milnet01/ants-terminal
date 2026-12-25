# Feature: the Projects dialog reads a session's summary once

## Problem

`ClaudeIntegration::discoverProjects` loads the first user message of the
first five sessions per project. `ClaudeProjectsDialog::populateSessions`
loads the rest when a project is selected, but never stores the result, so
every click on a project re-reads those transcripts' headers (ANTS-5092).

## Contract

The dialog stores each summary it loads on its copy of the session, so
selecting the same project again reads no transcript. A summary that
`discoverProjects` loaded counts as loaded, even when it is empty
(ANTS-5887). `refresh()` rediscovers the projects and starts over. Both
loads run on a worker (ANTS-7343), so the tests wait for them to land.

## Invariants

**INV-1 — a lazily loaded summary is kept.** A project with six sessions
is selected, and the sixth session shows its first user message. Its
transcript is deleted and the project is selected again. The sixth session
still shows that message, not "(empty session)".

**INV-2 — a preloaded empty summary is not read again.** The newest
session has no user message when the projects are discovered. A user
message is then written to it, and the project is selected. The session
shows "(empty session)".

**INV-3 — the project list keeps the chosen order (ANTS-7884).** It opens
sorted by folder name, letter case ignored and numbers by value. "Most
recently used" puts the newest session's project first. Changing the order
keeps the selected project, and the choice is stored as
`claude_project_sort` for the next opening.
