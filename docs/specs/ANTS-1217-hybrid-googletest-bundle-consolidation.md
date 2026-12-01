# ANTS-1217 — Hybrid GoogleTest bundle consolidation

**Theme:** 🧪 Build hygiene
**Status:** shipped in 0.7.80 (2026-05-10), all phases
**Post-ship reconciliation:** the architectural sections below
discuss `-j6` for the workstation preset and `link_pool=2`. The
shipped values are **`-j3`** (workstation preset jobs cap) and
**`link_pool=1`** (in-tree JOB_POOLS). The Phase 6 retune row
documents the change; readers of the architectural body should
substitute the shipped values rather than the design draft.
**Kind:** refactor
**Source:** build-OOM incident on 2026-05-09 (cc1plus over-parallelism on Tumbleweed 7.0.1; earlyoom reaped 64 processes — including the active ants-terminal session and the linker writing `build/ants-terminal`, which left a missing on-disk binary)

## Problem

`tests/features/` grew from ~37 → 141 standalone `add_executable(test_*)` blocks
in 14 days. Each test binary carries its own Qt MOC `_autogen` step and its
own copy of the `src/*.cpp` files it links against — `src/mainwindow.cpp` is
compiled **42 times** today (once for `ants-terminal`, once for each of the
~41 tests that link it). Every Qt-using `cc1plus` peaks at 200–300 MiB
working set; on a default `cmake --build build -j$(nproc)` (16+ jobs on this
host), peak **compile-time** RSS exceeds RAM+swap and earlyoom intervenes.

The OOM is purely a **build-time** problem driven by `cmake --build`'s
parallelism (Ninja runs ~`nproc` cc1plus jobs concurrently, each holding a
copy of the same Qt-bloated translation unit). Test *runtime* — `ctest -j` —
is comparatively cheap and is not the trigger.

The reference for the cure is the sister project **Vestige**
(`/mnt/Games/Scripts/Linux/3D_Engine`): one consolidated GoogleTest
executable with `gtest_discover_tests` registers ~3,200 individual ctest
entries against a single bundle binary. Ants is too large for one bundle
(it would still OOM at link time and slow incremental builds), so we apply
the same idea sliced by subsystem — a **hybrid** between Vestige's single
bundle and the current per-test sprawl.

Phase 0 (applied in this working tree on 2026-05-09, not yet committed)
flips the `ANTS_TESTS` default to `OFF` and adds a Qt PCH on the main exe.
That stops the *daily* OOM but leaves the *tests-on* path equally
vulnerable — and tests need to run. The durable cure is to consolidate
test binaries.

## Non-goals

- Replacing the audit-rule shell harness (`tests/audit_self_test.sh`) — it's
  not C++ and isn't part of the OOM problem.
- Migrating to QTest. GoogleTest is preferred for cross-project consistency
  (sister project Vestige already uses GoogleTest v1.15.2 successfully).
- Unity builds. Documented Qt MOC + anonymous-namespace clashes; reward not
  worth the risk at this scale.
- Mold linker. Has a Ninja-parallelism gotcha (each mold instance is
  multi-threaded; N concurrent links = N² threads). Once consolidated to
  7–9 link targets (count varies with `LUA_FOUND` and
  `ANTS_ENABLE_HELPER_CLI`) the problem ceases to exist; the default
  linker is fine.
- Splitting tests by class (unit vs integration vs e2e). Out of scope for
  this refactor; the existing `features` ctest label stays.

## Architecture

### Source layout: 6 mandatory + 2 conditional STATIC libraries + main exe + test bundles

```
STATIC libraries (each src/*.cpp compiles ONCE across the whole build):

  ants_core_lib     config + debuglog + clipboardguard + remotecontrol +
                    themedstylesheet + globalshortcutsportal +
                    dialogshowtracer + kwinpositiontracker + sessionmanager +
                    ptyhandler + vtstream
  ants_vt_lib       vtparser + terminalgrid + terminalwidget + themes
  ants_chrome_lib   mainwindow + titlebar + coloredtabbar + commandpalette
  ants_claude_lib   claudeintegration + claudeallowlist + claudestatuswidgets +
                    claudetabtracker + claudetranscript + claudeprojects +
                    claudebgtasks + claudebgtasksdialog + claudetasklist +
                    claudetasklistdialog
  ants_audit_lib    auditdialog + auditengine + audithygiene +
                    featurecoverage + auditrulequality
  ants_dialogs_lib  settingsdialog + roadmapdialog + diffviewer + sshdialog +
                    aidialog + aboutdialogs + toggleswitch
  ants_lua_lib      luaengine + pluginmanager      (only if LUA_FOUND)
  ants_helper_lib   antshelper                     (only if ANTS_ENABLE_HELPER_CLI)

Out-of-bundle exception:
  src/antshelpermain.cpp — entry point for the optional `ants-helper` CLI;
  links ants_helper_lib + Qt::Core only. Stays as a small standalone exe
  (~2 TUs, Qt::Core only) since it is conditional and not part of the
  OOM-causing test corpus.

Executables (post-Phase 7):
  ants-terminal     main.cpp + every ants_*_lib + Qt
  ants-helper       antshelpermain.cpp + ants_helper_lib   (conditional)
  test_vt           bundle_main_gui.cpp    + ants_vt_lib + ants_core_lib
  test_chrome       bundle_main_gui.cpp    + ants_chrome_lib + ants_vt_lib +
                                             ants_core_lib
  test_claude       bundle_main_gui.cpp    + ants_claude_lib +
                                             ants_chrome_lib + ants_core_lib
  test_audit        bundle_main_gui.cpp    + ants_audit_lib + ants_core_lib
  test_dialogs      bundle_main_gui.cpp    + ants_dialogs_lib +
                                             ants_chrome_lib + ants_core_lib
  test_lua          bundle_main_gui.cpp    + ants_lua_lib + ants_core_lib
                                                            (only if LUA_FOUND)
  test_core         bundle_main_core.cpp   + Qt::Core
                                              (+ ants_helper_lib if
                                               ANTS_ENABLE_HELPER_CLI)
                    (grep-style audit-rule tests + helper-CLI tests;
                     Qt::Core only, no GUI symbols pulled in)
```

