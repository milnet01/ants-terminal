# check-code step 4: the Python calibrations

Detail of `SKILL.md` step 4, moved from there on 2026-10-15 (CFG-0773) with
only position words rewritten. Read at step 2 where the Python row is
selected or § Arguments names `ruff`, `mypy`, `pyright` or `bandit`; step 4
reads it if step 2 did not. A run with neither never reads it. How step 4's
rules bind these entries: `SKILL.md` step 4. Step, § and row names refer to
`SKILL.md`; *this file* means this file, and *this skill* means
`check-code`.

- **ruff** — `ruff check --output-format=json`. **With no project config, add
  `--select E,F,B,S --ignore E501`.** `E501` is line length, a style rule.
  Measured (inherited from `/audit`, undated): an unconfigured run returned
  162 findings of which 6 were bugs.

  **"Project config" in this `ruff` entry means RUFF's own — a `[tool.ruff]` table or a
  `ruff.toml` — not step 1's `audit-config.json`.** They answer differently and
  the difference is not academic: measured 2026-09-01 on a project carrying a
  `[tool.ruff]` section that sets no `select`, the configured run returned **0**
  and a supplementary `--select E,F,B,S` run found real security sites. **A
  config that exists but selects nothing is not a selection**, so add the flags
  there too and label both runs in the report.

  **Pass `--force-exclude` whenever ruff gets an explicit file list.**
  Without it ruff checks a passed file its config excludes. A CLI `--select`
  replaces the config's `select` and `ignore`, and keeps its
  `per-file-ignores`; those are project policy, so do not add `--isolated`
  unless the caller asks to see past them. Measured on ruff 0.17.4,
  2026-12-04.
- **mypy / pyright** — **one of the pair satisfies the row.** **Configured
  means one of the tool's own config artefacts exists.** For mypy: `mypy.ini`,
  `.mypy.ini`, a `[tool.mypy]` table in `pyproject.toml`, or a `[mypy]` section
  in `setup.cfg`. For pyright: `pyrightconfig.json`, or a `[tool.pyright]` table
  in `pyproject.toml`. Where exactly one
  is configured, run that one and name the other as not run, with that as the
  reason. **Where BOTH are configured, run the one the project's own gate runs**
  — the gate being step 1's closed list of files — and name the other as not
  run for that reason; where none of those files names either, run
  either and say which and why. A slash between TOOL NAMES in a signal row means
  alternatives, not a set — **it does not fire on a path separator or between
  alternative signal files**, both of which step 2's table also carries. **On a project that has
  never type-checked — none of the artefacts this entry lists — SKIP the row and say so.** Measured 2026-09-01: an unconfigured
  `mypy` returned 188 findings of which **none** was a runtime defect. That is
  the same shape as `lang-python.md`'s `ruff` calibration and a worse ratio; an
  unconfigured type checker reports the absence of annotations, which is a
  project decision rather than a defect.
- **bandit** — `-f json -ll`. **`-ll` is a severity threshold: it drops every
  LOW finding, and nothing downstream says a threshold was applied.** That is
  this skill's own founding failure one level down — zero findings and zero
  confidence look identical — so **the tool line names the threshold**, in the
  form *"bandit: MEDIUM and above (`-ll`); LOW not reported"*. Raise it to `-l`
  where the caller asks for a security pass, and name the threshold on the tool
  line. **Nothing in this skill decides whether a run is a security pass or a
  sweep** — no argument marks one — so the threshold is the caller's choice and
  the line records it rather than justifying it. Reported 2026-09-01.

  **`B506` on `yaml.load(..., Loader=X)` where `X` subclasses `SafeLoader` or
  `CSafeLoader` is a standing false positive**: bandit names only the stock
  safe loaders. Match on the class definition in the source. Measured on
  bandit 1.9.4, 2026-12-04.

  **A `B324` and a semgrep `insecure-hash-algorithm` finding on the same file
  and line are one finding.** Report it once, naming both tools.
