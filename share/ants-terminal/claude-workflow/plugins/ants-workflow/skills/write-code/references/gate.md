# write-code Phase 2: the gate's conditional parts

Read this at step 4 of `SKILL.md`'s run path when the project has no gate
command of its own, the edit wrote a script, the target exists only in CI, a
test compares a library's output exactly, or the question is whether a test
would catch the change. Read it before the first edit when the edit changes a
script or a generator. Each section below applies only on its own trigger.

## A library's output compared exactly

**A parameter passed to a library whose output a test compares exactly: run
that test against the library version the target runs, or say it was not
run.** a project's `-threads 4` passed locally and failed on CI's ffmpeg 6.1.
**Scope: exact-output comparisons only**, not every library call.

## No project command: the fallback gates

   **Failing the project's own command (`SKILL.md` Phase 2 step 5), every language has a gate; only the command differs.** C++/CMake: the
   build. Python: `ruff check --select E9,F63,F7,F82` **over the paths this edit
   wrote** plus `python -m compileall -q <pkg>` — `python -c "import <pkg>"` misses
   unimported submodules, and `pytest --collect-only` is **not** a gate. Shell:
   `bash -n` plus `shellcheck` **on the files you wrote**. YAML: `yamllint` **on
   the YAML file this edit wrote**. **Any other language: its compiler or the
   project's build**, such as `ucc make` for UnrealScript (reported
   2026-10-01 by a project). **Where the engine guards iterations at
   load, the gate adds one load of the largest affected map**: `ucc make`
   passed 0/0 on a build whose runaway-loop guard then tripped at map load.
   **HTML with inline `<script>` this edit wrote: run
   `<pack>/tools/check-inline-scripts <file>`, which `node --check`s each
   inline script. Forbidden from firing on a `<script>` block that is not
   JavaScript** — `type="application/json"`, `type="text/template"` and their
   kin are data payloads, and `node --check` on one is a false red. The tool
   skips them and counts them. Exit 2 means `node` is missing: say the check
   did not run.
   No test reaches a click handler, so otherwise the
   first reader of the syntax error is the user. **A script embedded in a
   string of another language** — JavaScript in a Python string, say — is
   extracted to a temp file and checked the same way.

## A script or a generator

   **`shellcheck` is not a script's whole gate — running it is.** It reads
   syntax, not the filesystem: a glob that matches nothing, a path absent on
   the target, a tool not installed there all pass clean. Execute the script
   once, locally or in a container, before wiring it into CI. **A script that
   writes beside itself runs as a copy in scratch**, or the run dirties the
   tree it is checking.

   **Scope: a script this edit wrote or changed, whose one run is reversible.**
   **Reversibility is judgement, and the five verbs below are its clear cases
   rather than the whole of it** — say which way you called it.
   It does not fire on a script
   that publishes, pushes a tag, installs, uploads or deletes — running one of
   those to check it is not a trade this skill makes. The carve-out below is
   keyed to the *target environment*, which does not reach a destructive script
   that would run perfectly well right here. Where a container gives it a
   throwaway target, use one **for the limbs whose effect stays inside it** — an
   install, a delete, a write. **A container does not reach publishing, pushing
   a tag or uploading**: those leave it over the network exactly as they would
   from here, and the exclusion above still holds for them. Otherwise take the answer this skill gives
   everywhere else: **say the script has had no local execution**, and read the
   first real run as its first run.

   **A generator's gate is running it and diffing what it produced.** For a
   script whose output *is* the deliverable — a site builder, a codegen pass, a
   doc or image generator — the parse checks are a prerequisite, not the gate.
   **A template refactor and a build config are generators too** when what they
   produce is the deliverable: a page template, a packaging spec.
   Keep the previous output, regenerate, `diff`, and read the changed hunks —
   **the diff is the bound**, so a generator whose output is large is still
   cheap to check as long as the change is small. The hunks you did not intend are the finding. **Regenerating and diffing is
   mechanical; deciding which hunks were unintended is a read of your own
   intent, has no determinate output, and nothing verifies it happened** — say
   what you read and what you concluded rather than reporting the step clean.

## The target only exists in CI

   **When the target only exists in CI, the CI run *is* the gate.** `podman
   run` reaches another Linux distro; nothing local reaches a Windows or macOS
   runner, and a checker pointed at the wrong language is worse than none
   (`shellcheck` cannot parse PowerShell). Spend the local pass on what
   transfers, then **say before the push that the script has had no local
   execution** and read the first CI log as its first real run. **Where a
   machine of the target OS is reachable, it beats CI:** run the old and new
   script side by side there, in each failure case, for red and green in one
   run. A lint-only rewrap of an embedded script changes what ships, so it
   runs there too.

## Would the test catch it

   **Where the question is whether the test would CATCH the change, not
   whether it passes, that is `mutation_probe`.** It mutates the file, runs the
   selector, restores it, and refuses a mutation that changed nothing — so a
   green run cannot be read as coverage the suite does not have. Its
   `test_command` is an argv array, so it is language-agnostic where
   `focused_test` is not. **Scope: a rule in `write-code` that asks whether a seam can
   distinguish a pass from the breach it exists to catch** — the stub / fake /
   fixture row, and the red flag in `references/rows/matcher.md`, *"four cases prove it fires"*.