### Effective change

| Metric | Before | After (post-Phase 7) |
|---|---|---|
| Link targets | 142 | 7–9 — exactly: 1 main + 6 mandatory GUI bundles + `test_core`; +1 if `LUA_FOUND` (test_lua); +1 if `ANTS_ENABLE_HELPER_CLI` (ants-helper). Default workstation config (Lua + helper present) → 9. |
| `src/mainwindow.cpp` compile count | 42 | 1 |
| Peak compile RSS (`-j$(nproc)` build with tests) | OOMs > 32 GiB | < 8 GiB target |
| Test *runtime* parallelism (`ctest -j`) | Each entry = one process | Unchanged — `gtest_discover_tests` registers each `TEST()` block as a separate ctest entry; ctest still spawns one bundle process per entry (with `--gtest_filter=Suite.Name`). The bundle binary is ~MB-scale, so the start-up overhead is comparable to today. |
| Per-ctest entries | 141 | ≥141 (`gtest_discover_tests` registers each `TEST()` block, so a current standalone with two logical checks may register two entries) |
| ctest filter syntax | `ctest -R '^test_redraw$'` | `ctest -R 'VtParser\.Redraw'` (Suite.Test names) — see "ctest selection migration" below |
| `ctest -L features` label filter | Works | Works (label propagated via `gtest_discover_tests PROPERTIES LABELS …`) |

### Inside each bundle

Each `tests/features/<dir>/test_*.cpp` migrates from a standalone `int main()`
exit-code-based test into one or more `TEST(SubsystemName, FeatureName)`
blocks. Assertions migrate from `if (bad) { fprintf(stderr,…); return 1; }`
to `EXPECT_*` / `ASSERT_*`. Each migrated TEST block stays runnable in
isolation via `ctest -R <Suite\.Name>` so the "run against pre-fix code to
confirm the test would have caught the bug" workflow from
`tests/features/README.md` still applies.

**Bundle assignment is by subject, not by Qt link surface.** A measurement
of the current corpus (2026-05-09) found 77 of the 141 tests link **no**
`src/*.cpp` files — they're pure grep/structural tests (e.g., `audit_*`
tests grep audit-rule fixtures, `remote_control_*` tests spawn a child
process and check IPC behaviour). These tests still bucket by subject:
`audit_*` → `test_audit`, `remote_control_*` → `test_core`,
`session_*` → `test_core`, etc. The remaining 64 tests link src/ files
directly today and are the primary OOM drivers; they get the largest
benefit from STATIC-library dedup.

The exact per-bundle headcount is determined during Phase 2's
pattern-establishing work (the migration commit lists the moved tests
explicitly). The estimates in the migration table below
(test_vt ~29, test_chrome ~50, …) sum to 141 but are approximate; the
final distribution may shift by a handful as edge cases are bucketed.

**Two bundle-main flavours** to match the GUI / non-GUI split:

`tests/bundle_main_gui.cpp` (used by test_vt, test_chrome, test_claude,
test_audit, test_dialogs, test_lua):

```cpp
#include <gtest/gtest.h>
#include <QApplication>

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
```

`tests/bundle_main_core.cpp` (used by test_core — Qt::Core only):

```cpp
#include <gtest/gtest.h>
#include <QCoreApplication>

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
```

`app.exec()` is **not** called — Ants' tests are pure invariant checks; they
don't need an active event loop. (Tests that legitimately need event-loop
processing can call `QCoreApplication::processEvents()` or use `QSignalSpy`
within their TEST block, same pattern as today.) The two flavours exist
because `QApplication` requires `Qt6::Widgets`, which would defeat the
"no GUI dependencies for grep-style tests" goal of the `test_core` bundle.

**ctest selection migration.** Existing names (`test_redraw`,
`test_frozen_view`, …) become Suite.Test pairs (`VtParser.Redraw`,
`VtParser.FrozenView`, …). Existing `ctest -R '^test_redraw$'`
invocations need to migrate to `ctest -R 'VtParser\.Redraw'` (or the
broader `ctest -R 'Redraw'`). The `-L features` label filter is
preserved untouched. The Phase 2 commit will include a
`tests/features/README.md` update with the new ctest filter snippets.

### CMake skeleton

