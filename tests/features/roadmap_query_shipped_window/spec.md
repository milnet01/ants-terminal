# roadmap_query shipped_since / shipped_until (ANTS-4715)

`shipped_since` (inclusive) and `shipped_until` (exclusive) narrow the bullet
list to items whose ship date falls in the window, so two adjacent windows
tile. The reply carries the store's own count as `shipped_in_window`.

A combination whose branch would ignore the window (`id`, `version`) is
refused `bad_mode_combo`, and a date that does not parse is refused
`bad_args`.

*Test:* `RoadmapQueryShippedWindow.Ants4715ShippedWindowNarrowsTheListPath`.
