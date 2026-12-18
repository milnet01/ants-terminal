# Per-language triggers

The table in `SKILL.md` is language-neutral. This file is the detail: what each
row means in the languages and file types on this machine, plus the classes
that have no compiler in any language.

**Organised by language, not addressed by row.** No section here names a table
row, and the parent points in from a handful of places rather than one per row
— so this is read whole, **once per project**, not navigated into per edit. **The unit is the run that first touches the project** — a later run may take an earlier one's read only where that read is this session's; across sessions nothing records it happened, so read it again. The read fires before the first edit its bullets could select. Stated 2026-08-20 (CFG-0158): *once per project* outlives a run, so a run could satisfy the rule by believing an earlier one did it and carry zero coverage from this file. Said plainly
because the file used to claim a keying it did not implement, and a reader who
believed it went looking for an anchor that was never there. It is a lookup,
not a checklist.

**Nothing verifies that the read happened, or that it happened whole.** A
skimmed section and a full read produce identical output, and a per-edit
navigation looks exactly like a per-project read — the skill's own three
silences, one layer up. **Nor does anything record which bullets a run
applied** — the lookup leaves no trace. Recorded rather than dropped, and it matters more here
than for an ordinary budget: this file's stated reason for having no per-row
keying is that it *is* read whole.

---

## The class with no compiler: string-coupled references

A string literal that *names something else* is a reference the toolchain
cannot check. Rename the thing, and the string keeps compiling, keeps passing
type checks, and fails at runtime — usually silently, usually in the one path
nobody exercised.

This is the highest-yield row in the whole skill. **Calibration, not a check**
— the file is read whole, so the claim selects nothing. Every one of these is
`workspace_search` on the literal, `files_only:true` first — **and only where the literal is distinctive**, which is judgement with no determinate output. A translation id of `"Save"` or a key named `"id"` makes the search unrunnable exactly as a bare small integer does in the parent's four rows; **the check does not fire there, and the run says so** rather than reporting it clean. Added 2026-08-20 (CFG-0158): this section calls itself the highest-yield row in the skill and carried no such boundary while four sibling rows in `SKILL.md` state theirs.

| Kind | Typical form | What breaks silently |
|---|---|---|
| Qt string-based connect | `SIGNAL(valueChanged(int))` | Connection just never fires |
| Qt resource path | `":/icons/save.png"` | Blank icon |
| Qt `.ui` widget name | `ui->saveButton` | Compile error *only* if `.ui` regenerated |
| `Q_PROPERTY` / QML binding | `property: "rowCount"` | Binding silently empty |
| Settings key | `QSettings("window/geometry")`, `config["retry_limit"]` | Reads default, looks like a reset |
| Env var name | `os.environ["API_ROOT"]` | Falls back or throws at runtime |
| CLI flag | `--dry-run` in parser, README, completion, CI | Docs lie; CI passes the wrong flag |
| Route / endpoint | `@app.route("/api/v2/items")` | 404 for callers |
| Task / job name | Celery, cron, systemd unit | Job silently stops running |
| Translation id | `tr("Save")`, `gettext("Save")` | Reverts to untranslated |
| Serialisation key | JSON/YAML field, DB column | Field silently dropped on load |
| Test id / marker | `pytest.mark.slow`, ctest label | Test quietly stops being selected |

**The check:** search the *old* literal after the rename. Zero hits is the
answer you want; anything else is the work you forgot.

**Scope: the naming strings THIS EDIT wrote, renamed or deleted.** Three
shapes, and *"after the rename"* covered only the first: a rename searches the
old literal; an **addition** searches for an existing consumer already using
that name; a **deletion** searches for anything still referencing it.
Added 2026-08-19 (CFG-0151): this is the file's
self-declared highest-yield section and it carried the file's weakest boundary,
while seven sibling rules here state theirs outright.

---

## C++ / Qt

**New file**
- Added to the target's sources in `CMakeLists.txt`? A `.cpp` absent from the
  target compiles clean — it simply isn't linked, and the symbol errors point
  somewhere else entirely.
- Has `Q_OBJECT`? AUTOMOC only sees it if the file is in the target. Adding
  `Q_OBJECT` to an *existing* class needs CMake re-run, not just a rebuild —
  the classic "undefined reference to vtable" that looks like a link bug.
- Header guard / `#pragma once` present.
- Header in the target's public include set if anything outside links it.

