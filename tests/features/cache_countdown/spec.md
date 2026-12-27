# Cache countdown (status bar)

Claude Code keeps the text of a chat in a cache for an hour on a
subscription, or five minutes on an API key. After that, the next message
rereads the whole chat at full price. A pill on the status bar shows how long
the focused session's cache stays warm (ANTS-7206).

`ClaudeRequestTracker` (`src/clauderequests.h`) reads the requests from the
session's transcript; the pill only does the arithmetic.

## Invariants

- **INV-1** — a reply's records share a `message.id` and make one request.
  An `assistant` record whose input figures are all zero is no request:
  Claude Code writes those itself. *Test:* `Inv1OneRequestPerReply`.
- **INV-2** — a request starts when the `api-request` record before it was
  written. Without one, or with one dated after the reply, it starts at the
  reply's own time. *Test:* `Inv2StartsWhenItWasSent`.
- **INV-3** — the cache lasts one hour after a request that wrote one-hour
  entries, and five minutes after one that wrote any five-minute entry. A
  request that only read keeps the lifetime of the newest write. With no
  write seen yet, `promptCacheRequested` decides: `1h` is an hour, anything
  else five minutes. *Test:* `Inv3LifetimeFollowsTheWrites`.
- **INV-4** — the countdown runs from the newest request that read or wrote
  the cache. After a `compact_boundary` record there is none until the next
  request: the cache holds the chat as it was before. *Test:* `Inv4CountsFromTheNewestCachedRequest`.
- **INV-5** — the pill reads `Cache N min` in whole minutes left,
  `Cache <1 min` in the last minute, and `Cache cold` from the moment the
  lifetime is over. *Test:* `Inv5TextAtTheEdges`.
- **INV-6** — the hover text gives the time the cache goes, or went, cold,
  with the date when that is another day. It gives the share INV-4's request
  got from the cache, and its three token counts.
  *Test:* `Inv6TooltipNamesTheSplit`.
- **INV-7** — the pill shows for a focused pane whose Claude has made a
  request, each pane its own, and hides for a pane with no Claude. *Test:*
  `Inv7ShownForTheFocusedClaude`, on a real controller.
- **INV-8** — `MainWindow` refreshes the pill on the status timer, after
  `followFocusedPane`, and in both branches of `refreshStatusBarForActiveTab`. *Test:*
  `Inv8RefreshedOnTickAndTabSwitch` (source scrape).
- **INV-9** — a shown pill follows the clock with no help from `MainWindow`,
  which stops its status timer while the window is inactive. *Test:*
  `Inv7ShownForTheFocusedClaude`, whose second Claude pane goes cold with no
  refresh call.

Its place in the bar and its fixed width are
`tests/features/status_bar_fixed_slots/` INV-3, INV-6 and INV-9. Sharing the
transcript walk is `tests/features/claude_transcript_incremental_parse/`
INV-12.

## Reload

The terminal draws the pill, so it first appears after a relaunch. It has no
process or thread of its own, so it has no stop or start control.
