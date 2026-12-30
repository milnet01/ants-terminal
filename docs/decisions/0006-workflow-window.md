# ADR-0006: The Workflow window runs project steps without an AI

- **Status:** Accepted (2026-12-30)
- **Date:** 2026-12-30
- **Deciders:** Project lead (the ask, 2026-04-30 and 2026-12-30), Claude
  (the design)
- **Related:** ROADMAP.md ANTS-1108, ANTS-1057 (New Project),
  [ADR-0004](0004-same-uid-trust-model-for-mcp-audit-suite.md) (who is trusted
  to run what)

## Context

The project lead asked that anyone using Ants Terminal can do the mechanical
steps of a project without a Claude subscription, and that Claude spends no
tokens on them.

Since that ask, most steps gained an engine that needs no AI. A survey of the
code on 2026-12-30 found:

| Step | In the window | Engine |
|---|---|---|
| Start a project from a template | File › New Project | `ProjectTemplate` |
| Run the audit, put findings on the roadmap | Tools › Project Audit | `AuditEngine` |
| Sweep for leftovers | Project Audit, Debt Sweep tab | `DebtSweepEngine` |
| Split a code review into parts | Tools › Review | `IndieReviewEngine` |
| Build, test, lint | — | `verify_changes` |
| Do all files agree on the version | — | `version_check` |
| Add a roadmap item, mark one done | — | `roadmap_log` |
| Add a line to the changelog | — | `changelog_log` |
| Change the version | — | — |
| Make a release | — | a project's own release script |

So this is one window over engines that exist, plus one engine for the version
change. It is not a second implementation of the workflow.

## Decision

1. **Each step is one `ants-mcpd --call <verb>` in a child process.** A
   release is the exception: it runs the project's own two commands, and works
   without `ants-mcpd`. The window links no engine. A person and Claude then get the same checks and the
   same refusals. A stuck step is stopped by ending its process, and a rebuilt
   `ants-mcpd` reaches the open window with no relaunch.
2. **The window keeps no state file.** It reads git, the roadmap, the
   changelog and `.claude/bump.json` each time. ANTS-1108 named
   `.claude/workflow.md`; no project folder beside this one has that file, and a
   second record of the state could disagree with the first.
3. **A person types the words.** The window never writes prose and never calls
   a model.
4. **A step that leaves the computer asks first, every time,** and names what
   will be published and where. A release is always rehearsed before that
   question. Nothing is remembered as "always allow".
5. **Audit, debt sweep, reviews and New Project keep their own windows.** The
   Workflow window opens them.

## Phases

Each phase ships on its own.

1. **Check and record.** Tools › Workflow. Build, test and lint with the
   results and the output of what failed; do the version numbers agree; add a
   roadmap item and copy its id; mark an item done; add a changelog line; open
   the audit and review windows.
2. **Version.** A `version_bump` verb that applies `.claude/bump.json` to every
   listed file or to none, and its button. Files outside the project are
   refused.
3. **Release.** Runs the project's own release commands, which its
   `.ants/project.json` names under `release`: rehearse, show the output, ask,
   then run in a tab. A project that names none gets no button.
4. **Two more sweeps and a test starter.** Open roadmap items a commit already
   names; comments that name a type that is gone; a test file started from a
   spec's invariants.

## Alternatives considered

- **Link the engines and run them on worker threads.** Faster to start, but a
  stuck build could only be ended with the terminal, and a fix would need a
  relaunch, which closes every Claude Code session in its tabs.
- **Type the commands into a tab.** Simple, and the output is live, but the
  window could not say what passed.
- **One "next step" wizard.** It would need rules for what comes next, and each
  project's workflow differs.

## Consequences

- A step takes a moment longer, because `ants-mcpd` starts for each one.
- A verb's reply is now also read by the window, so removing or renaming a
  field it reads breaks the window. Its tests run the real `ants-mcpd`.
- `ants-mcpd --call` gives up after 15 minutes. A slower test suite is
  reported as not finished, never as passed.
