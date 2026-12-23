# ANTS-3661 — `doc_symbols`: resolve the identifiers a doc asserts something about

**Status:** shipped in 0.7.102 (2026-08-05).
Cold-eyes loop 4 folded. Loop 4's deferred CRITICAL — an elided needle reported
as `unresolved` — is fixed here as § 2.2's `not_checked` third state plus INV-7.
The remaining MEDIUM/LOW tail is ANTS-3677.
**Amended 2026-07-28 by ANTS-3692** (post-implementation, driven by measurement
rather than review): § 2.1's ambiguous-span reporting rule, § 2.2's needle-
scoped `truncated` and resolution ordering, INV-3's narrowing, and INV-9/INV-10.
§ 2.1 and § 4's figures are re-measured against the amended engine. An
independent cold read of this amendment has **not** been run.
**Amended 2026-11-01 by ANTS-5470**: § 2.1's ambiguous class and keyword
exclusion, and INV-11. No reviewer was dispatched.
**Amended 2026-11-09 by ANTS-5357**: § 2.2's fourth state, `referenced`, and
INV-12. No reviewer was dispatched.
**Amended 2026-11-09 by ANTS-5669**: § 2.1's `std::` exclusion, § 2.2's
dependency pass, and INV-13. No reviewer was dispatched.
**Amended 2026-12-23 by ANTS-4917**: § 4's chunk size, the literal lookup's
run-wide batching (INV-14) and `doc_lint`'s own budget. No reviewer was
dispatched.
**Kind:** implement.
**Source:** ROADMAP.md ANTS-3661 (user-request-2026-07-27).
**Blocked by:** ANTS-3664 — the finding shape this emits.
**Composes with:** ANTS-3601 (`doc_integrity`, whose verb-layer walk this
copies), ANTS-3659 (the `doc-examples` region this honours) and ANTS-1303
(`find_definition`, whose resolver this calls rather than reimplements).
**Blocker for:** ANTS-3663 (`doc_lint`), which composes it, and ANTS-3662
(`spec_lint`), which reuses § 2.4's registration set.

**Layman:** Check that every function or class name a document mentions actually
exists in the code. It only ever *reports* — deciding whether a missing name is
a mistake or something the document is about to create is a person's call.

---

## 1. Problem

`/cold-eyes` § 1e calls this "the highest-yield check in the pre-pass" and names
its two worst corpus findings: a function documented as returning one thing when
it returned another, under a heading reading *"Verified API basis"*; and a test
seam a later reviewer's notes call *"fictional"*. Both were written from recall.
Both would have died at a symbol lookup. Both instead cost a cold-reader pass to
find and a redesign to fix.

This session produced a third, unprompted: `docs/standards/specs.md:236` states
`spec_query` surfaces a `*Test:*` clause as `test_surface`, and its bullet-form
branch did not (ANTS-3665, fixed 2026-07-28). Nobody noticed until a grounding pass read the
parser. That is the same class — a doc asserting a behaviour of a named symbol
that the symbol does not have.

**The lookup is cheap and nothing does it today.** `find_definition` resolves
C++, Python, Lua, shell, GLSL and a generic family (`SymbolQuery::langForExt`,
`src/symbolquery.cpp::langForExt()`) but has no markdown path at all: it answers "where is
`Foo` defined", never "which names does this document claim exist". Harvesting
the question from prose is the new part; answering it is a call to
`SymbolQuery::findDefinition` (`src/symbolquery.h`).

## 2. Surface

### 2.1 What counts as a candidate

