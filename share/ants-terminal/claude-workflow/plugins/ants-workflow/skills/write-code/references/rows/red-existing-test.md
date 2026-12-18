# write-code Phase 1 row: red-existing-test

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**a fix turned an EXISTING test red, and the test asserts the behaviour the fix deliberately changed**

## Check

**which of the two you are looking at — and this is the dangerous call.** A red test after a fix means one of: the fix is wrong, or the test encoded the defect. The failure message looks identical either way, and only one of them permits touching the test. Getting it backwards is how an assertion gets edited until it passes — the failure `write-test` names, reached from the other direction

## Verb → fallback

**Name the contract the test was asserting, and say whether this fix changed that contract on purpose.** Where it did, **re-fixture the test to the new contract** — change what it expects, never how hard it looks. Where it did not, the fix is wrong and the test is doing its job; no amount of re-fixturing is the answer. **Then ask what the re-fixtured tests still cannot see.** A test rewritten to the new expectation proves the new behaviour and proves nothing about the dimension the old one was blind to — that gap is a new test, which `write-test` owns and this row does not write. **That question is declared housekeeping** — the blind spot pre-dates this edit, so asking it changes no line of this one, and what it buys is a handoff. **Scope: a test that was GREEN before this edit and is red after, whose assertion states the old behaviour.** **Forbidden from firing on a test this edit wrote**, and on an ordinary regression. Whether a red test encodes the defect or catches one is judgement and no tool decides it, so say which you concluded and why.  It is a common shape for a security fix, where the old contract was the vulnerability.
