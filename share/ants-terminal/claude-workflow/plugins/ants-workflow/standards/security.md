<!-- ants-security-standard: 1 -->
# Security Standard — v1

**Rule history: [`docs/history/security.md`](../docs/history/security.md).**

**Status:** v1 (2026-08-08).
**Applies to:** every project, at every stage — not only the code.

**Purpose: so that a project's trust boundaries are known, defended, and
provable.**

Every rule here traces to that sentence. A rule that hardens something
which is not a boundary does not belong. Nor does one nothing could ever
catch — but **"checked" includes checked by a person.** The rules marked
*nothing mechanical* below are real rules with no tool behind them, and
the table says which they are.

Security is not a coding topic. Most of what follows happens outside a
source file — in the repo, the release, the config, the dependency
manifest, the log stream. That is why it is a standard of its own rather
than a section of `coding.md`.

---

## 1. Start with the boundaries, not a checklist

A **trust boundary** is any point where data or control crosses from a
less-trusted context into a more-trusted one. **Control is not the test**
— a component you wrote, a file your app itself created, a server you
run: each can still be impersonated, corrupted or compromised, which is
why §5 takes every response through §3 and §10 calls internal a boundary
rather than an exemption.

**A declared trusted context does not remove a crossing from the list.**
*The machine the app runs on is trusted* is a sentence almost every local
application writes, and read as scoping it deletes the filesystem and
deserialisation boundaries outright — which is §10's exemption under
another name. What a project may legitimately do is state what it does
**not** defend against, naming it: an attacker already holding the user's
account, a tampered kernel. The crossing stays listed either way, and the
exclusion is what decides how hard the check at it has to work. Naming
the exclusion is the whole of the difference, because a whole context
declared trusted tells a reader nothing about what was given up.

**Walk the table row by row. Against every row you skip, write *none,
because …* and name what you ran or read** — *none, because a grep for an
elevation call over `src/` is empty* is checkable; *none, because neither
goes through a shell* is a guess in the same shape, and one project's first
draft of exactly that was refuted by reading its own installer. **Where a
crossing is checked inside another row's entry, *covered under \<row\>* is
the answer** — a second entry would be a second copy, which
`documentation.md` § 2.1 forbids. The table is illustrative, so an omission is otherwise
invisible: a conformer can match every row they wrote and still have left
out their largest input surface. A skipped row with a reason is checkable
by a reader; a missing row is not. Reported 2026-09-26 by a project whose
localhost HTTP server and whose signed self-update — network, dependency
and privilege at once — appeared in no row.

Name yours before
defending anything: a checklist applied to a system whose boundaries
nobody wrote down defends the wrong places thoroughly.

Common ones:

| Boundary | Crossing |
|---|---|
| **User input** | anything typed, pasted, dropped or uploaded |
| **Filesystem** | paths supplied by the user, files written by the app |
| **Process** | arguments handed to an external command |
| **Network** | anything received over a socket, from any host, localhost included |
| **Deserialisation** | JSON, YAML, pickle, saved state read back |
| **Privilege** | any point where the app gains or drops rights |
| **Dependency** | third-party code executing inside your process |

Projects that wrote their own security standard before this one existed
organised around boundaries rather than vulnerability classes, and did so
independently of each other. That convergence is why this section is
first.

**Write the project's boundary list into its `SECURITY.md` where it ships
one, and into its `CLAUDE.md` otherwise.** Those are one condition, not
two to reconcile: `documentation.md` § 5.3 keeps that file for a project
accepting external reports, and the scaffold deletes it on the same test.
A boundary nobody has named is a boundary nobody is defending.

**Each boundary names what crosses and what is checked at the crossing.**
That is a floor, not a length limit — a paragraph each, with the check's
measurement, is this list done well. A list of vulnerability *classes* is
not this list however complete: injection, XSS and path traversal name
what goes wrong, never where the crossing is, so nobody can tell which
was considered at which entry point. Keep both if you like; only the
boundary list discharges this section.

