# ANTS-5144 — one socket listener per path, shared by every window

The contract is `docs/specs/ANTS-5144-shared-socket-listener.md`. This test
locks its INV-1 to INV-7. INV-8 is the two existing tests that spec names.

## How it runs

Bare `ClaudeIntegration` and `RemoteControl` instances bind sockets inside a
`QTemporaryDir`, as `tests/features/mcp_async_dispatch/` does. Real clients
connect over those sockets. INV-7 is a source scrape.

## Tests

- `Inv1SecondOwnerBindsNothing` — the socket file's inode survives a second
  start on the same path, and `initialize` still gets a reply.
- `Inv2ServerOutlivesAnyOneOwner` — destroying the first owner, or the newest,
  leaves the path answering.
- `Inv3LivePathIsNeverUnlinked` — `RemoteControl::start` refuses a path a
  plain server accepts on, and replaces a socket file nobody accepts on.
- `Inv4ConnectionServedByMostRecentlyActivatedVisibleOwner` — each owner
  registers one verb name returning its own label; activation order,
  visibility and a newly attached owner decide which label comes back.
- `Inv5HookEventReachesOneOwner` — `hookEventsProcessedForTest()` rises on the
  owner whose session probe claims the event, else on the last activated.
- `Inv6DestroyingAnOwnerClosesItsConnections` — the socket serving a deferred
  verb is a direct child of its owner, and destroying the owner deletes it and
  disconnects the client.
- `Inv7AcceptChecksStayInTheHandlers` — an `ants::admitSameUserPeer` call
  (comments stripped; it calls `mcpd::peerUidIs`) and the 5 s idle timer precede `readyRead` in each handler; the `attach` calls serve through those
  handlers; the hub pulls a connection only to close it.

## ANTS-7344 — hook events are decoded off the GUI thread

`LocalSocketHub::decodeAndDeliverHookEvent` decodes each hook event on one
thread for the whole process, then delivers it on the GUI thread, so a
256 KiB event does not hold up drawing. One thread keeps the order the
connections closed in, whichever window served each one. *Test:*
`SharedSocketListener.Ants7344HookEventsDecodeOffTheGuiThreadInOrder` sends a
200 KiB event, then, once its decode has started, a small one. It asserts
both reach the owner in that order and that the decode ran off the GUI
thread.

## ANTS-4457 — a lost hook event is logged

A hook server that cannot start always logs a line naming why. With Claude
logging on, an event over the size cap and one that is not a JSON object each
log a line with the byte count, never the event's text. With network logging
on, a connection refused at the live-connection cap logs one too. A connection
that sends nothing logs nothing. *Test:*
`SharedSocketListener.Ants4457HookFailuresAreLogged`.

## ANTS-5138 — the client waits for a slow first byte

`RemoteControl::runClient` waits for the first byte of a reply for up to its
overall read deadline, then keeps the 2 s wait between later chunks. A server
that answers later than the chunk wait is read, and the client exits 0. A reply
that starts and then stalls is not printed, and the client exits 1. The tests
lower the chunk wait to 100 ms. *Tests:*
`SharedSocketListener.Ants5138SlowFirstByteIsStillReceived` and
`Ants5138StalledReplyExitsNonZero`.

## ANTS-8074 — one turn to listen, and large replies

`LocalSocketHub::acquire` holds `<path>.lock` from its probe to its listen.
`runClient` prints a reply over 1 MiB; its cap is 8 MiB.

## ANTS-8080 — a busy server and a cut reply

`LocalSocketHub::acquire` takes a path only when a connection to it is refused.
A server too busy to accept in time keeps its socket. `runClient` exits 1 on a
reply that is not a JSON object, and 2 only on a refusal the server sent.

## ANTS-8092 — the client outwaits a slow verb

`runClient` waits longer for a reply to start than the 30 s a search may be
given. Once it has started, the overall 10 s limit counts from there. *Test:*
`Ants8092ClientOutwaitsTheLongestSearch`.
