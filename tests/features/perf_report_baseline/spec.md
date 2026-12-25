# A saved perf baseline dates every row truthfully (ANTS-7806)

`tools/perf-report.sh --save-baseline` writes the numbers later runs are
compared with, under a header naming the date and commit they were measured at.

## Invariants

**INV-1 — a save that measured every row dates the header.** No row carries a
date of its own.

**INV-2 — a save that keeps old rows keeps the old header.** Under `-R`, the
header's date and commit stay, the kept rows are unchanged, and each row the
run measured carries its own date and commit in two more columns.

**INV-3 — an option missing its value is a setup problem.** It exits 2.

**INV-4 — `--json` reports what the table does.** It exits 1 on a regression,
and its `skipped` list names each benchmark that was not built.

**INV-5 — one machine per baseline (ANTS-8094).** A save that would keep rows
from a baseline measured on another machine exits 2 and leaves the file alone.

*Test:* `test_perf_report_baseline.sh`, ctest `perf_report_baseline`: a fake
benchmark in a scratch build tree, and a scratch baseline.
