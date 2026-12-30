# Feature: ReviewDialogBase — shared review-dialog scaffold

## Problem

ANTS-1727 § 2.4 adds `ReviewDialogBase` — the shared QDialog scaffold the
v2 review dialogs (ColdEyes ANTS-1721, TestAudit ANTS-1722) subclass. It
owns the partition panel, brief tabs, the Dispatch button (→
`LlmDispatcher`), a results host, and the Fold-into-ROADMAP button;
subclasses fill four hooks and use the base services.

## Invariants under test (ANTS-1727)

- **INV-12** — `endpointDispatchable` is true iff the endpoint is non-empty
  AND http/https; Dispatch is disabled when false.
- **INV-13** — `allocateFoldInIds(cwd, n, &reason)` returns `[]` and sets a
  counter reason on a counter failure, writing nothing.
- **INV-29** (ANTS-7259) — a counter that reads fine but cannot be written
  fails the same way, and its reason does not claim lock contention.
- **INV-15** — `dispatchOne` runs a single follow-up job and invokes its
  callback without firing `onAllReportsCollected` (so a synthesis job does
  not re-enter the batch-complete path).
- **INV-19** (ANTS-2111) — the dialog tracks the `LlmClient`s its runner
  spawns and aborts them in `~ReviewDialogBase` *before* `m_dispatcher->
  cancelAll()`, so closing the window mid-review cannot deliver a
  synchronous `finished()` (from `~LlmClient`'s reply abort) into a
  half-destroyed dialog. Source-scrape: the teardown race is GUI-/network-
  bound and not reproducible offscreen without a live reply.
- **INV-20** (regression) — `onJobFinished` stores a job's `result.text`
  in `reports()` only when `result.ok` is true; a failed job's id is
  removed from (or never inserted into) `reports()` — including dropping
  a stale report a prior successful round left behind — and once the
  round finishes the status label names each failed lane and contains
  "failed", so a resume/retry flow can tell a failure from a genuinely
  empty report.
- **INV-21** (regression) — starting a dispatch round (`startDispatch` or
  a non-empty `redispatch`) disables the "Dispatch to AI" button; it
  re-enables once the round finishes (when the endpoint is still
  dispatchable), so a second click mid-round cannot re-run `startDispatch`
  and clear in-flight `reports()` out from under a round already running.
- **INV-22** (regression) — `startDispatch` with no lanes starts no round:
  it neither disables Dispatch nor calls `onAllReportsCollected`, matching
  the guard `redispatch` already has (`if (!jobs.isEmpty())`). Depends on
  `LlmDispatcher::enqueue` ignoring an empty list (INV-15 in
  `tests/features/llm_dispatcher/spec.md`).
- **INV-23** (ANTS-5010) — after `startDispatch` or `redispatch` with a
  keyless remote plain-http endpoint (`m_config->aiEndpoint()` /
  `aiApiKey()`), `statusLabel()` shows
  `LlmClient::plaintextPromptWarning`'s text and the round still runs (the
  job runner is still invoked). With https, a loopback endpoint, or a
  non-empty key, the label does not show it — including right after an
  earlier plain-http round in the same dialog set it, so a live endpoint
  edit between rounds (`MainWindow` reloads `Config` in place while the
  dialog is open) clears a stale warning. See
  `docs/specs/ANTS-5010-plaintext-prompt-warning.md` § 2.3 and § 3 INV-3.
- **INV-24** (ANTS-5082) — while a round is in flight, `redispatch` and
  `setLanes` change nothing: no job is queued, the round's failures are not
  cleared, and the lanes are not replaced. Once the round finishes, both
  work again.
- **INV-25** (ANTS-5082) — a lane's brief is composed when its job starts,
  not when the round is queued. With five lanes and two jobs at a time,
  `briefWork` has run twice when the round starts, three times after the
  first job finishes, and five times once every job has finished. So no more
  briefs are held than jobs in flight, which is the 2 x 200 KiB budget
  ANTS-1722 and ANTS-1258 state. `setJobRunner` swaps only the job runner;
  the composing step stays in place.
- **INV-26** (ANTS-5624) — a lane's brief work runs on a worker thread, not
  the GUI thread. Its `apply` step runs on the GUI thread, before the job
  runner is called.
- **INV-27** (ANTS-5624) — a dialog destroyed while a brief is being built
  drops that job: neither its `apply` step nor the job runner runs.
- **INV-28** (ANTS-6655) — a brief whose `failure` is set fails its lane
  with that text, as a failed request does (INV-20), and the job runner is
  not called for it.
- **INV-29** (ANTS-7320) — `startDispatch` enqueues its jobs only when
  `prepareDispatch` calls its `proceed` step, and the Dispatch button stays
  off until then.
- **INV-30** (ANTS-7320) — while `runOffGuiThread` work is pending, the
  Dispatch button is off, `redispatch` starts nothing and the Fold-in button
  does nothing; all three work again once the work's step has run.
- **INV-31** (ANTS-7340) — a fold-in's id allocation and roadmap write run
  on a worker: with the counter lock held elsewhere, `foldInFindings`
  returns within 300 ms and the busy reason arrives once the lock wait
  ends. *Test:* `INV31_FoldInDoesNotWaitOnTheGuiThread`.
- **INV-32** (ANTS-7014) — the Stop button is on while a round or a follow-up
  request runs. A stop ends the round at once through `onAllReportsCollected`,
  with the answers that came before it. Nothing more is sent, the follow-up
  included; `dispatchOne`'s callback then gets an empty failed result. An
  answer that comes later is ignored. The status label says how many of the
  round's lanes were answered and names the failed ones, and a lane left
  without a report says so in its tab. A stopped re-review keeps the earlier
  reports. The next round runs as if there had been no stop.
- **INV-33** (ANTS-7014) — a stop while the round is prepared starts nothing. A
  stop while a brief is built ends the round once the build ends; the brief is
  neither applied nor sent.
- **INV-34** (ANTS-7014) — a stop closes the connections of the requests that
  are out. *Test:* `INV34_StopHangsUp`, against a local socket.
- **INV-35** (ANTS-7014) — the Stop button is also on while the ended round's
  results are put together. A stop then keeps the follow-up from being sent.

**Reaches a running terminal:** no. The review windows run in the terminal's own
process, so it needs the new build. Stop is the feature's own stop control.

## Test notes

GUI bundle (needs QApplication for the QDialog). Drives a minimal concrete
subclass; `dispatchOne` uses an injected fake runner. A round's jobs start
once a worker has built the brief, so the round tests pump the event loop
until the state they check has arrived. INV-21/INV-22
construct a real `Config` (XDG-sandboxed by the bundle's `main()`, so no
write touches the user's real config.json) with an `ai_endpoint` set, so
`endpointDispatchable` passes and the Dispatch button starts enabled; they
locate the button by its `"Dispatch to AI"` label since it has no
dedicated accessor. Label `features;fast`.
