# Quotation check — shared reference

> **Purpose — so that a quotation a review lane offers is judged present or
> absent in the file it cites, correctly, whatever hard-wrapping, blockquote
> markers or link markup lie between.**

Does a lane's quotation appear verbatim in the file it cites? This is Phase 4
item 1 of every review skill that verifies findings, and the reason it needs a
shared home is that it is a *normalisation* problem, not a grep.

**Every skill that verifies a lane's quotation calls it.** Each keeps its own
scope line — what the check is being asked about, and what it cannot answer for
that skill — and points here for the mechanism. Caller list: `workspace_search` with `caller_cwd` at `<pack>/`,
`pattern` `quotation-check`, `glob` `skills/**`, `files_only:true`; keep the
skill files only, and a verifier that never names this file is not found by
it. A count here would go stale, and did: this named three while
`adopt-project` — the skill CFG-0165 left out, brought in 2026-08-21 — was
already a fourth. *(The caller list is declared housekeeping: it serves
whoever edits this file, and no verdict differs without it.)*

**Why this file exists.** The three skills carried the same six-line pipeline
as prose, each with its own rationale beside it. It was repaired twice — the
`sed` on 2026-08-19 (CFG-0151), the `--` on 2026-08-20 (CFG-0163) — and each
repair cost three edits. Two defects, six edits, in three skills that each gate
other people's documents for exactly this diverged-copy shape
(`documentation.md` § 2.1). Consolidated 2026-08-20 (CFG-0165).

## Run the script; do not re-type the pipeline

```bash
<pack>/skills/_shared/quotation-check.sh <subject-file> <quotation-file>
```

**A subject written `git:<rev>:<path>` is read from that commit**, by
`git show <rev>:<path>`. The path is from the repository root; write
`./<path>` for one from the current folder. Use it for a quotation of
text a later fix removed. It works in a manifest row too.

**Both known defects were introduced while re-typing the pipeline into a
shell by hand.** That is the failure mode the script removes, and it is the
reason this reference ships an executable where the rest of `_shared/` is prose
only — decided by the user 2026-08-20.

**The exit status is three-valued, and reading it as a boolean is the bug that
caused CFG-0163.**

| Exit | Meaning | What to do |
|------|---------|------------|
| 0 | HIT — present verbatim after normalisation | The quotation is verified. |
| 1 | MISS — the search ran, the text is not there | A real miss. **Find what the lane actually read before dismissing the finding** — it is usually right about the defect and wrong about the location. |
| 2 | ERROR — the search did not run | Says nothing either way. Fix the call and re-run; never record a MISS from it. |

`grep` exits non-zero on an *invalid option* as well as on no-match. A caller
collapsing 1 and 2 into "missing" records a MISS on a quotation that is present
and exact, which is precisely what item 1 exists to prevent.

## Batch mode — many checks, one process

Added 2026-08-21. **The single-check form is unchanged and remains the
contract**; this is an additional form for a run verifying many quotations.

```bash
quotation-check.sh --batch [--quiet] <manifest>
```

The manifest is one check per line, TAB-separated: `<subject-file>` then
`<quotation-file>`, exactly two fields; a row with more is an `ERROR` row.
A relative path not found from the current folder is read from the
manifest's own folder.
Blank lines, lines of spaces and `#` comments are skipped. A CR before the
newline is ignored, and a last row with no newline is still checked. It prints one
result line per row — `HIT`, `MISS` or `ERROR`, then the two paths — so the
caller reads per-row verdicts rather than inferring them from a single status.
An `ERROR` row's reason goes to stderr.

**`--quiet` prints only the `MISS` and `ERROR` rows**, then one line such as
`48 HIT, 1 MISS, 0 ERROR`. Use it when you read the output yourself. A tool
that parses every row, such as `tools/lane-verify`, uses the default.

**The run-level exit keeps the three-valued meaning, and ERROR outranks MISS
deliberately.** `0` every row hit, `1` at least one miss and no error, `2` at
least one row could not be checked. A batch where one check did not run is a
batch whose answer is incomplete, and reporting that as *"some missed"* is the
same collapse the single form exists to refuse.

