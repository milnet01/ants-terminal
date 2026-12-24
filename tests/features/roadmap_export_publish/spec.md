# roadmap_export_publish — publishing the export, and the backup records

Feature contract for **ANTS-3794**.
Parent spec: [`docs/specs/ANTS-3794-roadmap-store-backup.md`](../../../docs/specs/ANTS-3794-roadmap-store-backup.md)

§ 6.1 of the parent assigns **INV-7, INV-8, INV-9, INV-10, INV-12 and INV-13** to this
directory. The test is a shell script over throwaway repositories: a bare
remote and two clones. A stub stands in for the binary through
`ANTS_ROADMAP_EXPORT_BIN`, so no network and no real store are involved.
Git's global and system config are pointed away, so this machine's hooks
never run on the throwaway repos.

It exits 77 (ctest `SKIP_RETURN_CODE`), naming the tool, when `git`, `flock`
or `sqlite3` is missing. That skip path is why those tools are not in
`tests/features/ci_workflow_deps`' required set.

## What this locks

- **INV-7** — the publish commit holds only `roadmap-export/*.jsonl`. A
  staged and an unstaged unrelated change survive untouched, and the
  `.jsonl.lock` file the stub leaves stays untracked.
- **INV-8** — when `HEAD` and the upstream have diverged, or the upstream
  has a commit `HEAD` lacks that touches `roadmap-export/`, the script fails,
  never runs the export, and makes no commit and no push. A clone only
  behind otherwise is fast-forwarded, keeping a staged change, and published
  (ANTS-6714).
- **ANTS-7845** — a push the pre-push hook refuses because `main` moved
  while it ran is retried and lands; any other refusal fails on the first
  attempt.
- **INV-9** — a failure leaves `error` set and `success` unchanged; a success,
  including "nothing to commit", empties `error` and advances `success`.
- **INV-10** — with the lock held, the script exits 3 and changes neither the
  record nor the repository.
- **INV-12** — `tools/roadmap-store-backup.sh` writes the `snapshot` record by
  the same rules, against a temporary store.
- **INV-13** — a successful snapshot sets `store=` to the copied store's
  directory canonical path plus file name; a failing run under a different
  `XDG_DATA_HOME`, holding no store, leaves it unchanged (ANTS-5621).
- **INV-14** *(ANTS-6311; the parent assigns no clause)* — the snapshot also
  copies `knowhow.sqlite` to `knowhow-<timestamp>.sqlite`, mode 600, pruned to
  KEEP apart from the roadmap copies. With no such file it succeeds and copies
  nothing. A failed know-how copy exits non-zero, sets `error=` and notifies,
  while the roadmap copy stays and `success=` still advances.
- **INV-16** *(ANTS-6067)* — on a host with no `flock`, the snapshot fails and
  says `flock` is not installed.
- **INV-17** *(ANTS-6070)* — the record's temp file is per process, so runs
  into different folders do not share it.
- **INV-15** *(ANTS-5426, user decision 2026-11-13; the parent assigns no
  clause)* — a snapshot is sized by its row count in `item` (roadmap) or
  `know_how` (know-how). A new copy with under half the rows of the largest
  kept snapshot of that store is kept, and the run exits non-zero, sets
  `error=` and notifies. A shrunken roadmap copy does not advance `success=`.
  While that holds, KEEP removes no snapshot with at least twice the new
  copy's rows. Exactly half is not a shrink. A run with
  `ROADMAP_BACKUP_ACCEPT_SHRINK=1` accepts the new size: it and later plain
  runs succeed and prune to KEEP, until a copy has under half the accepted
  rows.

**INV-18 (ANTS-8088)** — an export commit whose push failed is pushed by the
next run, which records success only once it is.
