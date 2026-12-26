# Feature test — `find_definition` / `find_caller` MCP symbol queries (ANTS-1303)

Contract for the `SymbolQuery` Core lib + its MCP/IPC wiring. Full
design: `docs/specs/ANTS-1303-find-definition-find-caller-mcp.md`.

## What this test locks

**Live `SymbolQuery` behaviour** (against a synthetic `QTemporaryDir`
source tree spanning C++, Python, Lua, Shell):

1. `findDefinition` returns the definition site, ordered definition
   before declaration, with `kind` per ANTS-1303 INV-8 — a line ending
   in `;` that opens no body is a `declaration`. A brace opens a body
   only after a parameter list, a capture list or a class-key, so
   `QTimer *m_t{nullptr};` is a declaration (ANTS-4821). A parameter
   list left open on the matched line is read where it closes, and the
   row still names the matched line (ANTS-7248).
1a. (ANTS-3680) `findDefinitions` answers N needles in one walk and
    returns exactly what N `findDefinition` calls return, including
    `fileStemHint`, per-needle caps and `bad_args` on an invalid needle.
    Needles that differ only in case each get their `fileStemHint`
    (ANTS-6628).
2. `findCaller` returns call sites, excludes the definition line
   (INV-9), and attaches the best-guess `definition`.
2b. (ANTS-7157) A name written only in a comment is no call, in any
    family's comment syntax, a block comment over several lines
    included. A name in a string literal still counts.
3. Per-language anchors fire for C++ / Python / Lua / Shell.
3b. (ANTS-5670) Rust `const NAME: T`, `static [mut] NAME: T` and a
    path-scoped visibility (`pub(crate) fn`, `pub(super) const fn`) are
    definitions. A use of the name is not.
3c. (ANTS-5387) A Python assignment (`NAME = …`, `NAME: T = …`, `NAME: T`)
    defines NAME. At module level or in a class body it is a
    `definition`; inside a `def` body or inside open brackets it is
    `local`. A `def` or `class` line keeps its kind. `NAME == x` is not an
    assignment.
4. The tree walk skips `build*` / dot-dirs / `node_modules`.
5. An explicit `lang` filter restricts the scan to one family.
5a. (ANTS-5544) `CMakeLists.txt` and `*.cmake` are the `cmake` family.
    `option(NAME`, `set(NAME`, `function(NAME` and `macro(NAME`, in any
    letter case, define NAME. A name used only in a `#` comment is no
    use; one used in code is `firstUse`.
5b. (ANTS-6803) `*.asm`, `*.nasm` and `*.inc` are the `asm` family;
    `*.yml` and `*.yaml` the `yaml` family. `%macro NAME`, `NAME equ`
    and a column-0 `NAME:` label define NAME. So do `%define NAME`,
    `%assign NAME`, `struc NAME` and a column-0 `NAME db`, `NAME resb`
    or other data directive (ANTS-6779), and a column-0 YAML `NAME:` key. A name in a `;` or `#` comment is no use. In `asm`,
    `NAME.local` is not a use of NAME; in `yaml`, `NAME-x` is not.
6. Emitted `file` paths are project-relative (root prefix stripped).
7. `maxResults` caps the array; `*_count` carries the pre-cap total
   and `truncated` flips.
8. `isValidSymbol` accepts identifiers and rejects empties, leading
   digits, regex metachars, and >128-char input.
8a. (ANTS-1700) A namespace-qualified *call* site (`ns::sym(`) is not
    mis-classified as a definition: the C++ def anchor requires a
    return-type token before the (optionally qualified) name. The real
    qualified definition `QByteArray ns::slurpBody(...)` is still found
    (`definitionsTotal == 1`), and no call line appears in
    `definitions`.
8b. (ANTS-2146) A bare call in statement position (`return slurpBody(p);`)
    is not mis-tagged as a `declaration`: the C++ def anchor rejects an
    expression-introducing reserved keyword (`return`/`co_return`/
    `co_await`/`co_yield`/`throw`/`else`) as the leading return-type token.
    `definitionsTotal` stays 1 and no emitted signature begins with
    `return `.
