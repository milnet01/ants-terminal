# Feature: file_outline C++ scanner scope-awareness (ANTS-2159)

Test contract for the two coupled defects DOOM reported in the
single-line `rxCppFunc` scanner and reproduced on Ants' own source:

- **(a) FALSE POSITIVE** — `Type name(expr);` most-vexing-parse locals and
  statement lines after a `case` label (`case X: return f();`) — both
  *inside a function body* — were tagged `kind:func`. Root cause: the
  scanner had no scope awareness (it processes each trimmed line in
  isolation; a local declaration is syntactically identical to a
  file-scope function declaration — only the brace scope tells them apart).
- **(b) FALSE NEGATIVE** — id-Software / GNU style `void\nName(args)\n{`
  with the return type on the previous line (and/or the body brace on the
  next line) never matched the same-line-only regex.

The fix: track brace scope (a string/char/comment-aware brace counter +
`funcOpenAtDepth`) so function/member symbols are emitted only at file or
type-body scope, never inside a code body; and recognise a `Name(args)`
definition whose return type and/or `{` sit on adjacent lines.

## Invariants

- **INV-1** — a local `Type name(arg);` inside a function body is not a
  func symbol; the enclosing function is.
- **INV-2** — `case X: return helper(...)` inside a body is not a func.
- **INV-3** — `void\nName(args)\n{` (return type on the previous line) is
  detected.
- **INV-4** — brace-on-next-line def (`int beta(int)\n{`) is detected, and
  a local inside it is not.
- **INV-5** — positive controls still work: same-line free function,
  qualified member definition (`Foo::bar`), class-member declaration.
- **INV-6** — a file-scope prototype (`int proto(int a);`) is detected and
  does NOT open a body (the next file-scope line is still scanned).
- **INV-8** (ANTS-3351) — an `extern "C"` (or `extern "C++"`) linkage
  specifier on a function definition does not hide it: the function is
  detected AND its body's most-vexing-parse locals are suppressed. The
  `"C"` string literal previously broke the return-type match, so every
  `extern "C"` definition went undetected and its interior locals leaked
  as file-scope funcs (DOOM's `r_vulkan.cpp` — `RB_VulkanProbe` +
  `RB_Vulkan_*` entry points, with `devs`/`exts` leaking).
- **INV-9** (ANTS-3412 defect a) — a method whose parameter type carries
  an inner paren pair (`std::function<void()>`, `std::function<void(
  uint32_t,uint32_t)>`) is detected. The `\([^)]*\)` arg matcher closed on
  the first `)`, truncating the arg list inside the template argument and
  breaking the tail; the fix balances one level of nested parens. Vestige's
  `job_system.h` — `submit` / `runOnMainThread` went missing.
- **INV-10** (ANTS-3412 defect b) — a one-line inline accessor with a
  trailing cv/ref/noexcept qualifier between `)` and `{`
  (`int workerCount() const { … }`, `bool f() const noexcept { … }`) is
  detected. The `\)\s*[{;]` tail forbade any qualifier; an optional
  qualifier run is now allowed before the terminator. Vestige's
  `workerCount` / `isSynchronous`.
- **INV-12** (ANTS-3735) — a declaration whose `;` is followed by a
  trailing comment does NOT open a body. The discriminator
  `matchLine` tested `line.trimmed().endsWith(';')` on the raw
  line, so `extern "C" int f(char* c);   // note` read as a definition
  awaiting its `{`. The scanner then adopted the next brace — an
  anonymous `namespace {` — as that function's body; because the latch
  clears only after the depth first exceeds and then returns to the
  recorded depth, a namespace brace never releases it. Every func symbol
  is suppressed until the namespace closes: 5,742 lines and ~30 functions
  in DOOM's `r_vulkan.cpp`, which then made `workspace_search`
  `enclosing_symbol` attribute every match in that span to the struct
  `VulkanState`.
- **INV-13** (ANTS-3735) — the terminator test stays literal-aware: a
  `;` inside a string/char literal is not a terminator, so a definition
  whose default argument contains `";"` still opens its body and still
  suppresses its locals.

## Pre-fix check

Against pre-fix code INV-1/2/3/4 FAIL (locals/case-labels tagged func;
old-style/brace-next-line defs missed) and INV-8 FAILS (`extern "C"`
defs undetected; their locals leak). INV-9/10 FAIL against pre-ANTS-3412
code (nested-paren params + inline const accessors dropped — confirmed
red 2026-07-02). INV-12 FAILS against pre-ANTS-3735 code (CreateInstance /
DeviceHasRT / RB_Init all missing — confirmed red 2026-07-30). INV-13
passes before and after (it guards the fix against over-reach). INV-5/6
pass before and after (regression guard).
Verified before the fix.

Label: `features;fast`.

## ANTS-5021 — out-of-line constructors and destructors

A column-0 `Class::Class(` or `Class::~Class(`, optionally namespace-qualified,
is outlined as a `func` named by its qualified name (`Foo::Foo`, `Foo::~Foo`),
including when the initializer list or the `{` sits on a later line. A
constructor-shaped call inside a function body is not outlined. read_region's
qualified-suffix fallback then resolves a bare `~Foo`. *Test:*
`FileOutlineCppScanner.Ants5021OutOfLineCtorDtorOutlined`.

## ANTS-5019 — gtest blocks and the locals inside them

A column-0 `TEST`, `TEST_F`, `TEST_P`, `TYPED_TEST` or `TYPED_TEST_P` with two
identifier arguments is outlined as a `func` named `Suite.Case`, and opens a
body whether its `{` is on the same line or the next. A local declared inside
that body (`FakeHttpServer server(...)`, `const QByteArray chunk(n, 'x')`) is
not outlined. *Test:*
`FileOutlineCppScanner.Ants5019GtestBlocksOutlinedAndTheirLocalsNot`.

## ANTS-5349 — Catch2 test blocks and their sections

A column-0 `TEST_CASE`, `TEST_CASE_METHOD` (fixture first) or `SCENARIO` is
outlined as a `func` named by its quoted test name, escapes kept as written,
and opens a body as a gtest block does, so its locals are not outlined. A
`SECTION("name")` inside such a body is outlined as kind `section`, named by
its quoted name. *Test:*
`FileOutlineCppScanner.Ants5349Catch2BlocksAndSectionsOutlined`.

## ANTS-6628 — long lines and old-style definitions with comments

A line over the 1 KiB regex cap is not matched, but its braces still count,
so a `}` on it closes the body it ends and the functions after it are
outlined. *Test:* `FileOutlineCppScanner.Ants6628LongLineStillClosesItsBraces`.

INV-3 holds with a trailing `//` comment on the return-type line or on the
name line. *Test:*
`FileOutlineCppScanner.Ants6628OldStyleDefinitionWithTrailingComments`.

## ANTS-5995 — raw strings that span lines

A C++ raw string (`R"delim(`, with or without an `L`, `u8`, `u` or `U` prefix)
may close on a later line. Its braces move no depth, and a line that starts
inside it declares no symbol. *Test:*
`FileOutlineCppScanner.Ants5995MultiLineRawStringBracesAreLiteral`.