```cmake
# GoogleTest acquisition: system pkg first, FetchContent fallback.
# Floor of 1.13 — we use APIs from that release (DISCOVERY_MODE PRE_TEST
# first reached its current behaviour there).
find_package(GTest 1.13 QUIET)
if(NOT GTest_FOUND)
    include(FetchContent)
    FetchContent_Declare(googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.15.2)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()
include(GoogleTest)

# Cap concurrent compile + link invocations (Ninja only; harmless under
# Make). Belt-and-suspenders: even after the STATIC-library refactor
# bounds the TU count, the JOB_POOLS cap ensures `cmake --build --parallel`
# (or `ninja -j$(nproc)`) cannot oversubscribe a Qt-bloated cc1plus and
# OOM the host. Sized to leave 2 cores' headroom for the OS.
include(ProcessorCount)
ProcessorCount(_ANTS_NPROC)
if(_ANTS_NPROC LESS 4)
    set(_ANTS_COMPILE_CAP ${_ANTS_NPROC})
else()
    math(EXPR _ANTS_COMPILE_CAP "${_ANTS_NPROC} - 2")
endif()
set_property(GLOBAL APPEND PROPERTY JOB_POOLS
    compile_pool=${_ANTS_COMPILE_CAP}
    link_pool=2)
set(CMAKE_JOB_POOL_COMPILE compile_pool)
set(CMAKE_JOB_POOL_LINK    link_pool)

# Shared INTERFACE target carrying the warning + hardening flag set so
# every consumer (libs + main exe + test bundles) compiles with the
# identical flags that PCH REUSE_FROM requires.
add_library(ants_warnings INTERFACE)
target_compile_options(ants_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Wformat=2 -Wshadow=local -Wnull-dereference)

# Source libraries
add_library(ants_core_lib   STATIC src/config.cpp src/debuglog.cpp …)
target_link_libraries(ants_core_lib
    PUBLIC  Qt6::Core Qt6::Gui Qt6::Widgets
    PRIVATE ants_warnings)
target_include_directories(ants_core_lib PUBLIC src)

# (… 5 more ants_*_lib blocks; ants_lua_lib + ants_helper_lib gated …)

# Main exe
add_executable(ants-terminal src/main.cpp)
target_link_libraries(ants-terminal PRIVATE
    ants_core_lib ants_vt_lib ants_chrome_lib ants_claude_lib
    ants_audit_lib ants_dialogs_lib ants_warnings
    $<$<BOOL:${LUA_FOUND}>:ants_lua_lib>)
target_precompile_headers(ants-terminal PRIVATE
    <QtCore/QtCore> <QtGui/QtGui> <QtWidgets/QtWidgets>)

# Test bundles (only when ANTS_TESTS=ON)
if(ANTS_TESTS)
    # GUI-flavoured bundles share the PCH from ants-terminal because they
    # link Qt6::Widgets and inherit the same INTERFACE flags.
    function(ants_add_gui_bundle name)
        cmake_parse_arguments(B "" "" "LIBS;SOURCES" ${ARGN})
        add_executable(${name} tests/bundle_main_gui.cpp ${B_SOURCES})
        # Qt6::Widgets is reached transitively via PUBLIC link from each
        # ants_*_lib; no need to re-list it here.
        target_link_libraries(${name} PRIVATE
            ${B_LIBS} ants_warnings GTest::gtest)
        target_precompile_headers(${name} REUSE_FROM ants-terminal)
        gtest_discover_tests(${name}
            DISCOVERY_MODE PRE_TEST
            PROPERTIES LABELS "features;fast" TIMEOUT 10)
    endfunction()

    # Core-only bundle (test_core) cannot REUSE_FROM ants-terminal because
    # it does not link Qt6::Widgets and would inherit different INTERFACE
    # flags. It compiles fast enough on its own that an independent PCH
    # (or none) is fine.
    function(ants_add_core_bundle name)
        cmake_parse_arguments(B "" "" "LIBS;SOURCES" ${ARGN})
        add_executable(${name} tests/bundle_main_core.cpp ${B_SOURCES})
        # Qt6::Core is needed even when B_LIBS is empty (test_core with
        # ANTS_ENABLE_HELPER_CLI=OFF), so it is listed explicitly.
        target_link_libraries(${name} PRIVATE
            ${B_LIBS} ants_warnings GTest::gtest Qt6::Core)
        gtest_discover_tests(${name}
            DISCOVERY_MODE PRE_TEST
            PROPERTIES LABELS "features;fast" TIMEOUT 10)
    endfunction()

    ants_add_gui_bundle(test_vt
        LIBS    ants_vt_lib ants_core_lib
        SOURCES tests/features/scrollback_redraw/test_redraw.cpp
                tests/features/scrollback_frozen_view/test_frozen_view.cpp
                # … 27 more)
    # (… test_chrome, test_claude, test_audit, test_dialogs declarations …)

    if(LUA_FOUND)
        ants_add_gui_bundle(test_lua
            LIBS    ants_lua_lib ants_core_lib
            SOURCES tests/features/lua_sandbox_hardening/test_lua_sandbox_hardening.cpp
                    tests/features/plugin_manifest_safety/test_plugin_manifest_safety.cpp)
    endif()

    # test_core: subject = core infrastructure (IPC, session, PTY,
    # threading, audit-shell harness wrappers, helper CLI). Qt::Core only;
    # no GUI symbols. Final test list determined during Phase 6.
    ants_add_core_bundle(test_core
        LIBS    $<$<BOOL:${ANTS_ENABLE_HELPER_CLI}>:ants_helper_lib>
        SOURCES tests/features/remote_control_ls/test_remote_control_ls.cpp
                tests/features/session_persistence_default/test_session_persistence_default.cpp
                tests/features/pty_closefrom/test_pty_closefrom.cpp
                # … remaining core-infra tests …
                $<$<BOOL:${ANTS_ENABLE_HELPER_CLI}>:tests/features/local_subagent_framework/test_local_subagent_framework.cpp>)
endif()
```