Harvest inline code spans via `MarkdownScan::codeSpans` (fence-aware, so a
```` ```cpp ```` sample is skipped), then keep a span only if its content
matches

```
candidate := ident ( "::" ident )* "()"?
ident     := [A-Za-z_][A-Za-z0-9_]*
```

after CommonMark's one-space strip, and the whole span is consumed by the match.
**Six** exclusions, each removing a population that would otherwise dominate the
output:

- **Anything containing `/` or `.`** — that is a path, and `doc_citations`
  (ANTS-3636) and `doc_integrity` (ANTS-3601) already own paths. One path
  must not be reported by two verbs with two vocabularies.
- **Spans inside a `doc-examples` region** (ANTS-3659) — a doc teaching symbol
  resolution names fictional symbols on purpose, exactly as it writes fictional
  paths. This verb honours the region; that ANTS-3659 § 2.1 left the policy per
  verb is what makes the answer a decision rather than an inheritance.
- **A single lowercase word shorter than `minIdentChars = 5`** — prose backticks
  `ok`, `path`, `kind` constantly, and a short lowercase run is far more often
  emphasis than an identifier. A `::`-bearing or `()`-bearing span, or one
  holding a capital, is exempt from the floor. (A bare lowercase
  word that *clears* the floor is harvested and resolved, but reported only if
  it resolves — that is a reporting rule, not this exclusion. See ANTS-3692
  below.) The floor is a
  real trade: it also drops `emit`, `exec`, `main` and `open`. Accepted, because
  a doc asserting something about one of those almost always writes it with `()`
  or a scope, and the alternative is a list dominated by prose emphasis.
- **The language keyword list** — `if`, `return`, `class`, `struct`, `null`,
  `true`, `false` and the rest. A doc backticks these while explaining code;
  none is a symbol anyone declared. The list also holds naming-convention
  names (`PascalCase`, `camelCase`, `SCREAMING_SNAKE`), which describe how code
  is written (ANTS-5470).
- **A `std::` span** (`std::unique_ptr`). No project defines the standard
  library, so it could only come back unresolved (ANTS-5669).
- **MCP verb names** — `spec_query`, `audit_run`, `roadmap_log` and the rest of
  the ~74-verb catalogue. **This is the largest population in this corpus and
  the one the first draft missed.** Applying § 2.1 by hand to
  `docs/standards/specs.md` § 3 harvests `spec_query`, `audit_run`, `LlmClient`,
  `implement`, `refactor` and `reaper` — and only `LlmClient` is a C++ symbol.
  Verb names are registered by *string* and declared nowhere, so every one of
  them resolves nowhere and would be reported forever; the `Kind:` taxonomy
  values (`implement`, `refactor`) are the same shape. Excluded against the live
  registry, not a static list, so a new verb never becomes a new false positive
  — see § 2.4 for how a Core-only engine gets at it.
- **Schema argument names and refusal codes** — `caller_cwd`, `max_findings`,
  `etag_match`, `bad_path`, `caller_cwd_required`, `mcp_disabled`. Backticked on
  nearly every page of this corpus, declared as JSON keys and string literals
  rather than as symbols, and so unresolvable forever — the same failure mode as
  verb names and, like them, missed by the first draft. Sourced the same way:
  each registered verb's schema property names, plus the taxonomy in
  `docs/standards/mcp-error-codes.md`. Grouped with verb names as one injected
  set (§ 2.4), since both come from the registry and neither is knowable to
  `ants_core_lib`.
- **Names the project lists on purpose** (ANTS-7183) — an X11 atom, a toolkit
  class, an API the code reaches by string: named in its documents, defined
  nowhere in the project. The project lists them in
  `.ants_doc_drift_allow.txt`, parsed and matched as ANTS-3600 § 2.6 says,
  and the verb layer adds them to the same injected set.

Each name in the injected set also hides its call form, so `WM_CLASS_ATOM_X`
excludes `WM_CLASS_ATOM_X()` (ANTS-7804). A scoped span such as
`Foo::spec_query()` stays a candidate: it names a C++ member, not the verb.

**The exclusions are calibrated, not asserted.** The gate is numeric, because
"looks dominated" is not a test: **a population accounting for ≥ 25% of
unresolved occurrences means something is missing.** The harness is
`DocSymbols.DISABLED_CorpusCalibration`
(`tests/features/doc_symbols/test_doc_symbols.cpp`), which sweeps
`docs/specs/` + `docs/standards/` and classifies the unresolved set.

**Re-measured 2026-08-15 (ANTS-3721), and the figures below are NEEDLE-scoped
where the 2026-07-28 set was not.** That is the whole of ANTS-3721: the harness
reports occurrence counts and distinct-SPAN counts, and this section quoted
them as needle counts. `ScanResult::resolved`/`unresolved` are per-occurrence —
`docsymbols.h` says so in terms — so the old *"949 needles actually resolved"*
was 949 emitted occurrences, and the run-wide budget means the sweep can never
walk more than `maxSymbolsPerRun` needles however many documents it reads.

**267 docs, 16,681 candidate occurrences emitted (680 resolved / 385
unresolved / 15,616 `not_checked`), and 500 needle walks spent** — Σ
`needlesLookedUp`, which is the budget exhausted exactly, and the only true
walk count. Distinct spans 4,494; distinct needles 3,638.

| Population | Unresolved | Share |
|---|---|---|
| C++ data members (`m_scrollOffset`, `m_claudeDetectTimer`) | 114 | **29%** |
| Unclassified | 204 | 52% |
| Qt framework symbols (`QTextBoundaryFinder`, `QRect`) | 56 | 14% |
| CMake link targets (`Qt6::Widgets`) | 11 | 2% |

The pre-ANTS-3692 run of the same harness measured 23,153 occurrences and
574 resolved / 442 unresolved. Emitted occurrences fell 45% while *resolved*
rose, which is the ordering rule below doing its work: the same budget now
buys more real lookups because it is no longer spent first on spans that
would be dropped unreported.

**The gate fires, and on the population this section already predicted.** C++
data members clear 25% (29%, and 28% at the previous measurement) — the "seventh population" below, named in loop 3 as
known-unresolvable and deliberately not excluded. So the gate's original
wording (*"an exclusion is missing"*) was too narrow: what a dominant
population proves is that **either** an exclusion is missing **or** the
resolver is short a pattern, and here it is the latter. The fix is ANTS-3668
against `find_definition`, not a filter here. Recorded rather than silently
reinterpreted, because a gate that fires and is then explained away is a gate
that never fires again.

Two populations the hand-applied loop-1 pass did not predict, both small enough
to leave alone for now:

- **Qt framework symbols (11%)** — `QRect` and friends are declared outside the
  project tree, so a project-root walk cannot resolve them however good the
  resolver gets. Genuinely unresolvable rather than a gap. Left unexcluded
  because a doc asserting something about `QTextBoundaryFinder` is asserting
  something real, and § 2.3 already makes the reader the judge.
- **CMake link targets (2%)** — `Qt6::Widgets` matches the production by
  accident. Too small to act on; noted so a future sweep recognises it.

The 59% unclassified bucket is not a finding, only the limit of four buckets:
finer classification is worth doing when a sweep is used to justify a change,
not before.

**A seventh population is known unresolvable and is deliberately *not*
excluded.** C++ data members, response-field names and enumerators —
`maxDocsPerRun`, `excludedNames`, `autoFixable`, `sections_checked`, `doc_line`
— pass every exclusion above: mixed-case or ≥ 5 characters, no `/` or `.`, not
keywords, and neither verb names nor schema arguments. They then resolve
nowhere, because `SymbolQuery::buildAnchors`' C++ ladder carries exactly three
definition patterns — a return-type-led form requiring a trailing `(`, an
out-of-line ctor/dtor form, and a `struct|class|union|enum` keyword form — and
none matches a data-member declaration.

They are not excluded because they *cannot* be. Unlike verb names there is no
registry to source them from, and "is this a data member?" is precisely the
question resolution exists to answer. Nor should they be: a doc asserting
something about `autoFixable` is asserting something real, and the honest
reading of a large data-member population in the calibration run is that the
**resolver** is short a pattern. Filed as ANTS-3668 against `find_definition`,
not against this verb. Until it lands these surface as unresolved candidates,
which § 2.3 already defines as a reviewer's call and never the verb's — so the
cost is noise in a list that is advisory by construction, not a false defect.

**Bare lowercase members of that population are the exception, and ANTS-3692
suppresses them.** The paragraph above holds for `autoFixable` and
`maxDocsPerRun`, whose mixed case marks them as somebody's identifier. It does
not hold for `sections_checked` or `doc_line`: those are shaped exactly like
`counts`, `dry_run` and `truncated`, which are JSON response keys no one ever
declared. The engine cannot tell the two apart, and a check that reports the
undecidable case has spent a reviewer's attention to say "this word exists".

So the rule is a *reporting* rule, not a seventh exclusion — the candidate is
still harvested and still looked up:

> An **ambiguous** span — bare lowercase, carrying no `::`, no `()` and no case
> boundary — reaches `symbols[]` only when it **resolves**. Unresolved or
> `not_checked`, it is dropped from both `symbols[]` and `findings[]`.

The discriminator is resolution, deliberately *not* shape. Requiring an
unambiguous shape was the first proposal and measurement refused it: sampling
100 bare lowercase spans from `docs/*.md` returned 7 that resolved, and
`cmd_promote`, `require_clean_main` and `redispatch` were real — two of them
shell functions. Bare lowercase **is** the naming convention in shell, Python
and Lua, so a shape rule would blind this verb to those languages wholesale
while a resolution rule keeps every one of them.

What it costs is rot in a bare lowercase name: a doc still naming a deleted
`render_frame` now goes unreported. Accepted, because that is precisely the
population where the check could not distinguish a defect from a JSON key, and
§ 2.3's constraint says the verb stays silent rather than guess.

Because ambiguous needles are dropped far more often than they are kept, they
are also resolved **last** — see § 2.2's ordering note. Spending the budget in
document order would let prose keys exhaust it before the symbols the check
exists for are reached.

**ANTS-5470 adds one capitalised word to the ambiguous class**: all capitals
and digits (`PARTIAL`, `S110`) or one hump (`Kind`). Field values, verdict bands
and lint codes take these shapes. A second hump (`RemoteControl`) or an
underscore (`Q_OBJECT`) marks somebody's identifier, so those stay unambiguous.
Measured 2026-11-01 with `doc_symbols` on `~/.claude/standards`, `only` set to
`unresolved`: 281 unresolved occurrences before, 132 after, and no name newly
reported. Every name removed was a prose word, a lint code or an external macro
(`QVERIFY`). What it costs is rot in a one-word class name: a doc still naming a
deleted `Widget` now goes unreported.

Everything surviving is a *candidate*, not an assertion. § 2.3 is why that word
matters.

### 2.2 Resolution and shape

Each candidate is resolved by `SymbolQuery::findDefinition(rootCanonical,
symbol, opts)` — the same ladder `find_definition` uses, unchanged. Two
reductions turn a candidate into a needle, **in this order**:

1. **A trailing `()` is stripped.** The grammar admits it (§ 2.1) because
   `Foo::bar()` is how this corpus writes a function, and `()` is one of the
   three shapes that earn exemption from the `minIdentChars` floor — so it is
   the main path, not an edge. It must not reach the resolver:
   `SymbolQuery::isValidSymbol` is `^[A-Za-z_][A-Za-z0-9_]{0,127}$`, so `bar()`
   fails the guard and the call refuses `bad_args`. Unstripped, the corpus's
   commonest candidate shape turns into a verb refusal.
2. **The text after the last `::` is taken**, matching the needle rule
   ANTS-3654 § 2 established for anchors, so `Foo::bar` looks for `bar`.

The order is load-bearing: `Foo::bar()` reduces to `bar`, never to `bar()`.

The response carries every **reportable** candidate occurrence, resolved or not
— every unambiguous one, and the ambiguous ones that resolved (§ 2.1):

```
symbols[]:  { symbol, doc_line, doc_col, resolution, definitions[]?, used_at? }
resolution: "resolved" | "unresolved" | "not_checked" | "referenced"
counts:     { total, resolved, unresolved, not_checked, referenced }  // emitted
                                                          // occurrences, not
                                                          // distinct needles
findings[]: DocFinding::Finding   // one per UNRESOLVED call or qualified
                                  // occurrence — never for not_checked, never
                                  // for a bare name (INV-15)
truncated:  bool                  // true iff any NEEDLE went unlooked-up
```

**`truncated` is counted over needles, not over emitted occurrences.** Before
ANTS-3692 the two were the same thing and the flag was derived from
`counts.not_checked > 0`. They are no longer: an elided ambiguous needle never
reaches `symbols[]`, so that derivation would report a complete run over an
incomplete one — the same class of false claim as calling an unchecked needle
`unresolved`. A run may now legitimately return `counts.not_checked:0` with
`truncated:true`.

**Ordering: unambiguous needles are resolved first.** The budget is a fixed
number of tree walks, and across `docs/*.md` bare lowercase spans outnumber
`::`/`()`/mixed-case ones by a wide margin. **The "roughly 17:1 (18,369
against 1,076)" this paragraph carried until 2026-08-15 was wrong, and wrong
against this section's own numbers** (ANTS-3721): every `not_checked`
occurrence is unambiguous by construction, so on the measured run the
unambiguous side is at least 15,616, not 1,076 — the small figure counted
something else. The ratio is not re-stated with a number, because the ordering
rule does not rest on its size: it rests on the majority being large enough to
exhaust the allowance, which 15,616 `not_checked` out of 16,681 demonstrates
directly. In document
order that majority exhausts the allowance on spans most of which are then
dropped unreported, leaving the symbols the check exists for `not_checked`. A
needle reachable by both shapes is claimed by the unambiguous pass.

**`not_checked` is a third state, not a flavour of unresolved, and the
distinction is the one § 2.3 rests on.** A needle elided by `maxSymbolsPerRun`
or by § 4's resolve deadline was never looked up. Reporting it as `unresolved`
would assert that a symbol does not exist on the strength of never having asked
— the exact false claim this verb is built to avoid, and worse than a missing
row because it is indistinguishable from a real one. So a `not_checked`
occurrence produces **no** `DocFinding`, and `truncated:true` accompanies it.
The field is a tri-state string rather than a `resolved` bool plus a flag
because a two-boolean encoding admits a meaningless fourth combination, and the
first consumer to read only the bool would silently reintroduce the defect.

**`referenced` is a fourth state (ANTS-5357): no definition was found, but
the project's code uses the name.** A library's type, a standard flag, a
build-file option and a function parameter all land here. The walk strips
comments and string literals before it looks for the use, so a name that
survives only in a comment stays `unresolved`: that is how a deleted function
lingers. `used_at` gives the first use as `{file, line}`. A `referenced`
occurrence produces no `DocFinding`. An ambiguous span still needs to resolve
to be reported (INV-9).

**A dependency pass follows the project walk (ANTS-5669).** CMake's
FetchContent unpacks each dependency's source into `build/_deps/<name>-src`,
and the project walk skips `build/`. Once every needle has been looked up,
each still `unresolved` is looked up again in every such directory. A
definition there makes it `resolved`; a use there makes it `referenced`. Its
`file` is project-relative, under `build/_deps/`. The rest of `build/` stays
skipped. The pass runs once per dependency, not once per chunk: per chunk, it
spent the whole deadline on one 358-span document (Vestige, 2026-11-09). A
needle the deadline stops short of becomes `not_checked` and sets
`truncated`, as under INV-7.

`doc_line` is 1-based and `doc_col` 0-based, converted from
`MarkdownScan::CodeSpan`'s 0-based `startLine`/`startCol` — the same convention
`DocCitations::Citation` uses, so the two doc verbs report positions the same
way.

**De-duplication is a resolution cache, not a filter on the output.** A doc
naming `parse` forty times yields forty `symbols[]` rows and **one** tree walk;
`counts.total` is forty. `maxSymbolsPerRun` caps the **distinct needle** set —
the thing that costs a walk — and sets `truncated:true`, which is why the two
numbers are not comparable and are named differently.

A candidate longer than 128 characters is dropped before resolution rather than
passed on: `SymbolQuery::isValidSymbol` (`src/symbolquery.h`) refuses it with
`bad_args`, and a harvest that fed it one would turn a prose oddity into a verb
refusal.

`definitions[]` is `find_definition`'s own `{file, line, signature, lang, kind}`
shape, present only when `resolution` is `"resolved"`. Unresolved candidates written as a call
(`()`) or a qualified name (`::`) additionally become
`DocFinding::Finding` (ANTS-3664) with `verb:"doc_symbols"`,
`kind:"unresolved_symbol"`, and `autoFixable` left false — so by ANTS-3664 INV-1
the key is **absent** from the JSON, not present-and-false. A test asserting
`auto_fixable:false` on the wire fails against a conforming serialiser.

### 2.3 Report-only, and this is the whole design constraint

**The verb never decides that an unresolved symbol is a defect.** Whether it is
rot or a legitimate forward reference — a doc naming a thing it is about to
create — is a judgement, and the ROADMAP bullet is explicit that the verb must
not make it. ANTS-3659 is the live proof: while it was a draft, `exampleMask`,
`unterminatedExamples` and its whole test directory were unresolved and every
one of them was correct.

So: no severity, no "broken" wording, and `doc_lint` (ANTS-3663) must not
auto-fix any finding this verb emits. What the lookup buys is the *short list* —
the expensive part a reviewer cannot do cheaply — while the cheap part, deciding,
stays with them. § 1e already frames unresolved symbols as candidates for
exactly this reason.

It is also why ANTS-3659 is not a blocker for this verb: one designed to emit
unresolved symbols is not blocked on a suppression region. It ships without one
and simply reports more candidates.

### 2.4 Files and hooks

Engine `src/docsymbols.{h,cpp}` in `ants_core_lib`, Qt6::Core-only, consuming
`MarkdownScan` and `SymbolQuery`. Verb layer mirrors `doc_integrity`
(`src/remotecontrol_docs.cpp::cmdDocIntegrity()`): a `cmdDocSymbols` handler plus
one pure static, `docSymbolsBuildResponse`.

**The `*.md` walk is REUSED, not cloned.** Earlier drafts of this section
specified a `docSymbolsEnumerate` (not built) copied from `docIntegrityEnumerate`; the
implementation calls `docIntegrityEnumerate` directly instead. It is already a
public pure static with exactly the required contract, and two enumerations
that must agree forever are two that will eventually disagree — CLAUDE.md § 3
prefers the direct call. The name stays `docIntegrity*` because it is that
verb's helper by origin; renaming it to something neutral is a follow-up worth
doing only if a third caller appears.

Registration is one `registerToolProvider` with `CallerCwdContract::Required` in
`src/mainwindow.cpp`, plus five `src/claudeintegration.cpp` hooks: the
`tools/list` entry, the token-cost row, the `kindForName` bucket
(`"workspace"`), `callerCwdContractFor` and `isEtagSupportedTool`.

**The registry-sourced exclusions are injected, not looked up — the engine
cannot see them.** `ants_core_lib` is Qt6::Core-only and the library dependency
runs core → claude, so `DocSymbols` **cannot** link `ClaudeIntegration`; a draft
that has the engine consult the verb catalogue directly does not build. The
engine therefore takes the set as data:

```cpp
struct Options {
    QSet<QString> excludedNames;   // verb names + schema args + refusal codes
    int maxSymbolsPerRun = 500;    // distinct needles; § 4
    int minIdentChars    = 5;
};

// Text in, candidates out, per the family convention ANTS-3664 § 2.3 fixes:
// the engine never opens the DOCUMENT under review (its text is handed in),
// which is what lets ANTS-3663 read each document once and serve all three
// native checkers from that one read.
//
// It does walk the SOURCE TREE, and that is the § 2.3 exception rather than a
// contradiction of it: resolution calls SymbolQuery::findDefinition, which
// needs the project root, so `rootCanonical` is injected alongside
// `excludedNames`. § 4 costs that walk.
//
// ANTS-3721 — `rootCanonical` and `resolveDeadlineMs` were absent from this
// block while both were live in `docsymbols.h`, and the second is what § 4's
// whole argument turns on: at ~258 ms a needle the 10 s deadline binds long
// before the 500-needle cap does, so a reader given only the cap builds to the
// wrong constraint.
ScanResult scan(const QString &text, const QString &relPath, const Options &opts = {});
```

**`cmdDocSymbols` cannot read the registry either, and that is one layer deeper
than loop 2 found.** `RemoteControl` also lives in `ants_core_lib`, so the verb
handler is as blind to `ClaudeIntegration` as the engine is. The only place that
sees both is `MainWindow`, which is where the injection is installed:
`RemoteControl::setMcpVerbVocabularyProvider` takes a `std::function<QStringList()>`,
`MainWindow` fills it with `ClaudeIntegration::registeredToolNames()` **from its
constructor, immediately after `m_remoteControl` is allocated**, and
`cmdDocSymbols` calls it per run. Reading it lazily rather than snapshotting
means a verb registered after that line is still covered.

**Where the install sits is a contract, not a detail (ANTS-3688).** The obvious
home is `setupClaudeMcpProviders()`, beside the registrations — and it is wrong,
because that function runs from `setupClaudeServices()` early in the
constructor, before `m_remoteControl` exists. Every other line in it survives
that ordering: `rcDelegate` captures `this` and dereferences `m_remoteControl`
lazily at call time. This setter needs the object *then*, so a guarded install
there is a silent no-op — the provider is never set, `excludedNames` falls back
to the refusal codes alone, and every MCP verb name becomes an
`unresolved_symbol`. It shipped that way and was found by measurement, not by a
test; `tests/features/doc_symbols_verb/` now asserts the ordering.

`registeredToolNames()` returns `m_toolProviders`' keys (`src/claudeintegration.h`,
a `std::map<QString, RegisteredTool>` populated by every `registerToolProvider`
call) plus the two verbs dispatched inline rather than registered
(`get_session_info`, `tool_info`), which are **not** in it — a registry read
alone would leave `tool_info` a permanent candidate in every doc that names it.
Refusal codes come from `docs/standards/mcp-error-codes.md`, parsed for
backticked snake_case runs; a project without that standard contributes none,
which is correct, since it has no such vocabulary.

**Schema argument names are the one source not yet wired, and this is a stated
gap rather than an oversight.** The `tools/list` payload is built inline inside
`ClaudeIntegration::onMcpConnection`, with no accessor returning it; extracting
one is a refactor of an ~8,000-line handler and its own item. Until then
`caller_cwd`, `etag_match` and their siblings surface as unresolved candidates.
§ 2.1's calibration run is exactly what decides whether that matters — if
schema arguments clear the 25% threshold there, the extraction is justified by
measurement instead of argument.

Because the set is a parameter, the engine's tests pass their own — INV-1's
fixture does not need a live registry to exercise the exclusion.

## 3. Invariants

- **INV-1** — A span is a candidate only if it matches § 2.1's production
  whole-span, with all **six** exclusions applied. *Test:* one fixture carrying
  `` `parseSpecBody` ``, `` `Foo::bar()` ``, `` `src/a.cpp` `` (path),
  `` `ok` `` (under the floor), `` `return` `` (keyword), `` `spec_query` ``
  (a verb name), `` `caller_cwd` `` (a schema argument), a fenced
  `` `Widget` ``, and a `` `Ghost` `` inside a `doc-examples` region → exactly
  the first two are candidates, with `excludedNames` supplied by the fixture per
  § 2.4. The last two rows are the ones a plausible implementation misses, and
  together they are the largest population in the corpus. `caller_cwd` is the
  sharper of the pair: at ten lowercase characters it **clears** the
  `minIdentChars` floor, so no other exclusion catches it.
- **INV-2** — A `::`-bearing candidate resolves on the text after its last
  `::`, and `symbol` echoes the span verbatim. *Test:* `` `Foo::bar` `` with a
  real `bar` → `resolution:"resolved"`, `symbol:"Foo::bar"`. The echo half matters:
  reporting the needle would make the finding un-greppable against the doc.
- **INV-3** — Every **unambiguous** candidate appears in `symbols[]` whether
  resolved or not, and only unresolved ones produce a `DocFinding` (bare ones
  excepted, INV-15). *Test:* one resolving and one non-resolving call →
  `symbols[]` length 2, `counts.resolved:1`, one
  finding, its `kind` `"unresolved_symbol"` and `autoFixable` false. INV-9 is
  the ambiguous half of the same rule; the fixture here is mixed-case on both
  rows so that the two are independently falsifiable.
- **INV-4** — `doc_symbols` emits no severity and no defect wording, and never
  marks a finding auto-fixable. *Test:* source-scrape `src/docsymbols.cpp` and
  the body of `RemoteControl::docSymbolsBuildResponse` for `severity`,
  `broken`, `invalid` and `autoFixable = true` → zero hits. A behavioural test
  cannot hold a claim about vocabulary, so this one is deliberately a scrape,
  in the `rc_get_text_byte_cap` idiom. The scrape covers the **implementation**
  and the response builder, not `src/docsymbols.h`: the header states the rule
  in prose, and a scrape that forbids naming the rule forbids documenting it.
- **INV-5** — Document order: `symbols[]` ascends by `doc_line` then `doc_col`,
  matching ANTS-3653 INV-33. *Test:* two candidates on one line and one earlier
  → line-then-column, stable across two runs.
- **INV-6** — The verb-contract minimum `mcp-tools.md` § Tests requires: a call
  with no `caller_cwd` refuses `caller_cwd_required`; a root-escaping `path`
  refuses `bad_path`; a well-formed non-existent in-root `path` is `ok:true`
  with empty `symbols[]`, matching ANTS-3601 INV-15. *Test:* three verb calls.
- **INV-7** — A needle the run never looked up is `not_checked`, never
  `unresolved`, and emits no finding. *Test:* two distinct candidates, neither
  resolvable and both calls, with `maxSymbolsPerRun` set to 1 → one occurrence `unresolved`
  with a finding, the other `not_checked` with none; `truncated:true`;
  `counts.not_checked:1`. Run the same fixture with the cap at its default →
  both `unresolved`, `truncated:false`, `counts.not_checked:0`. The second half
  is what makes the first falsifiable: without it an engine that reports
  everything `not_checked` passes.
- **INV-8** — Verb-layer row (ANTS-3688): the vocabulary provider is installed
  from `MainWindow`'s constructor, after `m_remoteControl` exists and before
  `setupClaudeMcpProviders()` is defined. *Test:*
  `DocSymbolsVerb.Inv8VocabularyProviderInstalledAfterRemoteControlExists`
  source-scrapes `mainwindow.cpp` for a single install site and asserts it
  against both offsets — the allocation and the registration function's
  definition. Both are needed: that function's definition sits later in the
  file than its call, so "after the allocation" alone is satisfied by the
  broken position. Stated with the rest of the verb-layer rows in
  `tests/features/doc_symbols_verb/spec.md`; listed here so § 3's numbering
  has no gap.
- **INV-9** — An ambiguous span (bare lowercase, no `::`, no `()`, no case
  boundary) reaches `symbols[]` only when it resolves; unresolved or
  `not_checked` it is dropped from `symbols[]` **and** `findings[]` (§ 2.1).
  *Test:* one fixture carrying a resolving bare lowercase name, a
  non-resolving one, and a non-resolving mixed-case call → `symbols[]` is the
  first and third, `counts.total:2`, exactly one finding and it names the
  mixed-case span. The third row is load-bearing: without it the rule is
  satisfied by suppressing every unresolved candidate, and INV-3 dies with it.
  The first is the guard against re-adopting a *shape* rule, which would drop
  shell, Python and Lua symbols wholesale.
- **INV-10** — Ambiguous needles are resolved last, and `truncated` reports an
  elided needle even when nothing about it reaches `symbols[]` (§ 2.2).
  *Test:* an ambiguous span first in document order followed by a
  non-resolving mixed-case one, `maxSymbolsPerRun` at 1 → `symbols[]` holds
  only the mixed-case span, `unresolved`, with `counts.not_checked:0` **and**
  `truncated:true`. Document order alone would have spent the single unit of
  budget on the ambiguous span, so the row falsifies both halves at once.
- **INV-11** — A single capitalised word (`Kind`, `PARTIAL`, `S110`) with no `::`, no `()`, no underscore and no second hump is ambiguous, as under INV-9 and INV-10. A naming-convention name (`PascalCase`) is excluded even where a project defines it (§ 2.1). The short-word floor still applies to lowercase spans only.. *Test:* `DocSymbols.Inv11SingleCapitalisedWordReportedOnlyWhenResolved` and `DocSymbols.Inv11SingleCapitalisedWordResolvesLast`. The fixture's resolving `Foo` and `HTTP` stay; its unresolved `RemoteControl` and `Q_OBJECT` stay in `symbols[]` (bare, so no finding: INV-15) and `Kind::value` and `Kind()` stay as findings, so dropping every capitalised span fails the row..
- **INV-12** — A name with no definition that the project's code uses outside
  comments and string literals is `referenced`, carries `used_at`, and emits no
  finding. A name found only in a comment or a string stays `unresolved`.
  *Test:* `DocSymbols.Ants5357NameUsedByCodeIsReferenced` (C++, Python and
  Rust sources; a line comment, a block comment, a string, a docstring and a
  Rust lifetime) and `DocSymbolsVerb.ResolutionReachesTheWireAsDistinctStates`.
- **INV-13** — A `std::` span is not a candidate. A needle unresolved in the
  project and defined in `build/_deps/<name>-src` is `resolved`, with that
  path; one only used there is `referenced`. Elsewhere `build/` stays
  skipped. *Test:* `DocSymbols.Ants5669StdSkippedAndDepsResolve`.
- **INV-14** — A needle both walks leave unresolved is `referenced`, with
  `used_at`, when a tracked file the walks skip writes it as a whole word: an
  installer's attribute, a workflow's variable. A document, a code file and an
  untracked file do not count, so INV-12's comment rule still holds. *Test:*
  `DocSymbols.Ants6834LiteralUseIsReferenced` and
  `DocLintVerb.Ants6834NameInASkippedTrackedFileIsNoFinding`. A run asks about
  each such unambiguous name once, however many documents write it, in batches
  of at most 512. A lookup that was stopped or cut leaves the names it did not
  find `not_checked`, as INV-7 has it. *Test:*
  `DocSymbols.Ants4917RunAsksEachLiteralNameOnce` and
  `DocSymbols.Ants4917CutLiteralLookupLeavesNamesNotChecked`.
- **INV-15** — An unresolved bare candidate (no `()`, no `::`) stays in
  `symbols[]` as `unresolved` and counts in `unresolvedBare`, but produces
  no `DocFinding`. An environment variable or an outside library's type
  (`SSL_CERT_FILE`, `QNetworkAccessManager`) reads exactly like rot, so it is
  a candidate for a reader, not a finding (user choice 2026-12-03, ANTS-7158).
  An unresolved call or qualified name still produces one. *Test:*
  `DocSymbols.Ants7158BareUnresolvedIsListedNotFound` — three bare names, a
  call and a qualified name, none resolving → five `unresolved` rows,
  `unresolvedBare:3`, two findings, naming the call and the qualified name.

## 4. RAM / build cost

Per document: the fence mask and example mask (one `bool` per line each), the
span list, and the candidate list — all transient within one call, bounded by
`maxDocsPerRun` documents each capped at `maxDocBytes`, both enforced by the
verb layer's enumerate step, which reuses `DocIntegrity::Options`' values so the
two doc walks cost the same. They are deliberately **not** fields on
`DocSymbols::Options` (§ 2.4): the engine is handed the document text it should
scan and never walks a directory itself.

The real cost is resolution: one `SymbolQuery::findDefinition` per *distinct*
candidate, each a tree walk. Two bounds, both stated because neither is
optional: candidates are **de-duplicated by resolved needle before resolving**,
so a doc naming `parse` forty times pays one walk; and
**The budget is RUN-WIDE, not per-document, and that belongs here rather than
only in the header** (ANTS-3721). A caller sweeping a corpus resolves every
document's needles together first (`DocSymbols::resolveRun`, ANTS-7362), the
unambiguous ones across the run before the ambiguous, then scans each
document against that one result. The whole sweep walks at most
`maxSymbolsPerRun` needles however many documents it reads, and a needle
several documents name is walked once. That is why the
measured 267-document run above spent exactly 500 walks, and why an occurrence
count can never stand in for a needle count on a sweep.

**`maxSymbolsPerRun = 500`** caps the distinct set, setting `truncated:true`
past it. Without the first, a spec that mentions one symbol on every page would
walk the tree hundreds of times.

**What one walk costs.** `findDefinition` is called with an explicit
`SymbolQuery::Options`: `maxFiles` at its 5000 default and `maxResults` at 50.
The honest worst case is therefore 500 needles × 5000 files — 2.5 M file scans
in a single call — and a cap on needles alone does not bound wall-clock. So the
resolution phase also carries a **10 s deadline**. On expiry it stops resolving,
marks the remaining needles `not_checked`, and sets `truncated:true` — the same
flag `maxSymbolsPerRun` sets, because to a caller both mean the identical thing:
the run stopped asking. § 2.2 is why they are `not_checked` and not
`unresolved`; a cap that silently converted "not looked up" into "does not
exist" would make the honesty guarantee weakest exactly where the run is
largest. On one document a deadline that fires is a calibration signal, not a
normal outcome. On `doc_lint`'s corpus sweep it is the limit that is meant to
bind (below).

**The cap was gated at "≤ 250 distinct needles for the whole `docs/specs/` +
`docs/standards/` sweep". Measured 2026-08-15, that sweep has 3,638 — fourteen
times over.** The gate did its job: the number it falsified is not the cap but the
sentence beside it, which called the full-corpus sweep "the run this verb is
built for".

It is not. Measured per document — which is how a reviewer actually calls this
verb, over one spec — the distinct-NEEDLE count is **median 21, worst 125, and
zero of 267 documents exceed the 500 cap.** (Distinct *spans* are median 23,
worst 133; the earlier "median 20, worst 132" counted spans and called them
needles — ANTS-3721. `Foo::bar()`, `Foo::bar` and `bar` are three spans for one
needle, so a span count overstates the population it is compared against.) So
500 is comfortably right for the design point and hopeless for a
267-document sweep, and the honest correction for this verb is to state the
design point rather than raise the cap (`doc_lint`, the corpus caller, has its
own budget, below):

- **One document, or a handful, is the supported run.** There the cap never
  binds and every needle is looked up.
- **A full-corpus sweep through this verb truncates by design, and says so.** 15,616 of 16,681
  occurrences came back `not_checked` in the measured run. That is a
  disappointing answer but not a wrong one, which is the entire point of § 2.2's
  third state: before it existed this sweep would have reported eleven thousand
  symbols as *not existing*.

**Until ANTS-3680 (2026-09-03), wall-clock was the real constraint and tighter
than the cap.** The
measured run spent **500 needle walks in ~129 s — ~258 ms per needle**, each
being a full tree walk, and an upper bound because the same 129 s also covers
scanning 267 documents. The old figure divided ~76 s by 949 *occurrences* to
get ~80 ms; dividing by the walks actually spent is the correction ANTS-3721
asks for, and it moves every number downstream.

Against the 10 s deadline that was **~39 needles per call**, so for any document
past roughly 39 needles the *deadline* governed and `maxSymbolsPerRun` was never
reached.

**ANTS-3680 shipped that resolver and inverted it.** Resolution runs in chunks
of needles, one tree walk each, so a document costs its chunk count rather
than its needle count. Measured 2026-09-03 on this tree: this same calibration
run went **41.8 s to 3.4 s** for byte-identical output, and a 200-needle batch
went 15.6 s to 0.35 s. The deadline no longer governs any document in this
corpus and `maxSymbolsPerRun` is the binding limit again, which is what the cap
was for. The deadline is now checked between chunks — coarser, and still what
stops a runaway run and reports the rest `not_checked`.

**ANTS-4917 raised the chunk to 1024 and gave `doc_lint` its own budget**,
`kRunSymbolBudget` in `src/doclint.h`. A walk's cost is the tree's, not the
chunk's. Measured 2026-12-23 on this tree, on a busy host:

| Needles in one walk | CPU | Peak memory |
|---|---|---|
| 128 | 11.5 s | 61 MB |
| 1024 | 11.2 s | 155 MB |
| 2048 | 13.4 s | 265 MB |
| 4096 | 26.3 s | 490 MB |

So 1024 looks up eight times as many needles before the same deadline. The
same day's sweep of `docs/` held 8,932 distinct needles. With the deadline off
it resolved them all in nine walks and 159 s, at a peak of 174 MB. With the 10 s
deadline on that busy host it stopped after one walk, 1,024 needles, where the
old chunk stopped at 128. The unambiguous needles go first, since only those
can raise a finding. `doc_symbols` itself keeps the 500 cap.

**The literal lookup (INV-14) runs once, after the walks, and the deadline does
not cover it.** It is one `git grep` per batch of 512 names, as one
alternation: measured the same day, 512 names took 2.5 s that way and 18.8 s as
512 separate patterns, with identical output. Per document, a sweep ran one
grep for nearly every document it scanned.

*(The per-needle figure previously read "~150 ms", which did not follow from the
1,016-needles-in-77 s measurement beside it — that arithmetic gives ~76 ms.
Recomputed here from the current run rather than carried forward.)*

Build cost is the family default (ANTS-3664 § 4), with no deviation.

## 5. Out of scope

- **Deciding defect vs forward reference** — § 2.3. The whole design constraint.
- **Signature checking.** "Does `foo()` still take two arguments" needs a parse,
  not a lookup, and `find_definition`'s anchors return a signature *string* it
  would have to interpret. The two corpus findings § 1 names were both existence
  failures, so v1 stops there.
- **Config keys, CLI flags, env vars.** `claude.mcp_enabled` and `--e2e` are
  backticked identifiers too, and resolving them means a different index per
  kind. Filed only when one is measured to rot.
- **Markdown outside `docs/`.** The walk matches `doc_integrity`'s: `docs_dir`
  by default, any in-root path on request.
- **A corpus-wide sweep by this verb.** `doc_lint` is the corpus-wide caller
  and carries its own budget (§ 4).
- **Schema argument names as an injected exclusion.** No accessor returns the
  `tools/list` payload. Deferred: **ANTS-3679**.

## 6. Tests

`tests/features/doc_symbols/` (engine, string-literal fixtures plus a seeded
temp tree for resolution) and `tests/features/doc_symbols_verb/` (the six hooks
and the three refusals), matching how ANTS-3601 splits engine from verb. Label
`features;fast`, wired into existing bundles' `SOURCES`.

| INV | Covered by |
|---|---|
| 1 | `DocSymbols.Inv1CandidateHarvest` |
| 2 | `DocSymbols.Inv2NeedleAfterLastScope` |
| 3 | `DocSymbols.Inv3EveryCandidateReportedOnlyUnresolvedFinds` |
| 4 | `DocSymbolsVerb.Inv4NoSeverityVocabulary` |
| 5 | `DocSymbols.Inv5DocumentOrder` |
| 6 | `DocSymbolsVerb.Inv6RefusalMinimums` |
| 7 | `DocSymbols.Inv7ElidedNeedleIsNotChecked` |
| 11 | `DocSymbols.Inv11SingleCapitalisedWordReportedOnlyWhenResolved`, `DocSymbols.Inv11SingleCapitalisedWordResolvesLast` |
| 12 | `DocSymbols.Ants5357NameUsedByCodeIsReferenced`, `DocSymbolsVerb.ResolutionReachesTheWireAsDistinctStates` |
| 13 | `DocSymbols.Ants5669StdSkippedAndDepsResolve` |
| 14 | `DocSymbols.Ants6834LiteralUseIsReferenced`, `DocSymbols.Ants4917RunAsksEachLiteralNameOnce`, `DocSymbols.Ants4917CutLiteralLookupLeavesNamesNotChecked`, `DocLintVerb.Ants6834NameInASkippedTrackedFileIsNoFinding` |
| 15 | `DocSymbols.Ants7158BareUnresolvedIsListedNotFound` |

**Verified RED against feature-absent code before the implementation lands.**
INV-1's exclusions are the rows that pass trivially against an engine that
harvests nothing, so they are re-proven by mutation once the harvest exists —
**six mutations, one per exclusion**: drop the path filter, drop the region
check, drop the length floor, drop the keyword list, and drop each half of the
injected set (empty `excludedNames` covers the verb-name and schema-argument
rows together, so it is run once and expected to turn *two* rows red).

**Two more mutations, for the rows that assert an absence.** INV-4 ("no severity
vocabulary anywhere in the output") and INV-6's third arm ("empty `symbols[]` on
a doc with no candidates") both pass against an engine that emits nothing at
all, which is exactly the state they run against before the implementation
lands. So each gets a mutation that must turn it red: emit a `severity` field on
every finding (INV-4), and return a canned non-empty `symbols[]` regardless of
input (INV-6). An absence-asserting row no mutation can redden is not a test.
Record
what the runs actually produce, including any mutation that turns nothing red,
as `tests/features/doc_citations_examples/spec.md` does — that spec's own run
found three predictions wrong, so the recording is the point, not the ceremony.

## 7. Cross-doc impact

- **ANTS-3664** is a blocker; this verb emits `DocFinding::Finding` natively.
- **ANTS-3663** composes this verb, and its § 2.3 fix path (ROADMAP item
  ANTS-3669) must respect this spec's § 2.3 — no auto-fix of a `doc_symbols`
  finding, ever.
- **`docs/standards/mcp-tools.md`** — no change; this follows the checklist
  rather than altering it.
- **`docs/subsystems.md`** — `src/docsymbols.{h,cpp}` joins `ants_core_lib`.
- **`/cold-eyes` § 1e** already describes this check and already frames
  unresolved symbols as candidates. It is **not** edited to name this verb.
  ANTS-1581 settled that the review skills stay MCP-free: they are global,
  every project runs them, and these verbs exist only where Ants MCP is
  connected — so a reference to `doc_symbols` there would read as available to
  projects that cannot call it. § 1e's existing "`find_definition` or
  `workspace_search`" wording already covers the check; an Ants session reaches
  the verb through `tool_info {catalog:true}` like any other.

## Cold-eyes loop log

Rows live in [`../reviews/ANTS-3661-doc-symbols-resolve-identifiers-doc-loop-log.md`](../reviews/ANTS-3661-doc-symbols-resolve-identifiers-doc-loop-log.md).
