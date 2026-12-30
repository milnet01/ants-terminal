# ANTS-2132 — MCP verbs dispatch off the GUI thread

## Background

`ClaudeIntegration::onMcpConnection()` served every MCP request on the thread
that owns the widgets: the `readyRead` handler called the tool handler inline
and ran the whole response pipeline before returning to the event loop. So the
Ants window could not repaint for a verb's full duration, and with several
Claude sessions live their verbs serialised through that one thread — which is
why the freezes the user reported had no pattern they could see.

The full contract is `docs/specs/ANTS-2132-async-mcp-dispatch.md`. This file
covers what *this* test locks.

## Why this test is behavioural, not a source scrape

Every other test around this change reads `mainwindow.cpp` for a factory
spelling. A scrape cannot tell whether a verb actually leaves the GUI thread,
and that is the entire claim. This one stands up a real `ClaudeIntegration`,
binds an MCP socket in a `QTemporaryDir`, drives `tools/call` over it from a
`QLocalSocket`, and observes which thread the handler ran on.

The harness did not exist before this test — no other test in the suite
constructs a `ClaudeIntegration`. It works because `startMcpServer()` takes an
explicit socket path and the GUI bundle's `main` already builds a
`QApplication` under `QT_QPA_PLATFORM=offscreen`.

## Contract

- **INV-1** — a verb registered through the `OffThreadHandler` overload with a
  non-`TabSpecific` contract does not run on the GUI thread, and the GUI thread
  keeps processing events while it runs.
- **INV-2** — off-thread verbs execute one at a time. One worker, not one per
  call, so no pair of off-thread verbs begins to overlap.
- **INV-4** — a `TabSpecific` verb stays on the GUI thread however it was
  registered. It reads live terminal state through `MainWindow`.
- **INV-5** — a handler registered through the bare `ToolHandler` overload
  never runs off the GUI thread. Hand-written lambdas that capture
  `MainWindow` use that overload; a hand-written body wrapped as
  `OffThreadHandler{…}` takes the off-thread overload instead (ANTS-4682).

*Amendment, 2026-09-13 (ANTS-5051, ANTS-5073, ANTS-5035, ANTS-5142):*

- **INV-12** — with a dispatch-worker poster installed, a remote-control socket
  route whose MCP twin runs off the GUI thread runs on the dispatch worker, and
  the GUI thread keeps processing events while it runs. Driven over a bare
  `RemoteControl` bound at a socket in a `QTemporaryDir`, with `git-state`.
- **INV-14** — such a route finding the shared queue full is refused at once
  with `dispatch_queue_full`. One held MCP call plus direct `postWorkerJob`
  calls fill the cap, so the test shows the socket and MCP share it.
- **INV-15** — a `DeferredToolHandler`'s first `reply` writes one JSON-RPC reply
  through `finishToolDispatch`, and the GUI thread is not blocked before it. A
  second `reply` writes nothing; the trace ring is what shows it, because the
  first reply disconnects the client. A client's `notifications/cancelled` ends
  the call it names, unanswered, and that call's `reply` returns `false`; the
  trace ring gets one record of it.
- **INV-17** — destroying one `ClaudeIntegration` refuses `onGuiThread`
  marshals from its own worker only. Another instance's off-thread verbs are
  still served.

*Amendment, 2026-09-13 (ANTS-5072):*

- **INV-18** — for a call whose handler ran on the dispatch worker, the reply
  transforms run there too; a bare `ToolHandler` verb runs them on the GUI
  thread. The seam `lastReplyTransformThreadForTest()` is reset before each
  call and compared for equality with the thread the verb recorded, so a
  transform that bypassed `transformReply` reads null and fails. An
  off-thread verb is refused, before it runs, for an argument its
  `tools/list` schema does not declare (ANTS-4659).

*Amendment, 2026-09-13 (ANTS-5090):*

- **INV-14** also holds for the idempotent-read cache: a `dispatch_queue_full`
  refusal of a cached verb is not stored, so the call made after the queue
  drains runs the verb.

*Amendment, 2026-09-13 (ANTS-5104):*

- Calls naming no registered tool share one token-tracker entry, counted as
  failures, so arbitrary names cannot grow the tracker (ANTS-1284 INV-8).
  Driven through the real dispatcher, where the tracked name is chosen.

*Amendment, 2026-11-08 (ANTS-5141):*

- `RemoteControl`'s cached roadmap store, opened on a worker thread, is
  released when that thread finishes, so it is closed on the thread that
  opened it. A store opened on the GUI thread stays cached. Driven with a
  store file under a `QTemporaryDir` and a plain `QThread`.

Numbering follows the parent spec's, so a reader can move between them without
a mapping table.

*Amendment, 2026-12-16 (ANTS-7344):*

- **INV-23** — read-lane verbs run side by side: three calls that each wait
  for all three to start all ran at once. Red with the read lane on one
  thread.
- **INV-25** — a bulk-lane verb replies while a verify-lane verb is still
  running. Red with the two lanes on one thread.

## The red run, and what it measured

Verified by forcing `offThread = false` in
`ClaudeIntegration::registerToolProvider`'s `OffThreadHandler` overload — which is
exactly the pre-change behaviour — rebuilding, and re-running:

```
the verb ran on the GUI thread — dispatch is still synchronous
the GUI thread was not processing events while the verb ran (ticks=1)
[  FAILED  ] McpAsyncDispatch.Inv1EligibleVerbLeavesTheGuiThreadAndItKeepsPainting
```

**`ticks=1` is the reported bug, measured.** A 10 ms heartbeat timer fired
exactly once across a 200 ms verb, because the GUI thread was inside the
handler for all of it. With the fix the same timer fires ~20 times.

**Amendment red run (2026-09-13).** Built against the pre-amendment behaviour:
the global refused flag in `src/guithread.h`, an empty
`routeRunsOnDispatchWorker` set, no reply latch, and `audit_run` unchanged.

```
INV-12: git-state ran inline on the GUI thread: the poster was never called
INV-14: expected an immediate dispatch_queue_full refusal while the worker is
        held; got: {"code":"not_git_repo",...}
INV-15: reply is not latched: a second call reached recordDispatch
INV-17: destroying the second ClaudeIntegration refused the first's marshals;
        got: ...{\"ok\":false,\"code\":\"marshal_refused\"}...
```

INV-17 was run alone. In a full bundle run the old flag is already set by an
earlier test's harness teardown, so its setup step fails first.

## Known limits of this test

- **INV-2 does not discriminate in the red run.** Under synchronous dispatch
  nothing overlaps either, so it passes for the wrong reason. It is kept
  because it guards a *future* change — moving to a thread per call would fail
  it — not because it fails today without the fix.
- **INV-8 and INV-10 of the parent spec are not covered here.** The
  disconnect-mid-verb and queue-cap cases need a client that can abandon a
  request mid-flight and 65 concurrent sockets; the rate limiter also
  interferes with the second. Tracked rather than silently dropped.

## Test

`test_mcp_async_dispatch.cpp`, built into the `test_claude` bundle. Label
`features;fast`. It binds a socket per test in a `QTemporaryDir`, so runs do
not collide and nothing is left behind.

## ANTS-8074 — ping and trailing bytes

A `ping` request is answered with an empty result. Bytes a client sends after
its request line are read and dropped, so the socket buffers none of them.
