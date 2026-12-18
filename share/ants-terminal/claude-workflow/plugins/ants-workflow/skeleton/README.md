# The project skeleton

> **Purpose — the skeleton exists so a project's first session knows what
> state it is in and where everything goes, without having to decide
> either.**

Copy `files/` into a new project's root, then substitute the
placeholders. That is the whole procedure; nothing here generates,
branches, or asks questions.

```bash
cd <project-dir>
git init -b main                            # the next step needs a repository
cp -rn <pack>/skeleton/files/. .
grep -rl '{{' . | xargs sed -i \
  -e 's|{{PROJECT_NAME}}|<name>|g' \
  -e 's|{{ID_PREFIX}}|<PREFIX>|g' \
  -e "s|{{YEAR}}|$(date +%Y)|g"
```

**`git init` first, and the substitution command is given because it was
missing.** Both were found by executing these steps on a clean directory,
2026-09-26: `git config core.hooksPath` without a repository fails with *fatal:
not in a git directory*, and *substitute the placeholders* named no command at
all. The table below is the authority on which placeholders exist.

**`-b main` is not optional. `files/.github/workflows/ci.yml` triggers on
pushes to `main` only**, so on a machine with `init.defaultBranch` unset a plain
`git init` yields `master` and that project's CI never fires — no error, just
silence. Measured 2026-09-26 by running these steps.

**A name containing `/` or `&` needs care.** The delimiter here is `|` rather
than `/` so a path-like name does not end the expression, but `&` in a
replacement still inserts the matched text — escape it as `\&`, or substitute by
hand. `start-project` is the route that handles this for you.

**One step the copy does not do for you:**

```bash
./scripts/setup-hooks.sh
```

It sets `core.hooksPath` and the `ants.gate.*` keys `command`, `docsMode`
and `docsGlob`. Git keeps them
in `.git/config`, so every clone runs it again; the project's README says so.

`files/.githooks/commit-msg` enforces the shape half of `commits.md`
§§1.1–1.3, `files/.githooks/pre-push` the local-CI gate of
`local-gate.md` — by delegating to `<author-machine>/githooks/pre-push`, because
`core.hooksPath` holds one value and setting it here would otherwise
silently switch that gate off — and `files/.githooks/pre-commit` the
decidable half of `documentation.md` §9.0 — a markdown link to a file that does not exist,
and text a change deletes that still exists elsewhere. Git does not read
hooks from a copied directory, so this is the one post-copy shell command — and
without it both files sit there looking installed.

**`.ants/project.json` is not in `files/` either.** It tells Ants Terminal
where the project keeps its source, tests, docs, roadmap and changelog. Write
it with the `project_settings` verb after the copy: `op:"init"`, then
`op:"set"` with `id_format: {prefix: "<PREFIX>"}` and `source_roots: ["src"]`.
A copied template would
name folders the project may not have, and the reader drops those silently.
`start-project` Phase 6 does this for you.

**The pre-commit hook has no advisory channel, and that is the part to
preserve.** A warning nobody acts on shares a channel with the blocks and
teaches its reader to skip both — measured on this machine, where an
advisory check fired on most commits in a day and was acted on none of
them. Anything added there blocks, or it does not go in.

Placeholders, all of them:

| Placeholder | Value | In `files/` |
|---|---|---|
| `{{PROJECT_NAME}}` | The project's display name | 8 files |
| `{{ID_PREFIX}}` | Roadmap ID prefix, e.g. `ANTS` (`roadmap-format.md` § 3.5.1) | `CLAUDE.md` |
| `{{YEAR}}` | Current year, for `LICENSE` | `LICENSE` |
| `{{PROJECT_NAME_LOWER}}` | Lowercased, for package and binary names | **none** |
| `{{ISO_DATE}}` | Today, `YYYY-MM-DD` | **none** |

**The last two are substituted and match nothing.** Checked 2026-08-15;
reported by a session that had just been scaffolded from this template.
The skeleton ships no build file needing a lowercased name, and its
`CHANGELOG.md` opens at `[Unreleased]` rather than a dated section.

