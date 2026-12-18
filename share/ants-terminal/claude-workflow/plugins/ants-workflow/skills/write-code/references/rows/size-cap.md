# write-code Phase 1 row: size-cap

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

edited **text that lives inside a size cap** — a byte-capped field, a wire or prompt budget, a fixed-width column, **a tool or API description with a wire budget**

## Check

that the unit you counted in is **the cap's own unit**. Characters are not bytes. A "same length" edit that swaps ASCII for a multi-byte glyph grows the payload silently, and the breach surfaces at some later boundary rather than at the edit

## Verb → fallback

read the cap's declaration and its assertion — `QByteArray`, `len(s.encode())`, a `size_t` limit — then measure the new text in **that** unit. `python3 -c 'print(len(open("f").read().encode()))'` settles it in one call.  **The cap is a magnitude, so its own row applies too** — this row is about the unit, not the number. **Scope: only where this edit CHANGED the cap.** An untouched cap is not this edit's change and § Scope excludes it; the unit check fires either way. **And the unit is not the whole check**: where the cap, or any other constraint on this text, is asserted by a test you are not editing, the *value a test elsewhere pins* row is what finds it