`ants_warnings` (an `INTERFACE` library carrying the warning + hardening
flag set) is the single source of truth. Every consumer — libs, main exe,
test bundles — links it `PRIVATE`, so PCH `REUSE_FROM` always sees
identical compile flags between source (ants-terminal) and reusing
targets (the GUI bundles). REUSE_FROM is intentionally not used for
`test_core` because its non-Widgets link interface diverges.

## Build-time guardrails (belt-and-suspenders)

The architectural fix above removes the *cause* of the OOM (too many
concurrent Qt-bloated cc1plus processes). But because the consequences of
a future regression are catastrophic for the user (full system freeze,
lost work, missing binary on disk), we also ship guardrails that bound
the worst case even if the cause re-emerges.

Three layers, ordered from in-tree-automatic to opt-in:

1. **In-tree CMake `JOB_POOLS` cap** (always on; no user action). See
   the `compile_pool` / `link_pool` block in the CMake skeleton above.
   `compile_pool` is sized at `nproc - 2` (or `nproc` on hosts with
   fewer than 4 cores). Effect (Ninja only — Make uses `-j` directly):
   even if a user runs `ninja -C build -j$(nproc)` or `cmake --build
   build --parallel`, the pool caps the actual concurrency. On a
   16-core host: at most 14 concurrent compiles + 2 concurrent links.
   Worst-case RSS on a Qt build with 200–300 MiB per cc1plus stays
   well below 32 GiB. This layer is invisible to the user — no new
   flags to remember.

2. **`CMakePresets.json` workstation preset** (opt-in via `cmake
   --preset=workstation`). Ships a sane default `-j6` for users on
   constrained hardware. Optional; advanced users can still pass `-j`
   explicitly to override.

3. **`tools/safe-build.sh` wrapper** (opt-in last-resort backstop).
   Wraps `cmake --build` in a memory-bounded systemd
   user scope so the kernel kills the build (not the running session)
   if the cap is exceeded:

   ```bash
   #!/usr/bin/env bash
   exec systemd-run --user --scope --quiet \
       -p MemoryMax=24G -p MemorySwapMax=8G \
       cmake --build "${1:-build}" "${@:2}"
   ```

   Use it as `tools/safe-build.sh build -j$(nproc)` when paranoid.
   Documented in CLAUDE.md but not invoked by CI or the build's
   default path; the in-tree pool cap should make it unnecessary.

Layer 1 is mandatory and ships in Phase 1 alongside the STATIC-library
refactor. Layers 2 and 3 ship in Phase 7 with the rest of the
documentation work.

### Additional build optimizations (sign-off 2026-05-10)

Independent of the OOM cure, three further optimizations ship in Phase 1
because they compound the resource savings at near-zero risk:

1. **ccache as `CMAKE_CXX_COMPILER_LAUNCHER`** — `/usr/bin/ccache` is
   already installed on the workstation. With `CCACHE_BASEDIR` set to
   the source root, cache hits cross multiple `build*/` trees. Effect:
   re-configuring or switching branches no longer recompiles
   already-seen translation units; cc1plus is not invoked at all on a
   cache hit, which means **zero RSS** during the cached portion of a
   build. CI runners are stateless so they don't benefit, but the
   workstation rebuild loop does.

   ```cmake
   find_program(CCACHE_PROGRAM ccache)
   if(CCACHE_PROGRAM)
       set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
       set(CMAKE_C_COMPILER_LAUNCHER   ${CCACHE_PROGRAM})
   endif()
   ```

2. **`CMAKE_OPTIMIZE_DEPENDENCIES=ON`** — when an internal STATIC
   library's interface (its public headers) didn't change, CMake
   skips re-linking dependents. Requires CMake ≥ 3.19; we mandate
   3.20 already and the workstation is on 4.2.3.

3. **`-gsplit-dwarf` for Debug builds** — writes per-TU debug info to
   `.dwo` files instead of embedding into `.o`. The linker no longer
   has to read+relocate hundreds of MiB of debug strings, cutting
   linker peak RSS by 30–50%. Release builds keep the standard
   format. Pair with `-Wl,--gdb-index` if interactive gdb startup
   speed matters; not required for the OOM cure.

   ```cmake
   target_compile_options(ants_warnings INTERFACE
       $<$<CONFIG:Debug>:-gsplit-dwarf>)
   ```

Phase 2 layers on:

4. **`-O0 -g1` for test bundles** — tests are pure invariant checks;
   optimisation only adds compile cost. cc1plus uses ~50% less RSS at
   `-O0` than `-O2`. `-g1` (line tables only) drops local-variable
   debug info that adds nothing to test failure diagnostics.
5. **gtest header in test-bundle PCH** — `tests/bundle_main_gui.cpp`
   and `bundle_main_core.cpp` already include `<gtest/gtest.h>`;
   adding it to the bundle's PCH means every migrated `test_*.cpp`
   gets it precompiled.
6. **AUTOMOC scoped per-target** — leave `CMAKE_AUTOMOC` off globally
   and enable it only on libs/targets that contain QObject classes
   (the libs do; the test bundle main does not). Saves a few
   per-target `moc` invocations.

Phase 7 documents the AI/CI side:

7. **Token-frugal build invocations** in CLAUDE.md — `cmake --build
   build -j6 --quiet 2>&1 | tail -20` patterns so an AI assistant
   reading build output does not ingest 10k lines on every rebuild.

