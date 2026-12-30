# ANTS-1108 — the Workflow window

The decision is [ADR-0006](../../../docs/decisions/0006-workflow-window.md).
Tools › Workflow runs a project's checks, adds to its roadmap and changelog,
changes its version number and makes its release, with no model involved.
`McpdRunner` (`src/mcpdrunner.h`) runs one Ants MCP verb as a child process,
`WorkflowDialog` (`src/workflowdialog.h`) is the window, `ReleaseBox`
(`src/releasebox.h`) its release part and `UpkeepBox` (`src/upkeepbox.h`) its
part for leftovers and test starters.

**Reload.** The window arrives with a relaunch. What a step does lives in
`ants-mcpd`, started for each step, so a rebuilt one reaches an open window. The
window's Stop button ends the checks; closing it does too.

## How it runs

Most cases use a stub `ants-mcpd` that logs each verb with its arguments and
answers from a file. The cases named `Real` run the real one on a throwaway
project and data folder, so a field renamed in a verb fails here.

## Invariants

- **INV-1** — Run the Checks calls `verify_changes` once for the build, once for
  the tests and once for the lint, then `version_check`, each when the one
  before has ended. Each row says how it went, in words as well as a mark. A
  build that fails ends the run, and what was not run says so. *Test:*
  `Inv1ChecksRunInTurn`, `Inv1FailedBuildEndsTheRun`.
- **INV-2** — A check that did not run never reads as passed: no command known,
  no tests found, a refusal, no answer, a time-out, an `ants-mcpd` that does not
  start. Where the project's `.ants/verify.json` was not allowed, the row says
  so whatever Ants ran in its place, and the run ends. A build with no answer
  ends the run too. *Test:* `Inv2NotRunIsNotPassed`, `Inv2RealChecksAreRead`.
- **INV-3** — What failed is shown: the failing tests' names, the end of the
  output, the files with another version number. *Test:* `Inv3ShowsWhatFailed`.
- **INV-4** — Stop ends the check running now with every process it started,
  and says Stopped. Closing the window does the same without waiting, but an
  item or line being saved is still saved. *Test:* `Inv4StopEndsTheCheck`,
  `Inv4ClosingEndsTheCheck`, `Inv4ClosingKeepsASave`.
- **INV-5** — A real `ants-mcpd --call` ended by SIGTERM ends the check it is
  running too. *Test:* `Inv5RealCheckIsEndedWhole`.
- **INV-6** — Add Item puts the item in the chosen section and on the open
  list, and its number on the clipboard. Both lists are read to their last page;
  only a whole row of one counts, never half-typed text. Mark Done marks that
  item shipped. Add Line adds to the changelog. What is being saved cannot be
  changed or sent twice. A refusal is shown and what was typed is kept.
  *Test:* `Inv6RealRecordSteps`, `Inv6RefusalKeepsTheText`,
  `Inv6ListsAreReadWhole`.
- **INV-7** — Tools has Workflow…, and the window's Audit and Review buttons
  open those windows for the same project, whichever tab has the focus since.
  *Test:* `Inv7MenuAndButtons`.
- **INV-8** — Change It Everywhere runs `version_bump`
  (`tests/features/mcp_version_bump/spec.md`) and shows what changed and the
  recipe's own list of what is left, or why nothing changed. *Test:*
  `Inv8RealVersionChange`.
- **INV-9** — A project whose `.ants/project.json` names both `release`
  commands gets a Release part; any other gets none. It shows both commands.
  Rehearse runs the first in the project's folder and shows what it prints.
  Stop, closing the window, or its own end stops everything it started, but for
  a helper that opened a session of its own.
  Release works once per passed rehearsal. It asks first, with Cancel as the
  default, and shows the command and the addresses git knows for the project,
  without any password in them. After the yes, the project must still be at the
  commit and branch, with the same changed and untracked files, that was
  rehearsed, in submodules too; the version must be the same as well. Then the second command runs under `/bin/sh`
  in a new tab. A rehearsal that changes those files does not count, and where
  git cannot tell, nothing is released. *Test:* `Inv9NoCommandsNoRelease`,
  `Inv9RehearsedThenAsked`, `Inv9OnlyWhatWasRehearsed`,
  `Inv9NoStateNoRelease`, `Inv9StopAndCloseEndIt`,
  `Inv9HelpersEndWithTheRehearsal`.
- **INV-10** — Look for Leftovers lists each open roadmap item that a commit
  since the last release names, and each comment that names something the
  project no longer has. It changes nothing. A step it could not do, or not
  to the end, is named, and then it never says that nothing is left over. *Test:*
  `Inv10RealLeftovers`, `Inv10SaysWhatItCouldNotDo`.
- **INV-11** — Copy a Test Starter puts one test for each rule of the named spec
  on the clipboard, in C++ or Python, with the rule above it as a comment.
  Every test is skipped until it is written. A withdrawn rule gets none, and a
  rule number outside the spec's list is mentioned. A spec that cannot be read or
  has no rules says so and leaves the clipboard alone. *Test:*
  `Inv11RealTestStarter`, `Inv11NamesAreUsable`.
