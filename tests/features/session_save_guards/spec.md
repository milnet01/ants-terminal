# Feature: session saves use per-process temp files and check their writes

## Invariants

**INV-1 — each process writes its own temp file.** `saveSession` and
`saveTabOrder` in `src/sessionmanager.cpp` name their temp file with the
process id, so two running copies never write the same temp path.

**INV-2 — the tab order is renamed into place only after a full write.**
`saveTabOrder` writes through `writeFileAtomicOwnerOnly` (`src/secureio.h`),
which checks that the whole body was written and flushed before renaming;
otherwise it removes the temp file and keeps the previous
`tab_order.txt`.

**INV-3 — the orphan sweep still finds the temp files.** The sweep of old temp
files matches both the per-process names and the older fixed names.

**INV-4 — a failed flush to disk is not renamed into place (ANTS-6472).**
When the temp file's `fsync` or close fails, `writeFileAtomicOwnerOnly`
returns false, removes the temp file and leaves the previous file as it was.

## Rationale

The ANTS-5106 performance pass found that two copies of Ants shared
`<name>.tmp`, so their periodic saves could tear a session file, and that
`saveTabOrder` renamed a short write over the good file.

## Test surface

`test_session_save_guards.cpp` reads `src/sessionmanager.cpp` (located from the
test's own path). INV-4 runs `writeFileAtomicOwnerOnly` with a stand-in `fsync`
(`g_fsyncTempForTest`) that fails, and with one that closes the descriptor so
the close fails.

## Regression history

- **ANTS-5106:** the defects above. Locked by this spec.
