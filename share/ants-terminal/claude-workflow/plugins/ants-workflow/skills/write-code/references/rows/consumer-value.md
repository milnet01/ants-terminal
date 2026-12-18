# write-code Phase 1 row: consumer-value

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

**produced** a value something else will consume — an id or slug, a line number or range, a path, a capped list. **Scope: a value crossing a boundary into something with its own schema, validator, parser, process or document.** Not every expression that returns something — a value consumed only inside the code this edit wrote has no second contract to satisfy

## Check

it satisfies **the consumer's** contract, not merely your own format: the spelling that side accepts, the bounds it allows, whether the thing named exists. And a result that can be partial says so

## Verb → fallback

read the consumer's schema or validator. Then round-trip one value through it. **A cap with no flag reads as completeness.** Nothing downstream can tell "all of them" from "the first N". So a limit ships with a `truncated`-style flag, or it ships a lie. **Forbidden from firing where the consumer set the bound itself** — a caller that asked for N knows it may get N, and the flag tells it nothing.
