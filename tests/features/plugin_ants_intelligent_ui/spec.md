# ANTS-7912 — the plugin_ants_intelligent_ui ctest

The contract is [`docs/specs/ANTS-7912-claude-reply-pages-plugin.md`](../../../docs/specs/ANTS-7912-claude-reply-pages-plugin.md).
This test locks its INV-7, INV-8 and INV-10 for Ants' copy of Intelligent UI
in [`claude-plugins/ants-intelligent-ui/`](../../../claude-plugins/ants-intelligent-ui/).

## Checks

- **INV-10** — the sha256 of the plugin's `LICENSE` equals the hash
  `UPSTREAM.md` records. Always runs.
- **INV-7** — the plugin's `tests/code-sh-test.sh`: a code-block
  header renders byte for byte as upstream 0.3.5's, with `resume` off or on;
  with it on, a block whose language is `resume` has a resume mark left of its
  Copy mark.
- **INV-8** — `claude plugin test` on a copy of the plugin holding only
  `tests/resume.test.ts` and `tests/stream.test.ts`: one click on a block
  starts one request until it ends.
- **ANTS-7985** — the same run: which blocks of a reply are resume prompts,
  and that no other block's language changes. *(ANTS-8071)* A fence indented
  four or more past a block's opening fence does not close it.
- **ANTS-7925** — the same run's `tests/stream.test.ts`: a reply is drawn
  from its text so far while it streams, and an old live picture's folder is
  deleted once a newer one shows.

INV-7, INV-8 and ANTS-7925 need `typst` and `claude`. Without either, the test exits
77, which ctest reports as skipped.
