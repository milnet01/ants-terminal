# Roadmap source — shared reference

> **Purpose — so that a skill reading a project's roadmap reads the copy that
> is authoritative, and says which one it read.**

**Reviewed on its own, not as part of any caller.** A `_shared/` file is in no
skill's `references/` and belongs to no single skill, so `review-skill`'s
subject definition does not reach it (CFG-0188). Its own Purpose sentence is
what a review holds it against.

## The rule

**`ROADMAP.md` is no longer the source of truth on every project. Ask, do not
assume.** One call answers it:

```
roadmap_query {caller_cwd:"<path>", mode:"section_index", slugs_only:true,
               fields:["source","path","slugs","total"]}
```

**`total` is named because this mode carries no `warning`.** Measured
2026-08-26 against a roadmap with nothing parseable in it: the answer is
`total:0` with **no `slugs` key and no warning**, and `slugs` is not reported
in `fields_unmatched` either. So an unreadable roadmap and a project with no
sections are the same envelope, and `total` is the only field that separates
an empty index from a full one. Read it before trusting an empty `slugs`
(CFG-0248).

The `source` field names **the backend that answered** (ANTS-4402) and is the
whole answer. It takes two values.

| `source` | What is authoritative | How to read it |
|---|---|---|
| `store` | **The roadmap store (a database).** `ROADMAP.md` is a *generated render* of it. | `roadmap_query`. Do not grep the file. |
| `markdown` | **`ROADMAP.md` itself.** | The file — and then its dialect matters (below). |

**Say which one answered, in the report.** A skill that read a render and a
skill that read the source produce the same-looking output, and only one of
them is checking the project's actual record.

## Why a migrated project can still answer `markdown`

**Migration does not imply the store serves the project.** `roadmap_migrate`'s
own description states it: *"only an `ants-v1` roadmap is SERVED from the store
afterwards: a github-task-list or pass-headings project migrates `ok:true` and
`roadmap_query` keeps answering `source:"markdown"`."* The verb returns
`store_backed` for exactly this reason.

So **`ok:true` from a migration is not evidence the store is authoritative**,
and the dialect is what decides. Do not infer the backend from whether a
migration ran; read `source`.

Measured 2026-08-21 on this machine: `<pack>/` answers `store`, and a project —
a task-list roadmap — answers `markdown`.

## The verb normalises the dialect; the greps are the fallback

**`roadmap_query` returns a normalised `status` whatever dialect the roadmap is
written in, and whichever backend answers.** Measured 2026-08-21 on a project —
`format: "github-task-list"`, `source: "markdown"` — every shipped bullet came
back `status: "✅"`, and `status: "shipped"` worked as a filter. So a caller
that can make the call **does not need to know the dialect at all**.

**Reach for the greps below only where the verb is not available** — no MCP in
the session, or a project the verb refuses. Writing them when the verb would
answer is the defect this file exists to stop, one layer down: it works, it
returns the right number, and nothing in the output says a single call would
have done it. Recorded 2026-08-21, found by the `cut-release` run.

`roadmap-format.md` § 3.10 admits three dialects, and they share no spelling:

```bash
grep -cE '^[[:space:]]*-[[:space:]]*[✅🚧📋💭]' ROADMAP.md      # ants-v1
grep -cE '^[[:space:]]*-[[:space:]]*\[[ xX]\]' ROADMAP.md      # github-task-list
grep -cE '^[[:space:]]*-[[:space:]]*\*\*Status\*\*:' ROADMAP.md # pass-headings
```

**A roadmap may carry more than one.** Measured 2026-08-21 across the 16
projects here holding a `ROADMAP.md`: fifteen are `ants-v1` alone, and a project
is mixed — 31 `✅` bullets beside 408 `[x]` ones, 439 shipped claims. **That
figure is `roadmap_query status="shipped"`.** The greps above return 413 `[x]`,
because they also match five nested sub-items the verb does not count as
bullets. Corrected 2026-08-24 (CFG-0198): four documents carried 30 and 443,
which no instrument reproduces.

**A marker that matches nothing returns zero bullets, and zero bullets produce
zero findings — which is also what a clean project produces.** So report the
count taken, including when it is zero, and name the dialect it came from.

## The file can diverge from the store, and the divergence is one-directional

On a store-backed project **every `roadmap_log` write re-renders the whole
file**, so a hand edit made outside the store is reverted; the write reports
`discarded_external_edits`. `roadmap_migrate` never writes `ROADMAP.md` at all
(`markdown_rewritten` is always false), so a byte-identical file and a clean
`git status` straight after a migration are expected and are **not** evidence
the migration did not run.

**What this means for a skill that checks whether a record is true:** on a
store-backed project a claim read from `ROADMAP.md` may be a hand edit that no
longer exists in the source and will vanish at the next write. Read the store.

## A rotated bullet is in neither the store's answer nor the file

`roadmap-format.md` § 3.9 rotates shipped bullets out of `ROADMAP.md` into
`docs/roadmap/<MAJOR>.<MINOR>.md` at bump time. **`roadmap_query` reports those
rather than dropping them**: they come back under `archived_ids`, with
`archived_sources` naming the archive file each one sits in. An id in neither
`matched_ids` nor `archived_ids` never existed.

**So archived and never-existed are distinguishable, and a skill need not grep
the archive glob to tell them apart.** Measured 2026-08-21 against
a project.

**What the verb does not return for an archived id is its status.** Open the
one file `archived_sources` names and read it there. **Do not assume an archive
holds only shipped work** — a project's two archives hold 18 shipped
bullets and 2 still `💭` considered.

## Callers

`check-queue`, `adopt-project`, `review-ledger`, `cut-release`. Each states its
own scope for what it does with the bullets; this file settles only where they
come from.