**A pointer satisfies it where it names the file AND the section holding
the list.** Where the list already lives somewhere the project owns, the
home says so by path rather than carrying a second copy —
`documentation.md` § 2.1 forbids the second copy, and it is the one that
goes stale. **The section is not a detail**: a home naming the right file
and the wrong section sends its reviewer to a scope list or an invariant
list and passes on the mention, which is the failure the pointer was
allowed to prevent. A home mentioning boundaries and naming nothing
satisfies neither test.

**A check may be given as a cross-reference to where it is stated.** One
entry reading *parsed defensively (§ 3)* names its check; the rule is
that a reader can reach it, never that it is restated here. A reference
that resolves to the wrong section names nothing, on the same ground as
the paragraph above.

**A file the project did not author is not "its".** A fork carries
upstream's `SECURITY.md`: those boundaries and that report channel are
upstream's, editing it makes the next re-sync conflict, and a fork-only
list written there leaks into a file meant to go back upstream. A fork's
list goes where its own documents live — its `CLAUDE.md`, or the
fork-owned area that file names. Upstream's `SECURITY.md` is left alone,
the scaffold's delete instruction reaching only a copy the project owns.

**A project with no trust boundary records that instead, in one line, in
whichever home the rule above names** — its `SECURITY.md` where it ships one,
its `CLAUDE.md` otherwise. Routing the line to `CLAUDE.md` unconditionally
left a report-accepting project with no boundaries holding the scaffold's
empty section, which this section calls insufficient, while its record sat
in a file the reviewer was not sent to. That is a narrow case, and narrower than it reads: a
tool reading back a file it wrote earlier is still crossing the filesystem
and deserialisation boundaries this section's own table lists, because
control is not the test. It applies to a tool that persists nothing, takes
no input, **and links no third-party code** — the table's Dependency row is
a crossing too, and leaving it out let a tool importing one library record
itself as having no boundary. Anything else has boundaries and names them. The `CLAUDE.md` home
is named because a project accepting no external reports ships no
`SECURITY.md` — the skeleton tells it to delete that file, on the same
condition `documentation.md` § 5.3 sets — so the line has nowhere else
to go. That
sentence satisfies this section; an empty boundary section does not,
because it reads as a list nobody filled in.

## 2. Secrets

- **Never in the repository.** Not in source, not in config, not in a
  test fixture, not in a comment, and not in a commit message — a
  message is as public as the tree and is not edited by removing the
  file. `.env` is gitignored before the first secret enters it, never
  after.
- **A secret that reached git history is compromised**, and removing the
  file does not remove it. Rotate the credential; treat rewriting
  history as cleanup, not as remediation.
- **Restrictive permissions** on anything holding a token, key or
  credential — owner-only.
- **Not in CI logs.** Use the platform's secret store, and confirm the
  masking works rather than assuming it does.
- **Not on a command line.** Process arguments are readable by other
  users on the same host. Use an environment variable, a file, or
  standard input.
- **Not in a transcript.** A session's environment can hold tokens, and
  command output leaves the machine. `env | grep GITHUB_` printed a
  personal access token (a project, 2026-10-31). List names only, with
  `compgen -e`. `hooks/env-dump-guard.sh` stops the common listing forms;
  it does not see `echo $NAME`.
