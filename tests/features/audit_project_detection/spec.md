# Feature: the Project Audit window detects the languages and offers the checks that fit (ANTS-8020, ANTS-7974)

## Contract

`AuditProject::detect` reads the project's file list from git, or by walking
the folder outside a repository, and leaves out links and every path
`AuditEngine::skippedPathEre` matches. The language, manifest and
check-to-language tables are Hearth's
`docs/audit-checks-by-language.md`, which both programs share. The menu runs
detection on a worker thread before it opens the window.

- **INV-1.** A project is Python when it holds a `.py` or `.pyi` file at any
  depth. A `pyproject.toml` alone is not enough.
- **INV-2.** It is Shell when it holds a `.sh` or `.bash` file, or a file
  with no extension whose first line runs `sh` or `bash`.
- **INV-3.** A file in a third-party or build folder, a generated file, or one
  behind a symlink counts for nothing.
- **INV-4.** The "Detected:" line gives each language's share of the bytes. A
  TypeScript project is offered ESLint and the npm checks and no C/C++ check.
  The window says in one line per group which checks it leaves out and why.
- **INV-5.** A C++ project is offered the C/C++ checks, and no JavaScript or
  Python one. `.h` files count as C++ when the project has a C++ file, else
  as C.
- **INV-6.** A linter needs files in its language; a dependency check needs
  its manifest. `package.json` alone offers `npm_audit` and not `eslint`.
- **INV-7.** A tool's time limit is the larger of its own and half a second
  per file it reads, the second capped at 15 minutes.
- **INV-8.** (ANTS-8041) Each ESLint finding names its file, relative to the
  project, and its line. A line a config prints before the report is skipped.
- **INV-9.** (ANTS-7977) The project's `audit_skip` paths, from
  `.ants/project.json`, are left out like the shared list's: of detection, of
  the checks that list files, and of every check's findings. Its `languages`
  add to or drop from what was detected. The "Detected:" line says when either
  applies, since a cloned project brings its own file.
- **INV-10.** (ANTS-8101) A finding of a rule in the project's
  `audit_quiet_rules` is not shown and counts as suppressed; the exported
  SARIF keeps it with the reason. The same rule of another checker, and a
  message that only mentions the rule, are shown. The "Detected:" line says
  when some rules are quiet.

A tool that fits and is not installed stays listed, off, and says so.

## Test

`test_audit_project_detection.cpp` opens the window on scratch projects and
reads its "Detected:" line, its checks and its "Not offered" lines.
- **INV-11.** Workflow and Python checks default on when installed. Deptry, typos and pip-audit default off and pip-audit names its online access.
- **INV-12.** Malformed reports warn. The window compares only checks that ran in the saved baseline and ignores line moves for Vulture. A baseline without a list of checks predates the six external checkers.
