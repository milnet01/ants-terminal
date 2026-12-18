# write-code: sanitizer builds for C++

Read from `SKILL.md` Phase 2 step 5 when its sanitizer line fires.

**C++ touching memory or threading — build the gate with sanitizers.
Forbidden from firing where the allocation, pointer handling or concurrency is
incidental to the edit.** It fires where the edit changes what is allocated,
who owns it, how long it lives, or what runs concurrently. In C++ a changed
log string allocates, so the category noun needs that floor or it selects a
~2x rebuild on every edit.
`-fsanitize=address,undefined -g -O1` turns "it compiled" into "it did not
corrupt memory", at ~2× runtime. For a suspected data race use
`-fsanitize=thread` instead; the two cannot live in one binary. **Which one you
build rests on a suspicion nothing records** — a run that never asked and one
that asked and said no leave the same artefact, and the choice decides which
defect class the gate can see at all. Say which build you took and why. It reports
only what the run executed, so it is worth exactly as much as the test that
exercises the new path. **Whether that test reached the new path is not
checkable** from the run's output. Recorded rather than dropped.

**A custom allocator makes ASAN blind to the exact class you are chasing.**
An arena, pool, zone or slab allocator hands out slices of a block it
obtained once. So an overrun from one object into its neighbour never
crosses a boundary ASAN knows about. And a use-after-free of a zone-owned
pointer lands in memory the process still legitimately holds. **The run
comes back clean and proves nothing about the bug.** Grep for a project
allocator before believing the result; then use its own debug mode (most
ship poisoning or red-zones behind a flag), `ASAN_OPTIONS=
detect_stack_use_after_return=1` for the stack half, or a build routing the
arena to plain `malloc`. **The debug mode and the `malloc` build fire only
where the project already provides them** — building one is the tooling
project § Scope excludes, so say that half did not run. **The `ASAN_OPTIONS`
variable is outside that limit**: it rides on the sanitizer build this row
already prescribes and needs nothing from the project.
