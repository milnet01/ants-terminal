---
name: start-project
description: "Scaffold a new project from the skeleton: ask name, roadmap prefix and location, fill the files, install hooks, register the roadmap, first commit. No dependencies, no remote. Use for \"start a new project\", \"scaffold a project\", \"new app\". Empty target only; existing project: adopt-project."
argument-hint: "[project-name]"
allowed-tools: [Bash, Read, AskUserQuestion, mcp__ants__project_settings, mcp__ants__roadmap_migrate, mcp__ants__roadmap_log]
---

> Pack root: `${CLAUDE_PLUGIN_ROOT}`. In this pack's other files, `<pack>/` means that folder. `<scratch>/` means a working folder of your choice, outside the project.

# start-project

> **Purpose — so that a new project starts as a correct instance of the
> skeleton, with nothing in it that the skeleton refuses.**

Every rule below traces to that sentence.

**First run: `<author-machine>/docs/start-project-first-run-2026-08-14.md`** — a real
scaffold into a throwaway directory, which found two defects in the skeleton
and one in the predecessor's commit subject.

**Live run under the derivation method, with the tool envelopes:
`<author-machine>/docs/start-project-live-run-2026-08-22.md`.** Two scaffolds, run
verbatim. The first could not reach its own first commit.

**Replaces `/start-app`, retired 2026-08-14.** Its central act does not carry
across: it copied the templates of `/app-workflow`, a skill since retired
that shipped a per-project `workflow.md` — which
`skeleton/README.md` refuses by name, because a per-project copy makes *"the
answer is the same for every project"* false the first time one drifts.
**The source is `${CLAUDE_PLUGIN_ROOT}/skeleton/files/`, and nothing else.**

## What it must answer

1. **Is the target safe to write into?** Overwriting someone's project is the
   one unrecoverable thing this skill could do.
2. **Did every file of the skeleton arrive, with its modes?** Dotfiles
   included; a hook that is not executable is one git skips in silence.
3. **Does the project carry a WORKING value everywhere the skeleton asked for
   one?** Not merely a substituted one. A value that is syntactically present
   and rejected by the tool that consumes it leaves the project incorrect in
   the way this skill is least likely to notice — Phase 1b's prefix is the
   live case.
4. **Is every one of the skeleton's own gates live, and proven live rather
   than present?** *Every* one: the count is read off the tree, never recalled.
5. **Do the project's own contents clear those gates?** Phase 6's commit.

Five answers is a finished run.

**Question 3's word *working* was added 2026-08-22, and question 4's word
*every*.** Both are the second outcome of `skill-method.md` § The
method taking its second branch: rules that already traced to the Purpose
keyed to no question, so the list was short rather than the rules being wrong.
The prefix rules are the first — a 21-character prefix substitutes cleanly,
passes Phase 4's proof, and then fails every roadmap write made through
`roadmap_log`. The `pre-push` hook is the second; § What the method's own
questions found records it.

**This section replaced one headed *The four questions* that held something
else** — the method's own Q1-Q4 asked *of this skill*, which is a self-audit
rather than the list of questions the skill asks of its subject. `cut-release`
and `review-ledger` carry the real artefact under that same heading, so a
reviewer opening this file found the right title over the wrong contents. The
self-audit is kept below, under its own name.

## The method, applied to this skill

Not the list above — this is `skill-method.md` § The method applied
*to* this skill, kept as a record.

**Q2 — does each rule help?** The three interactive questions are here because
the skeleton deliberately does not ask them — *"nothing here generates,
branches, or asks questions."* Everything else is the copy, the substitution,
the hook install and the proof that each happened.

**Q3 — is each rule verifiable?** Yes, and each check names its evidence: a
`{{` grep that must return nothing, `git config --get core.hooksPath`, a hook
run against a subject it must reject, and a commit that either exists or does
not. **One is not**: whether the *name* is a good name. Recorded as
unverifiable rather than dropped — the user decides, the skill only checks the
shape.

**Q4 — what must it not fire on?** § Scope below.

## Not its job

