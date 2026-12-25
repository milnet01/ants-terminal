# ANTS-4913: do two workers finish more than one?

Measured 2026-12-25, for ADR-0005 D8. **On this machine, no.** Two helpers at
once took as long per item as one helper working through a queue.

## What ran

Four roadmap items, each built by the same kind of helper (Sonnet 5.6, medium
effort) from a brief of the same shape, in its own git worktree. Each ended at
a commit with a test seen failing first. Builds took turns on the build lock.

| | One helper, two items in a row | Two helpers, one item each, together |
|---|---|---|
| Items | ANTS-5561, ANTS-6701 | ANTS-7802, ANTS-4746 |
| First start to last commit | 2,091 s | 2,242 s |
| Time in build and test jobs, their queue included | 74% | 88% |
| Tokens per item | about 148,000 | about 125,000 |
| Faults found on reading the diffs | 2, both small | 0 |
| Merge conflicts | 0 | 0 |

## Why

Most of each run is one build or test job, and those run one at a time here.
A second helper mostly waits for the first one's build. Its thinking overlaps,
but thinking was the small part.

## What this does not show

- One run of each kind. The items differ in size: ANTS-4746 added a whole new
  tool.
- Another project was using the machine in turns all the while, so both
  arrangements waited for it as well as for each other.
- Items that need no build, such as documents, were not tried. They would not
  wait for each other.

## What follows

ANTS-4913 set the test beforehand: if two workers are barely faster than one,
phases 3 to 5 should not be built. Phases 0 to 2 stay; the build lock and the
separate worktrees are why these four items merged cleanly.
