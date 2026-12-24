<!-- ants-roadmap-format-spec: 1.2 -->
# ROADMAP.md format spec (v1.2)

**Rule history: [`docs/history/roadmap-format.md`](../docs/history/roadmap-format.md).**

> Detailed format spec for the `ROADMAP.md` file the Ants Terminal Roadmap
> dialog parses deterministically. Extracted from
> [`documentation.md`](documentation.md) so the documentation standard
> can stay short for projects that don't use the Ants viewer.
>
> Read this file when authoring a `ROADMAP.md` bullet or any tooling that
> consumes the format. Skip otherwise.
>
> **The `CHANGELOG.md` half is [`changelog-format.md`](changelog-format.md)**,
> split out 2026-08-12 (CFG-0036) after three cold loops hit the cap on a
> document too large for one cold read. Section numbering did not change —
> § 4.x still means the changelog spec, now in that file.
>
> **Ants Terminal is upstream of this file (CFG-0069, user decision
> 2026-08-12).** `<author-machine>/<project>/docs/standards/roadmap-format.md`
> and its sibling `roadmap-data-model.md` in the same directory are where the
> format is evolved, because
> that is where the parser, the store and the migration live. **Where the two
> disagree, that pair governs and this file is corrected to match** — never
> the reverse, and never by editing theirs from here.
>
> This file is not a mirror and is not expected to be byte-identical. It is
> the copy the global foundation reads, so it carries repairs made here that
> upstream has not taken (the § 4 split above; § 3.12; § What checks this) and
> omits the store internals `roadmap-data-model.md` owns. **What it may not
> carry is an *undeclared* contradiction of upstream** — every place this copy
> knowingly says something different is listed here, and a maintainer applying
> the "corrected to match" rule above must not revert one of these without
> reading its reason:
>
> | Where | This copy says | Upstream says | Why this copy wins |
> |---|---|---|---|
> | § 3.5.1 format marker | **MUST** | **SHOULD** | **Narrowed 2026-08-18 (CFG-0064).** This row read *"§ 3.1 states no requirement"* and that was false — upstream § 3.1 opens *"A conforming file declares the format version…"*, and `roadmap-data-model.md` § 8 reads it the same way (*"its § 3.1 requires the format marker"*). So § 3.1 is **not** a divergence and this copy's REQUIRED there restates upstream in RFC-2119 caps. What is left is § 3.5.1's SHOULD. The a project session reads that as addressing arbitrary files a detector meets rather than conforming ones, which would make the pair consistent; that reading is theirs and is not settled here. |
> | § 3.5.4 / § 3.6.1 / § 3.11 which items are workable | a 🚧 carrying `Waiting-on:` is parked: it does not make a release block active, is not selected, and does not count toward the ~3 🚧 limit. Nor does a 🚧 whose `Blocked-by:` names an open item. 💭 is never selected | selects the first 🚧, else the first 📋, skipping 💭, a closed ✅ or 🚫, and a bullet whose `Blocked-by:` names an open item; it has no `Waiting-on:` | Consequence of `Waiting-on:`, a trailer this copy adds. Without the carve-out an agent selects a block whose only open item is parked and is then left with no stated next move. |
> | § 3.7 the target date | **optional** — a release block names a version, and a theme and a target date only where there is one worth stating | part of the heading: "a version + theme + target date", with only the `**Theme:**` body line called optional | The scaffold every project starts from writes `## 0.1.0 — (first release)` with no date, and § 3.2's own examples omit it, so requiring one would put the shipped skeleton out of conformance on its first line. |
> | § 3.5.1 does the allocator fold the prefix | **no** — measured at all three sites, and a live hazard | `roadmap-data-model.md` § 7.1: the row and the corpus scan "both fold the prefix" | **The two are not in the same mood, and reverting this copy would state a falsehood about the code.** Upstream states the required end state in the indicative; this copy states what the three sites do today — `corpusHighWater` matches with no `CaseInsensitiveOption`, `rlMaxExistingIdForPrefix` compares with `!=`, and `id_prefix`'s primary key is binary-collated. Both are wanted: the requirement is right and the measurement is right. Declared 2026-08-25 (CFG-0241) rather than resolved, because without a row the header's own "corrected to match" rule sends a maintainer to replace a true sentence with a false one. Widening the three sites is what closes it. |
> | § 3.3 backwards status moves | `🚧 → 📋` is permitted when something became false | the forward path only | `<pack>/workflow.md` § 7 requires it when drift invalidates the work an item rests on. Upstream has no workflow to require it. Declared 2026-10-13 (CFG-0767). |
> | § 3.5.4 step 1 which 🚧 a session resumes | `workflow.md` § 1 decides, and a session holds one item at a time | nothing | The foundation's workflow outranks the pick order. Declared 2026-10-13 (CFG-0767). |
> | § 3.8 and § 3.10.5 phase roadmaps | a fold-in may go to the active phase block; a pass block needs no `Kind:` or `Layman:`, and § 3.5.4 does not reach the pass-headings dialect | nothing | Projects on this machine use phase and pass-headings roadmaps, and these lines say how this copy's rules meet them. Declared 2026-10-13 (CFG-0767). |
>
> **§ 3.5.1's dialect-mismatch row is not in this list**: upstream's carrier
> table has no such row, but `roadmap-data-model.md` § 4.1.1 requires the
> refusal, so the row follows the governing pair rather than departing from it.
>
> **Nor is this copy's added optional trailer** — `Waiting-on:` (§ 3.5).
> An addition is not a contradiction: it is an optional
> body line that upstream's parser reads as prose, so a bullet written under
> this copy still conforms to theirs. **What an addition's *consequences* do
> is another matter, and those are table rows** — the `Waiting-on:` row above is
> exactly such a consequence.
>
> Drift is checked by `.githooks/check-copied-standards` — see
> § What checks this.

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
  - [3.12 Store-backed roadmaps](#312-store-backed-roadmaps)
- § 4, the CHANGELOG spec → [`changelog-format.md`](changelog-format.md)
- [What checks this](#what-checks-this)
- [Cold-eyes loop log](#cold-eyes-loop-log)

## 3. ROADMAP.md format spec

A shareable contract for `ROADMAP.md` files. Following this
sub-spec is **required** for any roadmap intended to render
correctly in the Ants Terminal Roadmap dialog or be parsed
deterministically by LLM agents.

The roadmap tracks work at every stage, shipped included: a
released item flips to ✅ and **stays in the file** until archive
rotation moves it (§ 3.9). The CHANGELOG is a separate,
user-facing record, not a destination bullets are moved to.

> This preamble said released work "moves out of the roadmap into
> the CHANGELOG" until 2026-08-09. Read literally by a renderer
> author it would drop every ✅ item, which breaks the headline
> matching §§ 3.6.2–3.6.3 depend on and contradicts § 3.12's
> membership rule.

### 3.1 File header

A project with no roadmap starts in the store: run `roadmap_migrate` `op:"init"`, add a release block (§ 3.2) with `roadmap_log` `op:"create_section"`, then add items to it with `roadmap_log`. Pass `id_prefix` on the first append to choose the prefix (§ 3.5.1); without it, `id_format.prefix` in `.ants/project.json` sets it, and without that, the directory name. The tools write the header below. On a store-migrated project (§ 3.5.1), do not hand-edit `ROADMAP.md`.

A conforming file declares the format version with an HTML
comment in the **first five lines**. **This is REQUIRED for conformance** —
`roadmap-data-model.md` § 8 reads it that way too — and the best-effort parse
below is a parser *tolerance* for files that are not conforming, never a
licence to omit it. A conformance checker must fail a marker-less file that claims the
emoji-bullet dialect, and judges a GFM or pass-headings file without one
(§ 3.5.1) — **no
such checker exists today, here or upstream**, which § What checks this records
as the most consequential unchecked rule in the document. A parser still reads
one:

```markdown
<!-- ants-roadmap-format: 1 -->
# MyProject — Roadmap
```

**The marker is a major-only ratchet: a v1.2 file still declares `1`.**
Point releases add requirements (`Kind:` as of v1.1, `Source:` as of
v1.2) without changing it, so **the marker cannot tell a checker which
point release a file targets** — point-release requirements are enforced
against bullets being written, not against the file's declaration.
§ 3.5.3 owns what that means for a checker.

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
so the roadmap answers *what is still needed for the next release*, which
a phase number cannot. That question is the one a roadmap is read for.
This section read *pre-1.0 projects use phase blocks, since there's no
real version to anchor to yet* until 2026-09-06 — a premise a pre-1.0
project in this corpus had already disproved by naming what its 0.1.0 and
0.2.0 contain.

**A phase block stays available where a project cannot yet place its
items in a release.** § 3.9 rotates it when the phase closes. The designator is `P`
followed by digits, optionally with a `.<sub>` for a phase inserted
after the sequence was set (`P07.5`, live in one corpus project).
§ 3.9 names archives after it verbatim and § 3.5.4 step 2 selects
the active phase by its number, so the designator is load-bearing,
not decoration.

**Where a file carries both shapes, the version blocks win** — its phase
blocks are worked as extra themes of the active release, and § 3.5.4
step 2 falls through to them only where no version block qualifies.
§ 3.9's phase-archive class applies only to a file with no version `##`
block at all. One corpus project already
carries both, so this is a live case rather than a hypothetical.

**A version block is a `##` whose title STARTS with a version** —
`<M>.<N>`, optionally after a `v`. A title that also names another
minor's patch stream is not a version block: § 3.9's release-designator
rule makes `## 0.5.x and 0.6.x — archived` a signpost. A phase block's
title starts with its designator. **Any other `##`, except a hoisted
fold-in (§ 3.5.4 step 2), is neither** — `## After 1.0.0`,
`## Unscheduled`, a block of prose — and § 3.5.4 never selects it, the
1.0 merge below never takes it, and § 3.9 never rotates it. Its items
are worked when a person moves them into a block or names them.

**At 1.0, every open phase block still in `ROADMAP.md` merges into the
file's `## 1.0.0` block.** A closed phase may merge too, or be split into
the release blocks whose tags shipped its items, which keeps the release
history true. Where the file has none, create it as
`## 1.0.0 — initial release`; where it
already names one, keep that title. A project following the release-block
default may have named its 1.0.0 long before reaching it, and one
has. Phases § 3.9 has already rotated stay archived under
their phase names: they are not renamed, and a reader keeps
accepting the phase archive form after 1.0.

**Do not promote a phase block *early* just to obtain rotation.** A
version block is a claim about what ships together; renaming a phase to
get rotation makes that claim falsely.

**A `## FP<NN>` or `## DS<NN>` block is neither a release nor a
phase.** It is a § 3.8 fold-in hoisted from `###`, which one corpus
project does; § 3.5.4 step 2 and § 3.9 both give the shape defined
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

**Review every 💭 at least once a week** (user, 2026-12-07). Move to 📋
each one that can now be done, and tell the user which moved and why.
`hooks/considered-review-notice.sh` reminds a session at start when no
review is recorded for the past seven days. It cannot tell whether the
review was done well.

**Backwards is permitted when something became false.** `🚧 → 📋` is the
transition `<pack>/workflow.md` § 7 requires when drift invalidates the
queue, the design or the discovery an in-flight item rests on: the item
stops and returns to the queue. The arrow above is the ordinary path, not
a constraint the tooling enforces — `roadmap_log`'s flip accepts any
target status.

**There is deliberately no status for "blocked", and an item
waiting on someone outside the project stays 🚧.** It is in flight —
not queued, not shipped — so no other status is truthful either. What
makes 🚧 honest in that case is a `Waiting-on:` line (§ 3.5) naming
whose move it is. A new emoji would be one the tooling could not
produce until it was taught to, which is a worse gap than the one it
closed.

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

**`Cold-eyes` in that last row is a retained legacy name, kept on
purpose** — see §3.8 and the config repo's
`docs/specs/CFG-0052-cold-eyes-name-retention.md`.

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

**Trailer label case is per field, and the default is SENSITIVE. Write every
label exactly as shown.** Read from `src/roadmapparse.cpp`'s regex flags on
2026-08-12 — the predicate, not the surrounding comments, one of which claims
a parity that the flags do not carry:

| Trailer | Label case | Bold `**Label:**` |
|---|---|---|
| `Kind:` | **sensitive** | accepted |
| `Lanes:` | **sensitive** | accepted |
| `Source:` | **sensitive** | accepted |
| `Layman:` | insensitive | accepted — the one label the writer emits bold |
| `Evidence:` | insensitive | **not accepted** |

**The two that fold case are anchored to the start of a line; the three that
do not are un-anchored**, and that is the reason rather than an accident: an
un-anchored *and* case-folded label would match a lowercase `source:` or
`lanes:` occurring mid-prose and read it as a declaration.

**A mis-cased label is not an error — it is invisible.** `kind: doc-fix.` is
not seen, the bullet declares no kind, and § 3.5.3's read rule defaults it to
`implement`. Nothing reports this. **Bold is not uniform either, and it fails
the same silent way.** Four labels carry a `(?:\*\*)?` alternation;
`rxEvidence` does not, so `**Evidence:** shot.png` declares nothing. The writer
emits bold for `Layman:` alone — the others go out plain — so "the writer emits
it" is not the reason to trust bold on any of the rest. A backticked label is
deliberately *not* read as a declaration, so that documents about this format
can quote one.

**Where a bullet carries the same label twice, the LAST occurrence wins — for
all five labels.** `roadmapparse.cpp` reads all of them through
`matchLastIn()`, which prefers a LINE-INITIAL match and falls back to the last
mid-line one.

| Trailer | On more than one match |
|---|---|
| `Kind:` `Lanes:` `Layman:` `Evidence:` `Source:` | the **last** wins, a line-initial match preferred |

**Why last.** The render appends a bullet's body *before* its trailer lines, so
in a regenerated bullet a mid-prose label always sits ahead of the canonical
one; a first-match read adopts the stale prose value on every re-import. A
parser that takes the first `Kind:` match reads
`… changed the Kind: of work. Kind: fix.` as kind `of work`.

> **This table said `Kind:`-only, with the other four on `matchIn()`, until
> 2026-08-19**, and both copies said it. Upstream's blanket "the last wins" was
> the correct statement all along: ANTS-4497 moved the remaining four, on the
> measurement that first-match is beaten by any *earlier* mention, so the
> defect was worse on them rather than absent — a bullet quoting a sample above
> its own trailers imported the illustration's values. `matchIn()` has no
> callers and was deleted at ANTS-4504. Upstream is
> `<author-machine>/<project>/docs/standards/roadmap-format.md`,
> which governs this file.

> **The backtick guard is span-aware since ANTS-4504.** A label inside an
> inline code span declares nothing however far ahead of it the span opened,
> across a line break included: the body is matched through a
> length-preserving mask built from `MarkdownScan::codeSpans()`, and captured
> values are sliced from the unmasked text so a value carrying its own
> backticks is stored verbatim. Before that the guard was three fixed-length
> lookbehinds, which saw only the one to three characters before the label.
> **A label on a *fenced* line is masked too** (ANTS-4526), by linking
> `MarkdownScan::fenceMask` rather than re-implementing the rule — so a fenced
> example of a trailer key declares nothing.

**This corrects a claim that stood in both copies and survived a cold loop.**
The rule read "case-insensitive unless a field says otherwise, `Evidence:` is
the one exception" — inverted in both halves. A loop-3 pass checked it and
recorded it as a false alarm, having read the document rather than the
predicate. Found 2026-08-12 by Ants Terminal reconciling against the parser.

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
  surrounding section heading. A section-level convention may
  suggest a Kind to a reader, but no tool reads it: the canonical
  bullet carries the field explicitly, and § 3.5.4 step 1 reads
  only that.
- **`Layman: <one-sentence summary>.`** — a one-line summary in
  plain language, written for a reader who does not write code.
  **Required** (upstream 2026-10-10, ANTS-4140). On a markdown
  roadmap the obligation is authorial: nothing refuses a bullet
  without one, and `roadmap_log`'s `layman` argument is optional.
  On a store-backed one the publish gate asks for it on every
  public, open item a write touches (`roadmap-data-model.md`
  § 3.2). Sits after the body prose, before `Kind:` / `Lanes:` /
  `Source:`. Case-insensitive label. **Stored without its closing
  full stop; the render writes one back** (ANTS-4955), unless the
  text ends in `!` or `?`. So `Layman: Faster start.` and
  `Layman: Faster start` store and render the same.

  **It is required because it is the line most readers actually
  read.** The Roadmap dialog shows it on the card face and the
  technical headline only when the card is expanded, so an item
  without one presents a reader with a sentence written for
  somebody else. Falling back to the headline is a display
  behaviour for older bullets, not a licence to omit it.

  **Writing it is also a check on the item.** A change that
  cannot be described in one plain sentence is usually two
  changes, or one nobody has thought through yet — so the
  difficulty is information, not an excuse to skip the field.

  Existing bullets predating this requirement are back-fill
  debt, not a reason to relax it. Add the line when you touch
  the item.
- **`Source: <source>`** — declares where the item came from.
  **Required as of v1.2** (2026-09-09), on the same footing as
  `Kind:`. A section heading is not a machine-readable field, and
  a reader cannot filter on one. See §3.5.3.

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
  Case-INSENSITIVE label, like `Layman:` and unlike the other three — see
  § 3.5's trailer-case table, which is the single statement of this.
- **`Blocked-by:` — this item cannot start until each named item closes**
  (✅ or 🚫, § 3.3). It is one of the Link lines below, which own its form.
  Omitted entirely when there are none (never `Blocked-by: none`). **This is
  the only part of the workflow's pick-time gate that a field can decide**
  (`<pack>/workflow.md` § 2, state 4 → 5); the gate's other two parts are
  judgements and read no field.

  **Not `Dependencies:`, and the two must stay apart.** `Dependencies:`
  migrates to `relates-to`, the untyped association. `Blocked-by:` is the
  hard, typed edge. Two similar labels would be conflated by a reader and by
  a prefix-matching trailer regex, so the distinct word is load-bearing.

  **A cross-project target has no trailer syntax.** A bare foreign id would
  resolve against the local project. Record it in the body and say so.

- **`Priority: <1-5> — <reason>`** — priority band, `1` highest.
  Required on a review finding (§ 3.8), optional elsewhere. §3.5.2 owns the
  bands. **A CRITICAL / HIGH / MEDIUM / LOW word in the
  headline is not read.** The line stands on its own: the label, a digit, then
  the end of the line, a full stop, or a dash and a one-line reason.
  **Write it through `roadmap_log`'s `priority` and `priority_reason`**, not in
  the body; `op:"amend_field" field:"priority"` changes it. `roadmap_query`
  filters on the band. `roadmap-data-model.md` § 7.5 says where the store keeps it.

  **This list is not the harvest set, and must not be read as one.**
  `roadmap-data-model.md` § 6 owns that set, and it harvests two labels this
  document does not carry: `Dependencies:` (converted to a `relates-to` edge)
  and `Spec:` (to `specified-by`, addressed by path). Being listed here is
  therefore neither necessary nor sufficient — *What checks this* records that
  `Waiting-on:` is listed and harvested by nothing.

- **`Waiting-on: <who or what>`** — the next move on this item belongs to
  someone outside the project, and there is nothing to do until they make
  it. Free text, because the thing being waited on has no ID: a review
  queue, an application under consideration, a third party's decision, an
  upstream release. Omitted entirely when the next move is ours.
  **A decision only the user can make counts**: write
  `Waiting-on: user (<the question>, <date>)`, and `/go` lists it.

  **Not `Blocked-by:`, and the distinction is not stylistic.**
  `Blocked-by:` takes **IDs only** — it is a typed edge to another tracked
  item, and the pick-time gate reads it. An external party has no ID, so
  there is nothing to put in that field, which is why an externally
  blocked item had nowhere honest to sit before this one existed. The two
  words share no prefix, so the trailer regex cannot conflate them the way
  § 3.5 warns `Dependencies:` and `Blocked-by:` would be.

  **Carry a date.** `Waiting-on: Flathub review queue (submitted
  2026-07-28)` is the useful form; without one, an item waiting six months
  reads exactly like one waiting six days.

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
  `#### Pass 47.3` is `PASS-47-3`, and `47.3` alone is prose. Import also reads `**Blocked-by:**`.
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
  `1234`) when *writing* a new ID. Pad wider once a project crosses 9999.

  **This is a write-side convention, not part of the acceptance test.** The
  regex above is what decides whether a token is an ID, and it asks only for
  dash-then-digits — so `CL-9` and `PASS-3-1` are well-formed existing IDs and
  a checker built from this bullet must not reject them.
  `roadmap-data-model.md` § 7.1 states the same split, names it as the reading
  this standard's prose requires, and § 10 forbids rewriting an off-grammar ID
  to make it parse.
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
pass-headings — the carrier table below states exactly which those are, and
it is not simply "has no store row" — the high-water mark lives in
`.roadmap-counter` at the project root: a one-line file with the highest
assigned integer. An absent file reads as 0 rather than failing. New IDs
increment this counter atomically. Concurrent sessions read-modify-write
under a brief flock so collisions are impossible. The file holds **one**
integer and has no per-prefix form, so a multi-prefix project shares it —
§ 3.10.4 owns what that means.

**The counter is a derived, per-machine cache — NOT source (ANTS-3450).**
It is `.gitignore`d, not committed. Its true value is the highest
`PROJ-NNNN` id across the committed roadmap corpus, **computed per
prefix**, and **the prefix has to be passed to get that**: a repo holding
`Sh-0009` and `Ed-0042` issues `Sh-0010`, never `Sh-0043`, only when the
caller names `Sh`. `corpusHighWater` called with no prefix sniffs the
project's *dominant* one, so a non-dominant prefix floors to the dominant
prefix's mark. **The key is NOT case-folded, and that is a live hazard
rather than a design choice** — `corpusHighWater` matches
`\b` + `QRegularExpression::escape(prefix)` with no
`CaseInsensitiveOption`, `rlMaxExistingIdForPrefix` compares the captured
prefix with `!=`, and the store's `id_prefix` primary key is binary-collated,
so `Sh` and `SH` are two allocators over one namespace today and either can
reissue the other's live id. Fold the key when widening any of them. The corpus is `ROADMAP.md` +
`CHANGELOG.md` + `docs/roadmap/*.md` (the archives that shipped/rotated
bullets migrate into). **Only ids the corpus DECLARES count — the maximum
over top-level list items outside a fenced block.** An id in prose, in an
indented example or inside a fence is a *mention*, not an allocation
(`maxDeclaredId`, ANTS-4631). The distinction is measured rather than
pedantic: one sample `ANTS-9999` sitting in a bullet body floored the
allocator to 10000 and burned ~5,370 ids. A standard that documents its own
id format is full of such samples — this one included — so a raw
`\bPFX-NNNN\b` scan of the three files is the wrong implementation.

Every allocation *floors* to that committed
high-water mark (`RoadmapFoldIn::corpusHighWater`), so a stale, wiped, or
fresh-clone-absent counter can never reissue a live or migrated id **that the
corpus carries** — it is recovered from committed content on first use. This
removes a whole class of "the counter bump got left out of the commit" drift:
git can't drift a file it doesn't track. **That qualifier is not a hedge**: a
store-migrated project has ids no committed file holds, which is why it
allocates from the store instead (below).

**Which carrier is authoritative during the store cutover (ANTS-3809).**
Projects move onto the roadmap store (§ 3.12) one at a time, so the id
high-water lives in more than one place. **"Store-migrated" below means a
project has a store row *and* a roadmap this format's detector classifies as
`ants-v1`.** `RoadmapSource::migratedProject()` is a wider test — it admits
`pass-headings` as well (ANTS-4803) — so a store-row pass-headings project
takes row 2 below, not row 1, whatever that function answers. `ants-v1` is
the detector's name for a file conforming to this standard; its siblings are
`github-task-list` for a task list (§ 3.10.3) and `pass-headings` for
§ 3.10.5's shape — the three format literals the store's `source_format`
CHECK admits beside `''` ("not recorded"), spelled as the detector emits
them. The detector answers on the § 3.1 marker where one is present and on a
best-effort parse where it is not, so a roadmap **claiming this
emoji-bullet dialect MUST** carry that marker — and a GFM or pass-headings
file must **not**, since the marker is what makes the detector answer
`ants-v1` (§ 3.10.3 step 0)
(§ 3.1, which owns the requirement and the checker's behaviour): without it
the classification — and therefore the carrier — is best-effort rather than
deterministic.

| Project | High-water carrier | `.roadmap-counter` |
|---|---|---|
| **Store-migrated** — store row *and* `ants-v1` | the store, per `(project, prefix)`: the greater of the `id_high_water` row and the highest id any stored item holds. **Not** the committed corpus | neither read nor written; a stale file is simply left behind |
| **Pass-headings** (§ 3.10.5), store row or not | derived from the heading, never allocated | neither read nor written |
| **Dialect mismatch** — a store row whose recorded `source_format` is a real format and disagrees with the detector's live answer, *and* whose live file is not pass-headings (the row above owns the **carrier** there — it does not carve out the refusal, which `roadmap-data-model.md` § 4.1.1 states unconditionally, so a recorded-format mismatch still refuses the store write whatever the live dialect) | **none; the store write refuses** (`roadmap-data-model.md` § 4.1.1). Re-running the migration (§ 3.10.3 step 5) is the route back | neither read nor written |
| **Everything else** — no store row; a store row recording `''` ("not recorded") whose live file is neither `ants-v1` nor pass-headings; or one recording a real non-`ants-v1` format that matches the live file | `.roadmap-counter`, floored as above **and, where a store row exists, to that project's `RoadmapStore::allocationFloor` for the prefix** (ANTS-4493, ANTS-5639) | read and written |

**`''` is not a format and therefore cannot mismatch**
(`roadmap-data-model.md` § 4.1.1 says so outright), so it cannot put a project
in the mismatch row. **It does not move a project OUT of a row above it.** The
rows are exclusive and read top-down — "Everything else" is the fallback its
name says it is, and the mismatch row's explicit pass-headings carve-out is
that same rule written out. So a store row with a live `ants-v1` file stays in
row 1 and a pass-headings file stays in row 2, whatever `source_format`
records; `''` decides only where a project falls that no row above has
claimed. It is the state of every project migrated before the column existed
and every one created in the store after cutover — common, not exotic. Stated
because the mismatch row's wording otherwise leaves it in no row at all.

**A half-converted working tree is none of these rows.** § 3.10.3 is a
migration in progress, not a project state: the counter is its carrier for the
duration, by that section's own rule, and this table describes where a project
sits once it is at rest.

**The mismatch row exists because falling through to the counter is the
named failure, not the fallback.** `roadmap-data-model.md` § 4.1.1 refuses a
project whose live file changed dialect after migration rather than
re-classifying it, and it names *this table's counter row* as what must not
catch it: allocating from the counter there strands the `id_high_water` row
and reissues live IDs. Without the row above, the last row swept the mismatch
case up by saying only "not `ants-v1`".

**`id_high_water` is the name both this standard and
`roadmap-data-model.md` use for that row; the schema spells it
`id_prefix(high_water)`, keyed `(project_id, prefix)`, reached through
`RoadmapStore::idHighWater()`.** Searching for either name finds it.

**On a store-migrated project an allocation is
`RoadmapStore::allocationFloor(project, prefix) + 1`**, followed by
`raiseIdHighWater()`. The floor is the greater of the `id_high_water` row and
the highest id any stored item holds for that prefix. Neither alone is
complete: the row remembers an id whose item was later deleted, and migration
writes items but no row. **So an absent row is neither an error nor a 0.**
Items the render excludes count too, since the query does not filter on
visibility. Verified in Ants Terminal's source 2026-10-02: the append and
batch-append store paths both call it, through `rlStoreIdHighWater`.

**The committed corpus is not read on this path** (ANTS-4631). The rendered
file is an output of the store, and its prose cannot tell an allocated id from
a documented example.

**On a machine with no store row, a store-migrated project rebuilds its
store from its files before it allocates** (ANTS-4140, ANTS-5638). The store
lives outside the repo, so another machine can open the project with none.
The rebuild runs on `roadmap_log` `op:"append"` and `op:"append_batch"`,
never for a root under the temp directory (ANTS-4600). A dry run leaves the
live store as it was: it rebuilds into a throwaway store and previews from
it, refusing as the real rebuild would. `roadmap-data-model.md` § 7.5 keeps `internal` items off
the render, so their ids appear in no committed file. **So the render writes
each prefix's floor into a header mark, and the rebuild restores it**: an id
the files no longer show is not reissued. **A tree whose slug another root
owns, such as a second clone, is refused `slug_collision`, not rebuilt**
(ANTS-5649). **A by-hand `roadmap_migrate` ignores the mark**, so on such a
machine let the first append rebuild the store. The mark's form and the
rebuild's trigger are store internals; upstream § 3.5.1 owns them. The
published export (ANTS-3794) is not subject to the `internal` exclusion,
which is why `roadmap-data-model.md` § 8 has it supersede both carriers once
it lands.

**A caller-pinned stable id is outside both carriers, and the table above does
not reach it.** `roadmap_log`'s `id_strategy: "stable_prefix"` takes a string
id the caller supplies (`Ts20-SP6`); it consults neither carrier and raises
neither, on either path. A stable string id is not a counter value, and
seeding a counter from one would corrupt the next counter-project allocation.
Such an id need **not** match the `-S?\d+` grammar above — that grammar governs
the ids this scheme *allocates*, never the ones a caller pins, and failing it
does not make the id malformed (`roadmap-data-model.md` § 7.1 states what it is
worth instead). Verified 2026-08-12 by running it: an `op:"append"` under
`id_strategy:"stable_prefix"` against a fixture whose `.roadmap-counter` held
`7` wrote `- 📋 [Ts20-SP6] **…**` and left the counter at `7`.

**Illustrative only — this is NOT the allocation path.** It shows the counter's
shape, not how an id is issued: real allocation goes through `roadmap_log`,
which takes the lock and floors to `RoadmapFoldIn::corpusHighWater`.

```bash
# What the counter file holds -- NOT an allocator.
cat .roadmap-counter        # e.g. 42  ->  the last id issued was PROJ-0042
```

**Extended into an allocator — reading the counter, adding one, formatting the
result — it reissues live ids on a fresh clone**, where the gitignored counter
is absent, the read yields nothing and the next id is `PROJ-0001`: the exact
failure the two rules above promise is impossible. Measured by running that
form, 2026-08-11. The block above deliberately does not show it.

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
test; an audit-fix does), and different sources need
traceability (a finding from a user report should remain
attributable years later). Two metadata fields cover this without
adding complexity to the bullet's surface form — `Kind:` required as
of v1.1 and `Source:` as of v1.2 (§ 3.5).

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
`kind_ignores_review_provenance` when a new item takes either kind, corrects an
old source name to the current one, and warns `unknown_review_source` on a
review name it does not know.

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

**An umbrella review is not a source.** A "full review" runs several skills:
its name goes in the section heading (§ 3.8), and each item names the skill
that found it.

**Old spellings are read as reviews and never rewritten**: `full-review`,
`indie-review`, `code-quality-review`, `codebase-review`, `review-codebase`,
`code-audit`, `audit`, `test-review`, `test-audit`, `readability-review`,
`doc-review`, `cold-eyes` and their like, each with its date. Do not write one
on a new item.

Most `/debt-sweep` findings get fixed inline during the sweep
itself (the skill's "trivial" bucket goes straight into a
`chore: post-X.Y.Z debt sweep` commit) and never reach the
roadmap. Only items the user must rule on (the "behavioural"
bucket) or items deferred as out-of-scope land here. Use
`🧹 Debt-sweep fold-in (YYYY-MM-DD)` as the section heading and
`Source: debt-sweep-YYYY-MM-DD` on every bullet.

**A bullet with no `Kind:` / `Source:` is CLASSIFIED as implementation
work for the planned roadmap (`Kind: implement`, `Source: planned`)**,
which keeps older bullets parseable. Where that value is materialised
differs by backend:

- **On a file-parsed bullet nothing invents it.** An absent `Source:`
  comes back from `roadmap_query` as the empty string (§ 3.10.2's adapter
  contract), and a `source:"planned"` filter does not collect it.
- **On migration into the store it is materialised.** The `source` column
  is `NOT NULL`, so migration applies the default and records that it did
  (`roadmap-data-model.md` § 3.3).

**The defaults are a read rule, not a licence to omit.** `Kind:` and
`Source:` are both required on a bullet being written (§ 3.5). **The
sanctioned writer refuses one that omits either** — `roadmap_log`
`op:"append"` and `op:"append_batch"` return `missing_field`. **A
HAND-EDITED bullet is unchecked**, and that is the gap — *What checks
this* records the importer as catching a *malformed* trailer, and a
missing field is not malformed: it takes the read rule above and migrates
`defaulted` (§ 3.12). **New means added or edited in the change under
check** — the working diff, not the file — because the marker is a
major-only ratchet (§ 3.1). A checker reading the whole file would fail
every older bullet, which § 3.5 calls back-fill debt rather than a breach.

#### 3.5.4 LLM-agent execution contract

When an LLM agent (Claude Code, Codex, etc.) is told *"work the
roadmap"*, it MUST:

1. Read the file top-to-bottom. **Then take review findings first, whatever
   their kind** (user, 2026-12-23): a 🚧, else a 📋, whose `Source:` names a
   review (§ 3.5.3), or whose `Kind:` is `review-fix`, `audit-fix` or
   `doc-fix`, in any version, phase or hoisted fold-in `##` block whose
   heading does not read `shipped`. **Take the lowest `Priority:` number
   first** (§ 3.5.2), and document order within one band. Skip an item on
   step 3's terms (💭, parked, blocked). Only when none is workable, go on to
   step 2. **This outranks position**, which orders the other items among
   themselves. It reads the bullet's own fields, never the section heading.
   **`workflow.md` § 1 decides which 🚧 a session may resume, and that it
   holds one item at a time** — a session holding its own 🚧 does not
   start a fix beside it. Both outrank the order in this step and step 3.
2. Find the **active release**: the lowest-numbered version `##` that
   contains any workable 📋 or 🚧 (step 3), and whose
   heading does not read `shipped` — § 3.7 makes a shipped block
   read-only and hides its items from the viewer's filters, so selecting
   one gives the agent work nobody can see.
   **Numbered, not document order**, and compared as integers: the
   `(major, minor, patch)` triple for a version block, an absent patch
   reading as 0, and `(phase, sub)` for a
   phase designator with an absent sub reading as 0, so `P07.5` ranks
   between `P07` and `P08`. Lexical sort is wrong — `0.10` sorts below
   `0.9`. A patch stream (`## v0.7.x`) ranks above every numbered patch
   of its minor and below the next minor.
   Release blocks are not written in ascending order, and the
   reference corpus is not. On a file with **no version `##` block at
   all** (§ 3.2), the same test picks the **lowest-numbered phase block**
   instead, on § 3.2's designator grammar.
   `## FP<NN>` and `## DS<NN>` blocks carry no number of either kind and
   are never selected: they are § 3.8 fold-ins hoisted to `##`, so treat
   each as an extra theme section of the active block, worked in step 3
   after that block's own themes. **This rule is not part of the phase
   branch** — a release-block file carrying a hoisted fold-in needs it
   too. **Step 3's `Waiting-on:` and `Blocked-by:` exclusions apply
   here too**, or a block whose only open item is parked or blocked
   selects as active and then yields nothing workable. **On a file carrying both shapes** the
   version blocks win (§ 3.2), and the phase blocks are worked as extra
   theme sections of the active release,
   after its own themes — the disposition a hoisted fold-in gets. **Where no
   version block qualifies, fall through to the phase branch rather than
   stopping.** **Stop only when no block of either shape qualifies —
   every open item is 💭, or every 🚧 is parked — and report that
   there is no workable item.** Do not advance to a later release, do
   not promote a 💭 outside the weekly review (§ 3.3), and do not work a parked 🚧: each invents work the
   file does not offer.
3. Within the active release, find the first 🚧 or 📋 bullet under
   each `###` theme section, prioritising 🚧 over 📋. ✅ and 🚫 are
   closed and are never worked. **💭 is not
   workable — skip it.** Promoting one to 📋 is an authoring decision and
   step 2 forbids the agent from taking it, so a theme whose only open
   item is 💭 offers nothing and the next theme is tried. **Skip a 🚧 bullet carrying
   `Waiting-on:` (§ 3.5) — it is parked, not workable, and 🚧
   outranking 📋 would otherwise select the one item with nothing to
   do and never reach the honest 📋 below it.** Treat it as 💭 for
   selection; it stays 🚧 because the work *is* in flight, which is
   the same reason § 3.6.1 and § 3.11 exclude it from the 🚧 count.
   **Skip a bullet whose `Blocked-by:` names an item that is not closed
   (✅ or 🚫)
   (§ 3.5), and exclude it from step 2's activeness test on the same
   terms.** That trailer means the item cannot start, and § 3.5 calls it
   the one part of this gate a field can decide — but these steps read
   only `Waiting-on:`, so an agent picked up work the file says cannot
   start, and a block whose open items are all blocked selected as active
   and then yielded nothing. Treat it exactly as a parked 🚧: not
   workable, status unchanged.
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
small handful of 🚧 bullets **being worked on** at any time (typical:
1–3). **A bullet carrying `Waiting-on:`, or a `Blocked-by:` naming an item
not closed (§ 3.5), does not count** — it is parked, and counting it would
make § 3.3's rule and this one contradict each other. Many 🚧
bullets is a smell — either work is fragmented or the author has
stopped shipping.

#### 3.6.2 Secondary — `CHANGELOG.md` `[Unreleased]` block

The viewer reads the project's `CHANGELOG.md` for an
`[Unreleased]` section (Keep-a-Changelog convention; see `changelog-format.md` § 4).
Bullets in `[Unreleased]` are fuzzy-matched against ROADMAP
bullet headlines (lowercase, hyphens as spaces, punctuation
stripped). Matches get the highlight even if their emoji hasn't
been flipped to 🚧.

This catches the case where the author writes the changelog
entry before updating the roadmap.

#### 3.6.3 Tertiary — recent commit subjects

Of the last 5 commit subjects on the current branch, those that
are not merges, reverts or release bumps are fuzzy-matched against
bullet headlines. A match adds the highlight.

**The limit is applied before the filter, not after** — the reader
runs `git log -n 5` and then drops the mechanical subjects
(`roadmapdialog.cpp`), so the set is at most five and is often
smaller. Immediately after a release it can be empty, and this
signal then says nothing rather than reaching further back.

Useful for "I just committed this; mark it as in-progress before
I write the changelog" workflows.

### 3.7 Release blocks

A release block is a `##` heading naming a version, optionally followed by
a theme and a target date:

```markdown
## 0.7.0 — shell integration (target: 2026-06)

**Theme:** OSC 133 + trigger system + project-audit dashboard.
```

The `**Theme:**` line is optional but recommended — it gives
the filter dialog one-line context per release. **The target date is
optional too, and § 3.2's examples omit it** — add `(target: YYYY-MM)`
once there is a date worth stating. § 3.12's release flow renames that
substring when the block ships. **On a generated roadmap that step is
`roadmap_log op:"retitle_section"`** (§ 3.12): a hand edit to the heading is
lost at the next render.

Released versions move from `(target: YYYY-MM)` to
`shipped (YYYY-MM-DD)`. **A block that never carried a target date has no
substring to replace: append `— shipped (YYYY-MM-DD)` to the heading
instead.** Either way the heading then reads `shipped`, which is what
§ 3.5.4 step 2's activeness test looks for. The viewer treats released blocks as
read-only: items under them are expected to be ✅ or 🚫 and don't
appear in the 📋/🚧/💭 filters.

### 3.8 Findings fold-in subsections

When an external review produces new items — `check-code`,
`review-code`, a documentation review, a user bug report,
static-analysis run, an upstream advisory — fold them into a
dedicated `###` subsection inside **the active release block** — or, on a
file with no version `##` block, the active phase block (§ 3.5.4 step 2
picks either) — with the date and the source stamped on its heading.
§ 3.9 rotates the subsection
with that block. **A fold-in already hoisted to `##` moves back to the
block it was raised against**, which § 3.9 owns; one worked in batches
stays at `##` (below). The pattern is the same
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
  fixed in-place by the cold review orchestrator — this subsection
  is the audit trail, not a backlog).
- Use the `📝 Cold-eyes <YYYY-MM-DD>` heading (no parenthesised
  date suffix; the date is in the heading itself). The blockquote
  line gives reviewers a one-line summary.
```

**`Cold-eyes` in that heading is a retained legacy name, kept on
purpose — do not "tidy" it.** `/cold-eyes` was replaced by
`review-contract` on 2026-08-12 and this name was deliberately not
renamed with it; the reasoning and the measured cost are in the config
repo's `docs/specs/CFG-0052-cold-eyes-name-retention.md`.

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
- **One section per review run.** A finding fixed on the spot gets no item of
  its own: the section's opening line says how many were found, fixed,
  queued and dismissed. A run that queues nothing needs no section.
- **A fold-in worked in batches takes a `##` heading, and each batch a
  `###` under it holding its items**: `## 🔍 Full review fixes
  (2026-12-09)`, then `### Batch 1 — security (2026-12-09)`. Two levels
  keep each batch visible and are what `roadmap_log op:"create_section"`
  can write. `close-findings` § Scope says how batches are formed. Nothing
  checks this.
- **A section heading never substitutes for `Kind:` or `Source:`.** The
  canonical bullet carries `Kind:` **and** `Source:` explicitly on every
  actionable item (§3.5.3); section context is only a human hint, never a
  substitute for a required field.

### 3.9 Archive rotation

**The hand procedure below is for hand-authored roadmaps.** A generated
roadmap is rewritten whole each time, so snipping content out of it is
lost at the next generation. **Rotation itself still applies** — see
§ 3.12, where it becomes a store operation rather than a file one:
`roadmap_log op:"rotate_minor"`.

**On a versioned roadmap, every minor or major bump rotates**, whatever
the file weighs. Nothing rotates within a minor, because § 3.5.1's ID
stability outweighs the bytes. **A phase-block roadmap
has a different occasion** — phase closure, not a bump — because it may
never bump a version at all; the phase bullet below owns that rule, and
every unqualified mention of a bump in this section is the versioned rule.
The bump is `cut-release` Phase 1, and the rotation is one of its Phase 1b
todos. So the archive file and the bumped version files land in one working
tree. **On this versioned route the release commit that follows is what keeps
the rotation, and nothing else does.** `cut-release --bump-only` stops before that commit:
`versioning.md` § 6 forbids committing a bumped tree without cutting the
release, and Phase 1c's revert set removes the archive file by name. So
`--bump-only` reaches this rule and cannot keep what it produces.

Split **every** closed minor still in the file out into per-minor archive
files, one file each. A roadmap whose earlier bumps rotated nothing can hold
several. **About 150 KiB (153,600 bytes) is a review trigger, not a
gate**: a file past it is a sign that rotation is not happening, so find
out why. **A file past it while its current minor is still open has
nothing eligible to rotate**, and stays over until that minor closes;
that is not a breach. If it stays far past it for many patches, the minor
is not closing, and the remedy is the next minor bump. **A file with no closed minor and no closed phase has nothing to
split, and the review trigger states no remedy for it** — a single-phase roadmap can pass the threshold many
times over with every rotation route closed to it. What discharges it is
§ 3.2's release-block default: name the versions, and the closed ones
rotate. The convention:

- Archives live at `<project root>/docs/roadmap/<MAJOR>.<MINOR>.md`
  — one file per closed minor version, named verbatim
  (`0.5.md`, `0.6.md`, `0.7.md`). `ROADMAP.md` sits at the project root
  too: the id floor (`corpusHighWater`) and the migration
  (`findRoadmaps`) both read `<root>/docs/roadmap/`.
- **A retirement record lives under `<project root>/docs/history/`**,
  never `docs/roadmap/`. It is a dated note of sections retired from the
  roadmap, such as phase blocks folded into release blocks, not an archive
  of items. The migration skips any other file under `docs/roadmap/`, and
  neither the migration nor the id floor reads `docs/history/`. So keep
  every item on the roadmap or in an archive, and let the record only
  describe them (ANTS-5639).
- File names follow the **case-sensitive regex**
  `^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.md$`. No leading `v`, no
  `roadmap-` prefix, no zero-padding (`0.7.md` not `00.07.md`),
  **no patch suffix** (`0.7.0.md` is rejected — archives are
  per-minor only).

  > The published regex was `^[0-9]+\.[0-9]+\.md$` until
  > 2026-08-09, which accepts `00.07.md` — the exact name the
  > sentence beside it forbids. Corrected against thirteen names
  > before landing.
  >
  > **Three of the four sites below reject the padded name. The
  > viewer's does not.** `archiveNameRx()`, `isPlaceableSourcePath`
  > and `kMinorRx` all compile the `(0|[1-9][0-9]*)` alternation.
  > `parseArchiveFilename` compiles `^(\d+)\.(\d+)\.md$`, and it is
  > the only filter on the viewer's archive-load path — so
  > `00.07.md` parses to `(0, 7)`, sorts beside `0.7.md`, and both
  > are concatenated. **So leading zeros are guarded by the naming
  > rule, not by every reader**, and the duplicate-minor case
  > `archiveNameRx()`'s own comment calls "removed by construction"
  > is removed for the writers only. Widening
  > `parseArchiveFilename` is ANTS-4073's, with the phase names.
- Tooling that reads archives sorts numerically by the
  `(major, minor)` integer tuple, descending — lexical sort breaks
  on minor 10 (`0.10` < `0.9` lexically). Numeric sort is the
  contract; the naming rule (above) is what makes it parseable.
- **A roadmap with no version `##` block (§ 3.2), using phase blocks
  (`## P01 — …`), rotates on a closed *phase*, exactly as a versioned
  one rotates on a closed minor.** Archives live at
  `<project root>/docs/roadmap/<designator>.md` with the
  designator copied **verbatim** from the heading — `P01.md`,
  `P07.5.md` — under the case-sensitive regex
  `^P[0-9]+(\.[0-9]+)?\.md$`. Verbatim is what keeps one name per
  block: the zero-padding width is the project's business, and
  copying it means `P01` can never also archive as `P1`.
  **Phase archives sort as a separate, strictly older class** —
  every version archive first, descending by `(major, minor)`, then
  every phase archive, descending by `(phase, sub)` with an absent
  `sub` reading as 0. The two cannot share one key space: `P01.md`
  and `1.0.md` both parse to `(1, 0)`. **One file's lifetime can populate
  both classes** — a phase-block project
  that reaches 1.0 keeps its rotated phase archives under their phase names
  (§ 3.2) and rotates its later minors into version archives. So archive
  discovery must keep the two apart permanently, not merely for projects
  that carried both before the release-block default.

  **The occasion is the phase closing, not a bump.** A pre-1.0
  project on phase blocks may never bump a version at all, so
  keying rotation to a bump as the versioned rule does would mean
  it never fires. A phase is closed when every actionable bullet
  under it is ✅ or 🚫 — no 📋, no 🚧 and **no 💭**, that last being live
  research-phase work (§ 3.3) which archiving would hide from
  `roadmap-query` and so from every agent working the file. **Every
  closed phase rotates except the highest-numbered one in the file,
  which always stays**: it is where new work is filed, and stating
  it this way also answers the case where no phase qualifies as
  active at all (§ 3.5.4 step 2's no-workable-item state).

  **The size figure does NOT gate phase rotation, as it does not gate
  version rotation. Phase closure is the whole event.** A closed phase
  rotates whatever the file weighs.

  **Every reader accepts the phase name**:
  `RoadmapFoldIn::archivedIds` (`src/roadmapfoldin.cpp`), which answers
  the query verb's `archived_ids`; `parseArchiveFilename`
  (`src/roadmapdialog.cpp`), the viewer; and the migration, whose
  discovery, `planFrom()` slug prefix and `isPlaceableSourcePath` all
  read names through `RoadmapMigrate::parseArchiveName`
  (`src/roadmapmigrate.cpp`), all in Ants Terminal. So a hand-authored
  roadmap may rotate a closed phase by hand. A store-migrated one
  rotates it with `rotate_minor`'s `phase` argument (§ 3.12), because a
  hand snip is discarded at the next render.
- **`## FP<NN>` and `## DS<NN>` blocks do not rotate on their own.**
  They are § 3.8 fold-in subsections that some projects hoist to `##`;
  they carry no version and no phase number, so there is nothing to name
  an archive after. File a fold-in where § 3.8 puts it — inside the
  active release block — and it rotates with that block. **A project
  already carrying hoisted `##` fold-ins moves them back in order to
  archive them**, and the heading's date and source (§ 3.8) say which
  block each was raised against. Until moved they stay in `ROADMAP.md`,
  which is a real cost rather than a formality. **This rule is not part
  of the phase branch** — a hoisted fold-in is not a phase-roadmap
  phenomenon, and under § 3.2's default the release-block file is the
  ordinary case.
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
  `parseArchiveFilename`, the migration's discovery and
  `isPlaceableSourcePath` (via `RoadmapMigrate::kUnversionedArchive`), and
  the id floor (`corpusHighWater`), which reads every `.md` there. Agreed
  with claude-config 2026-11-10.
- **On a versioned roadmap** rotation happens at bump time on a
  minor or major bump only. Patch bumps don't rotate. On a hand-authored
  roadmap the bump recipe (`.claude/bump.json` on each project) owns the
  snip-and-create step; on a store-backed one it is
  `roadmap_log op:"rotate_minor"` (§ 3.12).

  **A block belongs to the minor its heading names, not the minor its
  work shipped in.** The heading's release designator is `<M>.<N>`,
  optionally after a `v`, followed by the end of the title, a character
  that is neither a digit nor a `.`, a `.` and a digit, or `.x` (a patch
  stream) not followed by a letter, digit, `_` or `.`. **A title that also
  names another minor's patch stream, `<M>.<N>.x`, names no single minor**
  and stays. So `## 0.7.0`, `## 0.7.12 — …`, `## 0.7.50–0.7.59 — …` and
  `## v0.7.x — patch stream` are all minor 0.7; `## 0.70.0` is not; and
  the signpost `## 0.5.x and 0.6.x — archived` is neither 0.5 nor 0.6. A
  passing mention of another release, as in `## 2.1.0 — after 2.0`, does
  not count. `rotate_minor` applies this rule.

  Rotation is content-preserving: every block of the closed minor, with
  its sub-headings and bullets, moves to `docs/roadmap/<closed>.md`
  byte-identical, whether or not the blocks are next to each other, and is
  then removed from `ROADMAP.md`. **Patch blocks move too** — rotating
  only `X.Y.0` leaves the patch releases behind.

  **Open work moves forward first.** Before rotating, each bullet under
  the closed minor that is neither ✅ nor 🚫 is re-filed into the new
  minor's block, keeping its id (§ 3.5.1). This is the one point where
  moving an open bullet is correct: the minor it was filed under has
  ended. A bump that waits for the minor to empty may never come. **Never
  archive an open bullet**: the archive takes live work out of
  `roadmap-query`'s reach — what the phase rule above refuses.
- The viewer (Ants Terminal's `RoadmapDialog`) reads archives only
  on demand — when the user picks the History preset or types in
  the search box. Default render stays cheap.
- The `roadmap-query` IPC verb (Ants ANTS-1117) returns bullets only
  from the current `ROADMAP.md`. Archives are dialog-only by contract —
  **for the result set.** The verb itself does read `docs/roadmap/`
  (ANTS-4387) and reports what it finds rather than dropping it: a
  requested id sitting in an archive comes back under `archived_ids`,
  with `archived_sources` naming its file, so *archived* and
  *never-existed* are distinguishable without grepping the archive glob.
  Measured 2026-08-26 (CFG-0241) against Ants Terminal. The sentence read
  *"reads only the current `ROADMAP.md`"*, which told a read-seam author
  the capability did not exist.

  **The contract survives cutover, carried differently.** On a
  store-migrated project there is no "current file" to read. So
  archive scope stops being a consequence of which file is parsed
  and becomes an explicit choice by the caller: the read seam takes
  an include-archive flag and, when it is not set, returns only
  sections with no archive path. Same result set, chosen rather
  than implied. Carried from upstream § 3.9 on 2026-08-25
  (CFG-0241): this copy stopped at the pre-cutover sentence, so a
  read-seam implementer on a cut-over project had to invent the
  scope rule and every consumer bound to whichever they picked.
  Two lanes found it independently.

The viewer's archive-load path is specified in the Ants Terminal
project at `tests/features/roadmap_viewer_archive/spec.md` — this
standard owns the layout, that spec owns the viewer behaviour.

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
- Required `Kind:`, `Source:` and `Layman:` lines per bullet (§ 3.5).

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
ANTS-4117, § 3.10.5.) Nothing warns.

`op:"flip"` / `op:"flip_batch"` are **not** in
this class: they apply per the bullet's own format (**ANTS-3565**), so a
flip never converts a bullet and never changes the ratio.

Declared rather than fixed (**ANTS-4605**, decided 2026-08-21). The
target state is that a project is imported into the store and its
`ROADMAP.md` is regenerated from it, so a mixed file is transient — the
render emits one dialect. Two readers already account for the mixing:
`op:"flip_batch"` resolves locators against both sets (ANTS-3565), and
§ 3.10.3's conversion must be idempotent per bullet, because the file it
meets may be part-converted already.

So a project that prefers GFM stays on GFM only while nothing appends
to it; projects that adopt the full Ants format get the extra surface.

**The supported route out of a mixed file is `roadmap_log op:"convert"`**
(**ANTS-4491**). It re-imports the project and republishes its
`ROADMAP.md` as canonical ants-v1, setting the stored `source_format` in
the same transaction as the file rewrite. It is idempotent per bullet: a
bullet already carrying a bracket id keeps it.

#### 3.10.3 Migration

A project that wants the full emoji-bullet format from a
GFM-task-list starting point converts through the numbered passes below,
in order — step 0 through step 5, **except on a project that already has a
store row, where step 0 runs after steps 1–4 and before step 5** (see the
ordering rule below, which is where that case is explained). Step 5 is a store
write and must follow the marker, not precede it:

0. Add the § 3.1 format marker `<!-- ants-roadmap-format: 1 -->`, so the
   result classifies `ants-v1` deterministically rather than by best-effort
   parse — which is what selects the id carrier (§ 3.5.1).
1. Replace a checkbox followed by a status emoji with that emoji alone
   (`- [x] 🚫` → `- 🚫`, `- [ ] 🚧` → `- 🚧`), then `- [x]` with `- ✅`
   and `- [ ]` with `- 📋`.
2. Assign stable IDs (`[PROJ-NNNN]`, § 3.5.1) bottom-up, **by hand, floored to
   `corpusHighWater` per prefix — not by reading `.roadmap-counter` and adding
   one, and not through `roadmap_log`.** Both of the obvious routes are closed
   here, which is why this step spells out the third. `roadmap_log` is the only
   real allocator (§ 3.5.1), but the ordering rule below forbids invoking any
   `roadmap_log` op inside this window; and a bare counter read-add-format is
   the form § 3.5.1 measures as reissuing live ids on a fresh clone, which a
   *fresh* counter is by definition. Take the corpus floor per prefix and
   number upward from it; the counter is then written to match, as a cache,
   never read as the source. **The counter is the carrier for this step even on
   a project that already has a store row — as a rule of this migration, not as
   a reading of § 3.5.1's table.** That table describes a
   project at rest, and by this step the tree is half-converted: step 1 has
   already swapped the emoji in, which § 3.5.1 says can be enough for the
   detector's best-effort parse to classify the file, so a recorded
   `github-task-list` would then read as a *mismatch* rather than as the
   counter row. Do not resolve step 2 through the table — the table hands over
   to `id_high_water` once step 0 lands and the conversion is complete.
3. Add `Kind:` and `Source:` lines under each bullet (§ 3.5.3).
4. Add `Layman:` summaries (§ 3.5 Bullet structure).
5. **On a project with a store row, re-run the store migration**, so its
   recorded `source_format` becomes `ants-v1`. Without this the store still
   records `github-task-list` while the live file classifies `ants-v1`, and
   `roadmap-data-model.md` § 4.1.1 refuses every subsequent store write on
   that mismatch. This step is what makes the conversion *sanctioned* rather
   than a dialect change behind the store's back.

**On a project that already has a store row, do the whole conversion in one
uncommitted working-tree edit and add the marker after the hand edits.** Store row plus
`ants-v1` is the definition of store-migrated (§ 3.5.1), so the moment the
file classifies `ants-v1` the store owns it: from there steps 1–4 are hand
edits to a generated file, which `roadmap-data-model.md` § 10 forbids and the
next render discards silently.

**Deferring the marker narrows that window but does not close it**, because
the marker is not the only route to `ants-v1`: the detector falls back to a
best-effort parse, and step 1 alone can be enough for that parse to classify
the file. What makes it safe is that no render runs against a half-converted
tree — do not commit, and do not invoke a store write or any `roadmap_log`
op, between step 1 and step 0.

**Step 5 is outside that window, and deliberately so.** It is the first store
operation after the marker lands, on a tree that is no longer half-converted;
running it *before* step 0 would re-record `github-task-list` against the file
step 1 has already made classifiable as `ants-v1`, which is the mismatch step 5
exists to clear. A project with no store row has no window at all, no step 5 to
run, and may keep step 0 first.

The migration is reversible — **undo every numbered
step, in the order below.** Not simply backwards: step 5 is undone **last**,
never first. Reversing it first re-records `ants-v1` on a file you are about to
convert away from, which is the mismatch the next paragraph says bricks every
later write. Write `[x]` / `[ ]` back (and `[x] 🚫`, `[ ] 🚧`, `[ ] 💭`
for the other three), drop the trailers and
the ids (steps 4 to 1), **remove the § 3.1 format marker** (step 0), and **on a
project with a store row re-run the store migration so `source_format` returns
to `github-task-list`** (step 5). Then the file is GFM again.

**The forward migration's working-tree window binds the reversal too**: do not
commit, and do not invoke a store write or any `roadmap_log` op, between the
first undo and step 0. Through that span the store still records `ants-v1` and
the marker is still present, so the file is a generated file being hand-edited
and the next render discards the work silently.

**Both ends are load-bearing and neither is optional.** Leave the marker and
the detector still answers `ants-v1` (§ 3.5.1); on a project with a store row
the § 3.5.1 mismatch row then applies and **the store write refuses** — so a
reverter bricks every later `roadmap_log` write on that project, and cannot
tell until an unrelated append fails. **On a project with no store row there
is no step 5 to reverse**, exactly as there was none to run.

#### 3.10.4 Prefix conventions

This spec uses **one prefix per repo** (`ANTS-`, `VESTIGE-`,
…) by convention. Repos with multiple work streams sometimes
prefer **multi-prefix** schemes (`SH-`, `ED-`, `PHASE-`) for
lane visibility. Multi-prefix is permitted. Mixed-case prefixes
like `Sh-`, `Ed-`, `<project>-` parse, are fetched / flipped,
**and are accepted for allocation** — every *grammar* here is
case-insensitive, on the read side and the write side alike.

**That is the grammar, and it is not the key.** The allocator key
is **not** folded, so `Sh` and `SH` allocate over one namespace as
two — § 3.5.1 measures all three unfolded sites and calls it a live
hazard. **Do not read "case-insensitive" here as "mixed case is
safe to allocate."** It means an argument naming a mixed-case
prefix is accepted, and nothing more. Site by site:

- **Id parsing — case-insensitive.** The `roadmap-query` parser
  accepts any letter-containing, dash-then-digit token
  (`(?=[A-Za-z0-9_-]*[A-Za-z])[A-Za-z0-9][A-Za-z0-9_-]*-S?\d+`), so
  mixed-case prefixes **do** parse and can be fetched / flipped by
  id. Same regex family §3.5.1 documents — see the bullet-scan and
  `kIdIsh` patterns in `remotecontrol.cpp` and
  `RoadmapIndex::isCanonicalId`.
- **Id allocation — the ARGUMENT is case-insensitive; the KEY is
  not (§ 3.5.1).** The `roadmap_log`
  `id_prefix` argument (the counter-prefix override for
  `op:append` / `op:append_batch`) is validated by the *same*
  letter-containing, case-insensitive grammar (`kIdPrefixShape` in
  `remotecontrol.cpp`), **additionally capped at 16 characters** — a
  longer prefix parses and flips but cannot be allocated. A repo can
  pin a lowercase / mixed-case prefix (e.g. `a project`), and so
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
`.roadmap-counter` unambiguous. **A multi-prefix project has no
*per-prefix* counter carrier** — the file holds one integer, has no per-prefix
form, and no per-prefix filename is defined here or implemented
anywhere — so every prefix shares one integer. Allocation takes the
greater of that shared counter, the corpus floor (§ 3.5.1) and, where a
store row exists, the store's floor, and the
floor is the *dominant* prefix's unless the caller names one. **A
non-dominant prefix therefore inherits both**: it skips numbers the
shared counter burned, and floors to another prefix's mark. Neither
reissues a live id, which is what the floor is for. Store-backed, **this**
problem goes away: the `id_high_water` row is keyed per project **and**
per prefix.

#### 3.10.5 Heading-format roadmaps (`#### Pass N.M`)

Some projects (<project>-style) track work as `#### Pass N.M
<title>` level-4 headings with a `- **Status**: <word>` sub-bullet
instead of `- <emoji> [ID] **headline**` bullets (§ 3.5's order — the
ID sits immediately after the status emoji, never after the
headline). The reader classifies
these as `pass-headings` and synthesises a `PASS-<major>-<minor>
[-<sub>]` id per heading (**ANTS-1530**). Since **ANTS-2126**
`roadmap_log` also **writes** this format: `op:"append"` (needs a
`pass` arg, e.g. `"43.5"`), `op:"flip"` / `op:"flip_batch"` (locate by
the synthesised `PASS-N-M` id or `headline`), and `op:"annotate"`. Pass
ids are derived from the heading, never from `.roadmap-counter` (the
counter is left untouched). `op:"create_section"` is not yet supported
and still refuses `format_mismatch`. A `- **Status**:` of `dropped`,
`abandoned`, `wontfix` or a bare 🚫 reads as dropped; `roadmap_log`
writes `dropped`.

**`op:"append_batch"` writes this dialect as of ANTS-4354 (2026-08-15).**
A designator may be set **per bullet** — a `pass` on the `bullets[]` item,
mirroring `stable_id` — and the call-level `pass` is the fallback for any
bullet carrying none. So a batch of N passes states N designators.

**Which of § 3.5's required pieces reach this dialect: the ID, and
nothing else.** A pass block is a heading plus a `- **Status**:`
sub-bullet; it has no status emoji, no bracketed ID of its own, and no
slot for `Kind:` or `Layman:`. The writer does not refuse those fields,
it **drops them silently** — run 2026-08-12 against a two-pass fixture,
`op:"append"` with `pass:"1.3"`, `kind`, `source` and `layman` all
supplied, `dry_run:true`, returning exactly:

```
#### Pass 1.3 <headline>
- **Status**: in-progress
```

So § 3.5's `Kind:` / `Layman:` requirement governs the emoji-bullet
dialect and does not reach a pass block, and a conformance checker must
not fail one for omitting them. The ID obligation *is* met, by the
synthesised `PASS-N-M` (§ 3.12's migration table says so). **`Blocked-by:`
does reach this dialect, and it is the model for any field that ever
joins it** — as the sub-bullet `- **Blocked-by**: PASS-3-1`, alongside
`- **Status**:`, exactly as § 3.5's Link lines state, and import reads it.

**Status words, not emoji.** The sub-bullet's value is normalised by its
leading token per `roadmap-data-model.md` § 7.3.1, and the writer emits
the canonical `todo` / `in-progress` / `done` / `deferred` / `dropped` rather than
the `status` word passed to it.

**§ 3.5.4's execution contract does not reach this dialect as written.**
Its steps select a `##` block and read status emoji, and a pass block has
neither. An agent told to work a pass-headings roadmap therefore has no
stated selection rule; this section does not supply one, and a checker
must not read § 3.5.4 as breached here.

### 3.11 ROADMAP anti-patterns

- ❌ Status emoji other than ✅ 🚧 📋 💭 🚫. a project won't recognise
  them.
- ❌ Renumbering items when inserting. The whole point of stable
  IDs is to defeat this temptation.
- ❌ Multiple status emojis on one bullet (`✅ 📋 …`).
- ❌ Reordering bullets by ID. Position is priority; numerical
  order is not.
- ❌ More than ~3 🚧 bullets being worked on simultaneously (bullets
  carrying `Waiting-on:`, or a `Blocked-by:` naming an open item, are
  parked, not worked on — § 3.6.1).
- ❌ Mixing `[ ]` / `[x]` task-list syntax with the emoji
  status system on the same bullet (the formats coexist at
  file scope per § 3.10, but not at bullet scope). The one exception
  is the task-list adapter's own `- [ ] 🚧`, `- [ ] 💭` and `- [x] 🚫`
  forms, which `roadmap_log` writes to carry a status a checkbox cannot.

### 3.12 Store-backed roadmaps

A `ROADMAP.md` may be **hand-authored** or **generated from a store**.
Everything above this section applies to both; this section is what
changes when a project is generated.

**Status, as at 2026-08-09.** The store, its migration, its export, the
published render, the write half and the consumer cutover have all
shipped in the Ants Terminal project, whose
`docs/standards/roadmap-data-model.md` is the authority on the model
itself. The publish cadence and health checks have not started.

Everything in this section is settled. The five items previously marked
**TBD** here were closed on 2026-08-09 by that project; two of them had
already been decided in code and only lacked a document pointing at the
decision. They were carried as TBD rather than guessed because the
reason this section exists at all is that a migration ran against a
foundation that had not been written down — and one of the five turned
out to rest on a false premise, which a guess would have preserved.

#### The generated render

**The generated render is a conforming `ROADMAP.md`**, on a project already
on this emoji-bullet dialect — the scope *Cutting over does not convert a
project's dialect* below sets. It carries every
required piece of § 3.5 — status emoji, `[PROJ-NNNN]` ID, bold headline,
`Kind:` — in full detail per item, and it carries `Layman:` **only where the
store holds one** (`roadmaprender.cpp` guards that line on a non-empty value).
That is not a defect in the render: § 3.5's `Layman:` requirement is this
copy's own hardening and binds the author, where upstream's § 8 lists the
render's required pieces as the four above. A conformance check built against
generated roadmaps must not fail one for a missing `Layman:`. **One further
exception:** an
off-grammar ID imported verbatim (`roadmap-data-model.md` § 7.1 forbids
inventing a dash) renders as stored, so a project holding `[Cl9]` emits it
where § 3.5 asks for `[PROJ-NNNN]`. A conformance check reads the
quarantine set first — `roadmap-data-model.md` § 7.1 defines it, and its § 8
names the quarantine report as what says which items are in it — or it fails a render that is behaving as specified. The obligation runs that way round: a
render that dropped a required piece would break the CHANGELOG and
commit-subject matching of §§ 3.6.2–3.6.3 in every generated project. So
generation does not amend this standard, and the filename does not move.

**Cutting over does not convert a project's dialect.** The render owns
the file only where the project is already on this emoji-bullet format;
a GFM (§ 3.10) or pass-headings (§ 3.10.5) project can be store-backed
without its `ROADMAP.md` being rewritten into a shape it declined.

> **What the render does for such a project is settled, and it is settled by
> the governing pair rather than here:** `roadmap-data-model.md` § 10 states
> that on a cut-over GFM or pass-headings project **the roadmap is spliced,
> not generated**. So the render does not own the file, and *A generated file
> is not hand-edited* does not reach such a project. Do not infer the
> mechanism from the renderer instead — `roadmaprender.cpp` selects an
> emitter by `opts.dialect` — `passBlockText()` beside `bulletText()`
> (ANTS-4803) — and `roadmapwrite.cpp`'s `dialectOf()` reads
> `source_format` to fill it. That decides *what is emitted*, never
> *whether the render is invoked*, which is the question here.
Otherwise § 3.10.2's promise that projects preferring GFM stay on GFM
would be withdrawn silently, by a migration rather than by a decision.
That promise is already narrower than it reads — `op:"append"` writes
ants-v1 bullets into a GFM file, which § 3.10.2 now declares — but that
narrowing is per-bullet and stated, where a whole-file rewrite would be
neither.

**What the render leaves out is *which* items appear, never how much
detail each carries.** Items the store marks internal are
excluded. Detail is not reduced.

**A dropped item is published as 🚫** (§ 3.3, ANTS-4977).
`roadmap-data-model.md` § 7.5 owns render membership, and its one
exclusion is `internal`.

**A generated file is not hand-edited.** An edit is silently lost at the
next generation. What that costs is narrower than it first appears, and
it is the *hand procedure* that stops working, never the rule:

- **§ 3.9 archive rotation** — the snip-and-create is a hand edit and is
  discarded. Rotation itself survives; see below.
- **`changelog-format.md` § 4.3 release flow** — steps 1–2 touch `CHANGELOG.md`, which is not
  generated, and are unaffected. Steps 3 and 4 become store writes — see
  *The release flow needs one change* below, which owns that rule.

**A failed generation leaves the store ahead of the file**, and that is
the safe direction. The fix is to generate again — never a hand edit to
close the gap, for the reason above.

#### What a bullet must carry for a clean migration

An item missing a field migrates with that field *defaulted* rather than
asserted, and a defaulted value stays visibly second-class. Authoring
the full set from the first commit makes migration a straight import.

| Bullet field | Why it must be authored |
|---|---|
| Status emoji | Only ✅ 🚧 📋 💭 🚫 (§ 3.3). **Pass-headings projects are the exception** (§ 3.10.5): a pass block carries `- **Status**:` words instead, normalised by leading token, and has no slot for an emoji |
| `[PROJ-NNNN]` | Unique within the project, append-only (§ 3.5.1). **Pass-headings projects (§ 3.10.5) are the exception**: their ids are synthesised from the heading (`PASS-N-M`), which satisfies the id obligation in full — such items are not id-less and must not be allocated a second identity. They are not *allocated* ids, so renumbering a pass changes one, and that is the single place identity is not append-only. A known tension, owned by the migration spec |
| Bold headline | The technical one-liner. **Pass-headings: the `#### Pass N.M <title>` heading is it** |
| `Layman:` | Required (§ 3.5). It is what a reader sees first, so a missing one is a card written for the wrong audience. **Pass-headings projects are the exception here too** (§ 3.10.5): a pass block has no slot for it and the writer drops it silently, so its absence is not migration debt |
| `Kind:` | Canonical enum only (§ 3.5.3); a non-canonical value needs a mapping decision. **Pass-headings: as `Layman:` above** |
| `Source:` | Where the item came from something datable, the **dated** value survives archive rotation and beats a git-derived date. `planned` has no dated form and omitting it is correct per § 3.5.3 — migration reads an absent `Source:` as `planned`, so a terse planned bullet is not migration debt |
| `Priority:` | `1`–`5`. Imported when the line sits among the bullet's closing trailer lines (`roadmap-data-model.md` § 7.5); higher in the body it stays prose. A CRITICAL/HIGH/MEDIUM/LOW word in the headline does not set `priority` either — reading it would be an inference from prose, which § 10 names an anti-pattern. |
| `Lanes:` | Optional, already first-class |
| `Evidence:` | Optional, and migrated — `roadmapmigrate.cpp` carries the parsed list onto the item and the render re-emits it. Listed because its absence from this table read as "not migrated", which is the one thing it is not. `Waiting-on:` really is absent: nothing harvests it, so it stays body prose. `Blocked-by:` is a Link line, carried as a relationship row (§ 3.5) |

**Most existing bullets across existing projects are missing at least
one of these** — that is the migration debt, and it is why the fields
are worth authoring now rather than back-filling later.

#### The render lists closed items

It does, and `ROADMAP.md` therefore stays an input to the ID high-water
mark. Two independent reasons, either sufficient: §§ 3.6.2–3.6.3 match
CHANGELOG entries and commit subjects against bullet **headlines**,
which silently stops working for released work if closed bullets leave
the file; and the render's membership losslessness is defined as exactly
one exclusion — internal — so a second class contradicts it.

Size is handled by rotation, not by hiding closed work.

#### Rotation is a store operation

The archives are not lost at cutover. Migration ingests
`docs/roadmap/<M>.<N>.md`, each section records which archive it came
from, and the renderer is multi-file: it buckets sections by that field
and writes each file back. What the next render discards is only the
**rotation trigger** — the hand snip-and-create.

So rotating a closed minor is `roadmap_log op:"rotate_minor"`, taking the
closed `<MAJOR>.<MINOR>`. It reassigns that field on the minor's sections,
**re-slugs each moved section**, and re-renders. Both files then land
correctly with their byte content preserved, and nothing is snipped.

**A closed phase rotates the same way**, given `phase` (`P02`) instead of a
minor. It writes `docs/roadmap/P02.md`. It refuses the highest-numbered
phase in the live file, which § 3.9 keeps.

**The re-slug is not optional** — the import prefixes every archive section's
slug with its archive's prefix (`<M>-<N>`, or `p02` for `P02.md`), so a
section that moves and keeps its old slug collides with the live roadmap's
namespace.

**The trigger does not move** — § 3.9's rule still decides *when* to
rotate: a minor or major bump on a versioned roadmap, phase closure on
a phase-block one. What changes is only what happens at that moment:
call `rotate_minor`, not snip the file.

**A cut-over project with no rotation grows without bound**, and on the
surveyed project rotation had effectively never run — so this is a
pre-existing problem the cutover inherits rather than one it creates.

**`rotate_minor` does not enforce the rotation event**: a minor with
nothing open can still be the current one. So call it from a bump recipe,
on a minor or major bump only (ANTS-4081). It refuses `minor_not_closed`
while the minor holds an open item, and `section_not_closed` for a phase.

#### The release flow needs one change, not a replacement

`changelog-format.md` § 4.3 steps 1–2 are `CHANGELOG.md` edits and are untouched. Step 3 — the
🚧 → ✅ flip — is a roadmap edit and, on a cut-over project, goes through
the store's write verb, which mutates the store and re-renders. The rule
that broke was never the flow; it was the assumption that a human edits
the text.

**Step 4 is a section-title edit, not a status flip.** It renames a
release block's heading from `(target: YYYY-MM)` to `shipped (YYYY-MM-DD)`,
and a hand edit to the generated heading is lost at the next render. It is
`roadmap_log op:"retitle_section"` (ANTS-4070), which takes the section's
slug and the new title and **recomputes the slug**. The reply carries
`previous_slug` beside the new `slug`, so a caller holding the old address
learns it moved.

**Restructuring a generated roadmap's blocks has store operations too.**
`op:"amend_field"` with `field:"section"` moves items; `move_section`,
`delete_section` and `retitle_section` move, remove and rename sections.
So a store-backed project can adopt § 3.2's release-block default from an
existing phase block by tooling. Checked 2026-10-12 against `roadmap_log`'s
op enum.

#### Non-conforming statuses normalise by leading token

A free-text status is classified by its leading word, with any prose
tail ignored; the raw string is preserved alongside the normalised
value. A word with no mapping falls back to `planned`, and that value is
recorded as **defaulted** rather than asserted.

That distinction lives in the store and the export, **not in the
render** — a defaulted 📋 and an asserted one are the same bullet on the
page, and § 3.11's status rule means they must be. So "a defaulted
value stays second-class" is a claim about the store, and it is only
checkable there.

**The mapping table is owned by `roadmap-data-model.md` § 7.3.1 and is
deliberately not copied here** — a table restated in two standards is
two tables that will disagree.

Two decisions inside it are worth naming because they were the ones in
doubt: `deferred` normalises to `considered`, and `partial` to
`in-progress`. Neither needs a new emoji, so § 3.11's status rule
stands and no sixth status is introduced.

**`partial` was decided on 2026-08-09, was not in the code at that date,
and has since landed** — it fell through to `planned`, defaulted, and
would have migrated items as not-started when they had plainly begun.
Verified 2026-08-12: `src/roadmapmigrate.cpp` and `src/roadmapparse.cpp`
both carry the word, and `roadmap-data-model.md` § 7.3.1's table maps it.
The re-import it was blocking is unblocked.

**Rejecting unmappable values at migration was considered and refused.**
It would halt a whole project on a handful of values, most of which the
fallback already handles correctly — and the total fallback is what
stops the next project's invented vocabulary from becoming a migration
blocker.

#### The backup export

`roadmap-export/<export_slug>.jsonl`, at the root of the private config
repo (`<pack>/`). The slug may be supplied explicitly; **absent one it
is derived** from the project directory's leaf name, lowercased, with
runs of ASCII non-alphanumerics between two alphanumeric runs collapsed
to a single `-` and leading and trailing runs **dropped**. The dropping
is not incidental: the schema constrains a slug to start with an
alphanumeric, so a derivation that kept a leading `-` would produce a
slug its own store rejects. **Nothing about the derivation makes the slug unique.** Two projects whose
directories share a leaf name derive the same slug and would overwrite each
other's export. **Supply the slug explicitly wherever that is possible**; a
derived slug is a convenience for the single-project case. The
format is JSON Lines,
one canonical JSON object per line, so a changed item is a one-line
diff. `ANTS-3761` owns the serialisation.

**The export directory must ship with its `.gitignore` entry in the same
change.** That repo's `.gitignore` is an allowlist: a directory not
named in it is written and silently never committed. Verify the first
export with `git log -- roadmap-export/` — **not** `git status`, which
showed clean throughout the incident that comment block in the
`.gitignore` records.

## What checks this

**The best-checked standard in the set, and for one reason: a parser
binds to it.** Where a rule decides whether the store can read a file,
the importer is the check and it is unforgiving. Where a rule is about
what the text *means*, nothing checks it at all — and that split runs
straight down the middle of this document.

| Rule | What catches a breach |
|------|----------------------|
| §3.2 heading hierarchy | **nothing.** The section walk takes any `##` or `###` heading as a section and compares it against nothing, so a heading that is neither a release, a phase nor an `FP`/`DS` fold-in parses cleanly — the reference corpus carries several. The release-block default, the both-shapes precedence rule and the 1.0 transition go unchecked for the same reason, and this repository's own roadmap was found in breach by a person (CFG-0321) |
| §3.1 the format marker is present | **nothing.** §3.1 makes it REQUIRED and says a checker fails a marker-less file; no such checker exists, here or upstream. The importer does not fail one — it falls back to a best-effort parse, which is precisely §3.5.1's non-deterministic dialect classification and therefore a best-effort id carrier. The most consequential unchecked rule in the document |
| §3.3 status emojis | The importer: an unrecognised marker is not a status, so the bullet does not get one |
| §3.4 theme emojis | **nothing** — themes are decorative to the parser, so a wrong or invented one imports cleanly |
| §3.5 bullet structure — the trailer vocabulary and its grammar | The importer, per field. A malformed trailer is dropped or refused rather than guessed at |
| §3.5 `Kind:` is present on a new bullet | **Partial:** the writer — `roadmap_log op:"append"` refuses `missing_field`. It does **not** cover a hand-edited bullet, which nothing rejects: a missing field is not a malformed one, so it takes §3.5.3's read rule and migrates `defaulted` (§3.12) |
| §3.5 `Layman:` is present on a new bullet | **nothing.** The writer takes it as optional and the importer cannot miss what was never there. Unlike `Kind:` there is no path that catches it at all |
| §3.5.1 an ID is append-only; §3.5.2 position carries priority and numbering does not | **`Partial:`** the allocator, on the path it owns — every allocation floors to its carrier's high-water (§3.5.1), so it cannot reissue an id that carrier holds. **Nothing** catches a hand renumber, which is where append-only actually breaks. Both rules are properties of the file's history rather than of any one state of it, and no tool holds the previous version to compare against |
| §3.5 trailer labels are cased as written | **nothing, and a breach is silent.** The three case-sensitive labels simply do not match, so the bullet declares nothing and is defaulted — indistinguishable from a bullet that never had the field. This is the most easily made breach in the document |
| §3.8 findings fold-in heading conventions — theme emoji, date-stamp, source-stamp, opening counts | **nothing** — the heading is prose to the parser, so an undated or unsourced fold-in imports cleanly. The conventions are for the reader; §3.5.4 reads none of them |
| §3.5.3 a review finding's `Source:` and natural `Kind:`; §3.8 its `Priority:` | **`Partial:`** `roadmap_log` corrects a known old source name and warns on an unknown one and on a review kind (§3.5.3). **Nothing** refuses a finding with no `Priority:` |
| §3.5 `Blocked-by:` names an item that exists, with no cycle | **`Partial:`** on a store-backed project, `roadmap_log op:"link"` refuses an unknown target in the project (`link_target_not_found`) and a same-type cycle (`link_cycle`). A hand-written line on a markdown-backed project is checked by nothing |
| §3.5 `Blocked-by:` is not conflated with `Dependencies:` | **`Partial:`** the parser reads the two labels as different fields (`Dependencies:` to `relates-to`, a Link line to `blocked-by`). Nothing stops an author writing the wrong one |
| §3.5 a 🚧 item whose next move is external carries `Waiting-on:` | **nothing.** The field is new and authored-only: no importer field reads it, and `roadmap_log` has no parameter for it, so it is written into the bullet body. A 🚧 item that is stalled and silent parses exactly as well as an honest one |
| §3.6 current-work signaling — no more than ~3 🚧 *being worked on* (§3.11; a bullet carrying `Waiting-on:` is parked and does not count) | **nothing** — several in-progress bullets parse perfectly and simply all show as in progress |
| §3.7 release blocks, §3.9 archive rotation | **Partial, and only the versioned half:** the importer, for shape only. It does not cover *timing* — a roadmap that should have rotated and has not is well-formed, so nothing catches a rotation that never happened. **Nothing checks that open work moved forward before a hand rotation**, or that a block was placed by its heading's minor; `rotate_minor` refuses `minor_not_closed` on an open minor (§ 3.12). **And the no-leading-zeros half is checked by three readers of four:** `parseArchiveFilename` compiles `^(\d+)\.(\d+)\.md$`, so the viewer loads `00.07.md` as minor 7 beside `0.7.md` while discovery and migration skip it — § 3.9 carries the detail. Added 2026-08-25 (CFG-0241) |
| §3.10 GFM task-list compatibility | **`Partial:`** the importer refuses a file in which it finds no recognised signal at all (`sawSignal` false). It does **not** refuse an unlisted dialect — `detectRoadmapFormat()` answers `ants-v1` for input it does not recognise, so an invented dialect carrying any recognised signal imports with defaulted fields. §3.12 records that the total fallback was chosen deliberately |
| §3.12 store-backed roadmaps | The store's own schema and its acceptance tests |
| § 4 CHANGELOG format | Owned by [`changelog-format.md`](changelog-format.md), which carries its own checks table |
| This file does not contradict its upstream (the header note) | **nothing, for this pair.** `.githooks/check-copied-standards` skips a `PARTIAL` carrying a valid `OWNED-HERE` marker, and upstream carries one — verified by running it 2026-09-06: this file is not named in the output at all. The checker does report `MIRROR-DRIFTED` and `OWNED-HERE MALFORMED` as findings for other pairs, so it is a verdict there and silent here. It never compared **any single passage** in any case; It does not cover **any single passage**: nothing compares one claim here against upstream, which is why the fork survived four cold loops, a lane reading one document and unable to see outside its packet. Putting the upstream passages in the review packet is the manual stand-in; the header note is what makes "which copy is right" answerable at all. While the `OWNED-HERE` marker stands, a re-run prints nothing for this pair either, so there is no figure to record. |
| Every bullet's status is *true* — 📋 means not started, ✅ means shipped | **nothing**, and it is the most valuable gap here. Status is the field everything downstream trusts, it is set by hand, and a bullet marked shipped against unshipped work parses exactly as well as an honest one. Only running the feature settles it |

## Cold-eyes loop log

Rows live in [`docs/reviews/roadmap-format-loop-log.md`](../docs/reviews/roadmap-format-loop-log.md).
`documentation.md` § 9.1 owns the form.
