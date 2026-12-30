# ANTS-1057 — File › New Project

The contract is the ANTS-1057 roadmap item: Ants starts a project from a
template folder with no model involved. `ProjectTemplate::create`
(`src/projecttemplate.h`) does the work; `NewProjectDialog`
(`src/newprojectdialog.h`) asks for the name, folder, template, roadmap prefix
and any blank Ants cannot fill.

The steps are the `start-project` skill's mechanical ones. Its proof that each
hook rejects a bad commit stays with the skill: it tests the template, not the
copy.

**Reload.** Terminal code, so it arrives with a relaunch. The templates are
folders read each time the window opens. The work runs on a worker thread in
short-lived processes, each stopped after two minutes, so there is no running
state to stop or start.

## How it runs

A throwaway `HOME` and data folder, real git with a made-up identity, and a
stub `ants-mcpd` that logs its arguments. INV-7 uses the real `ants-mcpd` and
the starter project in `share/ants-terminal/claude-workflow/`.

## Invariants

- **INV-1** — Every template file arrives, hidden ones included, with its
  permissions. `{{NAME}}` blanks are filled in contents and in file names, in
  one pass. A link is copied as a link. A blank with no value, a `${{ … }}` of a CI file and a binary file
  are left as they are. The template's own `.git` is not copied. *Test:*
  `Inv1CopiesAndFillsBlanks`, `Inv1LinksStayLinks`.
- **INV-2** — A target that is not empty (one hidden file counts), a target
  inside the template, and a file name that a value would move outside the
  project are refused with a reason, and nothing is left behind or changed.
  *Test:* `Inv2RefusesWhatItWouldSpoil`.
- **INV-3** — The project is a git repository on `main` with one commit and a
  clean tree, and `core.hooksPath` names the template's `.githooks`. A
  `GIT_DIR` in Ants' environment changes nothing. *Test:*
  `Inv3CommitsWithHooksOn`, `Inv3IgnoresAnotherRepositoryInTheEnvironment`.
- **INV-4** — Before the commit, `ants-mcpd --call` runs `project_settings`
  `init` (unless the template ships `.ants/project.json`), `project_settings`
  `set` with the prefix, then, where the template has
  a `ROADMAP.md`, `roadmap_migrate` with the name and `roadmap_log` `render`. A
  refusal becomes a note, stops the calls after it, and the commit is still
  made. *Test:* `Inv4RegistersThenCommits`.
- **INV-5** — A set-up script that fails, or a `.githooks` folder nothing turned
  on, becomes a note. A step past its time is stopped with every process it
  started. *Test:* `Inv5SaysWhenChecksAreOff`, `Inv5StuckStepIsStoppedWhole`.
- **INV-6** — `blanksToAsk` lists only the blanks Ants cannot fill and refuses a
  folder with no files, or too many files or bytes. A prefix follows `roadmap_log`'s rule, and
  the suggested one is the capitals (two or more, at most six) or the first four
  letters. *Test:* `Inv6BlanksNamesAndPrefixes`.
- **INV-7** — The starter project Ants ships makes a project with no note: its
  hooks accept the first commit, and the roadmap is in the store. *Test:*
  `Inv7ShippedStarterProjectWorks`.
- **INV-8** — The window's Create button works only when the name, folder,
  prefix and every blank are filled in, and the status line says what is
  missing. The prefix follows the name until the user types one. "No template"
  makes an empty folder with no git. The window cannot be closed while the
  project is being made. `projectReady` is emitted once. *Test:*
  `Inv8WindowAsksForWhatIsMissing`, `Inv8EmptyFolder`.
- **INV-9** — A project made with notes keeps the window open to show them, and
  Open It then emits `projectReady`. *Test:* `Inv9NotesAreShownBeforeOpening`.
