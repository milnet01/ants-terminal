# check-code step 4: the C++ calibrations

Detail of `SKILL.md` step 4, moved from there on 2026-10-15 (CFG-0773) with
only position words rewritten. Read at step 2 where the `CMakeLists.txt` +
`*.cpp`/`*.h` row (C trees with headers included) is selected or § Arguments
names `cppcheck`, `clang-tidy`, `clazy` or `clazy-standalone`; step 4 reads
it if step 2 did not. A run with neither never reads it. How step 4's rules
bind these entries: `SKILL.md` step 4. Step, § and row names refer to
`SKILL.md`; *this file* means this file, and *this skill* means
`check-code`.

- **cppcheck** — `--enable=all --suppress=missingIncludeSystem
  --suppress=unusedFunction --suppress=unknownMacro`. **Under `--tree`, drop
  `--suppress=unusedFunction`.** The check needs the whole program: in a
  narrower scope, a function called only from outside it reads as never
  used. With `-j`, it also needs `--cppcheck-build-dir` (cppcheck 2.23.0,
  2026-12-21). **Add `--language=c++`
  where the resolved scope holds a `.cpp`, `.cc`, `.cxx` or `.hpp` file**, and
  omit it on a scope holding only `.c` and `.h`. A named artefact, because
  *a C++ project* is not one and step 2's row matches a C tree with headers.
  **The tool line names whether it was passed** — every other flag decision in
  this bullet owes a line, and this one decides whether the header half of a
  project is analysed at all. Without it every `.h` is parsed as C, so a header using
  `namespace`, `template` or `class` produces a wall of *invalid C code* syntax
  errors and IS NEVER ANALYSED — measured 2026-09-01 at 448 such errors, the
  entire header half of a project silently uncovered. A syntax-error wall is
  not a finding list; it is the tool refusing to read the
  file. **The suppressions
  fire regardless of project shape, and the tool line names
  them** — same treatment as this entry's `--library=qt` and `--std` flags. Saying so matters most for
  `unusedFunction`, which is a real signal in a leaf library or a single-binary
  project; a reader who is not told it was switched off cannot ask for it back.
  **`--library=qt` only where `CMakeLists.txt` names a Qt package** — a
  `find_package(Qt…)` call. **`--std` follows `CMAKE_CXX_STANDARD`.** Each
  trigger is a named artefact rather than a "signal" or a "declared standard",
  which nothing in `check-code` decides. **Where the artefact is absent the flag is
  omitted.** **The tool line says the trigger could not be resolved only where
  its file could not be read** — no `CMakeLists.txt`, say. A `CMakeLists.txt`
  with no `find_package(Qt…)` is a resolved no and owes no such line. The tool
  line names whichever `--std` was used.
  **cppcheck prints its findings on stderr; stdout carries none.** Capture
  `2>&1`, or pass `--output-file=<file>` (cppcheck 2.22.0, 2026-12-04).
- **clang-tidy and clazy on a project with a GCC precompiled header** —
  **both abandon every file and exit 0.** The clang front end rejects a GCC
  `.gch` (`-Werror,-Wignored-gch`), so the run reports zero findings from zero
  files analysed. Pass `-Wno-error=ignored-gch`, or build a compilation
  database without the PCH flags, or skip both with a named line. **The tool
  line names which of the three was taken** — they differ in whether the tools
  produce findings at all, and nothing else decides between them. **Nothing
  detects the condition either**: the header is invisible in the tools' own
  output, so § A crashed tool's zero-files check is what stands in. Measured
  2026-09-01. Third member of the same family as `lang-cpp.md`'s `clang-tidy` and `clazy` entries, and the
  hardest to see: nothing in the output mentions the header.
- **clang-tidy** — **two false-green traps, and both report exactly like a
  clean run.** It needs a check selection: with no `.clang-tidy` and no
  `--checks=`, it analyses nothing and exits 0. Pass an explicit `--checks=` or
  skip it with a named line saying no configuration was found. **Nothing in `check-code`
  decides between the two** — both are disclosed, and which is right is the
  caller's. **No default set
  is fixed in `check-code` and the tool line names the one used** — every other
  check-selection calibration in step 4 fixes its own set and reports it, and
  two runs passing different `--checks=` values are otherwise indistinguishable.
  A caller who chooses to pass `--checks=` may take this set, and the tool
  line names it: `bugprone-*,clang-analyzer-*,performance-*`,
  minus `bugprone-easily-swappable-parameters` and `performance-enum-size`.
  `modernize-*` floods it with style hits: `modernize-use-nodiscard` alone gave
  170 (Groundwork, 2026-10-29). And **never pass
  `--quiet`** — it suppresses the FINDINGS, not merely the summary line.
  Measured 2026-09-01: a `--quiet` run reported 0 warnings where the real count
  was 217. The empty-check-set half was reported independently by a second
  project the same day, which found 179 project-owned findings once it was
  fixed. Same class as `clazy`'s missing `compile_commands.json` in `lang-cpp.md`'s `clazy` entry, one
  layer down: a tool exiting 0 having analysed nothing, which is what § step 2's
  name-every-tool rule exists to make visible.
  **Parse both path forms.** clang-tidy prints a main file's path relative
  and a header's absolute. A filter keeping only `^/` lines read 36k warnings
  as 1.5k and the analyzer family as zero (RetroArch, 2026-10-02). **A whole
  check family at zero on a large tree is a parse failure** until one file
  shows it is not.
  **Pass `--header-filter` naming the project's own source directories**,
  and keep a header finding once per file, line and check. Every translation
  unit re-reports the headers it includes: Ants Terminal's run wrote 720 MB
  over 747 files (2026-12-03).
- **clazy** — needs `compile_commands.json`. Missing → skip with a named line.
  **Regenerating it can build the whole tree**: `bear -- make` does, and so
  can a Makefile target like `make compile_commands.json` (a project,
  2026-12-17, while a test job used that tree). Read the target before
  running it. CMake writes the file at configure time, with no build, given
  `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` (cmake 4.5.1, 2026-12-21). A route
  that builds is heavy work (`CLAUDE.md` rule 17c): run it only when no
  other job uses that tree, and say so in the tool line. Otherwise use the
  existing file and name its age. Nothing checks this.
  Its findings can print as `error:` lines with a non-zero exit (Groundwork
  saw 123, 2026-10-29). An `error:` line tagged `[-Wclazy-…]` is a finding,
  not a crash (§ A crashed tool is not a clean tool). An untagged `error:` or
  a `fatal error:` means that file was not analysed.
