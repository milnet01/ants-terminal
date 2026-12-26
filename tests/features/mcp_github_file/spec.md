# Feature: github_file — a file of a GitHub repository at a revision (ANTS-5347)

Checking a library at a release meant `gh api … | base64 -d | grep`.
`github_file` reads or searches one file at a tag, branch or commit, with no
clone. The seam is `src/githubfile.{h,cpp}`, and `src/ghcli.{h,cpp}` runs `gh`.

**Reload:** `ants-mcpd` serves it on the next client reconnect. It runs in that
process because it holds no state, and it has no stop control: each call starts
`gh` and ends with it.

The test is `test_mcp_github_file.cpp`, with a fake `gh` on `PATH`.

## Invariants

| # | Invariant | Test |
|---|---|---|
| 1 | A call runs `gh api repos/<repo>/contents/<path>?ref=<ref>`, each path piece and the ref percent-encoded, and passes `gh` no field, so it is a GET. With no `ref` the query is left out and the reply's `ref` is null. | `GithubFile.Inv1AsksForTheFileAtTheRef` |
| 2 | A file replies `kind: "file"`, `repo`, `ref`, `path`, `sha`, `size` and `read_region`'s slice: the whole file by default, or `start_line`/`end_line`, `symbol` or `section`. A refusal from the slice names `github_file`. | `GithubFile.Inv2SlicesAsReadRegionDoes` |
| 3 | `pattern` replies `matches[{line, text}]` with `matches_total` and `lines_searched`. `context` adds the lines around a match once each, marked `context: true`. `max_results` caps the matches and sets `matches_truncated`. A file ReadRegion cuts refuses `too_large`, and a pattern the match engine gives up on `bad_args`, so no count covers part of a file. | `GithubFile.Inv3PatternKeepsMatchingLines` |
| 4 | A folder replies `kind: "dir"` with `entries[{name, type, size}]`, `size` on files only. With a selector it refuses `bad_args`. | `GithubFile.Inv4FolderListsItsEntries` |
| 5 | A file GitHub sends without its bytes (over 1 MB) is read by its blob id. One over 4 MiB refuses `too_large` without that second call. Fewer bytes than `size` refuses `github_unavailable`. | `GithubFile.Inv5LargeFileIsReadByItsBlob` |
| 6 | A malformed `repo` or `ref`, two selectors, an invalid `pattern` or an out-of-range number refuses `bad_args`; a path with an empty, `.` or `..` piece refuses `bad_path`. None of them starts `gh`. | `GithubFile.Inv6BadArgumentsStartNoProcess` |
| 7 | GitHub's 404 refuses `not_found`, any other failed call `github_unavailable` with `stderr_tail`, no `gh` `runner_missing`, and a submodule `bad_path`. | `GithubFile.Inv7FailuresAreNamed` |
| 8 | With `redactSecrets`, a secret in the file is blanked in a slice and in a match. | `GithubFile.Inv8SecretsAreRedacted` |
| 9 | The verb is registered in `registerRcForwards`, classified `Required`, described in `tools/list` and offload-eligible. | `GithubFile.Inv9Wiring` |