Installing dependencies. Running any build, test or lint tool. Adding a
remote, pushing, or tagging. Opening the discovery conversation — **discovery
has no skill on purpose**, and this one stops at the first commit. Choosing
what the project *contains*: the layout is `documentation.md` § 3's tree and
each file's format is owned by the standard that governs it
(`skeleton/README.md` § What decides the contents).

**Never edit `${CLAUDE_PLUGIN_ROOT}/skeleton/`.** It is the canonical source; the copy is
what gets edited, freely, from the next session onward.

## Scope — and what it must not fire on

Things that look like defects in a freshly scaffolded project and are not.
None of them stops a run; the last one is reported.

- **A missing `LICENSE`, `SECURITY.md`, `src/` or `tests/`.**
  `skeleton/README.md` § Optional makes all four deletable, and a local
  single-user tool with no trust boundary is *better* without an empty
  security policy.
- **A missing `.roadmap-counter`.** `roadmap-format.md` § 3.5.1 makes it a
  gitignored per-machine cache, not source. Its absence is the standard being
  obeyed.
- **A placeholder listed in `skeleton/README.md`'s table that appears nowhere
  in `files/`.** That is drift in the skeleton, not a fault in the new
  project, which is correct either way. Report it once, to the user, and carry
  on — see Phase 4. **Two are like this today**, found by the first run:
  `{{ISO_DATE}}` and `{{PROJECT_NAME_LOWER}}` are in the table and in no file.
- **The literal `'{{'` inside `.githooks/pre-commit`.** It is that hook's own
  code for *skipping* placeholder links, so it is permanent, and a bare
  `grep -rn '{{'` reports it on every scaffold ever made. Phase 4's proof
  matches the placeholder **shape** for this reason.
- **No remote, no tag, no dependencies installed.** Every one
  of those is § Not its job.
- **No `<author-machine>/githooks/pre-push` on the machine.** `.githooks/pre-push` is
  a delegator, and the absence of its target is a fact about the machine — a
  colleague's clone, CI, a fresh box — not about the scaffold. The delegator
  says so loudly and exits 0 by design. **This one IS reported**, because a
  project whose push gate is not running should not learn it at push time.

## Arguments

- `[project-name]` — optional. Supplied, it skips question 1.
- `--dry-run` — resolve the answers and report what would be written; copy
  nothing, commit nothing.

**A dry run stops at the end of Phase 2, and Phase 2 is read-only under it.**
That is the whole scope, stated as a phase rather than as a list of
prohibitions: Phase 1's answers are resolved, the target is checked for
existence and emptiness, and the report says what Phase 3 onward would write.
**Under `--dry-run` Phase 2 does not create the target directory**, and Phase 5
does not run `git init`. Both are named because each is written
unconditionally at its own phase, so a run obeying only *copy nothing, commit
nothing* would still leave a directory and a repository behind. (Named in Run
housekeeping — a dry run starts no project.)

## Procedure

### Phase 0 — Preconditions

Stop on any of these; none is recoverable inside the run.

- `${CLAUDE_PLUGIN_ROOT}/skeleton/files/` missing or empty.
- `git` not on `PATH`.

### Phase 1 — Ask

**Two round-trips, not three.** The name comes first because the other two
default from it; the prefix and the location do not depend on each other, so
they go in **one** `AskUserQuestion` call. (Global rule 0: batch independent
questions, serialise only dependent ones.) (Named in Run housekeeping — the
scaffolded project is byte-identical at two round-trips or three.)

**1a. The name.** Use the argument if given, else ask. Validate ASCII letters,
digits, hyphens and underscores; no spaces. Reject and re-ask.

**1b. The prefix and the location, together.**

**The prefix is permanent and the id is append-only, so a bad one is expensive
later.** Propose a default; **never derive it silently.**

- Two or more capitals (`WebServerControlPanel`) → the initials, capped at 6
  (`WSCP`).
- Otherwise (`budgetbox`) → the first 4 characters, uppercased (`BUDG`).

