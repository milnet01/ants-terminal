# Upstream

This folder is Ants Terminal's copy of
[Intelligent UI](https://github.com/razorback16/cc-intelligent-ui) by
razorback16, under its MIT licence (`LICENSE`, unchanged).

| | |
|---|---|
| Base version | 0.3.5 |
| Base commit | `0731fc0b3d563e4ac28f7cba5d4421068f40b73b` |
| `LICENSE` sha256 | `d7cd5e8fda14f5d5b160671eeea80eb69efe5f54a644f2b8d588d52bc814458c` |

The `plugin_ants_intelligent_ui` ctest checks the licence hash. Merging a
later upstream release is a manual job: diff that release against the base
above, and keep the changes listed here.

## What Ants changed

- **Not copied:** `outcomes/`, `site/`, `.github/`, `CHANGELOG.md`, and
  `tests/install-sh-test.sh` (it tests `site/install.sh`). `README.md` is
  rewritten.
- **Renamed:** each `cc-intelligent-ui` and `razorback16` in `hooks/`,
  `skills/`, `types/` and `tests/` became `ants-intelligent-ui` and
  `ants-terminal`, so the copy keeps its own caches, settings and skill
  name.
- **`.claude-plugin/plugin.json`:** Ants' name, version, author and links.
- **`hooks/lib/updates.ts`:** the update check reads this folder's
  `plugin.json` on the Ants repository's `main`.
- **The "Resume in new session" button** (Ants spec ANTS-7912):
  - `render/md.typ` — the button in the code-block header, behind the
    `resume` input, on blocks whose language is `resume`; any other header
    is upstream's byte for byte.
  - `hooks/lib/resume.ts` (new) — sends a block to Ants, finds the resume
    prompts in a reply (ANTS-7985), and holds the line that asks Claude to
    mark them.
  - `hooks/lib/api.ts`, `state.ts`, `env.ts` — read `ANTS_TERMINAL_BIN`.
  - `hooks/lib/typst.ts`, `draw.tsx`, `answer.ts` — pass `resume` to the
    template and the page key.
  - `hooks/lib/copy.ts`, `targets.ts`, `hooks/register.tsx` — the click, and
    that line in the system prompt.
  - `tests/resume.test.ts` (new), `tests/code-sh-test.sh` and
    `tests/fixtures/upstream-0.3.5-md.typ` (new) — its tests.
- **Live drawing** (ANTS-7925): a reply is drawn from its text so far while
  it streams, where upstream leaves it blank until the block ends.
  - `hooks/lib/answer.ts`, `stream.ts`, `state.ts`, `settings.ts` — the live
    compiles (`LIVE_REDRAW_MS`) and the deletion of old live pictures
    (`LIVE_SWEEP_MS`).
  - `tests/stream.test.ts` — the streaming tests now expect live pictures.

## The copied suite on Linux

`claude plugin test` over this folder on 2026-12-10 (openSUSE Tumbleweed):
906 pass, 80 fail. Upstream 0.3.5 on the same machine: 888 pass, 92 fail. No
test fails here that passes upstream. The failures are upstream's: macOS
clipboard paths and 5-second timeouts. So the ctest runs only the tests
above; run the whole suite by hand after a merge and compare.
