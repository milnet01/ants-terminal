# check-code step 4: the YAML and shell style checkers

Detail of `SKILL.md` step 4, moved from there on 2026-10-15 (CFG-0773) with
only position words rewritten. Read at step 2 where the shell row or either
YAML row is selected or § Arguments names `yamllint` or `shfmt`; step 4
reads it if step 2 did not. A run with neither never reads it. How step 4's
rules bind these entries: `SKILL.md` step 4. Step, § and row names refer to
`SKILL.md`; *this file* means this file, and *this skill* means
`check-code`.

- **yamllint** — **only where the project declares a YAML style**, in a
  `.yamllint`, `.yamllint.yaml` or `.yamllint.yml` at the repository root —
  the three names yamllint itself searches for, and never step 1's
  `audit-config.json`. **A config that
  declares no rules is not a declared style**: a file that only extends a default,
  or a `.pre-commit-config.yaml` entry naming the tool and setting nothing, both
  read TRUE on the loose reading and are the `[*]` trap `style-tools.md`'s `shfmt` rule
  was tightened for. Otherwise run it with `-d relaxed` and say so, or skip it
  with a named line. Its defaults are a style, not a correctness bar: measured
  2026-09-01, an unconfigured run returned 32 findings against a style nobody
  had adopted. **Nothing in `check-code` decides between running relaxed and skipping** —
  both are disclosed, so the run is honest either way, and which is right is the
  caller's.
  **Same shape as `style-tools.md`'s `shfmt` entry and for the same reason** — a formatter or
  style checker with no config diffs the project against its own opinion.
- **shfmt** — **only where the project declares a style FOR SHELL**, in an
  `.editorconfig` section matching shell files or an `shfmt` flag set.
  Otherwise skip it with a named line. Measured 2026-08-14: with no config,
  `shfmt -d` diffs every 4-space-indented file against its own tab default, so
  a conforming project reports as entirely malformed. A formatter with no
  declared style decides no defect.

  **A blanket `[*]` section does not count. Reading it as a declaration is the
  trap.** Measured 2026-08-15: a project whose `.editorconfig` set
  `[*] indent_size = 2` — for its TypeScript — produced **397 diff lines**
  against shell files. Those shell files are 4-space by a factor of six (84
  indented lines at 4, 13 at 2). The rule as written read TRUE and shipped the
  noise it exists to prevent. **`[*]` is what a project writes when it has not
  thought about shell**; require a section whose glob actually selects `*.sh`.
