# write-code Phase 1 row: rendered-state

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**rendered text that depends on state a client script changes in place** —
a label, count or status a page shows and a script later rewrites.

## Check

that the text is right in **both** states: as first rendered, and after the
script changes it. A check of the first render passes while the updated text
is wrong, and the reverse.

## Verb → fallback

Load the page in a headless browser, read the text, trigger the change, and
read it again.
Where no headless browser is available, say the second state was not checked.
