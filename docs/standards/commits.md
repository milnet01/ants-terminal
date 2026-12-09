<!-- ants-commit-standards: 3 -->
# Commit Standards — Ants Terminal deltas

> **The standard itself is `~/.claude/standards/commits.md`; read
> `~/.claude/standards/releases.md` for cutting a version.** This half of the
> file carries only what is specific to *this* project.
>
> **The owner is mirrored verbatim below the divider**, between the
> `MIRROR BEGIN` / `MIRROR END` markers, because this repo is public and an
> outside reader cannot open a path inside a private home directory. **Do not
> edit that half.** A correction goes upstream, then
> `tools/check-standard-mirrors.sh --write` re-copies it down;
> `tools/hooks/pre-commit` refuses a commit whose mirror has drifted from its
> owner (ANTS-4133). `releases.md` is mirrored here too, under the rule
> [`README.md`](README.md) states (ANTS-4761).

**Why this file is a delta (2026-08-12).** It was a verbatim `/start-app`
copy, last touched 2026-04-30, and it had drifted into instructing
**`git push --tags`** — which global `commits.md` § 4.3 forbids as a bulk tag
push, and which global `CLAUDE.md` § 6 rules out by name because it publishes
every local tag, including ones never meant to leave the machine. It also
shipped a copy-paste `Co-Authored-By:` block naming a superseded model, which
is exactly the failure global § 1.5 warns about.

## Where the rules actually live

| You want | Read |
|---|---|
| The `<ID>: <description>` mandate and its exceptions | global `commits.md` § 1.1–1.2 |
| Subject constraints, body format, trailers | global `commits.md` § 1.3–1.5 |
| Commit hygiene — one concern, don't amend, don't skip hooks, stage by name | global `commits.md` § 2 |
| Branching and force-push policy | global `commits.md` § 3 |
| Push cadence (public vs private) | global `CLAUDE.md` § 6 |
| **Run the pipeline locally before any push** | global `commits.md` § 4.2 |
| Tags — annotated only, pushed explicitly, never force-pushed (stop and ask on a collision) | global `commits.md` § 4.3 |
| The tag-batch command: `--follow-tags`, never `--tags` | global `CLAUDE.md` § 6 |
| Confirm before destructive operations | global `commits.md` § 4.4 |
| Cutting a release | global `releases.md` |
| Anti-patterns | global `commits.md` § 5 |

**Two the drifted copy got wrong, restated so nobody re-derives them from a
stale memory:** push a tag batch with `git push --follow-tags origin main`,
**never** `git push --tags`; and name the model that actually did the work in
`Co-Authored-By:`, at the version currently running — never copied from an
older commit.

## Project-local rules

### This repo is PUBLIC — push freely

`gh repo view --json visibility` reports `PUBLIC`, so CI minutes are free and
global § 4.1's batch-and-ask cadence does not apply. Commit and push each
logical commit. That does **not** exempt you from global § 4.2 — see the
pre-push gate below, which is this project's answer to it.

### The local pipeline gate

Global § 4.2 requires running the pipeline locally before a push and requires
the local run to *execute* the workflow rather than mirror it. This project's
answer:

- **`tools/ci-parity.sh --full`** runs every `ci.yml` job, and executes
  `ci.yml` itself rather than a copy (ANTS-5322). `build-test`, `build-asan`
  and `cppcheck` run their own `run:` steps through `tools/ci_workflow.py`, in
  `build/` and `build-asan/`. `qt62-baseline` and build-test's toolchain run
  in podman containers against a cached image and build volume (needs podman;
  `tools/qt62-guard.sh --clean` reclaims them). A job `ci.yml` gains and the
  script does not claim fails the run; a container leg without podman SKIPs
  loudly and never reports green.
- **`tools/hooks/pre-push`** runs automatically (wired by
  `tools/setup-git-hooks.sh`). It hands off to the machine-wide hook, which
  runs the secret scan and then `tools/local-ci.sh` (ANTS-5542). That script
  runs `ci.yml` itself (ANTS-5322): its `build-test` job — build, suite,
  lints — always, its `build-asan` job when a warm ASan tree exists, then its
  `qt62-baseline` job in CI's image when the push touches compilable source or `ci.yml`.
- **A docs-only push builds and tests nothing.** The hook asks `ci.yml`'s
  `paths-ignore`, so a push touching nothing outside its list runs only
  `tools/local-ci.sh --docs`: the document checks for what the push touches.
  Global § 4.2's exemption then applies to the build and suite, and **its two
  conditions are yours to check by hand**: the last remote run was green, and no job acts on
  the changed paths. The second is not vacuous here — `ci.yml`'s
  `pull_request` trigger has no `paths-ignore`, so the same change opened as a
  PR does get the lint gate.
