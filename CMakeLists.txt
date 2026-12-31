cmake_minimum_required(VERSION 3.20)
project(ants-terminal VERSION 0.7.118 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Single source of truth for the application version: bump it in PROJECT() above.
# A generated header, not a compile definition: a definition changes every
# compile command, so a bump rebuilt the whole tree (ANTS-6329). configure_file
# leaves the file alone when the text is unchanged.
configure_file(src/antsversion.h.in ${CMAKE_BINARY_DIR}/generated/antsversion.h @ONLY)
include_directories(${CMAKE_BINARY_DIR}/generated)

# ---------------------------------------------------------------------------
# Build metadata for Help → About + MCP server identity
# (ANTS-1222 + ANTS-1394 + ANTS-3582 value/header decouple)
# ---------------------------------------------------------------------------
# Build-time bake: date, time (HH:MM), build type, short git SHA. Surfaced
# via src/build_info.h (Help → About build line, and the MCP session_orient /
# serverInfo stamp). The compiler ID/version is detected at COMPILE time
# inside aboutdialogs.cpp via __GNUC__ / __clang_major__, so no CMake
# plumbing for that.
#
# ANTS-3582 — decouple the VALUES from the header. src/build_info.h is a
# STABLE hand-written header of `extern const char ANTS_BUILD_*[]`
# declarations (committed, never regenerated); the DEFINITIONS live in a
# generated build_info_values.cpp compiled into ants_mcpcore_lib. Previously
# build_info.h was itself generated (macro #defines), so the build minute
# lived in the preprocessed form ccache hashes — and every cross-minute
# rebuild recompiled the two ~1 MB consumers (remotecontrol.cpp,
# claudeintegration.cpp) that stamp the minute into serverInfo, a ~1-2 min
# tax on the inner edit-build loop. With the values in a separate TU, a
# per-build change recompiles ONLY build_info_values.o.
#
# The load-bearing wiring (see the ANTS-3582 post-mortem for the two dead
# ends): a per-build refresh must NOT flow through a target-level
# add_dependencies on an always-run custom target — that propagates "always
# dirty" and forces a FULL rebuild. Instead:
#   * ants_build_info_stamp (ALL) touches a stamp file every build;
#   * a FILE-level add_custom_command(OUTPUT build_info_values.cpp DEPENDS
#     <stamp>) re-runs the generator every build, but configure_file's
#     copy_if_different keeps the .cpp mtime stable unless a value changed;
#   * Ninja `restat` on the custom command then prunes the downstream, so
#     only build_info_values.o rebuilds — nothing else is dragged in.
# Default build type if not specified
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated")
set(ANTS_BUILD_INFO_VALUES_CPP "${CMAKE_BINARY_DIR}/generated/build_info_values.cpp")
set(ANTS_BUILD_INFO_STAMP "${CMAKE_BINARY_DIR}/generated/build_info_values.stamp")

# Phony always-run trigger: a custom target is always considered dirty by
# Ninja, so this touches the stamp on every build.
add_custom_target(ants_build_info_stamp ALL
    COMMAND ${CMAKE_COMMAND} -E touch "${ANTS_BUILD_INFO_STAMP}"
    BYPRODUCTS "${ANTS_BUILD_INFO_STAMP}"
    COMMENT "Stamping build_info regeneration trigger (ANTS-3582)"
    VERBATIM)

# File-level edge: build_info_values.cpp depends on the always-touched stamp,
# so the generator re-runs every build; copy_if_different keeps its mtime
# stable unless a value changed. NO add_dependencies — the mtime-stable file
# edge is the whole point (a target-level dep would force a full rebuild).
add_custom_command(
    OUTPUT "${ANTS_BUILD_INFO_VALUES_CPP}"
    COMMAND ${CMAKE_COMMAND}
        -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
        -DOUTPUT_FILE=${ANTS_BUILD_INFO_VALUES_CPP}
        -DTEMPLATE_FILE=${CMAKE_SOURCE_DIR}/cmake/build_info_values.cpp.in
        -DANTS_BUILD_TYPE=${CMAKE_BUILD_TYPE}
        -P ${CMAKE_SOURCE_DIR}/cmake/GenerateBuildInfoValues.cmake
    DEPENDS "${ANTS_BUILD_INFO_STAMP}"
    COMMENT "Refreshing build_info_values.cpp (ANTS-3582)"
    VERBATIM)

# Qt6 version floor. 6.2 is the first LTS that ships the full set of
# components we need (DBus was stabilised in 6.2; Qt6OpenGLWidgets
# reached feature parity there). Building against older Qt6 releases
# (6.0 / 6.1) compiles but silently loses DBus on some distros and
# trips shader-compile edge cases in the OpenGL renderer — without
# this floor a rolling-distro user with an older qt6-base installed
# alongside a newer one could pick up the wrong one.
# Sql (ANTS-3756): the roadmap store. Owned by ants_roadmapstore_lib; since
# ANTS-3793's consumer cutover ants_core_lib and ants_dialogs_lib each link that
# library PRIVATE (the roadmap consumers in them now read the store), so Sql
# reaches those two and propagates no further. The QSQLITE driver is a
# runtime plugin that links the SYSTEM libsqlite3 and ships in its own distro
# package, so a Qt SQL build with no driver fails at run time, not link time
# (QSqlDatabase::addDatabase returns an invalid database). Packaging carriers
# must therefore ship the plugin AND libsqlite3 -- see the spec's section 7.
find_package(Qt6 6.2 REQUIRED COMPONENTS Core Gui Widgets Network OpenGL OpenGLWidgets DBus Sql Test)

# ANTS-4625 — refuse a build whose objects were compiled against a different
# Qt than the one now installed.
#
# Ninja cannot see a Qt upgrade on its own. RPM preserves upstream header
# mtimes, so a NEWER Qt can write headers that are OLDER than your objects;
# ninja then rebuilds nothing and links the new libraries against stale
# objects. Measured 2026-08-23: 859 of 3838 tests failing with heap
# corruption. cmake/QtVersionGuard.cmake carries the full reasoning.
#
# Qt6_VERSION is what find_package just resolved, and it is baked into the
# generated build file — so it is the version this tree was CONFIGURED
# against. The guard re-reads the INSTALLED qconfig.h on every build and
# compares. Patch precision on purpose: the incident was 6.11.1 -> 6.11.2.
# WHICH header carries QT_VERSION_STR is a DISTRO choice, not an upstream
# guarantee, so it is resolved here rather than assumed. openSUSE, Leap and
# Mageia all put it in qconfig.h; Fedora 44's Qt 6.10.2 does not, and the
# guard refused every Fedora build on OBS with "no QT_VERSION_STR in
# .../qconfig.h" (measured 2026-09-04, home:milnet:ants-terminal, v0.7.107).
# The guard was right to refuse — it cannot read its input — but the input
# was the wrong file.
#
# So probe the candidates for one that actually DEFINES it, and hand the
# guard that. The build-time cost is unchanged (still one file read), and
# the guard script is untouched, INV-5's refusal included: if none of these
# carries the define, ANTS_QCONFIG_H stays unset and the else() branch below
# warns loudly rather than wiring a guard that would refuse every build.
set(ANTS_QCONFIG_H "ANTS_QCONFIG_H-NOTFOUND")
# The guard's own pattern, so "found here" at configure time and "readable
# there" at build time cannot disagree.
include(${CMAKE_SOURCE_DIR}/cmake/QtVersionPattern.cmake)
foreach(_hdr qconfig.h qtversionchecks.h qtversion.h qglobal.h)
    unset(_ants_qt_hdr CACHE)
    find_file(_ants_qt_hdr ${_hdr}
        HINTS ${Qt6Core_INCLUDE_DIRS}
        PATH_SUFFIXES QtCore)
    if(_ants_qt_hdr)
        file(READ "${_ants_qt_hdr}" _ants_qt_hdr_text)
        string(REGEX MATCH "${ANTS_QT_VERSION_STR_REGEX}"
            _ants_qt_hdr_match "${_ants_qt_hdr_text}")
        if(_ants_qt_hdr_match)
            set(ANTS_QCONFIG_H "${_ants_qt_hdr}")
            break()
        endif()
    endif()
endforeach()
unset(_ants_qt_hdr CACHE)

# Last resort: SCAN QtCore rather than guess a filename. The named list above
# is informed by two distros and is not a contract — a third can put the
# define anywhere, and a wrong guess reproduces the Fedora failure under a
# different filename. This costs a few hundred small reads ONCE at configure
# time and nothing per build, which is the right place to pay it. Sorted so
# the choice is deterministic across machines rather than directory order.
if(NOT ANTS_QCONFIG_H)
    foreach(_dir ${Qt6Core_INCLUDE_DIRS})
        file(GLOB _ants_qt_hdrs "${_dir}/*.h" "${_dir}/QtCore/*.h")
        list(SORT _ants_qt_hdrs)
        foreach(_cand ${_ants_qt_hdrs})
            file(READ "${_cand}" _ants_qt_hdr_text)
            string(REGEX MATCH "${ANTS_QT_VERSION_STR_REGEX}"
                _ants_qt_hdr_match "${_ants_qt_hdr_text}")
            if(_ants_qt_hdr_match)
                set(ANTS_QCONFIG_H "${_cand}")
                message(STATUS
                    "ANTS-4625: QT_VERSION_STR found by scan in ${_cand} "
                    "(not in the named candidates) — guard active.")
                break()
            endif()
        endforeach()
        if(ANTS_QCONFIG_H)
            break()
        endif()
    endforeach()
endif()

if(ANTS_QCONFIG_H)
    # ALL, so an ordinary `cmake --build` runs it. Ninja may schedule it in
    # any order relative to the compiles; that is fine, because the gate is
    # the non-zero exit failing the BUILD, not the position in the graph.
    # ANTS-6171 — the objects stamp survives a reconfigure; a BYPRODUCT, so
    # `ninja -t clean`, the remedy the guard names, deletes it.
    add_custom_target(ants_qt_version_guard ALL
        COMMAND ${CMAKE_COMMAND}
            -DEXPECTED_QT_VERSION=${Qt6_VERSION}
            -DQCONFIG_FILE=${ANTS_QCONFIG_H}
            -DOBJECTS_STAMP=${CMAKE_BINARY_DIR}/ants-qt-objects.stamp
            -P ${CMAKE_SOURCE_DIR}/cmake/QtVersionGuard.cmake
        BYPRODUCTS ${CMAKE_BINARY_DIR}/ants-qt-objects.stamp
        COMMENT "Checking installed Qt still matches this tree (ANTS-4625)"
        VERBATIM)
else()
    # Not silent. A guard that quietly does not exist is the failure mode
    # ANTS-4625 is about, so say so loudly at configure time.
    message(WARNING
        "ANTS-4625: no header under Qt6Core_INCLUDE_DIRS defines "
        "QT_VERSION_STR (tried qconfig.h, qtversionchecks.h, qtversion.h, "
        "qglobal.h), so the Qt-version guard is NOT active in this tree. A "
        "Qt upgrade will not be detected; clean-rebuild by hand after one.")
endif()

# Lua 5.5, else 5.4 (optional — plugin system). The Flatpak builds against
# 5.5; 5.4 is the floor, all that Ubuntu's CI images ship.
find_package(PkgConfig)
if(PkgConfig_FOUND)
    # pkg-config's answer is cached, so without this a build folder made before
    # 5.5 was installed would stay on 5.4.
    unset(__pkg_config_checked_LUA CACHE)
    pkg_search_module(LUA lua5.5 lua5.4)
endif()
if(NOT LUA_FOUND)
    # Fallback: try FindLua. Fedora and Mageia ship no versioned .pc, so this is
    # the branch that actually finds Lua there — not a rare edge case.
    find_package(Lua 5.4 QUIET)
    if(LUA_FOUND)
        set(LUA_INCLUDE_DIRS ${LUA_INCLUDE_DIR})
        # FindLua reports LUA_VERSION_STRING where pkg-config reports
        # LUA_VERSION. Without this the status line below prints "Lua  found"
        # with a blank version, which reads in a build log exactly like the
        # detection FAILING — the misreading that sent a 2026-08-02 session
        # hunting a Fedora Lua bug that did not exist (the real ANTS-3727
        # defect was the hardcoded <lua5.4/lua.hpp> include, fixed 2026-07-30).
        set(LUA_VERSION ${LUA_VERSION_STRING})
    endif()
endif()

# libsodium (ANTS-5560) — Ed25519 verification for the AppImage self-updater.
# Optional: a build without it never offers to self-update, which is all a
# distro package needs (it updates through its package manager). The AppImage
# release build and CI pass -DANTS_REQUIRE_SELF_UPDATE=ON so an updater that
# cannot verify can never ship.
option(ANTS_REQUIRE_SELF_UPDATE "Fail configuration when libsodium is missing" OFF)
if(PkgConfig_FOUND)
    pkg_check_modules(SODIUM IMPORTED_TARGET libsodium)
endif()
if(SODIUM_FOUND)
    message(STATUS "libsodium ${SODIUM_VERSION} found — AppImage self-update enabled")
elseif(ANTS_REQUIRE_SELF_UPDATE)
    message(FATAL_ERROR "ANTS_REQUIRE_SELF_UPDATE is ON but libsodium was not found")
else()
    message(STATUS "libsodium not found — AppImage self-update disabled")
endif()
# The update-signing public key, compiled in from the committed file so the two
# cannot differ (spec § 2.2).
set(_ants_pubkey_pem "${CMAKE_CURRENT_SOURCE_DIR}/packaging/update-signing/ants-update.pub.pem")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_ants_pubkey_pem}")
file(READ "${_ants_pubkey_pem}" ANTS_UPDATE_PUBKEY_PEM)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/ants_update_pubkey.h"
    CONTENT "#pragma once\n// Generated from packaging/update-signing/ants-update.pub.pem.\ninline constexpr char kAntsUpdatePublicKeyPem[] = R\"pem(@ANTS_UPDATE_PUBKEY_PEM@)pem\";\n"
    @ONLY)

# LayerShellQt (optional — wlr-layer-shell-v1 anchoring for Quake-mode on
# Wayland compositors). Without it, Quake-mode still works via the regular
# Qt toplevel path on Wayland but positioning/always-on-top behaviour is at
# the mercy of the compositor (no wl_shell equivalent of X11's
# _NET_WM_STATE_ABOVE). With it, we anchor to the top edge via
# zwlr_layer_shell_v1 so the dropdown behaves the way X11 users expect.
# Used only in mainwindow.cpp's setupQuakeMode() — guarded behind the
# ANTS_WAYLAND_LAYER_SHELL compile definition.
find_package(LayerShellQt CONFIG QUIET)

# ---------------------------------------------------------------------------
# Build-system infrastructure (ANTS-1217 Phase 1)
# ---------------------------------------------------------------------------
# Three knobs that compound the OOM-cure architecture (one main exe + a
# small number of test bundles) with near-zero risk:
#
#   1. ccache as compiler launcher — re-configures and branch switches no
#      longer recompile already-seen TUs; cc1plus is not invoked at all on
#      a cache hit (zero RSS, zero time). CI runners are stateless so they
#      don't benefit, but the workstation rebuild loop does.
#   2. CMAKE_OPTIMIZE_DEPENDENCIES — when an internal STATIC library's
#      interface (its public headers) didn't change, CMake skips re-linking
#      dependents. Requires CMake ≥ 3.19; project mandates 3.20.
#   3. JOB_POOLS (Ninja only — harmless under Make) — caps concurrent
#      compile + link invocations even if the user passes -j$(nproc).
#      Belt-and-suspenders against future regressions: the architectural
#      fix removes the cause of the OOM, this prevents the consequence.
#      Sized at `max(2, nproc/4)` after a second 2026-05-10 stutter
#      report on a 12-core box: `nproc/2` (= 6 jobs) was still pegging
#      enough cores to starve the desktop session's UI thread. `nproc/4`
#      (= 3 jobs on a 12-core / 4 jobs on a 16-core) leaves 9+ cores free
#      for everything outside the build. Each Qt-bloated cc1plus is
#      200-300 MiB and concurrent links are even heavier; `link_pool=1`
#      serialises the bundle linker steps — link is the heaviest single
#      process and the one most likely to swap.
# ---------------------------------------------------------------------------
# ANTS-1550 — ANTS_CCACHE gates the existing auto-detect. Default ON
# preserves prior behaviour (ccache used when installed); -DANTS_CCACHE=OFF
# disables for users who don't want their PATH ccache picked up implicitly.
option(ANTS_CCACHE "Wire ccache as the C/C++ compiler launcher when installed" ON)
if(ANTS_CCACHE)
    find_program(CCACHE_PROGRAM ccache)
    if(CCACHE_PROGRAM)
        set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
        set(CMAKE_C_COMPILER_LAUNCHER   ${CCACHE_PROGRAM})
        message(STATUS "ccache found at ${CCACHE_PROGRAM} — using as compiler launcher")
    endif()
endif()

# ANTS-1550 — opt-in Unity builds. Folds groups of .cpp into single TUs per
# CMake target, dropping cc1plus instance count (each holds ~600 MiB of
# Qt headers resident). Default OFF: unity builds occasionally surface
# latent ODR / anonymous-namespace collisions, and per-file compile
# diagnostics get harder to read. Pair with the JOB_POOLS cap below so
# the combined peak-RAM ceiling drops further.
option(ANTS_UNITY_BUILD "Enable CMake UNITY_BUILD on STATIC libs (opt-in; may surface ODR drift)" OFF)
if(ANTS_UNITY_BUILD)
    set(CMAKE_UNITY_BUILD ON)
    message(STATUS "Unity builds enabled (ANTS_UNITY_BUILD=ON)")
endif()

set(CMAKE_OPTIMIZE_DEPENDENCIES ON)

include(ProcessorCount)
ProcessorCount(_ANTS_NPROC)
# ProcessorCount gives 0 when it cannot count the cores, and Ninja reads a
# pool depth of 0 as unlimited; fall back to the formula's floor of 2.
if(_ANTS_NPROC EQUAL 0)
    set(_ANTS_COMPILE_CAP 2)
else()
    math(EXPR _ANTS_COMPILE_CAP "${_ANTS_NPROC} / 4")
    if(_ANTS_COMPILE_CAP LESS 2)
        set(_ANTS_COMPILE_CAP 2)
    endif()
endif()
# ANTS-4653 — the compile cap is overridable too, for a host whose memory per
# core differs from this formula's assumption. CI sets 4 on its 4-vCPU, 16 GiB
# runner: peak RSS per ASan compile measured 2.0 GB (claudeintegration.cpp)
# and 1.4 GB (mainwindow.cpp) on 2026-09-28. Empty keeps the formula above.
set(ANTS_COMPILE_POOL "" CACHE STRING
    "Concurrent compile invocations cap (Ninja JOB_POOLS); empty = max(2, nproc/4)")
if(NOT ANTS_COMPILE_POOL STREQUAL "")
    if(NOT ANTS_COMPILE_POOL MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "ANTS_COMPILE_POOL must be a positive integer, got '${ANTS_COMPILE_POOL}'")
    endif()
    set(_ANTS_COMPILE_CAP ${ANTS_COMPILE_POOL})
endif()
# ANTS-1558 — link_pool cap is overridable via ANTS_LINK_POOL (default 1).
# The `fast` preset bumps it to 2 so the link tail runs in pairs on 32 GiB
# hosts where two concurrent Qt links stay well clear of the OOM ceiling.
# Other presets keep the safer link_pool=1 (each Qt link is the single
# heaviest process in the build).
#
# ANTS-4798 — MEASURED, so it does not need re-litigating. Deleting every
# linked executable and timing the relink, three runs each, mold on:
#
#     link_pool=1   0.43 0.44 0.42 s
#     link_pool=2   0.33 0.33 0.32 s
#     link_pool=3   0.28 0.28 0.28 s
#
# Raising the cap saves about 0.15 s in total, so the RAM ceiling costs
# effectively nothing and STAYS AT 1. Two things had made it look like a
# bigger question than it is: this project links test BUNDLES, not one
# binary per test, so the link tail is short — and mold (ANTS-2233) already links each in well under a
# second. Do not raise it for speed; the only reason to revisit is a change
# that makes links slow again.
set(ANTS_LINK_POOL 1 CACHE STRING "Concurrent link invocations cap (Ninja JOB_POOLS)")
set_property(GLOBAL APPEND PROPERTY JOB_POOLS
    compile_pool=${_ANTS_COMPILE_CAP}
    link_pool=${ANTS_LINK_POOL})
set(CMAKE_JOB_POOL_COMPILE compile_pool)
set(CMAKE_JOB_POOL_LINK    link_pool)
message(STATUS "Build job pools: compile=${_ANTS_COMPILE_CAP} link=${ANTS_LINK_POOL} (host nproc=${_ANTS_NPROC})")

# ANTS-2233 — link with mold when available. Linking is the heaviest,
# most RAM-hungry step here (hence the link_pool=1 cap above); mold is
# multi-threaded AND uses markedly less peak RSS than GNU ld, so it
# shortens the link tail WITHOUT raising the OOM ceiling — the
# right kind of speedup for a 32 GiB / earlyoom host. Auto-detected;
# opt out with -DANTS_USE_MOLD=OFF. GCC 12+ honours -fuse-ld=mold
# (host toolchain is GCC 15). Applies to every target defined below.
option(ANTS_USE_MOLD "Link with mold when found (-fuse-ld=mold)" ON)
if(ANTS_USE_MOLD)
    find_program(ANTS_MOLD_PROGRAM mold)
    if(ANTS_MOLD_PROGRAM)
        add_link_options(-fuse-ld=mold)
        message(STATUS "Linking with mold (${ANTS_MOLD_PROGRAM}) — multi-threaded, low-RSS")
    else()
        message(STATUS "mold not found — using default linker "
                       "(install mold to speed the link tail)")
    endif()
endif()

# ---------------------------------------------------------------------------
# Shared compile-flag interface (ANTS-1217 Phase 1)
# ---------------------------------------------------------------------------
# INTERFACE library carrying the warning + hardening flag set so every
# consumer (libs + main exe + test bundles) compiles with identical
# flags. Single source of truth — flag drift breaks loudly at PCH-validation
# time rather than silently producing different ABIs across libs/exe.
#
# -Wformat=2 upgrades -Wformat to include non-literal format strings, %n usage,
# and missing-argument diagnostics — catches the same class of bug the audit
# `format_string` rule flags at the regex layer.
#
# -Wshadow=local (not full -Wshadow) catches a local shadowing another local
# — the actual bug class. Full -Wshadow also flags parameter-vs-member name
# collisions which are pervasive Qt convention (`void setData(QByteArray data)`
# style) and would drown the signal.
#
# -Wnull-dereference catches paths where a pointer known-null reaches a
# dereference — often from Qt getters (findChild, parent, qobject_cast).
#
# -Wconversion / -Wsign-conversion are noisy by nature; kept OFF for now to
# avoid drowning real findings. Flip on individually when a quiet pass is
# worth it (see ROADMAP: "Tighten narrowing conversions").
#
# -gsplit-dwarf (Debug only) writes per-TU debug info to .dwo files instead
# of embedding into .o. The linker no longer reads/relocates hundreds of MiB
# of debug strings, cutting linker peak RSS 30–50%. Release builds keep the
# standard format so distro debuginfo packaging is unchanged.
# Security hardening. The compile flags go to every target, the vendored
# tree-sitter C included; the link flags go to each shipped executable.
set(ANTS_HARDENING_COMPILE_FLAGS
    -fstack-protector-strong -fstack-clash-protection -fcf-protection)
add_library(ants_link_hardening INTERFACE)
target_link_options(ants_link_hardening INTERFACE
    -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)

add_library(ants_warnings INTERFACE)
target_compile_options(ants_warnings INTERFACE
    -Wall -Wextra -Wpedantic
    -Wformat=2 -Wformat-security
    -Wshadow=local -Wnull-dereference
    ${ANTS_HARDENING_COMPILE_FLAGS}
    $<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE>
    $<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=3>
    -D_GLIBCXX_ASSERTIONS
    # Smaller debug info on Debug builds → lower linker RSS
    $<$<CONFIG:Debug>:-gsplit-dwarf>
)

# ---------------------------------------------------------------------------
# Source libraries (ANTS-1217 Phase 1)
# ---------------------------------------------------------------------------
# STATIC libraries, each declared below with add_library. Each src/*.cpp
# compiles ONCE for the whole build. The libs declare their Qt link surface
# PUBLIC so consumers (the executables and test bundles) inherit transitively.
#
# Layering (what each lib links PUBLIC; the add_library blocks are the truth):
#
#   ants_roadmapparse_lib ← roadmap markdown reader; Qt6::Core-only leaf
#   ants_roadmapstore_lib ← SQLite roadmap store (roadmapparse)
#   ants_mcpcore_lib ← window-free core: config, debuglog, the MCP verbs and
#                      engines, Claude integration, build info (roadmapparse;
#                      the store PRIVATE). ants-mcpd links no GUI lib.
#   ants_core_lib    ← GUI-side foundations: session, PTY, the --remote
#                      socket and tab verbs (mcpcore)
#   ants_vt_lib      ← parser + grid + widget + themes + dialog chrome (core)
#   ants_chrome_lib  ← mainwindow + tabbar + palette (vt)
#   ants_claude_lib  ← Claude Code UI and trackers (chrome)
#   ants_dialogs_lib ← settings/about/diff/ssh/etc. (chrome)
#   ants_audit_lib   ← audit engine + runner + hygiene (mcpcore)
#   ants_audit_dialog_lib ← AuditDialog QDialog (audit + chrome + dialogs)
#   ants_lua_lib     ← only if LUA_FOUND (mcpcore)
#   ants_helper_lib  ← only if ANTS_ENABLE_HELPER_CLI
#   ants_treesitter_lib ← vendored tree-sitter runtime and grammars (C)
#   ants_trace_lib   ← the trace verb (treesitter + mcpcore)
#
# mcpcore also links audit and lua PUBLIC, a cycle each executable's
# --start-group resolves.
# ANTS-3808 § 4 -- the roadmap markdown READER, as a Qt6::Core-only leaf.
#
# It was in ants_core_lib, and ANTS-3808 § 2.3 puts a RoadmapParse call inside
# ants_roadmapstore_lib -- whose link surface is `Qt6::Core Qt6::Sql` and
# nothing else BY DESIGN (src/roadmaprender.h: "because ANTS-3794 will call it
# from a headless publish path"). Declaring store -> core instead would drag
# Qt6::Gui, Qt6::Widgets, Qt6::Network, Qt6::DBus and libutil into that headless
# path. A static archive would still LINK either way -- every current consumer
# links both -- which is exactly why the wrong choice would pass CI and surface
# later, at ANTS-3794.
#
# Both ants_core_lib and ants_roadmapstore_lib link this PUBLIC, so every
# existing consumer keeps the reader transitively and no call site changed. No
# new source files: the grammar's home stays roadmapparse.cpp, which is what
# keeps INV-2 ("RoadmapParse is the only bullet grammar") true by construction
# rather than by discipline. roadmapindex.cpp comes along because the reader
# reaches headingLevel() / uniqueSlug() through a file-scope `using`.
add_library(ants_roadmapparse_lib STATIC
    src/roadmapindex.cpp
    src/roadmapparse.cpp
    # ANTS-4501 § 2.2 — the "today" seam. Here rather than beside either caller
    # because both the stamping paths and the report builder read it, and this
    # is the leaf both their libraries already link.
    src/roadmapclock.cpp
    # ANTS-5516 — roadmap_query mode:"ledger"'s pure half (stale items,
    # commits with no id, newest stable tag). Core-only, so a leaf.
    src/roadmapledger.cpp
    # ANTS-3603 — shared CommonMark fence primitives (Qt6::Core-only), hoisted
    # from the verbatim copies in feedbackfile.cpp + speclog.cpp. Moved down
    # here from ants_core_lib by ANTS-4504: the bullet grammar needs
    # codeSpans() to mask a quoted trailer key, and this library is a LEAF that
    # core links PUBLIC, so it could not reach up. Every previous consumer
    # keeps it transitively and no call site changed.
    src/markdownscan.cpp
    # ANTS-4803 — moved down from ants_core_lib for the same reason
    # markdownscan.cpp was (ANTS-4504): the store RENDER needs
    # formatPassBlock() to publish a pass-headings roadmap, and
    # ants_roadmapstore_lib's link surface is Qt6::Core + Qt6::Sql BY DESIGN so
    # that ANTS-3794's headless publish path stays headless. Reaching up to
    # core would drag Qt6::Gui, Widgets, Network, DBus and libutil into it. This
    # file is Qt6::Core-only and this library is the LEAF core links PUBLIC, so
    # every previous consumer keeps it transitively and no call site changed.
    src/passheadingwrite.cpp
)
target_link_libraries(ants_roadmapparse_lib
    PUBLIC  Qt6::Core
    PRIVATE ants_warnings)
target_include_directories(ants_roadmapparse_lib PUBLIC src)
set_target_properties(ants_roadmapparse_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ANTS-3833 — split order. The concatenation of these files, in this order,
# preserves the pre-split relative order of every RemoteControl member, which
# is what two-anchor scrape windows (find(A), then find(B, posA)) depend on.
# Append a new TU at its SLICE position, never at the end.
set(ANTS_RC_SOURCES_REL
    src/remotecontrol.cpp
    src/remotecontrol_terminal.cpp
    src/remotecontrol_roadmap_shared.cpp
    # ANTS-5319 — TU 3 reached INV-6's 6,000-line cap, so it was cut in two at a
    # member boundary, as ANTS-4620 cut TU 5. The SECOND half goes HERE, not at
    # the end, so no member moves behind a TU that used to follow it.
    src/remotecontrol_roadmap_query_verb.cpp
    src/remotecontrol_changelog.cpp
    src/remotecontrol_roadmap_log.cpp
    # ANTS-4620 — TU 5 reached INV-6's 6,000-line cap with zero headroom, so it
    # was cut in two at a member boundary. This is the SECOND HALF of that
    # slice, inserted HERE and not appended: unlike the migrate/backfill/repair/
    # publish/session_message entries below, it IS a slice of the pre-split
    # file, so appending it would move every member it holds behind five TUs
    # that used to follow them — silently reordering every two-anchor scrape
    # window (find(A), then find(B, posA)). ANTS-3833 § 2.2's rule, applied.
    src/remotecontrol_roadmap_log_batch.cpp
    src/remotecontrol_workspace.cpp
    src/remotecontrol_docs.cpp
    src/remotecontrol_feedback.cpp
    # ANTS-7431 — four slices of the TUs on either side, each INSERTED next to
    # the text it was cut from rather than appended, for the ANTS-4620 reason
    # above. roots and gitstate come from remotecontrol_feedback.cpp; gitstate
    # ends with cmdGitState and client is runClient, the two members that
    # opened remotecontrol_state.cpp; symbols holds the verbs that closed it.
    src/remotecontrol_roots.cpp
    src/remotecontrol_gitstate.cpp
    src/remotecontrol_client.cpp
    src/remotecontrol_state.cpp
    src/remotecontrol_symbols.cpp
    src/remotecontrol_review.cpp
    src/remotecontrol_coldeyes.cpp
    # ANTS-3855 — roadmap_migrate's HANDLER (the seam itself is
    # src/roadmapmigrateverb.cpp, outside this list). Appended LAST, and that is
    # the one position the "never at the end" rule above does not govern: it is
    # not a slice of the pre-split file but a member that never existed there,
    # so no pre-split relative order can be violated by it — and appending keeps
    # every existing TU's ordinal, and every two-anchor scrape window
    # between them, exactly where it was.
    src/remotecontrol_roadmap_migrate.cpp
    # ANTS-4501 — op:"backfill_dates"'s handler. Appended LAST for the same
    # reason as the line above: a member that never existed in the pre-split
    # file, so appending violates no pre-split relative order and leaves every
    # existing TU's ordinal and every two-anchor scrape window where it was.
    src/remotecontrol_roadmap_backfill.cpp
    # ANTS-4585 phase 2 — op:"repair_trailers"'s handler. Appended last for the
    # same reason as the line above.
    src/remotecontrol_roadmap_repair.cpp
    # ANTS-4614 — appended last, for the reason above: a member that never
    # existed pre-split cannot violate any pre-split relative order.
    src/remotecontrol_roadmap_publish.cpp
    # ANTS-4622 — session_message's handler. Appended last, for the reason
    # above: a member that never existed pre-split cannot violate any
    # pre-split relative order, and every existing TU keeps its ordinal.
    src/remotecontrol_session_message.cpp
    # ANTS-5299 — run_trace's handler. Appended last, for the reason above.
    src/remotecontrol_run_trace.cpp
    # ANTS-5502 — quotation_check's handler. Appended last, for the reason above.
    src/remotecontrol_quotation_check.cpp
    src/remotecontrol_session_cost.cpp
    # ANTS-5315 step 4 — op:"place_by_release"'s handler. Appended last, for the
    # reason above.
    src/remotecontrol_roadmap_release.cpp
    # ANTS-5787 — the readability verbs' handlers. Appended last, for the
    # reason above.
    src/remotecontrol_readability.cpp
    # ANTS-6310 — know_how's handler. Appended last, for the reason above.
    src/remotecontrol_know_how.cpp
    # ANTS-6399 — ci_report's handler. Appended last, for the reason above.
    src/remotecontrol_ci.cpp
    # ANTS-7430 — the roadmap lock, moved out of remotecontrol_roadmap_migrate.cpp.
    # Appended last, for the reason above.
    src/remotecontrol_roadmap_lock.cpp
    # ANTS-4908 — colony's handler. Appended last, for the reason above.
    src/remotecontrol_colony.cpp
)
# ANTS-4932 § 2.2 — the list splits in two here, derived rather than restated
# (INV-11): the terminal TU, which holds dispatch(), the --remote socket and
# the tab verbs, stays GUI-side in ants_core_lib; every other TU is window-free
# and compiles into ants_mcpcore_lib.
set(ANTS_RC_GUI_SOURCES_REL ${ANTS_RC_SOURCES_REL})
list(FILTER ANTS_RC_GUI_SOURCES_REL INCLUDE REGEX "_terminal\\.cpp$")
set(ANTS_RC_MCP_SOURCES_REL ${ANTS_RC_SOURCES_REL})
list(FILTER ANTS_RC_MCP_SOURCES_REL EXCLUDE REGEX "_terminal\\.cpp$")
list(TRANSFORM ANTS_RC_SOURCES_REL PREPEND "${CMAKE_SOURCE_DIR}/"
     OUTPUT_VARIABLE _ants_rc_abs)
list(JOIN _ants_rc_abs ";" _ants_rc_joined)
# The separator has to be ESCAPED, and getting this wrong is silent. CMake
# stores COMPILE_DEFINITIONS as a ";"-separated list of its own, so a bare ";"
# inside the value is read as an item boundary no matter how the argument is
# quoted: measured 2026-08-06, the generated compile line carried
# -DANTS_RC_SOURCES="…/remotecontrol.cpp and the other ten paths vanished —
# a definition that still compiles, still looks present, and names exactly
# the one TU this whole item exists to stop the tests reading alone.
string(REPLACE ";" "\\;" _ants_rc_joined "${_ants_rc_joined}")
# The definition every RemoteControl source scrape reads (ANTS-3833). The
# class is the TUs in ANTS_RC_SOURCES_REL. There is no single-file macro: a
# scrape reading one TU sees a fraction of the class, in which a verb that
# moved to a sibling TU is indistinguishable from one that was deleted. Pass
# it QUOTED, "${_ants_rc_sources_def}": the value holds ";" separators, which
# an unquoted argument would split on.
set(_ants_rc_sources_def "ANTS_RC_SOURCES=\"${_ants_rc_joined}\"")

# ANTS-1677 — ClaudeIntegration's source list. Entry 1 is
# src/claudeintegration.cpp; the pieces follow in ascending order of where
# their text began in it. Tests read the class through
# ANTS_CLAUDEINTEGRATION_SOURCES, built from this list; shell and Python
# readers read the src/claudeintegration.cpp src/claudeintegration_*.cpp glob.
set(ANTS_CLAUDEINTEGRATION_SOURCES_REL
    src/claudeintegration.cpp
    src/claudeintegration_sessions.cpp
    src/claudeintegration_terminal.cpp
    src/claudeintegration_codenav.cpp
    src/claudeintegration_docs.cpp
    src/claudeintegration_orientation.cpp
    src/claudeintegration_store.cpp
    src/claudeintegration_reports.cpp
    src/claudeintegration_callpolicy.cpp
)
list(TRANSFORM ANTS_CLAUDEINTEGRATION_SOURCES_REL PREPEND "${CMAKE_SOURCE_DIR}/"
     OUTPUT_VARIABLE _ants_claudeintegration_abs)
list(JOIN _ants_claudeintegration_abs ";" _ants_claudeintegration_joined)
# Escaped for the reason given beside _ants_rc_joined.
string(REPLACE ";" "\\;" _ants_claudeintegration_joined "${_ants_claudeintegration_joined}")

# ANTS-7427 — ClaudeStatusBarController's source list, under ANTS-1677's
# contract: entry 1 is src/claudestatuswidgets.cpp, the pieces follow in
# ascending order of where their text began in it. Tests read the class
# through ANTS_CLAUDESTATUSWIDGETS_SOURCES.
set(ANTS_CLAUDESTATUSWIDGETS_SOURCES_REL
    src/claudestatuswidgets.cpp
    src/claudestatuswidgets_modelswitch.cpp
)
list(TRANSFORM ANTS_CLAUDESTATUSWIDGETS_SOURCES_REL PREPEND "${CMAKE_SOURCE_DIR}/"
     OUTPUT_VARIABLE _ants_claudestatuswidgets_abs)
list(JOIN _ants_claudestatuswidgets_abs ";" _ants_claudestatuswidgets_joined)
# Escaped for the reason given beside _ants_rc_joined.
string(REPLACE ";" "\\;" _ants_claudestatuswidgets_joined "${_ants_claudestatuswidgets_joined}")

# ANTS-4932 § 2.2 — the project-scoped MCP verbs and every engine they call,
# with no GUI library: ants-mcpd links this, and INV-1 checks its closure.
# ants_core_lib links it PUBLIC, so every existing consumer keeps it.
add_library(ants_mcpcore_lib STATIC
    src/config.cpp
    src/claudemodelchoice.cpp    # ANTS-6838
    src/debuglog.cpp
    src/pathvalidation.cpp
    src/commandledger.cpp         # ANTS-5163
    # ANTS-3833 INV-11 — the library CONSUMES the list above rather than
    # restating it. Naming a TU separately here would let an unlisted source
    # exist in the build and be invisible to every scrape: it links, every
    # other invariant passes, and the test tree silently reads only part of
    # the class. That is the exact failure INV-4 abolishes, arriving by a route
    # INV-4 cannot see.
    ${ANTS_RC_MCP_SOURCES_REL}
    src/remotecontrolgate.cpp
    src/localsockethub.cpp       # ANTS-5144
    src/appimageenv.cpp          # ANTS-5574, ANTS-8059: ants-mcpd calls it too
    src/jsonlayout.cpp           # ANTS-5561
    src/fileoutline.cpp
    src/filepurpose.cpp          # ANTS-4914
    src/mutationprobe.cpp        # ANTS-4398
    src/processdrain.cpp         # ANTS-6497
    src/envsecret.cpp            # ANTS-7223
    src/secretrequests.cpp       # ANTS-7223
    src/proctree.cpp             # ANTS-5172
    src/sessionprocesses.cpp     # ANTS-5172
    src/mutationjournal.cpp      # ANTS-5096
    src/mcploadhint.cpp          # ANTS-5736
    # ANTS-1993 — Claude permission-prompt structural gate (Qt6::Core-only).
    src/claudepromptdetect.cpp
    # ANTS-1855 — read_log pure filtering helper (Qt6::Core-only).
    src/readlog.cpp
    # ANTS-2021 — read_region pure slicing helper (Qt6::Core-only).
    src/readregion.cpp
    # ANTS-2022 — apply_edits pure in-memory edit helper (Qt6::Core-only).
    src/applyedits.cpp
    # ANTS-1637 — codebase_index structural-map builder (Qt6::Core-only).
    src/codebaseindex.cpp
    src/symbolrank.cpp
    # ANTS-2139 — docs_index documentation-map builder (Qt6::Core-only).
    src/docsindex.cpp
    # ANTS-2160 — per-project .ants/project.json settings loader (Qt6::Core-only).
    src/projectsettings.cpp
    # ANTS-3855 — the roadmap_migrate seam. Its own TU, NOT folded into the
    # handler's: a static archive is pulled in at object granularity, so a seam
    # sharing an object with RemoteControl::cmdRoadmapMigrate would drag
    # MainWindow into test_core, which links ants_core_lib alone.
    src/roadmapmigrateverb.cpp
    # ANTS-7887 — the reroot's config-move request file and its merge; the
    # verb writes it, MainWindow applies it.
    src/configmove.cpp
    # ANTS-5299 — the run_trace seam, its own TU for roadmapmigrateverb.cpp's
    # reason above: the handler lives in ANTS_RC_SOURCES_REL.
    src/runtraceverb.cpp
    # ANTS-5515 — the dependency_inventory seam; its handler is in remotecontrol_docs.cpp.
    src/dependencyinventory.cpp
    # ANTS-6399 — the ci_report seams; the handler is remotecontrol_ci.cpp.
    src/ciworkflows.cpp
    src/cireport.cpp
    src/cihistory.cpp
    # ANTS-5347 — the github_file seam, and the gh runner it shares with cihistory.
    src/githubfile.cpp
    src/ghcli.cpp
    # ANTS-5510 — the version_check seam; its handler is in remotecontrol_docs.cpp.
    src/versioncheck.cpp
    # ANTS-5502 — the quotation_check seam, its own TU for the same reason;
    # the handler lives in ANTS_RC_SOURCES_REL.
    src/quotationcheckverb.cpp
    src/sessioncostverb.cpp
    src/sessionload.cpp
    # ANTS-4746 — the session_returns seam; its handler is beside session_cost's.
    src/sessionreturnsverb.cpp
    src/sessiondigest.cpp
    # ANTS-5787 — the readability verbs' seams, their own TUs for the same
    # reason; codewalk.cpp is the file walk they share.
    src/codewalk.cpp
    src/functionsizes.cpp
    src/sourcescrapes.cpp
    # ANTS-6280 — does a file hold a test's anchor, now and at a revision.
    src/anchorhold.cpp
    src/commentclaims.cpp
    src/duplicateblocks.cpp
    # ANTS-3664 — one finding shape for the doc-lint verbs (Qt6::Core-only).
    # Blocker for ANTS-3660/3661/3662, composed by ANTS-3663.
    src/docfinding.cpp
    # ANTS-3601 — deterministic doc-integrity engine (dead anchors, broken
    # links, TOC coverage); Qt6::Core-only.
    src/docintegrity.cpp
    # ANTS-3661 — doc_symbols engine: resolve the identifiers a doc asserts
    # something about, via SymbolQuery; report-only, Qt6::Core-only.
    src/docsymbols.cpp
    # ANTS-3662 — spec_lint engine: the greppable half of the spec-format
    # contract (missing sections, untested invariants, id gaps, loop-log rows,
    # command test clauses with no expectation); Qt6::Core-only.
    src/speclint.cpp
    # ANTS-3745 — build_target_for engine: which target owns a source, read
    # from this file's own add_library / add_executable / bundle blocks.
    # Qt6::Core-only; opens nothing.
    src/buildtargets.cpp
    # ANTS-4108 — spec_conformance engine: the EXECUTABLE half. Runs the
    # patterns a spec prescribes against the expectation table beside them.
    # Patterns only, never fenced code (spec § 2.2); no subprocess and no
    # interpreter (INV-8). Qt6::Core-only.
    src/specconformance.cpp
    # ANTS-3660 — doc_dedup engine: near-duplicate passage detection across a
    # doc set (paragraph segmentation, word shingles, Jaccard, clustering);
    # report-only, Qt6::Core-only.
    src/docdedup.cpp
    # ANTS-3653 — doc_citations scan layer: the path:line grammar as a pure
    # function (document text in, tokens out); Qt6::Core-only.
    src/doccitations.cpp
    # ANTS-3663 — doc_lint engine: composes the six deterministic doc checkers
    # over one enumeration and one shared read, so a review pre-pass is one call
    # rather than five that each re-walk the tree. Qt6::Core-only.
    src/doclint.cpp
    # ANTS-5506 — doc_facts: doc_lint's sixth checker (four document-fact
    # kinds). Native, so it rides doc_lint's shared read. Qt6::Core-only.
    src/docfacts.cpp
    # ANTS-1961 / ANTS-1962 — feedback-file parse + render helpers.
    src/feedbackfile.cpp
    # ANTS-4513 — the feedback corpus in the roadmap store: import, the
    # locked write and the read-only export. Reaches the store through the
    # PRIVATE ants_roadmapstore_lib link below; its header names RoadmapStore,
    # so only this library's own sources and the tests include it.
    src/feedbackstore.cpp
    # ANTS-1963 — spec_log pure markdown transforms (Qt6::Core-only).
    src/speclog.cpp
    # ANTS-3665 — spec-body parser, hoisted out of remotecontrol.cpp's anonymous
    # namespace so the library's engines (ANTS-3662 spec_lint) can link it.
    src/specparse.cpp
    src/specscan.cpp          # ANTS-5179
    # ANTS-2119 — shared JSONL line-file primitives (read, locked append,
    # atomic rewrite); one copy of the 0700/0600 write.
    src/jsonlfile.cpp
    # ANTS-4659 — undeclared-argument survey ledger, written by the dispatcher.
    src/mcpundeclaredargs.cpp
    # ANTS-1303 — find_definition / find_caller tree-wide symbol scanner.
    src/symbolquery.cpp
    # ANTS-1305 — similar_code shape matcher (reuses FileOutline extractor).
    src/similarcode.cpp
    # ANTS-1301 — recent_errors scrollback error parser.
    src/scrollbackerrors.cpp
    # ANTS-3374 — likely_fix add_include hint (reuses symbolquery).
    src/buildfixhint.cpp
    # ANTS-1636 — find_sources topic-to-files discovery.
    src/findsources.cpp
    # ANTS-3368 — co_change_family pure seam (word split, run match, roles).
    src/cochangefamily.cpp
    src/gitwrap.cpp
    src/turnstore.cpp         # ANTS-5171
    src/turnsnapshot.cpp      # ANTS-5171
    # ANTS-5505 — git_state op:"hooks", its own TU so its test links it
    # without RemoteControl.
    src/githooksreport.cpp
    src/indiereviewengine.cpp
    src/indiereviewcorroborate.cpp
    src/debtsweepengine.cpp
    # ANTS-1457 — false-positive ledger helper shared across
    # the three AI-reviewer brief-assembly paths.
    src/falseposledger.cpp
    # ANTS-1708 — fingerprint-keyed learned-FP ledger for static audit.
    src/auditfpledger.cpp
    src/coldeyesengine.cpp
    src/verifyengine.cpp
    src/verifytrust.cpp
    src/tokenusageengine.cpp
    src/sessionmemoryengine.cpp
    src/projectlayoutengine.cpp
    src/paginationengine.cpp
    src/tooldetectionengine.cpp
    # ANTS-1397 — test_audit_* trio engine (Qt6::Core only).
    src/testauditengine.cpp
    # ANTS-1299 + ANTS-1300 — build/test cache MCP tools, next to the
    # MCP dispatch path that calls them; .audit_cache/ path is computed
    # inline.
    src/buildcache.cpp
    src/testrescache.cpp
    src/testhistory.cpp
    # ANTS-1302 — focused_test changed-files -> ctest-pattern resolver.
    src/focusedtest.cpp
    # ANTS-5503 — runner detection, output parsing and commands for
    # test_results and focused_test beyond ctest.
    src/testrunners.cpp
    # ANTS-1720 — `fields=` MCP response projection (pure helper).
    src/mcpprojection.cpp
    # ANTS-4367 — roadmap_query's text matcher (pure helper).
    src/mcpquerymatch.cpp
    # ANTS-4547/4550 — the wrapped-quotation matching rule (pure helper),
    # shared by workspace_search and roadmap_log op:amend_body.
    src/wrapmatch.cpp
    # ANTS-6245 — which files a timed-out literal search may skip (pure helper).
    src/searchprefilter.cpp
    src/rgdiagnosis.cpp
    # ANTS-2094 — proactive result offload: spill large read bodies to a
    # content-addressed cache file + serve a head+pointer envelope.
    src/mcpspill.cpp
    # ANTS-5485 — deprecated-verb table, description prefix and call log.
    src/mcpdeprecation.cpp
    # ANTS-6829 — tool_info {name, op}: one op's slice of a descriptor.
    src/mcptoolinfo.cpp
    # ANTS-1727 — shared dispatch-brief composer (fence-hardening +
    # section slicing) + LLM client / bounded dispatcher for the
    # review-dialog family (widget-free; Qt6::Network already linked).
    src/briefdispatch.cpp
    src/llmclient.cpp
    src/llmdispatcher.cpp
    # ANTS-3808 § 4 — roadmapindex.cpp + roadmapparse.cpp moved out to
    # ants_roadmapparse_lib (declared above); this target links it PUBLIC.
    # ANTS-3757 — the roadmap migration read half: findRoadmap() +
    # the pure planFrom(). Core-only by design, so the whole read half
    # is testable without a database.
    src/roadmapmigrate.cpp
    src/changeloglog.cpp
    # ANTS-3533 — structured Keep-a-Changelog reader for changelog_query.
    src/changelogquery.cpp
    # ANTS-2126 — pass-headings (`#### Pass N.M`) roadmap_log writer
    # primitives (render / flip / annotate), mirror of changeloglog.cpp.
    src/roadmapfoldin.cpp
    # ANTS-1665 — regex-safety helpers (catastrophic-shape detector +
    # LIMIT_MATCH hardener) shared by auditengine and terminalwidget.
    src/regexharden.cpp
    src/subsystemmap.cpp
    # ANTS-3509 — raw-inotify directory-tree watcher (Qt6::Core-only) driving
    # the Review Changes dialog's live refresh; catches child content edits
    # that QFileSystemWatcher drops.
    src/treewatcher.cpp
    # ANTS-4932 § 2.2 — the MCP request pipeline and the shared registration
    # list, both window-free; ants-mcpd hosts them whole. ANTS-1677 — the
    # library consumes ClaudeIntegration's source list.
    ${ANTS_CLAUDEINTEGRATION_SOURCES_REL}
    src/mcptoolregistry.cpp
    # ANTS-4932 § 2.5 — ants-mcpd's socket picker, peer checks and forwarder.
    # Here rather than in the executable so a test can call the uid checks.
    src/mcpdsocket.cpp
    src/mcpdforwarder.cpp
    # ANTS-5506 — `ants-mcpd --call`'s parsing and exit-code mapping, here for
    # the same reason: tests/features/mcpd_call/ calls them directly.
    src/mcpdcall.cpp
    # ANTS-5464 — ants-mcpd asks the terminal to prompt for trust, and the
    # terminal's answer. Both window-free.
    src/mcpdtrustclient.cpp
    src/verifytrustprompt.cpp
    # ANTS-5340 — the build line `ants-mcpd --version` prints, and the lookup
    # Help → About uses to find and ask the binary Claude Code launches.
    src/mcpdversion.cpp
)
target_link_libraries(ants_mcpcore_lib
    PUBLIC  Qt6::Core Qt6::Network
            ants_roadmapparse_lib   # ANTS-3808 § 4 — the reader, as a leaf
    # ANTS-3793 § 4 — the read seam, PRIVATE: remotecontrol.cpp's roadmap
    # consumers read the store, and this library exposes no RoadmapStore in
    # its own headers, so Qt6::Sql stops here instead of reaching every
    # consumer.
    PRIVATE ants_roadmapstore_lib
            ants_warnings)
target_include_directories(ants_mcpcore_lib PUBLIC src)
set_target_properties(ants_mcpcore_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# ClaudeIntegration's tools/list and the registry carry the Lua-only
# project_query verb; its engine is ants_lua_lib, linked below where Lua exists.
if(LUA_FOUND)
    target_compile_definitions(ants_mcpcore_lib PRIVATE ANTS_LUA_PLUGINS=1)
    target_include_directories(ants_mcpcore_lib PRIVATE ${LUA_INCLUDE_DIRS})
endif()

# The GUI-side foundations: the tab-verb TU (with dispatch() and the --remote
# socket), the PTY, session persistence and the desktop integrations.
add_library(ants_core_lib STATIC
    src/clipboardguard.cpp
    ${ANTS_RC_GUI_SOURCES_REL}
    src/themedstylesheet.cpp
    src/globalshortcutsportal.cpp
    src/dialogshowtracer.cpp
    src/kwinpositiontracker.cpp
    src/sessionmanager.cpp
    src/ptyhandler.cpp
    src/claudeupdatewrapper.cpp  # ANTS-7844
    src/commandblockfile.cpp  # ANTS-5180
    src/diffblocks.cpp        # ANTS-8111
    src/diffrisks.cpp         # ANTS-5179
    src/changesteps.cpp       # ANTS-5170
    src/diffcomments.cpp      # ANTS-8110
    src/vtstream.cpp
    src/inlineimagedecode.cpp # ANTS-1061
    src/appimagedesktop.cpp   # AppImage menu entry + panel icon
    src/shellhistory.cpp      # ANTS-5685
)
target_link_libraries(ants_core_lib
    PUBLIC  ants_mcpcore_lib
            Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::DBus util
            ants_roadmapparse_lib   # ANTS-3808 § 4 — the reader, as a leaf
    PRIVATE ants_roadmapstore_lib
            ants_warnings)
target_include_directories(ants_core_lib PUBLIC src)
set_target_properties(ants_core_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# ANTS-7844 — the claude update wrapper, as :/claude-wrapper/claude.
# ClaudeUpdateWrapper::install writes it out at start.
qt_add_resources(ants_core_lib "claude_wrapper"
    PREFIX "/claude-wrapper"
    BASE "packaging/claude-wrapper"
    FILES packaging/claude-wrapper/claude)
# ANTS-7225 — the add-on Claude Code loads in an Ants tab, as :/claude-mod/.
# ClaudeUpdateWrapper::installMod writes it out at start.
qt_add_resources(ants_core_lib "claude_mod"
    PREFIX "/claude-mod"
    BASE "packaging/claude-mod"
    FILES
        packaging/claude-mod/.claude-plugin/plugin.json
        packaging/claude-mod/package.json
        packaging/claude-mod/hooks/context.js
        packaging/claude-mod/hooks/hooks.json
        packaging/claude-mod/hooks/limits.js
        packaging/claude-mod/hooks/masking.js
        packaging/claude-mod/hooks/notes.js
        packaging/claude-mod/hooks/permission.js
        packaging/claude-mod/hooks/register.js
        packaging/claude-mod/hooks/repeats.js
        packaging/claude-mod/hooks/requests.js
        packaging/claude-mod/hooks/rules.js
        packaging/claude-mod/hooks/secrets.js
        packaging/claude-mod/hooks/settings.js)
# ANTS-3582: build_info_values.cpp holds the extern definitions for
# src/build_info.h (build date / minute / SHA / type). It compiles into
# ants_mcpcore_lib (ANTS-4932) so the symbols resolve for every consumer that
# links it: remotecontrol.cpp and claudeintegration.cpp there (session_orient /
# server_build stamp, serverInfo), and mainwindow.cpp / aboutdialogs.cpp
# transitively (chrome/dialogs → core → mcpcore).
# SKIP_PRECOMPILE_HEADERS + SKIP_UNITY_BUILD_INCLUSION keep it a standalone TU
# so a per-build value change never drags core's PCH or a unity batch — which
# would re-defeat the decouple. No target-level add_dependencies: the file-level
# custom-command edge (top of file) provides ordering without forcing a rebuild.
# src/build_info.h resolves via the PUBLIC `src` include dir above (and a
# same-directory quote include from each consumer).
target_sources(ants_mcpcore_lib PRIVATE "${ANTS_BUILD_INFO_VALUES_CPP}")
set_source_files_properties("${ANTS_BUILD_INFO_VALUES_CPP}" PROPERTIES
    SKIP_PRECOMPILE_HEADERS ON
    SKIP_UNITY_BUILD_INCLUSION ON)

# ANTS-3756 -- the roadmap store. Its own library, Qt6::Core + Qt6::Sql only.
# It was kept out of ants_core_lib so the test bundles that link core did not
# drag the SQL module; ANTS-3793's consumer cutover is the event that property
# was waiting for -- roadmap_query / changelog_log / feedback_query in core and
# RoadmapDialog in dialogs are store consumers now, so both link this library
# PRIVATE. PRIVATE is what keeps the cost to those two: neither exposes a
# RoadmapStore in its own headers, so Qt6::Sql does not propagate to their
# consumers. test_core already linked both and pays nothing new.
add_library(ants_roadmapstore_lib STATIC
    src/roadmapstore.cpp
    src/roadmapstore_feedback.cpp   # ANTS-4513 — the feedback corpus tables
    src/jsoncanonical.cpp   # ANTS-3761 — RFC 8785; Qt6::Core only, no Sql
    src/roadmapexport.cpp   # ANTS-3761 — the export writer + its rebuild half
    src/roadmapbackuphealth.cpp  # ANTS-3794 — is the store still backed up?
    src/roadmaprender.cpp   # ANTS-3758 — the render: store → ROADMAP.md
    src/roadmaplinks.cpp    # ANTS-4079 — item links: key names, JSON, cycles
    src/roadmapcheck.cpp    # ANTS-3810 — whole-store relationship acyclicity
    # ANTS-3793 — the read seam. Here and not in ants_core_lib for the same
    # reason the render is: it reads the store, and its records are defined as
    # what parseBullets() would make of roadmaprender.cpp's bulletText().
    src/roadmapsource.cpp
    # ANTS-3809 — the write shape: mutate, validate with a dry render, commit,
    # publish. Beside the render it drives, for the same reason.
    src/roadmapwrite.cpp
    # ANTS-3765 — the migration LOAD half. Here and not in ants_core_lib, which
    # is the read/load seam made mechanical: the read half (roadmapmigrate.cpp)
    # is in core precisely because it needs no database, and this half needs
    # Qt6::Sql and the store.
    src/roadmapmigrateload.cpp
    # ANTS-6310 — the know-how store. Its own file, beside the store whose
    # refusals and busy deadline it shares.
    src/knowhowstore.cpp
    # ANTS-4908 — the rules of Colony's work queue, over the store's record.
    src/colonyqueue.cpp
    # ANTS-4909 — whether a worker's tab may be opened, and what it is told.
    src/colonyspawn.cpp
)
target_link_libraries(ants_roadmapstore_lib
    # ANTS-3808 § 4 — the reader, NOT ants_core_lib: this surface stays
    # headless for ANTS-3794's publish path.
    PUBLIC  Qt6::Core Qt6::Sql ants_roadmapparse_lib
    PRIVATE ants_warnings)
target_include_directories(ants_roadmapstore_lib PUBLIC src)
set_target_properties(ants_roadmapstore_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(ants_vt_lib STATIC
    src/vtparser.cpp
    src/terminalgrid.cpp
    src/terminalgrid_images.cpp
    src/programstatus.cpp     # ANTS-8107
    src/scrollbackexporter.cpp
    src/terminalwidget.cpp
    src/foldedview.cpp        # ANTS-7893
    src/foldedview.h
    src/terminalref.cpp       # ANTS-7882
    src/kittyplaceholder.cpp  # ANTS-7203
    src/terminalaccessible.cpp
    src/themes.cpp
    src/themeimport.cpp       # ANTS-7878
    src/shapedruncache.cpp
    # ANTS-6766 — here, not in ants_chrome_lib, so TerminalWidget's own
    # dialogs can take the chrome.
    src/titlebar.cpp
    src/dialogchrome.cpp
    # ANTS-7223 — here so that ants-secret-box links no more than this.
    src/secretbox.cpp
)
target_link_libraries(ants_vt_lib
    PUBLIC  ants_core_lib Qt6::OpenGL Qt6::OpenGLWidgets
    PRIVATE ants_warnings)
set_target_properties(ants_vt_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ANTS-1677 — MainWindow's source list. Entry 1 is src/mainwindow.cpp; the
# pieces follow in ascending order of where their text began in it. Tests read
# the class through ANTS_MAINWINDOW_SOURCES, built from this list; shell and
# Python readers read the src/mainwindow.cpp src/mainwindow_*.cpp glob.
set(ANTS_MAINWINDOW_SOURCES_REL
    src/mainwindow.cpp
    src/mainwindow_menus.cpp
    src/mainwindow_tabs.cpp
    src/mainwindow_sessions.cpp
    src/mainwindow_mcp.cpp
    src/mainwindow_quake.cpp
    src/mainwindow_tabcolors.cpp
    src/mainwindow_tablist.cpp
    src/mainwindow_repo.cpp
)
list(TRANSFORM ANTS_MAINWINDOW_SOURCES_REL PREPEND "${CMAKE_SOURCE_DIR}/"
     OUTPUT_VARIABLE _ants_mainwindow_abs)
list(JOIN _ants_mainwindow_abs ";" _ants_mainwindow_joined)
# Escaped for the reason given beside _ants_rc_joined.
string(REPLACE ";" "\\;" _ants_mainwindow_joined "${_ants_mainwindow_joined}")
# The definitions ants_test::slurpMainWindow() reads: the MainWindow TUs, and
# the MCP registry, through which setupClaudeMcpProviders() registers the
# project-scoped verbs (ANTS-4932 § 2.3). Pass each QUOTED, as
# _ants_rc_sources_def says.
set(_ants_mainwindow_sources_def
    "ANTS_MAINWINDOW_SOURCES=\"${_ants_mainwindow_joined}\"")
set(_ants_mcp_registry_def
    "ANTS_MCP_REGISTRY_SOURCE=\"${CMAKE_SOURCE_DIR}/src/mcptoolregistry.cpp\"")

add_library(ants_chrome_lib STATIC
    ${ANTS_MAINWINDOW_SOURCES_REL}
    # Listed so AUTOMOC sees its Q_OBJECT class: no .cpp shares its name.
    src/mainwindow_internal.h
    src/coloredtabbar.cpp
    src/tablistpanel.cpp
    src/sidepanel.cpp
    # ANTS-7218 — the Claude panel; its figures come from ants_claude_lib.
    src/claudepanel.cpp
    src/claudeagentspage.cpp
    src/claudedrawingspage.cpp
    src/claudenotespage.cpp
    src/claudewaitingpage.cpp
    src/claudecardlist.cpp
    src/commandpalette.cpp
    src/verifytrustmodal.cpp
)
target_link_libraries(ants_chrome_lib
    PUBLIC  ants_vt_lib
    PRIVATE ants_warnings)
# ANTS-1323 + ANTS-3582: mainwindow.cpp reads ANTS_BUILD_DATE /
# ANTS_BUILD_TIME (window-title build-badge) from src/build_info.h — a stable
# extern-declaration header resolved via core's PUBLIC `src` include dir. The
# values live in build_info_values.cpp (compiled into mcpcore); no generated
# include dir or per-build target dependency is needed here.
set_target_properties(ants_chrome_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(LayerShellQt_FOUND)
    target_link_libraries(ants_chrome_lib PRIVATE LayerShellQt::Interface)
    target_compile_definitions(ants_chrome_lib PRIVATE ANTS_WAYLAND_LAYER_SHELL=1)
endif()
# mainwindow.cpp gates Lua-related slots and members on ANTS_LUA_PLUGINS,
# and the chrome lib compiles it, so the chrome lib carries the define
# when LUA_FOUND. PUBLIC, so every target that links the lib, and
# includes mainwindow.h, sees the same class layout.
if(LUA_FOUND)
    target_compile_definitions(ants_chrome_lib PUBLIC ANTS_LUA_PLUGINS=1)
endif()

add_library(ants_claude_lib STATIC
    src/claudeallowlist.cpp
    ${ANTS_CLAUDESTATUSWIDGETS_SOURCES_REL}
    src/modelrecommender.cpp
    # ANTS-1920 / ANTS-1951 — when to confirm Claude's "Switch model?" dialog.
    src/modelswitchconfirm.cpp
    src/claudetabtracker.cpp
    src/sessionmemory.cpp
    src/sessionmanagerdialog.cpp
    # ANTS-1873 — single-source-of-truth Claude state resolver shared by
    # the tab dot and the status-bar label.
    src/claudestateresolver.cpp
    src/claudetranscriptdialog.cpp
    src/claudeprojects.cpp
    src/claudebgtasks.cpp
    src/claudebgtasksdialog.cpp
    src/claudetasklist.cpp
    src/claudetasklistdialog.cpp
    # ANTS-1285 — the one transcript watch both trackers share.
    src/claudetranscriptwatch.cpp
    # ANTS-6228 — the binding, watch and polling both trackers share.
    src/claudetranscripttracker.cpp
    # ANTS-7206 — the requests a transcript records, for the cache countdown.
    src/clauderequests.cpp
    # ANTS-7217, 7226 to 7228 — what the bar and its window say about them.
    src/claudecachereport.cpp
    # ANTS-5174 — what fills a chat, and when it is too full.
    src/claudecontextreport.cpp
    src/claudereply.cpp
    src/planusage.cpp
    src/claudeaddon.cpp
    # ANTS-7215 — the permission checks a chat records, and their window.
    src/claudepermissions.cpp
    src/claudepermissionsdialog.cpp
    # ANTS-7218 — what each helper agent is doing.
    src/claudeagentcards.cpp
    # ANTS-7219 — the diagrams Claude drew in each terminal.
    src/claudedrawings.cpp
    # ANTS-7220 — what each chat is waiting on the user for.
    src/claudewaits.cpp
    # ANTS-5181 — when to tell the user that a Claude in another tab waits.
    src/claudewaitalerts.cpp
    # ANTS-8109 — a permission question, answered from its desktop notice.
    src/desktopnotices.cpp
    src/permissionask.cpp
    src/permissionnotices.cpp
    # ANTS-1897 — MCP discoverability via SessionStart hook installer.
    src/mcporientation.cpp
)
target_link_libraries(ants_claude_lib
    PUBLIC  ants_chrome_lib
    # ANTS-5620 — the status-bar mail chip reads the roadmap store. PRIVATE, as
    # ants_core_lib links it: no store type appears in this library's headers.
    PRIVATE ants_roadmapstore_lib
            ants_warnings)
set_target_properties(ants_claude_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# ANTS-1952 + ANTS-3582: claudeintegration.cpp #includes src/build_info.h to
# stamp the MCP serverInfo with git SHA + build time. The header is a stable
# extern-declaration header (resolved via core's PUBLIC `src` include dir);
# the values live in build_info_values.cpp compiled into mcpcore, so no generated
# include dir or per-build target dependency is needed here.

# ANTS-1444: the audit engine/runner/hygiene core is split from the
# Widgets-using AuditDialog. ants_audit_lib holds the non-GUI TUs (none
# of these #include a Qt6::Widgets header); the QDialog moves to
# ants_audit_dialog_lib below. This keeps engine-only consumers (the MCP
# audit test bundle, future core consumers) free of the auditdialog.o
# translation unit. NB: ants_core_lib still links Qt6::Widgets PUBLIC, and
# stays that way (ANTS-5309, dropped): core compiles Widgets TUs itself, so
# narrowing would change no link. The window-free consumer is ants-mcpd,
# which links ants_mcpcore_lib and never core.
add_library(ants_audit_lib STATIC
    src/auditengine.cpp
    # ANTS-7974 — a project's languages and manifests, for the audit window.
    src/auditproject.cpp
    src/audithygiene.cpp
    src/featurecoverage.cpp
    src/auditrulequality.cpp
    # ANTS-1351 — server-side audit runner (Qt6::Core only).
    src/auditrunner.cpp
    # ANTS-6221 — the finished-run reply fields both audit_run replies share.
    src/auditrunenvelope.cpp
    # ANTS-1555 — per-project .audit_cache/ manifest + retention reaper.
    src/auditcache.cpp
    # ANTS-1504 — changed-file resolver for audit_run narrowing scopes.
    src/auditscope.cpp
    # ANTS-1870 — pure since-last-run findings delta.
    src/auditdelta.cpp
    # ANTS-1719 — native safe-list auto-fix engine.
    src/auditautofix.cpp
    # ANTS-1352 — indie-review dispatcher (Qt6::Network).
    src/indiereviewdispatcher.cpp
)
target_link_libraries(ants_audit_lib
    # ANTS-4932 § 2.2 — the window-free core, so ants-mcpd can link this.
    PUBLIC  ants_mcpcore_lib
    PRIVATE ants_warnings)
set_target_properties(ants_audit_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# ANTS-4932 — and the reverse edge: ClaudeIntegration and the registry call
# AuditRunner, and remotecontrol_review.cpp calls IndieReviewDispatcher.
# Declared so CMake repeats the two archives on every link line (a static-
# library cycle); a single-pass linker (GNU ld on the Qt 6.2 floor) otherwise
# reads audit before mcpcore and never returns to it.
target_link_libraries(ants_mcpcore_lib PUBLIC ants_audit_lib)

# ANTS-1677 — AuditDialog's source list. Entry 1 is src/auditdialog.cpp; the
# pieces follow in ascending order of where their text began in it. Tests read
# the class through ANTS_AUDITDIALOG_SOURCES, built from this list; shell and
# Python readers read the src/auditdialog.cpp src/auditdialog_*.cpp glob.
set(ANTS_AUDITDIALOG_SOURCES_REL
    src/auditdialog.cpp
    src/auditdialog_catalogue.cpp
    src/auditdialog_debtsweep.cpp
    src/auditdialog_triage.cpp
    src/auditdialog_export.cpp
)
list(TRANSFORM ANTS_AUDITDIALOG_SOURCES_REL PREPEND "${CMAKE_SOURCE_DIR}/"
     OUTPUT_VARIABLE _ants_auditdialog_abs)
list(JOIN _ants_auditdialog_abs ";" _ants_auditdialog_joined)
# Escaped for the reason given beside _ants_rc_joined.
string(REPLACE ";" "\\;" _ants_auditdialog_joined "${_ants_auditdialog_joined}")

# ANTS-1444: AuditDialog (QDialog) + its UI deps. References AuditEngine
# (ants_audit_lib), DialogChrome (ants_vt_lib), and ToggleSwitch
# (ants_dialogs_lib). mainwindow.cpp (in ants_chrome_lib) constructs
# AuditDialog, so consumers form a chrome↔dialog symbol cycle resolved
# via --start-group at the final link.
add_library(ants_audit_dialog_lib STATIC
    ${ANTS_AUDITDIALOG_SOURCES_REL}
)
target_link_libraries(ants_audit_dialog_lib
    PUBLIC  ants_audit_lib ants_chrome_lib ants_dialogs_lib
    PRIVATE ants_warnings)
set_target_properties(ants_audit_dialog_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(ants_dialogs_lib STATIC
    src/turnundodialog.cpp    # ANTS-5171
    src/settingsdialog.cpp
    src/roadmapdialog.cpp
    src/roadmapshortcutsdialog.cpp
    src/diffviewer.cpp
    src/diffcommentspanel.cpp  # ANTS-8110
    # ANTS-7900 — the project file map.
    src/filemap.cpp
    src/filemapdialog.cpp
    # ANTS-6806 — the "Work in progress" lines diffviewer renders.
    src/reviewwip.cpp
    src/sshdialog.cpp
    src/aidialog.cpp
    src/aboutdialogs.cpp
    # ANTS-6911 — Help → Report an Issue.
    src/reportissue.cpp
    # ANTS-5558 — the welcome dialog and the setup actions it shares with
    # SettingsDialog.
    src/welcomedialog.cpp
    src/claudesetup.cpp
    # ANTS-7912 — the session socket and the Settings switch of Ants' copy of
    # Intelligent UI (claude-plugins/ants-intelligent-ui/).
    src/claudesessionrequest.cpp
    # ANTS-7883 — /clear, then the selected text as the first prompt.
    src/claudefreshstart.cpp
    # The claude plugin commands both Settings switches run.
    src/claudeplugincli.cpp
    # ANTS-5570 — the Settings switch for the bundled workflow pack.
    src/workflowpack.cpp
    # ANTS-1057 — File → New Project: a project from a template.
    src/projecttemplate.cpp
    src/newprojectdialog.cpp
    src/worktreesession.cpp
    src/worktreedialogs.cpp
    # ANTS-6838 — Tools → Claude Code → Model and Effort for New Chats.
    src/claudemodeldialog.cpp
    # ANTS-2171 — Help → What's New, opened once after an update.
    src/whatsnew.cpp
    # ANTS-1108 — Tools → Workflow, and the ants-mcpd calls it makes.
    src/mcpdrunner.cpp
    src/releasebox.cpp
    src/upkeepbox.cpp
    src/workflowdialog.cpp
    # ANTS-5560 — the AppImage self-updater.
    src/selfupdate.cpp
    src/updatedialog.cpp
    src/toggleswitch.cpp
    # ANTS-1727 — shared review-dialog scaffold (ColdEyes/TestAudit base).
    src/reviewdialogbase.cpp
    # ANTS-1721 — native in-app cold-eyes documentation review dialog.
    src/coldeyesdialog.cpp
    # ANTS-1722 — native in-app test-suite review dialog.
    src/testauditdialog.cpp
    # ANTS-1258 — native in-app independent code review dialog.
    src/indiereviewdialog.cpp
)
target_link_libraries(ants_dialogs_lib
    PUBLIC  ants_chrome_lib
    # ANTS-3793 § 4 — the read seam, PRIVATE. Independent of core's edge:
    # ants_dialogs_lib reaches chrome, and chrome reaches vt; neither names
    # ants_core_lib, so the dialog cannot inherit core's copy.
    PRIVATE ants_roadmapstore_lib
            ants_warnings)
# ANTS-1222 + ANTS-3582: aboutdialogs.cpp #includes src/build_info.h (a stable
# extern-declaration header resolved via core's PUBLIC `src` include dir) for
# the Help → About build line. Values live in build_info_values.cpp compiled
# into mcpcore; no generated include dir or per-build target dependency needed.
set_target_properties(ants_dialogs_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# ANTS-2171 — the release highlights What's New shows, as :/whats-new.md.
qt_add_resources(ants_dialogs_lib "whats_new"
    PREFIX "/"
    BASE "assets"
    FILES assets/whats-new.md)
# ANTS-5560 — the self-updater's generated key header and optional libsodium.
target_include_directories(ants_dialogs_lib PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
if(SODIUM_FOUND)
    target_link_libraries(ants_dialogs_lib PRIVATE PkgConfig::SODIUM)
    target_compile_definitions(ants_dialogs_lib PRIVATE ANTS_HAVE_LIBSODIUM=1)
endif()

if(LUA_FOUND)
    add_library(ants_lua_lib STATIC
        src/luaengine.cpp
        src/pluginmanager.cpp
    )
    target_link_libraries(ants_lua_lib
        # ANTS-4932 § 2.2 — the window-free core, so ants-mcpd can link this.
        PUBLIC  ants_mcpcore_lib ${LUA_LIBRARIES}
        PRIVATE ants_warnings)
    target_include_directories(ants_lua_lib PUBLIC ${LUA_INCLUDE_DIRS})
    target_compile_definitions(ants_lua_lib PUBLIC ANTS_LUA_PLUGINS=1)
    # ANTS-4932 — the registry's project_query handler calls
    # LuaEngine::projectQueryVerb; the reverse edge of the one above, for the
    # reason given beside ants_audit_lib.
    target_link_libraries(ants_mcpcore_lib PUBLIC ants_lua_lib)
    set_target_properties(ants_lua_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
    message(STATUS "Lua ${LUA_VERSION} found — plugin system enabled")
else()
    message(STATUS "Lua 5.4 or newer not found — plugin system disabled")
endif()

# ANTS-1553 — make ANTS_UNITY_BUILD=ON viable end-to-end: unity only on
# the libs that are ALWAYS linked in full.
#
# CMAKE_UNITY_BUILD batches each STATIC lib's TUs into a few coarse
# unity_N.o. That breaks the test bundles that link only a SUBSET of the
# lib stack via selective `--start-group`: ants_core_lib / ants_vt_lib /
# ants_audit_lib / ants_lua_lib are each linked alone (with core) by
# test_core / test_vt / test_audit / test_lua. Coarsening their objects
# drags cross-lib references those bundles do NOT link — chiefly core's
# aggregated AUTOMOC (mocs_compilation.cpp bundles EVERY core QObject's
# metaobject, so referencing one — e.g. vt's TerminalWidget touching
# VtStream — pulls the whole moc, which references RemoteControl reaching
# up into MainWindow/RoadmapDialog/AuditEngine) → dangling externals →
# broken link. Pre-unity each TU was its own .o island, so the selective
# pull never reached those symbols.
#
# So opt the subset-linked libs below OUT of unity; they stay per-TU
# exactly as a non-unity build. chrome / claude / dialogs / audit_dialog are only ever linked in
# FULL (the full-stack bundles + the main exe), so their unity coarsening
# always resolves — and they are the Widgets-heavy, RAM-hungry cc1plus
# instances where unity pays off most. No-op unless ANTS_UNITY_BUILD=ON.
# ANTS-3808 § 4 — ants_roadmapparse_lib is subset-linked by the same test
# bundles core is, so unity must not coarsen it either.
set(_ants_subset_linked_libs ants_core_lib ants_vt_lib ants_audit_lib
                             ants_roadmapparse_lib ants_mcpcore_lib)
if(LUA_FOUND)
    list(APPEND _ants_subset_linked_libs ants_lua_lib)
endif()
set_target_properties(${_ants_subset_linked_libs} PROPERTIES UNITY_BUILD OFF)

if(LayerShellQt_FOUND)
    message(STATUS "LayerShellQt found — Wayland-native Quake-mode enabled")
else()
    message(STATUS "LayerShellQt not found — Quake-mode on Wayland falls back to the Qt toplevel path")
endif()

# ---------------------------------------------------------------------------
# Main executable (ANTS-1217 Phase 1)
# ---------------------------------------------------------------------------
# Just main.cpp — every other src/*.cpp is in a STATIC library above and is
# reached transitively through target_link_libraries.
add_executable(ants-terminal src/main.cpp)
# The whole terminal: every library a target needs once it reaches
# mainwindow.cpp. ants-terminal, the full-stack test bundles and the benches
# that drive real widgets all link this one list, inside --start-group:
# ANTS-1444, the static-lib graph has symbol cycles (chrome↔claude↔dialogs
# via mainwindow.cpp, plus chrome↔audit_dialog via the AuditDialog ctor), so
# GNU ld/lld must re-scan until every symbol resolves. An ordered link
# resolved under mold here and failed on the Qt 6.2 floor's GNU ld.
# ants_roadmapstore_lib is named although ants_core_lib links it: that link
# is PRIVATE, so it would land outside the group (ANTS-3809) and bring none
# of Qt6::Sql's include dirs (ANTS-3793). main.cpp calls
# RoadmapExport::runExportCommand() before QApplication exists (ANTS-3794).
set(ANTS_FULL_STACK_LIBS
    ants_chrome_lib ants_vt_lib ants_core_lib
    ants_claude_lib ants_dialogs_lib ants_audit_lib ants_audit_dialog_lib
    ants_roadmapstore_lib
    $<$<BOOL:${LUA_FOUND}>:ants_lua_lib>)
# ants_warnings is an INTERFACE flag lib and stays outside the group.
target_link_libraries(ants-terminal PRIVATE
    -Wl,--start-group ${ANTS_FULL_STACK_LIBS} -Wl,--end-group
    ants_warnings
)

# Precompile Qt headers. Qt headers dominate per-TU compile cost (~200-300
# MiB working set in cc1plus) and are pulled in by nearly every .cpp under
# src/. PCH cuts that 30-50%, which keeps the build under RAM+swap on 32 GiB
# hosts as the source tree grows. Only Qt headers go in, so no project edit
# invalidates the PCH.
#
# ANTS-1550 extends PCH from main.cpp's lone TU to every STATIC lib (where
# the bulk of compile time lives). Each lib builds its own PCH once and
# every .cpp inside reuses it — REUSE_FROM is avoided because per-lib
# compile flags drift (ANTS_LUA_PLUGINS / ANTS_WAYLAND_LAYER_SHELL /
# OpenGLWidgets define) would invalidate a single shared PCH.
# ANTS-2107, ANTS-7986 — rebuild the precompiled headers when the compiler
# changes. GCC rejects one another build of itself made ("created by a different
# GCC executable"), and a GCC 15 update crashed cc1plus on them. Neither CMake
# nor ccache notices: a distro rebuild of GCC can keep the version, the file date
# and the size. So every precompiled header includes this file, whose text
# follows cc1plus's contents. Read at configure time.
set(_ants_toolchain_id "${CMAKE_CXX_COMPILER_ID}${CMAKE_CXX_COMPILER_VERSION}")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    execute_process(
        COMMAND ${CMAKE_CXX_COMPILER} -print-prog-name=cc1plus
        OUTPUT_VARIABLE _ants_cc1plus OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(_ants_cc1plus AND EXISTS "${_ants_cc1plus}")
        file(SHA256 "${_ants_cc1plus}" _ants_cc1plus_hash)
        string(APPEND _ants_toolchain_id "_${_ants_cc1plus_hash}")
    endif()
endif()
string(MAKE_C_IDENTIFIER "${_ants_toolchain_id}" _ants_toolchain_id)
set(ANTS_TOOLCHAIN_HEADER "${CMAKE_BINARY_DIR}/ants_toolchain.h")
# A declaration, not a comment or a macro: ccache hashes preprocessed text.
file(CONFIGURE OUTPUT "${ANTS_TOOLCHAIN_HEADER}"
     CONTENT "#pragma once\nstruct AntsToolchain_${_ants_toolchain_id};\n")

# ANTS-2107 — the Qt headers src/ and tests/ include most often, not the
# QtCore/QtGui/QtWidgets aggregates. Measured 2026-10-19 on 16 sampled TUs:
# the PCH shrank from 373 MB to 256 MB, cc1plus's peak RSS dropped by 150 to
# 180 MB, and 15 of the 16 compiled faster (sum 19.2 s to 17.4 s on the
# 10 outside ants_mcpcore_lib). A header used by few TUs is left out: each
# one costs every TU that loads the PCH. mainwindow_menus.cpp, the heaviest
# widget user sampled, is 0.27 s slower.
set(ANTS_QT_PCH_HEADERS
    <QtCore/QByteArray> <QtCore/QChar> <QtCore/QCoreApplication>
    <QtCore/QCryptographicHash> <QtCore/QDate> <QtCore/QDateTime>
    <QtCore/QDir> <QtCore/QDirIterator> <QtCore/QElapsedTimer>
    <QtCore/QEvent> <QtCore/QFile> <QtCore/QFileInfo> <QtCore/QHash>
    <QtCore/QIODevice> <QtCore/QJsonArray> <QtCore/QJsonDocument>
    <QtCore/QJsonObject> <QtCore/QJsonParseError> <QtCore/QJsonValue>
    <QtCore/QList> <QtCore/QMap> <QtCore/QMutex> <QtCore/QObject>
    <QtCore/QPair> <QtCore/QPointer> <QtCore/QProcess>
    <QtCore/QProcessEnvironment> <QtCore/QRegularExpression>
    <QtCore/QSaveFile> <QtCore/QScopeGuard> <QtCore/QSet>
    <QtCore/QStandardPaths> <QtCore/QString> <QtCore/QStringList>
    <QtCore/QTemporaryDir> <QtCore/QTextStream> <QtCore/QThread>
    <QtCore/QTimer> <QtCore/QUrl> <QtCore/QUuid> <QtCore/QVariant>
    <QtCore/QVector>
    <QtGui/QColor> <QtGui/QKeyEvent> <QtGui/QPainter>
    <QtWidgets/QApplication> <QtWidgets/QDialog> <QtWidgets/QHBoxLayout>
    <QtWidgets/QLabel> <QtWidgets/QLineEdit> <QtWidgets/QListWidget>
    <QtWidgets/QMessageBox> <QtWidgets/QPushButton> <QtWidgets/QScrollBar>
    <QtWidgets/QSplitter> <QtWidgets/QStatusBar> <QtWidgets/QVBoxLayout>
    <QtWidgets/QWidget>
)

function(ants_apply_qt_pch tgt)
    target_precompile_headers(${tgt} PRIVATE
        "${ANTS_TOOLCHAIN_HEADER}" ${ANTS_QT_PCH_HEADERS})
endfunction()

ants_apply_qt_pch(ants-terminal)
ants_apply_qt_pch(ants_core_lib)
# ANTS-4932 — no QtGui / QtWidgets here: INV-1 keeps this library window-free.
target_precompile_headers(ants_mcpcore_lib PRIVATE
    "${ANTS_TOOLCHAIN_HEADER}" <QtCore/QtCore>)
ants_apply_qt_pch(ants_vt_lib)
ants_apply_qt_pch(ants_chrome_lib)
ants_apply_qt_pch(ants_claude_lib)
ants_apply_qt_pch(ants_audit_lib)
ants_apply_qt_pch(ants_audit_dialog_lib)
ants_apply_qt_pch(ants_dialogs_lib)
if(LUA_FOUND)
    ants_apply_qt_pch(ants_lua_lib)
endif()

# ANTS-1116 v1 — optional `ants-helper` CLI binary. Default OFF
# until ANTS-1120 measurement validates the token-saving claim.
option(ANTS_ENABLE_HELPER_CLI
    "Build the ants-helper local-subagent CLI binary (ANTS-1116 v1)"
    OFF)
if(ANTS_ENABLE_HELPER_CLI)
    add_library(ants_helper_lib STATIC src/antshelper.cpp)
    target_link_libraries(ants_helper_lib
        PUBLIC  Qt6::Core
        PRIVATE ants_warnings)
    target_include_directories(ants_helper_lib PUBLIC src)
    set_target_properties(ants_helper_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)

    add_executable(ants-helper src/antshelpermain.cpp)
    target_link_libraries(ants-helper PRIVATE ants_helper_lib ants_warnings)
endif()

# Sanitizer support (development builds). Applied via the shared
# ants_warnings INTERFACE so every lib + the main exe pick it up
# consistently. The link side still attaches to the executable directly
# because INTERFACE link options on a chain of STATIC libs only reach
# the final consumer.
option(ANTS_SANITIZERS "Enable ASan+UBSan for debugging" OFF)
if(ANTS_SANITIZERS)
    target_compile_options(ants_warnings INTERFACE
        -fsanitize=address,undefined -fno-omit-frame-pointer
        # ANTS-5195 — -g1 keeps file:line in sanitizer stack traces but drops
        # local-variable info. Measured 2026-09-25: split debug files 0.59 ->
        # 0.15 GiB, test_claude 677 -> 524 MB. It follows Debug's `-g` on the
        # command line, so it wins. (-O1, ANTS-5196, measured no faster
        # sanitized suite here and was not kept.)
        -g1)
    # Match link option to compile option: every consumer of ants_warnings
    # (main exe + test bundles) needs the sanitizer runtime libs pulled in
    # by the linker, otherwise STATIC-lib .o files instrumented with
    # __asan_*/__ubsan_* calls fail to link with "undefined reference".
    # Pre-1217 ANTS_SANITIZERS predated the STATIC-lib refactor; the
    # global add_compile_options/add_link_options handled this implicitly.
    target_link_options(ants_warnings INTERFACE
        -fsanitize=address,undefined)
endif()
target_link_libraries(ants-terminal PRIVATE ants_link_hardening)
set_target_properties(ants-terminal PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ANTS-5734 § 2.3 — the vendored tree-sitter runtime and grammars, and the
# trace engine. Both link into ants-mcpd and test_trace only, never
# ants-terminal, so a grammar fix needs no terminal relaunch. The vendored
# files are refreshed by tools/vendor-grammars.sh; the build fetches nothing.
# Generated C we do not maintain: no ants_warnings, -w, no unity batching
# (each parser.c defines the same static names).
set(_ants_ts_grammars c cpp python bash lua glsl javascript typescript tsx rust go java
    c_sharp ruby qmljs make css scala zig julia objc kotlin cmake haskell r nix
    php ocaml ocaml_interface elixir dart swift perl sql)
# A grammar vendored with keep_layout (MANIFEST.json) sits at its repository
# path, so its scanner finds its own repository's common/scanner.h.
set(_ants_ts_dir_php php/php)
set(_ants_ts_dir_ocaml ocaml/grammars/ocaml)
set(_ants_ts_dir_ocaml_interface ocaml_interface/grammars/interface)
set(_ants_ts_sources third_party/tree-sitter/lib/src/lib.c)
foreach(_g IN LISTS _ants_ts_grammars)
    set(_src third_party/tree-sitter-grammars/${_g}/src)
    if(DEFINED _ants_ts_dir_${_g})
        set(_src third_party/tree-sitter-grammars/${_ants_ts_dir_${_g}}/src)
    endif()
    list(APPEND _ants_ts_sources ${_src}/parser.c)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_src}/scanner.c")
        list(APPEND _ants_ts_sources ${_src}/scanner.c)
        # A shared common/scanner.h (typescript, php, ocaml) includes
        # "tree_sitter/parser.h" as though it sat in the grammar's src/.
        set_source_files_properties(${_src}/scanner.c PROPERTIES INCLUDE_DIRECTORIES
            "${CMAKE_CURRENT_SOURCE_DIR}/${_src}")
    endif()
endforeach()
add_library(ants_treesitter_lib STATIC ${_ants_ts_sources})
target_include_directories(ants_treesitter_lib
    PUBLIC  third_party/tree-sitter/lib/include
    PRIVATE third_party/tree-sitter/lib/src)
target_compile_definitions(ants_treesitter_lib PRIVATE
    _POSIX_C_SOURCE=200112L _DEFAULT_SOURCE)
target_compile_options(ants_treesitter_lib PRIVATE
    -w ${ANTS_HARDENING_COMPILE_FLAGS})
set_target_properties(ants_treesitter_lib PROPERTIES
    C_STANDARD 11 UNITY_BUILD OFF POSITION_INDEPENDENT_CODE ON)

add_library(ants_trace_lib STATIC
    src/trace/asmrows.cpp
    src/trace/languages.cpp
    src/trace/queries.cpp
    src/trace/predicates.cpp
    src/trace/extract.cpp
    src/trace/depth.cpp
    src/trace/trace.cpp
    src/trace/traceverb.cpp
)
target_include_directories(ants_trace_lib PUBLIC src)
# ProjectSettings, FocusedTest, SpecParse, PathValidation and RoadmapParse
# are ants_mcpcore_lib's; nothing there links back to this library.
target_link_libraries(ants_trace_lib
    PUBLIC  ants_treesitter_lib ants_mcpcore_lib Qt6::Core
    PRIVATE ants_warnings)
set_target_properties(ants_trace_lib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# § 2.4 — the built-in query files, as :/trace-queries/<lang>.scm. The target
# form links an object library, so the resources survive static linking.
set(_ants_trace_queries)
foreach(_g IN LISTS _ants_ts_grammars)
    list(APPEND _ants_trace_queries assets/trace-queries/${_g}.scm)
endforeach()
qt_add_resources(ants_trace_lib "trace_queries"
    PREFIX "/trace-queries"
    BASE "assets/trace-queries"
    FILES ${_ants_trace_queries})

# ANTS-4932 — ants-mcpd: the project-scoped MCP verbs over stdio. The MCP client
# launches it, so a rebuild reaches a session on its next reconnect with no
# terminal relaunch. No GUI library in its link closure (spec INV-1). The group
# resolves the mcpcore <-> audit and mcpcore <-> lua references both ways.
add_executable(ants-mcpd src/mcpdmain.cpp)
target_link_libraries(ants-mcpd PRIVATE
    -Wl,--start-group
    ants_trace_lib   # ANTS-5734 — trace: mcpd-only, never ants-terminal
    ants_mcpcore_lib
    ants_audit_lib
    ants_roadmapstore_lib
    $<$<BOOL:${LUA_FOUND}>:ants_lua_lib>
    -Wl,--end-group
    ants_warnings
    ants_link_hardening
)
target_precompile_headers(ants-mcpd PRIVATE
    "${ANTS_TOOLCHAIN_HEADER}" <QtCore/QtCore>)
set_target_properties(ants-mcpd PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(LUA_FOUND)
    target_compile_definitions(ants-mcpd PRIVATE ANTS_LUA_PLUGINS=1)
endif()
# ANTS-6728 — each build refreshes the copy launch.sh installed, if any.
add_custom_command(TARGET ants-mcpd POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DSRC=$<TARGET_FILE:ants-mcpd>
            -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DBINARY_DIR=${CMAKE_BINARY_DIR}
            -DSANITIZERS=${ANTS_SANITIZERS}
            -P ${CMAKE_SOURCE_DIR}/cmake/RefreshRunCopy.cmake
    VERBATIM)

# ANTS-5428 — signs an OSC 133 marker with the key read from stdin, so the
# shell integration never puts the key on a command line.
add_executable(ants-osc133-sign src/osc133signmain.cpp)
target_link_libraries(ants-osc133-sign PRIVATE
    Qt6::Core ants_warnings ants_link_hardening)
set_target_properties(ants-osc133-sign PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ANTS-7223 — the window request_secret opens. A program of its own: ants-mcpd
# links no GUI library, and no long-lived process then holds the value.
add_executable(ants-secret-box src/secretboxmain.cpp)
target_link_libraries(ants-secret-box PRIVATE
    -Wl,--start-group ants_vt_lib ants_core_lib ants_mcpcore_lib -Wl,--end-group
    ants_warnings ants_link_hardening)
set_target_properties(ants-secret-box PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_dependencies(ants-mcpd ants-secret-box)   # one build's pair, side by side

include(GNUInstallDirs)

install(TARGETS ants-terminal ants-mcpd ants-osc133-sign ants-secret-box
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# ---------------------------------------------------------------------------
# Desktop integration — freedesktop.org spec + AppStream metainfo
# ---------------------------------------------------------------------------
# Reverse-DNS naming (za.co.antsprojectshub.AntsTerminal) is what AppStream and .desktop both
# expect — `launchable` in the metainfo ties the two files together by the
# shared stem. Installed under share/ so distro packagers can override with
# DESTDIR for split-staging builds.
install(FILES packaging/linux/za.co.antsprojectshub.AntsTerminal.desktop
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)

install(FILES packaging/linux/za.co.antsprojectshub.AntsTerminal.metainfo.xml
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/metainfo)

# Hicolor icon theme — six sizes. Install each under the matching
# <size>x<size>/apps/ subdir and RENAME to the generic `ants-terminal.png`
# so the .desktop `Icon=ants-terminal` lookup resolves via the standard
# icon-theme index at runtime.
foreach(_sz IN ITEMS 16 32 48 64 128 256)
    install(FILES assets/ants-terminal-${_sz}.png
            DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/${_sz}x${_sz}/apps
            RENAME ants-terminal.png)
endforeach()

# Man page (section 1 — user commands). Source-of-truth groff lives under
# packaging/linux/; CMake places it at the GNU-standard mandir. man-db /
# mandoc / less-via-man pick it up automatically once the install root is
# on MANPATH (true for /usr and /usr/local out of the box).
install(FILES packaging/linux/ants-terminal.1
        DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)

# Shell completions (bash / zsh / fish). Hand-written for the current
# QCommandLineParser surface (-h/-v/--quake/--dropdown/--new-plugin); each
# file is installed to the conventional vendor location for its shell so
# distro packages don't have to relocate them:
#   bash → ${datarootdir}/bash-completion/completions/ants-terminal
#   zsh  → ${datarootdir}/zsh/site-functions/_ants-terminal
#   fish → ${datarootdir}/fish/vendor_completions.d/ants-terminal.fish
# All three are auto-discovered without requiring the user to source
# anything by hand.
install(FILES packaging/completions/ants-terminal.bash
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/bash-completion/completions
        RENAME ants-terminal)
install(FILES packaging/completions/_ants-terminal
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/zsh/site-functions)
install(FILES packaging/completions/ants-terminal.fish
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/fish/vendor_completions.d)

# OSC 133 shell-integration hook scripts (0.7.0). HMAC-signed shell hooks
# the user sources from ~/.bashrc / ~/.zshrc to authenticate OSC 133
# markers against the verifier in TerminalGrid. See
# packaging/shell-integration/README.md for setup + threat model. Sourced
# manually by the user (not auto-loaded) so they can opt in per shell
# per machine — the verifier is silent unless $ANTS_OSC133_KEY is set.
install(FILES packaging/shell-integration/ants-osc133.bash
              packaging/shell-integration/ants-osc133.zsh
              packaging/shell-integration/README.md
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/ants-terminal/shell-integration)

# ANTS-6708 — the Claude Code hook pack, which the welcome dialog and Settings
# copy into ~/.claude/hooks/ (src/claudesetup.cpp, installHookPack).
install(DIRECTORY hooks/
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/ants-terminal/claude-hooks
        USE_SOURCE_PERMISSIONS
        FILES_MATCHING PATTERN "*.sh" PATTERN "README.md")

# ANTS-6826 — model prices for session_cost's dollar estimate, re-read on every
# call (src/sessioncostverb.cpp, pricesFile).
install(FILES share/ants-terminal/model-prices.json
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/ants-terminal)

# ANTS-5570 — the Claude Code workflow pack (a copy of claude-config's
# ants-workflow plugin) that the Settings switch installs
# (src/workflowpack.cpp). Refreshed by tools/sync-workflow-pack.sh.
install(DIRECTORY share/ants-terminal/claude-workflow
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/ants-terminal
        USE_SOURCE_PERMISSIONS)

# ANTS-5734 § 5 — ants-mcpd carries the vendored tree-sitter runtime and
# grammars, and MIT asks for each notice to travel with the copy.
install(FILES third_party/tree-sitter/LICENSE
        DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/ants-terminal/licenses
        RENAME LICENSE.tree-sitter)
foreach(_g IN LISTS _ants_ts_grammars)
    install(FILES third_party/tree-sitter-grammars/${_g}/LICENSE
            DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/ants-terminal/licenses
            RENAME LICENSE.tree-sitter-${_g})
    # Apache-2.0 asks for a NOTICE file to travel too (elixir).
    install(FILES third_party/tree-sitter-grammars/${_g}/NOTICE
            DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/ants-terminal/licenses
            RENAME NOTICE.tree-sitter-${_g} OPTIONAL)
endforeach()

# ANTS-5617 — demoreel, the headless demo recorder, shipped whole and pinned.
# Vendored rather than fetched: OBS and Flathub build with no network. Outside
# PATH; callers run it by absolute path. python3, Xvfb, xauth, ffmpeg,
# xdotool and dbus-daemon are optional at run time (`demoreel check` names what is missing).
# The hash is checked at configure time so the file cannot drift from the pin.
# Each demoreel release: replace the script, LICENSE and po/*.po in
# third_party/demoreel/ (the script reads its translations from po/ beside it)
# and update the two values below.
option(ANTS_BUNDLE_DEMOREEL "Install the bundled demoreel recorder" ON)
if(ANTS_BUNDLE_DEMOREEL)
    set(ANTS_DEMOREEL_VERSION "1.1.0")
    set(ANTS_DEMOREEL_SHA256
        "64377dad0c9245cbd78597c35353df733ecd98418261b00135195d25cb3a23df")
    set(_demoreel "${CMAKE_CURRENT_SOURCE_DIR}/third_party/demoreel/demoreel")
    file(SHA256 "${_demoreel}" _demoreel_sha)
    if(NOT _demoreel_sha STREQUAL ANTS_DEMOREEL_SHA256)
        message(FATAL_ERROR "third_party/demoreel/demoreel does not match the "
                "pinned v${ANTS_DEMOREEL_VERSION} sha256 (got ${_demoreel_sha})")
    endif()
    install(PROGRAMS "${_demoreel}"
            DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/ants-terminal
            COMPONENT demoreel)
    # MIT asks for the notice to travel with the copy; the script has none.
    install(FILES third_party/demoreel/LICENSE
            DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/ants-terminal
            RENAME LICENSE.demoreel
            COMPONENT demoreel)
    install(DIRECTORY third_party/demoreel/po
            DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/ants-terminal
            COMPONENT demoreel)
endif()

# ANTS-5629 — cc-job runs a long command in its own systemd --user unit, so
# relaunching Ants does not kill it. On PATH, because Claude Code sessions
# call it by name. Needs systemd --user; Konsole for `watch` only. Off in the
# Flatpak, whose sandbox cannot reach the host's user manager.
option(ANTS_INSTALL_CC_JOB "Install the cc-job long-command runner" ON)
if(ANTS_INSTALL_CC_JOB)
    install(PROGRAMS packaging/cc-job/cc-job
            DESTINATION ${CMAKE_INSTALL_BINDIR}
            COMPONENT cc-job)
endif()

# ---------------------------------------------------------------------------
# Tests — audit rule fixtures (ctest)
# ---------------------------------------------------------------------------
# Shell-based harness that runs each audit grep pattern against a small
# fixture tree and asserts the expected match counts. Keeps the rule
# regexes in sync with src/auditdialog.cpp; CI runs `ctest` after the
# build to catch drift.
#
# Default ON since 2026-05-10 (ANTS-1217 Phase 7): the per-test
# add_executable sprawl that originally forced this OFF was drained by
# Phases 2–6 — 141 standalone test binaries → 7–9 GoogleTest bundle
# binaries with `gtest_discover_tests`. Combined with the
# `compile_pool=max(2, nproc/4)` JOB_POOLS cap above, a default
# `cmake -B build && cmake --build build` no longer trips earlyoom on
# 32 GiB hosts. Pass `-DANTS_TESTS=OFF` to opt out (e.g. for a fast
# main-exe-only iteration).
option(ANTS_TESTS "Build tests (includes audit rule regression tests)" ON)
if(ANTS_TESTS)
    enable_testing()

    # ---- ANTS-1217 Phase 2 — GoogleTest plumbing ----
    # System pkg first (Tumbleweed gtest-devel, Ubuntu 24.04 libgtest-dev).
    # Floor 1.13 — DISCOVERY_MODE PRE_TEST semantics.
    # FetchContent fallback only fires on hosts without a usable system pkg.
    find_package(GTest 1.13 QUIET)
    if(NOT GTest_FOUND)
        message(STATUS "System GTest >=1.13 not found — falling back to FetchContent v1.18.0")
        include(FetchContent)
        FetchContent_Declare(googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG        v1.18.0)
        set(BUILD_GMOCK    OFF CACHE BOOL "" FORCE)
        set(INSTALL_GTEST  OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    else()
        message(STATUS "GTest ${GTest_VERSION} found — using system package")
    endif()
    include(GoogleTest)

    # Registers a bundle's tests with ctest, one entry per TEST().
    #
    # TIMEOUT is a HANG detector, not a performance budget, and 10s was
    # calibrated against Release only. Under ANTS_SANITIZERS the same
    # tests run several times slower — measured 2026-07-31 in build-asan:
    # McpWorkspaceSearch.WiringContract 14.05s, EveryToolDeclaresSelection
    # Hint 11.12s, Osc8ApcMemoryCaps.ApcOverflowDropped 10.17s, all three
    # of them Release-fast and all three over the 10s cap. CI's build-asan
    # job passes them only on its runner being marginally quicker, so this
    # was a red build waiting for a slower runner. 60s still terminates a
    # genuine hang promptly; it just stops killing a sanitized build for
    # being sanitized. One slow test gets its own TIMEOUT in
    # tests/slow_test_timeouts.cmake (ANTS-3658), not here: DISCOVERY_MODE
    # PRE_TEST means no test exists at configure time for
    # set_tests_properties to name. DISCOVERY_TIMEOUT is the same hang
    # detector for the listing run: its 5s default killed test_claude's
    # listing once on a memory-starved host (0.1s when re-timed). 60s then
    # killed build-asan's on a busy spinning disk: evicted from the page
    # cache, the 600 MB binary took 39s to list with 0.65s of CPU (ANTS-6331).
    # 300s matches ci.yml's per-test --timeout.
    #
    # Under ANTS_SANITIZERS the cap is 180s: on a busy machine 60s stopped
    # DuplicateBlocks.Ants7371GroupsDoNotDependOnTheHashSeed, which takes 40s
    # there on its own (2026-12-25).
    set(ANTS_TEST_HANG_LIMIT 60)
    if(ANTS_SANITIZERS)
        set(ANTS_TEST_HANG_LIMIT 180)
    endif()
    function(ants_discover_bundle_tests name)
        gtest_discover_tests(${name}
            DISCOVERY_MODE PRE_TEST
            DISCOVERY_TIMEOUT 300
            PROPERTIES LABELS "features;fast" TIMEOUT ${ANTS_TEST_HANG_LIMIT})
        set_property(GLOBAL APPEND PROPERTY ANTS_TEST_BUNDLES ${name})
    endfunction()

    # GUI bundle helper. The Qt6::Widgets link surface comes through
    # transitively from each ants_*_lib (PUBLIC).
    #
    # The internal ants_*_lib graph has cycles (chrome ↔ claude ↔ dialogs
    # via mainwindow.cpp's calls into all three). GNU ld scans archives
    # left-to-right and won't revisit, so wrap the bundle's static libs in
    # `--start-group/--end-group` so the linker keeps re-scanning until
    # all symbols resolve. Cheap at the handful of archives a bundle links.
    function(ants_add_gui_bundle name)
        cmake_parse_arguments(B "" "" "LIBS;SOURCES" ${ARGN})
        add_executable(${name} tests/bundle_main_gui.cpp ${B_SOURCES})
        # ANTS-1550 — opt out of CMAKE_UNITY_BUILD for test bundles.
        # Each tests/features/*/test_*.cpp defines its own `static int
        # runMain()` + anonymous-namespace `slurp` / `expect_*` helpers;
        # unifying multiple of them into one TU produces redefinition
        # errors, so the bundles stay on the per-TU path.
        set_target_properties(${name} PROPERTIES UNITY_BUILD OFF)
        target_link_libraries(${name} PRIVATE
            -Wl,--start-group ${B_LIBS} -Wl,--end-group
            ants_warnings GTest::gtest)
        # ANTS-1382: tests/_support/expect.h is included by feature
        # tests via "../../_support/expect.h" — relative path resolves
        # without an explicit -I, but we add tests/ on the include path
        # too so future helpers under tests/_support/ can be referenced
        # by short name.
        target_include_directories(${name} PRIVATE
            ${CMAKE_SOURCE_DIR}/tests)
        # ANTS-1373/1368: do NOT REUSE_FROM ants-terminal's PCH. Its flag
        # set differs from a bundle's, so cc1plus rejects it on every
        # bundle TU with `-Winvalid-pch`.
        # ANTS-1383: each bundle builds its own PCH instead, as the libs
        # do. The bundles now hold hundreds of TUs; the PCH cut the mean TU
        # compile of test_core + test_claude from 3.9 s to 2.9 s, and their
        # cold wall time from 484 s to 371 s (ccache off, 2026-10-19).
        ants_apply_qt_pch(${name})
        ants_discover_bundle_tests(${name})
    endfunction()

    # Core-only bundle helper — Qt::Core only, no Widgets. Its own QtCore
    # PCH (ANTS-1383), not ants-terminal's (a different flag set).
    function(ants_add_core_bundle name)
        cmake_parse_arguments(B "" "" "LIBS;SOURCES" ${ARGN})
        add_executable(${name} tests/bundle_main_core.cpp ${B_SOURCES})
        # ANTS-1550 — same opt-out as the GUI bundle: anonymous-namespace
        # / static helpers across test files collide under Unity.
        set_target_properties(${name} PROPERTIES UNITY_BUILD OFF)
        target_link_libraries(${name} PRIVATE
            ${B_LIBS} ants_warnings GTest::gtest Qt6::Core)
        target_include_directories(${name} PRIVATE
            ${CMAKE_SOURCE_DIR}/tests)
        target_precompile_headers(${name} PRIVATE
            "${ANTS_TOOLCHAIN_HEADER}" <QtCore/QtCore>)
        ants_discover_bundle_tests(${name})
    endfunction()

    # ANTS-3841 — gtest_discover_tests uses DISCOVERY_MODE PRE_TEST, so no
    # individual test exists at configure time for set_tests_properties to
    # name, and the guard would only ever run in a clean environment where it
    # passes without exercising anything. Register it a second time with the
    # redirecting variables pointed at a decoy: THIS is the entry that goes red
    # if the scrub in tests/_support/git_env_guard.h is removed.
    #
    # The decoy path is never created. If the scrub fails, `git init` builds a
    # repository there and the fixture assertion fails — which is the point.
    # ENVIRONMENT_MODIFICATION would say this more directly but needs CMake
    # 3.22; this project's floor is 3.20.
    # The decoy work tree must EXIST, or git refuses before it can be
    # diverted and INV-2 fails on its setup assertion instead of on the
    # behavioural one. We want the red to say "init landed outside the
    # fixture", not "git could not start".
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ants-git-env-decoy)
    add_test(NAME git_env_guard_polluted
             COMMAND test_core --gtest_filter=GitEnvGuard.*)
    set_tests_properties(git_env_guard_polluted PROPERTIES
        ENVIRONMENT
            "GIT_DIR=${CMAKE_CURRENT_BINARY_DIR}/ants-git-env-decoy/.git;GIT_WORK_TREE=${CMAKE_CURRENT_BINARY_DIR}/ants-git-env-decoy;GIT_INDEX_FILE=${CMAKE_CURRENT_BINARY_DIR}/ants-git-env-decoy/index;GIT_COMMON_DIR=${CMAKE_CURRENT_BINARY_DIR}/ants-git-env-decoy;GIT_OBJECT_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/ants-git-env-decoy/objects"
        LABELS "features;fast"
        TIMEOUT 60)

    add_test(NAME audit_rule_fixtures
             COMMAND bash ${CMAKE_SOURCE_DIR}/tests/audit_self_test.sh)
    set_tests_properties(audit_rule_fixtures PROPERTIES
        LABELS "audit;fast"
        TIMEOUT 30)

    # ANTS-4118 — the pre-push hook's build-asan cost gate (cold-tree refusal,
    # interrupt marker, hatch announcement). Drives the real hook with stubbed
    # ctest/cmake/ninja; see tests/features/prepush_asan_gate/spec.md.
    add_test(NAME prepush_asan_gate
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/prepush_asan_gate/test_prepush_asan_gate.sh")
    set_tests_properties(prepush_asan_gate PROPERTIES
        LABELS "features;fast"
        TIMEOUT ${ANTS_TEST_HANG_LIMIT}
        SKIP_RETURN_CODE 77
        ENVIRONMENT "PREPUSH_HOOK=${CMAKE_CURRENT_SOURCE_DIR}/tools/local-ci.sh")

    # ANTS-7225 — the add-on that hides secret values from Claude, run under
    # Node; see tests/features/secret_masking/spec.md. No skip: without node it fails.
    add_test(NAME secret_masking
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/secret_masking/test_secret_masking.sh")
    set_tests_properties(secret_masking PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-5182 — the add-on's half of the plan pill, under Node too.
    add_test(NAME plan_usage_add_on
             COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/plan_usage/test_limits.mjs")
    set_tests_properties(plan_usage_add_on PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-7212, ANTS-6727 — what the add-on does when Ants asks.
    add_test(NAME claude_requests_add_on
             COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/claude_compact_button/test_requests.mjs")
    set_tests_properties(claude_requests_add_on PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-5164 — when the add-on says that Claude goes round in circles.
    add_test(NAME claude_repeats_add_on
             COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/claude_repeats/test_repeats.mjs")
    set_tests_properties(claude_repeats_add_on PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-5185 — how the add-on gives Claude the user's notes.
    add_test(NAME claude_notes_add_on
             COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/claude_notes/test_notes.mjs")
    set_tests_properties(claude_notes_add_on PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-8109 — how the add-on asks Ants a permission question.
    add_test(NAME claude_permission_add_on
             COMMAND node "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/claude_permission_notice/test_permission.mjs")
    set_tests_properties(claude_permission_add_on PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-7912 — Ants' copy of Intelligent UI: the licence hash (INV-10),
    # the template (INV-7) and the resume button (INV-8); see
    # tests/features/plugin_ants_intelligent_ui/spec.md.
    add_test(NAME plugin_ants_intelligent_ui
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/plugin_ants_intelligent_ui/test_plugin_ants_intelligent_ui.sh")
    set_tests_properties(plugin_ants_intelligent_ui PROPERTIES
        LABELS "plugin"
        TIMEOUT 300
        SKIP_RETURN_CODE 77)

    # ANTS-6631 — tools/check-shipped-coverage.sh's argument and path
    # quoting; see tests/features/shipped_coverage_args/spec.md.
    add_test(NAME shipped_coverage_args
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/shipped_coverage_args/test_shipped_coverage_args.sh")
    set_tests_properties(shipped_coverage_args PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-6060 — tools/check-standards-index.sh matches a link's whole
    # target; see tests/features/standards_index/spec.md.
    add_test(NAME standards_index
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/standards_index/test_standards_index.sh")
    set_tests_properties(standards_index PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-6062 — tools/check-standard-mirrors.sh --write fails when a mirror
    # cannot be rewritten; see tests/features/standard_mirrors/spec.md.
    add_test(NAME standard_mirrors
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/standard_mirrors/test_standard_mirrors.sh")
    set_tests_properties(standard_mirrors PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-6063 and on — the roadmap Python tools follow the app's rules; see
    # tests/features/roadmap_python_tools/spec.md.
    add_test(NAME roadmap_python_tools
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/roadmap_python_tools/test_roadmap_python_tools.sh")
    set_tests_properties(roadmap_python_tools PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-6656 — tools/check-roadmap.sh's --allow ids match literally; see
    # tests/features/check_roadmap_allow/spec.md.
    add_test(NAME check_roadmap_allow
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/check_roadmap_allow/test_check_roadmap_allow.sh")
    set_tests_properties(check_roadmap_allow PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-3647 — tools/check-line-citations.sh refuses a new path:line
    # citation in docs/specs/ or docs/standards/; see
    # tests/features/check_line_citations/spec.md.
    add_test(NAME check_line_citations
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/check_line_citations/test_check_line_citations.sh")
    set_tests_properties(check_line_citations PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-6631 — tools/vendor-grammars.sh keeps the vendored runtime when its
    # download fails; see tests/features/vendor_grammars_fetch/spec.md.
    add_test(NAME vendor_grammars_fetch
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/vendor_grammars_fetch/test_vendor_grammars_fetch.sh")
    set_tests_properties(vendor_grammars_fetch PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-5322 — tools/ci-parity.sh runs ci.yml's own steps through
    # tools/ci_workflow.py rather than a copy; see
    # tests/features/ci_workflow_runner/spec.md. Exits 77 without PyYAML.
    add_test(NAME ci_workflow_runner
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/ci_workflow_runner/test_ci_workflow_runner.py")
    set_tests_properties(ci_workflow_runner PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-4906 — the machine-wide build lock, and the runner and the podman
    # guard taking it; see tests/features/build_lock/spec.md. Exits 77 without
    # flock or PyYAML.
    add_test(NAME build_lock
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/build_lock/test_build_lock.sh")
    set_tests_properties(build_lock PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # The podman compile guard configures as ci.yml does; see
    # tests/features/ci_guard_parity/spec.md. Exits 77 without PyYAML.
    add_test(NAME ci_guard_parity
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/ci_guard_parity/test_ci_guard_parity.py")
    set_tests_properties(ci_guard_parity PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-5423 — the guard's lock and marker, run against a stub podman; see
    # tests/features/qt62_guard_interrupt/spec.md. Exits 77 without PyYAML or flock.
    add_test(NAME qt62_guard_markers
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/qt62_guard_interrupt/test_qt62_guard_markers.py")
    set_tests_properties(qt62_guard_markers PROPERTIES
        LABELS "features;fast"
        TIMEOUT 120
        SKIP_RETURN_CODE 77)

    # ANTS-6423 / ANTS-6424 — split-motion-check --scrapes judges only the
    # windows a commit cut; see tests/features/split_motion_scrapes/spec.md.
    add_test(NAME split_motion_scrapes
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/split_motion_scrapes/test_split_motion_scrapes.py")
    set_tests_properties(split_motion_scrapes PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-6377 — a test file that calls expect() reads the failure count; see
    # tests/features/expect_rows_asserted/spec.md.
    add_test(NAME expect_rows_asserted
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/expect_rows_asserted/test_expect_rows_asserted.py")
    set_tests_properties(expect_rows_asserted PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-3848 — the seam scanner run before a translation-unit split; see
    # tests/features/rc_namespace_scan/spec.md.
    add_test(NAME rc_namespace_scan
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/rc_namespace_scan/test_rc_namespace_scan.py")
    set_tests_properties(rc_namespace_scan PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-3428 — a below-latest dependency pin needs a Downgrade Ledger row.
    add_test(NAME dependency_pins
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/dependency_pins/test_dependency_pins.py")
    set_tests_properties(dependency_pins PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-6630 — the roadmap corpus survey copes with a roadmap that holds no
    # items; see tests/features/roadmap_corpus_survey/spec.md.
    add_test(NAME roadmap_corpus_survey
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/roadmap_corpus_survey/test_roadmap_corpus_survey.py")
    set_tests_properties(roadmap_corpus_survey PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # ANTS-6630 — the token bench's bug test sees only the starting tests/;
    # see tests/features/token_bench_restore/spec.md. Exits 77 without git.
    add_test(NAME token_bench_restore
             COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/token_bench_restore/test_token_bench_restore.py")
    set_tests_properties(token_bench_restore PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-3794 — the weekly export's publish script and the backup records,
    # over throwaway git repos with a stub binary; see
    # tests/features/roadmap_export_publish/spec.md. Exits 77 when git, flock
    # or sqlite3 is missing, which keeps them out of ci_workflow_deps.
    add_test(NAME roadmap_export_publish
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/roadmap_export_publish/test_roadmap_export_publish.sh")
    set_tests_properties(roadmap_export_publish PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-7805 — CLAUDE_PROJECT_DIR is set as a run from Claude Code has it:
    # the test goes red if it stops clearing the variable.
    add_test(NAME claude_git_context_script
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/claude_git_context_hook/test_script.sh")
    set_tests_properties(claude_git_context_script PROPERTIES
        LABELS "features;fast"
        TIMEOUT 120
        SKIP_RETURN_CODE 77
        ENVIRONMENT "CLAUDE_PROJECT_DIR=${CMAKE_CURRENT_SOURCE_DIR};SRC_SETTINGSDIALOG_CPP_PATH=${CMAKE_CURRENT_SOURCE_DIR}/src/settingsdialog.cpp;SRC_CLAUDESETUP_CPP_PATH=${CMAKE_CURRENT_SOURCE_DIR}/src/claudesetup.cpp")

    # ANTS-1252 — token-saving hook pack conformance (shell harness).
    add_test(NAME hook_pack
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/hook_pack/test_hooks.sh")
    set_tests_properties(hook_pack PROPERTIES
        LABELS "features;fast"
        TIMEOUT 30)

    # The pre-push hand-off (ANTS-5542): renames and undiffable ranges run the
    # full gate, a docs-only push runs --docs, and a clone without the gate
    # settings is refused. Skips (77) without the machine-wide hook.
    add_test(NAME prepush_range
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/prepush_range/test_prepush_range.sh")
    set_tests_properties(prepush_range PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60
        SKIP_RETURN_CODE 77)

    # ANTS-7806 — a filtered baseline save dates only the rows it measured; see
    # tests/features/perf_report_baseline/spec.md.
    add_test(NAME perf_report_baseline
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/perf_report_baseline/test_perf_report_baseline.sh")
    set_tests_properties(perf_report_baseline PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    add_test(NAME vtparser_diff
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/vtparser_diff/test_vtparser_diff.sh")
    set_tests_properties(vtparser_diff PROPERTIES
        LABELS "features;fast"
        TIMEOUT 180
        ENVIRONMENT "ANTS_SCRATCH=${CMAKE_CURRENT_BINARY_DIR}")

    # ANTS-6286 — a bundle's cut-short test list stops ctest.
    add_test(NAME bundle_listing_check
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/bundle_listing_check/test_bundle_listing_check.sh"
                     "${CMAKE_COMMAND}" "${CMAKE_CURRENT_BINARY_DIR}/bundle_listing_check.cmake")
    set_tests_properties(bundle_listing_check PROPERTIES
        LABELS "features;fast"
        TIMEOUT 30)

    # ANTS-5721 — a commit adding a src/ source file carries a Reload: line.
    add_test(NAME commit_msg_reload
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/commit_msg_reload/test_commit_msg_reload.sh")
    set_tests_properties(commit_msg_reload PROPERTIES
        LABELS "features;fast"
        TIMEOUT 30)

    # ANTS-8082 — the launcher starts the terminal without a writable log.
    add_test(NAME launch_script
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/launch_script/test_launch_script.sh")
    set_tests_properties(launch_script PROPERTIES
        LABELS "features;fast"
        TIMEOUT 60)

    # The OSC 133 shell integration still emits under set -u / nounset,
    # in bash and in zsh (audit TL-27).
    add_test(NAME osc133_nounset
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/osc133_nounset/test_osc133_nounset.sh")
    set_tests_properties(osc133_nounset PROPERTIES
        LABELS "features;fast"
        SKIP_RETURN_CODE 77
        TIMEOUT 60)

    # ANTS-7252 — the same integration prints no trace line holding its key
    # under set -x / setopt xtrace, in bash and in zsh.
    add_test(NAME osc133_xtrace
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/osc133_xtrace/test_osc133_xtrace.sh")
    set_tests_properties(osc133_xtrace PROPERTIES
        LABELS "features;fast"
        SKIP_RETURN_CODE 77
        TIMEOUT 60)

    # ANTS-7310 — B survives a bash prompt theme; zsh's D keeps the exit code.
    add_test(NAME osc133_prompt_rebuild
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/osc133_prompt_rebuild/test_osc133_prompt_rebuild.sh")
    set_tests_properties(osc133_prompt_rebuild PROPERTIES
        LABELS "features;fast"
        SKIP_RETURN_CODE 77
        TIMEOUT 420)  # above the sum of its own limits

    # ANTS-6441 INV-4/INV-5 — the hooks sign with the key file's key and no
    # child process inherits a key variable.
    add_test(NAME osc133_key_file_hooks
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/osc133_key_file/test_osc133_key_file.sh")
    set_tests_properties(osc133_key_file_hooks PROPERTIES
        LABELS "features;fast"
        SKIP_RETURN_CODE 77
        TIMEOUT 60)

    # ANTS-5428 — the scripts sign through ants-osc133-sign, key on stdin.
    add_test(NAME osc133_sign_helper
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/osc133_sign_helper/test_osc133_sign.sh"
                     $<TARGET_FILE:ants-osc133-sign>)
    set_tests_properties(osc133_sign_helper PROPERTIES
        LABELS "features;fast"
        SKIP_RETURN_CODE 77
        TIMEOUT 60)

    # ANTS-5321 — the AppImage launcher: `--mcpd` starts ants-mcpd.
    add_test(NAME appimage_apprun
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/appimage_apprun/test_apprun.sh")
    set_tests_properties(appimage_apprun PROPERTIES
        LABELS "features;fast"
        TIMEOUT 30)

    # ANTS-5617 — the bundled demoreel installs to libexec and runs.
    if(ANTS_BUNDLE_DEMOREEL)
        add_test(NAME demoreel_bundle
                 COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/demoreel_bundle/test_demoreel_bundle.sh"
                         "${CMAKE_BINARY_DIR}" "${ANTS_DEMOREEL_VERSION}")
        set_tests_properties(demoreel_bundle PROPERTIES
            LABELS "features;fast"
            SKIP_RETURN_CODE 77
            TIMEOUT 60)
    endif()

    # ANTS-5629 — cc-job installs to the bin dir and runs from there.
    if(ANTS_INSTALL_CC_JOB)
        add_test(NAME cc_job_bundle
                 COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/cc_job_bundle/test_cc_job_bundle.sh"
                         "${CMAKE_BINARY_DIR}")
        set_tests_properties(cc_job_bundle PROPERTIES
            LABELS "features;fast"
            TIMEOUT 30)
    endif()

    # ANTS-5577 — release.sh, release-notes.sh and obs-status.sh behavioural
    # conformance (shell harnesses drive the real scripts against throwaway git
    # repos and an osc shim; the C++ release_pipeline test keeps the
    # source-scrape layer).
    add_test(NAME release_behaviour
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/release_pipeline/release_behaviour_test.sh")
    set_tests_properties(release_behaviour PROPERTIES
        LABELS "features;fast"
        TIMEOUT 300)
    add_test(NAME obs_status_behaviour
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/release_pipeline/obs_status_behaviour_test.sh")
    set_tests_properties(obs_status_behaviour PROPERTIES
        LABELS "features;fast"
        TIMEOUT 120)
    # ANTS-6988 — obs-submit.sh and obs-setup.sh against an osc shim.
    add_test(NAME obs_submit_behaviour
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/features/release_pipeline/obs_submit_behaviour_test.sh")
    set_tests_properties(obs_submit_behaviour PROPERTIES
        LABELS "features;fast"
        TIMEOUT 120)

    # ANTS-5143 — the perf benchmarks are not built under ANTS_SANITIZERS.
    # A sanitized benchmark measures the sanitizer, and the debug preset never
    # runs the perf label. Building them there also broke the tree: in the
    # Debug + sanitizer build bench_drift_lanes leaves a std::string member
    # undefined, and the linker takes it from a core-lib archive member that
    # drags in the whole remote-control graph, which the benchmark does not
    # link.
    if(NOT ANTS_SANITIZERS)

    # bench_vt_throughput — VT parse + grid-apply throughput harness.
    # Drives the 0.8.0 "Terminal throughput slowdowns" investigation
    # (ROADMAP.md § 0.8.0 > ⚡ Performance). Linked against only
    # terminalgrid.cpp + vtparser.cpp — no GUI, no PTY. Builds at -O2
    # so numbers resemble release builds regardless of
    # CMAKE_BUILD_TYPE. Registered under the `perf` label; excluded
    # from the default `fast` suite so day-to-day ctest runs stay
    # under two seconds. Run explicitly with
    # `ctest -L perf --verbose` or the raw binary. Increase corpus
    # size with `ANTS_PERF_MB=64 ./bench_vt_throughput`.
    add_executable(bench_vt_throughput
        tests/perf/bench_vt_throughput.cpp
        src/terminalgrid.cpp
        src/terminalgrid_images.cpp
        src/programstatus.cpp
        src/inlineimagedecode.cpp
        src/vtparser.cpp
    )
    target_link_libraries(bench_vt_throughput PRIVATE
        Qt6::Core
        Qt6::Gui
    )
    target_include_directories(bench_vt_throughput PRIVATE src)
    target_include_directories(bench_vt_throughput PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_vt_throughput PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME vt_throughput COMMAND bench_vt_throughput)
    set_tests_properties(vt_throughput PROPERTIES
        LABELS "perf"
        TIMEOUT 60)

    # bench_resize_reflow — ANTS-5134: a width change reflows the whole
    # scrollback on the GUI thread. Same sources as bench_vt_throughput.
    add_executable(bench_resize_reflow
        tests/perf/bench_resize_reflow.cpp
        src/terminalgrid.cpp
        src/terminalgrid_images.cpp
        src/programstatus.cpp
        src/inlineimagedecode.cpp
        src/vtparser.cpp
    )
    target_link_libraries(bench_resize_reflow PRIVATE Qt6::Core Qt6::Gui)
    target_include_directories(bench_resize_reflow PRIVATE
        src ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_resize_reflow PRIVATE -Wall -Wextra -Wpedantic -O2)
    add_test(NAME resize_reflow COMMAND bench_resize_reflow)
    set_tests_properties(resize_reflow PROPERTIES
        LABELS "perf"
        TIMEOUT 120)

    # bench_scrollback_memory — ANTS-4534: heap per scrollback line, split
    # into cell storage, trailing blanks and line headers.
    add_executable(bench_scrollback_memory
        tests/perf/bench_scrollback_memory.cpp
        src/terminalgrid.cpp
        src/terminalgrid_images.cpp
        src/programstatus.cpp
        src/inlineimagedecode.cpp
        src/vtparser.cpp
    )
    target_link_libraries(bench_scrollback_memory PRIVATE Qt6::Core Qt6::Gui)
    target_include_directories(bench_scrollback_memory PRIVATE
        src ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_scrollback_memory PRIVATE -Wall -Wextra -Wpedantic -O2)
    add_test(NAME scrollback_memory COMMAND bench_scrollback_memory)
    set_tests_properties(scrollback_memory PROPERTIES
        LABELS "perf"
        TIMEOUT 120)

    # bench_paint_throughput — shaping + draw throughput for the QPainter /
    # QTextLayout text path paintEvent runs per frame (ANTS-3462, the
    # baseline for the ANTS-3453 shaped-run cache). Pure Qt micro-benchmark:
    # no Ants sources, needs Qt6::Gui + the offscreen platform for the font
    # database. `perf` label — excluded from the default suite. Scale with
    # `ANTS_PERF_FRAMES=200 ./bench_paint_throughput`.
    add_executable(bench_paint_throughput
        tests/perf/bench_paint_throughput.cpp
        src/shapedruncache.cpp
    )
    target_link_libraries(bench_paint_throughput PRIVATE
        Qt6::Core
        Qt6::Gui
    )
    target_include_directories(bench_paint_throughput PRIVATE src)
    target_include_directories(bench_paint_throughput PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_paint_throughput PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME paint_throughput COMMAND bench_paint_throughput)
    set_tests_properties(paint_throughput PROPERTIES
        LABELS "perf"
        TIMEOUT 60)

    # bench_search_throughput — scrollback scan (performSearch) throughput
    # (ANTS-3462, baseline for ANTS-1115 rows 3/7). Reproduces the algorithmic core with Qt6::Core
    # only — no widget. Scale with `ANTS_PERF_LINES=500000`.
    add_executable(bench_search_throughput
        tests/perf/bench_search_throughput.cpp
    )
    target_link_libraries(bench_search_throughput PRIVATE
        Qt6::Core
    )
    target_include_directories(bench_search_throughput PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_search_throughput PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME search_throughput COMMAND bench_search_throughput)
    set_tests_properties(search_throughput PROPERTIES
        LABELS "perf"
        TIMEOUT 60)

    # bench_partition_walk — wall time of TestAuditEngine::partition, the
    # tree walk TestAuditDialog runs on the GUI thread (ANTS-5126). Links
    # the real engine so the number is the walk the dialog runs, not a
    # reproduction of it. ANTS_PERF_ROOT=<path> measures a bigger tree.
    add_executable(bench_partition_walk
        tests/perf/bench_partition_walk.cpp
    )
    # ants_core_lib alone is not closed: its remotecontrol_terminal.o calls
    # into MainWindow and TerminalWidget. GCC 16 + mold here
    # never extracts them, but CI's GCC 13 + mold does, and the link fails.
    # Link the whole group, as bench_transcript_walk does.
    target_link_libraries(bench_partition_walk PRIVATE
        -Wl,--start-group ${ANTS_FULL_STACK_LIBS} -Wl,--end-group
        Qt6::Widgets Qt6::Core Qt6::Gui
    )
    target_compile_definitions(bench_partition_walk PRIVATE
        ANTS_PROJECT_ROOT="${CMAKE_SOURCE_DIR}"
    )
    target_include_directories(bench_partition_walk PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_partition_walk PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME partition_walk COMMAND bench_partition_walk)
    set_tests_properties(partition_walk PROPERTIES
        LABELS "perf"
        TIMEOUT 120)

    # bench_drift_lanes — wall time of the four in-process audit lanes
    # AuditDialog runs synchronously on the GUI thread (ANTS-5067). Links
    # the real FeatureCoverage runners, so the number is the work the
    # dialog does. ANTS_PERF_ROOT=<path> measures a bigger tree.
    add_executable(bench_drift_lanes
        tests/perf/bench_drift_lanes.cpp
    )
    target_link_libraries(bench_drift_lanes PRIVATE
        ants_audit_lib
        Qt6::Core
    )
    target_compile_definitions(bench_drift_lanes PRIVATE
        ANTS_PROJECT_ROOT="${CMAKE_SOURCE_DIR}"
    )
    target_include_directories(bench_drift_lanes PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_drift_lanes PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME drift_lanes COMMAND bench_drift_lanes)
    set_tests_properties(drift_lanes PROPERTIES
        LABELS "perf"
        TIMEOUT 300)

    # bench_transcript_walk — wall time of a Claude-transcript walk, the
    # parse both task trackers run on the GUI thread per debounced append
    # (ANTS-5050, whose body recorded this cost as unmeasured). Links the
    # real trackers so the number is their walk, not a reproduction.
    # Synthetic 20 MiB transcript by default (over the walker's 16 MiB cap,
    # matching real transcripts); ANTS_PERF_TRANSCRIPT=<path> measures a
    # real one, ANTS_PERF_ITERATIONS=<n> changes the repeat count.
    add_executable(bench_transcript_walk
        tests/perf/bench_transcript_walk.cpp
    )
    # ANTS-1444 — ants_claude_lib is PUBLIC-linked to ants_chrome_lib, so
    # linking the trackers pulls mainwindow.cpp.o in and makes the
    # chrome<->claude<->dialogs symbol cycle reachable.
    target_link_libraries(bench_transcript_walk PRIVATE
        -Wl,--start-group ${ANTS_FULL_STACK_LIBS} -Wl,--end-group
        Qt6::Widgets Qt6::Core Qt6::Gui
    )
    target_compile_definitions(bench_transcript_walk PRIVATE
        ANTS_PROJECT_ROOT="${CMAKE_SOURCE_DIR}"
    )
    target_include_directories(bench_transcript_walk PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_transcript_walk PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME transcript_walk COMMAND bench_transcript_walk)
    set_tests_properties(transcript_walk PROPERTIES
        LABELS "perf"
        TIMEOUT 120)

    # bench_session_save — wall time of SessionManager::saveSession on a full
    # scrollback, split into serialize() and the write + fsync + rename
    # and the GUI-thread cost of the worker-thread save (ANTS-5131).
    # Links the real SessionManager and TerminalGrid. Writes only inside a temp
    # XDG_DATA_HOME. ANTS_PERF_SCROLLBACK / ANTS_PERF_COLS size the grid.
    add_executable(bench_session_save
        tests/perf/bench_session_save.cpp
    )
    target_link_libraries(bench_session_save PRIVATE
        -Wl,--start-group
        ants_core_lib ants_vt_lib
        -Wl,--end-group
        Qt6::Core Qt6::Gui
    )
    target_include_directories(bench_session_save PRIVATE src)
    target_include_directories(bench_session_save PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_session_save PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME session_save COMMAND bench_session_save)
    set_tests_properties(session_save PROPERTIES
        LABELS "perf"
        TIMEOUT 300)

    # bench_mcp_reply_tail — wall time of each phase finishToolDispatch runs on
    # the GUI thread for a large MCP reply (ANTS-5072 asks for this before any
    # of it moves off that thread). Links the real ClaudeIntegration statics and
    # mcp:: transforms; spill files go to a temp dir. ANTS_PERF_MB sizes the
    # body. Same --start-group link as bench_transcript_walk, for the same
    # reason: ants_claude_lib pulls the chrome<->claude<->dialogs cycle in.
    add_executable(bench_mcp_reply_tail
        tests/perf/bench_mcp_reply_tail.cpp
    )
    target_link_libraries(bench_mcp_reply_tail PRIVATE
        -Wl,--start-group ${ANTS_FULL_STACK_LIBS} -Wl,--end-group
        Qt6::Widgets Qt6::Core Qt6::Gui
    )
    target_compile_definitions(bench_mcp_reply_tail PRIVATE
        ANTS_PROJECT_ROOT="${CMAKE_SOURCE_DIR}"
    )
    target_include_directories(bench_mcp_reply_tail PRIVATE src)
    target_include_directories(bench_mcp_reply_tail PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_mcp_reply_tail PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME mcp_reply_tail COMMAND bench_mcp_reply_tail)
    set_tests_properties(mcp_reply_tail PROPERTIES
        LABELS "perf"
        TIMEOUT 300)

    # bench_quotation_walk — wall time of quotation_check's nearest-occurrence
    # walk on a subject at the verb's 16 MiB cap (ANTS-7052). Times the real
    # QuotationCheck::run with and without a cited line, so the difference is
    # the walk. Same --start-group link as bench_transcript_walk.
    add_executable(bench_quotation_walk
        tests/perf/bench_quotation_walk.cpp
    )
    target_link_libraries(bench_quotation_walk PRIVATE
        -Wl,--start-group ${ANTS_FULL_STACK_LIBS} -Wl,--end-group
        Qt6::Widgets Qt6::Core Qt6::Gui
    )
    target_include_directories(bench_quotation_walk PRIVATE src)
    target_include_directories(bench_quotation_walk PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_options(bench_quotation_walk PRIVATE
        -Wall -Wextra -Wpedantic -O2
    )
    add_test(NAME quotation_walk COMMAND bench_quotation_walk)
    set_tests_properties(quotation_walk PROPERTIES
        LABELS "perf"
        TIMEOUT 300)

    # A benchmark that drives the real TerminalWidget, built as
    # bench_<name> and registered as ctest <name> under the `perf` label.
    #
    # Linking TerminalWidget pulls mainwindow.cpp.o in with it, which makes
    # the ANTS-1444 symbol cycle reachable from a benchmark, so it links the
    # full stack in a group like ants-terminal.
    function(ants_add_widget_bench name)
        add_executable(bench_${name} tests/perf/bench_${name}.cpp)
        target_link_libraries(bench_${name} PRIVATE
            -Wl,--start-group ${ANTS_FULL_STACK_LIBS} -Wl,--end-group
            Qt6::Widgets Qt6::Core Qt6::Gui
        )
        target_include_directories(bench_${name} PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
        target_compile_options(bench_${name} PRIVATE -Wall -Wextra -Wpedantic -O2)
        add_test(NAME ${name} COMMAND bench_${name})
        set_tests_properties(${name} PROPERTIES LABELS "perf" TIMEOUT 300)
    endfunction()

    # bench_widget_search — the REAL TerminalWidget::performSearch over a full
    # scrollback (ANTS-2000). bench_search_throughput reproduces the scan over
    # pre-built strings and so never pays for building line text from cells.
    ants_add_widget_bench(widget_search)

    # bench_full_paint — wall time of the WHOLE of TerminalWidget::paintEvent
    # (ANTS-5134). Links the real widget and renders it offscreen, so the
    # number is the frame the terminal actually paints rather than a
    # reproduction of its shaping step (which bench_paint_throughput covers).
    ants_add_widget_bench(full_paint)

    # ANTS-5134 — Shift+Home to the top of a full scrollback, then paging
    # down, each step with the frame that shows it.
    ants_add_widget_bench(scrollback_seek)

    # ANTS-5134 — a mouse-drag selection over the whole scrollback, then
    # selectedText() and a Ctrl+Shift+C copy, timed apart.
    ants_add_widget_bench(selection_copy)

    # ANTS-5134 — launch to first paint of the built ants-terminal, in an
    # isolated XDG tree. Links nothing of ours; it runs the real binary.
    add_executable(bench_startup tests/perf/bench_startup.cpp)
    target_link_libraries(bench_startup PRIVATE Qt6::Core)
    target_include_directories(bench_startup PRIVATE ${CMAKE_SOURCE_DIR}/tests/perf)
    target_compile_definitions(bench_startup PRIVATE
        ANTS_TERMINAL_BIN="$<TARGET_FILE:ants-terminal>")
    target_compile_options(bench_startup PRIVATE -Wall -Wextra -Wpedantic -O2)
    add_dependencies(bench_startup ants-terminal)
    add_test(NAME startup COMMAND bench_startup)
    set_tests_properties(startup PROPERTIES LABELS "perf" TIMEOUT 300)

    endif()  # NOT ANTS_SANITIZERS — ANTS-5143


    # ----------------------------------------------------------------------
    # ANTS-2049 — e2e harness smoke suite. Opt-in (label "e2e"), excluded from
    # the default / workstation / fast / debug presets (like "perf") — it
    # drives a live --e2e instance over its RemoteControl socket, which needs
    # a GUI/offscreen platform + a real shell. Runs headless via
    # QT_QPA_PLATFORM=offscreen so an automated `ctest -L e2e` stays green
    # (the dialog-grab case skips under offscreen). ANTS_E2E_BIN points at the
    # freshly built binary rather than run.sh's build-fast/ default.
    # ----------------------------------------------------------------------
    add_test(NAME e2e_smoke
             COMMAND bash ${CMAKE_SOURCE_DIR}/tools/e2e/smoke.sh)
    set_tests_properties(e2e_smoke PROPERTIES
        LABELS "e2e"
        ENVIRONMENT "ANTS_E2E_BIN=$<TARGET_FILE:ants-terminal>;QT_QPA_PLATFORM=offscreen"
        TIMEOUT 120)

    # ----------------------------------------------------------------------
    # ANTS-2050 — user-level feature case suite (the automatable lanes of
    # docs/qa/e2e/cases.md) run through the ANTS-2049 harness. Same opt-in
    # "e2e" label + offscreen wiring as e2e_smoke; the manual / pending-hook
    # cases in cases.md are not part of this automated target.
    # ----------------------------------------------------------------------
    # ANTS-7326 — one test per lane, so ctest -j runs the lanes side by side.
    # The lanes are cases.sh's own LANES line; editing it re-runs CMake.
    file(STRINGS ${CMAKE_SOURCE_DIR}/tools/e2e/cases.sh _e2e_lanes REGEX "^LANES=\\(")
    string(REGEX REPLACE "^LANES=\\(([^)]*)\\).*" "\\1" _e2e_lanes "${_e2e_lanes}")
    separate_arguments(_e2e_lanes)
    if(NOT _e2e_lanes)
        message(FATAL_ERROR "tools/e2e/cases.sh: no LANES=(...) line to register e2e lanes from")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${CMAKE_SOURCE_DIR}/tools/e2e/cases.sh)
    foreach(_lane IN LISTS _e2e_lanes)
        add_test(NAME e2e_cases_${_lane}
                 COMMAND bash ${CMAKE_SOURCE_DIR}/tools/e2e/cases.sh ${_lane})
        set_tests_properties(e2e_cases_${_lane} PROPERTIES
            LABELS "e2e"
            ENVIRONMENT "ANTS_E2E_BIN=$<TARGET_FILE:ants-terminal>;QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120)
    endforeach()

    # ----------------------------------------------------------------------
    # ANTS-1217 Phase 2 — test_vt bundle.
    # 27 standalone test executables for vtparser/terminalgrid/themes
    # invariants consolidated into one GoogleTest bundle. Each migrated
    # test_*.cpp registers via TEST(SuiteName, ...) blocks under a
    # directory-derived Suite (see tests/features/README.md §Bundles).
    # gtest_discover_tests turns each TEST() block into a separate ctest
    # entry, so ctest -L features keeps working unchanged.
    # ----------------------------------------------------------------------
    ants_add_gui_bundle(test_vt
        LIBS    ants_vt_lib ants_core_lib
        SOURCES tests/features/grid_content_revision/test_grid_content_revision.cpp
                tests/features/scrollback_redraw/test_redraw.cpp
                tests/features/scrollback_frozen_view/test_frozen_view.cpp
                tests/features/scroll_region_rotate/test_scroll_region_rotate.cpp
                tests/features/scroll_region_leak_after_apps/test_scroll_region_leak.cpp
                tests/features/scroll_region_growth_on_resize/test_scroll_region_growth.cpp
                tests/features/decstr_soft_reset/test_decstr_soft_reset.cpp
                tests/features/osc9_progress_disambiguator/test_osc9_progress.cpp
                tests/features/wide_char_resize/test_wide_char_resize.cpp
                tests/features/cjk_width_c_locale/test_cjk_width_c_locale.cpp
                tests/features/sgr_attribute_reset/test_sgr_reset.cpp
                tests/features/vtparser_simd_scan/test_vtparser_simd.cpp
                tests/features/vt_osc_esc_discard/test_vt_osc_esc_discard.cpp
                # ANTS-6702 — a cell stores its colours in 4 bytes each.
                tests/features/compact_cell_color/test_compact_cell_color.cpp
                # ANTS-6703 — scrollback rows drop their blank tails.
                tests/features/scrollback_trim_blank_tails/test_scrollback_trim_blank_tails.cpp
                # ANTS-4534 — a per-tab scrollback memory cap.
                tests/features/scrollback_memory_cap/test_scrollback_memory_cap.cpp
                # ANTS-6441 — the OSC 133 key file wins over the environment.
                tests/features/osc133_key_file/test_osc133_key_file.cpp
                tests/features/vt_string_rearm/test_vt_string_rearm.cpp
                tests/features/vt_escape_recovery/test_vt_escape_recovery.cpp
                tests/features/scrollback_hyperlink_restore_sync/test_scrollback_hyperlink_restore_sync.cpp
                tests/features/vtparser_print_run_coalesce/test_print_run_coalesce.cpp
                tests/features/combining_on_resize/test_combining.cpp
                tests/features/osc8_insert_delete_lines/test_osc8_linerange.cpp
                tests/features/scrollback_hyperlinks_reflow_lockstep/test_scrollback_hyperlinks_reflow_lockstep.cpp
                tests/features/combining_at_wide_right_edge/test_combining_at_wide_right_edge.cpp
                tests/features/sixel_raster_header_prebudget/test_sixel_raster_header_prebudget.cpp
                tests/features/sixel_repeat_work_cap/test_sixel_repeat_work_cap.cpp
                # ANTS-5076 — decoded Sixel pixels, the OSC 8 spans a clear or
                # overprint removes, and spaces kept across a re-wrap.
                tests/features/sixel_decode_pixels/test_sixel_decode_pixels.cpp
                tests/features/osc8_clear_row/test_osc8_clear_row.cpp
                tests/features/grid_reflow_wrapped_spaces/test_grid_reflow_wrapped_spaces.cpp
                tests/features/scrollback_spinner_dedup/test_scrollback_spinner_dedup.cpp
                # ANTS-1220 — the cursor follows its line through a width reflow.
                tests/features/reflow_cursor_follows_line/test_reflow_cursor_follows_line.cpp
                tests/features/hyperlink_resize_clamp/test_hyperlink_resize_clamp.cpp
                tests/features/osc133_hmac_verification/test_osc133_hmac.cpp
                tests/features/threaded_parse_equivalence/test_threaded_parse_equivalence.cpp
                tests/features/threaded_response_ordering/test_threaded_response_ordering.cpp
                tests/features/ris_preserves_callbacks/test_ris_preserves_callbacks.cpp
                tests/features/bce_scroll_erase/test_bce_scroll_erase.cpp
                tests/features/wide_char_overwrite_mate/test_wide_char_overwrite.cpp
                tests/features/osc8_apc_memory_caps/test_osc8_apc_memory_caps.cpp
                # ANTS-5676 — a chunked Kitty image keeps its first chunk's keys.
                tests/features/kitty_chunked_transmission/test_kitty_chunked_transmission.cpp
                # ANTS-7203 — Kitty Unicode placeholders and file transmission.
                tests/features/kitty_unicode_placeholders/test_kitty_unicode_placeholders.cpp
                # ANTS-1061 — inline images decoded on the parse worker.
                tests/features/inline_image_predecode/test_inline_image_predecode.cpp
                tests/features/themedstylesheet_extraction/test_themedstylesheet_extraction.cpp
                # ANTS-5082 — mistyped theme colours fall back; oversized theme files are skipped.
                tests/features/user_theme_loading/test_user_theme_loading.cpp
                tests/features/origin_mode_correctness/test_origin_mode.cpp
                tests/features/vt_modes_and_reports/test_vt_modes_and_reports.cpp
                tests/features/osc_color_query/test_osc_color_query.cpp
                # ANTS-4456 — OSC 0/2 title is bounded, both ways in.
                tests/features/osc_title_cap/test_osc_title_cap.cpp
                # ANTS-4456 — RIS keeps configured theme + scrollback depth.
                tests/features/ris_preserves_configuration/test_ris_preserves_configuration.cpp
                # Theme change recolours the saved main screen, scrollback and saved SGR.
                tests/features/theme_change_recolours_saved_screen/test_theme_change_recolours_saved_screen.cpp
                tests/features/decrqss/test_decrqss.cpp
                # ANTS-2192 — query-response amplification cap.
                tests/features/query_response_ratelimit/test_query_response_ratelimit.cpp
                # ANTS-1827 — CSI param-truncation flag.
                tests/features/vtparser_csi_param_truncation/test_csi_param_truncation.cpp
                # ANTS-5075 — a malformed CSI is swallowed up to its final byte.
                tests/features/vtparser_csi_ignore/test_csi_ignore.cpp
                # ANTS-1828/1829 — inline-image budget + iTerm2 base64 hardening.
                tests/features/terminalgrid_image_budget_hardening/test_terminalgrid_image_budget_hardening.cpp
                # ANTS-6653 — the smaller terminal-grid fixes from the 2026-11-06 reviews.
                tests/features/terminalgrid_review_fixes_2026_11_06/test_terminalgrid_review_fixes.cpp
                # ANTS-1841 — terminalwidget hot-path hygiene (source-scrape).
                tests/features/terminalwidget_hotpath_perf/test_terminalwidget_hotpath_perf.cpp
                # ANTS-2024 — theme-change DeferredDelete flush ordering guard.
                tests/features/theme_change_deferred_delete_flush/test_theme_change_deferred_delete_flush.cpp
                # ANTS-3453 — shaped-run cache (hit/miss, eviction, clear).
                tests/features/shaped_run_cache/test_shaped_run_cache.cpp
                # ANTS-5029 — prompt regions follow scrollback eviction;
                # an unsigned re-run confirms (source-scrape).
                tests/features/osc133_rerun_safety/test_osc133_rerun_safety.cpp
                # ANTS-5078 — the terminal's exports report failure (source-scrape).
                tests/features/terminalwidget_export_safety/test_terminalwidget_export_safety.cpp
                # ANTS-5078 — exports stream to the file in slices.
                tests/features/scrollback_export_streaming/test_scrollback_export_streaming.cpp
                # ANTS-5031 — a refused session never costs the good file.
                tests/features/session_restore_refusal/test_session_restore_refusal.cpp
                # ANTS-5225 — a saved tab loads its history when first needed.
                tests/features/lazy_tab_restore/test_lazy_tab_restore.cpp
                # ANTS-5106 — per-process session temp files; checked tab-order write.
                tests/features/session_save_guards/test_session_save_guards.cpp
                # ANTS-5131 — a changed tab's save compresses and writes on a worker.
                tests/features/session_save_worker/test_session_save_worker.cpp
                # ANTS-5033 — desktop-notification quota shared by OSC 9/777.
                tests/features/osc_notify_quota/test_osc_notify_quota.cpp
                # ANTS-5685 — shell history is read from its tail, on a worker.
                tests/features/shell_history_tail/test_shell_history_tail.cpp
                # ANTS-7239 — a program sets the mouse pointer shape with OSC 22.
                tests/features/osc22_pointer_shape/test_osc22_pointer_shape.cpp
                # ANTS-8107 — a program says what it is doing with OSC 7501.
                tests/features/program_status/test_program_status.cpp
                # ANTS-7405 — one blank-cell builder, pen reset and minute quota.
                tests/features/terminalgrid_shared_helpers/test_terminalgrid_shared_helpers.cpp
                # ANTS-7406 — saved-main-screen fields and the row writer say what they do.
                tests/features/terminalgrid_saved_main_names/test_terminalgrid_saved_main_names.cpp
                # ANTS-7407 — the picture decoders live in terminalgrid_images.cpp.
                tests/features/terminalgrid_image_decoders_file/test_terminalgrid_image_decoders_file.cpp
                # ANTS-7408 — terminalwidget's cell, prompt and quick-select fields.
                tests/features/terminalwidget_clear_names/test_terminalwidget_clear_names.cpp
                # ANTS-7408 — onVtBatch's phases run in a stated order.
                tests/features/vtbatch_phases/test_vtbatch_phases.cpp
                # ANTS-1005 — the inputs tools/fuzz-terminal.sh found, replayed.
                tests/features/terminal_fuzz_corpus/test_terminal_fuzz_corpus.cpp
                # ANTS-7409 — main-window setup, focus and event-filter split.
                tests/features/mainwindow_named_setups/test_mainwindow_named_setups.cpp
                # ANTS-7410 — one tab lookup, pane teardown and peer fold.
                tests/features/mainwindow_shared_steps/test_mainwindow_shared_steps.cpp
                # ANTS-8007 — a worker's result never reaches a destroyed object.
                tests/features/future_context_callback/test_future_context_callback.cpp
                # ANTS-8035 — quitting waits for a running worker.
                tests/features/workers_waited_at_quit/test_workers_waited_at_quit.cpp)
    # scrollback_frozen_view test reads terminalwidget.cpp source via grep —
    # the path must be passed as a compile definition same as the standalone
    # had it.
    target_compile_definitions(test_vt PRIVATE
        ANTS_FUZZ_CORPUS_DIR="${CMAKE_SOURCE_DIR}/tests/fuzz/corpus"
        SRC_TERMINALWIDGET_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalwidget.cpp"
        SRC_SHELLHISTORY_PATH="${CMAKE_SOURCE_DIR}/src/shellhistory.cpp"
        SRC_TERMINALGRID_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalgrid.cpp"
        SRC_TERMINALGRID_IMAGES_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalgrid_images.cpp"
        SRC_VTPARSER_PATH="${CMAKE_SOURCE_DIR}/src/vtparser.cpp"
        "${_ants_mainwindow_sources_def}"
        "${_ants_mcp_registry_def}"
        SRC_MAINWINDOW_H_PATH="${CMAKE_SOURCE_DIR}/src/mainwindow.h"
        SRC_THEMEDSTYLESHEET_CPP_PATH="${CMAKE_SOURCE_DIR}/src/themedstylesheet.cpp"
        # ANTS-4534 INV-5/INV-6 scrape config.cpp, mainwindow_tabs.cpp and
        # settingsdialog.cpp.
        ANTS_SRC_DIR="${CMAKE_SOURCE_DIR}/src")

    # ANTS-4797 — a per-TEST path define belongs on its own source, not on
    # the bundle. Every define in the block above lands on EVERY TU's command
    # line, so adding one for a single test invalidates the whole bundle.
    # Measured on test_audit: adding one define per-source rebuilds 1 TU,
    # adding the same define target-wide rebuilds 54. Adding a feature test
    # that scrapes a source file is this repo's most common build operation,
    # so a NEW define goes here. The block above keeps what is genuinely
    # shared across the bundle.
    #
    # ANTS-7054 — one name per scraped file: SRC_<STEM>_<EXT>_PATH, the file
    # name upper-cased with dots as underscores (src/config.h is
    # SRC_CONFIG_H_PATH). Reuse the file's name if it already has one.
    #
    # set_property(APPEND) rather than set_source_files_properties(PROPERTIES):
    # that signature takes name/value PAIRS, so a source needing two defines
    # fails to configure outright.
    set_property(SOURCE tests/features/lazy_tab_restore/test_lazy_tab_restore.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS "${_ants_rc_sources_def}")
    set_property(SOURCE tests/features/plugin_permission_list/test_plugin_permission_list.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_LUAENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/luaengine.cpp"
        SRC_PLUGINMANAGER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/pluginmanager.cpp"
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp"
        SRC_MAINWINDOW_CPP_PATH="${CMAKE_SOURCE_DIR}/src/mainwindow.cpp")
    set_property(SOURCE tests/features/themedstylesheet_extraction/test_themedstylesheet_extraction.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_THEMEDSTYLESHEET_H_PATH="${CMAKE_SOURCE_DIR}/src/themedstylesheet.h")
    set_property(SOURCE tests/features/terminalwidget_export_safety/test_terminalwidget_export_safety.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_SCROLLBACKEXPORTER_H_PATH="${CMAKE_SOURCE_DIR}/src/scrollbackexporter.h"
        SRC_SCROLLBACKEXPORTER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/scrollbackexporter.cpp")
    set_property(SOURCE tests/features/scrollback_export_streaming/test_scrollback_export_streaming.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_TERMINALWIDGET_H_PATH="${CMAKE_SOURCE_DIR}/src/terminalwidget.h")
    set_property(SOURCE tests/features/cjk_width_c_locale/test_cjk_width_c_locale.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_MAIN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/main.cpp")
    set_property(SOURCE tests/features/terminalgrid_image_budget_hardening/test_terminalgrid_image_budget_hardening.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_INLINEIMAGEDECODE_PATH="${CMAKE_SOURCE_DIR}/src/inlineimagedecode.cpp")

    # ----------------------------------------------------------------------
    # ANTS-1217 Phase 3 — test_chrome bundle.
    # Subject: mainwindow + titlebar + coloredtabbar + commandpalette and
    # everything bolted onto them (status bar, menu, focus-management,
    # quake mode, portal integration, paste pipeline, review-changes UI).
    # ----------------------------------------------------------------------
    # mainwindow.cpp cross-references ClaudeIntegration / SshBookmark /
    # ClaudeStatusBarController / ClaudeProjectsDialog — symbols that live
    # in ants_claude_lib and ants_dialogs_lib. Linking those libs here
    # makes the bundle's mainwindow.cpp resolution match ants-terminal's.
    # ants_lua_lib also needed because mainwindow.cpp gates plugin glue
    # behind ANTS_LUA_PLUGINS but a few unconditional references slip
    # through (PluginManager construction); pulling the lib is harmless
    # since it's STATIC and only adds the symbols actually referenced.
    ants_add_gui_bundle(test_chrome
        LIBS    ${ANTS_FULL_STACK_LIBS}
        SOURCES tests/features/tab_rename_persist/test_tab_rename_persist.cpp
                tests/features/status_bar_elision/test_status_bar_elision.cpp
                tests/features/status_info_window/test_status_info_window.cpp
                tests/features/review_changes_click/test_review_changes_click.cpp
                tests/features/tab_color/test_tab_color.cpp
                # ANTS-5642 — splitting or closing a pane keeps the other tabs.
                tests/features/split_keeps_tabs/test_split_keeps_tabs.cpp
                # ANTS-5645 — the side tab list panel.
                tests/features/tab_list_panel/test_tab_list_panel.cpp
                # ANTS-6742 — window size in columns × rows.
                tests/features/window_cell_size/test_window_cell_size.cpp
                # ANTS-7300 — the find bar keeps every row in view.
                tests/features/find_bar_clears_grid/test_find_bar_clears_grid.cpp
                # ANTS-7301 — a selected list row keeps its text under the pointer.
                tests/features/list_row_hover_text/test_list_row_hover_text.cpp
                # ANTS-3456 — a window drag re-sizes the grid once it settles.
                tests/features/resize_reflow_coalesced/test_resize_reflow_coalesced.cpp
                # ANTS-4286 — the cursor on a double-width character.
                tests/features/cursor_wide_char/test_cursor_wide_char.cpp
                # ANTS-1781 — a resize while the parse worker is busy.
                tests/features/threaded_resize_synchronous/test_threaded_resize_live.cpp
                # ANTS-3464 — output redraws only the rows it changed.
                tests/features/output_damage_rows/test_output_damage_rows.cpp
                # The scrolled-up viewport on a real headless widget.
                tests/features/scrollback_redraw/test_viewport_stable.cpp
                tests/features/scrollback_frozen_view/test_frozen_view_widget.cpp
                # ANTS-8015 — a row of text stays on its cells at every font size.
                tests/features/shaped_run_cache/test_text_on_cells.cpp
                # ANTS-5646 — go to a tab by typing its name.
                tests/features/tab_switcher/test_tab_switcher.cpp
                # ANTS-6146 — one table of default keyboard shortcuts.
                tests/features/keybinding_defaults/test_keybinding_defaults.cpp
                tests/features/shell_command_wiring/test_shell_command_wiring.cpp
                tests/features/wayland_quake_mode/test_wayland_quake_mode.cpp
                tests/features/global_shortcuts_portal/test_global_shortcuts_portal.cpp
                # ANTS-5081 — BindShortcuts errors fail the session; on-demand portals count.
                tests/features/portal_failure_paths/test_portal_failure_paths.cpp
                # ANTS-5081 — ClaudeStatusBarController is the only tab-tooltip writer.
                tests/features/tab_tooltip_single_writer/test_tab_tooltip_single_writer.cpp
                tests/features/focus_redirect_menu_guard/test_focus_redirect_menu_guard.cpp
                tests/features/menubar_hover_stylesheet/test_menubar_hover_stylesheet.cpp
                tests/features/tabbar_statusbar_opaque/test_tabbar_statusbar_opaque.cpp
                tests/features/tab_close_button_visible/test_tab_close_button_visible.cpp
                # ANTS-7411 — tab-bar values named and tied to their sources.
                tests/features/tab_bar_named_values/test_tab_bar_named_values.cpp
                tests/features/qpointer_destroyed_safe/test_qpointer_destroyed_safe.cpp
                tests/features/scroll_to_bottom_chip_size/test_scroll_to_bottom_chip_size.cpp
                tests/features/prompt_jump_chip/test_prompt_jump_chip.cpp
                tests/features/review_changes_branches/test_review_changes_branches.cpp
                tests/features/review_changes_clickable/test_review_changes_clickable.cpp
                tests/features/review_button_untracked/test_review_button_untracked.cpp
                tests/features/review_changes_scroll_preserve/test_review_changes_scroll_preserve.cpp
                tests/features/review_changes_nav/test_review_changes_nav.cpp
                tests/features/github_status_bar/test_github_status_bar.cpp
                tests/features/roadmap_status_bar_refresh/test_roadmap_status_bar_refresh.cpp
                tests/features/ui_state_persistence/test_ui_state_persistence.cpp
                tests/features/crash_safe_session_persist/test_crash_safe_session_persist.cpp
                # ANTS-5032 — a once-per-process restore guard, and one
                # owning save site across every open MainWindow
                # (source-scrape; no test constructs a MainWindow).
                tests/features/multi_window_session/test_multi_window_session.cpp
                # ANTS-5120 — closing a window must ask before ending the
                # programs running in its tabs, like closing one tab does
                # (source-scrape; no test constructs a MainWindow).
                tests/features/window_close_confirm/test_window_close_confirm.cpp
                # ANTS-5026 — behavioural: the read loop must honour a pause
                # requested mid-drain and must not double-reap at EOF. Here,
                # not test_core: linking Pty pulls in objects that need the
                # chrome, claude, audit and vt libraries.
                tests/features/pty_read_backpressure/test_pty_read_backpressure.cpp
                # ANTS-5075 — behavioural: the child shell receives every
                # environment entry, however many there are.
                tests/features/pty_child_env/test_pty_child_env.cpp
                # ANTS-7844 — behavioural: the claude wrapper updates before a
                # session, on a real Pty.
                tests/features/claude_update_wrapper/test_claude_update_wrapper.cpp
                # ANTS-5075 — behavioural: a screen clear split across two
                # PTY reads still sets the selection-clear hint.
                tests/features/vtstream_clear_hint/test_vtstream_clear_hint.cpp
                # ANTS-5075 — behavioural: a paste over the PTY write cap arrives whole.
                tests/features/pty_paste_chunked/test_pty_paste_chunked.cpp
                # ANTS-6442 — a paste cannot end bracketed-paste mode early.
                tests/features/bracketed_paste_sanitize/test_bracketed_paste_sanitize.cpp
                # ANTS-5077 — a stuck parse thread is detached on tab close, never terminated.
                tests/features/parse_thread_detach_on_close/test_parse_thread_detach_on_close.cpp
                tests/features/pty_foreground_attr_reset/test_pty_foreground_attr_reset.cpp
                tests/features/dialog_close_focus_return/test_dialog_close_focus_return.cpp
                tests/features/dialog_pseudo_modal/test_dialog_pseudo_modal.cpp
                tests/features/clipboard_redaction/test_clipboard_redaction.cpp
                tests/features/update_available_menubar/test_update_available_menubar.cpp
                tests/features/status_bar_branch_chip/test_status_bar_branch_chip.cpp
                tests/features/a11y_chrome_names/test_a11y_chrome_names.cpp
                # ANTS-1078 — terminal screen-reader accessibility. Lives in
                # test_chrome (not test_vt) because constructing a full
                # TerminalWidget transitively pulls remotecontrol -> MainWindow,
                # whose symbols are in ants_chrome_lib.
                tests/features/terminal_a11y/test_terminal_a11y.cpp
                # ANTS-2000 — search results are fixed by the grid.
                tests/features/terminal_search_scan/test_terminal_search_scan.cpp
                # ANTS-6531 — legacy keys carry Alt, Shift and Ctrl.
                tests/features/legacy_key_modifiers/test_legacy_key_modifiers.cpp
                # ANTS-6532 — a double-click goes to a mouse-reporting app.
                tests/features/mouse_report_double_click/test_mouse_report_double_click.cpp
                tests/features/lazy_tab_restore/test_tab_input_sent.cpp
                # ANTS-7222 — a line sent for the user never joins a draft.
                tests/features/terminal_draft/test_terminal_draft.cpp
                # ANTS-7223 — the window for a value Claude asks for.
                tests/features/secret_box/test_secret_box.cpp
                tests/features/secret_box/test_env_secret.cpp
                tests/features/secret_box/test_secret_requests.cpp
                # ANTS-5791 — a copy right after a select reuses its text.
                tests/features/selection_text_cache/test_selection_text_cache.cpp
                # URL / highlight / search / quick-select spans land on the
                # cells that hold them after non-BMP or combining characters.
                tests/features/span_cell_columns/test_span_cell_columns.cpp
                # ANTS-6853 — one pointer shape over the terminal text.
                tests/features/terminal_pointer_shape/test_terminal_pointer_shape.cpp
                tests/features/search_matches_follow_scrollback/test_search_matches_follow_scrollback.cpp
                # ANTS-6654 — Kitty text keys, mouse reports, and the
                # terminal widget's smaller review fixes.
                tests/features/kitty_key_text_encoding/test_kitty_key_text_encoding.cpp
                tests/features/mouse_report_encoding/test_mouse_report_encoding.cpp
                tests/features/terminal_widget_review_fixes/test_terminal_widget_review_fixes.cpp
                tests/features/folded_view/test_folded_view.cpp  # ANTS-7893
                # ANTS-8013 — coloured text uses the theme's own 16 colours.
                tests/features/terminal_theme_colours/test_terminal_theme_colours.cpp
                # ANTS-7204 — a placeholder cell in a palette colour draws its image.
                tests/features/kitty_unicode_placeholders/test_kitty_placeholder_paint.cpp
                # ANTS-2119 M2 — OSC 8 phishing classifier (static; needs the full
                # TerminalWidget link set, same as terminal_a11y above).
                tests/features/osc8_homograph_guard/test_osc8_homograph_guard.cpp
                # ANTS-2119 M1 — non-instant dispatch triggers fire per completed line.
                tests/features/trigger_line_dispatch/test_trigger_line_dispatch.cpp
                # ANTS-5079 — terminal output cannot flood trigger actions or command_finished.
                tests/features/trigger_event_rate_limit/test_trigger_event_rate_limit.cpp
                tests/features/command_palette_ghost_completion/test_command_palette_ghost_completion.cpp
                tests/features/no_anim_style/test_no_anim_style.cpp
                tests/features/paste_dialog_custom/test_paste_dialog_custom.cpp
                tests/features/scratchpad_submit_ordering/test_scratchpad_submit_ordering.cpp
                # ANTS-4456 — session log + recording land 0600 in a 0700 dir.
                tests/features/session_capture_perms/test_session_capture_perms.cpp
                # ANTS-6493 — each tab's session log stops at 1 GB and says so.
                tests/features/session_log_cap/test_session_log_cap.cpp
                # ANTS-5636 — session logs older than the user's limit are deleted.
                tests/features/session_log_age/test_session_log_age.cpp
                # ANTS-3828 — copied image FILE pastes its path, not a file:// URI.
                tests/features/image_paste_uri_list/test_image_paste_uri_list.cpp
                # ANTS-5077 — keys reach the shell through sendKeyData only; a failed
                # shell start leaves no stream behind (source-scrape).
                tests/features/terminalwidget_input_contracts/test_terminalwidget_input_contracts.cpp
                # ANTS-5223 / ANTS-5224 — broadcast stays in one tab, starts off,
                # shows a chip, and each pane encodes the key (source-scrape).
                tests/features/broadcast_input/test_broadcast_input.cpp
                # ANTS-5079 — split panes are tracked and released like tabs (source-scrape).
                tests/features/split_pane_shell_tracking/test_split_pane_shell_tracking.cpp
                # ANTS-4272 — title_changed, tab_created and tab_closed fire (source-scrape).
                tests/features/plugin_tab_title_events/test_plugin_tab_title_events.cpp
                # ANTS-4272 — output, line, prompt and keypress reach plugins.
                tests/features/plugin_io_events/test_plugin_io_events.cpp
                # ANTS-7404 — one list of plugin permissions.
                tests/features/plugin_permission_list/test_plugin_permission_list.cpp
                # ANTS-5079 — review command quoting, export failure, KWin cleanup, SSH timer guard.
                tests/features/mainwindow_command_safety/test_mainwindow_command_safety.cpp
                # ANTS-5080 — resume quoting, socket reaper check, tab-keyed review probe.
                tests/features/mainwindow_status_probes/test_mainwindow_status_probes.cpp
                # ANTS-6636 — background tab, theme reload, auto-profile cache,
                # colour-scheme signal follow their changes (source-scrape).
                tests/features/mainwindow_state_sync/test_mainwindow_state_sync.cpp
                # ANTS-5080/5081 — helper processes that fail to start are cleaned up.
                tests/features/status_process_start_failure/test_status_process_start_failure.cpp
                tests/features/tab_rename_pin/test_tab_rename_pin.cpp
                tests/features/confirm_close_with_processes/test_confirm_close_with_processes.cpp
                tests/features/help_about_menu/test_help_about_menu.cpp
                # ANTS-5558 — the welcome dialog and the claude_setup module it shares
                # with Settings (docs/specs/ANTS-5558-welcome-dialog.md INV-1..INV-10).
                tests/features/welcome_dialog/test_welcome_dialog.cpp
                tests/features/welcome_dialog/test_claude_setup.cpp
                # ANTS-6708 — Settings and the welcome dialog install the hook pack.
                tests/features/hook_pack_install/test_hook_pack_install.cpp
                # ANTS-5560 — the AppImage updates itself
                # (docs/specs/ANTS-5560-appimage-self-update.md INV-1..INV-9).
                tests/features/self_update/test_self_update.cpp
                # ANTS-5082 — the About text names no retired renderer.
                tests/features/about_text_current/test_about_text_current.cpp
                tests/features/portal_session_close/test_portal_session_close.cpp
                tests/features/styled_font_kerning_off/test_styled_font_kerning_off.cpp
                # ANTS-4456 — a new per-style family must invalidate shaped runs.
                tests/features/styled_font_cache_invalidation/test_styled_font_cache_invalidation.cpp
                # ANTS-4456 — a wide char adds two cell widths to a bg run, not three.
                tests/features/wide_char_bg_run_width/test_wide_char_bg_run_width.cpp
                tests/features/sigpipe_ignore/test_sigpipe_ignore.cpp
                tests/features/pty_dtor_off_main_thread/test_pty_dtor_off_main_thread.cpp
                tests/features/terminal_partial_update_mode/test_terminal_partial_update_mode.cpp
                tests/features/command_mark_gutter/test_command_mark_gutter.cpp
                tests/features/osc133_last_command/test_osc133_last_command.cpp
                # ANTS-5034 — View → Opacity reaches open terminals (source-scrape).
                tests/features/view_opacity_live/test_view_opacity_live.cpp
                tests/features/scroll_snapshot_intent/test_scroll_snapshot_intent.cpp
                tests/features/sync_output_snapshot/test_sync_output_snapshot.cpp
                tests/features/vtbatch_zero_copy/test_vtbatch_zero_copy.cpp
                tests/features/shift_enter_bracketed_paste/test_shift_enter.cpp
                tests/features/kwin_position_tracker/test_kwin_position_tracker.cpp
                # ANTS-5577 release pipeline (release.yml + release.sh).
                tests/features/release_pipeline/test_release_pipeline.cpp
                # ANTS-4529 the bump recipe must not edit a rendered file.
                tests/features/bump_recipe_no_generated_files/test_bump_recipe_no_generated_files.cpp
                # ANTS-4273 ants.notify() must reach the host, not stop at PluginManager.
                tests/features/plugin_notify_wiring/test_plugin_notify_wiring.cpp
                # ANTS-5025 — VerifyTrust::ModalClient::prompt must marshal its
                # dialog body onto the GUI thread when called from a worker, and
                # a refused GUI marshal must yield Headless without running it.
                tests/features/verify_trust_modal_gui_thread/test_verify_trust_modal_gui_thread.cpp
                # ANTS-5479 — the trust dialog never clips a button label.
                tests/features/verify_trust_modal_buttons_fit/test_verify_trust_modal_buttons_fit.cpp
                # ANTS-5575 — scroll areas show the dialog's themed background.
                tests/features/scrollarea_theme_background/test_scrollarea_theme_background.cpp
                # ANTS-5480 — MD-1 to MD-3 of verify_trust_gate, on the built dialog.
                tests/features/verify_trust_gate/test_verify_trust_prompt.cpp
                # ANTS-6633 — the dialog-show trace line is one honest line.
                tests/features/dialog_show_tracer/test_dialog_show_tracer.cpp)
    # command_palette_ghost_completion uses QSignalSpy (Qt6::Test).
    target_link_libraries(test_chrome PRIVATE Qt6::Test)
    set_property(SOURCE tests/features/secret_box/test_secret_box.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_SECRET_BOX_BIN="$<TARGET_FILE:ants-secret-box>")
    add_dependencies(test_chrome ants-secret-box)
    target_compile_definitions(test_chrome PRIVATE
        SRC_MAIN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/main.cpp"
        "${_ants_mainwindow_sources_def}"
        "${_ants_mcp_registry_def}"
        "ANTS_CLAUDESTATUSWIDGETS_SOURCES=\"${_ants_claudestatuswidgets_joined}\""
        # ANTS-4273 INV-5 — the doc claimed ants.notify() was a no-op.
        PLUGINS_MD_PATH="${CMAKE_SOURCE_DIR}/PLUGINS.md"
        SRC_MAINWINDOW_H_PATH="${CMAKE_SOURCE_DIR}/src/mainwindow.h"
        MAINWINDOW_H="${CMAKE_SOURCE_DIR}/src/mainwindow.h"
        SRC_TERMINALWIDGET_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalwidget.cpp"
        SRC_TERMINALWIDGET_H_PATH="${CMAKE_SOURCE_DIR}/src/terminalwidget.h"
        TERMINALWIDGET_CPP="${CMAKE_SOURCE_DIR}/src/terminalwidget.cpp"
        SRC_CONFIG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/config.cpp"
        SRC_SETTINGSDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.h"
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp"
        SRC_CLAUDESETUP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudesetup.cpp"
        SRC_THEMEDSTYLESHEET_CPP_PATH="${CMAKE_SOURCE_DIR}/src/themedstylesheet.cpp"
        COMMANDPALETTE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/commandpalette.cpp"
        DIALOGFOCUS_H="${CMAKE_SOURCE_DIR}/src/dialogfocus.h"
        SRC_DIFFVIEWER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/diffviewer.cpp"
        "ANTS_AUDITDIALOG_SOURCES=\"${_ants_auditdialog_joined}\""
        SRC_RELEASE_WORKFLOW_PATH="${CMAKE_SOURCE_DIR}/.github/workflows/release.yml"
        SRC_CMAKELISTS_TXT_PATH="${CMAKE_SOURCE_DIR}/CMakeLists.txt"
        SRC_DIR="${CMAKE_SOURCE_DIR}/src")

    # ANTS-4797 — a per-TEST path define belongs on its own source, not on
    # the bundle. Every define in the block above lands on EVERY TU's command
    # line, so adding one for a single test invalidates the whole bundle.
    # Measured on test_audit: adding one define per-source rebuilds 1 TU,
    # adding the same define target-wide rebuilds 54. Adding a feature test
    # that scrapes a source file is this repo's most common build operation,
    # so a NEW define goes here. The block above keeps what is genuinely
    # shared across the bundle.
    #
    # set_property(APPEND) rather than set_source_files_properties(PROPERTIES):
    # that signature takes name/value PAIRS, so a source needing two defines
    # fails to configure outright.
    set_property(SOURCE tests/features/vtbatch_zero_copy/test_vtbatch_zero_copy.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        TERMINALWIDGET_H="${CMAKE_SOURCE_DIR}/src/terminalwidget.h"
        VTSTREAM_H="${CMAKE_SOURCE_DIR}/src/vtstream.h"
        VTSTREAM_CPP="${CMAKE_SOURCE_DIR}/src/vtstream.cpp")
    set_property(SOURCE tests/features/terminal_a11y/test_terminal_a11y.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_TERMINALACCESSIBLE_PATH="${CMAKE_SOURCE_DIR}/src/terminalaccessible.h")
    set_property(SOURCE tests/features/tab_rename_persist/test_tab_rename_persist.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_SESSIONMANAGER_H_PATH="${CMAKE_SOURCE_DIR}/src/sessionmanager.h")
    set_property(SOURCE tests/features/global_shortcuts_portal/test_global_shortcuts_portal.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_GLOBALSHORTCUTSPORTAL_H_PATH="${CMAKE_SOURCE_DIR}/src/globalshortcutsportal.h"
        SRC_GLOBALSHORTCUTSPORTAL_CPP_PATH="${CMAKE_SOURCE_DIR}/src/globalshortcutsportal.cpp")
    set_property(SOURCE tests/features/portal_session_close/test_portal_session_close.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_GLOBALSHORTCUTSPORTAL_H_PATH="${CMAKE_SOURCE_DIR}/src/globalshortcutsportal.h"
        SRC_GLOBALSHORTCUTSPORTAL_CPP_PATH="${CMAKE_SOURCE_DIR}/src/globalshortcutsportal.cpp")
    set_property(SOURCE tests/features/command_mark_gutter/test_command_mark_gutter.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_CONFIG_H_PATH="${CMAKE_SOURCE_DIR}/src/config.h"
        SRC_CONFIG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/config.cpp"
        SRC_SETTINGSDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.h"
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp")
    set_property(SOURCE tests/features/confirm_close_with_processes/test_confirm_close_with_processes.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_CONFIG_H_PATH="${CMAKE_SOURCE_DIR}/src/config.h")
    set_property(SOURCE tests/features/menubar_hover_stylesheet/test_menubar_hover_stylesheet.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_OPAQUEMENUBAR_PATH="${CMAKE_SOURCE_DIR}/src/opaquemenubar.h"
        SRC_OPAQUEFILL_PATH="${CMAKE_SOURCE_DIR}/src/opaquefill.h"
        SRC_THEMEDSTYLESHEET_CPP_PATH="${CMAKE_SOURCE_DIR}/src/themedstylesheet.cpp")
    set_property(SOURCE tests/features/tabbar_statusbar_opaque/test_tabbar_statusbar_opaque.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_OPAQUESTATUSBAR_PATH="${CMAKE_SOURCE_DIR}/src/opaquestatusbar.h"
        SRC_OPAQUEFILL_PATH="${CMAKE_SOURCE_DIR}/src/opaquefill.h"
        SRC_COLOREDTABBAR_CPP_PATH="${CMAKE_SOURCE_DIR}/src/coloredtabbar.cpp"
        SRC_COLOREDTABBAR_H_PATH="${CMAKE_SOURCE_DIR}/src/coloredtabbar.h")
    set_property(SOURCE tests/features/tab_bar_named_values/test_tab_bar_named_values.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_COLOREDTABBAR_H_PATH="${CMAKE_SOURCE_DIR}/src/coloredtabbar.h")
    set_property(SOURCE tests/features/a11y_chrome_names/test_a11y_chrome_names.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        TITLEBAR_CPP_PATH="${CMAKE_SOURCE_DIR}/src/titlebar.cpp")
    set_property(SOURCE tests/features/clipboard_redaction/test_clipboard_redaction.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        CLIPBOARDGUARD_H="${CMAKE_SOURCE_DIR}/src/clipboardguard.h")
    set_property(SOURCE tests/features/kwin_position_tracker/test_kwin_position_tracker.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        KWINPOS_CPP="${CMAKE_SOURCE_DIR}/src/kwinpositiontracker.cpp"
        KWINPOS_H="${CMAKE_SOURCE_DIR}/src/kwinpositiontracker.h"
        CMAKELISTS_TXT="${CMAKE_SOURCE_DIR}/CMakeLists.txt")
    set_property(SOURCE tests/features/pty_dtor_off_main_thread/test_pty_dtor_off_main_thread.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_PTYHANDLER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/ptyhandler.cpp")
    set_property(SOURCE tests/features/help_about_menu/test_help_about_menu.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_ABOUTDIALOGS_PATH="${CMAKE_SOURCE_DIR}/src/aboutdialogs.cpp")
    set_property(SOURCE tests/features/welcome_dialog/test_welcome_dialog.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_WELCOMEDIALOG_PATH="${CMAKE_SOURCE_DIR}/src/welcomedialog.cpp")
    set_property(SOURCE tests/features/welcome_dialog/test_claude_setup.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_ABOUTDIALOGS_PATH="${CMAKE_SOURCE_DIR}/src/aboutdialogs.cpp")
    set_property(SOURCE tests/features/hook_pack_install/test_hook_pack_install.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_HOOKS_DIR="${CMAKE_SOURCE_DIR}/hooks"
        SRC_INSTALL_HOOKS_SH="${CMAKE_SOURCE_DIR}/tools/install-hooks.sh"
        SRC_CMAKELISTS_TXT_PATH="${CMAKE_SOURCE_DIR}/CMakeLists.txt"
        SRC_ANTS_TERMINAL_SPEC_PATH="${CMAKE_SOURCE_DIR}/packaging/opensuse/ants-terminal.spec"
        SRC_WELCOMEDIALOG_PATH="${CMAKE_SOURCE_DIR}/src/welcomedialog.cpp"
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp")
    set_property(SOURCE tests/features/self_update/test_self_update.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_SELFUPDATE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/selfupdate.cpp"
        SRC_UPDATEDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/updatedialog.cpp"
        SIGN_SCRIPT_PATH="${CMAKE_SOURCE_DIR}/tools/sign-update-manifest.sh"
        PUBKEY_PEM_PATH="${CMAKE_SOURCE_DIR}/packaging/update-signing/ants-update.pub.pem"
        RELEASE_YML_PATH="${CMAKE_SOURCE_DIR}/.github/workflows/release.yml")
    # A no-libsodium build compiles the verifier out; the test must know.
    if(SODIUM_FOUND)
        set_property(SOURCE tests/features/self_update/test_self_update.cpp
            APPEND PROPERTY COMPILE_DEFINITIONS ANTS_HAVE_LIBSODIUM=1)
    endif()
    set_property(SOURCE tests/features/ui_state_persistence/test_ui_state_persistence.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_ROADMAPDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/roadmapdialog.cpp"
        SRC_AUDITDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/auditdialog.h")
    set_property(SOURCE tests/features/release_pipeline/test_release_pipeline.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        RELEASE_SH_PATH="${CMAKE_SOURCE_DIR}/packaging/release.sh")
    set_property(SOURCE tests/features/bump_recipe_no_generated_files/test_bump_recipe_no_generated_files.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        BUMP_JSON_PATH="${CMAKE_SOURCE_DIR}/.claude/bump.json"
        CHECK_VERSION_DRIFT_SH_PATH="${CMAKE_SOURCE_DIR}/packaging/check-version-drift.sh"
        LIVE_ROADMAP_PATH="${CMAKE_SOURCE_DIR}/ROADMAP.md")
    set_property(SOURCE tests/features/roadmap_status_bar_refresh/test_roadmap_status_bar_refresh.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        DOCS_STATUS_BAR_STANDARD_PATH="${CMAKE_SOURCE_DIR}/docs/standards/status-bar.md")
    set_property(SOURCE tests/features/crash_safe_session_persist/test_crash_safe_session_persist.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_MAIN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/main.cpp")
    set_property(SOURCE tests/features/window_cell_size/test_window_cell_size.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_TERMINALWIDGET_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalwidget.cpp"
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp")
    set_property(SOURCE tests/features/pty_foreground_attr_reset/test_pty_foreground_attr_reset.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_PTYHANDLER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/ptyhandler.cpp"
        SRC_VTSTREAM_CPP_PATH="${CMAKE_SOURCE_DIR}/src/vtstream.cpp")

    # ANTS-1217 Phase 4: Claude integration + allowlist + AI + SSH +
    # shell-utils tests. Bundle pulls in claude_lib (its primary subject)
    # plus chrome+dialogs+vt+core because (a) several tests grep
    # mainwindow.cpp, (b) sshdialog/aidialog live in dialogs_lib,
    # (c) chrome_lib requires its claude/dialogs/audit cross-refs to
    # link, just like test_chrome.
    ants_add_gui_bundle(test_claude
        LIBS    ${ANTS_FULL_STACK_LIBS}
        SOURCES tests/features/claude_status_bar/test_claude_status.cpp
                tests/features/claude_status_bar_per_tab/test_claude_status_bar_per_tab.cpp
                tests/features/claude_plan_mode_detection/test_claude_plan_mode.cpp
                tests/features/claude_tab_status_indicator/test_claude_tab_tracker.cpp
                tests/features/claude_transcript_robustness/test_claude_transcript_robustness.cpp
                # ANTS-6324 — the state readers against whole sessions.
                tests/features/claude_transcript_replay/test_claude_transcript_replay.cpp
                # ANTS-4457 — retry transcript resolution until it succeeds.
                tests/features/transcript_resolution_retry/test_transcript_resolution_retry.cpp
                # ANTS-4457 — every source of a project path is traversal-checked.
                tests/features/project_path_traversal_gate/test_project_path_traversal_gate.cpp
                # ANTS-4457 — installed hook events and handled ones must agree.
                tests/features/hook_events_wired/test_hook_events_wired.cpp
                # ANTS-4457 — the close-tag scrub matches its open sibling.
                tests/features/envelope_close_tag_scrub/test_envelope_close_tag_scrub.cpp
                # ANTS-4457 — the shared caller_cwd description states the refusal.
                tests/features/caller_cwd_schema_truth/test_caller_cwd_schema_truth.cpp
                # ANTS-4457 — token_usage books a dispatch by what happened.
                tests/features/dispatch_result_accounting/test_dispatch_result_accounting.cpp
                # ANTS-4457 — the switch-confirm poll constructs no Config.
                tests/features/switch_confirm_config_reuse/test_switch_confirm_config_reuse.cpp
                tests/features/allowlist_add/test_allowlist_add.cpp
                # ANTS-5092 — corrupt allowlist reported; tool-result user entries not blank.
                tests/features/claude_dialog_empty_states/test_claude_dialog_empty_states.cpp
                # ANTS-1993 — permission-prompt structural gate (anti-spoof).
                tests/features/claude_permission_prompt_structure/test_claude_permission_prompt_structure.cpp
                # ANTS-1996 — wrapMcpData neutralises XML comment markers.
                tests/features/mcp_wrap_comment_escape/test_mcp_wrap_comment_escape.cpp
                tests/features/mcp_etag_refusal/test_mcp_etag_refusal.cpp
                # ANTS-2102 — nested-loop socket use-after-free guard lock.
                tests/features/socket_readyread_uaf_guard/test_socket_readyread_uaf_guard.cpp
                # ANTS-2131 — blocking MCP verbs dispatch off the main thread.
                tests/features/mcp_verb_offthread_guard/test_mcp_verb_offthread_guard.cpp
                tests/features/mcp_async_dispatch/test_mcp_async_dispatch.cpp
                # ANTS-5208 — the idle shared lane frees the parse caches.
                tests/features/mcp_idle_cache_release/test_mcp_idle_cache_release.cpp
                # ANTS-1677 INV-6 — the live tools/list reply, for ANTS-4919.
                tests/features/mcp_tools_list_live/test_mcp_tools_list_live.cpp
                # ANTS-5144 — one socket listener per path, shared by windows.
                tests/features/shared_socket_listener/test_shared_socket_listener.cpp
                # ANTS-7912 — the session socket and the reply-pages switch.
                tests/features/claude_session_request/test_claude_session_request.cpp
                tests/features/claude_fresh_start/test_claude_fresh_start.cpp
                # ANTS-5570 — the workflow-pack switch.
                tests/features/claude_workflow_pack/test_claude_workflow_pack.cpp
                # ANTS-1057 — File → New Project, from a template folder.
                tests/features/new_project/test_new_project.cpp
                tests/features/worktree_session/test_worktree_session.cpp
                # ANTS-2171 — What's New opens once after an update.
                tests/features/whats_new/test_whats_new.cpp
                # ANTS-1108 — Tools → Workflow.
                tests/features/workflow_window/test_workflow_window.cpp
                # ANTS-7307 — inject-key reaches window shortcuts.
                tests/features/remote_control_inject_key/test_remote_control_inject_key.cpp
                # ANTS-4932 — ants-mcpd, run as a child process.
                tests/features/standalone_mcp_server/test_standalone_mcp_server.cpp
                # ANTS-5506 — ants-mcpd --call, run as a child process.
                tests/features/mcpd_call/test_mcpd_call.cpp
                # ANTS-2094, ANTS-6829 — the same binary's offload and tool_info.
                tests/features/mcp_result_offload/test_mcp_result_offload_wire.cpp
                tests/features/mcp_tool_info_verb/test_mcp_tool_info_wire.cpp
                # ANTS-6771 — an unknown op is bad_mode on every multi-op verb.
                tests/features/mcp_unknown_op_code/test_mcp_unknown_op_code.cpp
                # ANTS-5485 — removed verbs say what replaced them.
                tests/features/mcp_removed_verbs/test_mcp_removed_verbs.cpp
                # The status bar's context meter: tokens, window, readability.
                tests/features/claude_context_meter/test_claude_context_meter.cpp
                # ANTS-5254 — roadmap_log's op enum matches its dispatch.
                tests/features/roadmap_log_op_enum/test_roadmap_log_op_enum.cpp
                # ANTS-5464 — ants-mcpd asks the terminal to prompt for trust.
                tests/features/mcpd_trust_prompt/test_mcpd_trust_prompt.cpp
                # ANTS-5236 — the Claude hook and MCP sockets bind in the private
                # runtime directory.
                tests/features/claude_socket_runtime_dir/test_claude_socket_runtime_dir.cpp
                # ANTS-5340 — the About dialog's ants-mcpd version line.
                tests/features/mcpd_about_version/test_mcpd_about_version.cpp
                # MC-5 — ants-mcpd never wires a VerifyTrust client into its
                # RemoteControl, so an untrusted .ants/verify.json runs unconditionally.
                tests/features/mcpd_verify_trust_wiring/test_mcpd_verify_trust_wiring.cpp
                # ANTS-5093 — a remote-control reply nobody reads does not pin the socket.
                tests/features/rc_reply_drain_guard/test_rc_reply_drain_guard.cpp
                # ANTS-5089 — the MCP socket answers an unparsable request.
                tests/features/mcp_parse_error_reply/test_mcp_parse_error_reply.cpp
                # ANTS-5089 — the Claude hook and MCP sockets cap live connections.
                tests/features/local_socket_connection_cap/test_local_socket_connection_cap.cpp
                # ANTS-5092 — the Projects dialog keeps a lazily loaded summary.
                tests/features/claude_projects_summary_cache/test_claude_projects_summary_cache.cpp
                # ANTS-5151 — every owner-only permission result is used.
                tests/features/owner_only_result_used/test_owner_only_result_used.cpp
                tests/features/allowlist_perms_postcommit/test_allowlist_perms_postcommit.cpp
                tests/features/ssh_dash_host_rejected/test_ssh_dash.cpp
                tests/features/ssh_extra_args_sanitize/test_ssh_extra_args.cpp
                tests/features/shellutils_whitelist/test_shellutils_whitelist.cpp
                tests/features/ai_insert_command_sanitize/test_ai_insert_command.cpp
                tests/features/ai_chat_history_cap/test_ai_chat_history_cap.cpp
                tests/features/claude_git_context_hook/test_installer_grep.cpp
                tests/features/ai_context_redaction/test_ai_context_redaction.cpp
                tests/features/ssh_control_master/test_ssh_control_master.cpp
                tests/features/claude_bg_tasks_button/test_claude_bg_tasks_button.cpp
                # ANTS-5092 — validated output path opened; finished output read once.
                tests/features/claude_bg_tasks_dialog_reads/test_claude_bg_tasks_dialog_reads.cpp
                tests/features/claude_transcript_incremental_parse/test_claude_transcript_incremental_parse.cpp
                # ANTS-1835/1840/1849 — prompt routing + model-chip focus.
                tests/features/claude_statusbar_focus_routing/test_claude_statusbar_focus_routing.cpp
                # ANTS-1850/1851 — per-shell prompt dedup + tab-switch re-show.
                tests/features/claude_prompt_lifecycle/test_claude_prompt_lifecycle.cpp
                # ANTS-1858 — AskUserQuestion lights the awaiting-input dot.
                tests/features/claude_question_prompt_dot/test_claude_question_prompt_dot.cpp
                tests/features/claude_prompt_jump/test_claude_prompt_jump.cpp
                tests/features/claude_state_dot_palette/test_claude_state_dot_palette.cpp
                tests/features/claude_task_list/test_claude_task_list.cpp
                # ANTS-1285 — both trackers share one transcript watch.
                tests/features/transcript_watch_shared/test_transcript_watch_shared.cpp
                tests/features/claude_session_freshness/test_claude_session_freshness.cpp
                tests/features/claude_task_list_session_isolation/test_claude_task_list_session_isolation.cpp
                tests/features/claude_pid_replacement/test_claude_pid_replacement.cpp
                # ANTS-1873 — single-source-of-truth Claude state resolver.
                tests/features/claude_state_resolver/test_claude_state_resolver.cpp
                # ANTS-5754 — the model suggestion chip: off switch, tooltip, home model.
                tests/features/model_suggestion_chip/test_model_suggestion_chip.cpp
                # ANTS-1915 — deferred manual chip-switch wiring guard.
                tests/features/model_switch_deferred_chip/test_deferred_chip_wiring.cpp
                tests/features/mcp_extra_tools/test_mcp_extra_tools.cpp
                tests/features/tasks_chip_done_over_total/test_tasks_chip_done_over_total.cpp
                # ANTS-1859 — tasks/refresh dedup key excludes transcript mtime.
                tests/features/tasks_refresh_log_dedup/test_tasks_refresh_log_dedup.cpp
                tests/features/mcp_roadmap_status_filter/test_mcp_roadmap_status_filter.cpp
                tests/features/mcp_tools_list_schema/test_mcp_tools_list_schema.cpp
                tests/features/mcp_workspace_search/test_mcp_workspace_search.cpp
                tests/features/mcp_file_outline/test_mcp_file_outline.cpp
                tests/features/mutation_probe/test_mutation_probe.cpp
                # ANTS-1855 — read_log filter verb.
                tests/features/mcp_read_log/test_mcp_read_log.cpp
                # ANTS-5110 — debug log rotates while writing; read_log refuses non-regular files.
                tests/features/diagnostics_guards/test_diagnostics_guards.cpp
                # ANTS-2021 — read_region slice verb.
                tests/features/mcp_read_region/test_mcp_read_region.cpp
                # ANTS-2022 — apply_edits batch edit verb.
                tests/features/mcp_apply_edits/test_mcp_apply_edits.cpp
                # ANTS-1637 — codebase_index structural-map verb.
                tests/features/mcp_codebase_index/test_mcp_codebase_index.cpp
                tests/features/mcp_codebase_index_ranked/test_mcp_codebase_index_ranked.cpp
                # ANTS-4914 — one line saying what each file is for.
                tests/features/file_purpose/test_file_purpose.cpp
                # ANTS-2139 — docs_index documentation-map verb.
                tests/features/mcp_docs_index/test_mcp_docs_index.cpp
                # ANTS-3786 — docs_index reads Status with the shared
                # header-field rule (the third consumer of ANTS-3785's).
                tests/features/docsindex_header_field/test_docsindex_header_field.cpp
                # ANTS-3601 — doc_integrity verb (enumeration + kinds filter + wiring).
                tests/features/doc_integrity_verb/test_doc_integrity_verb.cpp
                # ANTS-3636 doc_citations verb layer + its six registration hooks.
                tests/features/doc_citations_verb/test_doc_citations_verb.cpp
                tests/features/doc_citations_checks/test_doc_citations_checks.cpp
                # ANTS-3661 — doc_symbols engine (harvest, resolution, tri-state)
                # and its verb layer (vocabulary scrape + refusal minimums).
                tests/features/doc_symbols/test_doc_symbols.cpp
                tests/features/doc_symbols_verb/test_doc_symbols_verb.cpp
                # ANTS-3689 — doc_symbols only= row filter.
                tests/features/doc_symbols_only_filter/test_doc_symbols_only_filter.cpp
                # ANTS-5313 — doc_symbols mode:"locator".
                tests/features/doc_symbols_locator/test_doc_symbols_locator.cpp
                # ANTS-5265 — doc_symbols count_only.
                tests/features/doc_symbols_count_only/test_doc_symbols_count_only.cpp
                # ANTS-3662 — spec_lint engine (five checks, two of them gated)
                # and its verb layer (candidate contract + refusal minimums).
                tests/features/spec_lint/test_spec_lint.cpp
                tests/features/spec_lint_verb/test_spec_lint_verb.cpp
                tests/features/build_target_for/test_build_target_for.cpp
                # ANTS-5096 — atomic mutation writes, cmake_path validated, outline paths capped.
                tests/features/workspace_verb_guards/test_workspace_verb_guards.cpp
                # ANTS-3660 — doc_dedup engine (segmentation, threshold,
                # exclusions, clustering) and its verb layer (report-only
                # contract + refusal minimums).
                tests/features/doc_dedup/test_doc_dedup.cpp
                tests/features/doc_dedup_verb/test_doc_dedup_verb.cpp
                # ANTS-3663 — doc_lint verb layer: the refusals, the cap and the
                # deliberate absence from isEtagSupportedTool.
                tests/features/doc_lint_verb/test_doc_lint_verb.cpp
                # ANTS-3669 — doc_lint FIX path: the autoFixable gate, the
                # patch-not-regeneration contract and the write preconditions.
                tests/features/doc_lint_fix/test_doc_lint_fix.cpp
                # ANTS-5293 — doc_lint genre:"auto": checks by declared genre.
                tests/features/doc_lint_genre/test_doc_lint_genre.cpp
                # ANTS-5099 — shared fence rule in the TOC writer; checked cache commit.
                tests/features/doc_engine_guards/test_doc_engine_guards.cpp
                # ANTS-2160 — per-project .ants/project.json settings file.
                tests/features/project_settings/test_project_settings.cpp
                # ANTS-2161 — layout auto-detect + project_settings verb.
                tests/features/project_settings_verb/test_project_settings_verb.cpp
                # ANTS-2093 — project_query sandboxed server-side query verb.
                tests/features/project_query/test_project_query.cpp
                # ANTS-2159 — file_outline C++ scanner scope-awareness.
                tests/features/fileoutline_cpp_scanner/test_fileoutline_cpp_scanner.cpp
                # ANTS-2158 — eager-load high-frequency MCP verbs.
                tests/features/mcp_eager_load/test_mcp_eager_load.cpp
                tests/features/mcp_load_hint/test_mcp_load_hint.cpp   # ANTS-5736
                # ANTS-2156 — similar_code include_bodies (exemplar retrieval).
                tests/features/similar_code_bodies/test_similar_code_bodies.cpp
                # ANTS-2157 — read_region call_sequence (integration brief).
                tests/features/read_region_call_sequence/test_read_region_call_sequence.cpp
                # ANTS-2222 — read_region symbol-mode aggregate full body.
                tests/features/read_region_aggregate_body/test_read_region_aggregate_body.cpp
                # ANTS-2221 — read_region markdown section: selector.
                tests/features/read_region_md_section/test_read_region_md_section.cpp
                # ANTS-2219 — read_regions batched multi-selector verb.
                tests/features/read_regions/test_read_regions.cpp
                # ANTS-5103 — read_region first-line clip, page progress, index cache commit.
                tests/features/index_read_paging_guards/test_index_read_paging_guards.cpp
                # ANTS-2228 — file_outline typedef-struct aggregate registration.
                tests/features/file_outline_typedef_struct/test_file_outline_typedef_struct.cpp
                # ANTS-3800 — the GLSL lane. Drives FileOutline::compute against
                # QTemporaryDir shaders; the extension-set case is what keeps
                # this verb agreeing with symbolquery.cpp's ANTS-3558 lane.
                tests/features/file_outline_glsl/test_file_outline_glsl.cpp
                tests/features/file_outline_sh/test_file_outline_sh.cpp
                # ANTS-4902 .uc outlines as brace-family (UnrealScript).
                tests/features/file_outline_unrealscript/test_file_outline_unrealscript.cpp
                # ANTS-1961 / ANTS-1962 / ANTS-1963 — feedback + spec_log verbs.
                tests/features/mcp_feedback_query/test_mcp_feedback_query.cpp
                # ANTS-3519 feedback_query resolves foreign-prefix mapped ids
                # against the sibling roadmap that owns the prefix.
                tests/features/feedback_query_foreign_resolve/test_feedback_query_foreign_resolve.cpp
                # ANTS-4471 feedback_query miss offers candidates from the
                # configured shared corpus root, or says what it searched.
                tests/features/feedback_query_shared_root/test_feedback_query_shared_root.cpp
                # ANTS-4898 the bundle main sandboxes XDG_CONFIG_HOME, so no
                # test reads the developer's live settings (or writes by them).
                tests/features/test_bundle_config_sandbox/test_bundle_config_sandbox.cpp
                # ANTS-4836 roadmap_query filters by kind, and refuses an
                # unrecognised one rather than returning the full set.
                tests/features/roadmap_query_kind_filter/test_roadmap_query_kind_filter.cpp
                tests/features/roadmap_query_bullet_fields/test_roadmap_query_bullet_fields.cpp
                # ANTS-4985 — the provenance axis `kind` cannot carry.
                tests/features/roadmap_query_source_filter/test_roadmap_query_source_filter.cpp
                # ANTS-4989 — the observable for 3.5.3's review-fix rule.
                tests/features/roadmap_log_review_kind_advisory/test_roadmap_log_review_kind_advisory.cpp
                # ANTS-8039 — an item's priority through the verbs.
                tests/features/roadmap_priority/test_roadmap_priority.cpp
                tests/features/mcp_feedback_log/test_mcp_feedback_log.cpp
                # ANTS-4513 the feedback corpus in the roadmap store (INV-1..10).
                tests/features/feedback_store/test_feedback_store.cpp
                # ANTS-3504 feedback ship dates (held compact_resolved until ANTS-4513).
                tests/features/feedback_log_compact_resolved/test_feedback_log_compact_resolved.cpp
                # ANTS-3447 feedback_log op:assign_id (v2 inline triage write).
                tests/features/feedback_log_assign_id/test_feedback_log_assign_id.cpp
                # ANTS-3571 feedback_log op:assign_id honours the `note` param.
                tests/features/feedback_log_assign_id_note/test_assign_id_note.cpp
                # ANTS-3448 feedback_query marker-aware v2 un-triaged delta.
                tests/features/feedback_query_v2_delta/test_feedback_query_v2_delta.cpp
                tests/features/mcp_spec_log/test_mcp_spec_log.cpp
                # ANTS-3785 / ANTS-3672 — header-field extent rule (reader half
                # + the one-implementation scrape); the writer half is in
                # mcp_spec_log above.
                tests/features/spec_field_extent/test_spec_field_extent.cpp
                # ANTS-2129 — audit_falsepos_log write verb.
                tests/features/audit_falsepos_log/test_audit_falsepos_log.cpp
                # ANTS-2227 — dry_run preview parity (part 1).
                tests/features/mcp_dry_run_parity/test_mcp_dry_run_parity.cpp
                # ANTS-1390 ~global / ~claude-config caller_cwd sentinel
                # for path tools (workspace_search, file_outline).
                tests/features/mcp_global_config_sentinel/test_mcp_global_config_sentinel.cpp
                # ANTS-1406 last_audit_summary `since_commit` short-circuit.
                tests/features/mcp_last_audit_summary_since_commit/test_mcp_last_audit_summary_since_commit.cpp
                tests/features/mcp_git_state/test_mcp_git_state.cpp
                # ANTS-5098 — git_state flags a read past GitWrap's stdout cap.
                tests/features/git_state_truncation/test_git_state_truncation.cpp
                # ANTS-7160 — a whole-tree rename sweep skips vendored files.
                tests/features/git_state_vendored/test_git_state_vendored.cpp
                # ANTS-5505 — git_state op:"hooks" reports the push-gate wiring.
                tests/features/git_hooks_report/test_git_hooks_report.cpp
                # ANTS-1839 — GitWrap per-caller stdout budget.
                tests/features/gitwrap_stdout_cap/test_gitwrap_stdout_cap.cpp
                # ANTS-5527 — inside a Flatpak, tools run on the host.
                tests/features/flatpak_host_tools/test_flatpak_host_tools.cpp
                # ANTS-8008 — git runs no program a repository's config names.
                tests/features/git_config_safety/test_git_config_safety.cpp
                # ANTS-5171 — copies of the files before each Claude step.
                tests/features/turn_snapshot/test_turn_snapshot.cpp
                tests/features/turn_undo_dialog/test_turn_undo_dialog.cpp
                # ANTS-4999 — read-only git calls skip optional index locks.
                tests/features/git_optional_locks/test_git_optional_locks.cpp
                # ANTS-3377 — git_state op:diff hunk-header parser.
                tests/features/git_diff_hunks/test_git_diff_hunks.cpp
                # ANTS-5508 — git_state added lines, log stat, rename sweep.
                tests/features/git_state_filters/test_git_state_filters.cpp
                tests/features/mcp_subsystem/test_mcp_subsystem.cpp
                tests/features/mcp_provider_registry/test_mcp_provider_registry.cpp
                tests/features/mcp_last_audit_summary/test_mcp_last_audit_summary.cpp
                tests/features/mcp_indie_review_tools/test_mcp_indie_review_tools.cpp
                tests/features/indie_review_corroborate_dir/test_indie_review_corroborate_dir.cpp
                # ANTS-5125 — one corroboration walk per round, split by
                # lane count, instead of two walks diffed by (file, line).
                tests/features/review_corroboration_single_pass/test_review_corroboration_single_pass.cpp
                tests/features/indie_review_near_miss/test_indie_review_near_miss.cpp
                tests/features/indie_review_shared_symbol/test_indie_review_shared_symbol.cpp
                tests/features/mcp_verify_changes_tool/test_mcp_verify_changes_tool.cpp
                tests/features/mcp_token_usage_tool/test_mcp_token_usage_tool.cpp
                tests/features/mcp_roadmap_section_slice/test_mcp_roadmap_section_slice.cpp
                tests/features/mcp_cold_eyes/test_mcp_cold_eyes.cpp
                # ANTS-3567 indie_review_partition sparse-partition hint (source_paths ad-hoc).
                tests/features/indie_review_partition_sparse_hint/test_sparse_hint.cpp
                tests/features/mcp_session_memory/test_mcp_session_memory.cpp
                # ANTS-1723 — workflow_state MCP tool.
                tests/features/mcp_workflow_state/test_mcp_workflow_state.cpp
                tests/features/mcp_output_sanitisation/test_mcp_output_sanitisation.cpp
                # ANTS-2218 — opt-in raw (verbatim) framing for content reads.
                tests/features/mcp_raw_read/test_mcp_raw_read.cpp
                tests/features/mcp_path_anchor/test_mcp_path_anchor.cpp
                # ANTS-1357 + ANTS-1346 MCP perf bundle.
                tests/features/mcp_idempotent_read_cache/test_mcp_idempotent_read_cache.cpp
                tests/features/roadmap_section_cache_lru/test_roadmap_section_cache_lru.cpp
                # ANTS-1359 verify_changes session build-cache.
                tests/features/verify_changes_build_cache/test_verify_changes_build_cache.cpp
                # ANTS-1360 mcp_trace ring buffer.
                tests/features/mcp_trace_ring_buffer/test_mcp_trace_ring_buffer.cpp
                # ANTS-1396 terminalForCaller cross-project isolation.
                tests/features/terminal_for_caller_isolation/test_terminal_for_caller_isolation.cpp
                # ANTS-1404 per-tool caller_cwd contracts (Phase 3a).
                tests/features/mcp_caller_cwd_contracts/test_mcp_caller_cwd_contracts.cpp
                # ANTS-1400 caller_cwd_info diagnostic verb.
                tests/features/caller_cwd_info_verb/test_caller_cwd_info_verb.cpp
                # ANTS-1409 callerCwdSuffix descriptor helper.
                tests/features/mcp_caller_cwd_suffix_helper/test_mcp_caller_cwd_suffix_helper.cpp
                # ANTS-1398 roadmap_query rollup-bullet filter.
                tests/features/roadmap_query_filter_section_headers/test_roadmap_query_filter_section_headers.cpp
                # ANTS-1437 roadmap_query section_index mode.
                tests/features/roadmap_query_section_index/test_roadmap_query_section_index.cpp
                tests/features/roadmap_query_slugs_only/test_roadmap_query_slugs_only.cpp
                # ANTS-4616 store round-trip fidelity per body element type.
                tests/features/roadmap_body_element_roundtrip/test_roadmap_body_element_roundtrip.cpp
                tests/features/roadmap_render_pass_headings/test_roadmap_render_pass_headings.cpp
                # ANTS-4610 section_index narrowed by name.
                tests/features/roadmap_query_section_filter/test_roadmap_query_section_filter.cpp
                # ANTS-6365 two names for one argument refuse bad_op_combo.
                tests/features/mcp_alias_clash/test_mcp_alias_clash.cpp
                # ANTS-4611 no_roadmap_loaded names the root it searched.
                tests/features/roadmap_query_no_roadmap_refusal/test_roadmap_query_no_roadmap_refusal.cpp
                # ANTS-1881 roadmap_query mode:"headline_only".
                tests/features/roadmap_query_headline_only/test_roadmap_query_headline_only.cpp
                # ANTS-1922 roadmap_query mode:"bundles".
                tests/features/mcp_roadmap_bundles/test_roadmap_bundles.cpp
                # ANTS-4108 — spec_conformance engine conformance, and its verb
                # layer (handler-local ETag 304 + refusal minimums).
                tests/features/spec_conformance/test_spec_conformance.cpp
                tests/features/spec_conformance_verb/test_spec_conformance_verb.cpp
                # ANTS-1876 workspace_search payload knobs.
                tests/features/workspace_search_payload_knobs/test_workspace_search_payload_knobs.cpp
                # ANTS-2220 workspace_search enclosing_symbol annotation.
                tests/features/workspace_search_enclosing_symbol/test_workspace_search_enclosing_symbol.cpp
                # ANTS-3716 — cited_by: which document cites which anchor.
                # Behavioural against real fixture trees and a real rg (every
                # invariant is about what rg actually does), plus two source
                # scrapes. Shares workspace_search's extracted rg runner.
                tests/features/cited_by/test_cited_by.cpp
                # ANTS-6245 workspace_search timeout fallback through the git index.
                tests/features/workspace_search_timeout_fallback/test_workspace_search_timeout_fallback.cpp
                tests/features/workspace_search_timeout_fallback/test_searchprefilter.cpp
                tests/features/roadmap_source_witness/test_roadmap_source_witness.cpp
                tests/features/roadmap_log_store_preview_and_counter/test_roadmap_log_store_preview_and_counter.cpp
                # ANTS-1882 roadmap_query per-section ETag invariance.
                tests/features/roadmap_query_per_section_etag/test_roadmap_query_per_section_etag.cpp
                # ANTS-1880 spec_query + project_layout phases-dir recognition.
                tests/features/spec_query_phases_layout/test_spec_query_phases_layout.cpp
                # ANTS-1877 roadmap_log op:append stable-prefix project hint.
                tests/features/roadmap_log_stable_prefix_hint/test_roadmap_log_stable_prefix_hint.cpp
                tests/features/roadmap_log_stable_id_digit_prefix/test_roadmap_log_stable_id_digit_prefix.cpp
                # ANTS-1883 session_orient bundle verb.
                tests/features/session_orient_bundle/test_session_orient_bundle.cpp
                # ANTS-1423 Current preset excludes ✅ shipped bullets.
                tests/features/roadmap_current_preset_excludes_shipped/test_current_preset_excludes_shipped.cpp
                # ANTS-1417 every registered MCP tool has explicit CallerCwdContract entry.
                tests/features/mcp_caller_cwd_contracts_coverage/test_caller_cwd_contracts_coverage.cpp
                # ANTS-1419 every registerToolProvider call declares its contract at the call site.
                tests/features/mcp_call_site_contract/test_mcp_call_site_contract.cpp
                # ANTS-1418 refusal envelopes name caller_cwd_info diagnostic path.
                tests/features/mcp_refusal_envelope_hints/test_refusal_envelope_hints.cpp
                # ANTS-1425 roadmap_query narrator-bullet filter v2.
                tests/features/roadmap_query_narrator_filter/test_narrator_filter.cpp
                # ANTS-3583 roadmap_query prose-roadmap warning parity across status filters.
                tests/features/roadmap_query_prose_no_id_warning/test_prose_no_id_warning.cpp
                # ANTS-1646 roadmap_query duplicate-ID detector envelope field.
                tests/features/roadmap_query_duplicate_ids/test_roadmap_query_duplicate_ids.cpp
                # ANTS-1354 MCP tool descriptor version field.
                tests/features/mcp_tool_descriptor_version/test_tool_descriptor_version.cpp
                # ANTS-1416 MCP Required-contract baseline (session_memory + peers).
                tests/features/mcp_required_contract_baseline/test_required_contract_baseline.cpp
                # ANTS-1415 Phase 3b TabSpecific contract enforcement.
                tests/features/mcp_tabspecific_contract/test_mcp_tabspecific_contract.cpp
                # ANTS-1435 session_memory + project_layout read-op tenancy split.
                tests/features/session_memory_read_caller_cwd/test_session_memory_read_caller_cwd.cpp
                # ANTS-1436 roadmap_query pagination + auto-truncate.
                tests/features/roadmap_query_pagination/test_roadmap_query_pagination.cpp
                # ANTS-3543 auto-downshift a would-be-truncated list to its lean projection.
                tests/features/list_downshift/test_list_downshift.cpp
                # ANTS-1856 roadmap_query single-item id selector.
                tests/features/roadmap_query_by_id/test_roadmap_query_by_id.cpp
                # ANTS-1726 roadmap_query multi-item ids[] selector.
                tests/features/roadmap_query_by_ids/test_roadmap_query_by_ids.cpp
                # ANTS-3425 roadmap_query by-id/ids honours max_body_bytes (end-to-end).
                tests/features/roadmap_query_id_body_cap/test_roadmap_query_id_body_cap.cpp
                tests/features/roadmap_query_mode_hint/test_roadmap_query_mode_hint.cpp
                tests/features/read_regions_alias_conflict/test_read_regions_alias_conflict.cpp
                # ANTS-1696 roadmap_query section_shape hint for non-bullet sections.
                tests/features/roadmap_query_section_shape/test_roadmap_query_section_shape.cpp
                # ANTS-1441 roadmap_log op:flip for ants-v1 native format.
                tests/features/roadmap_log_flip_ants_v1/test_roadmap_log_flip_ants_v1.cpp
                # ANTS-1410 /audit skill spec-anchor drift detection.
                tests/features/audit_skill_anchors/test_audit_skill_anchors.cpp
                # ANTS-1351 v1 audit_run MCP verb.
                tests/features/mcp_audit_run/test_mcp_audit_run.cpp
                # ANTS-1713 audit_dismiss MCP verb (learned-FP write side).
                tests/features/audit_dismiss/test_audit_dismiss.cpp
                # ANTS-1397 v1 test_audit_* MCP trio.
                tests/features/mcp_test_audit_trio/test_mcp_test_audit_trio.cpp
                # ANTS-2096 paginated partition keeps pre-pass findings for brief.
                tests/features/test_audit_pagination_prepass/test_pagination_prepass.cpp
                # ANTS-1451 walkTestFiles build-tree exclusions.
                tests/features/test_audit_walk_exclusions/test_walk_exclusions.cpp
                # ANTS-4445 — Per-finding fold-in's missing production parser.
                tests/features/test_audit_actionable_parse/test_actionable_parse.cpp
                # ANTS-1624 libcheck C-unit framework detection.
                tests/features/test_audit_libcheck_detection/test_libcheck_detection.cpp
                # ANTS-1623 polyglot framework detection + ANTS-1627
                # Python literal/comment strip in pre-pass.
                tests/features/test_audit_polyglot_and_strip/test_polyglot_and_strip.cpp
                # ANTS-1399 tool_info(name) MCP verb.
                tests/features/mcp_tool_info_verb/test_mcp_tool_info_verb.cpp
                # ANTS-2079 description/detail split — trim wire blobs,
                # serve per-op detail via tool_info.
                tests/features/mcp_tool_detail_field/test_mcp_tool_detail_field.cpp
                # ANTS-1952 build-identity stamp in serverInfo / get_session_info.
                tests/features/mcp_build_identity/test_mcp_build_identity.cpp
                # ANTS-1402 dispatch-observer unification.
                tests/features/mcp_record_dispatch_unification/test_mcp_record_dispatch_unification.cpp
                # ANTS-1422 token_usage no_ci diagnostic envelope.
                tests/features/token_usage_no_ci_diagnostic/test_token_usage_no_ci_diagnostic.cpp
                # ANTS-1424 roadmap_log MCP write verb.
                tests/features/mcp_roadmap_log_verb/test_mcp_roadmap_log_verb.cpp
                # ANTS-1433 roadmap_log two-stage commit rollback seam.
                tests/features/mcp_roadmap_log_atomicity/test_mcp_roadmap_log_atomicity.cpp
                # ANTS-3397 roadmap_log greenfield .roadmap-counter auto-init.
                tests/features/roadmap_log_greenfield_counter/test_roadmap_log_greenfield_counter.cpp
                # ANTS-2031 roadmap_log format_mismatch on pass-headings docs.
                tests/features/mcp_roadmap_log_pass_format_mismatch/test_mcp_roadmap_log_pass_format_mismatch.cpp
                # ANTS-2126 roadmap_log pass-headings WRITER (append/flip/annotate).
                tests/features/mcp_roadmap_log_pass_writer/test_mcp_roadmap_log_pass_writer.cpp
                # ANTS-1717/1793 roadmap_log note append (annotate + flip-note).
                tests/features/roadmap_log_annotate/test_roadmap_log_annotate.cpp
                # ANTS-4470/4466/4464 roadmap_log op:annotate_batch, the store
                # path's committed-status report, and write_path.
                tests/features/roadmap_log_annotate_batch/test_roadmap_log_annotate_batch.cpp
                # ANTS-3406 roadmap_log op:amend_body (exact single-line body patch).
                tests/features/roadmap_log_amend_body/test_roadmap_log_amend_body.cpp
                # ANTS-4547/4550 — the shared wrapped-quotation matching rule,
                # and its two consumers (workspace_search, amend_body).
                tests/features/wrapped_quote_match/test_wrapped_quote_match.cpp
                # ANTS-4549 — a `note` is opaque prose: a bare trailer keyword
                # in one may not be re-parsed as metadata.
                tests/features/roadmap_log_note_trailer_guard/test_roadmap_log_note_trailer_guard.cpp
                # ANTS-4576 / ANTS-4548 — a body that stops declaring a
                # trailer key: what un-declaring means is the column's own
                # storage contract, not always a clear.
                tests/features/roadmap_log_trailer_undeclare/test_roadmap_log_trailer_undeclare.cpp
                tests/features/roadmap_log_amend_headline_store/test_roadmap_log_amend_headline_store.cpp
                tests/features/roadmap_log_amend_field/test_roadmap_log_amend_field.cpp
                # ANTS-4949 / ANTS-4968 — set_intro and set_preamble.
                tests/features/roadmap_log_set_intro/test_roadmap_log_set_intro.cpp
                tests/features/roadmap_log_elements/test_roadmap_log_elements.cpp
                # ANTS-4977 — dropped items published as 🚫.
                tests/features/roadmap_dropped_status/test_roadmap_dropped_status.cpp
                # ANTS-4958 — delete_section and move_section.
                tests/features/roadmap_log_section_ops/test_roadmap_log_section_ops.cpp
                # ANTS-4079 — item links: link/unlink, the parts guard, links on
                # id fetches, trailer round-trip, converted Dependencies:/Spec:.
                tests/features/roadmap_item_links/test_roadmap_item_links.cpp
                tests/features/roadmap_query_export/test_roadmap_query_export.cpp
                # ANTS-4580 — {{id:N}} tokens in append_batch.
                tests/features/roadmap_append_batch_id_tokens/test_roadmap_append_batch_id_tokens.cpp
                # ANTS-4970 — a wrapped amend_body match re-wraps.
                tests/features/roadmap_amend_body_rewrap/test_roadmap_amend_body_rewrap.cpp
                # ANTS-5087 — composed_trailers names exactly the trailer lines
                # the render wrote, asserted against the published file.
                tests/features/roadmap_composed_trailers/test_roadmap_composed_trailers.cpp
                tests/features/feedback_log_assign_id_batch/test_feedback_log_assign_id_batch.cpp
                # ANTS-4554 / ANTS-4558 / ANTS-4557 — a bullet body keeps its
                # own shape through the read path and the re-render.
                tests/features/roadmap_body_indent/test_roadmap_body_indent.cpp
                # ANTS-4404 — the write path's fence extents come from
                # MarkdownScan, so prose QUOTING fence syntax cannot make the
                # bullets below it unwritable.
                tests/features/roadmap_log_fence_span/test_roadmap_log_fence_span.cpp
                # ANTS-1690 roadmap_log op:flip_batch (N bullets, one commit).
                tests/features/roadmap_log_flip_batch/test_roadmap_log_flip_batch.cpp
                # ANTS-3809 — the write half: every op mutates the store and
                # re-renders on a migrated project. Behavioural through the
                # verbs, against stores the migration actually built.
                tests/features/roadmap_write_half/test_roadmap_write_half.cpp
                # ANTS-7808 — mode:"ledger" through the verb.
                tests/features/roadmap_ledger/test_roadmap_ledger_verb.cpp
                # ANTS-4715 — the shipped_since / shipped_until window.
                tests/features/roadmap_query_shipped_window/test_roadmap_query_shipped_window.cpp
                # ANTS-4485 — on a store-backed project the locating writes
                # find their target in the store, not in ROADMAP.md.
                tests/features/roadmap_store_locate/test_store_locate.cpp
                # ANTS-5334 — flip/annotate on a store-served pass-headings
                # roadmap write through the store; other writes refuse there.
                tests/features/roadmap_pass_store_write/test_roadmap_pass_store_write.cpp
                # ANTS-6641 — the smaller roadmap_query / roadmap_log fixes from
                # the 2026-11-06 reviews.
                tests/features/roadmap_log_review_fixes/test_roadmap_log_review_fixes.cpp
                # ANTS-5311 — ants-mcpd usage snapshots (drives cmdTokenUsage).
                tests/features/mcpd_usage_snapshots/test_mcpd_usage_snapshots.cpp
                # ANTS-4659 — undeclared-argument survey ledger and its wiring.
                tests/features/mcp_undeclared_args_survey/test_mcp_undeclared_args_survey.cpp
                # ANTS-4659 — the refusal the survey led to; compact everywhere.
                tests/features/mcp_undeclared_args_refused/test_mcp_undeclared_args_refused.cpp
                # ANTS-5351 — bad_status hints at `active` for a list value.
                tests/features/roadmap_query_status_hint/test_roadmap_query_status_hint.cpp
                # ANTS-4141 — the divergence guard: a render that would delete
                # a bullet the store never imported refuses instead. Same
                # harness as roadmap_write_half, same seam.
                tests/features/roadmap_divergence_guard/test_roadmap_divergence_guard.cpp
                tests/features/roadmap_write_history/test_roadmap_write_history.cpp
                # ANTS-4501 § 2.2 — forward stamping (INV-5/INV-6). Lives in
                # tests/features/roadmap_report/ beside slice 1's core-bundle
                # cases, but builds HERE: the stamps live in the roadmap_log
                # callers, so the clauses can only be driven through the verbs.
                tests/features/roadmap_report/test_roadmap_stamp.cpp
                # ANTS-4501 § 2.3 — the git backfill (INV-2/INV-3). Builds a
                # real repository with controlled author dates: the subject IS
                # a history walk, so a fake would assert against the harness.
                tests/features/roadmap_backfill_dates/test_roadmap_backfill_dates.cpp
                # ANTS-5315 step 4 — place_by_release. A real repository with
                # stable and pre-release tags, as roadmap_backfill_dates builds.
                tests/features/roadmap_place_by_release/test_roadmap_place_by_release.cpp
                # ANTS-4585 phase 2 — the trailer repair. Against a store the
                # migration actually built, because the subject is what
                # migration left behind.
                tests/features/roadmap_repair_trailers/test_roadmap_repair_trailers.cpp
                tests/features/roadmap_alloc_store_floor/test_roadmap_alloc_store_floor.cpp
                tests/features/roadmap_fold_in_store/test_roadmap_fold_in_store.cpp
                # ANTS-5638 — the header id high-water mark and the rebuild
                # that reads it, against a real store in a QTemporaryDir.
                tests/features/roadmap_id_high_water_mark/test_roadmap_id_high_water_mark.cpp
                # ANTS-4491 — roadmap_log op:"convert". Behavioural against a
                # real store in a QTemporaryDir; INV-2 and INV-4 use the
                # render's Layman gate as their forced pre-commit failure.
                tests/features/roadmap_convert/test_convert.cpp
                # ANTS-4500 — a synthesised id gets its own namespace and its
                # own counter. Here rather than in test_core: the cases drive
                # roadmap_log through RemoteControl, whose externals the core
                # bundle's subset link does not carry.
                tests/features/roadmap_synth_id/test_synth_id.cpp
                tests/features/roadmap_subdir_dispatch/test_roadmap_subdir_dispatch.cpp
                # ANTS-5667 — an outer folder resolves to its repo_root clone.
                tests/features/project_repo_root/test_project_repo_root.cpp
                # ANTS-4908 — the colony verb's caller split, likewise.
                tests/features/colony_verb/test_colony_verb.cpp
                # ANTS-4909 — the tab itself, in a real offscreen MainWindow.
                tests/features/colony_spawn_tab/test_colony_spawn_tab.cpp
                # ANTS-1604 — the terminal-reading MCP verbs, likewise.
                tests/features/mcp_terminal_verbs_live/test_mcp_terminal_verbs_live.cpp
                # ANTS-6295 — the open-work chip, likewise.
                tests/features/repo_open_work/test_repo_open_work.cpp
                # ANTS-6310 — know_how's handler, under an XdgGuard sandbox.
                tests/features/know_how/test_know_how_verb.cpp
                # ANTS-4070 — rotate a closed minor into its archive, and
                # retitle a section. Same shape as roadmap_write_half: through
                # the verbs, against stores the migration actually built.
                tests/features/roadmap_rotate_minor/test_roadmap_rotate_minor.cpp
                # ANTS-2059 roadmap_log flip/flip_batch on fully id-less ants-v1 bullets.
                tests/features/roadmap_log_flip_idless_antsv1/test_roadmap_log_flip_idless_antsv1.cpp
                # ANTS-3378 roadmap_log flip GFM headline locator (canonical headline match).
                tests/features/roadmap_log_flip_gfm_headline/test_roadmap_log_flip_gfm_headline.cpp
                # ANTS-3387 bad_id_format guard for nonconforming bracket-token ids.
                tests/features/roadmap_id_format_guard/test_roadmap_id_format_guard.cpp
                # ANTS-3561 roadmap_log flip/annotate locates an ants-v1 emoji
                # bullet in a GFM-majority (mixed-format) roadmap.
                tests/features/roadmap_log_flip_mixed_format/test_roadmap_log_flip_mixed_format.cpp
                # ANTS-3565 roadmap_log amend_body + flip_batch locate ants-v1
                # emoji bullets in a mixed-format roadmap (ANTS-3561 siblings).
                tests/features/roadmap_log_mixed_format_amend_flipbatch/test_roadmap_log_mixed_format_amend_flipbatch.cpp
                # ANTS-3566 roadmap_log flip/annotate id-locator bullet_not_found
                # suggestions rank by sibling-id prefix, not headline overlap.
                tests/features/roadmap_log_flip_id_suggestions/test_roadmap_log_flip_id_suggestions.cpp
                # ANTS-3382 roadmap_log evidence:[paths] append + roadmap_query echo.
                tests/features/roadmap_log_evidence/test_roadmap_log_evidence.cpp
                # ANTS-4955 Layman stored without its closing stop, rendered with one.
                tests/features/roadmap_layman_stop/test_roadmap_layman_stop.cpp
                # ANTS-3417 roadmap_log writers emit no trailing whitespace.
                tests/features/roadmap_log_trailing_whitespace/test_roadmap_log_trailing_whitespace.cpp
                # ANTS-3640 roadmap_log escapes an unclosed code fence in body
                # /note prose; fenced refusal names the fence opener's line.
                tests/features/roadmap_log_fence_guard/test_roadmap_log_fence_guard.cpp
                # ANTS-2058 parseBullets inline `Kind: . Lanes: .` lanes extraction.
                tests/features/roadmap_query_inline_lanes/test_roadmap_query_inline_lanes.cpp
                tests/features/roadmap_trailer_wrapped_value/test_roadmap_trailer_wrapped_value.cpp  # ANTS-4542
                tests/features/roadmap_trailer_layman_internal_period/test_roadmap_trailer_layman_internal_period.cpp  # ANTS-4596
                tests/features/roadmap_trailer_lanes_dotted_token/test_roadmap_trailer_lanes_dotted_token.cpp  # ANTS-4597
                # ANTS-1878 roadmap_log op:create_section.
                tests/features/mcp_roadmap_log_create_section/test_mcp_roadmap_log_create_section.cpp
                # ANTS-1879 roadmap_log op:append_batch.
                tests/features/mcp_roadmap_log_append_batch/test_mcp_roadmap_log_append_batch.cpp
                # ANTS-1691 roadmap_log op:bundle_row (Markdown bundle table).
                tests/features/roadmap_log_bundle_row/test_roadmap_log_bundle_row.cpp
                tests/features/roadmap_log_refusal_candidates/test_roadmap_log_refusal_candidates.cpp
                # ANTS-2097 theme switch defers restyle out of popup event loop.
                tests/features/theme_switch_popup_defer/test_theme_switch_popup_defer.cpp
                # ANTS-6489 an auto-profile theme is shown, not saved.
                tests/features/auto_profile_theme_unsaved/test_auto_profile_theme_unsaved.cpp
                # ANTS-2043 roadmap_log non-blocking near-duplicate advisory.
                tests/features/roadmap_log_possible_duplicates/test_roadmap_log_possible_duplicates.cpp
                tests/features/roadmap_item_removal/test_item_removal.cpp
                # ANTS-2076/2077 roadmap_log counter-prefix fallback + dry_run preview.
                tests/features/roadmap_log_prefix_and_dry_run/test_roadmap_log_prefix_and_dry_run.cpp
                # ANTS-1548 changelog_log token-frugal CHANGELOG writer.
                tests/features/changelog_log_writer/test_changelog_log_writer.cpp
                # ANTS-2044 changelog_log op:add_batch (N entries, 1 commit).
                tests/features/changelog_log_add_batch/test_changelog_log_add_batch.cpp
                # ANTS-3495/3381 changelog_log op:normalize (reorder [Unreleased]
                # categories; fold stray prose into the bullet above it).
                tests/features/changelog_log_normalize/test_changelog_log_normalize.cpp
                # ANTS-5246 changelog_log op:amend (one phrase under [Unreleased]).
                tests/features/changelog_log_amend/test_changelog_log_amend.cpp
                tests/features/changelog_log_nested_path/test_changelog_log_nested_path.cpp
                # ANTS-3584 changelog_log op:add_subsection (dated feature-grouped block).
                tests/features/changelog_log_subsection/test_changelog_log_subsection.cpp
                # ANTS-3533 changelog_query structured CHANGELOG reader (parser + wiring).
                tests/features/changelog_query/test_changelog_query.cpp
                # ANTS-1426 parseBullets blank-line continuation.
                tests/features/roadmap_parser_blank_line_continuation/test_roadmap_parser_blank_line_continuation.cpp
                # ANTS-1427 MCP dispatch debug-log audit trail.
                tests/features/mcp_dispatch_debug_log/test_mcp_dispatch_debug_log.cpp
                # ANTS-1429 roadmap_query/log unrecognised_format gate.
                tests/features/mcp_roadmap_unrecognised_format/test_mcp_roadmap_unrecognised_format.cpp
                # ANTS-1428 GFM-task-list adapter (Tier 1 read-side
                # + Tier 2 write-side op:"flip").
                tests/features/mcp_adapter_github_tasklist/test_adapter_read.cpp
                tests/features/mcp_adapter_github_tasklist/test_adapter_write.cpp
                # ANTS-1356 MCP per-tool rate-limit / quota.
                tests/features/mcp_rate_limit/test_mcp_rate_limit.cpp
                # ANTS-1352 indie_review_dispatch orchestrator.
                tests/features/indie_review_dispatch/test_indie_review_dispatch.cpp
                # ANTS-5101 — review lane deadline and reply cap.
                tests/features/review_dispatch_bounds/test_review_dispatch_bounds.cpp
                # ANTS-1727 review-dialog foundation (Q_OBJECT-bearing —
                # hosted here for the full lib set; see test_core note).
                tests/features/llm_client/test_llm_client.cpp
                tests/features/llm_dispatcher/test_llm_dispatcher.cpp
                # ANTS-5010 — plaintext-prompt warning: AiDialog chat surface
                # (INV-1) + AuditDialog triage call-site source-grep (INV-2).
                tests/features/plaintext_prompt_warning/test_plaintext_prompt_warning.cpp
                # ANTS-7412 — one copy of each audit-dialog shared step.
                tests/features/auditdialog_shared_helpers/test_auditdialog_shared_helpers.cpp
                # ANTS-1679, ANTS-1789 — start-up constants stay inside their file.
                tests/features/static_init_order/test_static_init_order.cpp
                # ANTS-7413 — the audit catalogue's family functions.
                tests/features/audit_catalogue_families/test_audit_catalogue_families.cpp
                # ANTS-7300 — the AI Assistant dialog's setup hint.
                tests/features/ai_setup_hint/test_ai_setup_hint.cpp
                # ANTS-1453 per-tool MCP selection_hint descriptor field.
                tests/features/mcp_selection_hint/test_mcp_selection_hint.cpp
                # ANTS-1512 audit_run scoped-check mode.
                tests/features/audit_run_scoped_check/test_audit_run_scoped_check.cpp
                # ANTS-1446 audit_run compile_commands.json validation.
                tests/features/audit_run_compile_commands_validation/test_audit_run_compile_commands_validation.cpp
                # ANTS-2032 audit_run partial-envelope surface.
                tests/features/audit_run_partial_envelope/test_audit_run_partial_envelope.cpp
                # ANTS-3585 audit_run incompleteness detail + parse-failure surface.
                tests/features/audit_run_incomplete_detail/test_audit_run_incomplete_detail.cpp
                # ANTS-3396 opt-in async audit_run + audit_poll job registry.
                tests/features/mcp_audit_run_async/test_mcp_audit_run_async.cpp
                # ANTS-5219 — get_scrollback line cap and truncation marker.
                tests/features/mcp_get_scrollback_cap/test_mcp_get_scrollback_cap.cpp
                # ANTS-3418 audit_run drops mypy from the auto-detect default.
                tests/features/audit_run_default_tools/test_audit_run_default_tools.cpp
                # ANTS-1561 parseBullets multi-line bold headline span.
                tests/features/roadmap_parser_multiline_bold_headline/test_roadmap_parser_multiline_bold_headline.cpp
                # ANTS-2035 pass-heading sub-pass ID distinctness.
                tests/features/roadmap_parser_subpass_id/test_roadmap_parser_subpass_id.cpp
                # ANTS-2030 pass-heading bullet body = under-heading prose.
                tests/features/roadmap_parser_pass_body/test_roadmap_parser_pass_body.cpp
                # ANTS-2039 pass-heading emoji-prefixed status classification.
                tests/features/roadmap_parser_pass_emoji_status/test_roadmap_parser_pass_emoji_status.cpp
                # ANTS-1987 native-path bold-ID extraction for emoji bullets.
                tests/features/roadmap_query_emoji_bold_id/test_roadmap_query_emoji_bold_id.cpp
                # ANTS-4575 which ids were INFERRED from a bold prose lead-in.
                tests/features/roadmap_query_id_inferred/test_roadmap_query_id_inferred.cpp
                # ANTS-3771 — a project DECLARES its id format in
                # .ants/project.json. Behavioural against real files in
                # QTemporaryDirs across all four halves (parser, loader, write
                # verbs, migration): the feature is that a file on disk changes
                # what the reader does, so a hand-built IdFormat would prove the
                # parser and not the item.
                tests/features/roadmap_id_format_declared/test_roadmap_id_format_declared.cpp
                # ANTS-5094 — the roadmap section cache holds no bodies.
                tests/features/roadmap_section_cache_bodies/test_roadmap_section_cache_bodies.cpp
                # ANTS-1567 MCP tool prefix-tag bucket coverage.
                tests/features/mcp_tool_prefix_tags/test_mcp_tool_prefix_tags.cpp
                # ANTS-1568 etag-tip memo appended to etag-supporting tools.
                tests/features/mcp_etag_tip_memo/test_mcp_etag_tip_memo.cpp
                # ANTS-1578 caller_cwd_info description hint surfacing.
                tests/features/mcp_caller_cwd_info_description_hint/test_mcp_caller_cwd_info_description_hint.cpp
                # ANTS-1565 workspace_search configurable wall-clock budget.
                tests/features/mcp_workspace_search_timeout_sec/test_mcp_workspace_search_timeout_sec.cpp
                # ANTS-1555 audit_run per-project .audit_cache/ infra.
                tests/features/audit_run_cache/test_audit_run_cache.cpp
                # ANTS-1504 audit_run since-last-run scope.
                tests/features/audit_run_since_last_run/test_audit_run_since_last_run.cpp
                tests/features/audit_scope_flat_layout/test_audit_scope_flat_layout.cpp
                # ANTS-1870 audit_run since-last-run findings delta.
                tests/features/audit_run_delta/test_audit_run_delta.cpp
                # ANTS-1706 audit_run pinned baseline.
                tests/features/audit_run_baseline/test_audit_run_baseline.cpp
                # ANTS-3846 a tool that printed its usage banner analysed
                # nothing, and must not read as findings.
                tests/features/audit_usage_not_findings/test_audit_usage_not_findings.cpp
                # ANTS-2045 workspace_search multi-word phrase hint.
                tests/features/workspace_search_phrase_hint/test_workspace_search_phrase_hint.cpp
                # ANTS-2052 session_orient active_bullets legacy fallback.
                tests/features/session_orient_legacy_active/test_session_orient_legacy_active.cpp
                # ANTS-1642 schema-vs-lambda dispatch-forward completeness.
                tests/features/mcp_dispatch_forward_completeness/test_mcp_dispatch_forward_completeness.cpp
                # ANTS-1309 spec_query MCP tool.
                tests/features/mcp_spec_query/test_mcp_spec_query.cpp
                # ANTS-1308 invariant_check MCP tool.
                tests/features/mcp_invariant_check/test_mcp_invariant_check.cpp
                # ANTS-5515 — dependency_inventory: the seam, and its handler.
                tests/features/mcp_dependency_inventory/test_mcp_dependency_inventory.cpp
                # ANTS-6399 — ci_report: the seams, and its handler through RemoteControl.
                tests/features/mcp_ci_report/test_mcp_ci_report.cpp
                # ANTS-5347 — github_file: the seam against a fake gh, and its wiring.
                tests/features/mcp_github_file/test_mcp_github_file.cpp
                tests/features/session_load/test_session_load.cpp
                # ANTS-7426 — the kind and category enums follow the writers' lists.
                tests/features/mcp_schema_canonical_enums/test_mcp_schema_canonical_enums.cpp
                # ANTS-5510 — version_check: the seam, and its handler through RemoteControl.
                tests/features/mcp_version_check/test_mcp_version_check.cpp
                # ANTS-1108 — version_bump, over the same seam.
                tests/features/mcp_version_bump/test_mcp_version_bump.cpp
                # ANTS-1299 build_status MCP tool.
                tests/features/mcp_build_status/test_mcp_build_status.cpp
                # ANTS-1300 test_results MCP tool.
                tests/features/mcp_test_results/test_mcp_test_results.cpp
                tests/features/mcp_test_flaky/test_mcp_test_flaky.cpp
                # ANTS-5064 — TestResCache::parseCtestOutput behavioural
                # coverage against real ctest output (mcp_test_results above
                # is wiring-only source-grep and never calls the parser).
                tests/features/testrescache_parse/test_testrescache_parse.cpp
                # ANTS-5503 — runner detection and parsing for pytest, jest,
                # vitest, cargo and go, against captured real runs.
                tests/features/testrunners_detect/test_testrunners_detect.cpp
                tests/features/testrunners_parse/test_testrunners_parse.cpp
                # ANTS-1303 find_definition + find_caller MCP tools.
                tests/features/mcp_symbol_query/test_mcp_symbol_query.cpp
                # ANTS-1305 similar_code shape matcher.
                tests/features/mcp_similar_code/test_mcp_similar_code.cpp
                # ANTS-1301 recent_errors scrollback error extraction.
                tests/features/mcp_recent_errors/test_mcp_recent_errors.cpp
                # ANTS-3374 likely_fix add_include hint (BuildFixHint + wiring).
                tests/features/mcp_likely_fix/test_mcp_likely_fix.cpp
                # ANTS-5102 — verify log split order.
                tests/features/verify_and_audit_guards/test_verify_and_audit_guards.cpp
                # ANTS-1312 last_selection MCP wiring contract.
                tests/features/mcp_last_selection/test_mcp_last_selection.cpp
                # ANTS-5169 secrets hidden from the terminal-reading verbs.
                tests/features/mcp_secret_redaction/test_mcp_secret_redaction.cpp
                # ANTS-6989 terminal verbs refuse a number that is not whole.
                tests/features/rc_whole_int_args/test_rc_whole_int_args.cpp
                # ANTS-7279 every --remote refusal carries a code.
                tests/features/rc_refusal_codes/test_rc_refusal_codes.cpp
                # ANTS-5184 instruction-like terminal text flagged to Claude.
                tests/features/mcp_prompt_injection_hint/test_mcp_prompt_injection_hint.cpp
                # ANTS-1636 find_sources MCP + pure-function tests.
                tests/features/mcp_find_sources/test_mcp_find_sources.cpp
                # ANTS-3368 co_change_family seam + MCP wiring.
                tests/features/co_change_family/test_co_change_family.cpp
                # ANTS-4391/4717 every carrier that runs the suite declares
                # the tools it shells out to.
                tests/features/ci_workflow_deps/test_ci_workflow_deps.cpp
                # ANTS-4792 — no workflow expands ${{ }} into a shell body;
                # enumerates the directory, so a new workflow is covered.
                tests/features/workflow_no_shell_interpolation/test_workflow_no_shell_interpolation.cpp
                # ANTS-4726 the pre-push docs-only set and ci.yml's
                # paths-ignore are twins; nothing checked they agree.
                tests/features/prepush_docs_only_parity/test_prepush_docs_only_parity.cpp
                # ANTS-4533 ci.yml's build-asan job stays inside its budget
                # and goes red, not `cancelled`, when it does not.
                tests/features/ci_asan_budget/test_ci_asan_budget.cpp
                # ANTS-5532 each CI cache save prunes the job's older
                # entries, and never the only one.
                tests/features/ci_cache_prune/test_ci_cache_prune.cpp
                # ANTS-1306 task_priors MCP context bundler.
                tests/features/mcp_task_priors/test_mcp_task_priors.cpp
                # ANTS-1307 project_conventions MCP convention summary.
                tests/features/mcp_project_conventions/test_mcp_project_conventions.cpp
                # ANTS-1302 focused_test runner (lib + wiring).
                tests/features/mcp_focused_test/test_mcp_focused_test.cpp
                # ANTS-3572 — tokens-saved chip + aggregate wiring source-grep
                # (needs the mainwindow/claudestatuswidgets/claudeintegration/
                # remotecontrol SRC_*_PATH defs this bundle already carries).
                tests/features/tokens_saved_chip/test_tokens_saved_chip.cpp
                # ANTS-3579 — per-project pill wiring scrapes (recordDispatch /
                # widget / mainwindow fold + tab refresh).
                tests/features/tokens_saved_by_project/test_tokens_saved_by_project_wiring.cpp
                # ANTS-5620 — status-bar unread-mail chip: store lookup +
                # count, and the chip's wiring scrape.
                tests/features/status_bar_mail_chip/test_status_bar_mail_chip.cpp
                # ANTS-5124 — qt62-guard.sh compile-interrupt containment
                # (named+init container, INT/TERM/HUP trap around the
                # compile, interrupted marker, --warm-only skip) source
                # scrape lock.
                tests/features/qt62_guard_interrupt/test_qt62_guard_interrupt.cpp
                # ANTS-5753 — fixed status-bar slots: the pin helper on real
                # widgets, and which pills are pinned (source scrape).
                tests/features/status_bar_fixed_slots/test_status_bar_fixed_slots.cpp
                # ANTS-7206 — the cache countdown: request list, chip text, wiring.
                tests/features/cache_countdown/test_cache_countdown.cpp
                tests/features/claude_reply_summary/test_claude_reply_summary.cpp
                tests/features/claude_permission_history/test_claude_permission_history.cpp
                tests/features/claude_panel/test_claude_panel.cpp
                tests/features/claude_notes/test_claude_notes.cpp
                tests/features/claude_drawings/test_claude_drawings.cpp
                tests/features/claude_wait_alerts/test_claude_wait_alerts.cpp
                tests/features/claude_permission_notice/test_claude_permission_notice.cpp
                tests/features/theme_import/test_theme_import.cpp
                tests/features/plan_usage/test_plan_usage.cpp
                tests/features/claude_compact_button/test_claude_compact_button.cpp
                tests/features/claude_keys_chip/test_claude_keys_chip.cpp
                tests/features/claude_mcp_reconnect/test_claude_mcp_reconnect.cpp
                tests/features/claude_model_choice/test_claude_model_choice.cpp
                tests/features/claude_context_report/test_claude_context_report.cpp
                tests/features/claude_repeats/test_claude_repeats.cpp
                tests/features/give_output_to_claude/test_give_output_to_claude.cpp
                tests/features/review_blocks/test_review_blocks.cpp
                tests/features/session_manager/test_session_manager.cpp
                tests/features/command_ledger/test_command_ledger.cpp
                tests/features/review_steps/test_review_steps.cpp
                tests/features/review_comments/test_review_comments.cpp
                tests/features/review_risks/test_review_risks.cpp
                tests/features/program_status/test_program_status_window.cpp
                tests/features/claude_waiting/test_claude_waiting.cpp)
    # claude_status_bar et al. use QSignalSpy (Qt6::Test); also pulls
    # Qt6::Network for ClaudeIntegration's QLocalSocket/QLocalServer
    # MCP-server hooks.
    target_link_libraries(test_claude PRIVATE Qt6::Test Qt6::Network)
    target_compile_definitions(test_claude PRIVATE
        # ANTS-4391 / ANTS-4717 — the dependency guard reads every carrier
        # that runs the suite, not the workflow alone.
        SRC_CI_WORKFLOW_PATH="${CMAKE_SOURCE_DIR}/.github/workflows/ci.yml"
        ANTS_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        "${_ants_mainwindow_sources_def}"
        "${_ants_mcp_registry_def}"
        # ANTS-5734 § 2.8 — the verbs only ants-mcpd registers.
        SRC_TRACE_VERB_CPP_PATH="${CMAKE_SOURCE_DIR}/src/trace/traceverb.cpp"
        SRC_MAINWINDOW_H_PATH="${CMAKE_SOURCE_DIR}/src/mainwindow.h"
        "ANTS_CLAUDESTATUSWIDGETS_SOURCES=\"${_ants_claudestatuswidgets_joined}\""
        SRC_CLAUDESTATUSWIDGETS_H_PATH="${CMAKE_SOURCE_DIR}/src/claudestatuswidgets.h"
        "ANTS_CLAUDEINTEGRATION_SOURCES=\"${_ants_claudeintegration_joined}\""
        SRC_CLAUDE_INTEGRATION_H_PATH="${CMAKE_SOURCE_DIR}/src/claudeintegration.h"
        # ANTS-4932 § 2.3 — the registration types moved out of
        # claudeintegration.h; ClaudeIntegration keeps aliases for them.
        SRC_MCP_TOOL_SINK_H_PATH="${CMAKE_SOURCE_DIR}/src/mcptoolsink.h"
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp"
        # ANTS-5754 — the model-suggestion chip's off switch.
        SRC_CONFIG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/config.cpp"
        SRC_CLAUDESETUP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudesetup.cpp"
        SRC_REMOTECONTROL_H_PATH="${CMAKE_SOURCE_DIR}/src/remotecontrol.h"
        "${_ants_rc_sources_def}"
        ANTS_RC_SRC_DIR="${CMAKE_SOURCE_DIR}/src"
        ANTS_RC_ROOT_DIR="${CMAKE_SOURCE_DIR}"
        # ANTS-3665 — parseSpecBody was hoisted out of remotecontrol.cpp into
        # ants_mcpcore_lib; the spec_query wiring scrape follows it here.
        SRC_SPECPARSE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/specparse.cpp"
        # ANTS-3661 INV-4 — the doc_symbols engine must carry no defect
        # vocabulary; a behavioural test cannot hold that claim.
        SRC_DOCSYMBOLS_CPP_PATH="${CMAKE_SOURCE_DIR}/src/docsymbols.cpp"
        # ANTS-3662 INV-4 — the spec_lint engine must never execute a test
        # clause; "runs no subprocess" is a claim only a source scrape can hold.
        SRC_SPECLINT_CPP_PATH="${CMAKE_SOURCE_DIR}/src/speclint.cpp"
        # ANTS-3660 INV-5 — "the engine writes nothing" is a claim about code
        # that did NOT run, so only a source scrape can hold it.
        SRC_DOCDEDUP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/docdedup.cpp"
        # ANTS-3345 — debt_sweep_scan offload-eligibility source-grep lock.
        SRC_MCPPROJECTION_CPP_PATH="${CMAKE_SOURCE_DIR}/src/mcpprojection.cpp"
        SRC_AUDITENGINE_H_PATH="${CMAKE_SOURCE_DIR}/src/auditengine.h"
        SRC_AUDITENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditengine.cpp"
        # ANTS-1351 — audit_run engine source for source-scrape tests.
        SRC_AUDITRUNNER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditrunner.cpp"
        # ANTS-1512 — audit_run scoped-check mode source-scrape.
        SRC_AUDITRUNNER_H_PATH="${CMAKE_SOURCE_DIR}/src/auditrunner.h"
        # ANTS-1555 — audit_run per-project .audit_cache/ infra source-scrape.
        SRC_AUDITCACHE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditcache.cpp"
        SRC_AUDITCACHE_H_PATH="${CMAKE_SOURCE_DIR}/src/auditcache.h"
        # ANTS-1299 + ANTS-1300 — build/test cache MCP source-scrape.
        SRC_BUILDCACHE_H_PATH="${CMAKE_SOURCE_DIR}/src/buildcache.h"
        SRC_TESTRESCACHE_H_PATH="${CMAKE_SOURCE_DIR}/src/testrescache.h"
        # ANTS-1397 — test_audit engine source for source-scrape tests.
        SRC_TESTAUDITENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/testauditengine.cpp"
        # ANTS-2227 — debt-sweep engine source for dry_run no-write scrape.
        SRC_DEBTSWEEPENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/debtsweepengine.cpp"
        SRC_INDIE_REVIEW_ENGINE_H_PATH="${CMAKE_SOURCE_DIR}/src/indiereviewengine.h"
        SRC_INDIE_REVIEW_ENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/indiereviewengine.cpp"
        # ANTS-1727 — fence kernel relocated to BriefDispatch (G-15 scrape)
        # + review-dialog foundation source-grep paths (INV-16 widget-free
        # guard, INV-8 dispatcher no-retention).
        SRC_BRIEFDISPATCH_CPP_PATH="${CMAKE_SOURCE_DIR}/src/briefdispatch.cpp"
        SRC_LLMDISPATCHER_H_PATH="${CMAKE_SOURCE_DIR}/src/llmdispatcher.h"
        SRC_LLMDISPATCHER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/llmdispatcher.cpp"
        SRC_COLDEYESENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/coldeyesengine.cpp"
        MCP_ERROR_CODES_DOC_PATH="${CMAKE_SOURCE_DIR}/docs/standards/mcp-error-codes.md"
        FIXTURE_PROVENANCE_SARIF="${CMAKE_SOURCE_DIR}/tests/features/mcp_last_audit_summary/fixture_provenance.sarif"
        "ANTS_AUDITDIALOG_SOURCES=\"${_ants_auditdialog_joined}\""
        ANTS_CLAUDE_MD_PATH="${CMAKE_SOURCE_DIR}/CLAUDE.md"
        CMAKELISTS_PATH="${CMAKE_SOURCE_DIR}/CMakeLists.txt"
        SRC_CMAKELISTS_TXT_PATH="${CMAKE_SOURCE_DIR}/CMakeLists.txt")

    # ANTS-4797 — a per-TEST path define belongs on its own source, not on
    # the bundle. Every define in the block above lands on EVERY TU's command
    # line, so adding one for a single test invalidates the whole bundle.
    # Measured on test_audit: adding one define per-source rebuilds 1 TU,
    # adding the same define target-wide rebuilds 54. Adding a feature test
    # that scrapes a source file is this repo's most common build operation,
    # so a NEW define goes here. The block above keeps what is genuinely
    # shared across the bundle.
    #
    # set_property(APPEND) rather than set_source_files_properties(PROPERTIES):
    # that signature takes name/value PAIRS, so a source needing two defines
    # fails to configure outright.
    set_property(SOURCE tests/features/auditdialog_shared_helpers/test_auditdialog_shared_helpers.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_AUDITDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/auditdialog.h")
    set_property(SOURCE tests/features/ci_cache_prune/test_ci_cache_prune.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_CI_PRUNE_SCRIPT_PATH="${CMAKE_SOURCE_DIR}/tools/ci-prune-caches.sh")
    set_property(SOURCE tests/features/ci_workflow_deps/test_ci_workflow_deps.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_ANTS_TERMINAL_SPEC_PATH="${CMAKE_SOURCE_DIR}/packaging/opensuse/ants-terminal.spec"
        SRC_ARCH_PKGBUILD_PATH="${CMAKE_SOURCE_DIR}/packaging/archlinux/PKGBUILD"
        SRC_DEBIAN_CONTROL_PATH="${CMAKE_SOURCE_DIR}/packaging/debian/control")
    # ANTS-4932 — the binaries under test. Every case that starts ants-mcpd
    # needs it built first, and INV-1's positive control reads ants-terminal.
    set_property(SOURCE tests/features/standalone_mcp_server/test_standalone_mcp_server.cpp
                        tests/features/mcp_tabspecific_contract/test_mcp_tabspecific_contract.cpp
                        tests/features/mcpd_about_version/test_mcpd_about_version.cpp
                        tests/features/mcpd_verify_trust_wiring/test_mcpd_verify_trust_wiring.cpp
                        tests/features/mcpd_trust_prompt/test_mcpd_trust_prompt.cpp
                        # ANTS-5506 — ants-mcpd --call.
                        tests/features/mcpd_call/test_mcpd_call.cpp
                        # ANTS-2094, ANTS-6829 — offload and tool_info on the wire.
                        tests/features/mcp_result_offload/test_mcp_result_offload_wire.cpp
                        tests/features/mcp_tool_info_verb/test_mcp_tool_info_wire.cpp
                        # ANTS-6771 — sends an unknown op to each verb.
                        tests/features/mcp_unknown_op_code/test_mcp_unknown_op_code.cpp
                        # ANTS-5506 — doc_facts INV-26/INV-28: cmdDocLint's
                        # two injected inputs (version, live verb schema)
                        # need a real MainWindow-equivalent, so these two
                        # rows drive a real ants-mcpd child.
                        tests/features/doc_lint_verb/test_doc_lint_verb.cpp
                        # ANTS-7912 INV-6 — runs ants-terminal --claude-session.
                        tests/features/claude_session_request/test_claude_session_request.cpp
                        # ANTS-7802 — the snapshot a real ants-mcpd writes.
                        tests/features/mcpd_usage_snapshots/test_mcpd_usage_snapshots.cpp
                        # ANTS-1057 INV-7 — registers a project with the real one.
                        tests/features/new_project/test_new_project.cpp
                        # ANTS-1108 — the window's steps against the real one.
                        tests/features/workflow_window/test_workflow_window.cpp
                        # ANTS-5171 — ants-mcpd --snapshot-turn.
                        tests/features/turn_undo_dialog/test_turn_undo_dialog.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_MCPD_BIN="$<TARGET_FILE:ants-mcpd>"
        ANTS_TERMINAL_BIN="$<TARGET_FILE:ants-terminal>")
    add_dependencies(test_claude ants-mcpd ants-terminal)
    set_property(SOURCE tests/features/prepush_docs_only_parity/test_prepush_docs_only_parity.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-4726 — the hook whose docs-only list must match ci.yml's.
        SRC_PREPUSH_HOOK_PATH="${CMAKE_SOURCE_DIR}/tools/local-ci.sh")
    set_property(SOURCE tests/features/qt62_guard_interrupt/test_qt62_guard_interrupt.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-5124 — the Qt 6.2 floor guard whose interrupted-compile
        # containment this test locks.
        SRC_QT62_GUARD_PATH="${CMAKE_SOURCE_DIR}/tools/qt62-guard.sh")
    set_property(SOURCE tests/features/claude_state_dot_palette/test_claude_state_dot_palette.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        CLAUDETABTRACKER_H="${CMAKE_SOURCE_DIR}/src/claudetabtracker.h"
        COLOREDTABBAR_H="${CMAKE_SOURCE_DIR}/src/coloredtabbar.h"
        COLOREDTABBAR_CPP="${CMAKE_SOURCE_DIR}/src/coloredtabbar.cpp")
    set_property(SOURCE tests/features/allowlist_perms_postcommit/test_allowlist_perms_postcommit.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_CLAUDEALLOWLIST_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudeallowlist.cpp")
    set_property(SOURCE tests/features/command_ledger/test_command_ledger.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_TERMINALWIDGET_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalwidget.cpp")
    set_property(SOURCE tests/features/mcp_tool_detail_field/test_mcp_tool_detail_field.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_MCP_DETAIL_ANCHORS_DIR="${CMAKE_SOURCE_DIR}/tests/features/mcp_tool_detail_field/anchors")
    set_property(SOURCE tests/features/ai_insert_command_sanitize/test_ai_insert_command.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_AIDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/aidialog.cpp")
    set_property(SOURCE tests/features/ai_context_redaction/test_ai_context_redaction.cpp
                        tests/features/ai_chat_history_cap/test_ai_chat_history_cap.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_AIDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/aidialog.cpp")
    set_property(SOURCE tests/features/review_corroboration_single_pass/test_review_corroboration_single_pass.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-5125 INV-2 — the two dialog bodies whose corroboration call
        # count this test scrapes.
        SRC_INDIEREVIEWDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/indiereviewdialog.cpp"
        SRC_COLDEYESDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/coldeyesdialog.cpp")
    set_property(SOURCE tests/features/claude_git_context_hook/test_installer_grep.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_SETTINGSDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.h"
        SRC_CONFIGPATHS_H="${CMAKE_SOURCE_DIR}/src/configpaths.h")
    set_property(SOURCE tests/features/claude_bg_tasks_button/test_claude_bg_tasks_button.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_BGTASKS_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudebgtasks.cpp"
        SRC_BGTASKS_H_PATH="${CMAKE_SOURCE_DIR}/src/claudebgtasks.h"
        SRC_TRANSCRIPT_TRACKER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudetranscripttracker.cpp"
        SRC_TRANSCRIPT_TRACKER_H_PATH="${CMAKE_SOURCE_DIR}/src/claudetranscripttracker.h"
        SRC_BGDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudebgtasksdialog.cpp"
        SRC_BGDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/claudebgtasksdialog.h")
    set_property(SOURCE tests/features/claude_transcript_incremental_parse/test_claude_transcript_incremental_parse.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_TRANSCRIPT_TRACKER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudetranscripttracker.cpp"
        SRC_TRANSCRIPT_TRACKER_H_PATH="${CMAKE_SOURCE_DIR}/src/claudetranscripttracker.h")
    set_property(SOURCE tests/features/spec_field_extent/test_spec_field_extent.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3785 INV-6 — both consumers of the header-field extent rule are
        # scraped, so a build that drops one regex without adopting the shared
        # helper cannot pass.
        SRC_SPECLOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/speclog.cpp")
    set_property(SOURCE tests/features/docsindex_header_field/test_docsindex_header_field.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3786 INV-7 — the third consumer of that rule gets its own scrape,
        # in its own spec's own directory (ANTS-3785's scrape stays pinned to
        # the two files its INV-6 names).
        SRC_DOCSINDEX_CPP_PATH="${CMAKE_SOURCE_DIR}/src/docsindex.cpp")
    set_property(SOURCE tests/features/spec_lint/test_spec_lint.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-4127 INV-8 — and never opens a FILE either: both filesystem sets
        # are injected. The header is scraped beside the .cpp because it is where
        # the no-filesystem contract is stated, so a QFile creeping in there
        # would contradict its own comment and pass a .cpp-only scan.
        SRC_SPECLINT_H_PATH="${CMAKE_SOURCE_DIR}/src/speclint.h"
        # ANTS-3662 INV-1 arm (c) — a LIVE assertion that the project's own
        # standard carries no <!-- required-sections --> block, which is what
        # catches an engine that guesses the list from § 3's prose instead.
        # The calibration harness walks the spec corpus from the same root.
        DOCS_STANDARDS_SPECS_MD_PATH="${CMAKE_SOURCE_DIR}/docs/standards/specs.md"
        DOCS_SPECS_DIR_PATH="${CMAKE_SOURCE_DIR}/docs/specs")
    set_property(SOURCE tests/features/doc_lint_fix/test_doc_lint_fix.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3669 INV-5 — the gate is the autoFixable FLAG, never the kind.
        # While toc_gap is the only fixable kind the two are behaviourally
        # identical, so the source is the only place that can tell them apart.
        ANTS_DOCLINT_CPP_PATH="${CMAKE_SOURCE_DIR}/src/doclint.cpp")
    set_property(SOURCE tests/features/doc_dedup/test_doc_dedup.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3660 § 2.3 — the corpus-calibration harness walks the whole docs
        # tree, not just specs: a duplicated fact is not confined to specs.
        DOCS_DIR_PATH="${CMAKE_SOURCE_DIR}/docs")
    set_property(SOURCE tests/features/mcp_build_identity/test_mcp_build_identity.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3582 — stable extern-decl build-info header (churn regression guard).
        SRC_BUILD_INFO_H_PATH="${CMAKE_SOURCE_DIR}/src/build_info.h")
    set_property(SOURCE tests/features/spec_query_phases_layout/test_spec_query_phases_layout.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1880 — phases-layout source-grep paths.
        SRC_PROJECTLAYOUTENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/projectlayoutengine.cpp"
        SRC_PROJECTLAYOUTENGINE_H_PATH="${CMAKE_SOURCE_DIR}/src/projectlayoutengine.h")
    set_property(SOURCE tests/features/mcp_git_state/test_mcp_git_state.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_GITWRAP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/gitwrap.cpp"
        SRC_GITWRAP_H_PATH="${CMAKE_SOURCE_DIR}/src/gitwrap.h")
    set_property(SOURCE tests/features/git_optional_locks/test_git_optional_locks.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-4999 — every read-only git runner uses readOnlyEnvironment().
        SRC_AUDITSCOPE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditscope.cpp"
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp"
        SRC_CLAUDESETUP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudesetup.cpp"
        "${_ants_rc_sources_def}")
    set_property(SOURCE tests/features/mcp_subsystem/test_mcp_subsystem.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_SUBSYSTEMMAP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/subsystemmap.cpp"
        SRC_SUBSYSTEMMAP_H_PATH="${CMAKE_SOURCE_DIR}/src/subsystemmap.h")
    set_property(SOURCE tests/features/roadmap_query_duplicate_ids/test_roadmap_query_duplicate_ids.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1646 — live ROADMAP.md path for duplicate-id detector test.
        ROADMAP_MD_PATH="${CMAKE_SOURCE_DIR}/ROADMAP.md")
    set_property(SOURCE tests/features/audit_skill_anchors/test_audit_skill_anchors.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1410 — spec-anchor drift test for the /audit skill.
        SPEC_ANTS_1410_PATH="${CMAKE_SOURCE_DIR}/docs/specs/ANTS-1410-audit-skill-enumerates-project-specific.md")
    set_property(SOURCE tests/features/audit_run_since_last_run/test_audit_run_since_last_run.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1504 — audit_run since-last-run scope source-scrape.
        SRC_AUDITSCOPE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditscope.cpp")
    set_property(SOURCE tests/features/audit_run_delta/test_audit_run_delta.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1870 — since-last-run findings delta source-scrape.
        SRC_AUDITDELTA_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditdelta.cpp")
    set_property(SOURCE tests/features/audit_run_baseline/test_audit_run_baseline.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1706 — the audit_run envelope copies the baseline blocks.
        SRC_MCPTOOLREGISTRY_CPP_PATH="${CMAKE_SOURCE_DIR}/src/mcptoolregistry.cpp")
    set_property(SOURCE tests/features/indie_review_dispatch/test_indie_review_dispatch.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1352 — indie_review_dispatch source-scrape paths.
        SRC_INDIE_REVIEW_DISPATCHER_H_PATH="${CMAKE_SOURCE_DIR}/src/indiereviewdispatcher.h"
        SRC_INDIE_REVIEW_DISPATCHER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/indiereviewdispatcher.cpp")
    set_property(SOURCE tests/features/llm_client/test_llm_client.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_BRIEFDISPATCH_H_PATH="${CMAKE_SOURCE_DIR}/src/briefdispatch.h"
        SRC_LLMCLIENT_H_PATH="${CMAKE_SOURCE_DIR}/src/llmclient.h"
        SRC_LLMCLIENT_CPP_PATH="${CMAKE_SOURCE_DIR}/src/llmclient.cpp")
    set_property(SOURCE tests/features/mcp_last_audit_summary/test_mcp_last_audit_summary.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        FIXTURE_MIN_SARIF="${CMAKE_SOURCE_DIR}/tests/features/mcp_last_audit_summary/fixture_min.sarif"
        FIXTURE_EMPTY_SARIF="${CMAKE_SOURCE_DIR}/tests/features/mcp_last_audit_summary/fixture_empty.sarif"
        FIXTURE_CPPCHECK_XML="${CMAKE_SOURCE_DIR}/tests/features/mcp_last_audit_summary/fixture_cppcheck.xml")
    set_property(SOURCE tests/features/mcp_output_sanitisation/test_mcp_output_sanitisation.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_MCP_TOOLS_MD_PATH="${CMAKE_SOURCE_DIR}/docs/standards/mcp-tools.md")
    set_property(SOURCE tests/features/mcp_audit_run/test_mcp_audit_run.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3658 — drift guard: the per-test TIMEOUT override is keyed by
        # ctest test name, which CMake cannot validate (lazy discovery).
        SLOW_TEST_TIMEOUTS_CMAKE="${CMAKE_SOURCE_DIR}/tests/slow_test_timeouts.cmake")
    # ANTS-5683 — the context meter test scrapes pollClaudeProcess, and
    # ANTS-5747 the tracker's detectClaudeChild.
    set_property(SOURCE tests/features/claude_context_meter/test_claude_context_meter.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        "ANTS_CLAUDEINTEGRATION_SOURCES=\"${_ants_claudeintegration_joined}\""
        SRC_CLAUDETABTRACKER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudetabtracker.cpp"
        SRC_OUTLINEDPROGRESSBAR_H_PATH="${CMAKE_SOURCE_DIR}/src/outlinedprogressbar.h")
    set_property(SOURCE tests/features/envelope_close_tag_scrub/test_envelope_close_tag_scrub.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_DOCCITATIONS_CPP_PATH="${CMAKE_SOURCE_DIR}/src/doccitations.cpp")
    set_property(SOURCE tests/features/doc_citations/test_doc_citations.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_DOCCITATIONS_CPP_PATH="${CMAKE_SOURCE_DIR}/src/doccitations.cpp")

    # ANTS-1217 Phase 5 — test_audit bundle. Audit tests consolidated
    # behind one target. Most are pure source-grep (slurp + regex on
    # auditdialog.cpp / auditengine.cpp) and need only Qt6::Core; a few
    # exercise live AuditEngine / AuditHygiene / RuleQualityTracker /
    # FeatureCoverage / Config APIs and pull in those translation units
    # via ants_audit_lib + ants_core_lib. The GUI bundle helper applies
    # because ants_core_lib links Qt6::Widgets PUBLIC (see the split note
    # at ants_audit_lib) — NOT because auditdialog.o is linked here: the
    # AuditDialog TU lives in ants_audit_dialog_lib, which this bundle
    # deliberately does not link (runtime AuditDialog tests go in
    # test_dialogs). Phase 6 added
    # feature_coverage (its impl lives in ants_audit_lib so it belongs here).
    ants_add_gui_bundle(test_audit
        LIBS    ants_audit_lib ants_core_lib
        SOURCES tests/features/audit_command_rule_trust/test_audit_command_rule_trust.cpp
                tests/features/audit_dedup_96bit/test_audit_dedup_96bit.cpp
                tests/features/audit_line_cache/test_audit_line_cache.cpp   # ANTS-6520
                tests/features/audit_engine_extraction/test_audit_engine_extraction.cpp
                # ANTS-4448 — credentials must not reach SARIF or the AI POST.
                tests/features/audit_provenance_redaction/test_audit_provenance_redaction.cpp
                # ANTS-4444 — a learned false positive must actually be hidden.
                tests/features/audit_learned_fp_filtering/test_audit_learned_fp_filtering.cpp
                tests/features/audit_hygiene/test_audit_hygiene.cpp
                # ANTS-2210 — per-language comment/string lexer regression test.
                tests/features/audit_line_lexer/test_audit_line_lexer.cpp
                tests/features/audit_incremental_output_drain/test_audit_incremental_output_drain.cpp
                tests/features/audit_path_traversal/test_audit_path_traversal.cpp
                tests/features/audit_per_tool_timeout/test_audit_per_tool_timeout.cpp
                tests/features/audit_regex_dos_watchdog/test_audit_regex_dos_watchdog.cpp
                tests/features/audit_rule_quality/test_audit_rule_quality.cpp
                tests/features/audit_sarif_suppressions/test_audit_sarif_suppressions.cpp
                # ANTS-5083 — auto-fix uses current suppression state; uncapped lanes stay uncapped.
                tests/features/audit_autofix_guards/test_audit_autofix_guards.cpp
                # ANTS-5084 — detection walk, banner, HTML escape, warning label, export errors.
                tests/features/audit_dialog_lows/test_audit_dialog_lows.cpp
                # ANTS-5084 — SARIF export writes valid artifact URIs.
                tests/features/audit_sarif_uris/test_audit_sarif_uris.cpp
                # ANTS-5085 — the headless runner bounds tool output.
                tests/features/audit_run_output_cap/test_audit_run_output_cap.cpp
                # ANTS-5084 — changed-lines scope failures and bounded batch triage.
                tests/features/audit_scope_and_triage/test_audit_scope_and_triage.cpp
                # ANTS-5085 — .audit_cache is created 0700 by every writer.
                tests/features/audit_cache_dir_private/test_audit_cache_dir_private.cpp
                # ANTS-5085 — context-read cap and locked ledger cache.
                tests/features/audit_engine_lows/test_audit_engine_lows.cpp
                # ANTS-5083 — suppressions count only once saved; runs read fresh lines.
                tests/features/audit_suppression_save/test_audit_suppression_save.cpp
                tests/features/audit_tool_crash_distinct/test_audit_tool_crash_distinct.cpp
                tests/features/feature_coverage/test_feature_coverage.cpp
                # ANTS-3600 — contract-doc ↔ code literal-drift lane.
                tests/features/contract_doc_drift/test_contract_doc_drift.cpp
                tests/features/roadmap_fold_in/test_roadmap_fold_in.cpp
                tests/features/audit_corroboration_shift/test_audit_corroboration_shift.cpp
                # ANTS-5067 — in-process drift lanes off the calling thread, under a deadline.
                tests/features/audit_inprocess_lanes_async/test_audit_inprocess_lanes_async.cpp
                # ANTS-3506 — audit_drop_alias returns HOME to test_audit. Its
                # runtime target, commentSuppresses, was extracted from the GUI
                # AuditDialog TU to the AuditEngine namespace in ants_audit_lib,
                # so this engine-only bundle now links it directly (it briefly
                # lived in test_dialogs under ANTS-3355 for the GUI-lib symbol).
                tests/features/audit_drop_alias/test_audit_drop_alias.cpp
                tests/features/audit_framework_detect/test_audit_framework_detect.cpp
                tests/features/indie_review_engine/test_indie_review_engine.cpp
                # ANTS-3507 — file-list module-map fallback partitioner.
                tests/features/indie_review_filelist_partition/test_indie_review_filelist_partition.cpp
                # ANTS-4794 — the committed .indie-review/partition.json keeps
                # covering every src file; a new file in no lane is silent.
                tests/features/indie_review_partition_coverage/test_partition_coverage.cpp
                tests/features/debt_sweep_engine/test_debt_sweep_engine.cpp
                tests/features/verify_changes_engine/test_verify_changes_engine.cpp
                # ANTS-3473 — fold-in ID prefix sniffing.
                tests/features/foldin_id_prefix/test_foldin_id_prefix.cpp
                # ANTS-3492 — digit-led (letter-containing) ID prefixes.
                tests/features/roadmap_id_digit_led_prefix/test_roadmap_id_digit_led_prefix.cpp
                tests/features/token_usage_engine/test_token_usage_engine.cpp
                # ANTS-1432 — failed-call accumulator on TokenUsageEngine.
                tests/features/token_usage_failed_metric/test_token_usage_failed_metric.cpp
                # ANTS-3579 — per-project fold/prune helpers + public kCharsPerToken.
                tests/features/tokens_saved_by_project/test_tokens_saved_by_project.cpp
                tests/features/roadmap_index_engine/test_roadmap_index_engine.cpp
                tests/features/cold_eyes_engine/test_cold_eyes_engine.cpp
                # ANTS-7401 — cold-eyes and indie-review share each partition rule.
                tests/features/review_override_shared_rules/test_review_override_shared_rules.cpp
                tests/features/session_memory_engine/test_session_memory_engine.cpp
                tests/features/tool_detection_engine/test_tool_detection_engine.cpp
                # ANTS-1364 — Set/Delete serialize-once refactor.
                tests/features/session_memory_serialize_once/test_session_memory_serialize_once.cpp
                # ANTS-1430 — project_layout scan helper.
                tests/features/mcp_project_layout_scan/test_project_layout_scan.cpp
                # ANTS-1457 — false-positive ledger helper.
                tests/features/audit_falsepos_ledger/test_audit_falsepos_ledger.cpp
                # ANTS-1455 — glob walk + reports_dir opt-in + synth mode/pagination.
                tests/features/test_audit_glob_walk_synth_mode/test_audit_glob_walk_synth_mode.cpp
                # ANTS-3708 — declared test_roots / files: scope outrank a failed sniff.
                tests/features/test_audit_declared_test_roots/test_declared_test_roots.cpp
                # ANTS-3709 — computed partition fallback when no module map parses.
                tests/features/indie_review_computed_partition/test_indie_review_computed_partition.cpp
                # ANTS-4095/4096/4100 — citation resolution, generated-file
                # exclusion + shader admission, and the too-coarse lane signal.
                tests/features/indie_review_resolution_and_coarseness/test_indie_review_resolution_and_coarseness.cpp
                # ANTS-1579 — verify_changes timeout_sec end-to-end plumb.
                tests/features/mcp_verify_changes_timeout_headroom/test_mcp_verify_changes_timeout_headroom.cpp
                # ANTS-1339 — applyFilter streaming line-split.
                tests/features/audit_engine_stream_line_split/test_audit_engine_stream_line_split.cpp
                # ANTS-1343 — mypy stub-hint pre-collapse count preserved.
                tests/features/audit_mypy_stub_count_preserved/test_audit_mypy_stub_count_preserved.cpp
                # ANTS-1344 — indie_review_corroborate truncation flag.
                tests/features/indie_review_truncation_flag/test_indie_review_truncation_flag.cpp
                # ANTS-1345 — cold-eyes derivePartition deterministic tiebreak.
                tests/features/cold_eyes_partition_deterministic/test_cold_eyes_partition_deterministic.cpp
                # ANTS-1615/1616/1617 — 2026-05-19 test_audit bundle fold-in.
                tests/features/test_audit_bundle_2026_05_19/test_test_audit_bundle.cpp
                # ANTS-1709 — centralised dir-exclusion set + openUrl idiom.
                tests/features/audit_exclusion_set/test_audit_exclusion_set.cpp
                # ANTS-1708 — fingerprint-keyed learned-FP ledger.
                tests/features/audit_fp_ledger/test_audit_fp_ledger.cpp
                # ANTS-3615 — headless .audit_allowlist.json + suppressions.
                tests/features/audit_run_allowlist/test_audit_run_allowlist.cpp
                # ANTS-7414 — each JSON tool's own field names.
                tests/features/audit_run_json_fields/test_audit_run_json_fields.cpp
                # ANTS-1719 — native safe-list auto-fix engine.
                tests/features/audit_low_confidence_autofix/test_audit_low_confidence_autofix.cpp
                # ANTS-1826/1830 — AI-triage cleartext-key refusal + verdict-badge
                # title double-quote escaping.
                tests/features/audit_dialog_render_hardening/test_audit_dialog_render_hardening.cpp
                # ANTS-5038 — AuditRunner's per-tool cap must stop a tool's
                # whole process tree, not just its direct QProcess child.
                tests/features/audit_tool_process_group_kill/test_auditrunner_group_kill.cpp
                # ANTS-5038 — AuditDialog starts each check's process in its
                # own group and signals the group before every kill site
                # (source-scrape: AuditDialog is a QDialog, not constructed
                # here).
                tests/features/audit_tool_process_group_kill/test_auditdialog_group_kill_scrape.cpp
                # ANTS-5039 — compiler_warnings check must carry an explicit
                # minutes-scale timeout, clean up its scratch dir via a trap
                # on EXIT, and never use mktemp -d for the build dir
                # (source-scrape, same reasoning as ANTS-5038 above).
                tests/features/audit_compiler_warnings_check/test_audit_compiler_warnings_check.cpp
                # ANTS-5040 — renderResults()'s blame enrichment must be
                # batched (one --line-porcelain call per file, several -L
                # ranges) and off the GUI thread, not one waitForFinished
                # QProcess per finding.
                tests/features/audit_blame_bulk_async/test_audit_blame_bulk_async.cpp
                # ANTS-5057 — the Debt Sweep scan must run on a QThread::create
                # worker, not synchronously on the GUI thread on every click,
                # fix and allow.
                tests/features/audit_debt_scan_async/test_audit_debt_scan_async.cpp)
    target_compile_definitions(test_audit PRIVATE
        "ANTS_AUDITDIALOG_SOURCES=\"${_ants_auditdialog_joined}\""
        SRC_AUDITDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/auditdialog.h"
        SRC_AUDITENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditengine.cpp"
        SRC_AUDITENGINE_H_PATH="${CMAKE_SOURCE_DIR}/src/auditengine.h"
        # ANTS-1372 source-grep tests: roadmap_fold_in needs visibility
        # into remotecontrol.cpp + roadmapfoldin.cpp for S1-S5.
        "${_ants_rc_sources_def}"
        ANTS_RC_SRC_DIR="${CMAKE_SOURCE_DIR}/src"
        ANTS_RC_ROOT_DIR="${CMAKE_SOURCE_DIR}"
        SRC_COLDEYESENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/coldeyesengine.cpp"
        SRC_TESTAUDITENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/testauditengine.cpp"
        SRC_INDIE_REVIEW_ENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/indiereviewengine.cpp"
        # ANTS-1344 — truncation-flag source-grep needs the engine header.
        SRC_INDIE_REVIEW_ENGINE_H_PATH="${CMAKE_SOURCE_DIR}/src/indiereviewengine.h"
        # ANTS-1455 — taxonomy doc for new error-code rows.
        MCP_ERROR_CODES_DOC_PATH="${CMAKE_SOURCE_DIR}/docs/standards/mcp-error-codes.md"
        # ANTS-1579 — verify_changes description source-scrape (INV-4).
        "ANTS_CLAUDEINTEGRATION_SOURCES=\"${_ants_claudeintegration_joined}\"")

    # ANTS-4797 — a per-TEST path define belongs on its own source, not on
    # the bundle. Every define in the block above lands on EVERY TU's command
    # line, so adding one for a single test invalidates the whole bundle.
    # Measured on test_audit: adding one define per-source rebuilds 1 TU,
    # adding the same define target-wide rebuilds 54. Adding a feature test
    # that scrapes a source file is this repo's most common build operation,
    # so a NEW define goes here. The block above keeps what is genuinely
    # shared across the bundle.
    #
    # set_property(APPEND) rather than set_source_files_properties(PROPERTIES):
    # that signature takes name/value PAIRS, so a source needing two defines
    # fails to configure outright.
    set_property(SOURCE tests/features/audit_regex_dos_watchdog/test_audit_regex_dos_watchdog.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1665 — regex-DoS watchdog now also scans regexharden.cpp, the
        # extracted home of isCatastrophicRegex / hardenUserRegex.
        SRC_REGEXHARDEN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/regexharden.cpp")
    set_property(SOURCE tests/features/audit_engine_extraction/test_audit_engine_extraction.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_AUDITDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/auditdialog.h"
        SRC_AUDITENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditengine.cpp")
    set_property(SOURCE tests/features/roadmap_fold_in/test_roadmap_fold_in.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_ROADMAPFOLDIN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/roadmapfoldin.cpp")
    set_property(SOURCE tests/features/audit_falsepos_ledger/test_audit_falsepos_ledger.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1457 — false-positive ledger source-scrape paths.
        SRC_FALSEPOS_H_PATH="${CMAKE_SOURCE_DIR}/src/falseposledger.h"
        SRC_FALSEPOS_CPP_PATH="${CMAKE_SOURCE_DIR}/src/falseposledger.cpp")
    set_property(SOURCE tests/features/indie_review_partition_coverage/test_partition_coverage.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-4794 — the coverage guard reads the committed partition and
        # walks the real tree, so it needs both the file and the root.
        ANTS_PARTITION_JSON_PATH="${CMAKE_SOURCE_DIR}/.indie-review/partition.json"
        ANTS_PROJECT_ROOT_DIR="${CMAKE_SOURCE_DIR}")
    set_property(SOURCE tests/features/audit_exclusion_set/test_audit_exclusion_set.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1709 — centralised exclusion-set drift guard (INV-7).
        SRC_FEATURECOVERAGE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/featurecoverage.cpp"
        # ANTS-7200 — audit_run's formatter calls are read as source.
        SRC_AUDITRUNNER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditrunner.cpp")
    set_property(SOURCE tests/features/audit_inprocess_lanes_async/test_audit_inprocess_lanes_async.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-5067 INV-8 — runAudit's lane block is read as source.
        SRC_AUDITRUNNER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditrunner.cpp")
    set_property(SOURCE tests/features/roadmap_index_engine/test_roadmap_index_engine.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1844 — sliceSection perf-shape lock (roadmap_index_engine ENG-7).
        SRC_ROADMAPINDEX_CPP_PATH="${CMAKE_SOURCE_DIR}/src/roadmapindex.cpp")
    set_property(SOURCE tests/features/audit_provenance_redaction/test_audit_provenance_redaction.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_AUDITENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditengine.cpp"
        # RcTuSplit INV-11 — a remotecontrol TU is never named outside the
        # ANTS_RC_SOURCES_REL block, so this scrapes the whole set instead.
        "${_ants_rc_sources_def}")

    # ANTS-1217 Phase 6 — test_dialogs bundle. Subject: settingsdialog +
    # roadmapdialog + diffviewer (the dialogs hosted by chrome): tests
    # spanning settings_*, roadmap_*, diffviewer_extraction, and
    # remote_control_roadmap_query (which drives RoadmapDialog::parseBullets).
    # Lib set mirrors test_chrome / test_claude (mainwindow.cpp cross-refs
    # require the full chrome+claude+dialogs+audit set, --start-group
    # resolves the cycle via the existing helper).
    ants_add_gui_bundle(test_dialogs
        LIBS    ${ANTS_FULL_STACK_LIBS}
        SOURCES tests/features/settings_dependency_gating/test_settings_dependency_gating.cpp
                # ANTS-7900 — the project file map.
                tests/features/project_file_map/test_project_file_map.cpp
                # ANTS-7882 — a commit hash or roadmap id opened by Ctrl+click.
                tests/features/terminal_references/test_terminal_references.cpp
                # ANTS-5390 — the About dialog never clips its body.
                tests/features/about_dialog_fits/test_about_dialog_fits.cpp
                # ANTS-6911 — Help → Report an Issue's link and log warning.
                tests/features/report_issue/test_report_issue.cpp
                # ANTS-5391 — the themed title bar follows a retitle.
                tests/features/dialog_chrome_title_follows/test_dialog_chrome_title_follows.cpp
                # ANTS-5368 — the roadmap dialog's title names its source.
                tests/features/roadmap_dialog_source_title/test_roadmap_dialog_source_title.cpp
                # ANTS-1727 — review-dialog foundation scaffold.
                tests/features/review_dialog_base/test_review_dialog_base.cpp
                # ANTS-1721 — ColdEyesDialog (native cold-eyes review).
                tests/features/cold_eyes_dialog/test_cold_eyes_dialog.cpp
                # ANTS-1722 — TestAuditDialog (native test-suite review).
                tests/features/test_audit_dialog/test_test_audit_dialog.cpp
                # ANTS-1258 — IndieReviewDialog (native independent code review).
                tests/features/indie_review_dialog/test_indie_review_dialog.cpp
                # ANTS-1257 — AuditDialog v2 affordances (allow / fold / since-baseline).
                tests/features/audit_dialog_v2/test_audit_dialog_v2.cpp
                # ANTS-7312 — the audit results render does each piece of work once.
                tests/features/audit_render_once/test_audit_render_once.cpp
                # ANTS-7313 — audit checks run side by side; stopping one never waits.
                tests/features/audit_checks_concurrent/test_audit_checks_concurrent.cpp
                # ANTS-8019 — the audit window shows whole, readable text.
                tests/features/audit_window_readable/test_audit_window_readable.cpp
                # ANTS-8020 — which languages the audit window detects.
                tests/features/audit_project_detection/test_audit_project_detection.cpp
                # ANTS-1677 INV-5 — audit_self_test.sh and the
                # audit_fixture_coverage check extract one non-empty id set.
                tests/features/audit_fixture_readers/test_audit_fixture_readers.cpp
                # ANTS-5083 — oversized audit project files are skipped.
                tests/features/audit_state_file_caps/test_audit_state_file_caps.cpp
                # ANTS-6446 — audit lanes that run project code start off.
                tests/features/audit_project_code_lanes_off/test_audit_project_code_lanes_off.cpp
                # ANTS-6855..6859 — the audit's Claude hand-off starts on real findings.
                tests/features/audit_claude_handoff/test_audit_claude_handoff.cpp
                # ANTS-1710 — the catalogue's own filters drop the safe idioms.
                tests/features/audit_exclusion_set/test_audit_exclusion_filters.cpp
                # ANTS-6621 — the smaller audit-dialog bugs from the 2026-11-06 reviews.
                tests/features/audit_dialog_review_fixes/test_audit_dialog_review_fixes.cpp
                # ANTS-6539 — closing the audit dialog mid-check.
                tests/features/audit_dialog_close_mid_check/test_audit_dialog_close_mid_check.cpp
                # ANTS-5084 — git history is read off the GUI thread.
                tests/features/audit_recent_scope_async/test_audit_recent_scope_async.cpp
                # ANTS-1259 — AuditDialog Debt Sweep tab (fix / defer / allow).
                tests/features/debt_sweep_dialog/test_debt_sweep_dialog.cpp
                tests/features/settings_profile_cancel_rollback/test_settings_profile_cancel_rollback.cpp
                tests/features/settings_restore_defaults/test_settings_restore_defaults.cpp
                # ANTS-6979 — Settings warns about a pattern it would not save.
                tests/features/settings_bad_pattern_warning/test_settings_bad_pattern_warning.cpp
                tests/features/settings_parse_failure_mirror/test_settings_parse_failure_mirror.cpp
                tests/features/settings_dialog_config_reload/test_settings_dialog_config_reload.cpp
                tests/features/roadmap_viewer/test_roadmap_viewer.cpp
                tests/features/roadmap_viewer_tabs/test_roadmap_viewer_tabs.cpp
                tests/features/roadmap_viewer_archive/test_roadmap_viewer_archive.cpp
                tests/features/roadmap_kind_facets/test_roadmap_kind_facets.cpp
                # ANTS-5088 — every kind filterable; live roadmap past 8 MiB read.
                tests/features/roadmap_dialog_kinds_cap/test_roadmap_dialog_kinds_cap.cpp
                tests/features/roadmap_dialog_rebuild_cost/test_roadmap_dialog_rebuild_cost.cpp
                tests/features/roadmap_dialog_cards/test_roadmap_dialog_cards.cpp
                tests/features/roadmap_filter_bar/test_roadmap_filter_bar.cpp
                tests/features/roadmap_toc_toggle/test_roadmap_toc_toggle.cpp
                tests/features/roadmap_last_touch_async/test_roadmap_last_touch_async.cpp
                # ANTS-5047 — lastTouchFromBlame() must take its bullet text
                # from blame's own content lines (never a re-read of
                # ROADMAP.md, which races a concurrent write), must key a
                # --porcelain group's author-time by commit sha rather than
                # a running variable, must pass --porcelain not
                # --line-porcelain, and the finished handler's parse must
                # run on a QThread::create() worker, not the GUI thread.
                tests/features/roadmap_last_touch_blame_worker/test_roadmap_last_touch_blame_worker.cpp
                # ANTS-3793 § 2.3 — the per-project stored legend. HERE and not
                # in roadmap_read_seam/ beside its five siblings: that directory
                # compiles into test_core, which does not link ants_dialogs_lib
                # and so cannot reach renderCardsHtml at all.
                tests/features/roadmap_dialog_legend/test_roadmap_dialog_legend.cpp
                # ANTS-4977 INV-9 — the dialog filters 🚫.
                tests/features/roadmap_dropped_status/test_roadmap_dropped_status_dialog.cpp
                # ANTS-1264 — scroll-position persistence resolver + wiring.
                tests/features/roadmap_scroll_persistence/test_roadmap_scroll_persistence.cpp
                tests/features/roadmap_shortcuts_cheatsheet/test_roadmap_shortcuts_cheatsheet.cpp
                tests/features/roadmap_search_keybinds/test_roadmap_search_keybinds.cpp
                tests/features/roadmap_inprogress_age/test_roadmap_inprogress_age.cpp
                tests/features/roadmap_density/test_roadmap_density.cpp
                # ANTS-1428 GFM-task-list adapter Tier 3 — renderer fork.
                tests/features/mcp_adapter_github_tasklist/test_adapter_render.cpp
                # ANTS-1438 GFM-adapter bold-ID multi-token widening.
                tests/features/gfm_adapter_bold_id_multitoken/test_gfm_adapter_bold_id_multitoken.cpp
                # ANTS-1405 stable-ID regex widened to [PROJ-NNNN] shape.
                tests/features/roadmap_query_external_project_ids/test_roadmap_query_external_project_ids.cpp
                tests/features/diffviewer_extraction/test_diffviewer_extraction.cpp
                # ANTS-5109 — dialogs.md D1/D2 and a parented colour picker.
                tests/features/dialog_standard_conformance/test_dialog_standard_conformance.cpp
                # ANTS-5109 — bounded unpushed log; single finalize per probe.
                tests/features/review_changes_probe_guards/test_review_changes_probe_guards.cpp
                tests/features/remote_control_roadmap_query/test_remote_control_roadmap_query.cpp
                # ANTS-2225 — section= surfaces nested #### Pass N.M bullets.
                tests/features/roadmap_query_section_pass_heading/test_roadmap_query_section_pass_heading.cpp
                # ANTS-4819 — section= covers a heading's descendants on
                # both backends, matching section_index's rollup.
                tests/features/roadmap_query_section_descendants/test_roadmap_query_section_descendants.cpp
                # ANTS-1638 + ANTS-1639 — Task List dialog right-click copy
                # + malformed-markup flagging.
                tests/features/task_list_dialog_context_menu/test_task_list_dialog_context_menu.cpp
                # ANTS-1842 — DialogChrome D2–D4 affordances.
                tests/features/dialog_chrome_affordances/test_dialog_chrome_affordances.cpp
                # ANTS-3509 — DirTreeWatcher (raw-inotify live-refresh engine).
                # Q_OBJECT, so it must link the full set (its aggregated core
                # moc co-references RemoteControl/VtStream — same reason
                # LlmClient/LlmDispatcher live off test_core). GUI bundle ⇒
                # QApplication event loop drives inotify + debounce delivery.
                tests/features/tree_watcher/test_tree_watcher.cpp
                # ANTS-5059 — Review Changes diff has no size cap and is
                # rebuilt/rendered as HTML on the GUI thread on every change
                # burst. Behavioural (real git repo + real diffviewer::show())
                # plus one source-scrape for the generation guard. Same
                # bundle as diffviewer_extraction: diffviewer.cpp is
                # ants_dialogs_lib, and SRC_DIFFVIEWER_CPP_PATH is already
                # defined target-wide below.
                tests/features/review_changes_diff_cap/test_review_changes_diff_cap.cpp
                # ANTS-6620 — quoted status paths; Refresh cancels the round
                # in flight. Behavioural, real diffviewer::show().
                tests/features/review_changes_probe_rounds/test_review_changes_probe_rounds.cpp
                # ANTS-5774 — rendering the diff must not sever others'
                # links to the Copy Diff button (Qt's style-cache cleanup).
                # Behavioural, real diffviewer::show().
                tests/features/review_changes_style_cache/test_review_changes_style_cache.cpp
                # ANTS-6806 — the "Work in progress" section above Status.
                tests/features/review_changes_wip/test_review_changes_wip.cpp)
    target_compile_definitions(test_dialogs PRIVATE
        # ANTS-3346 — debt-sweep bulk-defer gate source-grep lock.
        "ANTS_AUDITDIALOG_SOURCES=\"${_ants_auditdialog_joined}\""
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp"
        SRC_CLAUDESETUP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudesetup.cpp"
        SRC_SETTINGSDIALOG_H_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.h"
        SRC_CLAUDEALLOWLIST_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudeallowlist.cpp"
        "${_ants_mainwindow_sources_def}"
        "${_ants_mcp_registry_def}"
        SRC_DIFFVIEWER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/diffviewer.cpp"
        ROADMAPDIALOG_H="${CMAKE_SOURCE_DIR}/src/roadmapdialog.h"
        ROADMAPDIALOG_CPP="${CMAKE_SOURCE_DIR}/src/roadmapdialog.cpp"
        SRC_DIALOGCHROME_CPP="${CMAKE_SOURCE_DIR}/src/dialogchrome.cpp"
        # ANTS-1405 — source-scrape against claudeintegration.cpp for the
        # roadmap_query descriptor sentence (INV-9).
        "ANTS_CLAUDEINTEGRATION_SOURCES=\"${_ants_claudeintegration_joined}\""
        SRC_DIR="${CMAKE_SOURCE_DIR}/src"
        MAINWINDOW_H="${CMAKE_SOURCE_DIR}/src/mainwindow.h"
        SRC_REMOTECONTROL_H_PATH="${CMAKE_SOURCE_DIR}/src/remotecontrol.h"
        "${_ants_rc_sources_def}"
        ANTS_RC_SRC_DIR="${CMAKE_SOURCE_DIR}/src"
        ANTS_RC_ROOT_DIR="${CMAKE_SOURCE_DIR}")

    # ANTS-4797 — a per-TEST path define belongs on its own source, not on
    # the bundle. Every define in the block above lands on EVERY TU's command
    # line, so adding one for a single test invalidates the whole bundle.
    # Measured on test_audit: adding one define per-source rebuilds 1 TU,
    # adding the same define target-wide rebuilds 54. Adding a feature test
    # that scrapes a source file is this repo's most common build operation,
    # so a NEW define goes here. The block above keeps what is genuinely
    # shared across the bundle.
    #
    # set_property(APPEND) rather than set_source_files_properties(PROPERTIES):
    # that signature takes name/value PAIRS, so a source needing two defines
    # fails to configure outright.
    set_property(SOURCE tests/features/review_dialog_base/test_review_dialog_base.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1843 — review-dialog interaction source-scrape (INV-17/18).
        SRC_REVIEWDIALOGBASE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/reviewdialogbase.cpp")
    set_property(SOURCE tests/features/diffviewer_extraction/test_diffviewer_extraction.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_DIFFVIEWER_H_PATH="${CMAKE_SOURCE_DIR}/src/diffviewer.h")
    set_property(SOURCE tests/features/roadmap_dialog_cards/test_roadmap_dialog_cards.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3764 — the parser moved to roadmapparse.cpp, and the INV
        # anchors annotating it moved with it. Scrape tests that assert on
        # parser-side anchors read this path; renderer-side anchors stay in
        # ROADMAPDIALOG_CPP.
        ROADMAPPARSE_CPP="${CMAKE_SOURCE_DIR}/src/roadmapparse.cpp")
    set_property(SOURCE tests/features/roadmap_viewer_archive/test_roadmap_viewer_archive.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ROADMAP_FORMAT_MD="${CMAKE_SOURCE_DIR}/docs/standards/roadmap-format.md")
    set_property(SOURCE tests/features/roadmap_shortcuts_cheatsheet/test_roadmap_shortcuts_cheatsheet.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ROADMAPSHORTCUTSDIALOG_CPP="${CMAKE_SOURCE_DIR}/src/roadmapshortcutsdialog.cpp"
        ROADMAPSHORTCUTSDIALOG_H="${CMAKE_SOURCE_DIR}/src/roadmapshortcutsdialog.h")
    set_property(SOURCE tests/features/report_issue/test_report_issue.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_ISSUE_TEMPLATE_DIR="${CMAKE_SOURCE_DIR}/.github/ISSUE_TEMPLATE"
        SRC_MAINWINDOW_MENUS_PATH="${CMAKE_SOURCE_DIR}/src/mainwindow_menus.cpp")
    # ANTS-1236 — Qt6::Test for QTest::keyClick used by
    # roadmap_shortcuts_cheatsheet. Mirrors the test_chrome / test_claude
    # bundles that also pull Qt6::Test in.
    target_link_libraries(test_dialogs PRIVATE Qt6::Test)

    # ANTS-1217 Phase 6 — test_lua bundle (gated on LUA_FOUND). Subject:
    # luaengine + pluginmanager. lua_sandbox_hardening drives the live
    # LuaEngine API; plugin_manifest_safety greps pluginmanager.cpp and
    # drives a real PluginManager. Bundle links ants_lua_lib + ants_core_lib per
    # the Phase 7 architecture.
    if(LUA_FOUND)
        ants_add_gui_bundle(test_lua
            LIBS    ants_lua_lib ants_core_lib
            SOURCES tests/features/lua_sandbox_hardening/test_lua_sandbox_hardening.cpp
                    tests/features/lua_handler_reentrancy/test_lua_handler_reentrancy.cpp
                    # ANTS-4442 — a plugin at its heap budget must not abort us.
                    tests/features/lua_oom_event_dispatch/test_lua_oom_event_dispatch.cpp
                    tests/features/lua_pcall_nesting_timeout/test_lua_pcall_nesting_timeout.cpp
                    tests/features/lua_threading/test_lua_threading.cpp
                    tests/features/plugin_manifest_safety/test_plugin_manifest_safety.cpp
                    # ANTS-5419 — plugin settings size limits.
                    tests/features/plugin_settings_limits/test_plugin_settings_limits.cpp)
        target_compile_definitions(test_lua PRIVATE
            ANTS_LUA_PLUGINS=1
            SRC_LUAENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/luaengine.cpp"
            SRC_LUAENGINE_H_PATH="${CMAKE_SOURCE_DIR}/src/luaengine.h"
            SRC_PLUGINMANAGER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/pluginmanager.cpp"
            "${_ants_mainwindow_sources_def}"
            "ANTS_CLAUDEINTEGRATION_SOURCES=\"${_ants_claudeintegration_joined}\""
            "${_ants_mcp_registry_def}")

    # ANTS-4797 — a per-TEST path define belongs on its own source, not on
    # the bundle. Every define in the block above lands on EVERY TU's command
    # line, so adding one for a single test invalidates the whole bundle.
    # Measured on test_audit: adding one define per-source rebuilds 1 TU,
    # adding the same define target-wide rebuilds 54. Adding a feature test
    # that scrapes a source file is this repo's most common build operation,
    # so a NEW define goes here. The block above keeps what is genuinely
    # shared across the bundle.
    #
    # set_property(APPEND) rather than set_source_files_properties(PROPERTIES):
    # that signature takes name/value PAIRS, so a source needing two defines
    # fails to configure outright.
    set_property(SOURCE tests/features/lua_threading/test_lua_threading.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_PLUGINMANAGER_H_PATH="${CMAKE_SOURCE_DIR}/src/pluginmanager.h")
    set_property(SOURCE tests/features/lua_oom_event_dispatch/test_lua_oom_event_dispatch.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_LUAENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/luaengine.cpp")
    endif()

    # ANTS-1217 Phase 6 — test_core bundle. Subject: core infrastructure —
    # PTY, sessionmanager, config, debuglog, remote-control IPC verbs,
    # threading invariants, packaging manifests, helper-CLI. All are
    # Qt::Core-only at runtime (the lib's transitive Widgets dep is unused).
    # ants_core_lib, with the ants_mcpcore_lib it links, supplies Config /
    # DebugLog / SessionManager / RemoteControl symbols for behavioural tests; source-grep tests get their paths via
    # the target_compile_definitions block below. local_subagent_framework
    # links antshelper.cpp directly (gated source) when the helper-CLI is
    # disabled, otherwise via ants_helper_lib so the .cpp compiles once.
    ants_add_core_bundle(test_core
        LIBS    ants_core_lib
                ants_roadmapstore_lib   # ANTS-3756
                $<$<BOOL:${ANTS_ENABLE_HELPER_CLI}>:ants_helper_lib>
        SOURCES tests/features/session_persistence_default/test_session_persistence_default.cpp
                tests/features/session_sha256_checksum/test_session_sha256_checksum.cpp
                tests/features/session_qcompress_length_guard/test_session_qcompress_length_guard.cpp
                tests/features/session_cell_loop_stream_status/test_session_cell_loop_stream_status.cpp
                tests/features/pty_closefrom/test_pty_closefrom.cpp
                tests/features/pty_write_eagain_queue/test_pty_write_eagain_queue.cpp
                # ANTS-4456 — child PID is read cross-thread; must be atomic.
                tests/features/pty_childpid_atomic/test_pty_childpid_atomic.cpp
                # tty_nr read as tpgid in foregroundProcess (review-code 2026-11-06).
                tests/features/proc_stat_fields/test_proc_stat_fields.cpp
                # ANTS-6497 — a child's output drained as it runs.
                tests/features/process_drain/test_process_drain.cpp
                tests/features/image_bomb_png_header_peek/test_image_bomb.cpp
                tests/features/threaded_ptywrite_gating/test_threaded_ptywrite_gating.cpp
                tests/features/threaded_resize_synchronous/test_threaded_resize_synchronous.cpp
                # ANTS-5113 — joining a worker already parked inside
                # ants::onGuiThread must not deadlock once the refused flag
                # is set. Qt6::Core-only (guithread.h needs no widget code).
                tests/features/guithread_join_parked_marshal/test_guithread_join_parked_marshal.cpp
                # ANTS-5038 — ProcessGroup::signalGroup must reach a forked
                # grandchild, not just the group leader. Qt6::Core-only
                # (processgroup.h needs no widget code).
                tests/features/audit_tool_process_group_kill/test_processgroup_helper.cpp
                # ANTS-5574 — the AppImage's OpenSSL 3 shim leaves the env.
                tests/features/appimage_openssl3_shim/test_appimage_openssl3_shim.cpp
                # The AppImage installs its own menu entry and icons.
                tests/features/appimage_desktop_integration/test_appimage_desktop_integration.cpp
                tests/features/remote_control_tab_list/test_remote_control_tab_list.cpp
                tests/features/remote_control_ls/test_remote_control_ls.cpp
                tests/features/remote_control_send_text/test_remote_control_send_text.cpp
                tests/features/remote_control_opt_in/test_remote_control_opt_in.cpp
                tests/features/rc_c1_byte_filter/test_rc_c1_byte_filter.cpp
                tests/features/rc_get_text_byte_cap/test_rc_get_text_byte_cap.cpp
                tests/features/rc_read_tool_byte_cap/test_rc_read_tool_byte_cap.cpp
                tests/features/rc_socket_dir_hardening/test_rc_socket_dir_hardening.cpp
                tests/features/rc_launch_cwd_anchor/test_rc_launch_cwd_anchor.cpp
                # ANTS-3833 INV-3/4/5/6/10/11 — the TU cut holds. Every case
                # derives from ANTS_RC_SOURCES and hard-codes no count, so a
                # new TU needs no edit here. Reads files at run time, so
                # it needs Qt6::Core only.
                tests/features/rc_tu_split/test_rc_tu_split.cpp
                # ANTS-1677 INV-2/9/11 — a split class's source list, the
                # src/<stem>_*.cpp glob and the build agree. Reads files at
                # run time, so it needs Qt6::Core only.
                tests/features/split_sources/test_split_sources.cpp
                # ANTS-3841 — a test run must not reach the real repository.
                tests/features/git_env_guard/test_git_env_guard.cpp
        tests/features/qt_version_guard/test_qt_version_guard.cpp
                tests/features/verify_trust_gate/test_verify_trust_gate.cpp
                tests/features/claude_dot_restored_tabs/test_claude_dot_restored_tabs.cpp
                tests/features/remote_control_new_tab/test_remote_control_new_tab.cpp
                tests/features/remote_control_select_window/test_remote_control_select_window.cpp
                tests/features/remote_control_set_title/test_remote_control_set_title.cpp
                tests/features/remote_control_get_text/test_remote_control_get_text.cpp
                # ANTS-7890 — an --e2e instance stops with its launcher.
                tests/features/e2e_parent_death/test_e2e_parent_death.cpp
                tests/features/remote_control_launch/test_remote_control_launch.cpp
                tests/features/local_subagent_framework/test_local_subagent_framework.cpp
                tests/features/flatpak_host_shell/test_flatpak_host_shell.cpp
                tests/features/flatpak_lua_module/test_flatpak_lua_module.cpp
                tests/features/mcp_master_toggle/test_mcp_master_toggle.cpp
                tests/features/flathub_manifest_transform/test_flathub_manifest_transform.cpp
                # ANTS-3603 — shared MarkdownScan fence primitives (fenceMask contract).
                tests/features/markdownscan/test_markdownscan.cpp
                # ANTS-3663 — doc_lint engine: one enumeration, one shared read,
                # five checkers composed into one findings list.
                tests/features/doc_lint/test_doc_lint.cpp
                # ANTS-3681 — structural bounds for source-scrape tests.
                tests/features/srcgrep_region_bounds/test_srcgrep_region_bounds.cpp
                # ANTS-4820 — the closer-length rule reaches the
                # hand-rolled fence loops in five consumers.
                tests/features/fence_closer_run_consumers/test_fence_closer_run_consumers.cpp
                # ANTS-3664 — shared doc-lint finding shape (wire form, counts).
                tests/features/doc_finding/test_doc_finding.cpp
                # ANTS-3601 — deterministic doc-integrity engine (Core-only).
                tests/features/doc_integrity/test_doc_integrity.cpp
                # ANTS-3636 doc_citations engine — ladder, statuses, caps.
                tests/features/doc_citations/test_doc_citations.cpp
                tests/features/spawn_budget/test_spawn_budget.cpp
                # ANTS-3653 — citation scan: pure grammar, no filesystem.
                tests/features/doc_citations_scan/test_doc_citations_scan.cpp
                # ANTS-3654 — anchor-symbol drift check (advisory, layered on ok).
                tests/features/doc_citations_anchor/test_doc_citations_anchor.cpp
                # ANTS-3659 — the doc-examples suppression region.
                tests/features/doc_citations_examples/test_doc_citations_examples.cpp
                # ANTS-3665 — test_surface from both invariant forms; the
                # hoisted SpecParse parser (linking here is the hoist's proof).
                tests/features/spec_parse_test_surface/test_spec_parse_test_surface.cpp
                tests/features/config_parse_failure_guard/test_config_parse_failure.cpp
                tests/features/config_reload_loop_safety/test_config_reload_loop_safety.cpp
                tests/features/debuglog_perms/test_debuglog_perms.cpp
                # RC-51 — main.cpp's options vs the man page and completions.
                tests/features/cli_docs_sync/test_cli_docs_sync.cpp
                tests/features/persistence_post_rename_chmod/test_persistence_post_rename_chmod.cpp
                tests/features/concurrent_writer_lock/test_concurrent_writer_lock.cpp
                tests/features/secureio_configbackup_split/test_secureio_configbackup_split.cpp
                # ANTS-1821/1822/1823/1824/1836 — local-persistence write-safety bundle.
                tests/features/local_persistence_hardening/test_local_persistence_hardening.cpp
                tests/features/build_warning_repo_visibility_null_deref/test_build_warning_repo_visibility_null_deref.cpp
                # ANTS-3358 — ChromeGuard -Wnull-dereference pragma guard.
                tests/features/build_warning_dialogchrome_null_deref/test_build_warning_dialogchrome_null_deref.cpp
                # ANTS-3505 — diffviewer positionBackToTop -Wnull-dereference guard.
                tests/features/build_warning_diffviewer_null_deref/test_build_warning_diffviewer_null_deref.cpp
                # ANTS-1450 — test_audit pattern/dimension JSON drift guard.
                tests/features/test_audit_pattern_drift/test_pattern_drift.cpp
                # ANTS-1226 — ModelRecommender scorer.
                tests/features/model_recommender/test_model_recommender.cpp
                # ANTS-1974 — home/baseline tier band (tierForScore + score home arg).
                tests/features/model_home_tier/test_model_home_tier.cpp
                # modelrecommender.cpp and modelswitchconfirm.cpp are compiled
                # directly here (test_core links ants_core_lib only, not
                # ants_claude_lib).
                src/modelrecommender.cpp
                src/modelswitchconfirm.cpp
                # ANTS-1920 — output-driven model-switch confirm: pure detector
                # + actuator source-grep (uses ANTS_CLAUDESTATUSWIDGETS_SOURCES
                # + SRC_MODELSWITCHCONFIRM_H_PATH defined on test_core below).
                tests/features/model_switch_confirm/test_switch_confirm_visible.cpp
                tests/features/model_switch_confirm/test_switch_confirm_actuator.cpp
                # ANTS-1951 — user-typed /model auto-confirm gate (pure helper).
                tests/features/model_switch_confirm/test_unarmed_confirm.cpp
                # ANTS-6905 — surrogate-safe QString cuts (header-only).
                tests/features/utf16_cut/test_utf16_cut.cpp
                # ANTS-1988/1989 — file-write safety bundle (private cache dirs
                # at 0700 + ConfigWriteLock around ledger read-modify-write).
                tests/features/ledger_write_safety/test_ledger_write_safety.cpp
                # ANTS-1897 — MCP discoverability SessionStart hook installer.
                # mcporientation.cpp lives in ants_claude_lib; test_core only
                # links ants_core_lib so the TU is compiled directly here
                # (same precedent as modelswitchconfirm.cpp + modelrecommender.cpp
                # above).
                tests/features/mcp_orientation_install/test_mcp_orientation_install.cpp
                src/mcporientation.cpp
                # ANTS-1888 — per-tab model + thinking-level chip wiring contract.
                # Pure source-grep over claudestatuswidgets.{h,cpp} + mainwindow.cpp.
                tests/features/model_state_chip/test_model_state_chip.cpp
                # ANTS-1720 — MCP fields= response projection.
                tests/features/mcp_projection/test_mcp_projection.cpp
                # ANTS-2094 — proactive result offload (observation masking).
                # mcpspill.cpp is in ants_mcpcore_lib (linked); the wiring INVs
                # source-scrape claudeintegration / mainwindow / remotecontrol.
                tests/features/mcp_result_offload/test_mcp_result_offload.cpp
                # ANTS-5635 — old per-project cache files are removed.
                tests/features/cache_sweep/test_cache_sweep.cpp
                # ANTS-2175 — which MCP arguments a verb does not declare.
                # mcp::ignoredArgs is in ants_mcpcore_lib (linked); the dispatch
                # wiring INVs source-scrape claudeintegration.cpp.
                tests/features/mcp_ignored_args/test_mcp_ignored_args.cpp
                # ANTS-3391 — roadmap_query `query` keyword filter.
                # mcp::bulletMatchesQuery is in ants_mcpcore_lib (linked); the
                # handler + schema wiring INVs source-scrape the remotecontrol
                # TUs (ANTS_RC_SOURCES) + claudeintegration.cpp.
                tests/features/roadmap_query_keyword_filter/test_roadmap_query_keyword_filter.cpp
                # ANTS-1727 — ai_review_concurrency config clamp (INV-14).
                tests/features/config_ai_review_concurrency/test_config_ai_review_concurrency.cpp
                # ANTS-1764 — tab_title_format fixed-enum getter/setter validation.
                tests/features/config_tab_title_format/test_config_tab_title_format.cpp
                # ANTS-1727 — BriefDispatch is moc-free, links here. The
                # LlmClient/LlmDispatcher tests reference Q_OBJECT classes,
                # which pull ants_core_lib's aggregated moc (co-references
                # RemoteControl/VtStream → unlinked GUI libs); they live in
                # test_claude where the full lib set resolves.
                tests/features/brief_dispatch_fence/test_brief_dispatch_fence.cpp
                # ANTS-3756 — the roadmap store. Behavioural (a real SQLite
                # store in a QTemporaryDir), not source-scrape: the invariants
                # are about what the engine accepts and refuses. Filed here
                # rather than as new binaries — README.md's bundle rule, and
                # ANTS-1217 consolidated 141 standalone tests into seven
                # bundles to bound build-time RAM.
                tests/features/roadmap_store_identity/test_roadmap_store_identity.cpp
                tests/features/roadmap_store_schema/test_roadmap_store_schema.cpp
    tests/features/roadmap_report/test_roadmap_report.cpp   # ANTS-4501
    tests/features/roadmap_ledger/test_roadmap_ledger.cpp   # ANTS-5516
                # INV-15 forks two openers; the fork lives INSIDE the bundle,
                # so no separate target is needed for process isolation.
                tests/features/roadmap_store_concurrency/test_roadmap_store_concurrency.cpp
                # ANTS-5087 — one id fold, matching SQLite lower().
                tests/features/roadmap_id_fold/test_roadmap_id_fold.cpp
                # ANTS-3781 — the schema-upgrade ladder. Behavioural against a
                # real store, plus three source scrapes (INV-3(b), INV-5, INV-6)
                # over ANTS_SRC_DIR: each asserts a property of the SOURCE that
                # no behaviour of a version-1 store can observe.
                tests/features/roadmap_store_upgrade/test_roadmap_store_upgrade.cpp
                # ANTS-3761 — the export. INV-19 measures the canonicaliser
                # against the RFC's own committed vectors; INV-18 measures the
                # writer against committed golden files, which is what makes
                # § 2.4's file-level rules testable (INV-1 compares the writer
                # against itself, so any deterministic writer passes it).
                tests/features/roadmap_export_roundtrip/test_roadmap_export_roundtrip.cpp
                # INV-9 holds the write lock and observes the abort. Separate
                # directory, same bundle — no new binary (README.md's rule).
                tests/features/roadmap_export_concurrency/test_roadmap_export_concurrency.cpp
                # ANTS-3810 — render → load → export (ANTS-3758's INV-1) and
                # whole-store relationship acyclicity. Not roadmap_export_roundtrip/,
                # which is export → rebuild → re-export (ANTS-3761's INV-1).
                tests/features/roadmap_round_trip/test_roadmap_round_trip.cpp
                # ANTS-3794 — exporting every project, and --export-roadmaps.
                # INV-1 is a source scrape of main.cpp over ANTS_SRC_DIR.
                tests/features/roadmap_export_all/test_roadmap_export_all.cpp
                # ANTS-5244 — restoring one project with --import-roadmap.
                # INV-1 is a source scrape of main.cpp over ANTS_SRC_DIR.
                tests/features/roadmap_import_command/test_roadmap_import_command.cpp
                # ANTS-5366 — a deregistered project keeps its row.
                tests/features/project_tombstone/test_project_tombstone.cpp
                # ANTS-3794 INV-11 — the backup health check.
                tests/features/roadmap_backup_health/test_roadmap_backup_health.cpp
                # ANTS-3764 step 2 — the BulletRecord widening ANTS-3757 needs.
                # Core-only: the reader left ants_dialogs_lib in step 1, which
                # is the whole point, so its test must not need Widgets either.
                tests/features/roadmap_parse_widening/test_roadmap_parse_widening.cpp
                # ANTS-3757 — the migration read half. Committed fixture
                # roadmaps + the survey's expectation file; no interpreter
                # joins the features;fast path.
                tests/features/roadmap_migrate_read/test_roadmap_migrate_read.cpp
                # ANTS-4403 — the walk's fence rule is MarkdownScan's, not a
                # hand-rolled startsWith("```"). Inline documents: a
                # multi-backtick inline span used to open a fence that never
                # closed, silently dropping every bullet below it.
                tests/features/roadmap_migrate_fence_span/test_roadmap_migrate_fence_span.cpp
                # ANTS-3765 — the migration load half. Behavioural, against a
                # real store in a QTemporaryDir, and the plans are BUILT rather
                # than parsed: INV-1 needs an off-enum status, which no real
                # source file can produce.
                tests/features/roadmap_migrate_load/test_roadmap_migrate_load.cpp
                # ANTS-3758 — the render. Behavioural against a real store in a
                # QTemporaryDir; INV-11 is the one source scrape, because it
                # asserts a REFIT (no second element/project reader under src/)
                # and no behaviour of the render can observe that.
                tests/features/roadmap_render/test_roadmap_render.cpp
                # ANTS-3806 — the migration read+load+render round trip for a
                # two-source project, asserting each file's preamble comes back
                # out of the file it went in from.
                tests/features/roadmap_migrate_archive_root/test_roadmap_migrate_archive_root.cpp
                # ANTS-3808 — item.body's head-line strip + the render's
                # value-equality trailer suppression. Behavioural against a real
                # store; INV-2 is the one source scrape, because it asserts a
                # REFIT (no second trailer-key grammar under src/).
                tests/features/roadmap_item_body/test_roadmap_item_body.cpp
                # ANTS-3793 — the read seam. Behavioural against real stores;
                # INV-2 drives the whole realistic path (migrate → render →
                # parse the file that lands) because that file IS what the
                # markdown backend is handed after cutover.
                tests/features/roadmap_read_seam/test_roadmap_read_seam.cpp
                # ANTS-3856 — the harness cannot open the live roadmap store.
                # Behavioural against the real defaultPath() (it refuses, so
                # nothing is written); INV-5 scrapes the bundle mains, which is
                # the only reach this bundle has into the GUI bundles' arming.
                tests/features/roadmap_store_sandbox/test_roadmap_store_sandbox.cpp
                # ANTS-3855 — the roadmap_migrate verb: the one production entry
                # point into the migration engine. Behavioural against a real
                # store in a QTemporaryDir, never RoadmapStore::defaultPath();
                # INV-1 and INV-2(b) are source scrapes over ANTS_SRC_DIR.
                tests/features/roadmap_migrate_verb/test_roadmap_migrate_verb.cpp
                # ANTS-7887 — a reroot's config move: the verb's request file
                # and ConfigMove against QTemporaryDirs; INV-8 scrapes
                # mainwindow.cpp.
                tests/features/reroot_config_move/test_reroot_config_move.cpp
                tests/features/roadmap_migrate_backup/test_roadmap_migrate_backup.cpp
                tests/features/session_message/test_session_message.cpp
                # ANTS-4908 — Colony's work queue: the store's record and the
                # rules over it. The verb itself is in test_claude.
                tests/features/colony_queue/test_colony_queue.cpp
                # ANTS-4909 — whether a worker's tab may be opened, and its line.
                tests/features/colony_spawn/test_colony_spawn.cpp
                # ANTS-7888 — a renamed project's old slug still receives mail.
                tests/features/roadmap_slug_alias/test_roadmap_slug_alias.cpp
                # ANTS-6310 — the know-how store, against a QTemporaryDir.
                tests/features/know_how/test_know_how.cpp
                # ANTS-5299 — run_trace: the trace-index writer. Behavioural
                # against a QTemporaryDir; INV-13/14 scrape ANTS_SRC_DIR.
                tests/features/run_trace/test_run_trace.cpp
                # ANTS-5172 — processes: a made-up /proc, and real children
                # for the stop.
                tests/features/session_processes/test_session_processes.cpp
                # ANTS-5502 — quotation_check: the seam against a QTemporaryDir;
                # INV-1 reads vectors/, INV-10 scrapes ANTS_SRC_DIR.
                tests/features/mcp_quotation_check/test_mcp_quotation_check.cpp
                # ANTS-5698 — session_cost: the seam against a QTemporaryDir;
                # INV-6 scrapes ANTS_SRC_DIR.
                tests/features/session_cost/test_session_cost.cpp
                # ANTS-4746 — session_returns: the seam against a QTemporaryDir;
                # INV-7 scrapes ANTS_SRC_DIR.
                tests/features/session_returns/test_session_returns.cpp
                tests/features/session_digest/test_session_digest.cpp
                # ANTS-5787 — function_sizes: the seam against a QTemporaryDir;
                # INV-8 scrapes ANTS_SRC_DIR.
                tests/features/mcp_function_sizes/test_mcp_function_sizes.cpp
                # ANTS-5602 — source_scrapes: the seam against a QTemporaryDir;
                # INV-9 scrapes ANTS_SRC_DIR.
                tests/features/mcp_source_scrapes/test_mcp_source_scrapes.cpp
                # ANTS-5786 — comment_claims: the seam against a QTemporaryDir;
                # INV-9 scrapes ANTS_SRC_DIR.
                tests/features/mcp_comment_claims/test_mcp_comment_claims.cpp
                # ANTS-6801 — NASM, CMake and YAML in file_outline and the
                # verbs that walk by its file filter.
                tests/features/file_outline_asm_cmake_yaml/test_file_outline_asm_cmake_yaml.cpp
                # ANTS-5785 — duplicate_blocks: the seam against a QTemporaryDir;
                # INV-9 scrapes ANTS_SRC_DIR.
                tests/features/mcp_duplicate_blocks/test_mcp_duplicate_blocks.cpp
                # ANTS-5098 — inbox page, message_id and add_batch bounds.
                tests/features/content_verb_bounds/test_content_verb_bounds.cpp
                # ANTS-7400 — roadmap_log keeps one copy of each shared rule.
                tests/features/roadmap_log_shared_rules/test_roadmap_log_shared_rules.cpp
                # ANTS-7417 — the roadmap code keeps one copy of each shared rule.
                tests/features/roadmap_shared_rules/test_roadmap_shared_rules.cpp
                # ANTS-4065 — the markdown→store import mapping. Behavioural
                # across all three halves (parse, render, round trip) against a
                # real store in a QTemporaryDir; the documents are inline
                # because every case is a few-line roadmap.
                tests/features/roadmap_import_mapping/test_roadmap_import_mapping.cpp
                # ANTS-8038 — which `Source:` names are a review's, their old
                # spellings and the corrections.
                tests/features/roadmap_source_origin/test_roadmap_source_origin.cpp
                # ANTS-8039 — which line is a `Priority:` line.
                tests/features/roadmap_priority/test_priority_line.cpp
                # ANTS-4066 — a bold marker inside backticks is a code span,
                # not emphasis. Drives parseBullets() on hand-written markdown,
                # which is the level the truncation happens at.
                tests/features/roadmap_headline_code_span/test_roadmap_headline_code_span.cpp
                # ANTS-4504 — a trailer key inside an inline code span is a
                # mention, not a declaration. Drives trailerValuesIn(), which
                # is where the fixed-length lookbehind guard lived.
                tests/features/roadmap_trailer_code_span/test_roadmap_trailer_code_span.cpp
                tests/features/roadmap_trailer_scope_operator/test_roadmap_trailer_scope_operator.cpp
                # ANTS-5027 — sticky command-header bounded-read contract
                # (behavioural call-count test on stickyCommandText).
                # Qt6::Core only: stickycommandtext.h needs only QString.
                tests/features/sticky_header_bound/test_sticky_header_bound.cpp
                # ANTS-5056 — shared file-content cache: byte budget,
                # freshness/read-mode keying, a concurrency guard, and the
                # four review engines' wiring to it. Qt6::Core only.
                tests/features/file_content_cache/test_file_content_cache.cpp
                # ANTS-5058 / ANTS-5062 — the shared pruning-walk primitive:
                # a pruned directory is never descended, and the entry cap
                # counts what the walk visits, not what it accepts.
                # Qt6::Core only: prunedwalk.h needs QDirIterator/QString.
                tests/features/pruned_walk/test_pruned_walk.cpp
                $<$<NOT:$<BOOL:${ANTS_ENABLE_HELPER_CLI}>>:src/antshelper.cpp>)
    target_compile_definitions(test_core PRIVATE
        # ANTS-3757 INV-1/INV-2/INV-11 — the committed fixture roots and the
        # out-of-band parity expectation generated by roadmap-corpus-survey.py.
        ANTS_MIGRATE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/features/roadmap_migrate_read/fixtures"
        # ANTS-3758 INV-11 — the source tree the refit scrape walks.
        ANTS_SRC_DIR="${CMAKE_SOURCE_DIR}/src"
        SRC_TERMINALGRID_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalgrid.cpp"
        SRC_TERMINALWIDGET_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalwidget.cpp"
        SRC_SESSIONMANAGER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/sessionmanager.cpp"
        SRC_SESSIONMANAGER_H_PATH="${CMAKE_SOURCE_DIR}/src/sessionmanager.h"
        SRC_CONFIG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/config.cpp"
        SRC_CLAUDEALLOWLIST_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudeallowlist.cpp"
        # ANTS-1720 — dispatch-ordering scrape for the fields= projection.
        "ANTS_CLAUDEINTEGRATION_SOURCES=\"${_ants_claudeintegration_joined}\""
        # ANTS-4524 — INV-8 scrapes for the ABSENCE of the retired `fields=`
        # allowlist; a dormant predicate is what the next verb-author reaches for.
        SRC_MCPPROJECTION_CPP_PATH="${CMAKE_SOURCE_DIR}/src/mcpprojection.cpp"
        SRC_SETTINGSDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/settingsdialog.cpp"
        SRC_CLAUDESETUP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/claudesetup.cpp"
        SRC_SECUREIO_H_PATH="${CMAKE_SOURCE_DIR}/src/secureio.h"
        # ANTS-3664 INV-5 — the family's "text in, never opens the document"
        # calling convention. Unblocked once all three engines existed
        # (ANTS-3660 landed the last); before that the scrape ran over absent
        # files and reported green, which is worse than not running.
        SRC_DOCDEDUP_CPP_PATH="${CMAKE_SOURCE_DIR}/src/docdedup.cpp"
        SRC_DOCSYMBOLS_CPP_PATH="${CMAKE_SOURCE_DIR}/src/docsymbols.cpp"
        SRC_SPECLINT_CPP_PATH="${CMAKE_SOURCE_DIR}/src/speclint.cpp"
        SRC_AUDITFPLEDGER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditfpledger.cpp"
        SRC_AUDITAUTOFIX_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditautofix.cpp"
        SRC_AUDITCACHE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditcache.cpp"
        SRC_AUDITRUNNER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/auditrunner.cpp"
        "ANTS_AUDITDIALOG_SOURCES=\"${_ants_auditdialog_joined}\""
        SRC_REMOTECONTROL_H_PATH="${CMAKE_SOURCE_DIR}/src/remotecontrol.h"
        "${_ants_rc_sources_def}"
        ANTS_RC_SRC_DIR="${CMAKE_SOURCE_DIR}/src"
        SRC_MAINWINDOW_H_PATH="${CMAKE_SOURCE_DIR}/src/mainwindow.h"
        "${_ants_mainwindow_sources_def}"
        "${_ants_mcp_registry_def}"
        # ANTS-3358 — ChromeGuard -Wnull-dereference pragma-guard source-grep.
        SRC_DIALOGCHROME_CPP="${CMAKE_SOURCE_DIR}/src/dialogchrome.cpp"
        # ANTS-3505 — diffviewer positionBackToTop -Wnull-dereference source-grep.
        SRC_DIFFVIEWER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/diffviewer.cpp"
        "ANTS_CLAUDESTATUSWIDGETS_SOURCES=\"${_ants_claudestatuswidgets_joined}\""
        SRC_MAIN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/main.cpp"
        SRC_CMAKELISTS_TXT_PATH="${CMAKE_SOURCE_DIR}/CMakeLists.txt")

    # ANTS-4797 — a per-TEST path define belongs on its own source, not on
    # the bundle. Every define in the block above lands on EVERY TU's command
    # line, so adding one for a single test invalidates the whole bundle.
    # Measured on test_audit: adding one define per-source rebuilds 1 TU,
    # adding the same define target-wide rebuilds 54. Adding a feature test
    # that scrapes a source file is this repo's most common build operation,
    # so a NEW define goes here. The block above keeps what is genuinely
    # shared across the bundle.
    #
    # set_property(APPEND) rather than set_source_files_properties(PROPERTIES):
    # that signature takes name/value PAIRS, so a source needing two defines
    # fails to configure outright.
    set_property(SOURCE tests/features/roadmap_migrate_read/test_roadmap_migrate_read.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_MIGRATE_EXPECTED_JSON="${CMAKE_SOURCE_DIR}/tests/features/roadmap_migrate_read/expected-counts.json"
        # ANTS-3766 INV-2's golden — the ordered live-source slug list per
        # fixture root, derived by tools/roadmap-slug-oracle.py independently of
        # src/, so a systematic re-slug reddens here rather than agreeing with
        # itself.
        ANTS_MIGRATE_SLUG_GOLDEN="${CMAKE_SOURCE_DIR}/tests/features/roadmap_migrate_read/expected-section-slugs.json")
    set_property(SOURCE tests/features/roadmap_export_roundtrip/test_roadmap_export_roundtrip.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3761 INV-19 — the RFC's own vectors, committed under the test dir.
        ANTS_JCS_VECTOR_DIR="${CMAKE_SOURCE_DIR}/tests/features/roadmap_export_roundtrip/vectors"
        # ANTS-3761 INV-18 — the committed golden exports, likewise.
        ANTS_EXPORT_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tests/features/roadmap_export_roundtrip/golden")
    # ANTS-5244 INV-2 — a restore re-exports byte for byte as that golden file.
    set_property(SOURCE tests/features/roadmap_import_command/test_roadmap_import_command.cpp
                        tests/features/roadmap_export_all/test_roadmap_export_all.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_EXPORT_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tests/features/roadmap_export_roundtrip/golden")
    # ANTS-6620 — the ants-helper argv scrapes.
    set_property(SOURCE tests/features/local_subagent_framework/test_local_subagent_framework.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_ANTSHELPERMAIN_CPP="${CMAKE_SOURCE_DIR}/src/antshelpermain.cpp")
    set_property(SOURCE tests/features/qt_version_guard/test_qt_version_guard.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-4625 — the Qt-version guard, its fixture headers, and the
        # CMake file INV-6 scrapes to prove the guard is actually wired in.
        ANTS_QT_GUARD_SCRIPT="${CMAKE_SOURCE_DIR}/cmake/QtVersionGuard.cmake"
        ANTS_QT_GUARD_FIXTURES="${CMAKE_SOURCE_DIR}/tests/features/qt_version_guard/fixtures"
        ANTS_QT_GUARD_CMAKELISTS="${CMAKE_SOURCE_DIR}/CMakeLists.txt")
    set_property(SOURCE tests/features/roadmap_store_sandbox/test_roadmap_store_sandbox.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3856 INV-5 — the bundle mains, scraped for the sandbox arming.
        # A directory and not two file paths: a third bundle main must be
        # covered by being written, not by being remembered here.
        ANTS_TESTS_DIR="${CMAKE_SOURCE_DIR}/tests")
    set_property(SOURCE tests/features/image_bomb_png_header_peek/test_image_bomb.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_TERMINALGRID_HEADER="${CMAKE_SOURCE_DIR}/src/terminalgrid.h"
        SRC_TERMINALGRID_IMAGES_CPP_PATH="${CMAKE_SOURCE_DIR}/src/terminalgrid_images.cpp"
        # ANTS-1061 — the shared image decode the grid and VtStream call.
        SRC_INLINEIMAGEDECODE_PATH="${CMAKE_SOURCE_DIR}/src/inlineimagedecode.cpp")
    set_property(SOURCE tests/features/threaded_resize_synchronous/test_threaded_resize_synchronous.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_VTSTREAM_HEADER_PATH="${CMAKE_SOURCE_DIR}/src/vtstream.h")
    set_property(SOURCE tests/features/pty_closefrom/test_pty_closefrom.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_PTYHANDLER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/ptyhandler.cpp")
    set_property(SOURCE tests/features/pty_write_eagain_queue/test_pty_write_eagain_queue.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_PTYHANDLER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/ptyhandler.cpp"
        SRC_PTY_H_PATH="${CMAKE_SOURCE_DIR}/src/ptyhandler.h")
    set_property(SOURCE tests/features/pty_childpid_atomic/test_pty_childpid_atomic.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_PTY_H_PATH="${CMAKE_SOURCE_DIR}/src/ptyhandler.h")
    set_property(SOURCE tests/features/flatpak_host_shell/test_flatpak_host_shell.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_PTYHANDLER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/ptyhandler.cpp")
    set_property(SOURCE tests/features/mcp_result_offload/test_mcp_result_offload.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-2094 — result-offload fail-open source-scrape (INV-11).
        SRC_MCPSPILL_CPP_PATH="${CMAKE_SOURCE_DIR}/src/mcpspill.cpp")
    set_property(SOURCE tests/features/doc_finding/test_doc_finding.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3664 INV-4 — Core-only include allow-list scrape.
        SRC_DOCFINDING_H_PATH="${CMAKE_SOURCE_DIR}/src/docfinding.h")
    set_property(SOURCE tests/features/secureio_configbackup_split/test_secureio_configbackup_split.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_CONFIGBACKUP_H_PATH="${CMAKE_SOURCE_DIR}/src/configbackup.h")
    set_property(SOURCE tests/features/local_persistence_hardening/test_local_persistence_hardening.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1821/1823/1824/1836 — local-persistence write-safety wiring greps.
        SRC_SESSIONMEMORYENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/sessionmemoryengine.cpp"
        SRC_TESTAUDITDIALOG_CPP_PATH="${CMAKE_SOURCE_DIR}/src/testauditdialog.cpp")
    set_property(SOURCE tests/features/ledger_write_safety/test_ledger_write_safety.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1988/1989 — file-write safety bundle wiring greps.
        # ANTS-2119 — shared JSONL write helper (0700/0600 sequence lives here now).
        SRC_JSONLFILE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/jsonlfile.cpp")
    set_property(SOURCE tests/features/debuglog_perms/test_debuglog_perms.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_DEBUGLOG_PATH="${CMAKE_SOURCE_DIR}/src/debuglog.cpp")
    set_property(SOURCE tests/features/cli_docs_sync/test_cli_docs_sync.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_CLI_DOCS_ROOT="${CMAKE_SOURCE_DIR}")
    set_property(SOURCE tests/features/rc_tu_split/test_rc_tu_split.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_RC_ROOT_DIR="${CMAKE_SOURCE_DIR}")
    # ANTS-1677 — the tree split_sources scans. Each class's
    # ANTS_<STEM>_SOURCES reaches it from test_core's target-wide definitions.
    set_property(SOURCE tests/features/split_sources/test_split_sources.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_SPLIT_SOURCES_ROOT_DIR="${CMAKE_SOURCE_DIR}")
    set_property(SOURCE tests/features/mcp_orientation_install/test_mcp_orientation_install.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3562 — mcporientation split-tree guard source-grep.
        SRC_MCPORIENTATION_CPP="${CMAKE_SOURCE_DIR}/src/mcporientation.cpp")
    set_property(SOURCE tests/features/model_state_chip/test_model_state_chip.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1888 — chip wiring contract.
        SRC_CLAUDESTATUSWIDGETS_H_PATH="${CMAKE_SOURCE_DIR}/src/claudestatuswidgets.h")
    set_property(SOURCE tests/features/model_recommender/test_model_recommender.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1890 — modelrecommender source-grep paths (INV-5/INV-9 purity).
        SRC_MODELRECOMMENDER_CPP_PATH="${CMAKE_SOURCE_DIR}/src/modelrecommender.cpp"
        SRC_MODELRECOMMENDER_H_PATH="${CMAKE_SOURCE_DIR}/src/modelrecommender.h")
    set_property(SOURCE tests/features/model_switch_confirm/test_switch_confirm_actuator.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_MODELSWITCHCONFIRM_H_PATH="${CMAKE_SOURCE_DIR}/src/modelswitchconfirm.h")
    set_property(SOURCE tests/features/flatpak_lua_module/test_flatpak_lua_module.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        FLATPAK_MANIFEST_PATH="${CMAKE_SOURCE_DIR}/packaging/flatpak/za.co.antsprojectshub.AntsTerminal.yml")
    set_property(SOURCE tests/features/flathub_manifest_transform/test_flathub_manifest_transform.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        TRANSFORMER_PATH="${CMAKE_SOURCE_DIR}/packaging/flatpak/make-flathub-manifest.sh")
    # INV-3 compares the transformed manifest's Lua sha256 against the DEV
    # manifest's, rather than against a literal. A literal made a legitimate
    # Lua bump red and could never have caught the transform altering the
    # hash, which is what the invariant is about.
    set_property(SOURCE tests/features/flathub_manifest_transform/test_flathub_manifest_transform.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        DEV_MANIFEST_PATH="${CMAKE_SOURCE_DIR}/packaging/flatpak/za.co.antsprojectshub.AntsTerminal.yml")
    set_property(SOURCE tests/features/test_audit_pattern_drift/test_pattern_drift.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1450 — test_audit pattern/dimension drift guard.
        TEST_AUDIT_PATTERNS_JSON="${CMAKE_SOURCE_DIR}/docs/standards/test-audit-grep-patterns.json")
    set_property(SOURCE tests/features/mcp_master_toggle/test_mcp_master_toggle.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-1901 — master MCP toggle registration grep.
        MCP_ERROR_CODES_MD_PATH="${CMAKE_SOURCE_DIR}/docs/standards/mcp-error-codes.md")
    set_property(SOURCE tests/features/roadmap_read_seam/test_roadmap_read_seam.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3793 § 6 — the drift guard for the p95 benchmark's `perf` label,
        # which is applied at ctest time and silently ignored if it names a case
        # that no longer exists.
        ANTS_SLOW_TEST_TIMEOUTS_CMAKE="${CMAKE_SOURCE_DIR}/tests/slow_test_timeouts.cmake")
    set_property(SOURCE tests/features/file_content_cache/test_file_content_cache.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-5056 INV-5 — the four review engines' source, scraped for the
        # retired per-engine static cache (must be gone) and the shared
        # FileContentCache::slurpUtf8 call (must be present).
        SRC_BRIEFDISPATCH_CPP_PATH="${CMAKE_SOURCE_DIR}/src/briefdispatch.cpp"
        SRC_COLDEYESENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/coldeyesengine.cpp"
        SRC_INDIE_REVIEW_ENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/indiereviewengine.cpp"
        SRC_DEBTSWEEPENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/debtsweepengine.cpp")
    set_property(SOURCE tests/features/debt_sweep_engine/test_debt_sweep_engine.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-7440 — source-scrape: one helper per rule in the engine.
        SRC_DEBTSWEEPENGINE_CPP_PATH="${CMAKE_SOURCE_DIR}/src/debtsweepengine.cpp")
    set_property(SOURCE tests/features/appimage_openssl3_shim/test_appimage_openssl3_shim.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_MCPDMAIN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/mcpdmain.cpp"
        SRC_MAIN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/main.cpp")
    set_property(SOURCE tests/features/appimage_desktop_integration/test_appimage_desktop_integration.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        SRC_MAIN_CPP_PATH="${CMAKE_SOURCE_DIR}/src/main.cpp")
    set_property(SOURCE tests/features/doc_lint/test_doc_lint.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # ANTS-3663 § 6 — the calibration harness walks the real corpus; every
        # contract row uses a seeded temp tree and needs no path.
        ANTS_PROJECT_ROOT_PATH="${CMAKE_SOURCE_DIR}")

    # ANTS-5734 — the trace verb's engine, grammars and fixture project.
    # Links ants_trace_lib, which no other bundle carries (spec § 2.3).
    ants_add_core_bundle(test_trace
        LIBS    -Wl,--start-group
                ants_trace_lib ants_mcpcore_lib ants_audit_lib ants_roadmapstore_lib
                $<$<BOOL:${LUA_FOUND}>:ants_lua_lib>
                -Wl,--end-group
        SOURCES tests/features/trace/test_trace_languages.cpp
                tests/features/trace/test_trace_serve.cpp
                tests/features/trace/test_trace_registration.cpp)
    set_property(SOURCE tests/features/trace/test_trace_serve.cpp
                        tests/features/trace/test_trace_registration.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        # Spec § 3 — the fixture project each case copies to a temporary dir.
        TRACE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/features/trace/fixture"
        # INV-28 reads the engine's source.
        TRACE_ENGINE_SOURCE="${CMAKE_SOURCE_DIR}/src/trace/trace.cpp")
    # INV-17 and INV-21 run the built ants-mcpd.
    set_property(SOURCE tests/features/trace/test_trace_registration.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ANTS_MCPD_BIN="$<TARGET_FILE:ants-mcpd>")
    add_dependencies(test_trace ants-mcpd)

    # ANTS-3658 — per-test TIMEOUT overrides. PRE_TEST discovery means the
    # gtest test names do not exist at configure time, so the properties are
    # set at ctest time instead. Appended last: CTest reads TEST_INCLUDE_FILES
    # in order, and every bundle's discovery file is already on the list.
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/slow_test_timeouts.cmake")

    # ANTS-6286 — a bundle whose saved test list is cut short stops ctest. A
    # TEST_INCLUDE_FILES entry takes no arguments, so a generated file sets
    # them. It too must follow every bundle's discovery file.
    get_property(_ants_test_bundles GLOBAL PROPERTY ANTS_TEST_BUNDLES)
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bundle_listing_check.cmake"
        CONTENT "set(ANTS_TEST_BUNDLES \"@_ants_test_bundles@\")
set(ANTS_TEST_BUNDLE_DIR \"@CMAKE_CURRENT_BINARY_DIR@\")
include(\"@CMAKE_CURRENT_SOURCE_DIR@/tests/bundle_listing_check.cmake\")
" @ONLY)
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
        "${CMAKE_CURRENT_BINARY_DIR}/bundle_listing_check.cmake")
endif()