**Why not just `-j6` everywhere?** Because for users on a 32-thread
EPYC desktop, `-j6` leaves performance on the table. Layer 1's
`nproc - 2` heuristic scales: 6 jobs on a 8-thread laptop, 30 jobs on
a 32-thread workstation. The cap is tight enough to prevent OOM but
loose enough that builds still benefit from parallelism. Users who
*want* `-j6` can use Layer 2's preset.

**Why not `MemoryMax=` only?** Because a kernel-OOM kill mid-link
still loses the on-disk binary (the linker dies between `open()` and
`close()`, leaving a zero-byte file). Layer 1 is preferred because it
prevents the kill from happening at all; Layer 3 is only the
last-resort backstop.

## Migration plan

Incremental per-subsystem migration, every step bisectable. Each phase is
one or more focused commits. The default `ANTS_TESTS=OFF` brake stays in
place until **Phase 7** when it flips back to `ON`.

**Important Phase 1 caveat.** During Phase 1 the standalone tests still
list `src/*.cpp` directly (`add_executable(test_x tests/.../test.cpp
src/foo.cpp src/bar.cpp …)`). The new STATIC libraries also contain those
sources. CMake compiles each .cpp twice — once for the lib, once per
standalone. Phase 1 therefore reduces the *main exe* compile cost (one
TU set, shared with future bundles) but does **not** reduce per-test
compile cost. The OOM danger of `cmake --build build -j$(nproc)` with
`ANTS_TESTS=ON` persists until standalones are migrated in Phases 2–6.
Phase 1's win is structural ("ants-terminal builds via libs") and
prerequisite for all later phases — it is not itself an OOM mitigation.
Daily incremental builds with `ANTS_TESTS=OFF` (Phase 0 default) remain
safe throughout.

