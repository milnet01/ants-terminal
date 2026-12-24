# ants-workflow

An opt-in development workflow for Claude Code: write code, tests and
documents with a check at each step. It is off until you switch it on.

**It costs tokens.** Each skill below is read in full when it runs, and its
steps call tools and read more files. Expect a task to cost noticeably more
than it would without the pack. The figures are rough tokens to load each
skill's main file, before any work.

| Skill | Tokens to load |
|---|---|
| `ants-workflow:check-code` | ~15,129 |
| `ants-workflow:locate-defect` | ~2,118 |
| `ants-workflow:start-project` | ~6,418 |
| `ants-workflow:write-code` | ~10,359 |
| `ants-workflow:write-doc` | ~2,548 |
| `ants-workflow:write-test` | ~7,939 |

**No warranty.** The pack is shared as is. It is one person's working
method, built for their own projects; check what it does before relying on
it.

## Switch it on and off

```bash
claude plugin marketplace add <folder or repo of this pack>
claude plugin install ants-workflow@ants-workflow --scope user
# off:
claude plugin uninstall ants-workflow@ants-workflow --scope user
claude plugin marketplace remove ants-workflow
```

## What is not included

- **The author's global rules.** Some files cite `CLAUDE.md` rule numbers.
  Those rules are not in the pack; treat each citation as background.
- **The push gate.** The skeleton's `pre-push` hook looks for a machine-wide
  gate. Without one it prints `NOTHING WAS CHECKED` and lets the push go.
- **Machine helpers** named in a few steps: `cc-job`, `quiet-machine`,
  and the Ants Terminal peer sessions. Skip a step that needs one, and say so.
- **`<author-machine>/`** names a file on the author's machine that the pack
  leaves out. Read the step around it as background.
- **The author's run records**, cited as evidence in some files. "A project"
  or `<project>` stands for one of the author's own projects.
- **`<scratch>/`** in a command means a working folder of your choice,
  outside the project.

## Starting a project from the skeleton

Copy `skeleton/files/` into the new project, then replace `{{PROJECT_NAME}}`,
`{{ID_PREFIX}}`, `{{YEAR}}` and `{{COPYRIGHT_HOLDER}}` (in `LICENSE`).
`skeleton/README.md` lists the first three; the fourth is this pack's.
