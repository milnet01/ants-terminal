# Last-reply summary (status bar)

After Claude finishes a reply, a pill on the status bar sums it up in one
line: `2m 14s · 3 files · 1 error · $0.42` (ANTS-7216). Hovering, or clicking
for a window, gives the same in words and names the files.

`ClaudeRequestTracker` (`src/clauderequests.h`) reads the figures from the
session's transcript; `src/claudereply.h` adds them up and words them.

## Invariants

- **INV-1** — the pill describes the newest turn that has a `turn_duration`
  record, whose `durationMs` is the time taken. It covers every request sent in
  that time, back to the last turn that ended. While Claude works on the next
  reply the pill keeps the last one. A `turn_duration` of a turn that made no
  request changes nothing. *Test:*
  `Inv1AddsUpTheNewestFinishedTurn`, `Inv1CoversTheTimeTaken`.
- **INV-2** — a file counts once however often it was edited: the
  `filePath` of a tool result that has a `structuredPatch`, which Edit and
  Write give. An error is a tool result marked `is_error`. *Test:*
  `Inv1AddsUpTheNewestFinishedTurn`, `Inv2ResultsBetweenPartsOfOneReplyCount`.
- **INV-3** — the cost is the sum of `SessionCost::requestCost` over the
  turn's requests, at `model-prices.json`, without helper agents. Where one
  request cannot be priced, no cost is shown and the hover text says so. It
  also says that helper agents and files a shell command changed are not
  counted, and when the start of the reply may lie before the part read. The
  price file is read again for each turn. *Test:* `Inv3CostNeedsAPriceForEveryRequest`.
- **INV-4** — the line leaves out what is zero or unknown, and a turn with
  nothing to say shows no pill. *Test:* `Inv4LeavesOutWhatIsZero`.
- **INV-5** — the hover text names at most twenty files, without the
  project's own folder, and says how many more there are. *Test:*
  `Inv5NamesTheFiles`.
- **INV-6** — the pill shows for a focused pane whose Claude has finished a
  reply and hides for a pane with no Claude. *Test:*
  `CacheCountdown.Inv7ShownForTheFocusedClaude`, on a real controller.

Its place, first and fitting its text, is
`tests/features/status_bar_fixed_slots/` INV-6.

## Reload

The terminal draws the pill, so it first appears after a relaunch. It has no
process or thread of its own, so it has no stop or start control. New prices
need no relaunch.