| Phase | Scope | Verification gate |
|---|---|---|
| **0** ✅ | `ANTS_TESTS=OFF` default + PCH on main exe (applied in working tree on 2026-05-09; commit pending) | `cmake --build build` builds main exe only |
| **1** | Refactor `src/*.cpp` into 6 mandatory + 2 conditional STATIC libraries; `ants-terminal` links them; `ants-helper` (if enabled) links `ants_helper_lib`. **Adds guardrail Layer 1** (`compile_pool` + `link_pool` `JOB_POOLS` block). **No test changes.** | `cmake -B build -DANTS_TESTS=ON && cmake --build build -j6` succeeds; all 141 standalones still link; `ctest` reports same count and all pass; main-exe peak RSS recorded; `ninja -C build -d explain` confirms compile/link pool assignments |
| **2** | GoogleTest plumbing (`find_package(GTest 1.13 …)` + FetchContent fallback + `ants_warnings` INTERFACE). Add `tests/bundle_main_gui.cpp` + `tests/bundle_main_core.cpp`. Add `test_vt` bundle. Migrate ~29 vt-related test_*.cpp → `TEST(VtParser, …)` / `TEST(TerminalGrid, …)` blocks. **Delete the per-test add_executable for migrated tests in same commit.** Update `tests/features/README.md` with the new ctest filter syntax. | `ctest -N \| grep -E 'VtParser\\.\|TerminalGrid\\.'` shows ≥29 entries (each `TEST()` block one entry; counts may rise above original 29 where a standalone had two logical checks), all pass; old `test_*` standalone targets removed for vt subsystem |
| **3** ✅ | `test_chrome` (~50 tests, the largest). Migrated 42 chrome-subject standalones (mainwindow + titlebar + coloredtabbar + commandpalette and everything bolted onto them — status bar, menu, focus mgmt, quake mode, portal integration, paste pipeline, review-changes UI). Bundle links `ants_chrome_lib + ants_vt_lib + ants_core_lib + ants_claude_lib + ants_dialogs_lib + ants_audit_lib (+ ants_lua_lib if LUA_FOUND)` because `mainwindow.cpp` cross-references `ClaudeIntegration` / `SshBookmark` / `ClaudeStatusBarController` / `ClaudeProjectsDialog`. 42 standalone `add_executable` blocks deleted; bundle expands to 77 ctest entries via `gtest_discover_tests`. Total feature-test count: 238 (was 203 post-Phase-2; +77 bundle entries, −42 standalones). | All 238 features tests pass; 42 standalone targets removed; bundle binary 5.0 MB |
| **4** ✅ | `test_claude` (~25 tests). Migrated 19 claude-subject standalones (claude_status_bar / claude_status_bar_per_tab / claude_plan_mode_detection / claude_tab_status_indicator / claude_transcript_robustness / allowlist_add / allowlist_perms_postcommit / ssh_dash_host_rejected / ssh_extra_args_sanitize / shellutils_whitelist / ai_insert_command_sanitize / claude_git_context_hook / ai_context_redaction / ssh_control_master / claude_bg_tasks_button / claude_state_dot_palette / claude_statusbar_extraction / claude_task_list / claude_session_freshness). Bundle reuses test_chrome's lib set (`ants_chrome + vt + core + claude + dialogs + audit + lua_lib`) because mainwindow.cpp cross-references chrome/claude/dialogs/audit/lua. Bundle expands to 45 ctest entries via `gtest_discover_tests`. Total feature-test count: 264 (was 238 post-Phase-3; +45 new bundle entries, −19 standalones). | All 264 features tests pass; 19 standalone targets removed |
| **4-followup** | Static-lib link cycle exposed by `mainwindow.cpp` cross-refs (chrome ↔ claude ↔ dialogs). Wrapped each bundle's `${B_LIBS}` in `-Wl,--start-group` / `-Wl,--end-group` inside `ants_add_gui_bundle`, so GNU ld re-scans the small archive set until all symbols resolve. test_chrome was incidentally working before this; the start-group fix is durable. | All bundles relink cleanly |
| **5** ✅ | `test_audit` (~15 tests). Migrated 11 audit-subject standalones (audit_command_rule_trust / audit_dedup_96bit / audit_engine_extraction / audit_hygiene / audit_incremental_output_drain / audit_path_traversal / audit_per_tool_timeout / audit_regex_dos_watchdog / audit_rule_quality / audit_sarif_suppressions / audit_tool_crash_distinct). Bundle links `ants_audit_lib + ants_core_lib`; `ants_audit_lib` already covers auditengine.cpp / audithygiene.cpp / auditrulequality.cpp, so the bundle resolves the live-API consumers (engine_extraction / hygiene / rule_quality / command_rule_trust) plus all source-grep-only consumers. Suite name `AuditHygieneFeature` chosen for `audit_hygiene` to avoid collision with `namespace AuditHygiene` in audithygiene.h. Bundle expands to 28 ctest entries via `gtest_discover_tests` (3 + 1 + 1 + 11 + 1 + 2 + 1 + 1 + 5 + 1 + 1). Total feature-test count: 281 (was 264 post-Phase-4; +28 new bundle entries, −11 standalones). | All 281 features tests pass; 11 standalone targets removed; bundle binary ~5 MB |
| **6** ✅ | Three bundles + 1 follow-on, draining the standalones to zero. **`test_dialogs`** — 11 dialog-subject tests (5 settings_*, 4 roadmap_*, diffviewer_extraction, remote_control_roadmap_query). Lib set mirrors test_chrome / test_claude (`ants_chrome + vt + core + claude + dialogs + audit + lua_lib`) because mainwindow.cpp cross-references everything; --start-group resolves the cycle. **`test_lua`** (gated `LUA_FOUND`) — 2 tests (lua_sandbox_hardening drives the live LuaEngine API; plugin_manifest_safety is source-grep). Bundle: `ants_lua_lib + ants_core_lib`. **`test_core`** — 28 Qt::Core-only tests via `ants_add_core_bundle` (session_*, pty_*, threaded_*, remote_control_* (8), config_* (2), debuglog_perms, persistence_post_rename_chmod, concurrent_writer_lock, secureio_configbackup_split, flatpak/flathub_* (3), image_bomb_png_header_peek, local_subagent_framework). Links `ants_core_lib` (transitive Widgets is unused at runtime); local_subagent_framework's antshelper.cpp is gated `$<NOT:HELPER_CLI>` so it compiles into the bundle when the helper-CLI is OFF and links via ants_helper_lib otherwise. **`test_audit` follow-on** — feature_coverage moved into test_audit (its impl `featurecoverage.cpp` lives in `ants_audit_lib`, so the bucketing was overdue). config_reload_loop_safety's CWD-relative `readFile("src/...")` calls were converted to absolute compile-definition paths because gtest_discover_tests has no per-test WORKING_DIRECTORY in PRE_TEST mode. All 41 standalones removed (test_session_persistence_default, test_image_bomb_png_header_peek, test_threaded_ptywrite_gating, test_threaded_resize_synchronous, test_pty_closefrom, test_pty_write_eagain_queue, test_session_sha256_checksum, test_session_qcompress_length_guard, test_session_cell_loop_stream_status, test_persistence_post_rename_chmod, test_concurrent_writer_lock, test_secureio_configbackup_split, test_settings_dependency_gating, test_settings_profile_cancel_rollback, test_settings_restore_defaults, test_plugin_manifest_safety, test_roadmap_viewer, test_roadmap_viewer_tabs, test_roadmap_viewer_archive, test_diffviewer_extraction, test_roadmap_kind_facets, test_remote_control_roadmap_query, test_remote_control_tab_list, test_local_subagent_framework, test_settings_parse_failure_mirror, test_flatpak_host_shell, test_flatpak_lua_module, test_flathub_manifest_transform, test_feature_coverage, test_remote_control_ls, test_remote_control_send_text, test_remote_control_opt_in, test_config_parse_failure, test_config_reload_loop_safety, test_remote_control_new_tab, test_remote_control_select_window, test_remote_control_set_title, test_remote_control_get_text, test_remote_control_launch, test_debuglog_perms, test_settings_dialog_config_reload, and test_lua_sandbox_hardening). Total feature-test count unchanged at **281** (was 281 post-Phase-5; +42 new bundle entries, −42 standalones).<br>**JOB_POOLS retune (2026-05-10 stutter reports, two iterations)**: `compile_pool` heuristic dropped from `nproc-2` (Phase 1) to `max(2, nproc/2)` (first retune) and finally to `max(2, nproc/4)` (second retune the same day, because `nproc/2` still pegged enough cores to starve the desktop session). `link_pool` dropped from 2 → 1. On a 12-core box: compile cap 10 → 6 → 3, link cap 2 → 1. The current heuristic leaves 9+ cores free for the OS / desktop / running terminal during a build. | All 281 features tests pass; 41 standalone targets removed; one shell-script test (`claude_git_context_script`) remains as a non-C++ entry. |
| **7** ✅ | Flipped `ANTS_TESTS` default `OFF` → `ON` (CMakeLists.txt rationale block rewritten — the per-test add_executable sprawl that forced OFF was drained by Phases 2–6). Dropped `-DANTS_TESTS=ON` from `.github/workflows/ci.yml` (Release configure + ASan configure). Shipped `CMakePresets.json` with three presets (`default`, `workstation`, `debug`); `workstation` is hard-capped at `-j6` for 8–16 GiB hardware via `buildPresets[].jobs`; `debug` wires `ASAN_OPTIONS` / `UBSAN_OPTIONS` into its testPreset env. Shipped `tools/safe-build.sh` wrapping `cmake --build` in a `systemd-run --user --scope` with `MemoryMax=24G` + `MemorySwapMax=8G` (Layer 3). Documented presets + safe-build.sh in CLAUDE.md (`### CMake presets` and `### Last-resort backstop` subsections under Build & test) and README.md (`#### Constrained hardware: workstation preset` and `#### Last-resort: memory-bounded build` under Compile). | `cmake -B build && cmake --build build` (no `-DANTS_TESTS=ON`) succeeds; all 281 ctests green; `cmake --preset=workstation` configures into `build-workstation/`; `tools/safe-build.sh` exec's systemd-run when available, falls back to plain `cmake --build` otherwise. |