**Validate against the live verb, not against taste:** `roadmap_log` takes
`id_prefix` as 1–16 characters of `[A-Za-z0-9_-]`, **beginning with a letter or
digit**, with at least one letter — so a 21-character name like
`webservercontrolpanel` fails **every** roadmap write made through it. All-caps,
4–6 letters is the convention.

**The first-character clause was added 2026-08-22, measured.** `_BUDG` is 1–16
characters of the stated set and contains a letter, and the verb refuses it:
`bad_args … must contain a letter and be 1-16 chars of [A-Za-z0-9_-]`. The
verb's own message under-describes its own pattern, and this rule had copied
the message. Neither derivation above can produce a leading `_` or `-`, so the
gap only opens when a user types one.

The location: default `~/Projects/<name>`, `.` for the current directory, or
any absolute path (expand `~`).

### Phase 2 — Check the target

Create it if it does not exist. **If it exists and is non-empty, stop and ask**
— including when it is already a git repository. Overwriting someone's project
is the one unrecoverable thing this skill could do.

An existing project is `adopt-project`, which diagnoses what state it is
actually in. Hand over rather than adapting this skill to the case.

### Phase 3 — Copy

```bash
cp -rT ${CLAUDE_PLUGIN_ROOT}/skeleton/files/ "<target>/"
```

`-T` treats the target as the directory itself rather than a parent, and the
trailing `/.` form works equally; either way **dotfiles must arrive** — the
three hooks under `.githooks/`, plus `.gitignore` and `.editorconfig`, are all
dotfile paths, and a copy that silently drops them leaves a project with no
hooks to install.

**Check by comparing the two trees, never against a number:**

```bash
[ -d "<target>/.githooks" ]
diff <(cd ${CLAUDE_PLUGIN_ROOT}/skeleton/files && find . -type f | sort) \
     <(cd "<target>"           && find . -type f | sort)     # must print nothing
```

**`find -type f` is the population, and no other count is.** `ls -1` reports 9
on the same tree, because it does not descend and does not show dotfiles.
**Run it before Phase 5**, since `git init` adds files under `.git/` that
`find` then counts too.

**A literal count is forbidden here, and this rule was one.** It read *"must
print 20"*. The skeleton gained `.githooks/pre-push` after that was written, so
on 2026-08-22 the same tree measured **21** and a verbatim run stopped a
correct scaffold. `skill-method.md` § The method names the class — a
census *"is wrong the moment the tree changes, and nothing re-derives it"* —
and this one was a stop condition. The `diff` above re-derives it every run and
also catches a *missing* file, which no count of the target alone can.

`cp -r` preserves mode, so every hook the skeleton ships arrives executable. Verify rather than
assume — a non-executable hook is one git skips in silence.

**Check `scripts/local-ci.sh` too, and not only the hooks.** It shipped mode
`644` until 2026-09-26, and the consequences were silent at both ends: `ci.yml`
runs it as `./scripts/local-ci.sh`, which exits 126 *Permission denied*, and the
machine-wide `pre-push` only adopts a gate candidate that is executable — so it
printed *no local gate* and let the push through ungated. **A gate that cannot
execute reads exactly like a project that has none.** Check every script, not a named one:
`find "<target>/scripts" -name '*.sh' ! -perm -u+x` must print nothing.

### Phase 4 — Substitute

**Derive the placeholder list from the tree, not from the table.**

```bash
grep -rhoE '\{\{[A-Z_]+\}\}' "<target>" | sort -u
```

The skeleton's README table is *documentation* of that list and can drift from
it in either direction. Compare the two and **tell the user about any
difference — then substitute the tree's list.** A token nobody has a value for
is a stop; a table entry with no token is § Scope's third non-finding.

**Substituting the tree's list is a purpose rule; telling the user about the
difference is not.** The two halves are separated because they earn their
places differently. Deriving from the tree is what makes the substitution
correct. The drift report changes nothing in the new project — § Scope already
says the drift "is drift in the skeleton, not a fault in the new project,
which is correct either way" — so only that half is named in Run housekeeping.

