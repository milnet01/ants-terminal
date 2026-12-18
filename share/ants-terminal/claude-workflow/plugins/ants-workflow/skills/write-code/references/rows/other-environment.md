# write-code Phase 1 row: other-environment

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

targeted an environment that is not this machine — a container, a bind mount, another distro, a CI runner

## Check

**its** constraints, not yours: mount permissions and UID mapping, whether a tool writes into a directory it does not own, whether a named package exists at the target's version — and whether your **own source** hardcodes a layout only your box has

## Verb → fallback

**packaging questions → query the target's package metadata**: Fedora `mdapi`, OBS `_repository`. Seconds, no build, and it answers naming, contents and paths. **Behaviour questions → run it there**: `podman run --rm <base-image> …`. No local stand-in for a Windows or macOS runner — see Phase 2 step 5's `references/gate.md`. **Resolution is not portability.** Names resolving proves nothing about your own source's layout assumptions. That failure lands late, looking unrelated, because everything before it went green (measured 2026-07-30). `references/triggers.md` § The target is not your machine holds the four metadata-endpoint traps. Each answers a miss in a way that reads as an answer. Pointing a build, install or test tool at a directory you do not own, or at a read-only mount: `references/triggers.md` § Build tools write into the source tree. **Scope: an edit that TARGETS the other environment** — a Containerfile, a packaging recipe, a CI workflow, or a path or layout assumption written for it. **Forbidden from firing merely because this repository's code is later executed on a CI runner**, which is true of almost all of it
