# Cache countdown (status bar)

Claude Code keeps the text of a chat in a cache for an hour on a
subscription, or five minutes on an API key. After that, the next message
rereads the whole chat at full price. A pill on the status bar shows how long
the focused session's cache stays warm (ANTS-7206).

`ClaudeRequestTracker` (`src/clauderequests.h`) reads the requests from the
session's transcript; the pill only does the arithmetic. The same requests
give the pill's table of turns and the compaction count on the context gauge,
worded by `src/claudecachereport.h`.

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
- **INV-10** (ANTS-7226) — a request missed the cache when it read back less
  than half of what the request before it had read and written, and that was
  at least 10,000 tokens. The cause is the first that applies: the chat had
  been compacted, the model changed, the cache had gone cold, or the start of
  the chat changed. The hover text names the cause for the newest turn.
  *Test:* `Inv10NamesWhyARequestMissed`.
- **INV-11** (ANTS-7227) — a turn is every request up to a `turn_duration`
  record or the next prompt: an interrupted turn has no such record. A click on the pill shows a table of the newest twenty, newest
  first: requests, tokens read, written and not cached, the share from the
  cache (coloured at 80% and 40%), and the cause of a miss. A time on another day
  carries its date. *Test:* `Inv11AddsUpEachTurn`, `Inv11APromptStartsATurn`,
  `Inv11TimesOnAnotherDayCarryTheDate`; `Inv7ShownForTheFocusedClaude` for the pill.
- **INV-12** (ANTS-7217) — the context gauge shows the number of
  `compact_boundary` records as `Context 43% · 2×`, and nothing extra for
  none. Its hover text says it in words, with "at least" where the transcript
  is longer than the part read. *Test:* `Inv12CountsCompactions`;
  `Inv7ShownForTheFocusedClaude` for the gauge.
- **INV-13** (ANTS-7228) — Claude Code may compact an idle chat by itself. The
  hover text says when for a finished turn whose last request was 200,000
  tokens or more with a one-hour cache: 54 minutes after the request. It says
  nothing where Claude Code's settings turn compaction off, or a minute after
  that time.
  Once it has happened, the pill reads `Compacted` until the next request.
  *Test:* `Inv13SaysWhenAnIdleChatMayBeCompacted`,
  `Inv13FollowsClaudeCodesSettings`; `Inv7ShownForTheFocusedClaude` for the
  pill.

INV-13's figures are measured, not documented by Claude Code; the header says
how. "May" stays in the text because some chats that fit are left alone.

Its place in the bar and its fixed width are
`tests/features/status_bar_fixed_slots/` INV-3, INV-6 and INV-9. Sharing the
transcript walk is `tests/features/claude_transcript_incremental_parse/`
INV-12.

## Reload

The terminal draws the pill and the gauge, so a change to either needs a
relaunch. Neither has a process or thread of its own, so there is no stop or
start control.
