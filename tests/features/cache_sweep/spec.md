# cache_sweep — old cache files are removed

Contract for ANTS-5635. `src/cachesweep.h`; keying and what each cache holds:
[`docs/standards/mcp-caches.md`](../../../docs/standards/mcp-caches.md).

- **INV-1** — `CacheSweep::sweepDerivedProjectCaches()` removes a
  `codebase-index`, `docs-index` or `ci-report` JSON file last written more than
  30 days ago, and a temporary beside it. A newer one stays, as does a
  `.json.lock` of any age.
- **INV-2** — it leaves `mcp-state` alone at any age: `session_memory` keeps
  notes there that nothing can rebuild.

Both in `test_cache_sweep.cpp`, with `XDG_CACHE_HOME` in the case's own folder.
