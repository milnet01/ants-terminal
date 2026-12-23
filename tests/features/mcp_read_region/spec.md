# Feature test — `read_region` MCP tool (ANTS-2021)

Behavioural invariants drive the pure `ReadRegion::extract` helper; wiring
invariants source-scrape the registration sites. Full design contract:
[`docs/specs/ANTS-2021-read-region-mcp-tool-read.md`](../../../docs/specs/ANTS-2021-read-region-mcp-tool-read.md).

| # | Test | Asserts |
|---|------|---------|
| W1 | `WiringContract` | `cmdReadRegion` declared + calls `ReadRegion::extract` + `validatePath`; `read_region` registered in claudeintegration (schema + `C::Required` contract + `isEtagSupportedTool`); present in mcpprojection's compaction table; `registerToolProvider("read_region"` in mainwindow. |
| B1 | `LineRange` (INV-1) | line mode returns exactly `[start,end]` in order; `end` clamps to EOF; effective range echoed. |
| B2 | `PastEof` (INV-1) | `start_line` past EOF → `ok:true`, `lines:[]`. |
| B3 | `SymbolBody` (INV-2) | symbol mode resolves a leaf function's body `[line, nextLine)` (`nextLine` is the line of the next outline symbol, in `resolveSymbol`, `src/readregion.cpp`); echoes `symbol`. |
| B4 | `SymbolNotFound` (INV-2) | unknown symbol → `code:"symbol_not_found"`. |
| B5 | `SelectorExclusivity` (INV-3) | neither / both selectors → `bad_args`; `start<1` / `end<start` → `bad_args`. |
| B6 | `ByteCapHead` (INV-8) | small `max_bytes` keeps the head, stops early, sets `truncated`, effective `end_line` < requested; over-ceiling sets `bytes_cap_clamped`. |
| B7 | `Ants4700PerLineClipMakesRoomForMoreLines` | `max_line_bytes` clips each line BEFORE the byte cap is charged, so the same `max_bytes` reaches strictly MORE lines than without it — the assertion is against the unclipped call's own `returned`, because a clip that only shortened what already fitted would satisfy a fixed number. Echoes `max_line_bytes` / `lines_clipped`; the marker is U+2026, as `max_match_bytes` emits it; a line that already fitted is untouched. |
| B8 | `Ants4700ClampsAndReportsTheLineCap` | An out-of-range `max_line_bytes` is clamped to [50, 10000] and says so via `line_cap_clamped`. A guard on the echoed contract rather than a red-to-green case: it passes with the clip disabled, because clamping is plumbing. It also asserts clamping does not INVENT clipping (`lines_clipped: 0` on short lines). |
| B9 | `Ants5281SectionTailNeedsNoLineNumbers` | `tail_lines:N` with `section` returns the section's last N lines, stopping at the section's end. Above the section's size it returns the whole section. Without `section` it refuses `bad_args`. `section_end_line` appears when `tail_lines` is set or a section read is truncated. |

| B10 | `Ants6502PeakMemoryStaysBounded` (INV-9) | On a file ending in one 32 MiB line, line-range, symbol and section reads each raise the process's peak memory by at most 16 MiB, and say `truncated`. Measured in a forked child; skipped under ASan, whose quarantine keeps freed blocks resident. |
| B11 | `Ants6642RedactsSecretsWhenAsked` (INV-10) | With `redactSecrets` on, a token is blanked, every line of a private-key block reads `[REDACTED:private_key]` (a region starting inside the block too), the line count is unchanged, and `redacted` counts what was hidden. Off, the lines are verbatim with no `redacted`. `cmdReadRegion` sets the switch from `claude.mcp_redact_secrets`. |
| B12 | `Ants7017KeyMarkerPastTheCutStillBlanks` (INV-10) | With `redactSecrets` on and `max_bytes` 200, a BEGIN marker past a long line's read cut (straddling the kept head, or in a skipped piece) still blanks the block's later lines, whether the region starts on that line or after it. A token the old `max_bytes` + 1 cut split leaves no `ghp_` head behind the clip. |
| B13 | `Ants7125LongSecretPastTheLookAheadStillBlanks` (INV-10) | With `redactSecrets` on and `max_bytes` 200, a URL password whose `@` lies past the 4 KiB look-ahead shows none of itself in the clip, and a BEGIN marker longer than the 128-byte carry, split across the read's pieces (also across three), still blanks the block's later lines. |
| B14 | `Ants7135LongJwtPastTheLookAheadStillBlanks` (INV-10) | With `redactSecrets` on and `max_bytes` 200, a jwt that starts before the clip and whose kept bytes end in its header, its payload, or the first bytes of its signature reads `[REDACTED:jwt]` from its header on, and counts once in `redacted`. |
| B22 | `Ants7149LineOfOpenJwtHeadersScansFast` (INV-10) | With `redactSecrets` on, a cut line opening with a 256 KiB run of jwt headers that never complete is read in under 5 s, the run comes back verbatim, and a whole jwt after it still reads `[REDACTED:jwt]`. |
| B15 | `Ants7137LinePackedWithKeyMarkersStaysBounded` (INV-9, INV-10) | With `redactSecrets` on and `max_bytes` 200, a cut line packed with alternating END/BEGIN markers keeps an open block open when it ends in BEGIN, and leaves the next line verbatim outside a block when it ends in END. A 32 MiB such line raises peak memory by at most 16 MiB (forked child; skipped under ASan). |
| B16 | `Ants7138MarkerInInlineCodeIsProse` (INV-10) | With `redactSecrets` on, a key-block marker inside a markdown inline code span (an odd number of backticks before it on the line and one after it) is prose: a quoted BEGIN opens no block, so it and the lines after it read verbatim, and a quoted END inside a real block does not close it. A marker with a backtick only before it still opens a block. |
| B17 | `Ants7146LastKeyMarkerDecidesTheBlock` (INV-10) | With `redactSecrets` on and `max_bytes` 200, a line's last key-block marker decides whether a block is open after it: outside a block, a BEGIN..END..BEGIN line opens one, so the body after it is blanked; inside, an END..BEGIN..END line closes it, so the next line reads verbatim. Both on a short line and on a cut line whose markers straddle the kept head or sit in a drained piece. |
| B19 | `Ants7443CmakeFunctionEndsAtEndfunction` (INV-2) | A CMake function's body ends at its `endfunction()`, as `FileOutline::bodyEndFor` tells `function_sizes` too: a `${ARGN}` in the body (balanced braces) does not end it early, and the next outline symbol does not stretch it. |
| B20 | `Ants7147QuotedMarkerOnACutLineIsProse` (INV-10) | With `redactSecrets` on and `max_bytes` 200, B16 holds on a cut line too: a quoted marker that straddles the kept head or sits in a drained piece neither opens nor closes a block, and a marker with a backtick only before it still opens one. |
| B18 | `Ants7124RedactedCutLineSaysTruncated` (INV-8, INV-10) | With `redactSecrets` on and `max_bytes` 200, a line cut at read time whose redaction shrinks it under the cap is emitted with `truncated` set: the text past the cut was never read. |
| B21 | `Ants5991RawStringSpanningLinesIsLiteral` (INV-2) | Braces inside a C++ raw string that spans lines are literal: the symbol's body ends at its own closing brace, not in a later function. |

INV-4 (path validation), INV-5 (caller_cwd Required), INV-6 (ETag), INV-7
(fields projection) are covered by the W1 source-scrape
(registration-presence) — the pure helper emits no path/etag itself.

Label: `features;fast`. Verify each fails against pre-implementation source.
