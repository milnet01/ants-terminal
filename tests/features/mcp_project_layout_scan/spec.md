# mcp_project_layout_scan — feature contract

Pure-function tests for the ANTS-1430 `project_layout` scan helper
on `ProjectLayoutEngine`. See `docs/specs/ANTS-1430-session-memory-project-layout-scan.md` for the
full design + rationale; this is the test-side mirror.

## What this test guards

The `ProjectLayoutEngine` surface:

- **INV-1 / First call scans.** Calling `scanLayout(emptyDir)`
  returns an envelope with `roadmap.path` empty and the optional
  fields empty; `probedPaths` enumerates every well-known path
  the scanner statted.
- **INV-2 / Populated project.** Calling `scanLayout(dir)` on a
  project with ROADMAP.md, CHANGELOG.md, `docs/specs`,
  `docs/standards`, `docs/decisions`, `packaging/*.metainfo.xml`,
  and `.roadmap-counter` finds them all and reports them
  correctly. Format detection on ROADMAP.md returns `"ants-v1"`
  when the marker is present, `"github-task-list"` when GFM
  bullets are detected, `"unknown"` otherwise.
- **INV-3 / mtime invalidation.** `isStale(cached,
  scannedAtMs + 1000)` is false when nothing changed; advancing
  any probed path's mtime makes it true.
- **INV-3b / Deletion invalidation (ANTS-6629).** Deleting a file the
  scan found makes `isStale` true, so `roadmap_found:true` does not
  outlive the file until TTL.
- **INV-3c / Declared roadmap invalidation (ANTS-6987).** A roadmap
  declared in `.ants/project.json` is in `probedPaths`, so editing it
  makes `isStale` true before TTL. Red before ANTS-6987, which probed
  only the heuristic candidates.
- **INV-3d / Declared changelog invalidation (ANTS-7049).** A declared
  changelog is in `probedPaths`, so editing it makes `isStale` true.
- **INV-3e / Settings invalidation (ANTS-7049).** `.ants/project.json`
  is in `probedPaths`, so editing it makes `isStale` true.
- **INV-3f / Declared specs_dir invalidation (ANTS-7289).** A
  `specs_dir` that `ProjectSettings::specsDirOf` accepts is in
  `probedPaths` and `discovered`, so removing the folder makes
  `isStale` true.
- **INV-3g / A changelog is a file (ANTS-7289).** A folder named
  `CHANGELOG.md` is skipped, as a declared changelog that is a folder is.
- **INV-4 / TTL invalidation.** `isStale(cached,
  scannedAtMs + (ttl_days + 1) * 86400000)` is true regardless
  of mtime state.
- **INV-5 / Envelope schema stable.** The JSON envelope carries
  exactly the documented field set with snake_case keys.
- **INV-6 / Round-trip fidelity.**
  `fromJson(toJson(env))` reproduces the envelope's data.
- **INV-7 / The envelope fits the cache (ANTS-5106).** A standards
  dir or `docs/*STANDARD*.md` fallback too large for
  `kMaxStandardsFilesBytes` still yields an envelope within
  `SessionMemoryEngine::kMaxValueBytes`. `standards_files` keeps a
  sorted prefix, and `toJson` adds `standards_files_truncated:true`
  and `standards_files_total`, which survive `fromJson`. A list
  that was not cut carries neither key.

- **INV-8 / One roadmap folder list (ANTS-7271).** `scanLayout` finds a
  roadmap in `docs/` and `.github/`, the folders the roadmap verbs
  probe; both read the same exported `kRoadmapCandidates`.
- **INV-9 / Clock and settings (ANTS-8094).** A cached scan is stale when the
  clock reads earlier than the scan, or when the `.ants/project.json` it read
  is gone.

## Bundle

`test_audit` — engine-style pure-function test, same family as
`test_session_memory_engine` and `test_token_usage_engine`.
