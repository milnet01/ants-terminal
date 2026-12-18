<!-- ants-language-cpp: 1 -->
# C++ — language notes

**Rule history: [`docs/history/cpp.md`](../../docs/history/cpp.md).**

Read alongside `../coding.md`, which holds the language-agnostic rules.
This file covers only what is specific to C++.

## Version floor

C++20 minimum unless the project pins higher. A pin below that needs a
one-line reason where the project sets the standard — `CMakeLists.txt`
where that is what builds it — or in the project's own standard.

**C: C11 minimum** unless the project pins another. A pin below that needs
the same one-line reason in the same place.

**A ceiling is pinned too.** Code that does not build under the compiler's
default standard pins one it does build under, below that default, with
the same one-line reason. GCC 15 made C23 the default, and C23 breaks code that
names an enum constant `false`; an unpinned build of such code fails on
the next compiler upgrade.

## Casing

**C++ has no ecosystem-wide convention** — the standard library is
`snake_case`, Qt is `camelCase`, and both are idiomatic in their own
context. So a C++ project *chooses*, records the choice, and holds it.

- Using a framework with its own convention → follow the framework's.
  A Qt project follows `qt.md`, not this section.
- No framework **and no recorded choice** → PascalCase types, camelCase
  functions and variables, SCREAMING_SNAKE for macros only. This is the
  default a project falls to, not a rule against the choice above: a
  frameworkless project that picks `snake_case`, records it and holds it
  conforms. Macros are the one case where the
  loud casing earns its keep, because a macro ignores scope.
- Whatever is chosen, `coding.md` §4's rule still binds: a file that has
  used one convention for 400 lines keeps it.

## Idioms

- `auto` for obvious types; an explicit type where the type is what the
  reader needs to know.
- RAII for anything owning a resource — no manual paired
  acquire/release.
- `std::make_unique` / `std::make_shared` over raw `new`.
- `std::optional<T>` over sentinel values (`-1`, `nullptr`) to signal
  absence.
- `[[nodiscard]]` on factory and parser return types — the ones where
  dropping the result is always a bug.
- `noexcept` on move constructors, swap and destructors.
- `std::span` over `(pointer, length)` pairs, except in a signature that
  must stay callable from C.
- Concepts and `requires` over SFINAE.
- `std::format` (or `std::print` in C++23) over stringstreams.

## Range guards on parsed numbers

**This class is shared with C, and this is where it lives.** It was
reported from a header compiled by both toolchains, and every part of it
holds in C: the widths, the saturation, the undefined narrowing. Where
the spelling differs both are given — `fabs` / `std::fabs`, and
`<limits.h>` and `<float.h>` where C++ takes `<climits>` and `<cfloat>`.
**A `languages/c.md` that only pointed here would be a second copy of
one rule**, which is the drift this file warns about elsewhere.

**A bounds comparison made on the parser's return value, against the
destination type's limits, is never sufficient on its own.** It can be
correct on the machine it was written on and inert on another. The
sub-cases below, and **their remedies are not interchangeable — nor is either
remedy a licence to delete the comparison.** *(What separates them is
whether the PARSER can saturate, not when the comparison runs. `strtol`
clamps inside the call, so its return may already be a lie and no
comparison on it is sufficient alone. `strtod` does not clamp at
`float`'s range — it returns the true `double` — so a comparison on that
value IS sufficient, which is why the second sub-case prescribes one.)*

- **A width-dependent type — keep the comparison AND add `errno`.**
  `long` is 64-bit on Linux (LP64) and 32-bit on Windows (LLP64), so a
  `strtol` guard written as `if (v < INT_MIN || v > INT_MAX) reject;`
  passes its own comparison on Windows, where `strtol` saturates to
  `LONG_MAX` and `LONG_MAX` *is* `INT_MAX`. Set `errno = 0` before the
  call and also reject on `errno == ERANGE`. **Both, because each is
  blind where the other sees**: on LP64 `strtol("3000000000")` is in
  range for `long` and sets no `errno`, so only the comparison catches
  it; on LLP64 the comparison is unreachable and only `errno` does.
- **A narrowing conversion — no `errno` at all, and live everywhere.**
  `strtod` returns `double` where the caller wants `float`. `"1e300"` is
  a finite `double` and passes every check written against it. **Test the
  magnitude BEFORE converting** — `if (!(fabs(d) <= FLT_MAX)) reject;`,
  spelled `std::fabs` in C++ and `fabs` from `<math.h>` in C — never
  after. Converting an out-of-range `double` to `float` is **undefined in
  both languages** (C++ [conv.double], C11 6.3.1.5); `inf` is an
  IEEE-754 result rather than a language guarantee, and under
  `-ffast-math` a following `isfinite` folds away entirely, leaving a
  guard that decides nothing.

