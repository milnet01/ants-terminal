# Performer sweep — shared reference

> **Purpose — so that correcting a rule reaches every place that rule is
> performed.**

Every rule below traces to that sentence, or is labelled as not tracing.

## The shape

A rule is **stated** in prose and **performed** somewhere else — a trigger row,
a housekeeping table cell, a stop-condition bullet, a phase step. A correction
lands in the prose. The performer keeps the old instruction.

A conformer reading only the performer breaches. And the prose now says the fix
happened, so the next reader has a note asserting the thing is correct.

**Why the prose gets fixed alone.** Whoever writes the correction is reading the
prose. The performer is elsewhere in the file, often in a table, where the same
claim is one cell rather than a sentence — so it does not match a search for the
prose wording.

## The check

**After editing a rule, search the subject for the rule's SUBJECT** — the tool
name, the section name, the flag, the skill name. **Not for the words you just
changed.** Then read every hit and ask whether it performs the rule you edited.

```
workspace_search  pattern: "<the noun>"  match_wrapped: true
```

**`match_wrapped: true` is not optional.** These files hard-wrap at about
seventy columns, so most instructions worth searching for span a line break, and
a line-oriented search returns nothing on text that is present and exact.

**Zero performers and a phrase that merely wraps are the same output.** That is
this reference's own failure mode arriving inside its own check, so the flag is
what separates them. Measured closing CFG-0208: a plain grep returned zero,
*"no performer changed"* went into a commit message on that evidence, and the
same search with the flag found three.

## Scope — and what it must not fire on

- **The subject is the document set you just edited.** One file where the rule
  lives in one file; the skill and its `references/` where it spans both.
- **It fires on an edit that changes what a rule INSTRUCTS.** Not on a typo, a
  corrected citation, a reworded example, a refreshed date.
- **It is not a review.** It finds performers; whether a performer is now wrong
  is the reader's judgement, and the sweep neither decides nor reports it.
- **It does not fire on a dated record.** A `ROADMAP.md` note, a `CHANGELOG.md`
  entry and a loop-log row describe a past state by design.

## What it cannot do

**Nothing checks that the sweep ran.** A run that skipped it and a run where the
search found nothing produce the same artifact. The check rests on whoever made
the edit.

**A performer that shares no token with the rule is missed.** The search is by
noun; a row that performs the rule without naming its subject is invisible to
it, and no rule is proposed for that.

## Why this file exists

The shape recurred across the CFG-0196 programme — in `check-code`,
`review-tests` and `review-skill` — and `CLAUDE.md` records it about its own
version-pin sentence. Each time the prose was corrected and the performer was
not.

**CFG-0210 holds the cases and their measurements.** They are records, so they
live there rather than here.

Caller list: `workspace_search` with `caller_cwd` at `<pack>/`,
`pattern` `performer-sweep`, `files_only:true` (verified 2026-09-21).