8c. (ANTS-4924) An operator-led expression line is neither a definition
    nor a declaration: a wrapped ternary arm (`: sym(1);`) and a stream
    insertion (`out << sym(2);`, `<< sym(3);`) are not reported, because
    every return-type token in the C++ def anchor must hold a word
    character. The real definition and prototype are still found. The
    data-member anchor applies the same rule, so `out << rootField;` is
    not a declaration of `rootField`; a real member and a real local are.
8d. (ANTS-4828) A C signature split across lines resolves: `type` /
    `name(params)` (the ANTS-4603 wrapped pair, with the class qualifier
    now optional) and `type` / `name` / `( params )`, where the name line
    is followed by a line opening `(` and joined up to the line holding
    `)`. The joined text decides the kind, so a prototype ending `);` is a
    declaration. A name alone with no parameter list after it is not a
    row. `findDefinitions` returns the same rows.

**Wiring contract** (source-grep over the four wiring files):

9.  `remotecontrol.h` declares `cmdFindDefinition` / `cmdFindCaller`;
    `remotecontrol.cpp` defines them and dispatches the
    `find-definition` / `find-caller` IPC verbs.
10. `mainwindow.cpp` registers both tools via `registerToolProvider`
    with the `Required` contract. `McpSymbolQuery.CallerCountsAreReported`
    checks `callers_count` and the per-file `count` on a real reply.
11. `claudeintegration.cpp` carries both tool descriptors, the
    token-cost entries, the `"symbol"` `kindForName` bucket, and the
    `Required` `callerCwdContractFor` branches.

**`find_caller` files_only manifest** (ANTS-3555, source-grep — cmdFindCaller
is scraped as INV-9/10/11 are):

12. `cmdFindCaller` parses a `files_only` arg and, when set, early-returns a
    manifest — `{files:[{file, count, lines[]}], files_count, callers_count,
    files_only:true, definition?, …}` — that drops the quoted per-call
    `context` windows. The branch precedes the full `callers[]` loop (so the
    context lines are never built), and `count` equals the per-file `lines[]`
    length (the returned, possibly `max_results`-capped, call sites), while
    top-level `callers_count` still carries the true pre-cap total.
13. The `find_caller` `tools/list` descriptor enumerates `files_only`.

**`find_definition` lane** (ANTS-5712, live —
`Ants5712FindDefinitionHonoursLane`):

14. `findDefinition` with a `lane` walks only that project-relative folder,
    so `definitions_count` counts the lane's definitions. A lane that is not
    a folder under the root is ignored: the whole project is scanned. A
    capped walk's `walk_stopped_in` and `walk_unreached` name folders inside
    the lane, as root-relative paths.

**`include_body` redaction** (ANTS-7016, live —
`Ants7016IncludeBodyBlanksSecrets`):

15. With `claude.mcp_redact_secrets` on (the default), the `body` that
    `find_definition` and `find_caller` attach has its secrets blanked to
    `[REDACTED:<kind>]`, as read_region's lines are.

**Language names** (ANTS-7156, live —
`Ants7156DescriptionsNameEveryLanguage`):

16. Each verb's `tools/list` description and its `tool_info` text name
    every language family in its `lang` enum, `auto` and `generic`
    aside.

**Language families named once** (ANTS-7443, live and source-grep —
`Ants7443LanguageFamiliesAreListedOnce`):

17. Every name in `find_definition`'s `lang` enum but `auto` parses to a
    family, and together they cover every `SymbolQuery::Lang` after
    `Auto`. `prepare()` and `parseLang()` loop over the enum and
    `langStr()`, so a new family needs no line in either.

**Attached bodies** (ANTS-5234, ANTS-7127 — `Ants5234IncludeBodyIsCapped` and
the `Ants7016` cases):

18. `include_body` cuts each body at 8192 bytes, or at `max_body_bytes`, and
    marks a cut one `body_truncated`. `max_body_bytes:0` leaves
    `read_region`'s own cap. A body with a blanked secret carries `redacted`,
    the count `read_region` reports.

**A capped find_caller names what it did not reach** (ANTS-7003 —
`Ants7003CappedFindCallerNamesWhatItDidNotReach`):

19. When the walk hits its file cap, `find_caller` carries `walk_stopped_in`,
    `walk_unreached` and `walk_unreached_count` as `find_definition` does,
    under `files_only` too.

Exit 0 = every invariant holds.