- **A scanner match that is not a secret is excused by its fingerprint,
  never by a wider rule.** A published test password, a key header quoted
  as text: list each finding's exact fingerprint in `.gitleaksignore`,
  and commit that file. Never allow a whole path or a whole rule — that
  also admits the real secret added there later.
  - **List the form each scan this project runs produces.** A history
    scan (`gitleaks git`) writes `<commit>:<file>:<rule>:<line>`. A
    working-tree scan (`gitleaks dir`) writes `<file>:<rule>:<line>`. One
    form does not excuse the other scan's match.
  - **In a file that is still edited, use an inline `gitleaks:allow`
    comment on the matched line, where the file's syntax allows a
    comment.** It moves with the line. It excuses every rule on that
    line, where a fingerprint excuses one. A file with no comment syntax,
    such as a JSON fixture, keeps the fingerprint. A fingerprint suits a
    frozen fixture. **A comment cannot reach history**: where a history
    scan runs and the match is already in old commits, those commits
    still need their fingerprints or an exact-content allow.
  - **A content allowlist is a wider rule unless it cannot match a
    secret.** An exact public identifier qualifies, such as
    `shiboken6.isValid`. A pattern that could match a real key does not.
  - **Scan scope is not an excuse.** Excluding a tree that is not project
    source narrows where the scan looks, and is allowed with a comment
    saying so: a virtualenv, build output, VCS internals, a git-ignored
    runtime or data folder, vendored third-party code, tracked binary
    media (images, video, fonts). This rule covers
    a match inside tracked project source.

### 2.1 Real personal and financial data

- **Never in a tracked file, a commit or a message.** That covers an account
  or card number, a name with an address, a statement, a medical or tax
  record. Fixtures, specs and examples use made-up values. A real document
  kept as test material lives in a gitignored path.
- **A secret scanner does not catch it.** `gitleaks` matches credential
  shapes, and an account number is not one. A project that handles such
  data adds a check that searches every tracked text file for the real
  values. It reads them from a gitignored file the user writes in an editor.
  A binary fixture, such as a PDF, is not text and is not searched; its
  author holds it to this rule.
- **Never on a command line, and never in an agent's output.** Shell history
  and a session transcript both keep it. An agent never prints, echoes or
  quotes the real values, not even to check them.
- **Found in a commit, it is a leak.** Tell the user. Removing the file does
  not remove it from history, and rewriting history is the user's call.

## 3. Validate at the boundary, by shape

Validate **where the data arrives**, not where it is used — a value
checked at the point of use has already been passed around unchecked.

**The path rule below is the deliberate exception, and it is a
point-of-use check.** Resolution is only meaningful against the
filesystem as it stands at the moment of opening: a path validated at the
boundary and trusted downstream can have a symlink swapped under it in
between. So resolve and re-confirm containment inside the open, every
time, rather than once at the edge. Stated 2026-08-14 (ROADMAP CFG-0108),
which found the opener and the bullet prescribing opposite code.

- **Validate the shape, not the absence of known-bad content.** Accept
  what matches the expected form; reject the rest. Blocklists enumerate
  the attacks somebody already thought of.
- **Resolve and confirm containment inside every open**, not once at the
  edge — the exception stated above. A path that resolves outside the
  directory you intended is rejected, not sanitised.
- **Pass arguments as a list, never a shell string.** No shell
  interpolation of user data, in any language.
- **A filename that can begin with `-`** is an argument-injection risk
  when handed to an external tool: use a `--` separator, and prefix
  relative paths so they cannot be read as flags.
- **Bound what you accept** — size, depth, count, time. An unbounded
  parse is a denial-of-service waiting for a large input.
- **Parameterise every query.** SQL, or anything else with an injection
  surface, is built by the driver from parameters — never by string
  concatenation, never by a formatter, not even "just this once for an
  integer".

## 4. Data at rest

- **Write atomically** — temp file plus rename, or the platform's
  equivalent. A truncate-then-write that crashes leaves the user with an
  empty file.
- **Owner-only permissions** on config, caches and state that contain
  anything personal or authenticating.
- **Encrypt what you would not want read** from a stolen disk or a
  backup. Use the platform keystore where one exists rather than
  inventing key management.
- **Delete means delete.** If the product promises removal, ensure the
  data is gone from caches, thumbnails, logs and backups too — or say
  plainly that it is not.

## 5. Data in transit

- **TLS, with certificate verification on.** Disabling verification to
  make something work in development is the single most common way it
  ships disabled.
- **No credentials in a URL.** They land in logs, history and referrer
  headers.