**Changed signature**
- `find_caller` for direct calls.
- Virtual? Every override in every subclass — the compiler catches `override`
  mismatches, but not a subclass that never declared `override`. **Where the
  method name is too common to search, read each subclass of the base class
  instead** — the base name is usually distinctive. Where the base name is
  common too, this does not fire; say so.
- Overloaded signal in a `connect`? Needs `qOverload<...>(&Class::sig)`;
  otherwise it fails to compile with a message about the *address*, not the
  overload.

**Changed class**
- Gained a raw owning pointer → rule of five, or hand it a parent / smart
  pointer instead.
- Gained a member → is there a constructor initialiser list that no longer
  covers every member? `-Wreorder` / `-Wuninitialized` catch some of this,
  and only if warnings are on.

**Enum**
- New value → every `switch` over it. A `switch` with a `default:` will not
  warn. `workspace_search` the enum's type name **if it is distinctive**; a type named `Mode`, `State` or `Type` makes the search unrunnable, the row does not fire, and the run says so. The carve-out is `SKILL.md`'s own enum row and was missing here.
- `Q_ENUM`-registered? The string form is used by QML/QSettings — string-coupled
  row above applies.

**Deleted / renamed**
- `.ui` files, `.qrc` files, and QML reference by string. None of them are in
  the compile graph. Search them explicitly for the old name. Where the name
  is common (`icon`, `main`), the search cannot settle it; say so.

---

## Python

There is no compiler, so column-1 checks matter *more* here, not less.
**That is calibration, not a check** — it selects nothing and excuses nothing.

**New file**
- Exported from `__init__.py` if it's public API.
- Included by packaging (`pyproject.toml` `packages`/`include`) — a module that
  works in the source tree and vanishes in the wheel.
- New console entry point registered.

**Changed signature**
- `find_caller` on the function name — it covers C++, Python, Lua and shell,
  and returns the definition alongside the call sites. `workspace_search` is
  the fallback where the language is outside those four. **Corrected
  2026-08-22**: this said to use `workspace_search` on Python *because*
  `find_sources` returns 0 files there. That is a non-sequitur — `find_sources`
  ranks free-text topics to files and is not a call-site verb in any language,
  so its limit says nothing about this row. Measured that day: `find_caller`
  scanned 161 Python files on a real project. SKILL.md's own signature row
  selected `find_caller` throughout, so the two files disagreed and this one
  downgraded the runner to a name grep.
- Callers using `**kwargs` pass-through won't appear in a name search. Search
  the *keyword name* too. **Only where the keyword name is distinctive;
  otherwise it does not fire, and the run says so.**
- Default argument changed → every caller that relied on the old default is a
  silent behaviour change with no diff. **Which callers relied on it is
  judgement with no determinate output** — the name search finds the call sites,
  not the reliance, and by this bullet's own words no diff records it. Say which
  call sites you read and what you concluded.

**Changed data shape**
- Dataclass / pydantic / ORM field added or renamed → serialisation round-trip,
  stored fixtures, DB migration, API response schema, and any `.json` test
  golden file. None of these are type-checked. Fetching the five is mechanical; deciding
each still holds is judgement, and nothing records that the judgement
happened — **so say which artefacts you opened and what you concluded of
each.** **Scope: the fixtures,
  migrations, schemas and goldens carrying the field this edit changed**, not
  the whole tree.

**Renamed**
- `pytest` fixture → every `conftest.py` consumer, by name. **Where the
  fixture name is too common to search, `pytest --fixtures-per-test` lists each
  test's fixtures.**
- Module → any dynamic import (`importlib`, `__import__`, plugin registry,
  Django `INSTALLED_APPS`, entry-point string). Invisible to every static tool.
  **Only where the module name is distinctive; otherwise it does not fire, and
  the run says so.**

**New reference to a module**
- Check how *this file* binds the name, not how the project usually does. A
  module imported inside a function is not bound at module scope, so a call that
  is correct elsewhere is a `NameError` here. `ruff check --select F821` answers
  it in seconds — and only if the lint gate runs. **Where the gate exists and is
  misconfigured, fix it — scoped to the misconfiguration hiding THIS edit's
  check, never a general repair**, since a gate fixed beyond that outlives the
  edit and is its own piece of work (`coding.md` § 1.7). **Where the project has
  none, the fallback gate's `ruff --select F82` covers it** (`gate.md`); where
  ruff is not installed, say the check did not run rather than building one.

