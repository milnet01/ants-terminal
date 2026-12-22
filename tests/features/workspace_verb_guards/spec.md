# Feature: workspace verb write safety and argument bounds

## Invariants

**INV-1 — mutation_probe writes atomically.** `cmdMutationProbe` and its
`MutationBatch` steps write the mutant and the restore through `QSaveFile`, never a truncating `QFile` open.

**INV-2 — build_target_for validates `cmake_path`.** `cmdBuildTargetFor`
runs `PathValidation::validatePath` on `cmake_path` before opening it, as it
does for `path`.

**INV-3 — file_outline caps `paths`.** `cmdFileOutline` refuses a `paths`
array longer than `kMaxOutlinePaths` with `bad_args`.

**INV-4 — each shared piece of the workspace verbs has one home** (ANTS-7468).
apply_edits' spellings of `old` and `new` are each written once, in
`kApplyEditsOldKeys` and `kApplyEditsNewKeys`. The rg output cap is chosen in
`rcRgStdoutCap` and the rg argv head built in `rcRgJsonArgv`, for
workspace_search, cited_by and co_change_family. workspace_search and cited_by
resolve their root through `rcSearchRoot`. The ANTS-5110 not-a-regular-file
test is `rcNotRegularFile` and its refusal `rcNotRegularFileRefusal`, called
by file_outline, mutation_probe, read_log, read_region, apply_edits and
build_target_for.

## Rationale

The ANTS-5096 performance pass found all three. A truncating write that failed
part-way left a cut-short source file whose original was only in memory;
`cmake_path` could name a file outside the project; and one call could outline
any number of files on the single MCP worker.

## Test surface

`test_workspace_verb_guards.cpp` reads `src/remotecontrol_workspace.cpp`
(located from the test's own path) and checks the function bodies, and for INV-4 the counts of each folded
copy. INV-3 also calls `cmdFileOutline` with one path over the cap.

## Regression history

- **ANTS-5096:** the three defects above. Locked by this spec.
- **ANTS-7468:** INV-4. Each piece had two to six hand-kept copies.
