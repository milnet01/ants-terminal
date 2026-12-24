<!-- ants-local-gate-standards: 1 -->
# Local Gate Standard — v1

**Rule history: [`docs/history/local-gate.md`](../docs/history/local-gate.md).**

The rules for running a repository's CI pipeline on your own machine
before a push. It binds every repository that has a pipeline, and every
hook, skill or session that pushes on one's behalf.
[commits.md](commits.md) § 4.2 states the obligation, points here and
restates none of it. **Anything that restates a rule from here is amended
with it — a document, a hook, a skill or a command alike — and the way to
find them is to search the tree for `local-gate.md` and read every hit.**
There is deliberately no list here: a list of restatement sites is itself a
re-encoding, it was wrong twice in two review loops, and it makes a sweep
look complete when it is not. Two bounds on the search. Records are outside
it — a roadmap, a changelog, a loop log, a dated run record. **Decide by
what a file IS, never by where it sits**, which is § 6.1's own rule applied
to this sweep: `docs/` holds both kinds, records beside contract documents —
specs, plans, decisions, a design doc, this repository's charters — and
every one of the second kind is amended like any other restatement. And a
restatement that never names this file is not reachable by the search at
all, so a rule with distinctive phrasing is worth searching for by that
phrasing too. Editing a rule here and stopping is the drift
§ 1.1 exists to prevent.

## 1. Principles

**1.1 Read the source of truth, never re-encode it.** Every rule below
follows from this. A copy of a pipeline is correct on the day it is
written and drifts from then on, silently.

**1.2 A hook does it, not a person.** A rule a person has to remember
holds exactly as often as they remember it. Nine projects on this
machine wrote this rule into a document and every one of them later
wrote a `pre-push` hook anyway.

**1.3 Answer for the commits being pushed.** Any other tree is one the
remote will never see, so a verdict about it is not a verdict about the
push.

**1.4 A wrong guess must cost time, never coverage.** Where a rule below
leaves a case undecided, run more rather than less.

## 2. The gate is a hook, not a habit

**If the repository has a CI pipeline, run it locally first.** A failure
found on your machine costs seconds; the same failure found by CI costs
a push, a wait, a red notification, a fix commit and a second push — and
on a metered repository it costs the minutes twice.

**A repository with a pipeline and a gate script that no push actually
runs is in breach of this standard**, not merely unlucky. Two ways in: no
reachable `pre-push` hook, or a reachable one that cannot find the script.
§ 6.2's `ants.gate.command` is the second.

**Every `ants.gate.*` key — `command`, `docsMode`, `docsGlob` and the rest
`githooks/pre-push`'s header lists — lives in `.git/config`, and no clone
inherits any of them.** Naming them is not
pedantry: this said *both*, § 6.2 describes two documentation keys, and
`CLAUDE.md` names a different pair, so a setup script written from any one
of the three sources omitted a key. Setting them once satisfies § 6.2 on
that machine only; a fresh
clone, a colleague's box and CI are each back in breach with nothing said.
So a repository meeting this section through the shared hook owes a script
a clone runs, such as the skeleton's `scripts/setup-hooks.sh`, and its README
names it. **The keys themselves can travel**: the shared hook also reads
them from a committed `.ants/gate.conf` (git-config format), and a key in
the clone's own config wins. `core.hooksPath` cannot go there, so the
setup script is still owed. Commands written only in prose, `CLAUDE.md` included, do not
count: a clone runs nothing it has to read first.

**Only the second announces itself, and that asymmetry is the diagnostic.**
A hook that is not reached runs nothing and prints nothing, so a silent
push is the breach rather than the evidence against it. A hook that IS
reached and finds no gate script says so and exits 0. So: silence means
audit `core.hooksPath` and whether a `pre-push` reaches the shared hook;
the announcement means set `ants.gate.command`, write a gate, **or make
the script executable** — discovery accepts an executable candidate only,
so a gate that lost its exec bit is reported as no gate at all and neither
of the first two remedies applies.

**And the exec bit must be COMMITTED.** Discovery reads the working tree;
the gate then runs inside a worktree built from the pushed commit, so a
`chmod +x` that has not been committed lets discovery succeed and
execution fail. Measured 2026-09-26: the push aborts with `gate FAILED`,
and the diagnostic names neither cause. **The pair
the announcement cannot tell apart is a different pair** — no gate script
at all, against a script the hook cannot find — and § What checks this
states it in those terms.

**A repository with a pipeline and no way to run it locally has a gap
worth fixing** before the next feature, not a rule to argue with.

**A bypass is [commits.md](commits.md) § 2.3's, and this standard adds no
rule to it** — and no summary, because the one written here on 2026-08-31
narrowed that section's rule within the day. It covers
`git push --no-verify` and the `SKIP_LOCAL_CI=1` form a hook offers, and
it is where a conformer finds out whether a skip needed the user and where
the reason gets written. Read it there. **§ 7 classifies one act against
it** — taking the complete skip by hand — so an editor of `commits.md`
§ 2.3 sweeps that sentence too.

### 2.1 A hook of its own keeps every check the shared hook runs

**A project may keep its own `pre-push` for speed. It may not drop a check
to get it.** Settled by the user 2026-09-28. So a hook of its own does all of these,
on every push, documentation-only pushes included:

