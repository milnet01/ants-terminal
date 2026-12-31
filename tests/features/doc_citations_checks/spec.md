# DocCitationsChecks

- INV-1 Expectations search the whole cited range, independently of anchors and paging. Unmatched lines are explicit.
- INV-2 Malformed or excessive expectations and directory expectations refuse with bad_args.
- INV-3 Directory counts cover the walk even when the stale list is full. Rows never include source text.
- INV-4 Skipped documents have paths and reasons. The list has its own cap and the count covers all skips.
