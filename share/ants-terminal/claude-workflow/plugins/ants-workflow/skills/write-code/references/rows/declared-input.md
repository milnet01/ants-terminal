# write-code Phase 1 row: declared-input

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**taught code to accept an input something ELSE declares** — a verb argument, a CLI flag, a config key, a schema field

## Check

that the declaration lists it too. **Honouring an input the declaration omits is worse than not honouring it**: the caller passes it, a strict framework discards it as unrecognised, and both ends report success

## Verb → fallback

open the declaration — schema, arg parser, validator — and read the accepted set. Then exercise it once and confirm the input is not reported back as ignored. **Scope: a declaration held separately from the implementation.** It does not fire on an ordinary function parameter, where the signature is the declaration.