1. **The secret scan over the pushed commits** ([security.md](security.md)
   § 2). On this machine the simplest way is to pipe git's stdin to
   `<author-machine>/githooks/pre-push --secrets-only "$1"`, which scans and runs no
   gate. Pass the remote: a branch new to it is then scanned against what
   that remote holds, not every remote, so a commit already on a backup or a
   fork is still scanned on its way here. **A hook other people's clones run
   cannot assume `<pack>/` exists**: it calls the scanner itself, for
   example `gitleaks` over each pushed range.
2. **The gate over the pushed commits, never the working tree** (§ 5).
3. **On a documentation-only push, the documentation checks** (§ 6), with
   § 6.2's rule that every pushed path must match.
4. **A complete skip only on § 7's three conditions, or § 7.2's push that
   adds no commit.**

**Before writing a hook of its own, check whether a shared-hook knob gives
the speed-up.** `ants.gate.inPlace` keeps a warm build tree, with
`ants.gate.dirtyTree` and `ants.gate.worktreeDir` for when it cannot run in
place. `ants.gate.docsCommand` classifies a push from the CI's own path
list rather than a second copy of it. The gate receives the pushed range in
`ANTS_PUSH_REFS` and `ANTS_PUSH_CHANGED`. The shared hook's header documents
them all. A repository that hands off to the
shared hook gets all four checks without restating them.

**Scope: a `pre-push` that does not hand off to the shared hook.** A shim
that only execs it is not a hook of its own (§ 6.2), and neither is one that
refuses before the exec, for instance until a setup script has run. **It binds from
2026-09-28.** A hook written before then is not in breach for its past. Its
first edit that changes what it runs owes the missing checks; a comment-only
edit owes nothing. They may land over several commits: each edit that changes
what the hook runs lands at least one and drops none, and those still missing
are filed on the roadmap. An item met only in part, such as a scan that runs
here but not in other people's clones, is still missing. `ci-gate` reports a hook of its own that
neither hands off nor runs a secret scan. **Nothing checks items 2–4
mechanically**; whether a hook's documentation mode keeps the checks the
pipeline needs is a judgement only the project can make (§ 6).

## 3. Execute the pipeline's own definition

**The local run must execute the pipeline's own definition, not a copy
of it.** This is the whole rule, and it is the part that gets skipped. A
hand-written `ci-local.sh` mirroring the workflow drifts, and **a
drifted mirror is worse than no mirror** — it returns green for a
pipeline that will fail, so you push with more confidence than if you
had never run it.

**So invert it: put the checks in one script the repository owns, and
have `.github/workflows/ci.yml` set up a machine and call that script.**
Then there is one list of steps, the local and remote runs cannot
disagree, and the script can take a flag — which § 6 asks for where the
gate can offer one, and a container full of YAML cannot offer.

**A gate script may also take `--step NAME`, to run one step alone, and
`--at REV`, to run over a past commit in a throwaway worktree.** Together they
show a fix red-first without copying a step out by hand. The skeleton's
`scripts/local-ci.sh` has both; nothing requires them of a project's own gate.

**A repository-owned gate script is only a mirror when the workflow does
not call it.** A wrapper that only loops a matrix's legs over the script the
workflow calls is not a mirror either, provided a check compares its list of
legs with the workflow's. Without that distinction the paragraph above appears to
forbid the arrangement this one prescribes.

