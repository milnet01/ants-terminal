# Feature: `project_query` — sandboxed server-side query verb (ANTS-2093)

Design spec: `docs/specs/ANTS-2093-sandboxed-server-side-query-verb.md`. This is the feature-conformance
contract; the C++ test drives `LuaEngine::runQuery` /
`LuaEngine::projectQueryVerb` directly against `QTemporaryDir` fixtures and
source-scrapes the wiring.

## Invariants

- **INV-1 (no write surface)** — A query VM exposes only
  `project.read`/`list`/`root` + the read-only stdlib. `ants`, `os`, `io`,
  `require` are all absent (index to `nil`). *Tested:* a snippet returning
  `type(ants)`/`type(os)`/`type(io)`/`type(require)` yields `"nil"`; a
  snippet that calls `os.execute(...)` raises → `query_error`. The keys of
  `project` are exactly `list`, `read` and `root`, so it holds no write
  callback.
- **INV-2 (FS confinement)** — `../../` traversal, an absolute out-of-root
  path, and an in-root symlink whose target escapes each raise
  (`query_error`); an in-root read succeeds.
- **INV-4 (budget)** — `while true do end` → `query_timeout`; an
  allocator-buster → `query_oom` (the refusal, not a nil/partial result).
- **INV-5 (no state bleed)** — call A sets `_G.x`; call B sees `x == nil`
  (fresh `lua_State` per call).
- **INV-6 (marshalling)** — one case per §2.4 row: nil→null, bool, integer,
  float, string, array-like table→array, string-keyed table→object, nested
  ok at 32 levels, a 33-level table → `query_error`, a circular table
  (`t.self=t`) → `query_error`, invalid UTF-8 → `query_error`, a
  function return → `query_error`.
- **INV-7 (output cap + list determinism)** — a result over the cap →
  `result_too_large` with no `result`; two `project.list` calls return
  byte-identical arrays.
- **INV-8 (refusal codes)** — `query_disabled` when the feature gate is off
  (checked before arg validation); `missing_field` when `code` is absent.
- **INV-9 (offload composition)** — `project_query` is in
  `isOffloadEligible` (source-scrape for the literal).
- **INV-10** (marshal budget, ANTS-5069) — The §2.4 marshal charges each
  value's approximate serialised size against `resultCapBytes` as it walks
  the return value, and refuses with `result_too_large` as soon as the
  budget is spent. `marshalNodes` therefore stays bounded by the budget no
  matter how many paths a shared table has — a table referencing the same
  sub-table down every branch has few *distinct* values but many *paths*,
  and counting paths rather than distinct values is what let a small
  snippet exhaust memory before the byte-size check ever ran. *Tested:* a
  table sharing one sub-table down both branches at every level (so the
  full walk has far more paths than the VM holds distinct tables) refuses
  `result_too_large` with `marshalNodes` bounded to a small multiple of the
  cap; a flat array with no sharing at all, whose serialised size alone
  exceeds the cap, refuses the same way with `marshalNodes` bounded the
  same way; a result under the cap still succeeds, matches its expected
  JSON, and visits exactly as many values as it contains; a circular table
  (`t.self=t`) still refuses via the depth bound (INV-6), unaffected by the
  budget change. The walk also has a deadline just past the query's timeout
  (ANTS-8081): an emptied table costs two bytes and a walk over every slot it
  ever had. Past it the query refuses `query_timeout`
  (`MarshalOfEmptiedTablesHasADeadline`).
- **INV-11 (ANTS-5070, oversize read)** — `project.read` of a file larger
  than the memory the VM has left is refused, not allocated in full first;
  the refusal names the size limit rather than surfacing Lua's own bare
  out-of-memory wording. Repeating a refused read inside `pcall` in a loop
  leaks nothing (LeakSanitizer; `build-asan` only — a Release run can pass
  either way regardless of the fix). *Tested:* a sparse file well past the
  VM's memory cap refuses in `project.read`'s own message convention
  (naming the file, the way every other refusal in that function does),
  called both directly and repeatedly under `pcall`; a small file with an
  embedded NUL byte still round-trips exactly (guard).
- **INV-12 (ANTS-5070, list under pressure)** — `project.list` building
  its result table while the VM is near its memory budget ends in an
  ordinary refusal, not a crash, whatever point in the table build the
  budget runs out at. Repeating the refusal inside `pcall` in a loop leaks
  nothing (LeakSanitizer; `build-asan` only). *Tested:* a snippet claims
  most of the VM's budget first, then calls `project.list` on a tree with
  enough entries that the table build can't fit in what's left, called
  both directly and repeatedly under `pcall`; INV-7's existing determinism
  check already guards ordinary listing, unaffected by this change.

- **INV-13 (ANTS-8075)** — every access to the detached-worker list holds its
  mutex, since each window's dispatch worker calls `runQueryThreaded`.
  *Tested:* source check `Ants8075ZombieListIsLocked`.

## Wiring (source-scrape — the verb glue isn't unit-testable standalone)

- `mainwindow.cpp` registers `project_query` (Required contract) under
  `#ifdef ANTS_LUA_PLUGINS`.
- `claudeintegration.cpp` registers the Required `CallerCwdContract` and
  lists the verb in the catalogue under `ANTS_LUA_PLUGINS`.
- `config.cpp` exposes `claudeMcpProjectQueryEnabled` (default true).

## Out of scope here

The pure-C-spin **detach** (worker held as a zombie, GUI resumes within
budget + grace) is an integration/manual check per the spec — the unit path
drives `runQuery` synchronously off the dispatch thread, and `query_timeout`
via the wall-clock hook is the deterministic unit proxy.