**Do not reach for `errno` on the narrowing case.** glibc's `strtod` sets
`ERANGE` on *underflow* too (the C standard leaves that
implementation-defined), and `"1e-999"` is a valid input whose `float`
value — `0.0` — is the correct answer. Rejecting it drops the caller to
its default: the same silent-wrong-value failure, pointed the other way.

**Write the bound as `INT_MIN`, and do not "fix" it to `-2147483647`.**
`errno` is what catches the LLP64 saturation, which is why the bullet
above makes it mandatory. The strict bound buys REVIEWABILITY, not
coverage — and it costs a valid input: `-2147483648` is a legal `int` on
both targets, and a guard spelled `-2147483647` rejects it and drops the
caller to its default, which is the silent-wrong-value failure the
paragraph above condemns in the other direction.

**What the strict bound explains is why such a guard survives review.**
Spelled `-2147483647` the negative half really does catch a saturated
input, so a reviewer who probes the negative case sees it work and stops
looking. Spelled `INT_MIN` neither half is reachable on LLP64, since
`LONG_MIN == INT_MIN` there, and probing either proves nothing. Both
spellings need `errno`; only one of them also turns away a legal value.

**No suite run on a single target catches this, which is why the rule is
here rather than only in a test.** § What checks this names the ones that
do bite — a suite run on the OTHER target, and a case asserting
`"1e-999"` is accepted — and none of them is reached by adding more
inputs on the machine you are on. The narrowing form below shipped in a real
project and passed every test in its suite on every target it was run
on; under `-O2 -ffast-math` the guard had compiled to `movl $1, %eax;
ret` — unconditionally "finite" — and no input could make it fail.

**Measured 2026-09-21 on three toolchains** — native LP64, mingw under
emulation, and a physical Windows box running the real CRT, the last two
agreeing exactly. Under `x86_64-w64-mingw32-gcc`, `sizeof(long) == 4`,
`LONG_MAX == 2147483647` and `LONG_MIN == INT_MIN`, so both halves of
such a guard are provably unreachable; natively, `strtol("3000000000")`
sets no `errno` and reaches an `int` as `-1294967296`. That pair is why
neither check may replace the other. Provenance:
[`docs/history/cpp.md`](../../docs/history/cpp.md). (CFG-0436)

## Spellings of the general rules

`coding.md` states these as concepts; here is how they are written in
C++.

- **Do not pessimise** (§6) — `std::move` on a *named local* being handed
  to a sink parameter or member; `reserve()` on a growable container
  whose final size is known; pass by `const&` where a copy is not needed.
  **Never `std::move` around a call's return value**: a by-value helper
  already yields a prvalue, so the move defeats guaranteed copy elision.
  GCC's `-Wpessimizing-move` says so, and it is in `-Wall` — verified
  2026-09-21 on two GCC versions, where `-Wextra` alone is silent on
  both.
- **Wildcard inclusion** (§8) — never `using namespace std;` in a
  header. It leaks into every translation unit that includes it, and
  the name collision surfaces far from the cause. In a `.cpp` it is a
  judgement call; in a header it is not.
- **Catch what you can name** (`coding.md` §2) — catch by `const&` and by
  the specific exception type; `catch (...)` only at a thread or `main`
  boundary where the alternative is `std::terminate`.

## Tests

`testing.md` states the concepts; these are the CMake/CTest spellings.

- **Prove the test can fail** (`testing.md` §2):

  **Rebuild on BOTH runs, and pick the removal command by where the fix
  lives.** The recipe below got both wrong until 2026-08-12, and each error
  turned the step into a false pass — which is worse than skipping it, because
  the reader concludes the test is sound.

  **The SHAPE is the rule; the build commands are the project's own
  spelling, exactly as the labels and wiring bullets below say of theirs.**
  Remove the fix → **rebuild** → must FAIL → restore → **rebuild** → must
  PASS. The `cmake`/`ctest` lines are one spelling of that, not the rule,
  and a project records its own where a reader will find it. **The rebuild
  is the part that does not translate by itself**: a project whose plain
  build target does not build its tests will run the PREVIOUS binary and
  see a pass — the exact false green this step exists to prevent, reached
  by following it faithfully. Added 2026-09-21 after a C project with a
  Makefile and no `CMakeLists.txt` reported that the natural translation
  of these lines does precisely that. **The `git stash` versus
  `git revert` split below is tool-independent and keeps its force.**

  Fix already **committed** — the usual case here, since this step exists for a
  test written after its fix, inherited with a codebase, or added in review:

  ```bash
  git revert --no-commit <fix-sha>          # remove the fix
  cmake --build build && ctest -R <test>    # must FAIL
  git revert --abort                        # restore it
  cmake --build build && ctest -R <test>    # must PASS
  ```

  Fix still **uncommitted** in the working tree:

  ```bash
  git stash push <path>                     # remove the fix
  cmake --build build && ctest -R <test>    # must FAIL
  git stash pop                             # restore it
  cmake --build build && ctest -R <test>    # must PASS
  ```

  **Never omit the rebuild on the green run.** Without it `ctest` re-runs the
  binary built from the *reverted* tree, so it passes for the wrong reason and
  the pass is indistinguishable from a real one.

  **`git stash` cannot remove a committed fix, and it fails silently.**
  Reproduced 2026-08-12 in a throwaway repo: against a committed change it
  prints `No local changes to save` and **exits 0**, leaving the fix in place —
  so the "must FAIL" run passes and the reader concludes their *test* is
  broken. The paired `git stash pop` then pops an unrelated entry into their
  tree.

  **`git checkout <ref> -- <file>` is still the wrong tool for the uncommitted
  case** — it discards the working-tree version outright with no way back.
  That prohibition is about the stash case and does not apply to the revert
  one.