- **Treat every response as untrusted input** and take it through §3.
  A server you control can still be impersonated.

## 6. Logging

Logs outlive incidents and get shared. What goes in one is a security
decision.

- **Never log** credentials, tokens, authorization headers, private-key
  blocks, session identifiers, or full personal records.
- **Strip before the call, not after.** A redaction that happens
  downstream has already written the value somewhere.
- **Log the security-relevant events** — authentication attempts,
  privilege changes, validation rejections at a boundary. An attack
  nobody can reconstruct afterwards is an attack nobody can learn from.
- **Log record identifiers, not payloads.** A record id is enough to
  investigate with; the record's contents are a leak in waiting. The
  identifiers the first bullet names are not among them — a session id is
  a credential, not a handle.

## 7. Privilege

- **Least privilege, acquired late and dropped early.** Escalate for the
  operation, not for the session.
- **Say who is asking and why.** A prompt for elevated rights that does
  not say what it is being acquired for trains the user to approve
  blindly. Where one authentication covers the run, it names that scope
  rather than a single operation.
- **One authentication per run — the elevated right is still per
  operation.** Authenticate once and cache that credential; acquire and drop
  the right around each operation against it. Repeated prompts train the same
  reflex. Proving who you are and holding a right are different things, and
  only the first is once per run.
- **Never re-check a permission you have already crossed a boundary on.**
  Decide at the boundary; downstream code trusts that decision.
  **Except where the thing decided about can change underneath you.** §3's
  path rule is that case, and its containment check is re-confirmed inside
  every open. A decision about *who is asking* holds for the run; a decision
  about *what a path points at* does not.

## 8. Supply chain

- **Pin, and know what you pinned.** A pin *below the latest stable
  release* with no reason is indistinguishable from neglect.
  `dependencies.md` owns the currency policy, and its § 9 carve-out names
  a lockfile and a pin at latest stable — the two this section's own
  bullets require. **An immutable reference is not exempt by being
  immutable**: a sha of an older release is a pin below latest stable and
  owes a recorded reason like any other.
- **Scan for known vulnerabilities** on a cadence, not only when
  something breaks.
- **Review what a new dependency actually is** before adding it —
  maintenance, install-time scripts, transitive weight. The most
  expensive supply-chain decision is the one made in a hurry.
- **Lockfiles are committed**, so a build is reproducible and a change
  in what executes is visible in a diff.
- **A pipeline action or a container image is pinned to something
  immutable** — a commit sha or a digest, never a tag, a branch or
  `latest`. A mutable reference executes whatever it points at on the
  day it runs, so the step is a different program each time and the diff
  that changed it does not exist. CWE-829, untrusted functionality.
  Breach: a pipeline action, or any container image reference, on a
  mutable reference rather than a sha or digest.

## 9. When you find a hole

**This section is about a known hole in something you ship** — a reported
vulnerability, an advisory naming a version you are on, a weakness you found
in your own code. **A routine version sweep is not this**; that is
`dependencies.md` §5, which reports and waits, because most of what a sweep
returns is merely behind rather than dangerous. The dividing question is
whether something is known to be exploitable, not which command surfaced it —
a sweep that turns up a real advisory hands it here.

- **It is a fix, now — not a backlog item.** Ship the fix ahead of
  queued work.
- **Where the hole is in your own code, write the regression test
  first**, so it cannot reopen silently. **Where it is an upstream advisory
  there is no behaviour of yours to lock down** — the check is the version
  pin at or above the patched release, per §8 — not a `>=` floor, which leaves
  the dependency unpinned and which `dependencies.md` uses for a language or
  runtime minimum instead. **`testing.md` § 8 owns whether a test is owed**, and
  carries that carve-out; stating the narrowing here instead is what
  `documentation.md` § 2.1 forbids. **The two below bind on both** —
  rotate whatever may have been exposed, and say so in the
  CHANGELOG either way, because a user on the old version needs to upgrade
  whoever wrote the hole.
