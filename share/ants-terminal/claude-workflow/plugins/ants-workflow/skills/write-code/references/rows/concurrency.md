# write-code Phase 1 row: concurrency

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

added a thread, queue, pool or other worker, in any language

## Check

every blocking `put`, `get`, `join`, `wait` or lock has a way out when the other side stops or raises. Try two cases. The consumer stops early, so the producer blocks on a full queue. The worker dies, so the caller waits forever. A timeout, a sentinel or a stop flag is the way out. **Each case is a red run**: make the other side stop or raise, and watch the test end rather than hang. Run it under a timeout, so a hang fails instead of stalling the gate. **Deleting a `join()` is not a red run**: it gives a race, not a failure. Nothing checks that both cases ran; say which ran.

In C++, the sanitizer line in `SKILL.md` Phase 2 also fires.

## Verb → fallback

`read_region` the worker and every caller that waits on it
