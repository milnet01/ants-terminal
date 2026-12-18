# ROADMAP fold-in — shared reference

Folds findings into a project's roadmap. Each caller supplies its own
subsection heading and, optionally, tier-grouping; everything else is shared.

**It has NO live caller.** Its last one was `/feature-review`, retired
2026-08-31 when `verify-delivery` was promoted — and that skill writes to no
roadmap, so the job did not move with it. The file is held for
`close-findings` (`charters-item-building.md` § 14): **when that skill lands,
this whole file is its job** and nothing else should call it.

**Held rather than deleted, and the reason is that the content is owed.**
Charter 14 gives `close-findings` the fold-in, so deleting this now would mean
re-deriving it. **Do not add a caller in the meantime** — a skill reaching for
it before `close-findings` lands is claiming a job that charter assigns
elsewhere, and `check-code`, `review-code` and `review-tests` each disown
roadmap writes in their own § Not its job.

> **Two names left this list rather than being retired with it.**
> `review-code` was named here until 2026-08-18 and had already stopped calling
> it on 2026-08-15 — that skill's § Scope puts *"folding it into a roadmap"*
> with `close-findings`, and it never referenced this file. `/test-audit` was
> replaced by `review-tests` on 2026-08-18, which sheds the fold-in the same
> way. **Check the caller before adding one back**: `grep -l roadmap-fold-in
> skills/` is the whole test, and it is what caught the `review-code` entry.

> **`check-code` is NOT a caller, and was named as one here until
> 2026-08-15.** That skill's own description says it *"writes to no roadmap"*,
> its § Explicitly not its job names *"Writing the roadmap"*, and its grant
> list holds no `Write` or `Edit`. A file naming a caller that is forbidden to
> call it is how a reader concludes the write is sanctioned.

## 1. Roadmap discovery

Probe the project root in this order; stop at the first match:

| Priority | Filename |
|---|---|
| 1 | `ROADMAP.md` |
| 2 | `docs/ROADMAP.md`, `docs/roadmap.md` |
| 3 | `TODO.md`, `PLAN.md`, `PLANNING.md` |
| 4 | `docs/TODO.md`, `docs/PLAN.md`, `docs/PLANNING.md` |

If multiple at the same priority, prefer the most-recently-modified (`ls -t`).
If none exist, ask the user: *"No roadmap file found (probed: ROADMAP.md,
docs/ROADMAP.md, TODO.md, PLAN.md). Create `ROADMAP.md` to track findings, or
skip roadmap fold-in for this run?"* — respect their answer; don't invent a
file unasked.

## 2. Style detection

**First — check for a pinned format spec.** Look for `<!-- ants-roadmap-format: 1 -->` in the roadmap's first 5 lines OR `<!-- ants-roadmap-format-spec: 1 -->` at the top of `<pack>/standards/roadmap-format.md` (both are the v1 marker — the comment is the same shape). If either is present, the format is pinned: follow `roadmap-format.md § 3.5` (Bullet structure), § 3.5.1 (Stable IDs), § 3.5.3 (Kinds/Sources), and § 3.8 (Findings fold-in subsections) verbatim — skip the heuristic detection below. Only fall through to detection when no spec is pinned.

Otherwise, read the existing roadmap and identify:

- **Active section.** Look for `## [Unreleased]`, `## Unreleased`, or
  `## <version> — …` where `<version>` ≥ the project's current version
  (read from `CMakeLists.txt` / `package.json` / `pyproject.toml` /
  `Cargo.toml` / `VERSION` / `pubspec.yaml` / `*.gemspec` / `mix.exs`).
  Compare versions as semver tuples (split on `.` and compare numerically),
  not as strings — string comparison breaks on `0.10.0` vs `0.9.0`. Fall
  back to the top-most `##` section if no version is detectable.
- **Heading/emoji convention.** Scan the first 20 `##`/`###` headings. If
  ≥50% use emoji prefixes (🐛 🔒 ⚡ 🧹 🎨 📦 etc.), adopt the same convention.
  If date-stamped subsections already exist (`### 🔍 Audit <YYYY-MM-DD>`), mirror
  the format.
- **Status markers.** `📋` pending / `✅` done / `🚧` in-progress are common.
  If the existing roadmap uses a different set (`[ ]` / `[x]`, `TODO:` /
  `DONE:`), mirror it.

## 3. Subsection format

Default skeleton; adapt to detected style:

```markdown
### <caller-supplied-heading>

<one-line context>: tools/agents run, raw vs actionable counts, dedup notes.

- 📋 **<severity> — <one-line summary>.** `<file>` `<symbol>` — "<short quote>". <reason>.
- 📋 ...
```

One bullet per actionable finding. **Severity tag in bold at start of bullet**
(`CRITICAL`/`HIGH`/`MEDIUM`/`LOW` — or the project's variant: `P0`/`P1`,
🔴/🟡/🟢). Locate by file, enclosing symbol and a short verbatim quote, never a
line number: a bullet is read after the lines have moved
(`standards/documentation.md` § 2.3).

If the caller groups by tier (e.g. `review-code`'s Tier 1/2/3), use these
sub-section headings inside the active section:

```markdown
### 🔥 Cross-cutting themes (patterns caught by ≥2 reviewers)
### 🔒 Tier 1 — ship-this-week fixes (security/data-loss blockers)
### 🔒 Tier 2 — hardening sweep
### ⚡ / 🏗 Tier 3 — structural
```

If the active section is `[Unreleased]` (no version pinned), append inside it
rather than create a new `##` block. If a same-day subsection already exists,
append to it (don't duplicate).

## 4. De-dup before writing

For each finding, grep the roadmap for its symbol and its quote — if a prior subsection
already lists it, annotate `(recurrence — first seen <date>)` rather than
duplicate.

## 5. Preview before write

Show the user the proposed diff (additions only, with 3 lines of context
before/after the insertion point). Ask:

> Fold these N findings into `<roadmap-path>` under `<detected-active-section>`?

Default answer is yes; in auto-mode, write unless the user has preemptively
declined.

**This is the most outward-facing rule in `_shared/`, and no skill carrying a
Purpose sentence owns it.** It writes to the user's roadmap by default, and it
currently traces only to three predecessors whose purposes were never written
down. Recorded rather than changed: altering the default is `close-findings`'
call when it takes this file, not a decision to make from underneath it.

## 6. Don't overwrite

Append only. Respect `--no-roadmap` and any project `CLAUDE.md` directive
(e.g. *"audit findings go to X not ROADMAP.md"*).
