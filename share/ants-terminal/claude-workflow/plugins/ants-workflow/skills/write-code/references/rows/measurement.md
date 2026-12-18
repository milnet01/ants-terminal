# write-code Phase 1 row: measurement

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

produced a **measurement** — a frame time, a throughput, a latency, a memory figure, a size or a count

## Check

**that the machine was quiet when you measured.** A figure from a contended machine is not a slow number, it is no number at all. And it looks entirely plausible, so nothing downstream will question it

## Verb → fallback

**Before a timed run, take the machine: `quiet-machine hold --minutes <N> <what>`, then `quiet-machine settle`; `quiet-machine release` after** (`CLAUDE.md` rule 17c). A timed GPU run also takes the shared GPU lock (`know_how` topic `shared-gpu-timed-run-lock`). Before the run, `pgrep -a` the binary under test for a leftover instance. Then `nvidia-smi` / `radeontop` / `top` for any other consumer. Judge **each run on its own**, by something the run itself reports — did it reach the frame cap, did the queue drain, did the pool starve. **Whether the machine was quiet enough is judgement with no determinate output — say what you checked and what you concluded.**  **Name the unit and the encoding** (bytes or characters, UTF-8 or not), and
cross-check one value by a second route. **Comparing two builds, alternate
them** — old, new, old, new — so drift on the machine hits both equally.
**Do not decide by whether two runs agree.** Reported 2026-08-13: at ±12 ms of ordinary spread, "discard the pair if they disagree" discards every pair

## Red flag

| Thought | Reality |
|---|---|
| "I ran the benchmark and got a number" | On what machine? A leftover instance of the thing under test is the common case and does not announce itself. |