- **Assume exploitation where you cannot rule it out**, and rotate
  anything that may have been exposed.
- **Say so in the CHANGELOG.** Users of a released version need to know
  they should upgrade; a silent security fix leaves them on a version
  you know is unsafe.

## 10. Anti-patterns

- ❌ Disabling a security check to make a test pass.
- ❌ "It's only internal" — internal is a boundary, not an exemption.
- ❌ Rolling your own crypto, token format, or password hashing.
- ❌ Validating in the user interface only.
- ❌ A blocklist of bad inputs where an allowlist of good shapes fits.
- ❌ Logging a whole request object "for debugging".
- ❌ Committing a secret and removing it in the next commit.

## What checks this

Each cell names the check and its kind (`documentation.md` § 2.9). Where
this machine's filler is named, a project substituting its own records the
substitution alongside its boundary list (§1).

**A rule is owed a row wherever a reader would otherwise guess at its
enforcement.** An absence is not coverage.

| Rule | What catches a breach |
|---|---|
| Secrets in the repo (§2) | **`Partial:`** `check-code`'s `gitleaks` step, a secret-scanning check, over the **tracked files** — that step passes `--no-git` and feeds the tool `git ls-files`. **Nothing** catches a secret in a commit message, one already in history, or one in a file that has never been added, in ANY scope. `git ls-files` cannot yield an untracked path (measured 2026-09-26: zero), and `--changed` resolves its list from `git diff --name-only <base>...HEAD`, which is committed changes only — so the carve-out that re-admits untracked files reaches a path the run was handed some other way, never one either list produces. Measured on `gitleaks` 8.30.1: a committed-then-removed secret is found in git mode and not without it. That is §10's commit-then-remove anti-pattern exactly. **`Partial:`** at push: the machine-wide `githooks/pre-push` runs `gitleaks git` over the commits a push adds and refuses on a finding — less any already on a remote the project names in `ants.gate.publishedRemotes`, such as a fork's upstream — where `gitleaks` is installed and the repository uses that hook; it says so where `gitleaks` is missing. Measured 2026-09-27 on 8.30.1: a committed token was refused, a clean push passed. A secret never committed, or already on the remote, it does not reach |
| Real personal and financial data (§2.1) | **`Partial:`** a project's own search for its real values, over tracked files, where the project has one. Nothing on this machine supplies it: the secret scans above do not match an account number. A commit message, or a value committed and later removed, is caught only where the project also scans those |
| Injection and unsafe calls (§3) | **`Partial:`** `check-code`'s `semgrep` step, a static-analysis check it selects on every project, plus `bandit` on Python, and `cppcheck` on a **CMake** C++ project — `check-code` keys that row on `CMakeLists.txt` AND `*.cpp/*.h` together, so a Meson, Make or Bazel C++ tree selects it not at all. **`ruff` counts only where `S` is selected** — `check-code` supplies `--select E,F,B,S` where the project's ruff config sets no `select`, and runs it as-is otherwise, so a project selecting without `S` gets no injection rule from it. **Nothing** decides the rest of §3 — what bounds to accept, a filename that can begin with `-`, or whether validation happens where the data arrives — and **nothing** reaches a language whose selected tools carry no injection rule. `--quick` drops `semgrep`, which leaves such a project with neither |
| Dependency advisories (§8) | **`Partial:`** `check-dependencies` runs each ecosystem's advisory command, on the `dependencies.md` cadence: `npm audit`, `pip-audit`, `cargo audit`, `zizmor`'s `known-vulnerable-actions` for CI actions, and `osv-scanner` for other lockfiles. C and C++ pins and vendored copies it checks by hand or names as unchecked. **Nothing mechanical** reaches those, container or runner images, runtimes, an ecosystem whose tool is missing or cannot read the project, CI actions without a GitHub token, or a run with no network; the report names each as not checked. Between sweeps, nothing |
| Lockfile committed (§8) | `dependencies.md` § What checks this owns the answer |
| Immutable pipeline and image references (§8) | **`Partial:`** `check-code`'s `zizmor` step, a workflow-security check, whose `unpinned-uses` rule reports a mutable `uses:` in a default run; a project whose own gate runs `zizmor` catches it at push time. **`Partial:`** for the container half — `check-code`'s `hadolint` step, a Dockerfile check, reports an untagged base image (`DL3006`) and an explicit `:latest` (`DL3007`). Measured on 2.15.1. **Nothing** catches a `FROM` on a real tag — `node:18` passes both rules and is still mutable — a `docker run <image>` inside a workflow's `run:` step, a tool a workflow step installs by version with no hash (`pipx install x==1.2`, whose own dependencies float), or an `image:` in a compose file, which `hadolint` cannot parse — fed one it emits `DL1000`, a parse error, never a finding about the `image:` reference (measured 2.15.1). **`DL1000` appears only under `-f json`**: the default output prints the parse message with no code and exits 1, so grepping a normal run for `DL1000` — or for any `DL` code — finds nothing and the failure reads as a clean run that errored (measured 2.15.1, 2026-09-26) |
| Atomic writes and owner-only permissions (§4) | **`Partial:`** `check-code`'s `bandit` step, a static-analysis check, reports a permissive `chmod` (`B103`) and survives the `-ll` threshold that step uses. Measured on 1.9.4, Python only. **Nothing** catches the atomic-write half, or a permission set in any other language — there a code reviewer is the only reader |
| Encryption of what a stolen disk would expose (§4) | **nothing mechanical** — a code reviewer, because whether a thing *should* be encrypted is a judgement about the data |
| TLS with verification on (§5) | **`Partial:`** `check-code`'s language sweep, a static-analysis check, where the language has a rule for a disabled-verification flag. **Nothing** catches verification disabled through config rather than code, or a language among the selected tools carrying no such rule |
| No credentials in a URL (§5) | **nothing mechanical** — a code reviewer, to whom a credential in a URL literal is visible. Measured on `gitleaks` 8.30.1: its default rules do not match URL userinfo |
| Late-acquire, early-drop privilege (§7) | **nothing mechanical** — a code reviewer; the shape of an escalation is a design question |
| The CHANGELOG entry and the rotation (§9) | **nothing** — `changelog-format.md` offers a `Security` category and requires no entry, so a security fix shipped silently is caught by nothing |
| Anti-patterns restating a rule above (§10) | **nothing of its own** — caught, or not, by that rule's row |
| Anti-patterns restating nothing above (§10) | **nothing mechanical** — a code reviewer. Rolling your own crypto, token format or password hashing; disabling a security check to pass a test; "it's only internal"; validating in the user interface only |
| Boundary list exists (§1) | **nothing mechanical** — whoever reviews the home §1 names, `SECURITY.md` or `CLAUDE.md`, **following a pointer out of it to the named file**. A reviewer who stops at the home reports no list on a project whose list is thorough and one file away, which is what reading the design document unprompted was ruled out to prevent. The same reviewer catches a home that mentions boundaries and names no file, one naming the right file and the wrong section, and a list that skips a §1 table row without writing *none, because …* against it — §1 makes all three breaches. **Nothing** catches either on a project whose home nobody reviews |
| What may be logged (§6) | **nothing mechanical** — the reviewer of the boundary the log sits on |
| Fix-now discipline (§9) | **nothing mechanical** — the person who found the hole, and nobody else |

This standard's honest error budget is every row admitting a surface where
a breach can pass unseen — the **nothing** rows, and the **`Partial:`** rows
for the half they do not reach. When a review catches the same class
twice, the answer is a new rule for the analyser so the row moves up, not
a longer standard.

## Cold-eyes loop log

Rows live in [`docs/reviews/security-loop-log.md`](../docs/reviews/security-loop-log.md).
`documentation.md` § 9.1 owns the form.