**Why this traces rather than being a convenience.** Verification cost was
buying a cap: `adopt-project` had to say a cap on how many quotations get
checked is acceptable, because 26 quotations meant 26 processes and 26 files —
measured twice, on two runs of that skill. Cheap verification removes the
pressure to cap, and an uncapped check verifies more quotations. **Scope: it
changes the COST of checking many, never the verdict of any one.** The
comparison each row performs is byte-for-byte the single form, because both
run the same function. Every row runs in one process. A subject file is read
at most once per pass (the first search, and the retry after a MISS) while
the cache holds it.

## How the quotation reaches the check

**Write the quotation to a file, and pass the path.** Never interpolate it into
a shell assignment, an argument, or an unquoted heredoc.

The quotation is a subagent's returned text, quoting a file that may contain
anything. Under a double-quoted assignment a quotation containing `$(...)` or a
backquote is command substitution and **executes**; one containing `"` or a
backslash silently changes what is searched for, producing a false MISS or a
false HIT with no error to notice. The rules being quoted are shell-bearing
markdown — `write-code` and all three review skills carry fenced shell — so
this is an ordinary input, not a contrived one. Filed as CFG-0168, closed by
the file-passing route on 2026-08-20.

Severity is bounded: the subagent is our own lane, and `review-lane` holds no
`Write`, `Edit` or `Bash`, so the realistic case is the silent-corruption one
rather than execution. That is still a check whose failure mode is certifying a
quotation nobody verified.

## The pipeline

The script's `flatten()` is the pipeline; read it there. A copy here drifted
from it once (a project 2026-09-28), so this section explains its parts and
does not repeat them.

**The `--` is load-bearing.** A quotation beginning `- ` — any markdown list
item — reaches `grep` as a string starting with a hyphen and is parsed as an
option. Fixed 2026-08-20 (CFG-0163), after four of one lane's five quotations
missed this way during a `review-contract-set` run; all four were present, and
all four matched the moment `--` was there. A `§ Scope` exclusion is a bullet,
so this is the ordinary shape rather than an edge case.

**The `sed` was missing until 2026-08-19 (CFG-0151).** Whitespace normalisation
alone leaves a `> ` standing wherever a quoted passage wraps, so the marker
lands *inside* the search string and matches nothing. Demonstrated that day
against `standards/changelog-format.md`, a document `review-contract` had
already gated for three loops: a four-line quotation copied verbatim out of its
opening blockquote missed under the old pipeline and matched under this one.
Not a rare shape — `roadmap-format.md` carries 78 blockquoted lines,
`changelog-format.md` 13, `workflow.md` 7 — and every genre overlay, the whole
of `brief-core.md`, and a skill's `agents/` prompt are blockquoted, so an
orchestrator verifying its own instrument hits it too.

Measured on `review-contract-set`'s first run: **18% of quotations failed a
plain match this way, every one of them present and exact.** **That figure
measures that normalising is *needed*. It says nothing about whether the
normalising is complete** — which is the next section.

## What STRIP covers, and why that is the whole list

**Blockquote markers and their leading whitespace. Nothing else** — not list
markers, not heading hashes, not table pipes. (Links are rendered, and code
comment markers are dropped on a retry; see below.) **Settled 2026-08-20 (CFG-0166)
by measurement**, after the question was left open by CFG-0163.

**The principle: a blockquote marker is the only markdown decoration that
repeats on every wrapped line.** That is what makes it land *mid-quotation*,
where the lane's text has no marker and the file's does. A list marker, a
heading hash and a table pipe each appear once, at a position the lane's
quotation either includes or omits — and because the file is flattened and
searched as a substring, both readings match.

Measured against a fixture carrying all four kinds, seven shapes, current
pipeline:

| Quotation shape | Result |
|-----------------|--------|
| Blockquote, `> ` dropped from the quote | HIT |
| List item, leading `- ` kept | HIT |
| List item, leading `- ` dropped | HIT |
| Table row, pipes kept | HIT |
| Table cell text only | HIT |
| Heading, `## ` kept | HIT |
| Heading, `## ` dropped | HIT |

