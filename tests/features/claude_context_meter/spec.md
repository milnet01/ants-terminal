# Claude context meter (status bar)

The status bar shows how full the focused Claude Code session's context is.
It went blank because the percentage was computed from `usage.input_tokens`
alone: with prompt caching that field is a handful of tokens, so the meter
read 0% and hid itself. It also assumed a 200,000-token window. The user is
partially sighted, so the meter must be large and readable.

## Invariants

- **INV-1** — a transcript's context size is `input_tokens +
  cache_creation_input_tokens + cache_read_input_tokens + output_tokens` of
  the newest event carrying `message.usage`, plus INV-9's estimate. *Test:*
  `Inv1TokensSumAllThreeFields`.
- **INV-2** — the percentage is `min(100, tokens * 100 / window)`, where the
  window is the one Claude Code itself reports for that chat
  (`../claude_context_report/spec.md` INV-5), and INV-3's setting where it has
  reported none. Changing the window recomputes it and emits
  `contextUpdated`. *Test:* `Inv2PercentAgainstWindow`.
- **INV-3** — `claude.context_window_tokens` defaults to 1,000,000 and is
  clamped to [10,000, 10,000,000]. *Test:* `Inv3ConfigDefaultAndClamp`.
- **INV-4** — the hover text names the tokens used, the window and the
  percentage, with thousands separators, and advises `/compact` from 80%.
  When the size includes INV-9's estimate, it says "Estimated".
  *Test:* `Inv4TooltipNamesTheNumbers`.
- **INV-5** — the meter is shown whenever the session has a non-zero token
  count, even when the percentage rounds to 0, and again when the Claude
  status returns from hidden. *Tests:* `Inv5ShownOnTokensNotPercent` (source
  scrape of the `contextUpdated` handler) and `Inv5ShownAgainAfterHidden`
  (source scrape of `apply()`'s visible path).
- **INV-6** — the meter is readable: at least 150×22 px, bold text of at
  least 13 px reading `Context N%`, drawn with a dark outline so it contrasts
  with every fill colour. *Test:* `Inv6ReadableMeter` (source scrape).
- **INV-7** — a `system` / `compact_boundary` event newer than every event
  carrying `message.usage` sets the size to its `compactMetadata.postTokens`;
  a usage event after it wins again. *Test:*
  `Inv7CompactBoundaryIsTheNewestReading`. (ANTS-5631)
- **INV-8** — when the focused shell's Claude process exits or is replaced
  by another, the reading is cleared and `contextUpdated(0)` is emitted, so
  the meter hides until the new session reports a size. *Tests:*
  `Inv8ClearContextReadingHidesTheMeter` and
  `Inv8PollClearsOnExitAndOnNewProcess` (source scrape of
  `pollClaudeProcess`). (ANTS-5683)
- **INV-9** — each `user` record after that newest usage event adds its
  text bytes / 4: a typed prompt, text blocks and `tool_result` content.
  Images and the record's other fields, such as `toolUseResult`, are not
  counted. The next usage event replaces the estimate. A compact boundary's
  `postTokens` gets no estimate. *Test:*
  `Inv9EstimatesRecordsAfterTheLastReply`. (ANTS-5682)
- **INV-10** — INV-1's newest usage event is found however much non-usage
  data follows it, up to the transcript record cap. *Test:*
  `Inv10UsageFoundPastTrailingMetadata`. (ANTS-5731)
- **INV-11** — `ClaudeTabTracker` keeps each tracked shell's latest
  reading (tokens, and whether it is estimated) from its own transcript
  parses. A parse that finds no usage keeps the previous reading. The
  reading is cleared when that shell's Claude exits. *Tests:*
  `Inv11TrackerKeepsEachShellsReading` and `Inv11TrackerClearsOnExit`
  (source scrape of `detectClaudeChild`, which walks `/proc`). (ANTS-5747)
- **INV-12** — `ClaudeIntegration::seedContextReading` sets the reading
  and emits `contextUpdated` with its percentage. A seed of zero or less
  changes nothing. *Test:* `Inv12SeedSetsTheReading`. (ANTS-5747)
- **INV-13** — on a tab switch, when the focused tab's Claude has no
  reading of its own after `setShellPid`, the status bar is seeded from
  the tracker, so the meter shows at once. *Test:*
  `Inv13TabSwitchSeedsFromTheTracker` (source scrape of
  `refreshStatusBarForActiveTab`). (ANTS-5747)
- **INV-14** — after `/clear`, the focused tab's reading comes from the new
  session's transcript. `pollClaudeProcess` follows the session id in
  `~/.claude/sessions/<pid>.json` under an unchanged Claude PID, clears the
  old reading and rebinds. *Test:* `Inv14MeterFollowsTheSessionAfterClear`,
  staged with a real child process named `claude`; seen failing with the old
  reading before the fix. (ANTS-6751)

## Reload

The setting is on Settings' General tab. Apply and an external
`config.json` edit both call `ClaudeStatusBarController::refreshCacheChip`, so
the meter updates with no relaunch. The meter code itself ships in the
terminal binary, so it first appears after the next relaunch.

## Build

Compiled into `test_claude`.
