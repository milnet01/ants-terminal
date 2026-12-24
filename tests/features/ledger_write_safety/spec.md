# ledger_write_safety — file-write safety bundle (ANTS-1988 / ANTS-1989)

## Problem

Two cross-cutting persistence bugs flagged by indie-review #7 (2026-06-04):

- **ANTS-1988** — private cache directories were created with `QDir::mkpath`,
  which honours the process umask (typically 0755). The directory's name,
  mtimes and child listing were briefly enumerable by other local users
  before any chmod landed; several sites never tightened at all. The cache
  holds model-switch timestamps, commit SHAs and audit findings.

- **ANTS-1989** — the model-switch ledgers and a couple of audit JSON/JSONL
  files did an unlocked read-modify-write: two Ants instances both read,
  both append, and the last atomic rename silently drops the other's record.

## Fix

- Route private-cache dir creation through `secureio.h ensurePrivateDir`
  (ANTS-1821): each missing component is born 0700, a pre-existing 0755 leaf
  is tightened.
- Wrap the read-modify-write cycles in `configbackup.h ConfigWriteLock`
  (advisory `flock(2)` on `<path>.lock`). The model ledgers run on the GUI
  thread, so they wait `ConfigWriteLock::kGuiTimeoutMs` (ANTS-5105); the
  others keep the 5 s default. On timeout the write proceeds best-effort:
  the RMW takes microseconds, so a timeout means a hung holder, and dropping
  the record would be the worse outcome.

## Surface

- `src/jsonlfile.cpp` — `JsonlFile::writeLinesAtomic` (0700 + owner-only 0600).
  ANTS-2119 extracted this from the two ledgers into one shared copy so the
  security-critical write sequence cannot drift between them.
  `JsonlFile::appendLine` holds a `ConfigWriteLock` around each append.
- `src/modelswitchledger.cpp` — `appendRecord` appends through
  `JsonlFile::appendLine`; `writeRecords` holds its own `ConfigWriteLock` and
  writes through `JsonlFile::writeLinesAtomic`.
- `src/modelnearmissledger.cpp` — `appendRecord` appends through
  `JsonlFile::appendLine` (same bug class).
- `src/auditfpledger.cpp` — `appendEntry` 0700 + lock spanning dedup+append.
- `src/auditdialog.cpp` — `appendSnapshot` 0700 + trend.json lock;
  `saveBaseline` 0700.
- `src/auditcache.cpp`, `src/auditrunner.cpp`, `src/auditautofix.cpp` —
  0700 cache dirs.

## Invariants

- **INV-1** — `ModelSwitchLedger::appendRecord` to a not-yet-existing nested
  dir creates that dir at mode 0700 (not 0755).
- **INV-2** — `ModelNearMissLedger::appendRecord` does the same.
- **INV-3** — the lock does not break the happy path: two sequential appends
  both survive (the lock is released between calls), and a `<path>.lock`
  sibling exists after a write.
- **INV-4** — wiring: every cited site routes through `ensurePrivateDir`
  (the bare `QDir().mkpath` idiom is gone at that site). ANTS-2119 — the two
  model ledgers delegate to `JsonlFile::writeLinesAtomic` (the `ensurePrivateDir`
  sequence lives in `jsonlfile.cpp`), so the grep asserts each ledger calls the
  shared helper rather than re-implementing the 0700 dance.
- **INV-5** — wiring: every cited RMW site holds a `ConfigWriteLock`.
- **INV-6** (ANTS-5105) — with `<path>.lock` held by another holder,
  `ModelSwitchLedger::appendRecord`, `ModelSwitchLedger::writeRecords` and
  `ModelNearMissLedger::appendRecord` each wait for it at most
  `ConfigWriteLock::kGuiTimeoutMs` and still write their records. The wait is
  counted by `ConfigWriteLock::waitedMs()`, not wall time. Test: `Ants5105HeldLockDelaysWritesOnlyBriefly`.
- **INV-7** (ANTS-6785) — a ledger that exists but cannot be read makes
  `ModelSwitchLedger::appendRecord`, `ModelSwitchLedger::writeRecords` and
  `ModelNearMissLedger::appendRecord` return false and write nothing, so
  the records already in it survive. Test:
  `Ants6785UnreadableLedgerIsNotOverwritten`.
  A read that fails part-way counts as unreadable (ANTS-8084,
  `Ants8084AFailedReadIsNotOk`).