### Per-phase verification commands

```bash
# Count parity (must match before/after migration of a phase)
ctest --test-dir build -N | grep -c '^ *Test #' > /tmp/before_count
# … apply migration …
ctest --test-dir build -N | grep -c '^ *Test #' > /tmp/after_count
diff /tmp/before_count /tmp/after_count  # must be empty (or after_count
                                         # ≥ before_count if a standalone
                                         # had two logical checks)

# Peak RSS check (configure first with ANTS_TESTS=ON, then time the
# build phase only — `-D…` is a configure flag, not a `cmake --build` flag).
cmake -B build -DANTS_TESTS=ON
/usr/bin/time -v cmake --build build -j6 2>&1 | \
    grep "Maximum resident set size"

# Pre-fix regression confirmation (per tests/features/README.md)
git checkout <pre-fix-sha> -- src/<relevant.cpp>
ctest --test-dir build -R <feature-name>  # must FAIL
git checkout HEAD -- src/<relevant.cpp>
ctest --test-dir build -R <feature-name>  # must PASS
```

## Risks & mitigations

| Risk | Mitigation |
|---|---|
| **Static-init ordering** — tests in a bundle share QApplication. If any test relies on `qApp` being null at TEST entry → that test fails | Wrap in a gtest fixture `class FreshAppFixture : public ::testing::Test { … };` (not built) that handles app-state assumptions explicitly. Inventory at migration time; expected count: 0–2 tests. |
| **Source-grep tests with hardcoded paths** — some tests use `SRC_MAINWINDOW_PATH` baked in via `target_compile_definitions` | Move the `target_compile_definitions` from the per-test target to the bundle target. Each affected test_*.cpp keeps its `#ifdef SRC_MAINWINDOW_PATH` guard. |
| **Tests that mutate environment variables** — `qputenv`/`qunsetenv` calls leak across TEST cases in same process | Add a base fixture `EnvIsolationFixture` (not built) that snapshots/restores the env on `SetUp`/`TearDown`. Tests opt in via inheritance. |
| **FetchContent network access at configure time** | `find_package(GTest 1.13 QUIET)` is tried first — Tumbleweed's `gtest-devel` and Ubuntu's `libgtest-dev` both satisfy it, no network. FetchContent only fires on hosts without a system GoogleTest, and CMake caches the download in `<build>/_deps/googletest-src/` so re-configure is offline. CI workflow files explicitly install `libgtest-dev` so the FetchContent path is never taken in CI. |
| **GoogleTest version too old on system pkg** — Ubuntu 22.04 ships gtest 1.11; Ubuntu 24.04 ships 1.14. We pin a 1.13 floor for `DISCOVERY_MODE PRE_TEST` semantics | `find_package(GTest 1.13 QUIET)` returns `GTest_FOUND=FALSE` on too-old system pkgs, FetchContent fallback fetches v1.15.2. CI uses `ubuntu-24.04` (gtest 1.14) which satisfies the floor. Workstation users on Tumbleweed get the rolling release (≥1.15 today). |
| **`TEST(Suite, Name)` collisions across files in the same bundle** — two test files inside `test_vt` both writing `TEST(VtParser, BasicCsi)` link cleanly (gtest disambiguates registration symbols by file/line) but produce two ctest entries with identical Suite.Test names, indistinguishable to `ctest -R` and dropped by `gtest_discover_tests`'s set-uniquification | Suite-naming convention in `tests/features/README.md`: each subdir owns a unique Suite name derived from the directory (`scrollback_redraw` → `ScrollbackRedraw`); within a Suite, the Name is the assertion topic. Phase 2's commit establishes the convention; later phases follow it mechanically. CI grep for duplicate `TEST(Suite, Name)` lines per bundle catches drift. |
| **PCH `REUSE_FROM` flag drift** — GUI bundles need identical compile flags to ants-terminal (REUSE_FROM is intentionally not used by `test_core`) | Factor warning + hardening flag set into the `ants_warnings` `add_library(INTERFACE)` target shown in the skeleton and `target_link_libraries(... PRIVATE ants_warnings)` everywhere. Single source of truth; flag drift breaks loudly at PCH-validation time. |
| **A test legitimately needs process isolation** (signal handlers, abort, exit) | gtest convention `_DeathTest` suffix → forks per assertion. If even that fails, demote that test to a single-test bundle (extra add_executable, but only for the genuinely-isolated cases). Audit for these during Phase 2's pattern-establishing work. |
| **A test needs a non-offscreen Qt platform** (e.g. an X11-specific test) | `qputenv("QT_QPA_PLATFORM", "offscreen")` runs *before* `QApplication` construction in `bundle_main_gui.cpp`. Tests that need otherwise can't override post-hoc. Mitigation: any such test stays as a standalone `add_executable` exception (not migrated into a bundle). Sweep for these during Phase 2 — expected count: 0 based on current test corpus (all existing tests pass `QT_QPA_PLATFORM=offscreen` per `tests/features/README.md`). |
| **Phase 1 standalones still OOM during migration** | `ANTS_TESTS=OFF` default means daily `cmake --build build` is safe; tests-on builds during this period are protected by the Phase 1 `compile_pool` cap (Layer 1 of the guardrails — no manual `-j` flag needed). |
| **A migrated test passes when it shouldn't** (false-pass on broken code) | Per-phase verification gate forces re-running the regression-confirmation workflow from `tests/features/README.md` before merging the phase commit. |