**Orphans**
- Unused imports and locals this change created. `ruff check --select F401,F841`
  is a two-second answer.

---

## Shell

- New script: shebang present, executable bit set, and something actually
  invokes it — a script nobody calls is dead on arrival. **The invoker limb
  does not fire on a script meant to be run by hand.** There the run reports
  that the script is run by hand, rather than reporting the limb clean.
- `set -euo pipefail` at the top of a script **this edit wrote**, unless there's
  a stated reason not to. A script this edit did not write is out of this row's
  scope — and no sweep covers it either: `shellcheck` has no check for a missing
  `set -e`, so "someone else's sweep will catch it" is not available here.
- Every expansion quoted (`"$var"`). `shellcheck` catches this one; run it.
  **It is not the script's whole gate** — it reads syntax, not the filesystem,
  so a glob matching nothing, an absent path and an uninstalled tool all pass
  clean. `SKILL.md` Phase 2 step 5 owns the gate, in `references/gate.md`: execute the script once. Its scope and
  the reversibility carve-out live there.
  Corrected 2026-08-14; this line said the opposite and a session reading the
  Shell section alone stopped at the wrong place. **`shellcheck` necessarily
  runs whole-file, so only its findings on lines this edit wrote are acted on
  here** — the same boundary `SKILL.md`'s YAML row states for `yamllint`, which
  is the exactly parallel tool.
- Flags the script parses ↔ the flags its own `usage()` prints ↔ the flags the
  README and CI actually pass. Three places, no checker. **Fires on a flag this
  edit added, renamed or removed** — never on an audit of every flag the script
  already had.

---

## CMake

- New source file listed in a target.
- New target: **an installed target** wants an install rule and a packaging
  manifest entry; **a test target** wants `add_test`/ctest registration and
  neither of the other two — one that exists but is never registered passes
  forever by not running; **an internal object or interface library** wants none
  of the three. Split by target kind 2026-08-20 (CFG-0158); with the kind
  unnamed, two readings with different pass conditions were both available —
  the defect the `option()` bullet below records having fixed.
- New `option()`: **carrying a help string in the `option()` call itself**, and
  referenced somewhere. An option nothing reads is a promise the build silently
  breaks. *Referenced* has a determinate output — grep the name, zero hits is a
  fail. The help string is the artifact *documented* now names; whether a
  project document elsewhere should also mention it is that project's own
  convention and this row does not decide it. Added 2026-08-19 (CFG-0151): with
  its object unnamed, two readings with different pass conditions were both
  available and nothing distinguished a check that was done from one that was
  not.