**Where the pipeline cannot be inverted** — a workflow you do not
control, a job matrix with no single entry point —
[`act`](https://github.com/nektos/act) runs the real workflow in a
container and is the fallback.

**Give `act` its runner image explicitly, or it cannot run unattended.**
With no `~/.config/act/actrc` it opens an interactive image picker, and
on any stdin that is not a terminal it exits `fatal msg=EOF` — which is
every hook, every CI step and every agent session, the whole setting this
standard is about. `--dryrun` does not avoid it; the picker comes first.
Pass `-P ubuntu-latest=<image>`, or write the `actrc` once. Measured
2026-09-25 on `act` 0.2.89: bare `act push` and `act push --dryrun` both
died at the picker, and the same run with `-P` completed. A container
runtime that is not Docker is not the obstacle — `act` found rootless
Podman's socket unaided.

**Name the workflow, and give the image the runner's tools.** `act push`
also runs every workflow a tag push fires, release and publish jobs
included, so pass `-W .github/workflows/ci.yml`. And a job that relies on
a tool GitHub's runner image preinstalls fails at its first step without it
(a project, 2026-09-27: `pipx: command not found`). **Clean up only the
containers this run created**, by id: the `act-` name prefix is shared by
every `act` run on the machine.

## 4. Jobs that cannot run locally

**Where a job genuinely cannot run locally** — a self-hosted runner, a
secret that is not on your machine, a platform you do not have — cover
what you can and **write down which jobs are not covered**, next to the
command that runs the rest. An uncovered job nobody has named is
indistinguishable from a covered one, which is the same false confidence
in a different place.

**A leg that is only sometimes unreachable** — a build box that is down —
may be left out of one run. The hook then passes only if it prints which
leg did not run, and the remote pipeline runs that leg. **The hook must know
the leg did not complete for a transport reason**; an exit code the leg's
own script could return does not show that.

## 5. Which tree the run answers for

**Run it over the commits you are pushing, not over your working tree.**
Those are the same tree only when the tree is clean, and nothing makes
it clean. An uncommitted fix turns the run green for commits that will
go red; unrelated scratch work turns it red for commits that were fine.
Neither answer announces itself.

**One sequence legitimately gates an uncommitted tree, and it is not an
exception.** [releases.md](releases.md) § 6 step 5 runs the pipeline from
the bumped tree before step 6 commits it — there the working tree *is*
the commit about to be made. What that run does not do is discharge the
push-time one: the gate that runs when those commits are pushed is still
over the pushed tip. Two runs, two questions.

A pre-push hook is where this bites. git hands the hook the exact range
on stdin — one `<local ref> <local sha> <remote ref> <remote sha>` line
per ref — and a hook that then runs the gate from the repo root has
thrown it away. **The same range decides § 7's skip**, so a hook that
reads it for one and not the other is already half right.

**Over HTTP(S), check the ref again before the hook exits.** git sends the
ref's tip as it stands after the hook, yet prints the commit the hook was
told about. A commit landing during the gate reaches the remote unchecked
(measured 2026-11-02, git 2.56 against `git http-backend`; a path remote got
the commit named). `githooks/pre-push` refuses such a push. A project keeping
its own hook owes the same check.

**A local pass answers for this machine only.** Where the push starts CI, read
that commit's result before calling the work done: `gh run list --commit <sha>`.
GitHub failed twice while a project's local gate passed (2026-10-31). Nothing
checks this. Test scratch on tmpfs is one such gap: its inode reuse differs
from the runner's ext4. a project had tests that passed only on tmpfs
(2026-11-05).

### 5.1 Route 1 — check the pushed commits out somewhere else

```bash
# NOT /tmp: it is tmpfs on many machines (15.6G of RAM here, measured
# 2026-09-25), so a build tree lands in memory. One fixed parent and one
# mktemp level also keeps ccache's base_dir keyed on a stable path depth.
cache=${XDG_CACHE_HOME:-$HOME/.cache}/pre-push
mkdir -p "$cache"
tree=$(mktemp -d "$cache/tmp.XXXXXX")
git worktree prune 2>/dev/null || true   # drops records of folders gone
# `remove` refuses a folder `worktree add` never registered; rm catches it.
cleanup() { git worktree remove --force "$tree" 2>/dev/null || rm -rf -- "$tree"; return 0; }
trap cleanup EXIT
git worktree add --detach --quiet "$tree" "$local_sha"
( cd "$tree" && ./scripts/local-ci.sh )   # a RELATIVE path, so it stays here
```

**The cleanup is a FUNCTION, and that is not a style choice.** `return` is
invalid outside a function or a sourced script, and a pre-push hook is
executed — measured 2026-09-26, an inline `trap 'cmd; return 0' EXIT`
prints `return: can only 'return' from a function or sourced script` on
every run. `<author-machine>/githooks/pre-push` puts its cleanup in a function
for that reason. Whether a failing cleanup can change the hook's exit
status turns on `set -e`, so do not reason about it from the trap alone —
use a function and the question does not arise.

**Keep the gate's path relative.** An absolute one resolves to the script
in the real checkout, and a script that repositions itself from `$0` then
leaves the worktree entirely — the breach this route exists to prevent,
returning green.

That runs against what the remote will see and never touches the working
tree. The cost is a checkout with none of your ignored files in it, so a
gate needing a virtualenv, a build tree or a downloaded fixture pays to
make one on every push.

### 5.2 Route 2 — refuse a dirty tree instead

Where route 1's cost is too high, exit non-zero when
`git status --porcelain` is non-empty, and name the files. It is a worse
experience and an honest one: the developer is told the run cannot answer
for this push, rather than shown a verdict that does not.

**A clean tree is not enough on its own, and this is the condition that
gets left out.** It proves the tree matches `HEAD` — never that `HEAD` is
what you are pushing. `git push origin other-branch` from `main`,
`git push origin HEAD~2:main`, and a push carrying several refs all pass
the porcelain check while the gate answers for a commit the remote will
never receive. So route 2 is available **only when every pushed tip
equals `HEAD`**: compare each `<local sha>` on stdin, peeled with
`git rev-parse <local sha>^{commit}`, against `git rev-parse HEAD`, and
where any differs, refuse or take route 1. Unpeeled, an annotated tag's
object id never equals `HEAD`, so a release tag is refused.

### 5.3 Never stash to manufacture a clean tree

`git stash` exits 0 having stashed nothing when there is nothing to
stash, so the hook cannot tell a clean tree from a failed stash —
[`languages/cpp.md`](languages/cpp.md) § Tests records the same trap
producing a false pass. A stash also mutates the developer's tree
mid-hook, and the `pop` has to survive a gate that may have just exited
non-zero, on a machine where the push was interrupted.

## 6. Documentation-only pushes

**A docs-only push runs the documentation checks — not a subset the gate
does not offer, and not nothing.** Both extremes are wrong in the same
way. Where the gate has a documentation mode this is less than the whole
pipeline; where it has none, running all of it is the compliant answer
and § 8's hand-picking anti-pattern is what forbids the alternative. A
full run charges ninety seconds of engine tests for a typo fix, and that
is how a person learns to reach for `--no-verify` by reflex; a blanket
skip walks past the markdown lint, the link check, the docs build and the
test that counts something in a README.

Measured on this machine (a project, 2026-08-21): that project's
documentation mode runs in 0.14s where its full gate takes about 90s.
Read its step list to see why that is not a coverage cut — `--docs` keeps
the version lockstep (its `CHANGELOG.md` is one of six sites that must
agree), the bump-tool test and the documentation checker, and drops the
engine suite, the GUI smoke test, byte-compilation, lint and packaging
validation. **What a documentation mode keeps is decided per project and
this standard does not certify it** — that gate's own header claims it
covers every check a `.md` edit can reach, and only that project can say
so.

So **give the gate a documentation mode and select it by the paths in the
push**. Where the gate has no such mode, run all of it and say so — never
quietly select a subset the gate does not offer. A hook cannot invent a
check, and a skipped check followed by a green line is indistinguishable
from a clean run. **Where the pipeline has no documentation check at all,
add the cheapest real one**, such as a link check, so a documentation-only
push checks something.

### 6.1 Which files count as documentation

**A per-project answer, and getting it wrong is not symmetric.** A file
the pipeline READS is a pipeline input whatever its extension: a test
that asserts against `README.md`, a check that counts headings, a docs
site that builds from `docs/`. On 2026-08-19 a a project push
edited `CLAUDE.md`, took the exemption on the strength of the `.md`, and
GitHub found the prose count that project's own suite forbids. So decide
by what the pipeline reads, never by the extension, and let every
uncertain case run the full gate. **Ask whether a formatter or linter reads
prose**: `ruff format --check` formats the Python blocks inside every `.md`,
which a project found only by searching for what read its docs.
Probe each tool with a real defect in a throwaway `.md`: `ruff check -v` lists
`.md` files as included and lints none of them, so an include list is no
evidence a tool reads a file.

### 6.2 A shared hook must be told

One hook shared between repositories has no way to know what a given
pipeline reads, so until told it counts no push as documentation-only.
`<author-machine>/githooks/pre-push` reads two keys about documentation.

**`ants.gate.docsGlob` says which paths count. Leaving it unset costs
TIME**: no push counts as documentation-only, so every push runs the whole
gate (§ 1.4). A repository with no gate script owes no key: the hook
stops before it reads one.

**The key's form: a `|`-separated list of shell patterns, matched against
each pushed path with the PATH on the left and the pattern on the right.**
There is no reverse match. **And one match does not make a push
documentation-only — every pushed path must match at least one pattern**,
the first that does not settling it as a code push. That rule is stated
nowhere else, and a project writing its own hook has only this sentence to
build from: a one-match test classifies a push of a README beside a source
file as documentation-only and ships the code untested.
It is positive-match only — there is no negation — so a repository narrows
it by OMITTING patterns, never by excluding them. `docs/*|LICENSE`
is the shape; add a file such as `CHANGELOG.md` only if nothing the pipeline
runs reads it. A value written as `!README.md|*.md` narrows nothing:
`README.md` still matches `*.md`, the push is still classified
documentation-only, and the lost coverage is silent. **A hook that only hands off is not a hook of its
own**: the skeleton's `.githooks/pre-push` execs the machine-wide one, so
such a repository relies on the shared hook and owes the key. `ci-gate`
tests it the same way, calling a delegator *the machine-wide hook wearing a
shim*. A repository keeping its own hook satisfies this
section by encoding the answer in that hook instead; it never reads the
key.

**`ants.gate.docsMode` names the gate's own documentation flag. Leaving it
unset costs TIME, and only sometimes**: untold, the hook greps the gate
script for `--docs` and `--lint`, so a gate spelling its flag either way
still gets documentation mode. A gate spelling it otherwise pays for the
full run. That is not a breach — § 1.4 spends time rather than coverage —
but setting the key removes the cost.

**A third key is not about documentation and is named here because no other
standard names it**: `ants.gate.command` tells the hook where the gate script
is. A repository whose script sits outside the hook's own discovery list
and has not set it is reported as having no gate at all, which is § 2's
breach with a gate script present.

**A repository whose pipeline reads markdown narrows its glob, or keeps its
own hook** — narrow by
dropping the patterns that cover what its suite asserts against, per the
form above. Nothing checks that it did.

## 7. The complete skip — three conditions

Where the pipeline has nothing to run for the paths in this push, the
documentation checks are the empty set and the push may skip the local
run entirely — **if all three hold**:

0. **The push is documentation-only by § 6.1's test.** Stated as a
   condition because the two below are not sufficient on their own: a
   *code* push into a directory no job reads satisfies both, and a hook
   built from them alone would wave it through untested.

1. **The last push's CI run on the remote succeeded** —
   `gh run list --branch <the branch being pushed> --event push
   --limit 1 --json conclusion`. **Take the branch from the ref being
   pushed, never from `git branch --show-current`** — that reads the
   working tree, which § 5 has just finished saying is not what is being
   pushed, so a hook run for `git push origin feature` from `main` would
   check `main`'s last conclusion and grant the skip on it. The
   `<remote ref>` field of the hook's own stdin line names it — **with
   the prefix stripped**, `${remote_ref#refs/heads/}`. git supplies that
   field fully qualified and `--branch` wants a bare branch name.
   Measured 2026-08-21: `--branch main` returned two runs on a repository
   where `--branch refs/heads/main` returned `[]`, so a hook substituting
   the field directly gets an empty list on every push and this condition
   can never hold — a skip that silently never fires, indistinguishable
   from one denied on the merits. **Both filters are load-bearing.**
   `gh run list` scopes by neither branch nor event, so `--limit 1` alone
   returns the most recent run of any kind on any branch — a green
   scheduled run while the last push went red is exactly the case this
   condition excludes.

2. **No job in the pipeline acts on the documentation paths in this
   push.** Check the pipeline's definition — the workflow, **and where
   the workflow delegates to a gate script, that script**. In an inverted
   repository the workflow is one thin job that runs on every push, so
   reading it alone answers *"a job acts on my paths"* yes every time and
   the skip becomes unreachable in exactly the shape § 3 tells you to
   build.

**Taking this skip is not a bypass, and taking it BY HAND is.** A hook
that checks the three conditions and exits 0 has run the gate this
standard asks for. Reaching for `SKIP_LOCAL_CI=1` or `git push
--no-verify` because you believe the conditions hold is `commits.md`
§ 2.3's bypass and needs the user, whatever you believe. No hook on this
machine implements the skip, so by hand is the only route there is today.

**A release push is never documentation-only, whatever its diff looks
like** — so neither this skip nor § 6's documentation mode is available to
one. **The reason: a release publishes an artefact built from that tree, so
what the diff touches says nothing about what is being shipped.**
[releases.md](releases.md) § 6 step 5 states the same rule; neither
document carried the reason until now, each pointing at the other.

**Condition 2 is the one that matters, and it is why this is not simply
"docs are safe".** Plenty of pipelines lint markdown, check links,
spell-check, or build a docs site — and against one of those, a docs-only
change is exactly as capable of going red as a code change. Taking the
skip without checking is how the rule produces the failure it exists to
prevent. If any job touches your paths, this skip is not available — run
those jobs, which is § 6's documentation mode, whatever the diff looks
like.

**This skip outranks the whole of § 6, documentation mode included.**
Both fire on a docs-only push that meets all three conditions above —
whether or not the gate has a documentation mode — and they prescribe
opposite things. Having a documentation mode is no more a reason to run it
than lacking one is, when there is provably nothing in the pipeline for
your paths.
**§ 1.4's run-more-rather-than-less does not reach this**: condition 2 is
proof, not uncertainty.

### 7.1 A tree that already passed

**A hook may skip a tip whose exact tree a full local run already passed on
this machine.** The record is a file named for the tree's hash under
`<git common dir>/ants-gate-passed/`, written only after a full run, never a
documentation-only one. The tree covers every file, the gate script
included, so any change misses and the gate runs. The hook says which
record it skipped on. `githooks/pre-push` does this.

**Run a gate by hand as `<author-machine>/githooks/pre-push --run-gate`.** It runs
the gate on the working files, where a push would run it, and writes the
record on a full pass, so the push does not run it twice. It first scans for
secrets what a push of those files would send, and starts no gate on a
finding. The key is the tree the working files make, untracked
ones included, so the push skips only when its commit holds exactly those
files. A file that changed during the run writes no record. A repository with
a hook of its own gets the skip only if that hook reads the record.
`tests/features/pre-push-run-gate/` checks this.

**A push that will reuse a pass is light, so do not queue it as heavy work.**
`<author-machine>/githooks/pre-push --already-passed [<commit or tag>]` exits 0 when
that tree has a record. Then push directly, without `quiet-machine run`. It
answers for the machine-wide hook only. Nothing checks that a session asks.

**A job may reuse its own pass when no file it reads changed** (user,
2026-12-16). Its key is the list of files that job reads, generated by a tool
(a workflow's own `on.push.paths`, say), plus the workflow file, the gate
script and the host facts. A job that reads the whole tree keeps the
exact-tree key. A failure is never reused. The hook names each reused job
with the run and commit it came from. **A release push runs every job on its
exact tree**, so a list that misses a file cannot carry the miss into a
release. The gate treats a run as a release push when `ANTS_PUSH_REFS` names a
tag, and when the hook leaves it unset. Nothing checks that a list is complete.

**A job reused from a different tree is declared like a skipped leg**, in
`ANTS_GATE_SKIPPED`, so the run writes no record. A record would let a later
release push of that tree skip the gate, and the job would never have run on
the released files. A pass needs no declaring only where the job itself ran on
this same tree.

**A run that skipped any leg is not a full run, and writes no record.** So a
gate that skips a leg — a cold container, a missing tool — does one of two
things. It exits non-zero, or it declares the skip: it writes the leg's name
to the file named in `ANTS_GATE_SKIPPED`, when the hook sets that variable.
The hook then lets the push through, prints the skipped legs, and writes no
record. A gate that skips a leg and exits 0 silently has passed a tree it
did not check, and § 7.1 would then skip that tree for good. **Prefer
declaring for a leg that depends on an outside service**: exiting non-zero
blocks every push for the length of someone else's outage. **Detect the
failure where the service is called**, not by looking for a warning: a failed
request can return an empty answer that the check reads as "nothing to
report", and print nothing.

**A leg is a stage of the gate, not a test inside one.** A test that skips
itself — a fixture absent on this machine — does not make the run partial
here. Whether that skip is allowed is `testing.md` § 7's question.

### 7.2 A push that adds no commit

**A push may skip the gate when every pushed tip is already on a branch of
the remote being pushed to.** A tag-only push is the usual case. No commit
reaches the remote that is not there already, so there is nothing new to
check. **Another remote does not count**: a commit can reach a fork or a
backup with `--no-verify`, so being there proves nothing was gated — item
1's reasoning for the scan, applied to the gate. A tip not on a branch of
that remote runs the gate as normal. **Where the gate reuses jobs, a tag push
takes this skip only when its tree has a § 7.1 record**: without one, the
branch push may have reused a job from a different tree.

## 8. Anti-patterns

- **A hand-written `ci-local.sh` the workflow does not call.** § 3. It
  returns green for a pipeline that will fail.
- **Running the gate from the repo root inside a pre-push hook, without
  § 5.2's two guards.** § 5. It then answers for the working tree rather
  than the push. With both guards — a clean tree, and every pushed tip
  equal to `HEAD` — the two are the same tree and route 2 is compliant.
- **`git stash` before the run.** § 5.3. It cannot be distinguished from
  a no-op, and it mutates the developer's tree.
- **A blanket skip for a `.md` diff.** § 6. The extension is not the
  test; what the pipeline reads is.
- **Hand-picking a subset of steps the gate does not expose as a mode.**
  § 6. A hook cannot invent a check.
- **`gh run list --limit 1` with no `--branch` and no `--event push`.**
  § 7 condition 1. It grants the skip on an unrelated green run.
- **Taking the § 7 skip without reading the gate script the workflow
  delegates to.** § 7 condition 2.

## 9. Speed-ups, local and GitHub

**Every project takes each speed-up below that applies to it.** A speed-up
the shared hook, the skeleton or a shared tool can supply is supplied there;
the rest are the project's own, and a gap goes on its roadmap. Settled by the
user 2026-09-28.

**A lever measured and found not worth it counts as taken**, where the
project records the measurement.

**Every speed-up fails closed.** Where it cannot be sure — a range it cannot
resolve, a classifier that crashed, a cache that is missing — it runs
everything. It never skips on doubt. **A leg it does skip says so and why,
and never reports green.**

**Three rules for any change that makes a gate faster:**

1. **Measure before and after**, and record both in the commit.
2. **Move one lever per change.** Never land a speed-up in the same change as
   a cache change, or a failure cannot be traced to either.
3. **Run a new or changed test repeatedly before trusting it**, for example
   `ctest --repeat until-fail:5` or the test runner's equivalent. A flaky
   test in a push gate teaches `--no-verify`.

**The levers.** "Where" says which side owns it. "Shared" means the shared
hook, the skeleton or `ci-gate` already supplies or reports it.

| Lever | Where | Safe only when |
|---|---|---|
| Documentation-only pushes run the documentation checks (§ 6) | local: shared | the classifier follows § 6.1; ONE path list, via `ants.gate.docsCommand` where CI has its own |
| The same, on GitHub: `paths-ignore` on the `push` trigger | GitHub: project | on `push` only, so a pull request still runs everything; the list is the local one; the project records why what § 6's documentation mode checks for those paths need not run on GitHub, or runs it there |
| Skip a tree that already passed a full run (§ 7.1) | local: shared | keyed on the tree, so any change misses |
| Run in place on the warm build (`ants.gate.inPlace`) | local: shared | § 5.2's two guards hold; otherwise a fresh worktree or a refusal |
| `concurrency` with `cancel-in-progress` | GitHub: skeleton | the group key holds the workflow, the EVENT and the ref, or a push and a nightly cancel or queue behind each other; cancel on non-default branches only, since on the default branch a cancelled run hides which commit broke. **Not for a deploy workflow**: there use one fixed group with no cancel, so two deploys queue and never overlap. A group holds one pending run, so a third run cancels the queued one even without `cancel-in-progress`; for a deploy that keeps the newest commit, which is what a deploy wants. On the default branch it means a burst of three pushes still loses the middle verdict; the local gate, which runs on every push, is what covers each commit there |
| `timeout-minutes` on every job | GitHub: skeleton | sized for a COLD build, or a cold cache reads as a hang. A shell guard in a step (`timeout 34m ...`) is a budget too, sized the same way |
| Dependency and compiler caches | both: project | measured separately: a download cache saves fetching, a compiler cache saves compiling. Keyed on the lockfile or toolchain; restore by prefix, save per commit, and save with `if: always()`, since a job that timed out skips a normal save and every later run starts colder. One key prefix per job, never shared, or two jobs overwrite each other. Prune older entries after a successful save, or per-commit keys fill GitHub's per-repository limit and evict the one you need. The save and prune rules are `actions/cache`'s; a built-in cache such as `setup-node`'s exposes none of them. ccache needs `sloppiness=pch_defines,time_macros` for PCH builds to hit, and `base_dir` for hits across checkout paths |
| A fast linker (`mold`) | both: project | the toolchain supports it, LTO links included: Ubuntu 24.04's `mold` failed GCC LTO links for a project. A compile-bound build gains little, so measure first |
| Compiler cache on MSVC (`ccache` via `CMAKE_VS_GLOBALS`) | both: project | no custom command in a target consumes another custom command's output in that target; fold a chain into one `add_custom_command` with several `COMMAND`s. The `UseMultiToolTask` setting it needs runs custom commands in parallel, and a project' two-step shader chain raced on GitHub only. The race is intermittent, so a green run is no evidence against it; only this structural rule is. Debug info is `/Z7`, not `/Zi`, and precompiled headers are off, or most objects miss the cache. Every leg that claims parity installs the same pinned `ccache`, since finding it switches the build route |
| Keep a warm build between Windows legs (`git clean -e <dir>`) | local: project | under Git Bash, `MSYS_NO_PATHCONV=1` is set. Without it a leading-`/` argument to any native program is rewritten, the exclude matches nothing, and every push rebuilds cold, as a project' did. Verify by checking the build directory still exists after the clean; `git clean -n -q` prints nothing, so a dry run cannot show it |
| Build parallelism | both: project | sized from MEMORY per job, measured by peak RSS, not from the CPU count, with an override knob so CI can set it from its runner's memory. An out-of-memory kill reads as an unrelated failure |
| Test parallelism | both: project | tests share no state (ports, temp paths, the user's config directories), and each has a timeout, for example `ctest -j N --timeout S` |
| Slow legs (sanitizers, fuzzing) nightly and on demand, not per push | GitHub: project | the nightly's timeout is sized for a cold cache, or the cache is warmed first. Better: size the build's own guard by whether the exact cache key matched (`actions/cache`'s `cache-hit` output), short on a hit and long on a miss |
| Shorter waits in tests | both: project | the wait is in a test or its fixture, never in the code under test. A test whose wall time far exceeds its CPU time is waiting |
| Timing, performance and end-to-end tests, and a CI-sized timeout on a build step, outside the push gate | both: project | they still run somewhere scheduled. They are the main flake source on a loaded machine |
| Warm containers for toolchain-parity legs | local: project | a cold leg is never started inside a push: skip it, declare the skip (§ 7.1), and name the warm-up command. **Where CI's toolchain differs from the host's, this leg is what makes a local green mean anything**: a project and a project each passed locally and failed on GitHub. It matches CI only when: (1) the workflow pins its runner, not `*-latest`, which moves with no commit; (2) the image is built from CI's own package list, plus a second list of what the runner image preinstalls, since a missing tool can silently skip a check; (3) the tag is keyed on the whole recipe (base, both lists, pinned tool versions); (4) it runs as the runner's user on the runner's core count, since output can depend on cores; (5) it runs the tree the local gate just ran, and never on CI itself; (6) exiting 0 without reaching the gate's last line is a failure. **A tool on one leg and not the other can change the build route, not only skip a check**, so every parity leg, container or not, installs CI's toolchain-affecting tools from one shared pinned source. **Known limit**: the runner takes package updates weekly and the image is frozen, so rebuild it periodically |
| A cost check before a long leg (for example `ninja -n`) | local: project | a leg that will not fit the caller's timeout is skipped and the skip declared (§ 7.1). A killed build can corrupt the tree |

**`ci-gate` reports the GitHub rows it can read from a workflow**: a job with
no `timeout-minutes`, and a workflow run on branch pushes or pull requests
with no `concurrency` or no dependency or compiler cache. It asks each such
workflow separately, and does not ask a tag-only release workflow, which
must never be cancelled. It reports, and never decides; whether a lever applies is the
project's judgement.

**`ci-gate --time` measures the local gate, for rule 1.** It runs the gate
once and prints each step's wall time, CPU time and peak memory. It flags a
step taking over 20% of the run. It flags one whose wall time is over three
times its CPU time: it waits on the network, a sleep or a lock, which is also
a flake risk. It flags one busy on a single core. A nested script's steps
count as one step. The record is `.git/ci-gate/time.json`.

**The shared pre-push hook times every gate run the same way.** It appends
one record, with the pushed `sha` and `ref`, to
`.git/ci-gate/history.jsonl`, which keeps the last 50. The gate's output and
exit code are unchanged. Where the timer cannot start, the gate runs
untimed. `tests/features/pre-push-gate-history` checks each of these.

**Ants MCP's `ci_report` reads the run history**, which a workflow file
cannot show. It reports a job, or a step's shell guard, running near its
budget or slowing (`timeout-minutes` row). It reports a red nightly (slow-legs
row) and a `*-latest` runner (warm-containers row, condition 1). It reports a
cache near GitHub's limit, a key prefix two jobs share, or a save that skips
on failure (caches row). It reports a `ctest` with `--timeout` and no `-j`
(test-parallelism row). And it reports a job that failed and then passed on
one commit (rule 3). GitHub Actions only. A live call can take two minutes;
`source:"saved"` reads the last report with no network. It reports, and
never decides. **Nothing checks the other rows mechanically.**

## What checks this

| Rule | What catches a breach |
|------|----------------------|
| § 2 the pipeline runs locally before a push | A `pre-push` hook, where one is installed **and reached**. It refuses the push, so it catches the breach rather than the failure. Three ways it fails to gate, **two of them silent**. `core.hooksPath` holds **one** value and the repository-local one wins, so a project setting it for its own `commit-msg` never runs `<author-machine>/githooks/pre-push` unless a `pre-push` in its own hooks directory reaches it. `skeleton/files/.githooks/pre-push` does exactly that — it delegates — so a project scaffolded from 2026-08-21 is covered and one scaffolded before that date is not, silently, until somebody copies the file in. Nothing checks that `core.hooksPath` was set at all; it is per-clone and cannot be committed. The third is reached and is **not** silent: on discovering no gate script in a repository that has a pipeline, the machine-wide hook prints `NO LOCAL GATE, BUT THIS REPO HAS A PIPELINE — nothing was checked` and two lines citing this standard. **That branch cannot tell § 2's two cases apart** — no gate script at all, which is the gap worth fixing, and a script the hook cannot find, which is the breach — so it prints the same thing for both, and a third cause it also cannot name is a script present but not executable. What it lacks there is a *block*, not a voice: it exits 0, so all are announced on every push and none is stopped. **`<author-machine>/tools/ci-gate` tells the first two apart**, reporting `BROKEN` for a gate the hook cannot find against `NO-GATE` for a repository that has none. **It does NOT name the exec-bit cause unless `ants.gate.command` is set** — with the key unset its own discovery requires the executable bit too, so a non-executable script reports `NO-GATE` and its advice is to scaffold a second gate. **Nothing** names that cause mechanically; the third remedy is reached by reading § 2 |
| § 3 the local run executes the pipeline's own definition | `<author-machine>/tools/ci-gate`, an on-demand audit — it greps the repository's workflows for the gate script's basename and reports `NOT MAPPED` with a non-zero exit, per repository or over a tree with `--all`. A gate that runs a script the workflow calls is reported `WRAPPER` with status `CHECK`, since it does not compare the wrapper's legs with the workflow's; nothing here does. A gate that runs the workflow's own jobs — through `act`, or a script of its own that reads the workflow file and no workflow runs — is reported `INVERTED` and passes. Scripts named only in comments or `echo` text are ignored. **It is not on `PATH`**: call it by that path. **`Partial:`** because nothing runs it on a push, so a repository that stops calling its gate stays broken until somebody sweeps |
| § 2.1 a hook of its own keeps every check | `<author-machine>/tools/ci-gate` reports a hook of its own with no secret scan. **Nothing** checks items 2–4 |
| § 4 uncovered jobs are named | **nothing** — the absence of a sentence is what would have to be detected |
| § 5 the run is over the pushed commits, not the working tree | **`Partial:`** `<author-machine>/githooks/pre-push` and a project's hook take route 1 unconditionally. **Route 1 is not by itself enough**: the gate runs as `( cd "$WORKTREE" && "$GATE" )`, and an absolute `ants.gate.command` resolves to the script in the real checkout, whose own `cd "$(dirname "$0")/.."` then walks back to the working tree. Measured 2026-09-25 — the gate reported the real repository as its `PWD`, an uncommitted file was present, and the hook exited 0. The machine-wide hook now re-anchors an absolute path inside the repository and refuses one outside it; a hook that does not is still exposed. Everywhere else **nothing**, and this one is invisible from both sides — a gate run over a dirty tree returns an ordinary verdict with no sign that it answered for a tree nobody is pushing. Checked 2026-08-21: no project has a test asserting its hook takes either route |
| § 6.2 a repository sets `ants.gate.docsGlob` | **nothing blocks.** Unset, the machine-wide hook counts no push as documentation-only and says so on each gated push (`no ants.gate.docsGlob set`), so the cost is time, never coverage. An unset `ants.gate.command` is named only where no gate script is discoverable (`NO LOCAL GATE, BUT THIS REPO HAS A PIPELINE`, then the key). **`ants.gate.docsMode` is named only where the hook's `--docs`/`--lint` grep ALSO finds nothing** — a gate spelling its flag either of those ways gets documentation mode with the key unset, and the push is identical to the configured one |
| § 7 all three conditions hold before the skip | **nothing** — the shared hook does not implement this skip; a project' and a project's own hooks do, and nothing checks theirs. `<author-machine>/githooks/pre-push` classifies a push as documentation-only, but it does that to select § 6's documentation mode: it holds no `gh` call, and after classifying it always runs the gate. So condition 1 is checked by nothing, condition 2 is a read of the pipeline's definition, and the skip is taken by hand or not at all |
| § 7.1 a gate that skips a leg, or reuses a job from a different tree, declares it | **nothing** — a gate that does either and exits 0 without declaring it looks the same as one that ran everything |
| § 9 speed-ups taken, failing closed | `<author-machine>/tools/ci-gate` reports three GitHub rows as advisories: a job with no `timeout-minutes`, and a push or pull-request workflow with no `concurrency` or no cache. A comment line in that workflow naming a cache with `declined`, `by measurement` or `not worth` records the decline, and silences the cache row. Ants MCP's `ci_report` reports the rows § 9 lists for it from the run history. Neither runs on a push. **Nothing** checks the rest, or that a speed-up fails closed |

## Cold-eyes loop log

Rows live in [`docs/reviews/local-gate-loop-log.md`](../docs/reviews/local-gate-loop-log.md).
`documentation.md` § 9.1 owns the form.
