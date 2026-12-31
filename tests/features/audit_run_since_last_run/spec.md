# audit_run_since_last_run — feature spec

Conformance test for `scope:"since-last-run"` (and the shared narrowing
resolver) on the `audit_run` MCP tool. Full design + invariant contract:
[`docs/specs/ANTS-1504-audit-run-since-last-run.md`](../../../docs/specs/ANTS-1504-audit-run-since-last-run.md). This file
records what the C++ test pins; INV-1..9 mirror that spec's own numbers.
INV-10..13 (ANTS-5043) are additions of this file's own, locking a
base-ref-existence gap ANTS-1504 never covered.

The resolver lives in `src/auditscope.{h,cpp}`, split pure/impure so the
parsing/filtering is testable without spawning git; only
`AuditScope::resolveChangedFiles` shells out.

## Invariants asserted here

**INV-1 (resolve + parse)** — `resolveChangedFiles("since-last-run", …)`
anchors to the prior commit and returns the files changed since it
(`git diff <anchor>..HEAD` ∪ working tree). The pure `parseChangedFiles`
unions `git diff --name-only` output with `git status --porcelain`,
deduplicates, drops deleted entries, keeps untracked (`??`), and resolves
a rename (`R old -> new`) to the new path.

**INV-3 (per-tool language filter)** — `filterForTool` keeps only files
matching a tool's language set: cppcheck/clazy/clang-tidy → C/C++,
ruff/bandit/mypy/vulture → `.py`, shellcheck → `.sh`/`.bash`, eslint → JavaScript
and TypeScript, zizmor/actionlint → GitHub Actions workflow YAML.
Semgrep, typos and tools with no specific set receive every file.

**INV-4 (repo-global skip)** — `isFileScopedTool` is false for `gitleaks`,
`trivy`, `deptry` and `pip-audit`, true for every other tool.

**INV-5 (path-safety drop)** — the runAudit wiring validates each
git-derived path through `isAuditArgSafe` before argv (source-scrape).

**INV-6 (stale-cache demotion)** — `since-last-run` demotes to a full
scan with a reason: `no_prior_run` (empty prior commit),
`no_prior_commit` (`"nogit"`), `prior_commit_unreachable`
(`git cat-file -e` fails), `not_git` (not a work tree); `files` also
demotes `no_merge_base`.

**INV-7 (empty-changeset short-circuit)** — a narrowing scope resolving to
zero files reports `noChanges` and (in runAudit) spawns nothing and skips
`recordRun` so the prior anchor survives (resolver-level + source-scrape).

**INV-8 (envelope)** — the runAudit envelope surfaces `scope_resolved`,
`changed_files_count`, `scope_anchor_commit`, and the
`scope_demoted`/`no_changes` fields (source-scrape of `mainwindow.cpp`).

**INV-9 (pure/impure split)** — only `resolveChangedFiles` references
`QProcess` in `auditscope.cpp`; `parseChangedFiles` / `filterForTool` /
`isFileScopedTool` are pure (source-scrape).

## ANTS-5043 — a failed base-ref resolution must not read as no changes

`branch-diff` hardcodes `main`; `since-tag:<tag>` diffs against the tag as
given. Neither checks the base ref resolves before diffing. The impure git
runners return an empty string both on a genuinely empty diff and on a
failed or timed-out git call, and `resolveChangedFiles` cannot currently
tell the two apart — an unresolvable base reads the same as a clean tree.
ANTS-1504 § 2.8 licenses the `noChanges` short-circuit only for a real
clean tree, never for a failed diff.

**INV-10 (branch-diff needs an actual `main`)** — `branch-diff` on a repo
whose only branch is not `main`, with a clean committed tree, does not
report `noChanges`; it carries a non-empty `demotedReason`.

**INV-11 (since-tag needs a resolvable tag)** — `since-tag:<tag>` for a tag
that does not exist in the repo does not report `noChanges`; it carries a
non-empty `demotedReason`.

**INV-12 (guard: exact-tag tree stays clean)** — `since-tag:<tag>` where
HEAD is exactly the tagged commit, on a clean tree, still reports
`noChanges` with an empty `demotedReason` — the ANTS-1504 § 2.8
short-circuit is preserved for a genuinely empty diff.

**INV-13 (guard: branch-diff with a real `main` still resolves)** —
`branch-diff` on a repo that has a `main` branch, diffed from a feature
branch carrying one real committed change since `main`, returns that file
with an empty `demotedReason`.

**INV-14 (narrow runs, ANTS-8086)** — a run narrowed by `paths`, `checks`, a
file-diff scope or a tool list short of the last full one keeps the recorded
findings it did not re-check and leaves the since-last-run anchor where it was.

**INV-15 (failed tools, ANTS-8086)** — a run in which a tool with files to check
did not finish `ok` leaves the anchor where it was.

**INV-16 (ANTS-8093)** — a tool whose every path is excluded is skipped
(`all_paths_excluded`), never run on the whole tree.

**INV-17 (ANTS-8093)** — a `paths` entry that leads out of the project, a link
included, refuses `bad_path`; an absolute one inside it is taken as
project-relative. With several tools, each gets the folders and the files in its
language, and one left with none is skipped (`no_paths_for_languages`). A single
named tool gets the paths as given.

**INV-18 (ANTS-8093)** — for a project in a subfolder of its repository, the
changed files are the project's own, named from the project's folder.

**INV-19 (ANTS-8093)** — a finding in a file that is gone, renamed or put back as
committed is not carried forward. `last_run` keeps the files that had uncommitted
changes (`uncommitted_files`), and since-last-run checks them again. Too many to
list demotes the next one: `prior_changes_unknown`.

**INV-20 (ANTS-8093)** — a run that could not be recorded gives `cache_error` and
no `cache_path`; `sarif_path` still names the report.

**INV-21 (ANTS-8093)** — scope `full` where git gives no file list says
`scope_demoted:"auto"`, reason `git_failed`.

**INV-22 (ANTS-8094)** — a file whose name git quotes (a space, an accent) is
listed under the name it has on disk.

**INV-23 (ANTS-5228)** — a prior set over the findings cap still gives a `delta`.
One written before `cut_files` existed gives `findings_truncated` instead
(docs/specs/ANTS-1870-audit-run-precise-since-last.md § 2.7).

## Out of scope

- The precise `delta:{added,removed,carried_forward}` — deferred to the v2
  per-finding SARIF parser (ANTS-1504 § 5).
- End-to-end tool execution under narrowing (the runner spawn path is
  covered by the existing `mcp_audit_run` / `audit_run_cache` tests).
