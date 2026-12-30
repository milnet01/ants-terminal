# Feature: an item's priority

Test contract for ANTS-8039. `roadmap-format.md` § 3.5.2 says what the bands
mean, and `roadmap-data-model.md` § 7.5 where the store keeps the value.

## Invariants under test

`test_roadmap_priority.cpp` drives the verbs on a project edited as a file and
on one the store serves. `test_priority_line.cpp` drives the parser.

- **INV-1** — `append` with `priority`, and optionally `priority_reason`, writes
  one `Priority:` line after `Source:`. A line of that shape in the given body is
  taken out. `roadmap_query` returns both on the full row, and neither key on an
  item without one.
- **INV-2** — a value that is not a whole number from 1 to 5, a reason with no
  priority, and a reason that would not read back refuse `bad_args` and write
  nothing. A reason over its cap refuses `too_large`.
- **INV-3** — in `append_batch` a bullet with neither argument takes the call's
  pair. A bullet with a bad value lands in `skipped[]` alone.
- **INV-4** — `amend_field` `priority` sets, replaces and clears (`null`) the
  value and takes the body's own line out. No reason given drops the old one. The
  reply names the old and new values. A number for any other field refuses.
- **INV-5** — `amend_field_batch` does the same beside other fields.
- **INV-6** — the `priority` filter takes a number or an array, in `bullets` and
  `headline_only` modes, beside other filters. A filter holding 3 also returns
  items with no priority. Any other value refuses `bad_args`.
- **INV-7** — an import fills the column from a line in the trailing trailer run.
  Importing the store's own render changes nothing, an edited line updates the
  column, and a missing line leaves it alone.
- **INV-8** — a line a stored item holds in its body stays there, through imports
  and renders.
- **INV-9** — a body edit that declares a priority moves a set column to it, and
  one that says nothing leaves it.
- **INV-10** — on a pass-headings roadmap, which has no trailer slots, the line is
  written into the body, and an amend replaces or removes it there.
- **INV-11** — only a line of its own with a digit 1 to 5, then its end, one full
  stop, or a dash and a reason, is a priority line. The last wins; a quoted one
  and a severity word are prose. The rendered line reads back as the same value.
  A trailer strip takes the line only when its caller asks.

- **INV-12** — an import removes only the line it read as the priority. Text after
  a headline and a line inside a code span or fence look like one and stay.
- **INV-13** — where the body's own line is directly followed by text that is not
  a trailer line, a write that sets or clears the priority refuses
  `priority_line_runs_on` and writes nothing: `append`, `append_batch` (the
  bullet lands in `skipped[]`), `amend_field` and `amend_field_batch`.
- **INV-14** — setting a pass block's priority twice leaves its body as once did,
  with or without a closing `---`, and clearing it leaves no extra blank line.

INV-8 holds on the code before ANTS-8039 too: it guards what must not change.

Label: `features;fast`.

ANTS-8083: `setItemPriority()` on an item that is gone says why.
