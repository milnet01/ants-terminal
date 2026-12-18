# write-code: reds on code this edit did not write

Read this when a test or checker goes red on rows or code this edit did not
write, or before this edit writes or re-anchors a scrape-test anchor, at step
2 or step 4 of `SKILL.md`'s run path.

**A source-scrape test is position-sensitive, so an edit that changes nothing
can still redden it — including a comment.** These tests anchor a byte window
on the *first textual mention* of a symbol. A mention added earlier in the file
slides the window off the body it was meant to cover. The break then surfaces
far from your edit, looking unrelated. **When a scrape test goes red on
rows you did not touch, suspect the anchor before the assertion** — the repair
is to re-anchor the window, never to relax the assertion. **Say which repair you took
and why.**

**Choose the anchor for distinctiveness — the same test the constant and rename
rows apply to a search term.** **Where the only anchor available is a common literal, say so rather than anchoring on it** — the check does not fire into a false green, and a test that can never be made to fail is the outcome this rule exists to prevent. An anchor on a common literal matches something
incidental wherever the window lands, so the test can never be made to fail,
and unfailable is indistinguishable from passing. 

**A correct new declaration can redden a checker on code you never touched.**
The note above is one case of a wider shape: any checker scoped to the file or
the project, rather than to the block, reads your new name against every old
one.  **Suspect your declaration before
the old code, and repair by renaming yours** — editing what the warning points
at is the `coding.md` §1.7 breach it tempts you into. **Scope: a red whose
subject is code this edit did not write.** **Which side is at fault is
judgement with no determinate output** — say what you concluded and why.