- **Wiring a feature-conformance test** — one directory per feature
  holding its contract and its test, reachable from `ctest` under the
  project's labels. **How the target is built is the project's choice, and
  the block below is one shape rather than the shape** — a standalone
  executable per feature. A project that compiles its feature tests into
  shared bundles is conforming too, and adding a standalone target there
  duplicates the bundle's libraries at link. **Check how the siblings are
  wired before adding one.**

  ```cmake
  add_executable(test_foo tests/features/foo/test_foo.cpp src/foo.cpp)
  target_link_libraries(test_foo PRIVATE Qt6::Core Qt6::Test)
  add_test(NAME foo_feature COMMAND test_foo)
  set_tests_properties(foo_feature PROPERTIES LABELS "features;fast")
  ```

- **Labels** (`testing.md` §5) — **the vocabulary is a choice each project
  makes, records and holds**, exactly as § Casing is for naming. What this
  standard fixes is that the quick set must be runnable by **one label**,
  whatever it is named, and that the slow and interactive sets must be
  excludable; *which words* name them is local, and the project records
  its choice. So `ctest -L fast` is one project's spelling of that rule
  rather than the rule — a project whose quick set is `quick` conforms,
  and must say so where a CI command or a pre-push hook can bind to it. `fast`, `features`, `integration`, `perf`, `network` is one
  project's set — another live one uses `features`, `fast`, `perf`, `e2e`,
  `audit` and has no `integration` or `network` at all.

  **Read the project's labels before adding one; a guessed label is silently
  wrong.** A GUI-driving test labelled `integration` in a project whose
  exclusion is `-LE 'e2e|perf'` is not excluded — it joins the default suite
  and drives a GUI from a detached pre-push hook. Nothing reports this,
  because the label is valid and simply matches no filter.
- **A failing test explains itself** (`testing.md` §6) — **every
  assertion prints the expected and the received value**, whatever
  framework is in use. Catch2's `REQUIRE(a == b)` and GoogleTest's
  `EXPECT_EQ` do this unaided; an assertion that prints neither value
  needs a message added by hand. **In Qt the equivalent is `QCOMPARE`,
  which prints both values unaided** — reach for it on any equality
  assertion, and do not hand-format what it already does. `QVERIFY2` is
  for an assertion that is NOT a comparison: bare `QVERIFY` prints the
  condition and its location but neither value, so a message is added by
  hand.

  ```cpp
  QCOMPARE(cell.fg, expected);            // prints both values itself
  ```

  Where the assertion is not a comparison:

  ```cpp
  QVERIFY2(cell.fg == expected,
           qPrintable(QString("fg = %1, expected %2")
                      .arg(cell.fg.name(), expected.name())));
  ```
- **A skip** (`testing.md` §7) — **`GTEST_SKIP()` returns only from the
  function it is written in.** Called from a helper, it records a skip and
  the test goes on; a later failure then fails it. So the caller checks
  `::testing::Test::IsSkipped()` and returns. **And a bare `add_test` with no
  `SKIP_REGULAR_EXPRESSION` reports a skip as passed**: a binary whose tests
  all skip exits 0. `gtest_discover_tests` and `gtest_add_tests` set that
  regex, so they report it as skipped. Measured
  2026-09-27 by Ants Terminal on GoogleTest 1.15.2. Refute with a TEST whose
  helper skips and then `EXPECT_TRUE(false)`, run under both wirings.

## What checks this

**A language standard is where the catcher is most often a real tool, and
that makes the empty cells worth stating.** Every tool named below exists
in the build installed on this machine. **Existence is not behaviour**, so
a row claiming a check *decides* a rule says when that was measured; the
rows that do not say so are claims about the check's documented purpose
and have not been run against a case.