**Substitute text files only, chosen mechanically.** `grep -I` classifies a
binary for you, which an extension allowlist cannot — and the allowlist the
predecessor used (`*.md`, `*.txt`, `*.toml`, `*.json`, `LICENSE`) **missed
every shell script in the skeleton — which is all of `.githooks/`.** That set
grows: it was two hooks when this was written and is three today, which is
exactly why the rule names the property rather than the count.

**Match the placeholder shape, never the brace pair.** `-e '{{'` selects
`.githooks/pre-commit` as well, because that hook contains the literal `'{{'`
in its own placeholder-skipping code — harmless in the substitution, fatal in
the proof below.

```bash
grep -rlZIE '\{\{[A-Z_]+\}\}' "<target>" |
  xargs -0 sed -i -e "s/{{PROJECT_NAME}}/$NAME/g" \
                  -e "s/{{PROJECT_NAME_LOWER}}/$LOWER/g" \
                  -e "s/{{ID_PREFIX}}/$PREFIX/g" \
                  -e "s/{{ISO_DATE}}/$TODAY/g" \
                  -e "s/{{YEAR}}/$YEAR/g"
```

The values: `PROJECT_NAME` and `ID_PREFIX` from Phase 1, `PROJECT_NAME_LOWER`
the name lowercased, `ISO_DATE` today as `YYYY-MM-DD`, `YEAR` its year.

**Two of those five clauses match nothing in the skeleton as it stands** —
`{{PROJECT_NAME_LOWER}}` and `{{ISO_DATE}}` are the pair § Scope's third
non-finding names. They are kept rather than pruned, because the list above is
derived from the tree at run time and a clause for a token the tree does not
carry is a `sed` no-op, while a *missing* clause for a token the tree gains is
a stop. **Carrying a spare clause is free; carrying a spare stop condition is
not.** Confirmed 2026-08-22 by running the substitution verbatim: three tokens
present, five clauses, clean proof.

**`LICENSE` holds `{{COPYRIGHT_HOLDER}}`**: ask the user who holds the copyright, and substitute it with the other placeholders.
A multi-contributor project changes it by hand; Ants Terminal uses
`Ants Terminal Contributors`. Say so in the report — nothing else will.
(Named in Run housekeeping — the skill neither edits nor validates the holder,
so the tree is identical whether or not the report mentions it.)

**Then prove it:**

```bash
grep -rnE '\{\{[A-Z_]+\}\}' "<target>" && echo "STOP: unsubstituted placeholders"
```

Must return nothing. This is the only check standing between a project and a
literal `{{PROJECT_NAME}}` in its README. Such a placeholder otherwise
*"survives until a human sees it"* (`skeleton/README.md` § What checks this).
And the first run proved the point on the check itself: written as
`grep -rn '{{'` it stopped a correctly-substituted scaffold, every time, on
the hook's own source.

### Phase 5 — Install the hooks, and prove they are live

```bash
cd "<target>"
git init -b main
./scripts/setup-hooks.sh
```

`-b main` is deliberate: older git still defaults to `master`.

**`./scripts/setup-hooks.sh` is the single most important line in this
skill.** It sets `core.hooksPath` and the `ants.gate.*` keys `command`,
`docsMode` and `docsGlob` that `local-gate.md` § 6.2 requires. Git does not read hooks from a copied
directory, so without it *"both files sit there looking installed"* — and
nothing anywhere checks. The script, not this skill, is the home of those
settings, because every later clone must run it too.

**Setting it is not proof, so prove it against every hook the tree ships.**
Read that list off `.githooks/` rather than recalling it — the skeleton has
gained a hook once already, and question 4's word *every* is what that cost.

```bash
ls .githooks/                            # the list this phase must cover
git config --get core.hooksPath          # must print .githooks
git config --get ants.gate.command       # must print ./scripts/local-ci.sh
git config --get ants.gate.docsMode      # must print --docs
git config --get ants.gate.docsGlob      # must print what local-ci.sh --docs-glob prints
printf 'P00: scaffold project from template\n' > .git/sp-probe
.githooks/commit-msg .git/sp-probe; echo "exit=$?"   # must be 1
rm -f .git/sp-probe
```

