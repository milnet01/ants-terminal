<!-- ants-roadmap-format-spec: 1.2 -->
<!-- OWNED-HERE roadmap-format.md - this project's parser, store and migration live here, so this copy governs and ~/.claude/standards/ is the downstream one; decided 2026-08-12 (ANTS-4073) -->
# ROADMAP.md & CHANGELOG.md format spec (v1.2)

> Detailed format spec for the two files the Ants Terminal Roadmap
> dialog parses deterministically. Extracted from
> [`documentation.md`](documentation.md) so the documentation standard
> can stay short for projects that don't use the Ants viewer.
>
> Read this file when authoring a `ROADMAP.md` bullet, a `CHANGELOG.md`
> entry, or any tooling that consumes either format. Skip otherwise.

## Contents

- [3. ROADMAP.md format spec](#3-roadmapmd-format-spec)
  - [3.1 File header](#31-file-header)
  - [3.2 Heading hierarchy](#32-heading-hierarchy)
  - [3.3 Status emojis](#33-status-emojis)
  - [3.4 Theme emojis](#34-theme-emojis)
  - [3.5 Bullet structure](#35-bullet-structure)
  - [3.6 Current-work signaling](#36-current-work-signaling)
  - [3.7 Release blocks](#37-release-blocks)
  - [3.8 Findings fold-in subsections](#38-findings-fold-in-subsections)
  - [3.9 Archive rotation](#39-archive-rotation)
  - [3.10 Compatibility with GFM task lists](#310-compatibility-with-gfm-task-lists)
  - [3.11 ROADMAP anti-patterns](#311-roadmap-anti-patterns)
- [4. CHANGELOG.md format spec](#4-changelogmd-format-spec)
  - [4.1 Structure](#41-structure)
  - [4.2 Conventions](#42-conventions)
  - [4.3 Release flow with ROADMAP integration](#43-release-flow-with-roadmap-integration)
- [Cold-eyes loop log](#cold-eyes-loop-log)

## 3. ROADMAP.md format spec

A shareable contract for `ROADMAP.md` files. Following this
sub-spec is **required** for any roadmap intended to render
correctly in the Ants Terminal Roadmap dialog or be parsed
deterministically by LLM agents.

The roadmap is the single place to track unshipped work, and a
release writes its own account of what shipped into the CHANGELOG.

**That does not mean a closed bullet leaves the roadmap when it
ships.** Closed items stay in `ROADMAP.md` — carrying the
**headlines** §§ 3.6.2 and 3.6.3 fuzzy-match CHANGELOG entries and
commit subjects against, and the IDs § 4.2's CHANGELOG citations
resolve — until § 3.9 rotates a *closed minor* out into an archive. Rotation is the size-management mechanism, not the
CHANGELOG. On a store-backed project `roadmap-data-model.md` § 7.5
makes this binding on the render: its only membership exclusion is
`internal` items, so a generated `ROADMAP.md` that
omitted shipped work would not conform.

### 3.1 File header

A project with no roadmap starts in the store: run `roadmap_migrate`
`op:"init"`, add a release block (§ 3.2) with `roadmap_log`
`op:"create_section"`, then add items to it with `roadmap_log`. Pass
`id_prefix` on the first append to choose the prefix (§ 3.5.1);
without it, `id_format.prefix` in `.ants/project.json` sets it, and
without that, the directory name. The tools write the header
below. On a store-migrated project (§ 3.5.1),
do not hand-edit `ROADMAP.md`.

A conforming file declares the format version with an HTML
comment in the **first five lines**:

```markdown
<!-- ants-roadmap-format: 1 -->
# MyProject — Roadmap
```

Parsers look for the marker; if absent, they fall back to
best-effort parsing. Conforming files render with a `(format v1)`
badge in the Roadmap dialog footer.

### 3.2 Heading hierarchy

| Level | Use | Example |
|-------|-----|---------|
| `#` | File title (one per file) | `# MyProject — Roadmap` |
| `##` | Release block; or a phase block where the project cannot yet say which release an item lands in; or a § 3.8 fold-in hoisted from `###` | `## 0.7.0 — shell integration` / `## P01 — Bootstrap` / `## FP03 — review fold-in` |
| `###` | Theme group within a release/phase | `### 🎨 Features` |
| `####` | Optional subgroup | `#### Tier 1 — ship-this-week` |

The Roadmap dialog treats `##` as a top-level boundary (release
or phase), `###` as the theme filter, `####` as a fold-out.

Slugs are unique across the whole roadmap, so a theme repeated under a
second release takes the release as a suffix:
`### Bot navigation — 0.1.0`. `roadmap_log op:"create_section"` refuses
a repeated slug (`slug_collision`). A repeated heading written by hand
imports with a numeric suffix instead (`performance-2`), so the release
suffix is the convention to follow.

**A release block is the default at every version, pre-1.0 included.**
Name the version the work will ship in — `## 0.1.0 — Bake and render` —
so the roadmap answers *what is still needed for the next release*. A
phase number cannot answer that.

**A phase block (`## P01 — Bootstrap`) stays available, and readers
keep accepting it**, for a project that cannot yet place its items in a
release. On a store-migrated roadmap, choosing it costs rotation for
now: § 3.9 defines phase rotation, but no store operation performs it
yet. The designator is `P`
followed by digits, optionally with a `.<sub>` for a phase inserted
after the sequence was set (`P07.5`).
§ 3.9 names archives after it verbatim and § 3.5.4 step 2 selects
the active phase by its number, so the designator is load-bearing,
not decoration.

**Where a file carries both shapes, the version blocks win.** Its phase
blocks are worked as extra themes of the active release, and § 3.5.4
step 2 falls through to them only where no version block qualifies.
§ 3.9's phase-archive class applies only to a file with no version `##`
block at all.

**A version block is a `##` whose title STARTS with a version** —
`<M>.<N>`, optionally after a `v`. A title that also names another
minor's patch stream is not a version block: § 3.9's release-designator
rule makes `## 0.5.x and 0.6.x — archived` a signpost. A phase block's title
starts with its designator. **Any other `##`, except a hoisted fold-in (below), is
neither** — `## After 1.0.0`,
`## Unscheduled`, a block of prose — and § 3.5.4 never selects it, the
1.0 merge below never takes it, and § 3.9 never rotates it. Its items
are worked when a person moves them into a block or names them.

**At 1.0, every open phase block still in `ROADMAP.md` merges into the
file's `## 1.0.0` block.** A closed phase may merge too, or be split
into the release blocks whose tags shipped its items, which keeps the
release history true. Where the file has no `## 1.0.0` block, create it
as `## 1.0.0 — initial release`; where it already names one, keep that
title. Phases § 3.9 has already
rotated stay archived under their phase names: they are not renamed,
and a reader keeps accepting the phase archive form after 1.0. Do not
promote *early* to obtain rotation — § 3.9's closing note is why that
is a different organising axis rather than a rename.

**A `## FP<NN>` or `## DS<NN>` block is neither a release nor a
phase.** It is a § 3.8 fold-in hoisted from `###`; § 3.5.4 step 2 and
§ 3.9 both give the shape defined
behaviour, so a parser must accept it, but § 3.8 is still where a
new fold-in goes.

**Headings are addressable.** The viewer auto-generates anchor
names of the form `roadmap-toc-N` from each heading's *position*
in the document (`tocAnchorAt` in `roadmapdialog.cpp`); the TOC
sidebar scrolls to those. The anchor is positional, so it shifts
when a heading is inserted or removed above it — there is no
edit-stable heading anchor today.

Hand-embedded `<a name="…">` anchors are **not** honored: no code
path scans the roadmap body for them or gives them precedence over
the positional ones, so don't rely on them for cross-references.

### 3.3 Status emojis

Every actionable bullet starts with one of five status emojis:

| Emoji | Meaning |
|-------|---------|
| ✅ | Done / shipped |
| 🚧 | In progress (being tackled now) |
| 📋 | Planned (next up) |
| 💭 | Considered (research phase; scope or feasibility uncertain) |
| 🚫 | Dropped (closed, deliberately not done; never counted as shipped) |

Plain narration bullets without a status emoji are allowed but
won't match any status filter — they render as context-only.

**Status transitions** follow `💭 → 📋 → 🚧 → ✅`. A bullet can
skip 🚧 if the work is small enough to ship in one commit, but
the expectation is "💭 means we don't know yet, 📋 means it's
queued, 🚧 means I'm doing it right now, ✅ means it's shipped."
Any status may move to 🚫 when the work is deliberately not done, and back
if it is revived. 🚫 is closed, never shipped (ANTS-4977).

### 3.4 Theme emojis

Theme emoji prefixes the level-3 (`###`) section heading:

| Emoji | Theme |
|-------|-------|
| 🎨 | Features (user-visible capabilities) |
| ⚡ | Performance |
| 🔌 | Plugins / extensibility |
| 🖥 | Platform (ports, accessibility, OS-specific) |
| 🔒 | Security |
| 🧰 | Dev experience (tooling, tests, build, CI) |
| 📚 | Documentation (user docs, dev docs, READMEs, contracts) |
| 📦 | Packaging & distribution |
| 🐛 | Bug fixes / regressions |
| 🔍 | Audit / review findings fold-in |
| 🧹 | Cleanup / debt — dead code, stale comments, drift, deferred housekeeping |
| 📝 | Cold-eyes documentation review fold-in (spec / ADR / README sweeps) |

Projects MAY introduce additional theme emojis; the viewer's
filter panel surfaces any emoji it sees in any `###` heading.

### 3.5 Bullet structure

```markdown
- 📋 [PROJ-0123] **One-line headline ending with a period.** Body
  spanning as many lines as needed; lines wrapped to roughly 70
  columns. Cite `file:line` in backticks when relevant.
  Layman: One sentence a non-programmer can read.
  Kind: implement.
  Source: planned.
  Lanes: SubsystemA, SubsystemB.
```

Required pieces:

- **Status emoji** — first character after `- `.
- **Stable ID** — `[PROJ-NNNN]` immediately after the emoji.
- **Bold headline ending in a period** — stands alone as a
  one-line summary; this is what the dialog filters and the LLM
  agent reads first.
- **`Kind: <kind>.`** — declares the type of work. One of the
  values in §3.5.3. **Required as of v1.1** so the Roadmap
  viewer (and any tooling that consumes the file
  deterministically) can categorise without inferring from the
  surrounding section heading. A section-level convention may make the
  value obvious to a human reader; it is never inherited by a parser and
  never omitted, so the canonical bullet form carries the field explicitly
  and every bullet is self-describing.

  Two properties of the label, both settled by ANTS-4065 § 2.2:

  - **The trailer may be written INLINE**, trailing a prose sentence
    rather than on a continuation line of its own (`… not in this
    fold. Kind: doc-fix.`). Supported, not merely tolerated — 99
    bullets in this project write that shape against 1,435 own-line.
    The parser was anchored to a line start until 2026-08-09 and
    defaulted every one of them to `implement` in silence, which is
    the loss that spec exists to stop.
  - **The label is CASE-SENSITIVE**, reversing ANTS-3407 for this one
    field. Case tolerance was safe only while the anchor held the
    label to a line start; un-anchored, `… changed the kind: of work
    we do …` would parse as a declaration. `Lanes:` has never had the
    tolerance for the same reason. So a hand-typed `kind:` / `KIND:`
    no longer parses — accepted because once a project is on the
    roadmap store the render is the sole writer of this file.

- **`Source: <source>`** — declares where the item came from. **Required
  as of v1.2** (2026-09-09), on the same footing as `Kind:`; it was
  optional, and "when the section heading doesn't already make that clear"
  was its old condition. A section heading is not a machine-readable field,
  and a reader cannot filter on one. See §3.5.3 for the vocabulary, for
  whether it is a closed set, and for the measurement that forced this.
  **`Source:` shares both properties above**: it may be written inline, and
  its label is case-sensitive. They are stated on `Kind:` because that is
  the field whose parser they were settled against (ANTS-4065 § 2.2).

  Two guards limit what un-anchoring admits. Both hold for all five keys.

  - **A label inside an inline code span declares nothing** (a bullet
    *quoting* `Kind:` is writing about the format). It holds however far
    ahead of the label the span opened, across a line break included. The body is matched
    through a length-preserving mask built from
    `MarkdownScan::codeSpans()`; captured values are sliced from the
    unmasked text, so a value that itself carries backticks is stored
    verbatim (ANTS-4504, `src/roadmapparse.cpp`). A backtick run with no
    equal-length partner is literal text and masks nothing. **A key on a
    *fenced* line declares nothing either** (ANTS-4526): a fenced block is a
    quoted example, and its lines are blanked by the same mask, through
    `MarkdownScan::fenceMask()`. Tilde fences count — they carry no backtick,
    so the mask tests for both characters. The measurement that gated this was
    taken across every body in the machine-global store: no bullet declared a
    trailer key only on a fenced line, so no stored value changed.
  - **Where a bullet carries more than one match, the last wins** —
    that is the one the render authored, and taking the first would let
    stale prose overwrite the canonical value on every regeneration.
    **All five keys**, since ANTS-4497: `Kind:`, `Lanes:`, `Source:`,
    `Layman:` and `Evidence:` all take the last match, preferring a
    LINE-INITIAL one and falling back to the last mid-line one. This
    paragraph said `Kind:` only until 2026-08-19, which had been wrong
    since that item shipped — on the other four, first-match is beaten
    by any *earlier* mention, so a bullet quoting a sample above its own
    trailers imported the illustration's values. (`matchLastIn()` for
    all five — `src/roadmapparse.cpp`.)

- **`Layman: <one-sentence summary>.`** — a one-line summary in plain
  language, for a reader who does not write code. **Required**
  (2026-10-10, ANTS-4140), as in the global copy. The Ants Roadmap
  dialog (ANTS-1154) shows it on the card face and the bold headline
  only when the card is expanded, so a bullet without one shows that
  reader a sentence written for somebody else. Falling back to the
  headline is display behaviour for older bullets, not a licence to omit
  the line. On a markdown roadmap the obligation is authorial: nothing
  refuses a bullet without one, and `roadmap_log`'s `layman` argument is
  optional. On a store-backed one the publish gate asks for it on every
  public, open item a write touches (`roadmap-data-model.md` § 3.2). Sits after the
  body prose, before `Kind:` / `Lanes:` / `Source:`. Case-insensitive
  label.
  **Stored without its closing full stop; the render writes one back**
  (ANTS-4955). Every route that takes the value from a caller or a
  markdown file, an import and `roadmap_log` alike, drops ONE trailing
  `.`; the render then appends `.` unless the stored text ends in `!` or
  `?`. Rebuilding the store from its own export is not such a route: it
  restores the column verbatim. So
  `Layman: Faster start.` and `Layman: Faster start` store the same value
  and render the same line, and re-importing a rendered file changes
  nothing. `roadmap_log` writing to a roadmap with no store emits that same
  rendered line. A file whose Layman lines lack the stop gains it at its
  next render: a one-time diff. Values stored before this rule that still
  end in `.` are normalised before the new render first publishes; left
  alone they render `..`. Re-importing each project's published file with
  `roadmap_migrate` does it and is safe to repeat, because the import drops
  the stop. A pass dropping a `.` from every stored value is not, since a
  stored `..` is legitimate, so it runs exactly once.

Optional pieces:

- **Body prose** — free-form, after the bold headline.
- **`Lanes: X, Y, Z`** — declares ownership; helps subagents
  find test files.
- **`Evidence: <path1>, <path2>`** — optional file paths (screenshots,
  logs, repros) that evidence the item — e.g. a bug diagnosed from a
  screenshot. Comma-separated; a comma or newline *inside* a path is
  folded to a space so one path can't break the single-line field.
  Rendered WITHOUT a trailing period (paths contain dots, so a sentence
  period would read as part of the last path). Written by `roadmap_log
  op:append` / `op:append_batch` via their `evidence: […]` arg and
  echoed by `roadmap_query` as an `evidence` array (omitted when the
  bullet has none) so a later session can re-locate the files.
  **Case-INsensitive label.** ANTS-3382 introduced it case-sensitive and
  ANTS-3407 gave it `CaseInsensitiveOption` for parity with `Layman:`;
  this line said "case-sensitive" until 2026-08-12 and the code had
  disagreed with it since. Verified against `rxEvidence()` in
  `src/roadmapparse.cpp`. `Kind:`, `Lanes:` and `Source:` are the
  case-SENSITIVE ones — the opposite grouping to what both this file and
  the global copy previously implied.
  **This is the one label that does not accept bold.** `Kind:`, `Lanes:`,
  `Source:` and `Layman:` each also read `**Label:**`; `rxEvidence()`
  does not, so `**Evidence:** shot.png` declares nothing, with no warning,
  and the bullet reads as one with no evidence. Write the label plain.
- **`Priority: <1-5> — <reason>`** — priority band, `1` highest.
  Required on a review finding (§ 3.8), optional elsewhere. § 3.5.2 owns the
  bands. **A CRITICAL / HIGH / MEDIUM / LOW word in the headline is not
  read.** The line stands on its own: the label, a digit `1` to `5`, then
  the end of the line, a full stop, or a dash and a one-line reason.
  `Priority: LOW`, `2.5` and a line that also holds another trailer key
  are prose. Case-sensitive label, bold accepted, last line wins.
  `roadmap_log` writes it from `priority` and `priority_reason`,
  `roadmap_query` returns both and filters on the band, and
  `roadmap-data-model.md` § 7.5 says where the store keeps it.
- **Link lines: `Splits-from:`, `Blocked-by:`, `Duplicate-of:`,
  `Supersedes:`** — the ids this item has that relationship to.
  `roadmap-data-model.md` § 6 defines the four types. Each line is a
  comma-separated id list; the render ends it with a period, and the
  parser reads it with or without one. **Each id holds a hyphen**
  (`ANTS-12`, `Ts20-SP6`): a line naming an id without one, such as `Sh4`,
  is read as prose, with no warning. On a store-backed project
  the relationship rows are the truth: `roadmap_log op:"link"` /
  `op:"unlink"` writes them, and the render composes one line per type,
  after every other trailer, in the order above. An id the store cannot
  hold stays on its line. The pass-headings form is
  `- **Blocked-by**: PASS-47-3`, with no period, directly after the
  block's Status line. A pass's id comes from its heading:
  `#### Pass 47.3` is `PASS-47-3`, and `47.3` alone is prose. Import also
  reads `**Blocked-by:**`.
  Case-sensitive labels.
  **A line is a declaration only when its whole value is an id list,
  with at most one closing period.** Any other line starting with one of
  these keys is prose and stays in the body: `Blocked-by: nothing.`, for
  one. A body write, or a flip or annotate note, holding a declaration
  refuses `body_shadowed` and
  points at `op:"link"`, since the next render would overwrite a
  hand-written line. (ANTS-4079; `RoadmapParse::extractLinkLines()` in
  `src/roadmapparse.cpp`.)
- **Sub-bullets** — for parametrised work (e.g. "implement for X
  / Y / Z").

#### 3.5.1 Stable IDs — `[PROJ-NNNN]`

The ID is a project-prefixed monotonic integer:

- **Prefix** — a short project tag of `[A-Za-z0-9_-]` that
  **contains at least one ASCII letter**. All-caps 4–6 letters is the
  convention (`ANTS`, `MYPRJ`, `ENGINE`, `RETRO`); a digit-led,
  letter-containing prefix is also accepted (`3D_E`), so a project whose
  scheme starts with a digit can be fetched/flipped by ID (ANTS-3492). A
  letter-free prefix (`2026`) is NOT an ID — that keeps a date/version
  bracket like `[2026-07]` from being mistaken for one. Multi-prefix repos
  (e.g. `Sh-`, `Ed-`, `Phase-`) are permitted under § 3.10.4; the
  `\[(?=[A-Za-z0-9_-]*[A-Za-z])[A-Za-z0-9][A-Za-z0-9_-]*-S?\d+\]` regex
  accepts any letter-containing, dash-then-digit token.
- **Number** — zero-padded to 4 digits minimum (`0001`, `0042`,
  `1234`). Pad wider once a project crosses 9999.
- **Append-only** — once assigned, an ID never changes. It
  survives rewording, moving, status flips, and even being
  deleted (a deleted ID is *retired*; the next new bullet uses
  the next free number, not the deleted one).
- **Synthesised IDs carry an `-S` infix** — `ANTS-S0001` (ANTS-4500,
  `docs/specs/ANTS-4500-synthesised-id-namespace.md`). Migration INVENTS an id
  for a bullet that carries none, and the infix is what lets a reader tell an
  invented id from an allocated one at sight. **An invented id is not a
  citation target**: do not quote one in a commit message, a spec or another
  item. It is addressable — fetch, flip and annotate all resolve it — so the
  grammar above reads `-S?\d+` on both the read and the write side. The number
  is padded by the same rule, and the two namespaces have separate counters, so
  `ANTS-S0001` and `ANTS-0001` are different items and never collide.
  **Append-only applies to an invented id too, with one exception**: where a
  later source file declares a real id for that same bullet, migration adopts
  the author's id and records the change in history (ANTS-3765 § 2.6.1).

**A project may DECLARE its own id grammar** in `.ants/project.json`
(ANTS-3771, `docs/specs/ANTS-3771-id-format-declaration.md`):

```json
{ "id_format": { "prefix": "ANTS", "pattern": "^([A-Za-z]{1,4}\\d+)(?:\\.|$)" } }
```

Two things it does NOT do. It does not narrow this section: the grammar above
stays unconditionally accepted, and a declared `pattern` only ADDS a second
accepting rule, for the GFM bold-lead-in shape (`**AX1. Some headline**` →
`AX1`) that no bracket token can express. And it does not empty an id: a bullet
the pattern does not match keeps exactly the id the reader gives it today.
What it adds is that a project with ids this section cannot describe can say so
in one place instead of every reader inferring it — and that a written id whose
prefix disagrees with the declared one is refused (`id_format_mismatch`) rather
than filed.

On a project the roadmap store does not serve, and whose roadmap is not
pass-headings — the carrier table below states exactly which those are,
and it is not simply "has no store row" — the high-water mark lives in
`.roadmap-counter` at the project root: a one-line file with the highest
assigned integer. An absent file reads as 0 rather than failing. New IDs
increment this counter atomically, and concurrent sessions
read-modify-write under a brief flock so collisions are impossible.

**The counter is a derived, per-machine cache — NOT source (ANTS-3450).**
It is `.gitignore`d, not committed. Its true value is the highest
`PROJ-NNNN` id the committed roadmap corpus *declares* — on a top-level
list item outside a code fence (`maxDeclaredId`, ANTS-4631) — in `ROADMAP.md` +
`CHANGELOG.md` + `docs/roadmap/*.md` (the archives that shipped/rotated
bullets migrate into). Every allocation *floors* to that committed
high-water mark (`RoadmapFoldIn::corpusHighWater`), so a stale, wiped, or
fresh-clone-absent counter can never reissue a live or migrated id **that the
corpus carries** — see the caveat below for the ids it does not — it is
recovered from committed content on first use. This removes a whole class
of "the counter bump got left out of the commit" drift: git can't drift a
file it doesn't track.

**Which carrier is authoritative during the store cutover (ANTS-3809).**
Projects move onto the roadmap store
([`roadmap-data-model.md`](roadmap-data-model.md)) one at a time, so the id
high-water lives in more than one place. **"Store-migrated" below means a
project has a store row *and* a roadmap this format's detector classifies as
`ants-v1`** — the pair `RoadmapSource::migratedProject()` tests. `ants-v1` is
the detector's name for a file conforming to this standard; its siblings are
`github-task-list` for a task list (§ 3.10.3) and `pass-headings` for § 3.10.5's
shape — the three format literals the store's `source_format` CHECK admits
beside `''` ("not recorded"), spelled as the detector emits them. The
detector answers on the § 3.1 marker where one is present and on a best-effort
parse where it is not, so a roadmap **SHOULD** carry that marker: without it
the classification — and therefore the carrier — is best-effort rather than
deterministic. Store-migration is **not**
§ 3.10.3's migration, which converts a GFM task list into this format and is a
fact about the file, not about the store; a project can be one without the
other.

| Project | High-water carrier | `.roadmap-counter` |
|---|---|---|
| **Store-migrated** — store row *and* `ants-v1` | the store, per `(project, prefix)`: the greater of the `id_high_water` row and the highest id any stored item holds. **Not** the committed corpus | neither read nor written; a stale file is simply left behind |
| **Pass-headings** (§ 3.10.5), store row or not | derived from the heading, never allocated | neither read nor written |
| **Everything else** — no store row, *or* a store row whose roadmap is not `ants-v1`. A store-rendered `ants-v1` roadmap with no row is rebuilt first (below), then allocates as store-migrated | `.roadmap-counter`, floored to the committed corpus exactly as above **and, where a store row exists, to that project's `RoadmapStore::allocationFloor` for the prefix** — the row and the highest id a stored item holds (ANTS-4493, ANTS-5639) | read and written |

On a store-migrated project an allocation is
`RoadmapStore::allocationFloor(project, prefix) + 1`, followed by
`raiseIdHighWater()`. The floor reads two columns because neither alone is
complete. The `id_high_water` row remembers an id whose item was later
deleted. The items hold every id migration wrote. A by-hand
`roadmap_migrate` writes the prefix's row only when it invents ids, and
then at 0; the store rebuild below also raises it to the header mark's
`N`. **So an absent or
zero row is neither an error nor the floor**: it is the state of
every project until its first store-side allocation, and the stored items
still floor the next id. Items the render excludes (`internal`, below)
count too: the query does not filter on visibility.

**The committed corpus is not consulted on this path** (ANTS-4631). The
rendered file is an output of the store's rows, and its prose cannot tell
an allocated id from a documented example. Reading it once turned a sample
id in a bullet body into the high-water mark and skipped about 5,370 ids.

**Concurrent allocations are serialised by the store transaction, not by the
flock above.** The read-modify-write runs inside the `BEGIN IMMEDIATE` the
whole write op holds, so two sessions cannot interleave — the same guarantee
the counter's flock gives, reached by a different mechanism.

**This does not overturn ANTS-3450.** That rule floors a counter a fresh
clone can arrive without. On a store-migrated project the stored items are
the record, so they are the floor.

**On a machine with no store, a store-migrated project rebuilds its store
from its files before it allocates** (decided 2026-10-10, ANTS-4140). The
store lives outside the repo (under `GenericDataLocation`), so another
machine can open the project with no store row; the generated-file notice
in the roadmap's header says the file is the store's render. The rebuild
runs when all three hold: the store has no row for the project's
canonical root, the roadmap carries that notice, and the file classifies
`ants-v1` on evidence. A deregistered project's row counts as a row; a
machine with no store file has no row. It runs on `roadmap_log`
`op:"append"` and `op:"append_batch"`, and never for a root under the
temp directory, which `roadmap_migrate` refuses too (ANTS-4600). A dry run
leaves the live store as it was: it rebuilds into a throwaway store and
previews from it, refusing as the real rebuild would. **A tree whose slug another root owns is refused, not
skipped** (decided by the user 2026-10-11, ANTS-5649). The rebuild takes
its slug from the root's directory name, so a second clone or a moved
tree under a name giving the same slug finds no row for its own root,
the rebuild fires, and `roadmap_migrate` refuses `slug_collision`. The
append refuses with it, and the error names the remedy: `op:"reroot"`
if the project moved, else write the roadmap from the owning root. Skipping the rebuild would
let two trees allocate from different floors and issue one id twice.
The store's render, `ROADMAP.md` plus `docs/roadmap/*.md`,
carries every public item. The
render is to copy each prefix's floor into the header too, in the form
below, and the rebuild to restore it. The mark carries the source store's
floor for each prefix. So it covers an id the files no longer show, such
as an `internal` item's or one a re-migration deleted, wherever that
store's own floor covers it.

**The header mark's form.** Only an `ants-v1` render writes it, since
the rebuild serves store-migrated projects alone. It is one line directly
under the generated-file notice, in the project's roadmap file only. A
`docs/roadmap/*.md` archive carries none.

```markdown
<!-- ants-roadmap-id-high-water: ANTS=5644 -->
```

- Each pair is `KEY=N`. `KEY` is a prefix as the **Prefix** bullet above
  defines it, or a synthesis counter's `<prefix>#S` (ANTS-4500).
  `N` is decimal digits.
- Pairs are separated by one space and sorted by key in byte order, so
  two renders of one store write the same line.
- The pairs cover every prefix the store knows for the project. That is
  each `id_high_water` row's key, read up to `#S` for a counter key, and
  each prefix a stored item's id carries: its text before a final `-` and
  digits, or `-S` and digits, of any width. An id with neither tail
  carries none. A prefix the
  **Prefix** bullet does not admit gets no pair.
- Each such prefix `P` gets the pair `P=N`. `N` is
  `RoadmapStore::allocationFloor` for `P`: the greater of its row and the
  highest id a stored item holds, `internal` items included, and 0 where
  neither exists. `P` also gets `P#S=N` where the store holds a `P#S` row
  or a `P-S` id. That `N` is the greater of the row and
  `RoadmapStore::maxSynthesisedId`. With no pair, the render writes no line.
- A reader takes the line directly after the notice. A line that does not
  open with `<!-- ants-roadmap-id-high-water:` means the file has no mark,
  and the reply says nothing of it. A mark line it cannot parse is ignored
  whole, and the rebuild's reply says so: `store_rebuilt.id_mark` is
  `ignored_unparseable`, against `applied` for a mark it used. Either way
  the floor comes from the files' ids alone.
- The rebuild raises each pair's row to its `N` before its load allocates
  any id, creating the row where it is absent; the rebuilt items floor the
  rest through
  `RoadmapStore::allocationFloor`. Each prefix the mark carries then
  floors at least as high as in the source store.
- **Only that rebuild applies the mark.** A by-hand `roadmap_migrate`
  ignores it. On a machine with no store row, migrating by hand creates
  the row without the mark's floors, and the rebuild then never fires.
  So let the first append rebuild the store instead.
- **Accepted cost** (decided by the user 2026-10-11, ANTS-5638): a rebuilt
  row can sit higher than the source store's, or exist where it had none,
  so `RoadmapStore::idPrefixFor`, which picks the busiest row, may pick
  another prefix.
- Migrating the file drops the mark line rather than keeping it in the
  root section's intro, so the render always writes the mark fresh from
  the store.

`tests/features/roadmap_id_high_water_mark` checks this form and the
rebuild.

`id_strategy: "stable_prefix"` (a caller-supplied string id such as
`Ts20-SP6`) consults neither carrier and raises neither, on either path: a
stable string id is not a counter value, and seeding a counter from one
would corrupt the next counter-project allocation. Such an id need **not**
match the `-\d+` grammar above — that grammar governs the ids this scheme
*allocates*, not the ones a caller pins, and failing it does not make the id
malformed (`roadmap-data-model.md` § 7.1 states what it is worth instead).

This is the **interim** rule, named as such because the cutover is not
finished: [`roadmap-data-model.md`](roadmap-data-model.md) § 8 records that
once the store's export is published on a cadence (ANTS-3794), the export
becomes the authoritative floor for a store-migrated project.

**Why the interim is an interim: `internal` ids reach no committed file.**
`roadmap-data-model.md` § 7.5 keeps `internal` items off the render by policy,
so their ids appear in no `ROADMAP.md`, archive or CHANGELOG. The store's
floor counts them; a corpus scan, on a machine without the store, cannot.
The header mark above carries their floor. The
export (ANTS-3794) is not subject to that exclusion, which is why it
supersedes both.

**Illustrative only — this is NOT the allocation path.** It shows the
counter's shape, not how an id is issued: real allocation goes through
`roadmap_log`, which on the counter path takes the lock above and floors to the
committed corpus.

```bash
# What the counter file holds -- NOT an allocator.
cat .roadmap-counter        # e.g. 42  ->  the last id issued was PROJ-0042
```

**Extended into an allocator — reading the counter, adding one, formatting the
result — it reissues live ids on a fresh clone**, where the gitignored counter
is absent, the read yields nothing and the next id is `PROJ-0001`: the exact
failure the two rules above promise is impossible. This block deliberately
does not show that form. (Adopted from the global copy 2026-08-12; this file
previously shipped the runnable version.)

#### 3.5.2 Insertion order vs numbering

This is the rule that everything else hangs on:

> **Execution order is positional. Numbering is identity.**

Items in a section are executed **top-to-bottom**, regardless of
their IDs. The ID identifies the bullet permanently; the
position in the file declares its priority. When new items are
inserted (e.g. a `check-code` finding):

1. **Insert at the position they should be tackled.** A
   CRITICAL audit finding goes near the top of the active
   release block (under the Tier-1 heading if one exists). A LOW
   finding goes lower. The author *chooses* the position based
   on priority. **§ 3.5.4 step 1 is the one exception**: open review
   findings are worked before everything else, in `Priority:` order, and
   position only breaks a tie among them.
2. **Assign the next free ID.** Don't shuffle existing IDs to
   keep the section monotonic — that's the anti-pattern this
   sub-spec prevents.
3. **Document the priority in the bullet body.** A line like
   `Priority: 1 — security blocker` makes the position choice
   auditable. The field is a band `1`–`5`; the prose after the
   dash is the reason, not the value. **The band says how much harm the
   problem does, whatever word its reviewer used**:
   - `1` critical — a shipped feature is broken, data can be lost, or a
     security hole is open by default;
   - `2` high — a real fault on a path many users take;
   - `3` medium — a fault on an uncommon path, or code or text that would
     mislead the next change;
   - `4` low — a real problem with little effect;
   - `5` — unused by reviews, free for the author.

   So a readability finding is rarely above `3`. An open review finding
   with no line counts as `3`. An older
   bullet carrying a severity word instead (`Priority: CRITICAL`)
   is not rewritten.

This means a section's IDs may be **non-monotonic** in document
order (e.g. `0003, 0017, 0004, 0012`). That is correct and
expected. The agent reads the file top-to-bottom and works the
items in that order, within the two tiers § 3.5.4 step 1 sets.

#### 3.5.3 Kinds and Sources

The numbering system itself is uniform — every actionable bullet
gets exactly one ID, regardless of what kind of work it
represents. But different kinds of work have different
follow-through (a documentation fix doesn't need a regression
test; a bug fix does), and different sources need
traceability (a finding from a user report should remain
attributable years later). Two metadata fields cover this without
adding complexity to the bullet's surface form — `Kind:` required
as of v1.1 and `Source:` as of v1.2 (§ 3.5). `Source:` was optional
until 2026-09-09; the reason it stopped being is below.

**Recognised `Kind:` values:**

| Kind | Meaning | Follow-through |
|------|---------|----------------|
| `implement` | New code for a planned feature | tests + changelog + docs |
| `feature` | User-visible capability addition (alias for implement; preferred in UX-facing bullets) | tests + changelog + docs |
| `enhancement` | Incremental improvement to an existing feature | tests + changelog |
| `fix` | Code change to repair a bug | regression test + changelog |
| `audit-fix` | **Old items only.** A fix from an audit; write the natural kind instead | regression test + changelog |
| `review-fix` | **Old items only.** A fix from a review; write the natural kind instead | regression test + changelog |
| `doc` | New / updated documentation, no code | changelog if user-facing |
| `doc-fix` | Documentation correction (typo, stale ref, drift) | no test, changelog optional |
| `refactor` | Code reshape with no behavior change | tests must still pass; usually no changelog |
| `test` | Test-only change (new spec, new fixture, harness improvement) | no changelog |
| `chore` | Housekeeping (deps, build flags, generated files) | no test, changelog optional |
| `release` | Version bump, packaging files, tag | drives the release skill |
| `perf` | Performance improvement (latency, throughput, memory) | benchmark or before/after in changelog |
| `security` | Security hardening, CVE fix, permission change | changelog + advisory if public |
| `investigate` | Triage / root-cause work that may not produce code | investigation note or roadmap annotation |
| `research` | Exploratory / feasibility work | journal artifact or decision doc |
| `accessibility` | A11y fix or improvement | changelog if user-facing |
| `optimize` | Resource or algorithmic optimisation (overlap with perf; prefer perf for latency) | changelog optional |
| `package` | Packaging, distribution, installer, Flatpak/AUR/Homebrew changes | release notes |
| `marketing` | Website, README, social, demo video, launch post | no test |
| `ux` | UX or interaction design work | design doc or mockup |

**`Kind:` and `Source:` are ORTHOGONAL axes and neither substitutes for
the other.** `Kind:` says what sort of work an item is; `Source:` says
where it came from. A review, an audit or a user report can produce work
of any kind, so provenance cannot be expressed by choosing a kind.

**A review finding takes the kind of work it is, and names the review in
`Source:`** (user, 2026-12-23). A bug is `fix`, a security hole `security`, a
suspected bug nobody has confirmed `investigate`. No new item is written as
`review-fix` or `audit-fix`; old ones stay valid and are not rewritten. The
changelog line of a finding's fix cites its source. `roadmap_log` warns
when a new item takes either kind: `kind_ignores_review_provenance`, with
`suggested_kind` `fix`. The item is written as given.

**Required as of v1.1** — every actionable bullet declares its
`Kind:` explicitly, even when the surrounding section makes the
default obvious. Section context is a hint for human readers;
machine consumers (the Roadmap dialog, the App-Build runner,
any tooling that filters / counts / reports by Kind) need the
field on every bullet so the parser stays simple and one-pass.
A backfill pass over the active roadmap is a `Kind: doc-fix`
item.

**Recognised `Source:` values:**

| Source | Meaning |
|--------|---------|
| `planned` | On the roadmap from project design. The default value, and **written explicitly as of v1.2** — it is assumed only for bullets predating that version. |
| `user-YYYY-MM-DD` | User report on date YYYY-MM-DD |
| `<skill>-YYYY-MM-DD` | **Every review finding**: the skill that found it, then the date the review ran. The skills: `review-code`, `review-readability`, `review-tests`, `review-contract`, `review-contract-set`, `review-skill`, `review-agent-rules`, `review-readme`, `review-ledger`, `check-code`, `check-doc-facts`, `check-dependencies`, `verify-delivery`, `verify-instructions`, `debt-sweep`, and Claude Code's own `code-review` and `security-review`. |
| `review-external-<who>-YYYY-MM-DD` | A review by another project, tool or person outside those skills |
| `static-analysis` | cppcheck / clazy / semgrep / ruff / bandit ad-hoc |
| `regression` | Item was previously ✅ but a later change broke it |
| `external-CVE-NNNN-NNNN` | Public CVE / advisory triggering this work |
| `upstream-<dep>` | Driven by a dep / library upstream change |

**This table is an OPEN vocabulary, not an enum.** A value outside it
conforms, provided it is a stable lowercase-dash token — date-suffixed where
the origin is an event. `Kind:` is closed (§ 3.5 pins it to the values
above, and the store enforces them with a CHECK constraint); `source` has no
such constraint in the store and none is intended. **A trailing period is
stripped at extraction**, so `Source: planned.` and `Source: planned` store
the same value — the canonical bullet writes the period because the trailer
ends a sentence, and the tokens here are listed bare. Verified by
`roadmap_query_source_filter` INV-6, whose fixture writes the period and
asserts the value without it. It matters for the recipe below: a
`COUNT(DISTINCT source)` would otherwise split one origin in two. The store
holds far more
distinct values than this table lists — reproduce with
`SELECT COUNT(DISTINCT source) FROM item` against the roadmap store — so a
validator that rejects an unrecognised value would reject most of the
corpus. What the table fixes is the PREFIX conventions, because
`roadmap_query`'s `source` filter matches by prefix — an origin spelled two
ways partitions into buckets that never meet.

**An umbrella review is not a source.** A "full review" runs several skills:
its name goes in the section heading (§ 3.8), and each item names the skill
that found it.

**Old spellings are read as reviews, and stored items keep them**:
`full-review`, `indie-review`, `code-quality-review`, `codebase-review`,
`review-codebase`, `code-audit`, `audit`, `test-review`, `test-audit`,
`readability-review`, `doc-review`, `cold-eyes` and their like, each with its
date. Do not write one on a new item. `RoadmapParse::sourceOrigin` holds the
full list, and reads the text before the first space, comma, bracket, colon,
plus or date. `roadmap_query`'s `from_review` argument filters on its answer,
so one call finds every spelling.

**`roadmap_log` corrects an old spelling that has one current name**, on an
append and on an edit of the field: `indie-review-2026-05-13` is stored as
`review-code-2026-05-13`, and the reply carries `source_normalized` with
`from` and `to`. An append corrects a `Source:` line of the body too, with a
warning marked `in: "body"`; a mention inside a sentence stays. A name that
looks like a review and has no such match is stored as given, with
`unknown_review_source`. An import corrects nothing.

Most `/debt-sweep` findings get fixed inline during the sweep
itself (the skill's "trivial" bucket goes straight into a
`chore: post-X.Y.Z debt sweep` commit) and never reach the
roadmap. Only items the user must rule on (the "behavioural"
bucket) or items deferred as out-of-scope land here. Use
`🧹 Debt-sweep fold-in (YYYY-MM-DD)` as the section heading and
`Source: debt-sweep-YYYY-MM-DD` on every bullet.

**A bullet with no `Kind:` / `Source:` reads as implementation work
for the planned roadmap (`Kind: implement`, `Source: planned`).** This is a
CLASSIFICATION rule, and WHERE IT IS MATERIALISED DIFFERS BY BACKEND — a
reader that assumes one behaviour on both is wrong on one of them.

**On a file-parsed bullet nothing invents the value.** An absent `Source:`
comes back from `roadmap_query` as the EMPTY STRING, which is what § 3.10.2's
adapter contract states, and a `source:"planned"` filter does not collect
such a bullet. Verified 2026-09-09 and locked by
`tests/features/roadmap_query_source_filter` INV-7.

**On migration into the store it IS materialised.** The `source` column is
`NOT NULL`, so migration applies the default and records that it did —
`roadmap-data-model.md` § 3.3 owns that rule. So a store-migrated project's
pre-v1.2 items DO collect under `source:"planned"`, and the same logical
bullet answers that query differently either side of a cutover.

The consequence for anyone writing a v1.2 conformance sweep: **do not look
for an empty `source`.** It finds every missing bullet on a file-backed
project and none on a migrated one, where the defaulted flag is the thing to
read. **The rule is a reader-side fallback and
not permission to omit the field.** § 3.5 makes `Kind:` a required piece as of v1.1 and
`Source:` as of v1.2; a newly authored bullet missing either does not
conform, even though every reader will still classify it. The fallback
covers bullets predating each field — pre-v1.1 for `Kind:`, pre-v1.2 for
`Source:` — because each was introduced against a corpus that predates it,
and a large share of that corpus carries no `Kind:` at all. Dropping those
items, or refusing to read them, was never an option.

#### 3.5.4 LLM-agent execution contract

When an LLM agent (Claude Code, Codex, etc.) is told *"work the
roadmap"*, it MUST:

1. Read the file top-to-bottom. **Then take review findings first, whatever
   their kind** (user, 2026-12-23): a 🚧, else a 📋, whose
   `Source:` names a review (§ 3.5.3), or whose declared `Kind:` is
   `review-fix`, `audit-fix` or `doc-fix`, in any version,
   phase or hoisted fold-in `##` block whose heading does not read
   `shipped`. **Take the lowest `Priority:` number first** (§ 3.5.2), and
   document order within one band. Skip an item on step 3's terms (💭, blocked). Only when none is
   workable, go on to step 2. **This outranks position** (§ 3.5.2), which
   orders the other items among themselves. It reads the bullet's own
   fields, never the section heading.
2. Skip past `##` release blocks until it finds the **active
   release**: the lowest version `##` that contains any workable 📋 or
   🚧 (step 3) and whose heading does not read `shipped` — § 3.7 makes
   a shipped block read-only and hides its items from the viewer's
   filters, so selecting one gives the agent work nobody can see. On a
   file with **no version `##` block at all** (§ 3.2), the same test
   picks the **lowest-numbered `## P<NN>` block** instead.
   **Compared as integers**: the `(major, minor, patch)` triple for a
   version block, an absent patch reading as 0, and `(phase, sub)` for
   a phase designator, an absent sub reading as 0, so `P07.5` ranks
   between `P07` and `P08`. Lexical sort is wrong: `0.10` sorts below
   `0.9`. A patch stream (`## v0.7.x`) ranks above every numbered patch
   of its minor and below the next minor.
   **On a file carrying both shapes** the version blocks win (§ 3.2):
   its phase blocks are worked as extra theme sections of the active
   release, after that release's own themes. Where no version block
   qualifies, fall through to the phase blocks rather than stopping.
   **Stop only when no block of either shape qualifies** — no block
   holds a workable 📋 or 🚧 — and report that there is no workable
   item. Do not advance to a later release and do not promote a 💭:
   each invents work the file does not offer.
   **Numbered, not first in document order.** A phase roadmap may
   interleave `## FP<NN>` fold-in and `## DS<NN>` debt-sweep blocks
   above and below the phase sequence, so position does not track the
   sequence and reading top-to-bottom selects a fold-in as the active
   phase.
   Those blocks carry no phase number and are never selected: they
   are § 3.8 fold-ins hoisted to `##`, so treat each as an extra
   theme section of the active block, release or phase, worked in
   step 3 after that block's own themes.
3. Within the active release, find the first 🚧 bullet under each
   `###` theme section, else the first 📋. ✅ and 🚫 are closed and are
   never worked, and 💭 is not workable: skip it. **Skip a bullet whose
   `Blocked-by:` names an item that is not closed (✅ or 🚫)** (§ 3.5).
   That item cannot start. It is not workable, and its status is
   unchanged.
4. Tackle bullets in document order — *not* in ID order.
5. When inserting new bullets (e.g. from an audit), follow
   §3.5.2.

Do **not** "jump around" by ID. Do **not** reorder existing
items to fit a perceived priority — let the human author make
priority decisions through positioning, within the two tiers step 1
sets.
### 3.6 Current-work signaling

The Roadmap dialog marks a bullet as "currently being tackled"
using three signals OR'd together:

#### 3.6.1 Primary — 🚧 status emoji

Author flips the bullet's emoji from 📋 to 🚧 when starting, and
from 🚧 to ✅ when shipping. This is the **canonical,
author-controlled** signal — every other mechanism is an
augmenter.

**One bullet, one author.** A repository should have at most a
small handful of 🚧 bullets at any time (typical: 1–3). Many 🚧
bullets is a smell — either work is fragmented or the author has
stopped shipping.

#### 3.6.2 Secondary — `CHANGELOG.md` `[Unreleased]` block

The viewer reads the project's `CHANGELOG.md` for an
`[Unreleased]` section (Keep-a-Changelog convention; see §4).
Bullets in `[Unreleased]` are fuzzy-matched against ROADMAP
bullet headlines (lowercase, hyphens as spaces, punctuation
stripped). Matches get the highlight even if their emoji hasn't
been flipped to 🚧.

This catches the case where the author writes the changelog
entry before updating the roadmap.

#### 3.6.3 Tertiary — recent commit subjects

`git log -n 5 --format=%s` is read from the current branch, and the
merge, revert and release-bump subjects are then dropped **from those
five** — the limit is applied before the filter, not after. So the set
matched is *at most* five subjects and is usually smaller; after a
release, or after a merge-heavy stretch, it can be empty, and the signal
then says nothing rather than reaching further back. The survivors are
fuzzy-matched against bullet headlines; a match adds the highlight.
(`recentCommitSubjectsFrom`, run by `refreshRecentCommitsIfStale`,
`src/roadmapdialog.cpp`.)

Useful for "I just committed this; mark it as in-progress before
I write the changelog" workflows.

### 3.7 Release blocks

A release block is a `##` heading naming a version, optionally followed
by a theme and a target date:

```markdown
## 0.7.0 — shell integration (target: 2026-06)

**Theme:** OSC 133 + trigger system + project-audit dashboard.
```

The `**Theme:**` line is optional but recommended — it gives
the filter dialog one-line context per release. **The target date is
optional too**, and § 3.2's example omits it: add `(target: YYYY-MM)`
once there is a date worth stating.

Released versions move from `(target: YYYY-MM)` to
`shipped (YYYY-MM-DD)`. **A block that never carried a target date has
no substring to replace: append `— shipped (YYYY-MM-DD)` to the heading
instead.** Either way the heading then reads `shipped`. The viewer treats released blocks as
read-only: items under them are expected to be ✅ or 🚫 and
don't appear in the 📋/🚧/💭 filters.

### 3.8 Findings fold-in subsections

When an external review produces new items — `check-code`,
`review-code`, a documentation review, a user bug report,
static-analysis run, an upstream advisory — fold them into a
dedicated `###` subsection inside the active release block, with
date and source stamped on the heading. The pattern is the same
regardless of where the finding came from; only the theme emoji
and heading wording change.

```markdown
### 🐛 Regressions reported post-0.7.55 (user, 2026-04-28)

- 📋 [ANTS-0512] **Background-tasks button no longer shows up.**
  …

### 🔍 Audit fold-in (2026-04-28)

- 📋 [ANTS-0518] **SARIF export not atomic.** …

### 🔍 Code review fold-in (2026-04-23)

- 📋 [ANTS-0521] **TerminalGrid / TerminalWidget cohesion smell.**
  …

### 📚 Documentation review fold-in (2026-04-15)

- 📋 [ANTS-0530] **PLUGINS.md OSC 8 surface mismatches code.**
  Doc says `osc-8-handler`, code uses `osc8-handler`.
  Kind: doc-fix.
  Source: review-contract-2026-04-15.
  Priority: 3 — a plugin author copies the wrong name.
  Lanes: docs.

### 🐛 Static-analysis fold-in (2026-04-12)

- 📋 [ANTS-0535] **cppcheck `nullPointerArithmetic`.** …

### 🧹 Debt-sweep fold-in (2026-04-28)

Trivial findings were fixed inline during the sweep — see
`chore: post-0.7.55 debt sweep` commit. The bullets below are
the "behavioural" findings the user opted to defer.

- 📋 [ANTS-0540] **`tests/features/vt_throughput/` invariant
  list grew but spec.md unchanged.** Kind: test.
  Source: debt-sweep-2026-04-28. Lanes: tests.
- 📋 [ANTS-0541] **`README.md § Plugins` references removed
  `ants.fs.read`.** Kind: doc-fix.
  Source: debt-sweep-2026-04-28. Lanes: docs.

### 📝 Cold-eyes 2026-04-30

> Docs reviewed: N. Loops to clean: L. Findings fixed: F.

- Flat bullets, no tier grouping (every finding was already
  fixed in-place by the cold-eyes orchestrator — this subsection
  is the audit trail, not a backlog).
- Use the `📝 Cold-eyes <YYYY-MM-DD>` heading (no parenthesised
  date suffix; the date is in the heading itself). The blockquote
  line gives reviewers a one-line summary.
```

Conventions for any findings fold-in:

- **Choose the theme emoji from §3.4.** 🐛 for bug-shaped
  findings, 🔍 for audit/review fold-ins as a whole, 📚 for doc
  reviews, 🔒 if security-only, 📦 if packaging.
- **Date-stamp the heading** — `(YYYY-MM-DD)`.
- **Source-stamp the heading** — `(user, …)`, `(audit, …)`,
  `(review-code, …)`, `(static-analysis, …)`,
  `(cppcheck, …)`, etc.
- **Severity in `Priority:`, not in the headline** — § 3.5.2 step 3 says
  what each band means. An older headline that opens with a severity word is
  not rewritten.
- **Position by priority** — a lower `Priority:` number goes above a higher
  one.
- **A section heading never substitutes for `Kind:` or `Source:`.** The
  canonical bullet carries `Kind:` **and** `Source:` explicitly on every
  actionable item (§3.5.3); section context is only a human hint, never a
  substitute for a required field. A source-stamped fold-in heading is the
  case this is most often got wrong on, and it is the case v1.2 exists to
  end.

### 3.9 Archive rotation

**On a versioned roadmap, every minor or major bump rotates**, whatever
the file weighs. Nothing rotates within a minor: splitting an open minor
would move bullets that are still being edited, and § 3.5.1's ID
stability is worth more than the bytes. A phase-block roadmap's occasion
is phase closure instead, owned by the phase bullet below. Every
unqualified mention of a bump or `cut-release` in this section is the
versioned rule.

Split **every** closed minor still in the file into its own archive file.
A minor is closed when every item under it is ✅ or 🚫, whether or not a
release was ever tagged from it. A roadmap whose earlier bumps rotated nothing can hold several. **About
150 KiB is a review trigger, not a gate.** A file past it is a sign that
rotation is not happening, so find out why. A file past it while its
current minor is still open has nothing eligible to rotate, and that is
not a breach.

The convention:

- Archives live at `<project root>/docs/roadmap/<MAJOR>.<MINOR>.md`
  — one file per closed minor version, named verbatim
  (`0.5.md`, `0.6.md`, `0.7.md`). `ROADMAP.md` sits at the project root
  too: the id floor reads `<root>/ROADMAP.md` and `<root>/docs/roadmap/`
  (`corpusHighWater`), the migration reads the same archive folder
  (`findRoadmaps`), and the
  viewer looks beside `ROADMAP.md`, which is then the same folder.
- **A retirement record lives under `<project root>/docs/history/`**,
  never `docs/roadmap/`. It is a dated note of sections retired from the
  roadmap, such as phase blocks folded into release blocks, and not an
  archive of items. The migration skips any other file under
  `docs/roadmap/` with an `archive_unrecognised` note, and neither the
  migration nor the id floor reads `docs/history/`. So keep every item
  on the roadmap or in an archive, and let the record only describe
  them. Decided by the user 2026-10-11 (ANTS-5639).
- File names follow the **case-sensitive regex**
  `^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.md$`. No leading `v`, no
  `roadmap-` prefix, no zero-padding (`0.7.md` not `00.07.md`), **no
  patch suffix** (`0.7.0.md` is rejected — archives are per-minor
  only). Not every reader enforces the padding rule: the viewer's
  `parseArchiveFilename` compiles `^(\d+)\.(\d+)\.md$` and loads
  `00.07.md`.
- Tooling that reads archives sorts numerically by the
  `(major, minor)` integer tuple, descending — lexical sort breaks
  on minor 10 (`0.10` < `0.9` lexically). Numeric sort is the
  contract; the naming rule (above) is what makes it parseable.
- **A pre-1.0 roadmap using phase blocks (`## P01 — …`, § 3.2)
  rotates on a closed *phase*, exactly as a versioned one rotates
  on a closed minor.** Archives live at
  `<project root>/docs/roadmap/<designator>.md` with the
  designator copied **verbatim** from the heading — `P01.md`,
  `P07.5.md` — under the case-sensitive regex
  `^P[0-9]+(\.[0-9]+)?\.md$`. Verbatim is what keeps one name per
  block: the zero-padding width is the project's business, and
  copying it means `P01` can never also archive as `P1`.
  **On a store-migrated project an archive's section slugs carry a
  prefix taken from its file name** (ANTS-3766 § 2.3): `<M>-<N>` for a
  version archive (`0.6.md` → `0-6`), and for a phase archive the
  designator lower-cased with `.` written as `-` (`P01.md` → `p01`,
  `P07.5.md` → `p07-5`). A phase prefix starts with a letter and a
  version prefix with a digit, so the two classes never share a prefix.
  **Phase archives sort as a separate, strictly older class** —
  every version archive first, descending by `(major, minor)`, then
  every phase archive, descending by `(phase, sub)` with an absent
  `sub` reading as 0. The two cannot share one key space: `P01.md`
  and `1.0.md` both parse to `(1, 0)`. Two classes need no tiebreak,
  because § 3.2 makes phases pre-1.0 only and promotion one-way, so
  no phase can postdate any version block.

  **The occasion is the phase closing, not a bump.** A pre-1.0
  project on phase blocks may never bump a version at all, so
  keying rotation to `cut-release` as the next bullet does would mean it
  never fires. A phase is closed when every actionable bullet under
  it is ✅ or 🚫 — no 📋, no 🚧 and **no 💭**, that last being live
  research-phase work (§ 3.3) which archiving would hide from
  `roadmap-query` and so from every agent working the file. **Every
  closed phase rotates except the highest-numbered one in the file,
  which always stays**: it is where new work is filed, and stating
  it that way also settles the all-closed file — no phase is active,
  and rotation still has a referent. The size figure does not gate
  it either: a closed phase rotates whatever the file weighs.

  **`## FP<NN>` and `## DS<NN>` blocks do not rotate on their
  own.** They are § 3.8 fold-in subsections that some projects
  hoist to `##`; they carry no phase number, so there is nothing to
  name an archive after and no position saying which phase they
  closed with. File a fold-in where § 3.8 puts it — inside the
  block it was raised against — and it rotates with that block.
  **A project already carrying hoisted `##` fold-ins moves them back
  in order to archive them** — the heading's date and source (§ 3.8)
  say which block each was raised against. Until moved they stay in
  `ROADMAP.md`.

  **Every reader accepts the phase name**:
  `RoadmapFoldIn::archivedIds` (`src/roadmapfoldin.cpp`), which answers
  the query verb's `archived_ids`; `parseArchiveFilename`
  (`src/roadmapdialog.cpp`), the viewer; and the migration, whose
  discovery, `planFrom()` slug prefix and `isPlaceableSourcePath` all
  read names through `RoadmapMigrate::parseArchiveName`
  (`src/roadmapmigrate.cpp`). So a hand-authored roadmap may rotate a
  closed phase by hand. A store-migrated one rotates it with
  `rotate_minor`'s `phase` argument (below), because a hand snip is
  discarded at the next render.

  > Global `roadmap-format.md` § 3.9 said until 2026-08-13 that
  > phase roadmaps do not rotate and should promote to release
  > blocks instead. A corpus re-scan that day found four projects
  > live on phase blocks — LocalWebServerManager (17 blocks, 2881
  > lines), finbreak (14, 6472), Games_Hub (3, 556),
  > Ants_Projects_Hub_Website (2, 253) — with finbreak up 99 lines
  > on the 2026-08-12 count and 373 on the 2026-08-10 one. Promoting would have
  > all four rewrite a plan sequence (`P01 Bootstrap` … `P13
  > Packaging`) as a release sequence, which is a different
  > organising axis rather than a rename. The cost that answer was
  > avoiding — a second archive naming scheme — is one added regex
  > reusing the sort contract already stated. Decided here per
  > CFG-0069 and raised into the global copy (ANTS-4073).
- **A closed `##` section that names no version, and has no release block
  to rejoin, archives to `<project root>/docs/roadmap/unversioned.md`.**
  `place_by_release`'s `unknown_section` is the case. Every such section
  shares that one file, as a minor's blocks share its archive. The literal
  name cannot collide with a version or phase name. Its slugs carry the
  prefix `unversioned-`. It sorts as its own class, after every version
  and phase archive. Hoisted `## FP<NN>` and `## DS<NN>` fold-ins keep the
  rule above, and phase blocks the phase rule. A section still holding an
  open item, 💭 included, does not move. On a store-migrated project the
  move is `roadmap_log op:"archive_section"` (ANTS-6737).

  Every reader of `docs/roadmap/` accepts the name: `archivedIds`,
  `parseArchiveFilename`, the migration (via
  `RoadmapMigrate::parseArchiveName`), and
  the id floor (`corpusHighWater`), which reads every `.md` there. Agreed
  with claude-config 2026-11-10.
- **On a versioned roadmap** rotation happens at bump time on a
  minor or major bump only. Patch bumps don't rotate. On a
  hand-authored roadmap the bump recipe (`.claude/bump.json` on each
  project) owns the snip-and-create step. On a store-migrated one
  rotation is a store operation (`rotate_minor`, below).

  **A block belongs to the minor its heading names, not the minor its
  work shipped in.** The heading's release designator is `<M>.<N>`,
  optionally after a `v`, followed by the end of the title, a character
  that is neither a digit nor a `.`, a `.` and a digit, or `.x` (a patch
  stream) not followed by a letter, digit, `_` or `.`. **A title that also
  names another minor's patch stream, `<M>.<N>.x`, names no single minor**
  and stays. So `## 0.7.0`, `## 0.7.12 — …`, `## 0.7.50–0.7.59 — …` and
  `## v0.7.x — patch stream` are all minor 0.7; `## 0.70.0` is not; and
  the signpost `## 0.5.x and 0.6.x — archived` is neither 0.5 nor 0.6.
  A passing mention of another release, as in `## 2.1.0 — after 2.0`,
  does not count. `rotate_minor` applies this rule, and
  `tests/features/roadmap_rotate_minor` INV-4 checks it.

  Rotation is content-preserving: every block of the closed minor, with
  its sub-headings and bullets, moves to `docs/roadmap/<closed>.md`
  byte-identical, whether or not the blocks are next to each other, and
  is then removed from `ROADMAP.md`. **Patch blocks move too** —
  moving `<closed>.0` alone would leave the patch releases behind.

  **Open work moves forward first.** Before rotating, each bullet under
  the closed minor that is neither ✅ nor 🚫 is re-filed into the new
  minor's block, keeping its id (§ 3.5.1). On a store-migrated project
  that is `roadmap_log op:"amend_field"` with `field:"section"`. This is
  the one point where moving an open bullet is correct: the minor it was
  filed under has ended. **Never archive an open bullet** — the archive
  takes live work out of `roadmap-query`'s reach, which is why the phase
  rule above excludes 💭 too.
- The viewer (Ants Terminal's `RoadmapDialog`) reads archives only
  on demand — when the user picks the History preset or types in
  the search box. Default render stays cheap.
- The `roadmap-query` IPC verb (Ants ANTS-1117) returns bullets only
  from the current `ROADMAP.md`. Archives are dialog-only by contract
  **for the result set**: the verb does read `docs/roadmap/`, and
  reports a requested id it finds there under `archived_ids`, with
  `archived_sources` naming the file.
  **The contract survives cutover, carried differently.** On a
  store-migrated project there is no "current file" to read, so
  archive scope stops being a consequence of which file is parsed
  and becomes an explicit choice by the caller: the read seam takes
  an include-archive flag and, when it is not set, returns only
  sections with no archive path. Same result set, chosen rather
  than implied.

Spec for the viewer's archive-load path:
[`tests/features/roadmap_viewer_archive/spec.md`](../../tests/features/roadmap_viewer_archive/spec.md)
(Ants project; the standard owns the layout, the spec owns the
viewer behaviour).

**On a store-migrated project (§ 3.5.1), rotation is a store write and the
snip-and-create step above does not apply.** Everything else here still holds:
the naming regex, the per-minor rule, the numeric sort, and the archives' place
in the committed corpus are unchanged, and the archives are still real files at
the same paths. What changes is who writes them. Both `ROADMAP.md` and
`docs/roadmap/*.md` are rendered from the store, which records per section the
file it belongs to — so rotating a closed minor means **reassigning that
minor's sections to the archive path and re-rendering**, after which both files
land with their content preserved. Snipping the markdown by hand instead is
discarded at the next render, silently and with no error, which is the failure
this paragraph exists to prevent. `roadmap-data-model.md` § 8 owns the
reasoning.

The operation is **`roadmap_log op:"rotate_minor"`** (Ants ANTS-4070), taking
the closed `<MAJOR>.<MINOR>`, or, given `phase` instead, the closed phase's
designator (`P02`). It refuses the highest-numbered phase still in the live
file, which the phase bullet above keeps. **It does not enforce the
rotation event**: a minor with nothing open can still be the current one, so
call it from a bump recipe, on a minor or major bump only. Ants Terminal's
`.claude/bump.json` does (ANTS-4081).
Three things about it are part of this convention rather than that project's
implementation detail:

- **The archive path is derived, never passed** — `docs/roadmap/<M>.<N>.md`
  or `docs/roadmap/<phase>.md`,
  relative to the **project root**, so the naming regex above stays stated in
  one place. A caller-supplied path could name a file the migration's own
  archive discovery then refuses to read back.
- **Sections are selected by TITLE**, by the release-designator rule in
  the versioned bullet above, or for a phase by its designator verbatim —
  the same rule a hand rotation follows.
- **A moved section is re-slugged**, because the import prefixes every archive
  slug with its file's prefix (the phase bullet above states both forms). Reassigning the path alone would leave the store
  holding a slug no re-import derives, and the next import would add a second
  section beside the first.

It refuses rather than guessing: a minor still holding an open item
(`minor_not_closed`), a move that would leave the live file with no sections or
free a slug a remaining section was disambiguated out of (`bad_args`), and a
project that is not store-migrated (`op_unsupported` — there, the snip-and-create
step above is still the answer).

**It does not enforce the rotation event.** This section says rotation happens on
a minor or major bump only, and the operation cannot see a version transition —
a minor holds zero open bullets routinely, just after a patch release.
`cut-release` owns that check, because it is the only caller that knows a minor just
closed.

### 3.10 Compatibility with GFM task lists

The wider markdown ecosystem has a sibling convention — GitHub
Flavored Markdown (GFM) **task lists**:

```markdown
- [ ] Build login screen
- [x] Wire CI cache
```

GFM task lists are the canonical GitHub convention for ad-hoc
to-do tracking in markdown. **This spec's emoji-bullet format
extends GFM task lists, it does not replace them.** The
extensions are the parts that GFM doesn't model:

- A five-state taxonomy (✅ 🚧 📋 💭 🚫) instead of the GFM
  two-state checkbox (`[x]` / `[ ]`).
- Stable IDs (`[PROJ-NNNN]`) for cross-doc reference.
- Required `Kind:`, `Source:` and `Layman:` metadata lines per bullet
  (§ 3.5).

#### 3.10.1 Semantic equivalence

| GFM      | This spec     | Meaning                |
|----------|---------------|------------------------|
| `[ ]`    | 📋            | Planned, not started.  |
| `[x]`    | ✅            | Done / shipped.        |
| `[ ] 🚧` | 🚧            | In progress.           |
| `[ ] 💭` | 💭            | Idea / not yet planned.|
| `[x] 🚫` | 🚫            | Dropped, not done.     |

The two GFM states map cleanly to two of this spec's five.
GFM has no native syntax for the other three, so a task-list
roadmap carries them as an emoji after the checkbox, which is the
form `roadmap_log` writes and the tools read back.

#### 3.10.2 Reader-side adapter mode

Ants Terminal's MCP verbs (`roadmap_query`, `roadmap_log`) and
the `RoadmapDialog` viewer can read GFM-task-list roadmaps
without requiring migration. See **ANTS-1428** for the adapter
implementation; the contract is that `[ ]` / `[x]` bullets are
surfaced through the same envelope shape as emoji bullets, with
the missing fields (`Kind:`, `Source:`, etc.) returned as
empty strings rather than parse errors.

**The adapter is read-side only, and one write op does not match it.**
On a GFM-task-list roadmap, `roadmap_log op:"append"` and
`op:"append_batch"` write an ants-v1 emoji bullet, so appending leaves
the file MIXED, and the ratio moves as work is filed. (A pass-headings
roadmap is not in this class: append writes a `#### Pass` block there,
ANTS-4117, § 3.10.5.) Nothing warns. `op:"flip"` / `op:"flip_batch"` are **not** in
this class: they apply per the bullet's own format (**ANTS-3565**,
`applyGfmFlip` vs `applyAntsV1Flip`), so a flip never converts a bullet
and never changes the ratio.

Declared rather than fixed (**ANTS-4605**). The target state is that a
project is imported into the store and its ROADMAP.md is regenerated
from it, so a mixed file is transient — the render emits one dialect.
Two readers already account for the mixing: `op:"flip_batch"` resolves
locators against both sets (ANTS-3565), and § 3.10.3's conversion must
be idempotent per bullet, because the file it meets may be part-
converted already.

So a project that prefers GFM stays on GFM only while nothing appends
to it; projects that adopt the full Ants format get the extra surface.

**The supported route out of a mixed file is `roadmap_log op:"convert"`**
(**ANTS-4491**). It re-imports the project and republishes its
`ROADMAP.md` as canonical ants-v1, setting the stored `source_format` in
the same transaction as the file rewrite — neither write is safe alone,
because the reader dispatches on the FILE's detected dialect and refuses
a disagreement with the stored one, so either half on its own leaves
every read refusing.

It is idempotent per bullet: a bullet already carrying a bracket id keeps
it, which is what makes it safe against the part-converted file it will
actually meet. It accepts a source that reads as `github-task-list`,
`pass-headings` or `ants-v1` — the last because after a successful run
the file IS ants-v1, so refusing that dialect would make the op refuse
its own output. A `pass-headings` source keeps its `PASS-N-M` ids, and
refuses `id_format_required` until the project declares an `id_format`
whose `pattern` every id matches (**ANTS-6724**). Every real convert
snapshots the store first and reports the copy as `backup_path`.

`dry_run: true` previews the whole thing, including the id assignment it
would make. Prefer it: the op is a one-way bulk rewrite of a
version-controlled file that moves a counter other documents cite.

#### 3.10.3 Migration

A project that wants the full emoji-bullet format from a
GFM-task-list starting point converts through the numbered passes below,
in order — **except on a project that already has a store row, where
step 0 runs after steps 1–4 and before step 5** (the ordering rule below
explains why):

0. Add the § 3.1 format marker `<!-- ants-roadmap-format: 1 -->`, so
   the result classifies `ants-v1` deterministically rather than by
   best-effort parse — which is what selects the id carrier (§ 3.5.1).
1. Replace a checkbox followed by a status emoji with that emoji
   alone (`- [x] 🚫` → `- 🚫`, `- [ ] 🚧` → `- 🚧`), then
   `- [x]` with `- ✅` and `- [ ]` with `- 📋`.
2. Assign stable IDs (`[PROJ-NNNN]`) bottom-up, **by hand, numbering
   upward from the floor § 3.5.1's counter row states**. Not by reading `.roadmap-counter` and adding one:
   that is the form § 3.5.1 measures as reissuing live ids on a fresh
   clone, which a fresh counter is by definition. Not through
   `roadmap_log` either, because the ordering rule below forbids any
   `roadmap_log` op inside this window. Write the counter afterwards to
   match, as a cache. **This is a rule of the migration, not a reading
   of § 3.5.1's table**: by this step, step 1 may already have made the
   file classify `ants-v1` by best-effort parse, so the table cannot be
   relied on to name the carrier. It hands over to the store's floor
   once step 0 lands and the conversion is complete.
3. Add `Kind:` and `Source:` lines under each bullet (§ 3.5.3).
4. Add `Layman:` summaries (§ 3.5 Bullet structure).
5. **On a project with a store row, re-run the store migration**, so
   its recorded `source_format` becomes `ants-v1`. Without this the
   store still records `github-task-list` while the live file
   classifies `ants-v1`, and `roadmap-data-model.md` § 4.1.1 refuses
   every subsequent store write on that mismatch. This step is what
   makes the conversion *sanctioned* rather than a dialect change
   behind the store's back.

**On a project that already has a store row, do the whole conversion
in one uncommitted working-tree edit and add the marker after the hand
edits.** Store
row plus `ants-v1` is the definition of store-migrated (§ 3.5.1), so
the moment the file classifies `ants-v1` the store owns it: from
there steps 1–4 are hand edits to a generated file, which
`roadmap-data-model.md` § 10 forbids and the next render discards
silently — while the store path is unusable too, its publish gate
being unmet until step 4 fills the `Layman:` lines in.

**Deferring the marker reduces that window but does not close
it**, because the marker is not the only route to `ants-v1`: the
detector falls back to a best-effort parse, and step 1 alone —
replacing `- [x]` / `- [ ]` with emoji bullets — can be enough for
that parse to classify the file. So the ordering rule is necessary
and not sufficient; what makes it safe is that no render runs against
a half-converted tree. Do not commit, and do not invoke a store write
or any `roadmap_log` op, between step 1 and step 0.

**Step 5 is outside that window, deliberately.** It is the first store
operation after the marker lands, on a tree that is no longer
half-converted. Run before step 0, it would re-record `github-task-list`
against a file step 1 has already made classifiable as `ants-v1`, which
is the mismatch step 5 exists to clear. A project with no store row has
no window and no step 5, and may keep step 0 first.

The migration is reversible: **undo every numbered step, with step 5
undone last.** Write `[x]` / `[ ]` back (and `[x] 🚫`, `[ ] 🚧`, `[ ] 💭`
for the other three), drop the trailers and the ids (steps 4 to 1), and
remove the § 3.1 marker (step 0). On a project with a store row, then
re-run the store migration so `source_format` returns to
`github-task-list` (step 5). Undone first, step 5 would record `ants-v1`
against a file being converted away from it. Leave the marker, and the
file still classifies `ants-v1`, so the store still owns it and the next
render overwrites the reverted text. Remove it without step 5, and the
stored dialect disagrees with the file, so every later store write
refuses (`roadmap-data-model.md` § 4.1.1).
The forward window binds the reversal too: no commit, store write or
`roadmap_log` op between the first undo and step 0.

#### 3.10.4 Prefix conventions

This spec uses **one prefix per repo** (`ANTS-`, `VESTIGE-`,
…) by convention. Repos with multiple work streams sometimes
prefer **multi-prefix** schemes (`SH-`, `ED-`, `PHASE-`) for
lane visibility. Multi-prefix is permitted. Mixed-case prefixes
like `Sh-`, `Ed-`, `mame-curator-` parse, are fetched / flipped,
**and** are allocated — but allocation compares the prefix exactly,
so spell each prefix one way. Site by site:

- **Id parsing — case-insensitive.** The `roadmap-query` parser
  accepts any letter-containing, dash-then-digit token
  (`(?=[A-Za-z0-9_-]*[A-Za-z])[A-Za-z0-9][A-Za-z0-9_-]*-S?\d+`), so
  mixed-case prefixes **do** parse and can be fetched / flipped by
  id. Same regex family §3.5.1 documents — see the bullet-scan and
  `kIdIsh` patterns in `remotecontrol.cpp` and
  `RoadmapIndex::isCanonicalId`.
- **Id allocation — any case accepted, compared exactly.** The
  store's floor (`RoadmapStore::maxAllocatedId`) matches ids with
  SQLite `GLOB`, which is case-sensitive, so `Sh-` and `SH-` ids do
  not raise each other's floor. The `roadmap_log`
  `id_prefix` argument (the counter-prefix override for
  `op:append` / `op:append_batch`) is validated by the *same*
  letter-containing, case-insensitive grammar (`kIdPrefixShape` in
  `remotecontrol.cpp`), **additionally capped at 16 characters** — a
  longer prefix parses and flips but cannot be allocated. A repo can
  pin a lowercase / mixed-case prefix (e.g. `mame-curator`), and so
  mint new `Sh-` / `Ed-` ids directly.
- **`op:flip`'s `prefix_hint` takes the same shape.** `flip` and
  `flip_batch` validate it against `kIdPrefixShape` and refuse any
  other value `bad_args`. It is used *only* when injecting a caret
  anchor onto a GFM bullet that has no id — it never constrains id
  allocation. The injected anchor is lower-cased.

**A prefix may not contain `#`.** The character is reserved: a store-migrated
project keeps its synthesis counter (§ 3.5.1) in a second `id_prefix` row keyed
`<prefix>#S`, and the readers that pick a project's allocation prefix ignore any
row containing one. The exclusion is structural rather than a suffix test, so a
project whose declared prefix legitimately ends `-S` keeps its own counter.

The single-prefix rule is convention because it keeps
`.roadmap-counter` unambiguous: the file holds a single integer and
has no per-prefix form. **No per-prefix counter filename is defined,
by this standard or by any tool** — so a multi-prefix project that
is *not* store-migrated has no **per-prefix** counter carrier: every
prefix shares the one un-prefixed integer. It does **not** follow that
the counter is skipped. Allocation is `max(shared counter, per-prefix
corpus floor, store floor) + 1`, the store floor being
`RoadmapStore::allocationFloor` where a store row exists — the counter
supplies the candidate and the other two only floor it, the same `max()`
shape § 3.5.1's counter row states (`remotecontrol_roadmap_log_batch.cpp`,
`effCounter`). The consequence worth keeping is about the FLOOR, not
the source: the shared counter tracks the dominant prefix's
allocations, so a non-dominant prefix skips numbers and floors to
another prefix's mark. Neither reissues a live id, which is what the
floor is for. Do not invent a
name for one: two tools inventing different names each read zero for
the other's prefix, which reissues live IDs, and that is a worse
failure than the slower corpus scan.

That limitation is the counter carrier's alone: a store-migrated
project's `id_high_water` row is keyed per `(project, prefix)`
(§ 3.5.1), so multi-prefix is native there and needs no second file.
**A multi-prefix project is the strongest reason to cut over.**

#### 3.10.5 Heading-format roadmaps (`#### Pass N.M`)

Some projects (RetroDB-style) track work as `#### Pass N.M
<title>` level-4 headings with a `- **Status**: <word>` sub-bullet
instead of `- <emoji> [ID] **headline**` bullets (§ 3.5's order —
the ID sits immediately after the status emoji, never after the
headline). The reader classifies
these as `pass-headings` and synthesises a `PASS-<major>-<minor>
[-<sub>]` id per heading (**ANTS-1530**). Since **ANTS-2126**
`roadmap_log` also **writes** this format: `op:"append"` (needs a
`pass` arg, e.g. `"43.5"`), `op:"append_batch"`, `op:"flip"` /
`op:"flip_batch"` (locate by the synthesised `PASS-N-M` id or
`headline`), and `op:"annotate"`. Pass ids are derived from the
heading, never from `.roadmap-counter` (the counter is left
untouched). `op:"create_section"` is not yet supported and still
refuses `format_mismatch`. A `- **Status**:` of `dropped`, `abandoned`,
`wontfix` or a bare 🚫 reads as dropped; `roadmap_log` writes `dropped`.

### 3.11 ROADMAP anti-patterns

- ❌ Status emoji other than ✅ 🚧 📋 💭 🚫. Tools won't recognise
  them.
- ❌ Renumbering items when inserting. The whole point of stable
  IDs is to defeat this temptation.
- ❌ Multiple status emojis on one bullet (`✅ 📋 …`).
- ❌ Reordering bullets by ID. Position is priority; numerical
  order is not.
- ❌ More than ~3 🚧 bullets simultaneously.
- ❌ Mixing `[ ]` / `[x]` task-list syntax with the emoji
  status system on the same bullet (the formats coexist at
  file scope per § 3.10, but not at bullet scope). The one exception
  is the task-list adapter's own `- [ ] 🚧`, `- [ ] 💭` and `- [x] 🚫`
  forms, which `roadmap_log` writes to carry a status a checkbox cannot.
- ❌ Reading or bumping `.roadmap-counter` on a store-migrated
  project (§ 3.5.1). Its carrier is the store's `id_high_water`
  row; the file is stale there by construction.
- ❌ Allocating from that row **alone**, without the highest id the
  stored items hold (§ 3.5.1). Migration leaves that row absent or at 0, so a
  migrated project that has never appended through the store would
  reissue its own ids.


## 4. CHANGELOG.md format spec

A conforming project keeps a Keep-a-Changelog-style
`CHANGELOG.md` at the repo root. The format is defined at
<https://keepachangelog.com/> and pinned here as a sub-spec.

### 4.1 Structure

```markdown
# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added
- New feature.

### Fixed
- Bug fix.

## [X.Y.Z] — YYYY-MM-DD

**Theme:** one-line summary of the release.

### Added
…

### Changed
…

### Fixed
…

### Removed
…

### Security
…

## [X.Y.Z-1] — YYYY-MM-DD
…
```

### 4.2 Conventions

- `[Unreleased]` block at the top, **always** — even if empty.
  The ROADMAP viewer reads it for current-work signaling per
  §3.6.2.
- Dated sections in **reverse chronological order**.
- `**Theme:**` line is one sentence; sets the release's
  character.
- Bullets categorical: Added / Changed / Fixed / Removed /
  Security. Don't invent new categories.
- Bullets terse — one line each. Body paragraphs go in commits.
- **Cite ROADMAP IDs** in bullets when applicable: `Added: live
  search filter (ANTS-1042).`. The bidirectional link helps
  readers move between the changelog and the roadmap.

### 4.3 Release flow with ROADMAP integration

When a release ships:

1. `[Unreleased]` block contents move to a new dated section
   `## [X.Y.Z] — YYYY-MM-DD`.
2. Empty `[Unreleased]` section is left at the top (with an
   empty-state hint or just the heading).
3. ROADMAP bullets that were 🚧 flip to ✅.
4. Released ROADMAP block changes from `(target: YYYY-MM)` to
   `shipped (YYYY-MM-DD)`, or gains `— shipped (YYYY-MM-DD)` where it
   carried no target date (§ 3.7).

The `cut-release` skill automates steps 1–4.

On a store-migrated project (§ 3.5.1), the four steps split three
ways. Steps 1–2 are unchanged: `CHANGELOG.md` is not generated from
the store, so it stays authored exactly as it is today. Step 3 is a
per-bullet status flip and goes through the store's write path rather
than a text edit. **Step 4 is neither** — it rewrites a release-block
`##` heading (§ 3.7), which is a *section title*, and editing the
rendered heading by hand is discarded at the next render, silently. It
has its own store operation, `roadmap_log op:"retitle_section"`
(Ants ANTS-4070), which takes the section's slug and the new title and
**recomputes the slug from it**: a slug is derived on import from the
heading, never round-tripped, so keeping the old one would make the
store disagree with what the next import derives. The envelope reports
`previous_slug` beside the new `slug` so a caller holding the old
address learns it moved.

Nothing automatically moves shipped items into the CHANGELOG on
either side of cutover, and nothing did before.

---

## Cold-eyes loop log

Moved to [`docs/reviews/roadmap-format-review-log.md`](../reviews/roadmap-format-review-log.md).
A standard carries rules; its review history is read far less often and
was the larger half of this file.
