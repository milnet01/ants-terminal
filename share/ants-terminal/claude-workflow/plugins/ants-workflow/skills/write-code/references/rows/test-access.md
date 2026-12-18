# write-code Phase 1 row: test-access

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**widened access, or added an accessor, to make something observable to a test**

## Check

**which of the two you did.** An accessor **naming the contract the test asserts** is the cheap one. Making an implementation detail public is a contract every future caller may bind to, and nothing in the diff says so — the blast radius is forward in time, which is why no search finds it. `testing.md` § 3 owns the principle: test the contract, not the implementation

## Verb → fallback

**Prefer the accessor that names the contract.** That choice is judgement and no tool decides it, so say which you took and why. Then the mechanical half: `workspace_search` the newly-visible symbol and confirm the **only** new caller is the test. **Mechanical only where the symbol's name is distinctive** — a common one makes the search unrunnable exactly as a rename does, **the check does not fire there, and the run says so**. A second caller means the widening was not for the test at all, and belongs to its own change. **Scope: a visibility change made *for* a test.** An accessor a real caller needs is ordinary API work and fires nothing here; neither does a language with no access control, nor a test already reaching the behaviour through the public contract.