**They stay in `start-project`'s `sed` on purpose** — the substitution
costs nothing and catches the case where a file starts using one again.
What was wrong was this table presenting five live slots when three are.

## What decides the contents

**Nothing here.** The layout is `documentation.md` § 3's tree, and each
file's format is owned by the standard that governs its kind. The
skeleton instantiates those; it does not restate them. If a file here
disagrees with a standard, the standard is right and this is a bug.

The one thing the skeleton itself decides is which of those files exist
from day one rather than being created when first needed.

## What a new project is not given

Recorded because their absence is deliberate, and an absent file
otherwise reads as an oversight to the next person.

| Not included | Why |
|---|---|
| A copy of the workflow | `<pack>/workflow.md` is one global file, read in place. A per-project copy is the thing it forbids — it makes "the answer is the same for every project" false the first time one drifts. |
| A copy of any standard | Same reason. `docs/standards/` holds this project's *overrides* and its own standards, nothing else. |
| `.roadmap-counter` | `roadmap-format.md` § 3.5.1 makes it a gitignored per-machine cache, not source. Committing one in a template contradicts the standard that describes it. |
| A journal directory | A decision belongs in the spec, the ADR, or the roadmap bullet. One that lives only in a journal is lost. |
| `ideas.md` | A new idea is a queue item (`workflow.md` § 7). |
| `known-issues.md` | Replaced by the disposition rule (`workflow.md` § 6): a finding blocked on something unbuilt is a queued item that names its dependency. |
| A false-positive allowlist | It belongs to the reviews, and they create `.ants_review_falsepos.jsonl` when they first need it. An empty one here would be a file with nothing in it and no reader. *(The reason read "those are not written yet" until 2026-08-15, when the two reviews that create it were both live; one has since been renamed. The conclusion did not change.)* |
| A glossary | No standard requires one and no workflow state produces one. A project that needs one writes one. |

## One footgun

**`files/.gitignore` is a real gitignore while it lives here**, so it
governs the skeleton's own contents as well as a copied project's. It
hides nothing today (checked with `git status --ignored`), but a file
added to the skeleton later could land inside one of its patterns and
never be committed, with `git status` clean. Check after adding
anything, the same way this repo's own allowlist has to be checked.

## Optional, delete if they do not apply

- **`LICENSE`** — only if the project is distributed. MIT as shipped.
- **`SECURITY.md`** — only if the project has a trust boundary
  (`security.md`). A local single-user tool may have none, and an empty
  policy is worse than no file.
- **`src/` and `tests/`** — the names most projects use, but the stack
  chosen in design may want something else. Rename freely; nothing
  depends on them.

## What checks this

| Rule | What catches a breach |
|------|----------------------|
| `core.hooksPath` is set after the copy | **nothing** — the one manual step, and an unset `core.hooksPath` looks identical to a set one until a bad commit lands. Leaving it unset costs the push gate only where the MACHINE's global `core.hooksPath` is also unset — where it points at `<author-machine>/githooks`, that reaches such a project directly. Nothing checks the global key either, and `local-gate.md` § What checks this says so |
| `pre-push` finds the machine-wide hook it delegates to | The hook itself — absent, it prints `NOTHING WAS CHECKED` and exits 0. **Nothing blocks the push**, deliberately: a clone on someone else's machine must not be unpushable, and a check that did not run must not look like one that passed |
| Every placeholder in `files/` appears in the table above | **nothing** — mechanically trivial (diff `{{…}}` tokens in `files/` against the table) and not built. Named here as a gap, not as a catcher |
| A copied project substitutes every placeholder | **nothing** — no check reads a project after the copy. A leftover `{{PROJECT_NAME}}` survives until a human sees it |
| The skeleton restates no standard, and disagrees with none | **nothing** — this is a cold read against the standards, and the skeleton is the kind of document a review is least likely to be pointed at |
| `files/.gitignore` hides nothing added to the skeleton later | A manual `git status --ignored` over `skeleton/`, named in § One footgun. **Run by a person who remembers**, which is the weakest kind of check that still counts as one |
| No project gets a copy of the workflow or of a standard | `.githooks/check-copied-standards`, run against the new project. The skeleton ships neither, so a copy can only arrive later |
