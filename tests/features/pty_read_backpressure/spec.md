# Feature: the PTY read loop honours back-pressure and never double-reaps at EOF

## Invariants

**INV-1 — a pause requested inside a `dataReceived` handler is honoured at
once.** `Pty::setReadEnabled(false)`, called from inside a slot connected to
`dataReceived`, must stop `onReadReady`'s read loop before it emits another
chunk. The notifier is level-triggered, so calling `setReadEnabled(true)`
later resumes delivery.

**INV-2 — `finished` fires at most once per child.** Once `onReadReady` has
processed EOF and emitted `finished`, a later `setReadEnabled(true)` must not
cause a second `finished` emission for the same child.

**INV-3 — reaping after EOF never touches an unrelated process.** Once a
child has been reaped, any later reap attempt triggered by the read loop
must not call `waitpid` with a pid that matches "any child" — doing so can
reap a process the `Pty` object never started.

**INV-4 — a child that closes the terminal before it exits keeps its exit
code.** On Linux the master reads EOF once the last slave fd closes, which
can come before the exiting child is reapable. When `waitpid(WNOHANG)`
returns 0 at EOF, the reap polls again every 10 ms for up to 500 ms before
emitting `finished`. A child that exits inside that window is reaped and
reported with its own exit code; one still running after it gives
`finished(-1)`, and the destructor reaps it.

**INV-5 — one read wake drains at most `Pty::kReadBudgetBytes` plus the
read that crosses it, then returns to the event loop.** An event queued on
the `Pty`'s thread once a flood has delivered 256 KiB runs before more
than that has been delivered after it. The case floods with `exec yes`, makes each
`dataReceived` cost about 1 ms per 16 KiB so the child refills, and pauses
reads past 4 MiB so a loop with no budget still ends.

**INV-6 — a shell that exits ends the tab, whatever still holds the
terminal.** With a background program keeping the terminal open, `finished`
fires once with the shell's own exit code, after the shell's last output has
been delivered. A background program that prints without end does not hold it
back.

## Rationale

`Pty::onReadReady` reads in a loop until `EAGAIN`. `VtStream` asks the `Pty`
to pause by disabling the read notifier from inside a `dataReceived` handler
when too many parse batches are in flight. Disabling the notifier stops it
from firing again, but does not stop a read loop already running — so the
loop keeps reading and emitting after the pause was requested. Every one of
those emissions grows `VtStream`'s pending-actions queue, and the next ack
ships the whole backlog as one batch the GUI applies in one pass; while that
runs, queued keystrokes (Ctrl+C included) cannot reach the PTY, and a
blocking-queued resize freezes the GUI thread. A fast producer — `yes`, a
large log, a runaway build — triggers this on an ordinary terminal, not only
under adversarial input.

The same loop shape opens a second hole at EOF. Nothing marks the child as
already reaped in a way the loop itself checks, so a later
`setReadEnabled(true)` can re-enter the EOF branch a second time. On that
second pass the `Pty`'s own child is gone, so the `waitpid` call reaps
whichever process the kernel hands back for "any child" — which may belong
to someone else entirely.

## Why behavioural

The claim is about what actually happens on the wire and in the process
table, not about the shape of the source. A grep can confirm a `break`
statement exists; it cannot show that a chunk still arrives after the pause
was requested, that a signal fires twice, or that a `waitpid` call reaped
the wrong pid. Only driving a real `Pty` against a real child process, with
a real event loop pumped in between, can show any of the three.

## Scope

### In scope
- `Pty::onReadReady`'s read-loop and EOF-handling behaviour, observed
  through `Pty`'s public signals (`dataReceived`, `finished`) and through
  `waitpid` calls the test makes itself.

### Out of scope
- `VtStream`'s batching / ack logic — a separate contract, exercised
  elsewhere. This spec only pins what `Pty` itself does with the read
  notifier and with `waitpid`.
- The write side (`Pty::write` / `onWriteReady`) — covered by
  `tests/features/pty_write_eagain_queue`.
- Any claim about how many bytes a Linux PTY master read returns. The
  test asserts one chunk after the pause and names no chunk size.

## Regression history

- **ANTS-5026:** `Pty::onReadReady`'s read loop does not check whether the
  read notifier has been disabled, so a pause requested from inside a
  `dataReceived` handler takes effect only after the loop drains whatever
  is already queued in the kernel. The same loop shape lets a second
  `setReadEnabled(true)` after EOF re-enter the EOF branch and reap an
  unrelated child via a bare "any child" `waitpid`. Fix: break once the
  notifier is disabled, and never read or reap again once EOF has been
  processed. No separate read budget: acks reach the worker only through
  its event loop, so the loop pauses itself once `VtStream`'s in-flight cap
  is reached. Locked by this spec.
- **ANTS-6658** (2026-11-28): the EOF reap tried `waitpid(WNOHANG)` once,
  so a child not yet reapable lost its exit code and stayed a zombie until
  the tab closed. Fix: poll again briefly (INV-4).
- **ANTS-8070** (2026-12-24): only the read EOF ended a tab, and a background
  program holding the terminal keeps that from coming. The shell is now
  watched through a pidfd as well (INV-6).
- **ANTS-7328** (2026-12-14): ANTS-5026 left out a read budget because
  `VtStream`'s in-flight cap pauses the loop. That cap still lets one wake
  parse up to eight batches, 16 to 32 KiB each, before a queued keystroke
  is written. A budget bounds the wake on its own (INV-5). Measured with a
  scratch harness reading a `yes` flood at that parse cost: a 2 s window
  stretched to 7.5 to 8.3 s and ran 1 or 2 of about 400 queued ticks
  before; after, it took 2.0 s and ran 153.
