# Feature: session saves are checked, and one running copy owns them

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

**INV-5 — one running copy owns the saved tabs (ANTS-8089).** `SavedTabsLock`
(`src/savedtabslock.h`) holds an `flock` on `sessions/owner.lock`. While one
holder lives, a second is refused without waiting; once it is gone, the next
gets the lock.

**INV-6 — a relaunch waits for a copy that is closing.** After the holder's
`markClosing()`, a new lock waits until the holder is gone, up to its limit.
The new holder clears the mark.

**INV-7 — only the owner touches the saved tabs.** `saveAllSessions`,
`saveTabOrderOnly`, `restoreSessions`, `saveTabColorSequence` and every call of
`cleanupOldSessions` in `mainwindow.cpp` ask `SessionManager::ownsSavedTabs()`
first.

**INV-8 — a closing copy marks before it saves.** `closeEvent` and
`saveSessionsForShutdown` call `markSavedTabsClosing()` before
`saveAllSessions`, and `main.cpp` releases the lock at `aboutToQuit`.

## Rationale

The ANTS-5106 performance pass found that two copies of Ants shared
`<name>.tmp`, so their periodic saves could tear a session file, and that
`saveTabOrder` renamed a short write over the good file.

Per-process temp names stop two copies tearing a file, not replacing it: the
later save still decided which tabs came back. A second copy now opens without
the saved tabs, says so in its status bar, and does not keep its own. A
relaunch overlaps the closing copy's save, so it has to be told from a second
copy: hence the mark.

## Test surface

`test_session_save_guards.cpp` reads `src/sessionmanager.cpp` (located from the
test's own path). INV-4 runs `writeFileAtomicOwnerOnly` with a stand-in `fsync`
(`g_fsyncTempForTest`) that fails, and with one that closes the descriptor so
the close fails. INV-5 and INV-6 run `SavedTabsLock` twice in one process,
which `flock` treats as two. INV-7 and INV-8 read the source.

## Regression history

- **ANTS-5106:** the temp-file defects above. Locked by this spec.
- **ANTS-8089:** two copies replaced each other's saved tabs.
