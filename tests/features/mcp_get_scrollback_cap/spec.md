# Feature spec: ANTS-5219 — `get_scrollback` caps its lines and says when it cut

The contract is `docs/specs/ANTS-5219-scrollback-line-cap.md`. This test locks
its invariants; the numbering below is that spec's.

## Invariants under test

- **INV-1** — `RemoteControl::capScrollbackRequest` clamps a request to
  `[1, kGetTextMaxLines]`, returns the fallback unclamped for a value <= 0,
  and reports `max(0, min(requested, available) - lines)` as `linesCapped`.
  A table of requested, available and fallback values.
INV-2 to INV-4 drive `scrollbackreply::build`, which builds the reply from
the text the provider read (ANTS-7332).

- **INV-2** — the plain reply starts with `<capped at L of R requested lines>`
  when `linesCapped > 0`, and carries no marker otherwise.
- **INV-3** — the provider reads the tab once, and both its reply paths go
  through `scrollbackreply::build` (source scrape). That reply is trimmed to
  `kGetTextDefaultBytesCap`, keeping the tail, after `redactForClaude`
  (ANTS-5169): a text 10 bytes over the cap whose one token redacts shorter is
  not trimmed.
- **INV-4** — the `since_cursor` envelope sets `truncated`, `lines_dropped` and
  `bytes_dropped` for a capped read, and its `content` carries no cap marker.
- **INV-5** — `RemoteControl::cmdGetText` reads its line cap from
  `kGetTextMaxLines`, with no literal of its own. Source scrape.
- **INV-6** — a cut inside one long line falls between characters (ANTS-8080).

## Regression

- **ANTS-5819** — `since_cursor` replies `cursor_stale:true` when more lines
  were pushed since the cursor than the scrollback now holds, as after a
  reset. Source scrape.

## Red proof

Against the unfixed tree, INV-1 fails on a test-first stub of
`capScrollbackRequest` that applies no cap, and INV-2 to INV-5 failed on the
scrapes. INV-3's order check fails when `build` trims before it redacts
(ANTS-7332).
