# split-motion-check --scrapes: windows a commit did not cut

`tools/split-motion-check.py --scrapes` lists every scrape window whose text
differs between a split commit and its parent. Two window shapes were listed
although the commit cut nothing the test reads (ANTS-6423, ANTS-6424).

- **INV-1 — an untaken ternary arm is not cut.** A window inside one arm of
  `cond ? a : b` whose condition picks the other arm at both revisions is not
  judged.
- **INV-2 — text appended after an open-ended window's subject is not a
  cut.** For `substr(pos)` or `mid(pos)` with no length, the window is
  unchanged when the commit's window begins with the parent's.
- **INV-3 — a real change still fails.** A commit that changes the text a
  window reads exits 1.
- **INV-4 — an unclosed window is still named.** A window inside a callable
  whose bracket never closes is listed unevaluated by its head
  (`t.substr(`), not as an empty site (ANTS-6657).
- **INV-5 — the test files are read in one git process.** The number of git
  processes a run starts does not grow with the number of test files
  (ANTS-7388).

- **INV-6 — an edit to either revision's arm counts.** When the commit flips
  a `?:` inside the window and edits what the newly taken arm reads, the call
  is reported as edited (ANTS-6078).
- **INV-7 — inserting inside the call counts.** A commit that only adds lines
  inside a multi-line window call has edited it (ANTS-6079).
- **INV-8 — a lambda is callable in its own block only.** A later block
  calling the same name lists none of its windows (ANTS-6836).

Test: `test_split_motion_scrapes.py` builds a throwaway git repository per
case, commits a parent and a child, and runs the tool on the pair.
