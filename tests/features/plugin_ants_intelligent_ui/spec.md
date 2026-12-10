# ANTS-7912 — the plugin_ants_intelligent_ui ctest

The contract is [`docs/specs/ANTS-7912-claude-reply-pages-plugin.md`](../../../docs/specs/ANTS-7912-claude-reply-pages-plugin.md).
This test locks its INV-7, INV-8 and INV-10 for Ants' copy of Intelligent UI
in [`claude-plugins/ants-intelligent-ui/`](../../../claude-plugins/ants-intelligent-ui/).

## Checks

- **INV-10** — the sha256 of the plugin's `LICENSE` equals the hash
  `UPSTREAM.md` records. Always runs.
- **INV-7** — the plugin's `tests/code-sh-test.sh`: with `resume` off, the
  code-block header renders byte for byte as upstream 0.3.5's; with it on,
  each block has a resume mark left of its Copy mark.
- **INV-8** — `claude plugin test` on a copy of the plugin holding only
  `tests/resume.test.ts`: one click on a block starts one request until it
  ends.

INV-7 and INV-8 need `typst` and `claude`. Without either, the test exits
77, which ctest reports as skipped.
