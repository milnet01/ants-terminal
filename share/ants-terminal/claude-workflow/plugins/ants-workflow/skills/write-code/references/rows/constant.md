# write-code Phase 1 row: constant

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**wrote or changed** a constant, default or limit — **or added to a set whose size is stated somewhere, or moved an item from one set to another**

## Check

**A NEW constant has no old value. Where it is a MAGNITUDE the magnitude check below is its whole check** — jump to it, and note that check is judgement, not a search: no tool compares a timeout to measured latency. **A new constant that is not a magnitude — a default string, a key, a mode name — fires nothing in this row.** A CHANGED one owes both: tests and config hardcoding the old value, **and prose *or a guard test* asserting the old count**. **A move between sets also makes false any document listing the DESTINATION set without the item.** A search for the moved item cannot find that document, because it never names the item. Search a distinctive sibling already in the destination set as well. Where none exists, the clause does not fire, and the run says so.

## Verb → fallback

`workspace_search` the **old value in a form that is distinctive** — `== 7`, `kMaxRetries`, `"7 detectors"`. Then search the old count as digit and word, docs and comments included. **That clause fires on the counted-set limb only, and takes the same distinctiveness floor as the value search** — the count with its noun (`"7 detectors"`, `"seven detectors"`), never the bare digit. Where no such form exists the clause does not fire, and the run says so. **Never search a bare small integer.** `3` returns thousands of lines on any real project, and the row becomes unrunnable. Where the value has no distinctive form, this check does not fire. The pair list is the mechanism instead. **Say when it did not fire** — a declined row and a row that searched and found nothing are otherwise the same report. **A guard test pinning a total is the case that bites**: a test asserting the repo's test count reddens when you add a test file. It surfaces at the test run rather than at edit time.  Search the test tree for the old total as well as the docs. **The same floor applies there** — never the bare digit. Where the test tree states the total only as a bare digit, the search does not fire, and the run says so.  **And if the value is a magnitude, check it against the scale it actually runs at** — a distance against the world's extent, a timeout against measured latency, a threshold against the real value range. A number that sounds reasonable in isolation is not one.  **A test can pin the value without ever naming it** — a whitelist of literals, a length bound — and no search for the old value finds that; the *value a test elsewhere pins* row is what does
