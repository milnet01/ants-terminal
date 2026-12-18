# write-code Phase 1 row: stub

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

wrote a **stub, fake or fixture standing in for the thing under test** — a fetcher, a clock, a queue, a network double

## Check

that the seam can **distinguish a pass from the breach it exists to catch**. A stub that cannot express the failure makes the test green by construction. Green is what you were expecting to see, so nothing about the result looks wrong

## Verb → fallback

State the breach in one sentence. Then make the stub *produce* it, and confirm the test reddens **for that reason**. Two shapes to check by name. The stub does its work **too early** — before the state the test is about — so every variant converges on the same answer and the assertion cannot separate them. And the stub is **called once** where the real thing retries or polls, so a per-call assertion can never fire. Neither is reachable from the matcher row's "watch it fail once": a `--break` switch flips the **production** path, and these defects live in the double. **So both are found by reading the double, a read with no determinate output — say which of the two shapes you checked for and what you found**