- Escape hatches: `SKIP_LOCAL_CI=1` and `git push --no-verify` (§ 2.3: the
  user's call). `ANTS_PREPUSH_NO_ASAN=1`, `ANTS_PREPUSH_NO_QT62=1` and
  `ANTS_PREPUSH_NO_UBUNTU24=1` each drop one leg of the gate and need the
  user too.

**Run `--full` before a release, when touching packaging- or e2e-sensitive
code, and whenever a push ADDS a source file.** That last trigger is not
decorative: a new translation unit is the change most likely to reach for a
Qt API newer than the 6.2 floor, and it cost three consecutive red CI runs on
ANTS-4108.

**One push in flight at a time.** Two concurrent pre-push hooks build
`build-asan` simultaneously and produce `mold: unknown file type`, which
looks like corruption and is not.

### Releases are `packaging/release.sh`, not `cut-release`'s release phases

Every release is a full public release, made when there is something
meaningful to ship. There are no release candidates: the tag is `vX.Y.Z`.
Orchestration is `packaging/release.sh` (`release` / `status`); the version
bump before it is `cut-release --bump-only`, which the script never does
itself. `release` tags only after every distro has built the commit in the
OBS staging project, which publishes nothing.

### Version bumps

`project(... VERSION X.Y.Z)` in `CMakeLists.txt` is the single source of
truth. Use `cut-release --bump-only` — its `.claude/bump.json` recipe covers
the packaging carriers — and `packaging/check-version-drift.sh` verifies the
lockstep. **`/bump` and `/release` were deleted 2026-08-13**; `cut-release`
replaced both, and the old names resolve to nothing.

`tools/check-shipped-coverage.sh` runs in the same step and asks two questions
the release skill's own gate cannot: which items the roadmap store says
shipped since the last public tag are cited by no CHANGELOG bullet
(ANTS-4714), and which `[Unreleased]` bullets merely repeat their roadmap
headline byte-for-byte (ANTS-4759). That gate checks only that ids the
CHANGELOG *claims* are really shipped, so work that shipped and was never
written down is invisible to it. The script exits non-zero on either finding;
`release.sh` prints and continues.

## What checks this

`tools/hooks/pre-push` (automatic on every push; a docs-only push gets the
document checks only),
`packaging/check-version-drift.sh` (via the hook's and ci-parity's build-test job, and CI), and
`ci.yml` itself. Nothing checks commit-message *format* — this project has no
`commit-msg` hook, so § 1's mandate is read, not enforced.
`tools/hooks/pre-commit` does exist, but it checks one thing only: that the
mirrored half of each standard still matches its owner.

**That mirrored half is checked** by `tools/check-standard-mirrors.sh`, which
the pre-commit hook runs; it fails the commit if the text between the MIRROR
markers no longer matches `~/.claude/standards/commits.md`. It skips on a
checkout with no global standards tree — an outside contributor's, or CI's —
since there is then nothing to compare against.

## Review loop log

| Loop | Date | Lanes | Q1/Q2/Q3/Q4 | Outcome |
|---|---|---|---|---|
| 1 | 2026-08-12 | 1 (cold, general-purpose) | Q1 3 · Q2 0 · Q3 1 · Q4 n/a | 4 verified, 4 fixed, 0 dismissed. Attributed `--follow-tags` and the every-local-tag rationale to global `commits.md` § 4.3, which carries neither (they are `CLAUDE.md` § 6) while dropping § 4.3's never-force-push rule; claimed the pre-push hook runs on **every** push when a docs-only push skips it entirely — including a push of this file; claimed all three ci-parity jobs run in `build-ci-parity*/` trees when qt62-baseline runs in a podman volume; gave no route to § 4.2's docs-only exemption conditions. |

---

<!-- MIRROR BEGIN ~/.claude/standards/commits.md -->
# Commit Standards — v1

**Rule history: `docs/history/commits.md`.**

**Purpose: so that the history explains itself — why each change was
made, and what it belongs to — to someone reading it later without
being able to ask.**

Every rule here traces to that sentence. Git history is the one record
that cannot be rewritten after the fact without cost, so what goes in it
at commit time is all there will ever be.

Governs every commit, plus release-orchestration work under `Kind:
chore` or `release`. See the [index](README.md) for the full set of
standards.

## 1. Commit message format

### 1.1 The `<ID>: <description>` mandate

Every commit subject leads with the ROADMAP item ID it implements,
followed by `:` and a present-tense description:

```
PROJ-1234: implement live-search filter
PROJ-1235: fix config-reload inotify loop
PROJ-1236: extract storeIfChanged helper
```

This connects the commit to the work item end-to-end. A reader of
`git log --oneline` can map every commit back to the ROADMAP entry
that justified it; a reader of the ROADMAP can grep `git log` for
an ID and see exactly which commits implemented it.

The ID prefix replaces the type-based prefix (`feat:`, `fix:`,
`refactor:`) of conventional-commits style — the **kind** is
declared by the ROADMAP item's `Kind:` field, not the commit
subject. This avoids the awkward `PROJ-1234: feat: …` double
prefix.

**This mandate assumes the repo has a roadmap.** Where none does, there
is no ID to lead with and §1.2's last row replaces it — and that row
owns the test for which repos those are.

**A commit closing several items names them all**, where splitting it
would break the build. Write a comma-separated list, or a range:

```
PROJ-1234, PROJ-1235: split the loader in two
PROJ-1234..1236: retire the old config path
```

**A range runs between two single-number ids.** A scheme whose ids carry a
multi-segment tail — `PASS-3-1` — uses the comma list instead, and a range
written over such ids is refused at EITHER end rather than guessed at.
Guessing is what an earlier checker did: it rebuilt the end of
`PASS-3-1..5` as a fabricated `PASS-5`, then refused a subject that merely
mentioned that unrelated item. **Every member of
a range is a member of the group**, interior ones included, which is what
§1.3's no-repeat check is applied to.

The test is whether the commits could stand alone, not whether the work
felt related — §2.1 still refuses unrelated work batched together. Where
one cross-cutting ROADMAP item already covers the change, name that item
alone; a group is for items that have no such parent.

### 1.2 Exception — commits without a ROADMAP item

A few commit types don't ship a ROADMAP-tracked work item; they
use a category prefix instead:

| Type | Format | Example |
|------|--------|---------|
| Release | `X.Y.Z: theme — short summary` | `0.7.55: VT parser correctness + audit-dialog hardening` |
| Chore (debt sweep, gitignore tweak, dep bump) | `chore: short summary` | `chore: post-0.7.55 debt sweep` |
| Doc-only (typo, README tweak not tracked on roadmap) | `docs: short summary` | `docs: fix typo in PLUGINS.md OSC 8 section` |
| Hotfix whose ROADMAP bullet cannot be written yet — the ID is allocated, the bullet back-filled | `fix: short summary` + `Refs: PROJ-NNNN` trailer | see §1.5 |
| **Repo with no roadmap at all** — neither `ROADMAP.md` nor `.roadmap-counter` | `<component>: short summary` | `foundation: adopt workflow.md and skeleton/` |

**The last row was added 2026-08-10, and a hook found the gap.** A
config or tooling repo can have neither file, and so no ID prefix, so
§1.1's mandate cannot apply to it. The four rows above then force every
commit into `chore:` or `docs:`, which discards the one thing a reader
of `git log --oneline` wants: *which part of the repo changed*. The
component name carries that. Measured on `~/.claude` itself: twelve
consecutive commits used this form before it was permitted, because it
is what the standard's own §1.1 rationale asks for once you remove the
roadmap.

**Both files decide it, and §1.1, §3.2 and the `commit-msg` hook key on
that one test.** A repo carrying a `.roadmap-counter` and no
`ROADMAP.md` has a roadmap for this purpose, and `<component>:` is
refused there.

**`<component>` is a directory or an artefact in the repo**, lowercase,
matching what the change touched — `foundation`, `standards`,
`check-doc-facts`. Not a type (`feat`, `refactor`); §1.1's reasoning
against type prefixes applies here unchanged. It is a name, not a path:
`skeleton`, never `skeleton/files`.

**The spelling is lowercase letters and digits in `-`-joined segments, and
nothing else** — no leading dot, no underscore, no trailing hyphen. A
segment may lead with a digit, so a `3d/` directory is named `3d`. **Both
parts of a ` + ` pair take that same shape**, the second having been
checked more loosely than it was written. A directory whose real name
cannot be spelled this way is transliterated: `.githooks` is named
`githooks`, `src_gen` is `src-gen`. Said because the rule above reads as
permitting any lowercase directory name, while the checker admits only
this shape, so a conformer was refused with no rule explaining it.

A change that genuinely spans two parts names both, joined by ` + ` —
`standards + skeleton: the two smallest What-checks-this tables`.
Measured on `~/.claude`: five commits needed it. More than two parts is
usually a commit holding more than one concern (§2.1).

**Where it genuinely is §2.1's cross-cutting exception, name the two
parts with the most changed lines and say so in the body.** By changed
lines, because *largest* has as many answers as it has readers and two
authors named different pairs for one diff. The ` + ` list never runs past
two — a longer one stops being readable in `git log --oneline`, which is
the whole reason the component name is there. §2.1 sends this case here
for repos with no roadmap, and without this sentence it went back and
forth between the two sections.

The release, chore, docs and fix forms stay available in such a repo,
and the two do not compete: **a change one of those rows names keeps its
category prefix, and everything else takes the part's name.** So a
gitignore tweak or a dependency bump is still `chore:` and a typo fix is
still `docs:`, as their rows show.

**The docs row is scoped to its own parenthetical — a typo, a README
tweak — and not to documentation in general.** In a repo with no roadmap
nothing is tracked on one, so read the wider way that row swallows every
change in a documentation repository and leaves `<component>:`
unreachable in the repository it was added for. A substantive
documentation change takes the part's name.

**`fix:` comes without its trailer there.** Its row pairs the form with
a `Refs: PROJ-NNNN` naming an allocated ID, and a repo with no roadmap
has none — §5 makes inventing one an anti-pattern. So the form stays and
the trailer does not apply, and a hotfix keeps `fix:` like any other row
the rule above names.

In a repo that has a roadmap: if the work was substantive enough to
be tracked on it (any feature, any non-trivial fix, any refactor), it
gets a ROADMAP item with an ID *first*, then the commit references
that ID. Don't ship code that should have been planned.

git's own generated subjects — `Merge …`, `Revert "…"`, `fixup!`,
`squash!` and `amend!` — are kept verbatim. **That means no prefix and no §1.3 limit:
neither the 72 characters nor the trailing period applies**, and §5's
anti-pattern list reads under this exemption. Shortening a reverted
subject to fit would break the link to what it reverts, which is the
whole value of keeping it. The `commit-msg` hook exits before every
§1.3 check for these forms.

### 1.3 Subject line constraints

- Single line, present tense, ≤ 72 chars.
- No trailing period.
- Capitalisation matches the prefix's own case — `PROJ-1234:`,
  `standards:`; the description starts lowercase unless it begins
  with a proper noun.
- Don't repeat the ID in the description ("PROJ-1234: PROJ-1234
  implement live search").

### 1.4 Body

Optional, but encouraged when the change isn't self-explanatory.
Format:

```
PROJ-1234: implement live-search filter

Optional one-paragraph description of the why.

- Bulleted list of specific changes.
- Bulleted list of files / subsystems touched.
- Note any follow-up needed.

Refs: PROJ-1235  (for related but separate work)
Co-Authored-By: <name> <email>
```

Wrap at 72 columns, except a token that cannot be broken — a URL, a
pasted log line. Use the body to explain WHY; the diff shows WHAT.

**A release commit body and a release tag body are exempt.** Both are
the changelog section for that version, copied verbatim.
[releases.md](releases.md) §§2–3 says that of the commit body. **The tag
half is this section's own rule, by decision** (ROADMAP CFG-0098 item 9),
so do not read the citation as covering it. §2 there now enumerates the
tag body too, added 2026-08-18 (ROADMAP CFG-0143) so this citation has a
source rather than resting on the sentence above; the wrap exemption
itself stays here, which is what CFG-0098 item 9 decided.

Changelog bullets routinely run past 72, and re-wrapping makes the tag
stop matching the published notes — the one disagreement that standard
exists to prevent. A manual re-wrap is also a step someone skips, so two
people cutting the same release produce two different tags.

### 1.5 Trailers

| Trailer | When |
|---------|------|
| `Co-Authored-By:` | Anyone who contributed materially (humans, AI agents) |
| `Reviewed-by:` | After a `review-code` pass |
| `Fixes:` | When the commit closes a tracker issue (Fixes: #42) |
| `Refs:` | Cross-references — a related ROADMAP item (`Refs: PROJ-1235`), or the back-filled ID of a hotfix (§1.2). The ID is allocated when the commit is made; only the ROADMAP bullet is written later, and **before the change is pushed** — after that the history cites a bullet no reader can open. Nothing checks it |
| `Signed-off-by:` | DCO-required projects |

For AI-assisted commits, credit the agent in `Co-Authored-By:` as you
would a person — **naming the model that actually did the work**, at
whatever version it currently is. The point is that a future reader can
tell which changes were machine-written and by what; a model name copied
from an older commit defeats that, and models are superseded often
enough that copying is the likely failure.

## 2. Commit hygiene

### 2.1 One concern per commit

One concern, not a count. If a commit holds two changes that could
each have landed alone, split it. The numbers that stood here before
— three subsystems, and §5's five changes — read as thresholds and
left a two-subsystem commit undecided. The git log is read by the
next contributor; make their life easier.

Exception: cross-cutting refactors (rename, signature change)
that genuinely span the codebase. Note the cross-cutting nature
in the body. The commit ID is the cross-cutting ROADMAP item, where the
repo has one (§1.2).

That exception resolves the ID by naming one cross-cutting item, so it
needs such an item to exist. Where the change closes several items that
have no shared parent and cannot be separated, §1.1's grouped subject is
the form instead.

### 2.2 Always create new commits, don't amend

When a pre-commit hook fails, the commit DID NOT happen — so
`--amend` would modify the *previous* commit, not the failed one.
Fix the issue, re-stage, create a new commit — a script's own commit
included. **Before that commit, run
`git diff --cached --name-only`**: the index is what the refused commit
left, and may hold files that do not belong. Unstage them.

Only amend when fixing your *own* unpublished commit before push,
and only if you're certain.

### 2.3 Don't skip hooks

`--no-verify`, `--no-gpg-sign`, etc. bypass project safety nets.
Use only when the user explicitly authorises it for a specific
commit. If a hook fails, investigate and fix the underlying issue
(per [coding § 1.2](coding.md) — no workarounds).

A hook whose own failure message prescribes a bypass for a named
case authorises that case. Every other bypass still needs the user.

**A named case names the CIRCUMSTANCE, not the command.** *"No network —
skip with X"* authorises that push; a blanket *"fix it, or bypass with
X"* printed on every failure authorises nothing, because it names no case
to be in. Without this, a gate that prints its own escape hatch
self-authorises every bypass of itself, which empties this section for
exactly the gates that have one.

The two are told apart by what the message reports. A check that could
not RUN — no network, a tool absent — may name its own escape, and that
is the authorising case. So **a bypass of a check that RAN and reported
a breach always needs the user** — that breach is the thing the check
exists to report.

**Every bypass says why in the commit body, whichever it was.**
[coding § 1.2](coding.md) requires the reason on every workaround and
names `--no-verify` in its list, so a user-authorised skip owes one too.
The body note is the only trace either leaves.

**Scope: a bypass at COMMIT time. A push-time bypass has no commit body
to be written in**, because every commit already exists by then. §2.2
permits amending your own unpublished commit, which these are — but an
amend at push time rewrites the sha the gate just tested, so the note
goes in the next commit's body instead. Skipping the local-run gate
([local-gate.md](local-gate.md)) —
`git push --no-verify`, or a `SKIP_LOCAL_CI=1` form a hook offers in its
own documentation — **still needs the user under the rule above**, since
a hook's *header* is not a failure message naming a case. The record is
additional, not instead: it goes **in the body of the next commit**,
naming what was skipped and why. Where there is no next commit it is recorded nowhere, and
the *What checks this* table's §2.3 row says so.

### 2.4 Commit only files you mean to

`git add -A` and `git add .` are convenient and dangerous — they
pick up `.env`, `credentials.json`, `node_modules/`,
secret-bearing dotfiles. Add files by name, or use `git add -p`
for staged review.

### 2.5 Don't commit half-finished work

If the commit doesn't build or test green, it doesn't go in. Use
`git stash` for in-progress state. The TDD cycle (per
[testing § 1](testing.md)) means each commit ends with green
tests as a matter of course.

### 2.6 Don't commit generated files

Build artifacts (`build/`, `dist/`, `*.o`, `node_modules/`,
`__pycache__/`) belong in `.gitignore`. Generated docs (`/_build/`,
`docs/_static/`) too. Check `git status` before staging.

## 3. Branching

### 3.1 Trunk-based default

`main` is the integration branch. Short-lived feature branches
fork from `main`, get rebased + merged in days, not weeks.

**Whether they ship via PR is the project's to say, not this
section's.** The default is a direct push to `main`; a project opts into
PR-based feature work, and on this machine the user's global `CLAUDE.md`
§7 owns that opt-in and its signals. Same hand-back §4.1 makes for push
cadence.

### 3.2 Branch names

`<author>/<id>-<topic>` for personal branches: `alice/PROJ-1234-live-search`.
`feature/<id>-<topic>` for shared work. The ID lets a reviewer
find the ROADMAP context at a glance. Where the repo has no roadmap
(§1.2), the component name takes the `<id>` slot.

**A two-part component collapses its ` + ` join to `-` here** —
`standards + skeleton` becomes `alice/standards-skeleton-two-tables`. A
git refname cannot contain a space, so the §1.2 spelling is not a legal
branch name and every author would invent a different collapse.

### 3.3 Don't force-push to shared branches

`git push --force` overwrites remote history. On personal
branches, fine. On `main` / `master` / shared branches, never —
use `git revert` + new commit instead.

### 3.4 PR-based feature work, where a project opts in

Trunk-based (§ 3.1) is the default. A project may opt its feature work into pull requests; how it opts in is machine policy, and the user's global `CLAUDE.md` rule 7 names the signals. When opted in:

- Branch per § 3.2.
- Commit feature work on the branch, every commit `<ID>: <description>` (§ 1.1).
- Push, then `gh pr create --title "<ID>: <theme>" --body "<changelog body>"`.
- Wait for CI green (`gh pr checks --watch`).
- Merge with `gh pr merge --squash`, or `--rebase` if the history is linear.

The PR step is for `Kind: implement` items, where review before merge is worth most. Bug fixes, doc-only, debt-sweep and release commits land directly on the trunk.

## 4. Push policy

### 4.1 Pushing can cost something; committing never does

**A local commit is always free. A push may not be** — it can start CI
that draws on a metered budget. That cost, and nothing about the change
itself, sets the cadence.

**Where a push costs something — a private repository whose pushes burn
CI minutes — stack commits and push the batch.** Every push spends
somebody's quota, so the person paying decides when it is spent, not the
session. Track what is queued and offer the batch; do not push
unprompted.

**When the batch goes, it goes in one push** — `git push --follow-tags origin <branch>`, one CI run for the lot — and chore, debt-sweep and docs commits ride in it rather than starting runs of their own. `--follow-tags` sends only the annotated tags reachable from what is being pushed; `--tags` would publish every local tag (§ 4.3).

**Where a push costs nothing — a public repository with free runners, or
any repository with no CI at all — either cadence is fine.** Push per
commit or build up and push together, whichever suits the work. There is
nothing to conserve, so there is no rule to follow.

**A fork's inherited workflows are not the project's own pipeline, and
free minutes are not free attention.** A fork answers *does it have
`.github/workflows`* with yes while owning none of what is in there, so
the cost test above reads the wrong repository's pipeline. Every push
then starts builds for platforms the fork does not work on; they fail or
are cancelled, and the failure mail is the real cost. **Disable Actions
on the fork** — settings, not a file, so a re-sync cannot revert it.
Restrict by branch only for a workflow file the fork itself owns:
narrowing an inherited one means editing upstream's file, which the next
re-sync conflicts with or reverts.

Two consequences worth stating, because both have been got wrong:

- **Commit locally regardless.** The cost is in pushing. Withholding
  commits to avoid a push loses the history for no saving at all.
- **Establish which case a repository is in once**, at the start of a
  session, and remember it. Guessing per push means guessing wrong
  eventually, and the expensive direction is the silent one.

**A release push is exempt from the batch, on every repository.** Once
a version is bumped, committed and tagged, the release is half-cut
until it is pushed and its checks have run — and a half-cut release is
worse than the minutes it saves: the tag exists on one machine, nothing
is published, and the next session cannot tell a queued release from a
failed one. So [releases.md](releases.md) §6 step 8 pushes without
asking, and this section's batch rule does not apply to it. Everything
else on a metered repository still queues.

Urgency overrides cadence — a security fix, or a push the user asks for,
goes now regardless. The specific per-repository answers for this
machine are in the user's global `CLAUDE.md`; this section owns the
reasoning, that one owns the current answer — and where it sets a
stricter cadence than cost alone would, it wins.

### 4.2 Run the pipeline locally before pushing

**A push on a repository that has a CI pipeline is gated by a local run
of that pipeline, and [local-gate.md](local-gate.md) owns every rule
about it.** This section owns only the fact that the gate exists and
sits on the push. That standard holds the rest and this one does not
restate any of it: that a hook performs the run rather than a person,
executing the pipeline's own definition rather than a copy, which tree
the run answers for, jobs that cannot run locally, documentation mode,
and the one skip that needs no run at all.

`workflow.md` § 6 says where in a project's life this lands and defers
to the same place for the rules.

### 4.3 Tags

Annotated, never lightweight — a lightweight tag carries no message and
no tagger. Push them explicitly rather than relying on a bulk push, and
**never force-push one**: a tag someone has already fetched will not
update for them, so the name comes to mean two different commits. On a
collision, stop and ask.

**`git push --follow-tags` is the explicit form; `git push --tags` is
the bulk push this rules out.** `--follow-tags` sends only the annotated
tags reachable from the commits being pushed, so the branch you named
decides what leaves the machine. `--tags` sends every local tag,
including ones never meant to leave it. Pushing the tag by name in a
second command is explicit too. Where the project's workflows trigger on
tags it buys a second CI run for nothing, and for a release tag
[releases.md](releases.md) §4 rules out **the separate tag push** by
name: that section prescribes `--follow-tags` and requires the tag to go
"with the commit it names, not separately and not later".

Release tagging is [releases.md](releases.md) §4, which states the
release tag's own push rule rather than deferring it back here.

### 4.4 Confirm before destructive operations

`reset --hard`, `branch -D`, `clean -f`, `push --force` — pause and
confirm with the user, unless the user has explicitly authorised the
specific operation in advance. §3.3 owns the branch force-push cases and
overrides this list for them: on a shared branch it is refused rather
than confirmed, on a personal branch it needs neither. §4.3 owns the tag
case: a force-push is refused there, in advance or at the time. On a
collision §4.3 sends you to the user to pick a different tag or to
abandon the release — forcing it is not on the menu.

A user approving an action once does NOT approve it in all
contexts.

## 5. Anti-patterns

- ❌ Subject without a ROADMAP ID for substantive work, where the
  repo has a roadmap (§1.2).
- ❌ Subject over 72 characters.
- ❌ "Update files" / "Various changes" / "WIP" as the only
  description.
- ❌ Bundle unrelated changes into one commit because "they
  were all in the working tree" (§2.1).
- ❌ `git commit --amend` after a failed pre-commit hook.
- ❌ `git add -A` / `git add .` instead of naming the paths you
  changed.
- ❌ Force-pushing to a shared branch.
- ❌ Skipping hooks (`--no-verify`) without explicit authorisation.
- ❌ Committing build artifacts / `.env` / credentials.
- ❌ ROADMAP IDs that don't actually exist (typos in the prefix
  or an ID that was never assigned).

Cutting a version — bumping, changelog, tagging, publishing — is
[releases.md](releases.md).

## What checks this

Written 2026-08-10. The first version of this table read *almost
nothing in this standard is checked*, and named the absent `commit-msg`
hook as the largest and cheapest gap. **The hook was written the same
day and the top rows now name it** — which is the table working as
intended: an honest `nothing` is a to-do list, and this is the first row
in the set to have been closed by one.

What remains uncovered is what a hook cannot see. Every rule about the
*diff* rather than the *message* — one concern per commit, no
half-finished work, only the files you meant — is still a judgement, and
the rows below say so.

| Rule | What catches a breach |
|------|----------------------|
| §1.1–1.3 subject shape — the prefix forms, ≤72 characters, no trailing period, no ID repeated in the description | The `commit-msg` hook (`.githooks/commit-msg`, enabled via `core.hooksPath`; `skeleton/files/` ships an identical copy). **`~/.claude/githooks/` holds a `pre-push` and no `commit-msg`**, so the 13 repositories pointed at it by the global `core.hooksPath` get the §4.2 gate and **no subject-shape check at all** — deliberately, since most of them are not roadmap projects. Roadmap-aware: it accepts an ID, `X.Y.Z:` or a category prefix in any repo, and *additionally* accepts `<component>: ` where no `ROADMAP.md` and no `.roadmap-counter` exists. §1.1's grouped form is accepted, and the no-ID-repeated check runs against every member of a group — each id of a comma list, and **every member of a range including its interior ones**, enumerated from the ends. Past a range spanning hundreds the hook falls back to the two endpoints, a guard against a typo rather than a rule. It also enforces §1.2's two-part cap on the ` + ` list. **What it cannot see is whether a group was earned** — that the commit could not have been split — so that half of §1.1 is **nothing** |
| §1.3 single line | `.githooks/commit-msg`, which measures the whole first paragraph as git does, so a second line under the subject counts toward the limit (`tests/features/commit-msg-first-paragraph`). A first paragraph that is short but two lines still passes |
| §1.3 present tense, and the description's capitalisation | **nothing** — both are judgements about wording rather than shape, and a hook cannot make them |
| §9.0 of `documentation.md` — the mechanical checks ran while writing | Partial: the `pre-commit` hook (`.githooks/pre-commit`, enabled via `core.hooksPath`). **Passing it is not §9.0 satisfied** — that section says so, and names quoted fragments and census counts as not checked at all. `check-doc-facts` runs the rest. **What it blocks on is [documentation.md](documentation.md) §9.0's to state, not this table's** — that section owns the class list, and says which classes the weaker copy in `skeleton/files/` does not carry. A restatement lived here until 2026-08-14 and had already drifted from it (ROADMAP CFG-0098) |
| §1.2 `<component>` names a directory or artefact that exists | **nothing** — the hook matches the component's shape, never that it is real |
| §1.1 and §5 — the ID names a ROADMAP item that exists | **nothing** — the hook matches the ID's shape, never that it was assigned |
| §1.4 body wrapped at 72 columns | **nothing** — the hook checks the subject only. Wrapping is decidable and was left out deliberately: a pasted log line or a URL legitimately exceeds it, and a hook that cries wolf gets bypassed with `--no-verify`, which §2.3 has no check for either |
| §1.5 trailers, and naming the model that did the work | **nothing** — and the failure is silent: a trailer copied from an older commit names a superseded model and reads as correct |
| §2.1 one concern per commit | **nothing** — a judgement about the diff's contents, not its shape |
| §2.2 don't amend | **nothing** for the case §2.2 leads with — an amend after a failed hook is local and leaves no trace. On a published commit it depends on the branch: on a shared one `git push` rejects the non-fast-forward and §3.3 refuses the force-push, but on a **personal** branch §3.3 permits it and §4.4 asks for no confirmation, so there it is **nothing** as well — and that is where most amending happens |
| §2.3 don't skip hooks | **nothing** — not a person either, since nobody is named to read the note. `--no-verify` leaves no trace in the commit itself, so §2.3's required body note is the only one there is, and nothing checks that it was written. A **push**-time bypass (`--no-verify`, or a hook's own `SKIP_LOCAL_CI=1` form) is worse: it belongs in the next commit's body, and where there is no next commit it is recorded **nowhere at all** |
| §2.4 commit only files you mean to | Partial: a well-maintained `.gitignore` catches the common cases. An allowlist-style ignore file catches more and creates the opposite failure — a file silently never committed (`docs/draft-area-record.md` records seven lost that way) |
| §2.5 don't commit half-finished work | **`Partial:`** CI, where the project has it, and [local-gate.md](local-gate.md)'s local run earlier and cheaper — **but both answer for the TIP of what is pushed, not for each commit**. `githooks/pre-push` builds one worktree per pushed ref, and a `push`-triggered workflow runs at the ref's head, so in a batch every commit below the tip is checked by **nothing** — and §4.1 asks a metered repository to batch. Per-commit is the project's to add (`git rebase --exec`) |
| §2.6 don't commit generated files | The same `.gitignore`, when it has patterns for that project's build outputs. **Nothing** catches a generated file the ignore file does not name |
| §3.1–3.2 trunk-based default, branch naming | **nothing** — branch names are never validated, and nothing reads the branching shape |
| §3.3 don't force-push a shared branch | Branch protection, **where the plan allows it**. Checked 2026-08-10: unavailable on a private repo without GitHub Pro, so on this machine's private repos it is **nothing** |
| §4.1 push cadence on a metered repo | **nothing** — nothing counts queued commits or asks before spending quota |
| §4.2 the pipeline runs locally before a push | A `pre-push` hook, where one is installed **and reached**. [local-gate.md](local-gate.md) § What checks this owns the row and its three failure modes — the rules it enforces live there |
| §4.3 annotated tags, never lightweight | the repository — `git for-each-ref --format='%(objecttype)' refs/tags/<name>` prints `tag` for an annotated one and `commit` for a lightweight one. Verified 2026-09-25. [releases.md](releases.md) § What checks this carries the same answer; a cell here reading **nothing** disagreed with it until then |
| §4.4 confirm before a destructive operation | **nothing** — by construction: the confirmation is the check, and nothing checks the confirmation happened |

## Cold-eyes loop log

Rows live in `docs/reviews/commits-loop-log.md`.
`documentation.md` § 9.1 owns the form.
<!-- MIRROR END -->