## Sequencing notes

- **Phase 1 first, alone** — refactoring src/ into STATIC libs is independent
  of any test work and gives an immediate compile-time win for the main exe.
  If Phase 1 lands cleanly, we can pause before Phase 2 if other priorities
  intervene; the system is in a strictly improved state.
- **Phase 2 establishes the pattern** — the first bundle migration sets the
  template for the remaining 5. Spend extra care here (PR review, examples,
  documentation) so Phases 3–6 are mechanical replications.
- **Phase 3 is largest** (`test_chrome`, ~50 tests) — schedule when
  reviewer attention is available; consider splitting into 3a/3b if review
  bandwidth is tight.

## Acceptance criteria

- [x] All 141 logical test cases from pre-refactor still pass post-refactor
      (per-phase count parity gate; ctest entry count may rise where a
      standalone had two logical checks split into two `TEST()` blocks).
      Final count: 281 ctest entries across 7 GUI bundles + `test_core` +
      audit-rule shell harness; all green.
- [x] No test was silently dropped (Phases 2–6 commit messages record the
      before/after Suite.Test list).
- [x] After Phase 7: `cmake -B build && cmake --build build` (no
      `-DANTS_TESTS` argument) completes without OOM on the 32 GiB
      workstation, producing both the main exe and the test bundles
      (default flipped to `ON`).
- [x] Build instructions in CLAUDE.md and README.md reflect the new default
      (`cmake -G Ninja -B build && cmake --build build` — tests on by default;
      `-DANTS_TESTS=OFF` documented as the opt-out).
- [x] `tests/features/README.md` updated to describe (a) the bundle
      pattern (table at "Bundles (ANTS-1217)"), (b) the Suite-name
      convention ("Suite-name convention" subsection), (c) the new
      `ctest -R 'Suite\.Name'` filter syntax ("ctest filter syntax"
      subsection), (d) the pre-fix regression-confirmation workflow
      under bundles ("Authoring a new feature test" step 6).
- [x] CI workflow files no longer pass explicit `-DANTS_TESTS=ON`
      (`.github/workflows/ci.yml` lines 40, 132 stripped).
- [x] CI installs `libgtest-dev` so the FetchContent path is not taken
      (Tumbleweed/openSUSE workstations get the same offline-configure
      benefit by installing `gtest-devel`).
- [x] In-tree CMake `JOB_POOLS` `compile_pool` cap (Phase 1) verified
      via `ninja -C build -d explain` showing pool assignment.
- [x] Vestige's pattern (one `gtest_discover_tests` per bundle) mirrored
      for the GUI bundles; `test_core` follows the same pattern with a
      Qt::Core-only main.
- [x] `CMakePresets.json` ships `default` / `workstation` (`-j6`) /
      `debug` (ASan/UBSan) presets.
- [x] `tools/safe-build.sh` wraps `cmake --build` in
      `systemd-run --user --scope -p MemoryMax=24G -p MemorySwapMax=8G`
      with a graceful fall-through when systemd-run is unavailable.

## References

- [GoogleTest CMake module — current docs](https://cmake.org/cmake/help/latest/module/GoogleTest.html)
- [add_library — STATIC vs OBJECT](https://cmake.org/cmake/help/latest/command/add_library.html)
- [target_precompile_headers — REUSE_FROM](https://cmake.org/cmake/help/latest/command/target_precompile_headers.html)
- [JOB_POOLS — link parallelism cap](https://cmake.org/cmake/help/latest/prop_gbl/JOB_POOLS.html)
- [Modern CMake — GoogleTest chapter](https://cliutils.gitlab.io/modern-cmake/chapters/testing/googletest.html)
- [QApplication + GoogleTest canonical pattern (Qt Forum)](https://forum.qt.io/topic/84229/is-there-a-canonical-way-to-set-up-qapplication-and-google-test-together)
- [Build OOM mitigations (QuarticCat)](https://blog.quarticcat.com/posts/no-more-oom/)
- [mold + Ninja parallelism gotcha](https://github.com/rui314/mold/discussions/1207)
- [CMAKE_UNITY_BUILD + Qt MOC pitfalls](https://discourse.cmake.org/t/cmake-unity-build-and-compiled-qml-files-anonymous-namespace-collisions/5471)
- [`gtest_discover_tests` DISCOVERY_MODE PRE_TEST](https://discourse.cmake.org/t/default-value-for-new-discovery-mode-option-for-gtest-discover-tests/1422)
- Vestige reference impl: `/mnt/Games/Scripts/Linux/3D_Engine/tests/CMakeLists.txt`
- `tests/features/README.md` — feature-conformance test workflow this preserves