- Version bumped in `project(... VERSION x.y.z)` → every other version-bearing
  file (see the project's drift script, or `cut-release --bump-only`).

---

## UnrealScript

- **A `.u` package embeds its source text**, so a comment-only edit changes
  the built file. Rebuild before deploying, or a `cmp` check against the
  deployed copy reads as drift (a project, 2026-10-02).

---

## CI workflows (`.github/workflows/*.yml`)

A workflow has no compiler and no local run. Every mistake in it is discovered
by pushing, waiting for a runner, and reading a log — the slowest feedback loop
in the project. That makes the cheap local checks worth far more here than
anywhere else. **That is upkeep, not a purpose rule** — it defends the section
to a future editor and selects no check.

**Structure**
- `yamllint <file>` — it parses at all. A tab, a bad indent, or a duplicate key
  fails the whole workflow before a single step runs. **`yamllint` necessarily
  runs whole-file, so act on its findings about lines this edit wrote** — the
  boundary `shellcheck` carries two rules down. **One exception, and it is the
  reason this row exists: a duplicate key cannot be seen without seeing the line
  this edit did not write**, so a duplicate against an existing key is this
  row's.
- Duplicate keys are the quiet one: YAML keeps the *last*, so a second
  `env:` or `with:` block silently discards the first.

**The `run:` blocks are shell, and nothing lints them for you**
- `shellcheck` each `run:` block **this edit wrote** — extract it to run the
  check. *(Upkeep: keeping the script in a real file and calling it is the
  better shape, and a `run:` block long enough to need shellcheck is long enough
  to be one — but that outlives this edit, so it is a suggestion to the project
  rather than this check.)*
- A step **this edit wrote** that **pipes** needs `pipefail` to fail on the left-hand side, and the
  default `run:` shell and an explicit `shell: bash` do not carry the same
  flags. Set the shell explicitly rather than assuming which one you got —
  `cmd | tee log` reporting success is the classic green-but-broken job.

**Freshness** (`standards/dependencies.md` — CI actions are dependencies and
rot on a deprecation cadence). **Pins this edit writes are `write-code`'s;
the rest of the file is `check-dependencies`'s sweep** — `SKILL.md` § Scope,
which owns the routing on every surface, `uses:` pins included.
- Every `uses:` pinned, and pinned to a version that still exists:
  `gh api repos/<owner>/<action>/releases/latest`.
- `runs-on:` image still supported (`ubuntu-22.04` → `ubuntu-24.04`) — **and this one is answered from recall unless you check it**, which is the failure the § Version pins section below is built on. GitHub publishes the runner-image lifecycle; read it rather than remembering it, or say the image was taken on recall. Added 2026-08-20 (CFG-0158): the sibling bullet above names a determinate route and this one named none.
- A bumped action means its inputs get re-read in the same change, not later
  (`dependencies.md` § 6) — `with:` keys are renamed and removed between
  majors.

**String-coupled, and invisible to every checker** — all of these are the
catalogue's rule applied to YAML, **and they take its scope whole: a rename
searches the old value, an addition searches for an existing consumer already
using that name, a deletion searches for anything still referencing it.**
Corrected 2026-08-20 (CFG-0158); this said *after any rename*, which is the
narrower trigger the catalogue was itself corrected away from — and one of the
five bullets below, the `on: paths:` filter, fires on an addition:
- `needs: build` ↔ the job actually named `build`. Rename the job, and the
  dependent job is silently orphaned or the workflow refuses to start.
- `upload-artifact` name ↔ `download-artifact` name.
- `secrets.FOO` / `env.FOO` ↔ the secret or env actually defined. **A repository
  or organisation secret is not in the tree**, so a search finds other uses and
  never the definition — check the repository's own secret settings, or say the
  check did not run.
- `matrix.<key>` ↔ the key defined in the matrix.
- `on: paths:` filters ↔ the file you just added. A new directory outside the
  filter means the workflow never fires, and a workflow that never fires looks
  exactly like a workflow that passes.

**Permissions and referenced files.** Both of these are properties of the whole
workflow rather than of your edit, so they are **`check-code`'s sweep, not
`write-code`'s** (`SKILL.md` § Scope) — unless this edit wrote the line:
- A `permissions:` block present and minimal, rather than inheriting whatever
  the repo default grants. **Present is mechanical; minimal is judgement** — say
  what you compared it against. **It fires on a workflow file this edit
  created**: every line there is this edit's, so a missing block is this
  edit's omission.
- Every script a step calls exists at that path, and is executable.

---

## Version pins and download URLs — the recall class

The string-coupling catalogue above is about references *inside* the project.
This is the mirror class: a fact about the **outside** world, written from
memory, that no local tool can check and every local tool will pass.
**Calibration, not a check** — the *Where pins hide* list below is what makes an
edit recognisable as in scope, and this definition selects nothing.

A pin fails in two shapes, and memory cannot distinguish them:

- **The tag never existed.** Hard 404 at fetch time, in CI, after a push.
- **The tag exists but is stale.** Everything works, quietly, on an old
  version — `dependencies.md`'s failure mode, invisible until something breaks
  or a security advisory lands.

There is a third, worse shape: **the project's tagging scheme is not what you
remember.** Checked live while writing this —

```
curl -fsS https://api.github.com/repos/AppImage/appimagetool/releases/latest | jq -r .tag_name
→ continuous
```

`appimagetool` publishes a rolling `continuous` tag, not semver. A recalled pin
of `1.9.0` is not off by a version — it is the wrong *kind* of identifier, and
it looks entirely plausible in a diff.

**Where pins hide.** Examples, not a closed list — `SKILL.md`'s *wrote a
version pin* row's kind decides scope. **Finding every one across the repo is
`check-dependencies`'s sweep**; what follows tells you which of them *your edit*
just wrote (`SKILL.md` § Scope).

`Dockerfile` `FROM`; CI `uses:` and `runs-on:`; CMake `FetchContent` /
`ExternalProject` `GIT_TAG` and `URL`; `requirements.txt` / `pyproject.toml` /
`package.json` / `Cargo.toml`; any `curl`/`wget` release URL inside a build or
release script; a distro package version in an install step; a pre-commit
`rev:`; a `.gitmodules` pin; `go.mod`.

**The check — one call, before the commit**

```bash
set -o pipefail                                                        # keep gh's and curl's status through the pipes
gh api repos/<owner>/<repo>/releases/latest --jq .tag_name             # the CURRENT release
gh api repos/<owner>/<repo>/releases --jq '.[].tag_name' | head        # release tags; a tag with no release is not listed
# NB `.[0]` of /releases is the newest by DATE — prereleases and drafts included.
# Measured 2026-08-22 on neovim/neovim: .[0] = "nightly" (prerelease), latest = "v0.12.4".
curl -fsS https://api.github.com/repos/<owner>/<repo>/releases/latest \
  | jq -r .tag_name                                                    # unauthenticated fallback
curl -fsI <download-url>                                               # any non-GitHub URL
```

`gh` needs auth; the `curl` form does not, so it works in a container or on a
machine where `gh` isn't logged in. **Naming the substitute route is upkeep, not
a purpose rule** — the prohibition traces; the block above already annotates the
fallback.

**Why this row earns its place:** the check costs one API call and a second of
wall time. The alternative is a commit, a push, a runner, a failed job, a log
read and a failure email — and then the same fix you would have made anyway.
It is the widest cost gap in the whole table. **That argument is upkeep, not a
purpose rule** — it defends the row to a future editor and selects no step.

---

## The target is not your machine

Three failures with one spine: **the environment you are standing in is not the
environment the code runs in.** None is visible to `shellcheck`, `ruff`, or any
linter — they are all properties of a filesystem and a distro that aren't in
front of you. All three are answered the same way: run it in the target —
**except the naming half of the third, which the distro's own HTTP metadata
answers in one request and no container answers faster.** *(Cost: both routes
return the same naming answer — the label § Named packages already carries.)* § Named packages
below states that route; the container comes back when the question is about
**behaviour** rather than naming. Added 2026-08-19 (CFG-0151); the spine stated
no exception while its own subsection supplied one.

Measured on this machine 2026-08-14: **SELinux enforcing, podman 6.0.2
rootless, docker not installed.** So the local runtime here is
rootless-podman-under-SELinux while a typical CI runner is rootful docker on
Ubuntu. That gap is permanent, not incidental to one script — assume it applies
to every container thing built here.

### Bind mounts and container runtimes

"Works in rootful docker CI" and "works in rootless podman locally" are
independent claims. **That restates this section's own spine and is calibration,
not a check** — the differences below and the closing check fire either way.
Each of these differs between them:

- **SELinux relabeling.** A bind mount the container cannot read gives
  permission-denied on a file that is plainly world-readable on the host. The
  targeted fix is a relabel flag on the mount — `-v /src:/src:ro,Z` (private) or
  `:z` (shared). `--security-opt label=disable` also clears it, but it disables
  labelling for the whole container rather than fixing the one mount.
- **UID mapping.** Rootless podman maps your host UID to root *inside* the
  container, so files the container writes land on the host owned by a
  subordinate UID. `--userns=keep-id` makes the container see your real UID —
  which is usually what a bind-mounted build wants, and never what CI needed.
- **Root inside the container.** `apt-get` requires root, which is directly at
  odds with running the container `--user` as yourself to keep file ownership
  sane. Pick one per step; they cannot both hold.
- **`:ro` mounts** are a *constraint*, not a safety net — see the next
  subsection for what trips over them.

The check is not a flag you memorise, it is one command: run the real script in
the real runtime, `podman run --rm …`, before wiring it into CI.

Its scope and the reversibility carve-out: `references/gate.md` § A script or a
generator.
Added 2026-08-19 (CFG-0151) — `references/gate.md`, read at `SKILL.md` Phase 2 step 5, carries the
reversibility carve-out and says outright that it is *"keyed to the target
environment, which does not reach a destructive script"*, so that carve-out
distinguished itself from this rule rather than covering it.

### Build tools write into the source tree

**Scope: reached from `SKILL.md`'s *targeted an environment that is not this
machine* row** — a target's read-only or foreign mount. It does not fire on
this machine's own trees.

Most build and install tooling writes into the directory it is pointed at, and
this is invisible until that directory is read-only or not yours:

| Tool | What it drops in-source |
|---|---|
| `pip install <dir>` | `*.egg-info/` |
| Python, any import | `__pycache__/` |
| in-source `make` / `cmake` | `*.o`, `CMakeCache.txt`, `CMakeFiles/` |
| `npm install` | `node_modules/`, lockfile rewrites |
| `pytest` | `.pytest_cache/` |

Against a `:ro` mount every one of these fails, usually with an error naming the
artifact rather than the mount, which sends you debugging the wrong thing.

**The check:** before pointing a build tool at a directory you do not own or
have mounted `:ro`, ask whether it writes there — and answer it by running it
against a read-only copy, not by reasoning about it. **The fix** is almost
always to copy the source into the container, or to point the tool at an
out-of-tree output directory, rather than to loosen the mount. **Which of the
three fits is judgement** — say which you took.

### Named packages, libraries and binaries

Your dev box is the wrong reference. A package list assembled on Tumbleweed and
built on `ubuntu:22.04` will differ, and the differences are exactly the
ones you cannot see: an older upstream may not have split out the sub-library
you are linking, may name the `-dev` package differently, or may not carry it
at all.

The reference is the **minimum supported target** — the container base image or
oldest supported distro — not the newest machine you own.

**Ask the repository, not a container.** Spinning up a base image to run
`apt-cache policy` costs an image pull and a package-index refresh. **The
preference between the two routes is a cost rule** — both answer the naming
question, so the implementation is exactly as clean either way; the endpoint
table below and its four traps are not part of that label. One question the
container route cannot answer at all is which of a distro's branches are
currently live. Every major
distro publishes its package metadata over HTTP, which answers naming, version,
contents and install paths in one request and needs nothing installed. **The
table below answers for Fedora and openSUSE only.** For any other target —
Debian and Ubuntu included, which is what the fallback command runs — this route
has no endpoint here, and the naming question goes to that distro's own metadata
service or, failing one, to the container. Stated 2026-08-20 (CFG-0158); the
claim was about every major distro and the table covered two. Verified
2026-07-30, all of these:

| Question | Request |
|---|---|
| does this Fedora package exist, at what version | `curl -fsS https://mdapi.fedoraproject.org/f43/pkg/<name>` |
| what files does it install (headers, `.so`, cmake configs) | `.../f43/files/<name>` |
| which binary packages come from a source package | `.../f43/srcpkg/<srcname>` |
| what pulls this in | `.../f43/requires/<name>` |
| which Fedora branches are live | `.../branches` |
| does openSUSE Factory carry this binary | `curl -fsS 'https://api.opensuse.org/public/build/openSUSE:Factory/standard/x86_64/_repository?binary=<name>'` |

Four traps, each of which returns something that reads like an answer:

- **A dead Fedora branch is a 400, not an empty result.** `f42` returns
  `400: Bad Request` — identical to a misspelled package name. Query
  `/branches` first; it is currently `f43`, `f44`, `rawhide`, plus `epel*`.
- **OBS answers a miss with HTTP 200 and an echo of your query.** A hit is
  `<binary filename="zlib-devel.rpm" size="123502" mtime="…"/>`; a miss is
  `<binary filename="zlib-devel" size="0"/>` — your string back, no `.rpm`, size
  zero. Check for the `.rpm` suffix and a non-zero size, never the status code.
- **OBS lists what a project *builds*, not what its distro *ships*.** Leap
  inherits most of itself from SLE, so `openSUSE:Leap:15.6/standard/x86_64` holds
  679 binaries and does not contain `bash`. Factory ≈ all of Tumbleweed and is
  the reliable one; on Leap a size-0 answer is not evidence the distro lacks the
  package. Confirm what a project's repo actually covers before reading its
  silence as absence.
- `mdapi`'s `/provides/` route is documented on its index page but returns 400
  for every form tried, including exact provide strings taken from its own `pkg`
  output. Reverse lookup ("which package owns this header") has no working
  endpoint here — get it from `/files/<name>` on the packages you suspect.

Fall back to the container when the question is about **behaviour** rather than
naming — whether a version's ABI matches, whether a tool is on `PATH`:

```bash
podman run --rm ubuntu:22.04 sh -c 'apt-get update -qq && apt-cache policy <pkg>'
```

This is the environment-side sibling of *Version pins and download URLs* above:
that section covers facts about upstream projects, this one facts about the
machine the code lands on. Both are recall failures; both cost a CI round-trip. **That pairing is upkeep,
not a purpose rule** — it places the section for a reader and selects no check.

### Resolution is not portability

Dependencies resolving on the target proves the **package names** are right. It
says nothing about your own source, which can still assume a layout only your
box has — an include path, a library location, a header a different distro
splits or nests elsewhere. Measured 2026-07-30: names resolved, `configure`
passed on Fedora, and the build then failed 125 files in on a source-level
assumption.

The failure lands late and reads as unrelated, because everything up to it went
green. **Say which paths you read and what you concluded of each** — the grep is
mechanical, deciding whether a found include is an assumption only this
machine satisfies is not, and nothing else records that the reading
happened. **When you have just proved the names resolve, grep the includes and hardcoded
paths this edit wrote** — that is the half resolution cannot see. `files/<name>`
above tells you where the target actually installs things, so the check is one
more request, not a build.

### Unit-testing conditional logic in a macro language

The *linter cannot see the target* trap has an analogue wherever the build file
is written in a macro language the host also implements: **the host's macros
expand even in the parts of the file you are not testing.** Simulating another
distro by flipping one macro produces an error from the host's own macro set,
pointing at a line you did not write.

Verified 2026-07-30 on rpm 4.20.1. `rpmspec --undefine suse_version -P t.spec`
on a 26-line spec gives:

```
error: parse error in expression:  %suse_version <= 1500
error: t.spec:19: bad %if condition:  %suse_version <= 1500
```

Line 19 is `%cmake` — openSUSE's own `%cmake` macro tests `suse_version`
internally, so undefining it breaks the macro rather than the spec. The error
names your file and is not about your file.

**The fix is to cut the host's macros out of scope.** **Scope: the conditional
branches this edit wrote or changed**, not an audit of every branch in the spec. Strip the spec to its
preamble — everything up to `%description`, which is where the conditional
`BuildRequires` live anyway — and expand that under each distro's macro set:

```bash
sed -n '1,/^%description/p' foo.spec > /tmp/pre.spec
rpmspec --undefine suse_version --define 'fedora 43' -P /tmp/pre.spec | grep -i buildrequires
rpmspec --define 'suse_version 1600'                 -P /tmp/pre.spec | grep -i buildrequires
```

Each branch is then checked in about a second, with no container and no build.
The shape generalises: **isolate the fragment whose conditionals you are
testing, so the host's implementation of the surrounding macros never runs.**
It tests the branching only — pair it with the metadata queries above, which
tell you whether the names each branch selects actually exist.

---

## Source-scrape tests: why position matters

A test that reads source *text* rather than running code usually anchors a byte
window on the **first textual mention** of some symbol, then asserts over what
follows. That makes it sensitive to position in a way no other test is: adding
a mention **earlier in the file** — a comment naming the function, a doc block,
a new call — moves the window's *origin*, sliding it off the body it was meant
to cover.

The break then surfaces arbitrarily far from the edit and reads as unrelated,
because the assertion that fails names symbols the change never touched.

Measured 2026-07-28: a comment inserted 3,000 lines above
`setupClaudeMcpProviders()` moved an 80 KiB window off that function and
reddened three rows naming `roadmap_query` / `tab_list` / `get_text` — none of
which the change went near.

Two consequences worth carrying:

- The **repair** is `references/gate-reds.md`'s rule: re-anchor the window,
  never relax the assertion. An assertion loosened to accommodate a slid
  window stops testing anything.
- The **message** should name what the test actually searched for, so the next
  reader sees "looked for X between offsets A and B" rather than a bare
  mismatch. **Upkeep, not a purpose rule.** A bare
  mismatch costs the next reader a debugging session; it costs this edit
  nothing.

### The deliberate case: adding to a region something else extracts

The same machinery has a second failure mode with the opposite shape. Where the
window is not a test but an **extractor** — a harness that lifts a marked region
out of one file and re-emits it into another (an `EXTRACTED` block, a generated
binding, a docs include) — adding a declaration inside that region is a thing
you meant to do. And it half-works on its own.

The extraction is automatic, so the new declaration arrives at the far end. What
does **not** arrive is whatever the harness hands on *around* the extracted text
— a `return {…}` list, an `__all__`, an export block, a registry of names. That
list is hand-written one level up from the region, shares no token with your
edit, and is not inside the window, so nothing points at it: the build is green,
the extraction is correct, and the new symbol is simply absent downstream.

Reported 2026-08-06 by a session that caught it only because the spec enumerated
both places. The check is one read: **open the extractor and confirm what it
re-exports, not just what it extracts.**

---

## Watching an assertion fail once — use the project's break switch

An assertion is only proven by seeing it go red on purpose, and the tempting
mechanism is to hand-roll it: copy the file aside, patch in the breakage, run,
copy it back. **That leaves the tree mutated for the whole window, and if the
run dies mid-way it stays mutated** — reported 2026-08-04 by a session whose
restore run hit a transient DNS failure and read as a real breakage until it was
re-run. The scaffolding also gets reinvented every session, differently each
time.

**The red has to be for the reason you intended, and the exit code does not say
so.** Read the failure message. **That read is judgement with no determinate
output** — say what it showed. A pass proves nothing on its own either: an
assertion loose enough to match a substring the old output happened to contain
goes green against the unfixed code, and that is indistinguishable from a fix
already being in. Name the string or value the assertion is really keying on
before you trust either colour. Reported 2026-08-19.

**Look for the project's own switch first.** A suite that needs this regularly
tends to grow one — a `--break <name>` flag on the harness that injects a named
failure for one run and leaves the source untouched (a live example, in
another project on this machine: `verify_page.py --break <name>`). Grep the test harness for `break`, `inject`,
`fault` or `simulate` before building anything. Where one exists it is the
mechanism. Where none does, prefer breaking the *input* to the assertion over
breaking the source — a fixture value, an env var, a temp copy of the data.
Patch source only as the last resort, in the smallest window you can.
**That ordering is a disposition, not a check** — nobody outside the run can
tell a window that was as small as possible from one that was not. **Say which
mechanism you took**, which is the obligation the two rules either side of this
one already impose. Restore
it in the same command — `patch; test; rc=$?; restore; exit $rc`, or
`( trap '<restore>' EXIT; patch && test )` — never a bare `&&` chain: the break
exists to make the run fail, and `&&` skips the restore on exactly that run.

**On a compiled project, rebuild the TEST target before the break and prove the
break landed.** Two ways a hand-rolled switch comes back green having proved
nothing. The binary you ran was built before your patch — `make` on the default
target builds the application and not the tests on plenty of projects — so the
run never saw the breakage. Or the patch matched nothing and left the file
untouched. So name the test target in the build command, and check the file
actually changed before reading the colour. **`mutation_probe` gives you the
second guarantee and not the first, and only where it applies**: it refuses a
mutation that changed nothing. **It is NOT ctest-only** — its `test_command` is an
argv array, so `["pytest", "-k", "…"]` or any other runner works, and a Makefile
or hand-rolled project gets that second guarantee too. Corrected 2026-09-26
against the verb's own schema; this said ctest-only, which `SKILL.md`'s
language-agnostic statement already contradicted. Reported 2026-08-25 from a live run — `make
-j8` built the engine, the mutation came back green over a stale test binary,
and read as a broken assertion. **Scope: a project whose tests are compiled.**
An interpreted suite reads the patched file on the next run and only owes the
did-it-change check — **and says it ran**, the same say-so the compiled branch's
*prove the break landed* carries.

A project that has none of this and needs the check often would benefit from
the flag — but **building it is out of scope here** (`SKILL.md` § Scope). Say
the assertion was not watched to fail and why. **Filing the switch as its own
item, if it is worth having, is upkeep** — it outlives this edit and changes no
line of it, and the say-so before it is the deliverable.

---

## Growing this file

When the same class of breakage is caught twice, it stops being a finding and
becomes a row here. **This traces**: when this run catches the second
instance, adding the row is how this run closes the class. A check that costs a grep runs every time; a check that
costs a review pass runs when someone remembers. Convert one into the other
whenever the chance appears — that conversion is what makes the tenth task in a
project cheaper than the first. **Forbidden on a class caught only once, and
forbidden inside the edit loop** — a row added while passing through is the
change nobody asked for (`coding.md` § 1.7). It is its own piece of work,
once the fix lands. **This file lives in `<pack>/`**: a run in any other
session sends the class to the `claude-config` session (`CLAUDE.md` rule 18a)
rather than editing it. A project's code-pair list grows by this rule too
(`code-pairs.md` § The growth rule).

**Nothing records the first occurrence, so "caught twice" rests on
cross-session recall that nothing captures.** A class that is not yet a row
carries no provenance anywhere, and nobody outside the run can check the count.
Kept on that footing: a row added on a miscounted second occurrence costs one
grep, and the rule's whole value is that it fires at all. Added 2026-08-19
(CFG-0151).