| Rule | What catches a breach |
|------|----------------------|
| Version floor — C++20 minimum | **`Partial:`** the compiler. A C++20 construct fails to build under a lower `CMAKE_CXX_STANDARD`, so the floor holds wherever the code actually uses C++20. **Nothing** catches a pin below it carrying no reason: the pin compiles, and the reason is prose |
| Casing — the project's chosen convention | **`Partial:`** `clang-tidy`'s `readability-identifier-naming`, **and only where the project configures it** — the check ships no default convention, so an unconfigured run enforces nothing and reports clean. **Nothing** catches the half that matters, that the choice is recorded and held; a file switching convention mid-way compiles |
| Idioms — `make_unique` / `make_shared`, `noexcept` on moves and swap | `clang-tidy`, by name: `modernize-make-unique`, `modernize-make-shared`, `performance-noexcept-move-constructor`, `performance-noexcept-swap` — all present in the installed build |
| Idioms — `[[nodiscard]]`, `auto`, `std::format` over stringstreams | **`Partial:` and thinner than it looks.** Measured 2026-09-21: `modernize-use-nodiscard` fired on a const member function and **not** on a free factory — which is the half the idiom names, so factory and parser returns are uncaught. `modernize-use-std-print` rewrites `printf`-family calls and returned **nothing** on an `ostringstream` formatting site, so the stringstream half has no catcher at all. `modernize-use-auto` cannot decide "obvious type". **Unqualified, this row previously read as though the tool run settled all three** |
| Idioms — RAII, `std::optional` over sentinels, `std::span` over pointer + length, concepts over SFINAE | **nothing.** No installed check decides any of them — each is a design choice a conforming program makes either way, and `cppcheck` reaches only the leak a missing RAII wrapper eventually causes, never the idiom |
| No `using namespace std;` in a header | `clang-tidy`'s `google-build-using-namespace`. **It does not draw this rule's header-versus-`.cpp` line**, which is the whole distinction — in a `.cpp` the rule calls it a judgement call and the check does not |
| Catch what you can name — by `const&`, by specific type | **`Partial:`** `misc-throw-by-value-catch-by-reference` for the reference half, `bugprone-empty-catch` for a swallowed one. **Nothing** catches `catch (...)` away from a thread or `main` boundary: the construct is legal and the boundary is not something a check can see |
| Do not pessimise — `std::move`, `reserve()`, pass by `const&` | **`Partial:`** `-Wpessimizing-move`, in `-Wall`, decides the whole `std::move`-around-a-call half outright — verified 2026-09-21 in both return and argument position, on two GCC versions. **Nothing** decides the rest: `performance-*` flags some unnecessary copies, but whether a known final size was reserved is not something a check can call a breach |
| Range guards — the narrowing sub-case (`strtod` into a `float`) | `clang-tidy`'s `bugprone-narrowing-conversions` (`cppcoreguidelines-narrowing-conversions` is its alias, **and is reported alongside it only where BOTH names are enabled** — with `cppcoreguidelines-*` alone only the alias is reported, with `bugprone-*` alone only bugprone, so a run selecting one family sees one tag, not two; measured 2026-09-26). Verified 2026-09-21: it fires on an implicit `double`→`float` assignment and is **silent on the conforming form** — magnitude tested against `FLT_MAX`, then a cast — so it distinguishes breach from conformance rather than flagging both. **Stronger than it looks: silent on a C-style `(float)` cast as well as `static_cast`, and it works in C mode too**, so conforming C is not flagged forever for lacking `static_cast` |
| Range guards — the width-dependent sub-case (`strtol` into an `int`) | **nothing.** Verified 2026-09-21: `gcc -Wall -Wextra -Wtype-limits` warns on neither the native build nor the `x86_64-w64-mingw32-gcc` cross-build, where the comparison is provably unreachable; `cppcheck --enable=all` reports nothing. The guard is well-formed code that happens to decide nothing, and **the test suite catches it only if the suite runs on the other target** |
| Range guards — reaching for `errno` on the narrowing case | **nothing.** Rejecting a valid underflowing input is indistinguishable from correct rejection without a test that asserts `"1e-999"` is accepted |
| Tests — the prove-it-can-fail recipe | **nothing.** The recipe is a procedure a person runs, and both runs pass on a correct test and on a test that never exercised the fix. The recipe's own warnings are the only guard |
| Tests — feature wiring, and labels | **nothing.** `ctest` runs whatever is registered; a guessed label is valid and simply matches no filter, which the section says outright is silent |
| A failing test explains itself | **nothing.** A bare `QVERIFY` compiles and passes; only a reader looking at a failure notices it printed the condition and location but neither value — and nothing at all flags an equality assertion written as `QVERIFY` where `QCOMPARE` would have printed both |

## Cold-eyes loop log

Rows live in [`docs/reviews/languages-cpp-loop-log.md`](../../docs/reviews/languages-cpp-loop-log.md).
`documentation.md` § 9.1 owns the form.