The probe is a negative control. A hook that is present, executable and
correctly wired still proves nothing if it accepts everything, and the
subject above is exactly the one the predecessor used — see Phase 6.

**Probe `pre-commit` too, and probe it through git.** `commit-msg` can be run
directly because it takes a file argument; `pre-commit` reads the *index*, so
running the script by hand tests almost nothing. Append a link to a file that
does not exist, stage it, attempt a commit, and require the block:

```bash
cp README.md .git/sp-readme.bak
printf '\n[nope](docs/does-not-exist.md)\n' >> README.md
git add README.md && git commit -m "docs: probe"   # must fail, printing BLOCK link
git reset -q && cp .git/sp-readme.bak README.md && rm -f .git/sp-readme.bak
```

**`docs:` is deliberate** — the subject has to clear `commit-msg` for the
commit to reach `pre-commit` at all.

**Restore from a copy, because there is nothing to restore from in git.** This
read `git reset -q && git checkout -- README.md`, on the reasoning that
`checkout` restores from the index and so must run second. The reasoning is
sound and the command does not work here: at Phase 5 the repository **has no
commits**, so there is no `HEAD` for `checkout` to read and it exits with
`error: pathspec 'README.md' did not match any file(s) known to git`. Neither
order helps.

**What that cost, measured end to end on 2026-08-22:** the probe line survived
the cleanup, Phase 6's `git add -A` staged it, and **the first commit was
blocked by the very hook this probe had just proved live** — which the next
paragraph tells the runner to read as *"a real finding about the skeleton"*. A
verbatim run of this skill could not finish. The backup form above was then run
on a fresh scaffold: probe blocked, `README.md` byte-identical, one commit,
clean tree.

**Do not move the probe under `docs/` to avoid touching `README.md`.** That was
tried first and it silently passes — `.githooks/pre-commit` carries
`case "$f" in docs/*) continue ;;`, so nothing under `docs/` is scanned at all.
A probe that comes back clean is not a cheaper negative control; it is the
failure this phase exists to rule out, wearing a pass.

**Probe `pre-push` too — it is a delegator, and it is the reason this phase's
list must be read off the tree.** The hook does not implement a gate; it execs
`<author-machine>/githooks/pre-push`. Its own header says why it had to exist:
`core.hooksPath` holds **one** value and the repository's wins, so setting it
to `.githooks` *"stops seeing `<author-machine>/githooks/pre-push` — silently"*, and
before the delegator shipped *"every scaffolded project got the commit checks
and NO push gate, and nothing said so."* That is a side effect of this phase's
single most important line, and this skill did not mention it.

```bash
[ -x .githooks/pre-push ] || echo "STOP: delegator missing or not executable"
[ -x "${ANTS_GLOBAL_HOOKS:-<author-machine>/githooks}/pre-push" ] \
  || echo "NOTE: no push gate on this machine — report it, do not stop"
```

The second line is a **note, not a stop**: the delegator handles the absence
loudly and exits 0 by design, and a machine without the global hooks is a
colleague's clone or CI rather than a bad scaffold. Verified both ways
2026-08-22 — present and executable here, and with the target hidden the
delegator printed `NOTHING WAS CHECKED` and exited 0.

Without all of this, Phase 6's commit succeeding is ambiguous — it is equally
what a project with no hooks installed looks like.

### Phase 6 — The first commit

**Declare the project's settings and register the roadmap first**, so the
commit carries both files. `.ants/project.json` tells Ants Terminal where the
project keeps its source, tests, docs, roadmap and changelog. The store is each
project's roadmap truth and `ROADMAP.md` is its render; a project left out runs
markdown-backed until someone migrates it.

1. `project_settings` with `op:"init"` and `caller_cwd` the target. It writes
   only the paths it finds, so it runs after the copy.
2. `project_settings` with `op:"set"`, `id_format: {prefix: "<PREFIX>"}` (the
   Phase 1 prefix). A roadmap with no ids yet otherwise has its prefix
   guessed from the directory name. `init` itself declares `src` and
   `scripts` as source roots on a fresh skeleton (dry run, 2026-10-22).
