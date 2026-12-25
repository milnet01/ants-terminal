# Feature: read_region symbol-mode returns aggregate full body (ANTS-2222)

## Problem

`read_region` symbol-mode resolves a symbol's `[start, end]` range from the
flat `file_outline`, ending at the line before the *next outline entry*. For an
aggregate (`struct` / `class` / `union`) the next entry is its **first member**,
so symbol-mode returned only the declaration line — to read the whole struct you
had to fall back to line mode and hand-compute the range (DOOM_Ants feedback S4).

## Contract

- **INV-1 full body** — `read_region` symbol-mode on a named aggregate
  (`struct Foo { … };`) returns the whole body: `end_line` is the line of the
  matching closing brace, and the returned lines include every field and the
  `};`.
- **INV-2 nested braces balanced** — a method/initializer body inside the
  aggregate (its own `{ … }`) does not prematurely end the range; the close is
  the aggregate's own matching brace, not the first inner `}`.
- **INV-3 functions unaffected** — a plain function symbol still resolves to its
  own body and does not absorb a following declaration (back-compat: aggregate
  kinds are brace-*extended*; `namespace` — also tagged kind `class` by
  `file_outline` — is excluded so its body isn't pulled in wholesale).
- **INV-4 function over-read capped (ANTS-2224)** — a function body is capped at
  its own balanced closing `}`, even when `file_outline` misses the *next*
  symbol (e.g. a one-line `extern "C" void thunk() { … }` — the ANTS-2159 gap)
  and the outline-derived end would otherwise extend past the real close into
  the following definition. The brace cap only ever *tightens*: a normal body's
  brace-end equals the outline end; a body-less declaration brace-matches past
  the next symbol so the outline end is kept; the last symbol's to-EOF end
  collapses to its closing brace.
- **INV-5 parameter braces are not the body (ANTS-5612)** — a brace opened
  inside the parameter list directly after `(`, `,`, `=` or `:` (a
  destructured or braced default such as `{ days = 28 } = {}`) is skipped
  with its match. The body is the first brace after that. A brace inside the
  parentheses after anything else, such as a callback's `=> {`, still opens
  the body. Tests: `ParameterBracesAreNotTheBody`,
  `BraceScanSkipsParameterBraces`.
- **INV-6 a `'` opens a character literal only where one can start
  (ANTS-6628)** — not inside a number token (`1'000`), and not before a name
  that does not close straight after it (a Rust lifetime, `&'a str`). Test:
  `BraceScanReadsDigitSeparatorsAndLifetimes`.
- **INV-7 the outline end is the next symbol by line (ANTS-6628)** — not the
  next in the outline's list, which lists a typedef-struct at its close.
  Test: `OutlineEndIsTheNextSymbolByLine`.
- **INV-8 a shell body ends by shell rules (ANTS-8097)** — `/*` in a glob and a
  brace after `#` do not move the end of a shell function. Test:
  `ShellFunctionEndsByShellRules`.

## Out of scope

- Anonymous `typedef struct { … } Name;` aggregates (a `file_outline` tagging
  question, not this slice).
- The MCP wiring/schema (unchanged — S4 is a default-behavior fix, no new arg).