**Exactly one shape still misses**, and it is recorded here rather than fixed:
a quotation spanning **two or more list items** where the lane dropped the `- `
between them. The intervening marker is then inside the span. It is a real
shape — `§ Scope` exclusions are bullet lists — and it was not widened away for
two reasons. A quotation that drops an intervening marker is not verbatim, so a
MISS is arguably the correct answer. And stripping `- ` from the file would
join two separate bullets into one run of prose, letting a quotation match text
that was never contiguous: **a false HIT is worse than a false MISS, because it
certifies a quotation nobody checked.**

**A link is rendered, not stripped (CFG-0672).** After the join, both sides
turn `[text](url)` into `text`. A lane quotes a link as it reads it, so
*"with Claude Code, Anthropic's"* missed a file holding `[Claude Code](…)`: a
quotation present, exact as read, and missed, which meets the bar below. It
cannot join separate items, so it adds no false HIT of the kind above.

**Bold and code-span marks are dropped on both sides, and CR and tab count
as whitespace (2026-09-28).** Each met the bar below: a project's lane quoted a
bold passage without its `**` and missed, and a CRLF file and a tab-indented
wrap each missed text that was present. Dropping a mark joins nothing, so it
adds no false HIT of the list-item kind.

**A code comment's `#` or `//` marker is dropped on a retry (CFG-0849).**
It repeats on every wrapped line, as a blockquote marker does. a project and
a project (2026-10-23) each had a true quote of a wrapped `#` comment read as
a MISS. The retry runs only after a MISS, and drops a leading marker.
The marker must be followed by a space or the line's end. The
quotation loses it on every line. The file loses it only on a line whose
previous line has the same marker, which is a wrapped comment's
continuation. So a quotation that keeps the markers still HITs on the first
pass. Joined list items still MISS, and so does a quotation that drops a
heading's `#` where the heading follows a paragraph.
`tests/features/quotation-check-comments/` locks both.

**Before widening STRIP, produce a quotation that is present, exact, and
missed.** The list-marker evidence that prompted the question — four of five
quotations missing in one run — was the `grep` defect above, not STRIP, and all
four matched once `--` landed.

## `workspace_search match_wrapped` does the same job, and this stays anyway

**Settled 2026-08-24 (CFG-0208) by measurement, not by argument.** The verb
normalises the same way this pipeline does — a run of whitespace in the pattern
matches a run of whitespace *and* blockquote markers in the text, two-sided —
so the question was whether it makes this file redundant.

Run against a fixture carrying both decisive shapes:

| Shape | This script | `match_wrapped` |
|---|---|---|
| Blockquoted, wrapped, markers dropped from the quote | HIT | HIT, **and names the line** |
| Spans two list items, intervening `- ` dropped | MISS | MISS |

**The second row is the one that decided it.** That MISS is deliberate here —
§ What STRIP covers explains why a false HIT is worse — and a replacement that
false-HIT there would certify a quotation nobody checked. It does not.

**So the verb is a correct implementation of this check, and it is not the
route.** Three reasons, in order of weight.

**Batch.** The verb takes one pattern per call, so N quotations are N round
trips. `--batch` is one process for N, and § Batch mode records that as the
thing which removed the pressure to cap coverage. A cheaper check verifies more
quotations.

**One route, one convention.** The exit reading has been got wrong once
(CFG-0163) and the pipeline twice. A second route means a second convention for
callers to read correctly — `ok:true` with an empty `matches` is this check's
MISS, and a refusal envelope is its ERROR — in a job whose whole failure mode
is confusing those two.

**Its advantages are narrower than they look.** The line number is useful, and
§ What this check does not answer already sends you to open the file, which is
what a MISS makes you do anyway. Shell safety is already bought by passing the
quotation as a file, and § How the quotation reaches the check bounds the
severity itself.

**What would change this: a caller that needs the line, or one checking a
single quotation with no batch to amortise.** There the verb answers directly
and this file does not stand in its way — read its verdict by the mapping
above, and say which route ran. **That mapping holds only for a call
that is case-sensitive, confined to the cited file (`glob`), with ignore
files bypassed (`respect_gitignore:false`) and a reply not `truncated`**;
any other call's empty result is ERROR, not MISS. **And the verb route is
invalid where the cited text carries link, bold or code markup**, which the
script renders and the verb does not.

## What this check does not answer

**Presence anywhere in the named file.** The pipeline flattens the file to one
line, so it cannot answer *where*. A finding that turns on where a passage sits
needs the file opened and read; this check will not tell you.