3. `roadmap_migrate` with `caller_cwd` the target and `project_name` the
   Phase 1 name. Without it the store names the project after its directory.
4. `roadmap_log` with `op:"render"` and the same `caller_cwd`.

**The file is written by the verb, never copied from a template**
(`CLAUDE.md` rule 18): a reader drops a declared path that does not exist,
so a template naming a missing folder does nothing and says nothing.
Agreed with Ants Terminal, which reads the file, 2026-10-12.

**A refusal is reported, not a stop**: the scaffold is still a correct copy
of the skeleton. So is a session with no Ants MCP. Either way, Phase 7 says
which of the four steps did not run.

```bash
git add -A
git commit -m "chore: scaffold from the skeleton"
```

**Not `P00: scaffold project from template`.** The skeleton ships a
`ROADMAP.md`, so its `commit-msg` hook requires an `<ID>: `, `X.Y.Z: ` or
`chore:`/`docs:`/`fix:` prefix; `P00` matches none of them. The predecessor's
subject survived only because the hook it shipped was never installed —
**fixing the install is what exposes it.** `chore:` is the right form:
`commits.md` § 1.2 covers a commit that ships no roadmap item.

The commit passing **is** the end-to-end proof — `commit-msg` and `pre-commit`
both ran on it. A commit that fails the pre-commit hook is a real finding
about the skeleton; surface the hook's own output verbatim rather than
retrying with `--no-verify`.

### Phase 7 — Report, then stop

Say, in this order: where it is, the prefix (permanent), that the hooks are
installed and verified, whether `.ants/project.json` is written with the
prefix, whether the roadmap is registered, anything Phase 4 found, the
`LICENSE` holder, and:

> **Only if Phase 6 step 2 did not run: the first roadmap item must pass
> `id_prefix: "<PREFIX>"`.** Without the prefix in `.ants/project.json`, the
> id is derived from the directory name.

> **Next:** open a fresh session in `<path>` and say "let's start discovery".

Then stop. Do not begin discovery here.

## Stop conditions

- Skeleton missing or empty; `git` absent.
- Target exists and is non-empty.
- A placeholder in the tree with no value.
- `{{` survives Phase 4.
- The Phase 3 `diff` prints anything — a file missing, or one the copy invented.
- `core.hooksPath` or an `ants.gate.*` key does not read back, or either probe does not exit 1.
- `.githooks/pre-push` is missing or not executable.
- `git init` or the commit fails.

**A machine with no `<author-machine>/githooks/pre-push` is NOT a stop** — it is
reported, per Phase 5. And no stop condition here is a count: the one that was,
*"`find` must print 20"*, stopped correct scaffolds from the day the skeleton
gained its third hook.

## Never chain

Not into discovery, not into `write-spec`, not into `write-code`. The first
session in a new project should read its own tree cold, and a session that
just scaffolded it cannot. (Named in Run housekeeping — its stated reason is
the quality of the *next* session's reading, and the project at the end of
Phase 6 is identical either way.)

## Run housekeeping — useful, and NOT purpose rules

**Named as a group because they do not trace to the Purpose sentence.** Remove
any of them and a new project still arrives as a correct instance of the
skeleton, with nothing in it that the skeleton refuses. An unlabelled rule
that does not trace gets defended as though it did.

| Rule | What it actually serves |
|---|---|
| Two round-trips, not three (Phase 1) | Wall-clock. The scaffolded project is byte-identical either way |
| `--dry-run` (§ Arguments) | The user's confidence before anything is written. No run of it starts a project |
| Reporting skeleton-README drift (Phase 4) | An audit trail against the skeleton. Substituting the tree's list is the purpose half and is not in this table |
| Naming the `LICENSE` holder in the report (Phase 4) | The user's next decision. The skill neither edits nor validates it |
| Never chaining into the next session | The next session's reading quality, not this run's output |

**They stay, because they are worth their cost.** A new rule of this kind
needs its own justification rather than inheriting theirs. **Scope: additions
to this table.**

**An absence is not a completeness claim.** A rule not in this table may trace,
or may never have been assessed — nothing here tells them apart.
