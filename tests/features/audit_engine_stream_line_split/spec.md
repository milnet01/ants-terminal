# Audit-engine streaming line-split

See [`docs/specs/ANTS-1339-auditengine-applyfilter-streaming-line.md`](../../../docs/specs/ANTS-1339-auditengine-applyfilter-streaming-line.md).

## Invariants

- **INV-1** `src/auditengine.cpp` does NOT contain `raw.split('\n'`
  inside the `applyFilter` body — the streaming walk replaces it.
- **INV-2** `AuditEngine::applyFilter` against 100 short lines with
  `maxLines=10` returns 10 lines and honours `dropIfContains` +
  `keepOnlyIfContains`.
- **INV-3** Throughput: 5-line bail on a 1 MiB synthetic input
  takes under a tenth of the time of the same input uncapped, and
  under 2000 ms. An up-front split would cost the capped call about as
  much as the whole walk.
- **INV-4** Tail handling: input without trailing `\n` yields the
  final line as a kept candidate.
- **INV-5** Empty input → `{ "", 0 }`.
