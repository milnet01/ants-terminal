# Publishing Ants Terminal on the openSUSE Build Service (OBS)

OBS builds the RPM on openSUSE's servers and hosts a repository, so anyone can
`zypper install ants-terminal` and get updates automatically. You need a free
[build.opensuse.org](https://build.opensuse.org) account.

**Where it lives:** `home:milnet:ants-terminal` — its own sub-project, the same
shape finbreak uses (`home:milnet:finbreak`). That matters: each project owns its
own list of distributions, so adding a distro here cannot disturb OneUp
(`home:milnet`) or finbreak.

> Account note: the OBS project is under **`milnet`** (your OBS username), while
> the source is under **`milnet01`** on GitHub. Different accounts, on purpose.

## How the source gets there

You never upload a tarball. `_service` tells OBS to do it:

1. **`obs_scm`** runs on OBS's servers (they have network) and clones the tag
   pinned in `_service`.
2. **`tar` / `recompress`** run *inside the build VM* at build time, packing
   that clone into the tarball `Source0` expects.

The version is the fiddly part. The spec's `Version:` field tracks
`CMakeLists.txt`, which between a version bump and its release names a version
that has no tag yet. Left alone it would point at a tag that doesn't exist.
`obs-submit.sh` overwrites it from the pinned tag as it copies the spec, so the
version is never typed by hand and can't drift.

This used to be a third build-time service, `set_version`. It was moved into
`obs-submit.sh` by **ANTS-3731**, because a build-time service is a *build
dependency* that has to exist in every target repo — and that one doesn't exist
for Mageia, which blocked the whole distro over a single rewritten line. Doing
it at submit time removes that dependency from every target. The tag is still
the only source of truth; the script just applies it earlier.

## The three scripts

| Script | When | What it does |
|---|---|---|
| `obs-setup.sh` | Once, or when changing distros | Creates/updates the project + package. **This is where the distro list lives.** |
| `obs-submit.sh` | Every release | Copies the recipe + spec into an `osc` checkout and commits, which triggers a rebuild. With `--staging <sha> <version>` it sends a commit to the staging project instead. |
| `obs-status.sh` | After submitting | Waits until every distro has built the revision just submitted, then prints how each ended and the tail of any failing log. |

Each takes overrides via environment variables (`OBS_PROJECT`, `OBS_PACKAGE`, …)
and needs `osc` installed and logged in — run any `osc` command once and enter
your password.

The spec itself is **not** kept here. It lives at
`packaging/opensuse/ants-terminal.spec` — one file, also usable with plain
`rpmbuild`. `obs-submit.sh` copies it at submit time, which is what stops an
OBS-only copy quietly drifting from the repo's.

## Releasing a new version

`packaging/release.sh release --push` does all of it. The release commit
points `_service`'s `<revision>` at the new tag. After the tag is pushed the
script runs `obs-submit.sh`, then `obs-status.sh`.

If that submit fails, the release still stands. Run `obs-submit.sh` and then
`obs-status.sh` by hand.

`obs-submit.sh` refuses to run if the tag it's pinned to doesn't exist yet —
otherwise the build fails at source fetch, which is an unpleasant thing to
diagnose from a build log.

## Testing the builds before a release

`home:milnet:ants-terminal-staging` is a second project with the same distro
list and publishing switched off, so nothing it builds is offered to anyone.
`release.sh` builds the commit it is about to tag there first, and creates the
tag only when every distro is green and ran the test suite:

```
packaging/obs/obs-submit.sh --staging <commit-sha> <version>
OBS_PROJECT=home:milnet:ants-terminal-staging packaging/obs/obs-status.sh --require-tests
```

The commit must be on GitHub first, because OBS clones it from there. No tag
is needed: the staging recipe names the commit, and the version is given as
written. How the project was created is recorded on roadmap item ANTS-5305.

`obs-status.sh` reads each repository's job history, not its status word. A
status word says what state a repository is in, not which revision that state
is about, so right after a submit every repository still reads "succeeded".

## How the targets differ

Look here first when a build fails on one distro only. Each row comes from the
spec, `obs-setup.sh` or a release note named in it.

| | openSUSE Tumbleweed and Leap 16.0 | Fedora 44 | Mageia 10 |
|---|---|---|---|
| Build driver | make | Ninja | make |
| SQLite driver package | `qt6-sql-sqlite`, named in the spec | inside `qt6-qtbase` | already in the build root |
| Test font | `liberation-fonts` | none named | `fonts-ttf-liberation` |
| Debuginfo flag | on | on | off |
| `MALLOC_PERTURB_` | set | not set | not set |

- **SQLite:** Mageia's build lowercases accented letters; most others do not
  (ANTS-5304).
- **`MALLOC_PERTURB_`:** openSUSE's `aaa_base-malloccheck` sets it, so glibc
  overwrites each block it allocates or frees. That finds memory bugs, and
  makes a test that grows a large string slowly run out of time. To see it
  here, run the test with `MALLOC_PERTURB_=69`. `tests/_support/heapfill.h`
  turns the fill off for one test (ANTS-6915).
- **Locale:** `%check` sets `LC_ALL=C.UTF-8` on every target, because a build
  root usually has none (ANTS-3792).
- **ctest summary:** newer releases print `100% tests passed out of N`, without
  the failed count (ANTS-4996). `obs-status.sh` matches both forms.
- **Qt and CMake versions:** the spec asks only for Qt 6.2 and CMake 3.20 or
  newer. The version each target has is in its build log, not in this repo.

## Adding a distribution

Add a `<repository>` block in `obs-setup.sh` and re-run it. Finding out whether a
distro *can* work is free: an unresolvable repository reports the exact missing
package immediately, without consuming any build time. Read that message rather
than guessing — `osc api /build/<prj>/<repo>/x86_64/<pkg>/_status` prints it.

**Currently building:** openSUSE Tumbleweed, openSUSE Leap 16.0, Fedora 44,
Mageia 10.

The spec carries `%if` arms for every package name that differs between distros
(**ANTS-3727**), so a new RPM target should resolve without touching it. What
actually differed, in case another distro needs an arm:

| | openSUSE | Fedora |
|---|---|---|
| Ninja | `ninja` | `ninja-build` |
| Lua | `pkgconfig(lua5.4)` | `pkgconfig(lua) >= 5.4` |
| AppStream validator | `appstream-glib` | *(openSUSE only — three names, and the spec never invokes it)* |
| Man page suffix | `%{?ext_man}` | *(undefined — the spec globs `.1*` instead)* |

`cmake(LayerShellQt)`, `cmake(Qt6*)` and `cmake(GTest)` needed no arms: rpm's
dependency generators produce those on both distros. Wayland Quake-mode is
nonetheless behind `%bcond_without layershell`, so a distro that ships no
layer-shell package builds with `--without layershell` and loses one feature
instead of failing to resolve.

See the
[cross-distribution howto](https://en.opensuse.org/openSUSE:Build_Service_cross_distribution_howto).

### The trap that is *not* in the spec

Two of the three failures hit while adding Fedora and Mageia came from
`_service`, not from `BuildRequires` — its services run `mode="buildtime"`,
which makes them build *dependencies* that must exist in the target repo:

- **Fedora** failed with `have choice for wget ... wget1-wget wget2-wget`. Fedora
  has no bare `wget`; both are shims that provide it. Fixed with a `Prefer:` line
  in the project config, which `obs-setup.sh` now writes.
- **Mageia** failed with `nothing provides obs-service-set_version`. That could
  not be fixed where it broke: `openSUSE:Tools` cannot build that service for
  Mageia at all (*its own* build there is unresolvable, "nothing provides
  python3-base"). **ANTS-3731** removed the dependency instead of chasing it —
  see "How the source gets there" above.

**Where a distro gets those services differs per distro, and it decides whether
you need a second `<path>`.** This is the non-obvious part, and it cost a second
round trip:

| | ships `obs-service-*` in its own base repo? | needs `openSUSE:Tools` path? |
|---|---|---|
| openSUSE Tumbleweed / Leap | yes | no |
| Fedora 44 | yes — the whole set, incl. `set_version` | no |
| Mageia 10 | **none at all** | **yes** |

So Mageia needed *both* halves: ANTS-3731 to stop needing `set_version` (which
`openSUSE:Tools` can't build for Mageia), and a fallback
`<path project="openSUSE:Tools" repository="Mageia_10"/>` to supply `tar` and
`recompress` (which it can). Keep the distro's own path **first** so its
packages win; `openSUSE:Tools` only carries OBS tooling, so it shadows little.

Checking whether a service exists for a target: read the **binary list**, not
the build status. `obs-service-tar` reports `code="unknown"` for every target
including ones that work, because it is a subpackage of `obs-service-obs_scm`
and has no build record under its own name. What settles it is

```
curl -s https://api.opensuse.org/public/build/<project>/<repo>/x86_64/_repository \
  | grep -o 'filename="obs-service-[^"]*"'
```

Run it against the distro's own base repo (`Fedora:44/standard`,
`Mageia:10/standard`) *and* against `openSUSE:Tools/<repo>` — the first tells
you whether you need the extra path, the second whether it would even help.

The lesson generalises: when a new target goes unresolvable, check whether the
missing package is one of ours or one of OBS's own services.

**Debian and Ubuntu are a bigger job.** OBS cannot build a `.deb` from a `.spec`;
it needs `debian.control` and `debian.rules` alongside it, which OBS's
`debtransform` turns into a source package. The repo has a `packaging/debian/`
tree already, but wiring it up is real work, not a checkbox — finbreak does this
with a committed `debian.obscpio`.

## Rebuilds on a tag push

OBS re-runs the package's services when a tag is pushed, via
`.obs/workflows.yml`. That file records it as live since 2026-07-29. It needs
credentials only you can create. The exact flow, from the OBS
[SCM/CI integration guide](https://openbuildservice.org/help/manuals/obs-user-guide/cha.obs.scm_ci_workflow_integration.html):

1. Create a GitHub personal access token — OBS uses it to report build status
   back onto commits. (This is the token OneUp needed.)
2. On OBS, mint a workflow token that wraps it:
   `osc token --create --operation workflow --scm-token <github-pat>`
   It returns a numeric **ID** and a **secret**; both are needed next.
3. In the GitHub repo, add a webhook under Settings → Webhooks:
   - Payload URL: `https://build.opensuse.org/trigger/workflow?id=<TOKEN_ID>`
   - Content type: `application/json`
   - Secret: the token secret from step 2
   - Events: Pushes (and Pull requests, if you want PR builds)
4. Commit `.obs/workflows.yml` with a `trigger_services` step filtered on
   `event: tag_push`.

One trap worth knowing before enabling it: `trigger_services` re-runs the
**existing** `_service`, which clones whatever `<revision>` that file pins. So a
tag push only rebuilds the right version if `_service` was updated to that tag
in the same push. Pushing a tag by hand without bumping `<revision>` silently
rebuilds the previous release.

The re-run also adds a package revision of its own. When that lands while
`obs-submit.sh` is committing, the commit is refused as out of date, so the
script updates its checkout and tries again.

## Once it's green

One published repository per target, all under the same base:

```
https://download.opensuse.org/repositories/home:/milnet:/ants-terminal/openSUSE_Tumbleweed/
https://download.opensuse.org/repositories/home:/milnet:/ants-terminal/openSUSE_Leap_16.0/
https://download.opensuse.org/repositories/home:/milnet:/ants-terminal/Fedora_44/
```

The OBS package page carries ready-made install instructions per distro, which
is the link worth giving users rather than these raw paths:

```
https://software.opensuse.org/download.html?project=home:milnet:ants-terminal&package=ants-terminal
```
