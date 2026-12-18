# write-code Phase 1 row: second-reason

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**added code to a file for a reason that file did not already change for** — a second feature, another subsystem's concern — **or split one file into two**

## Check

`coding.md` § 1.8: is this file still one reason to change? **The test is co-change, not size, and the answer is usually to leave it alone.** **What this row decides is where the NEW code lands** — a second reason belongs in its own file. **That is declared housekeeping**: § 1.8 says outright it is *"not a correctness rule"* and that what it buys is throughput where sessions work one project concurrently, which is not this skill's Purpose. **The label covers that sentence only.** *Never split toward a line count* and *where you do split, § 1.7 governs* are outside it: they forbid lines this edit was not asked for. **The verdict is judgement with no determinate output — say which way you called it and why.** A split is right only where the two reasons have separate histories and separate callers. **Never split toward a line count** — § 1.8 calls a file per function the failure, not the goal. Where you do split, § 1.7 governs: the split is the change you were asked for, or it is not this edit's business

## Verb → fallback

`git log --follow -- <file>` says what the file has actually changed for. **It does not fire on a file with no history** — one created this session has none to read, and its seam is the design's question (`workflow.md` § 4), not this table's
