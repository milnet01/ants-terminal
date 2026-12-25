# The `ants-mcpd` usage snapshot: a read-only file for other programs

Each running `ants-mcpd` keeps a small JSON file saying how many tokens its
answers have saved. Another program may read it. It must not write, lock,
rename or delete anything in the folder.

## Where

```
${XDG_DATA_HOME:-~/.local/share}/ants-terminal/mcpd-usage/<pid>-<start_ms>.json
```

The folder and files are private to the user who runs `ants-mcpd`. Read only
names ending in `.json`. Ignore `.lock` files and `.claimed-*` files.

A file is replaced whole, so a reader never sees half of one. It is written
when the helper starts, at most every two seconds while it answers calls, and
when it exits. A helper killed with SIGKILL gets no last write. A helper run
with `--call` writes none.

## Fields

| Field | Meaning |
|---|---|
| `format` | Format number. This page describes `1`. |
| `pid` | The `ants-mcpd` process. |
| `parent_pid` | The process that started it: Claude Code, unless a wrapper sits between them. |
| `client_tag` | The launcher's `ANTS_CLIENT_TAG`. Absent when unset or empty. |
| `est_tokens_saved` | Estimated tokens saved since this helper started. |
| `started_unix_ms`, `updated_unix_ms` | When the helper started and when this file was written. |

The file holds other keys for Ants Terminal itself. They are not part of this
contract.

`client_tag` has control and other non-printing characters removed and its
ends trimmed, and is cut to 128 characters. A launcher sets
`ANTS_CLIENT_TAG` in the environment `ants-mcpd` inherits.

## What the number covers

- It is an estimate, computed per tool against a fixed guess of what the same
  work would cost without the tool. It can go down as well as up.
- It counts only calls this helper answered itself. A call it passes on to a
  running Ants Terminal is counted by the terminal, not here.
- It is per helper process. A client that reconnects gets a new helper and a
  new file, so add up the files that share a `client_tag` or `parent_pid`.

## When a file goes away

Ants Terminal takes over the file of a helper that has exited, adds its counts
to its own totals and deletes it. A finished session's file therefore
disappears soon after, if a terminal is running, and otherwise when one next
starts. A reader that wants a finished helper's total must keep the last value
it read. To tell whether a helper still runs, check whether `pid` exists; do
not try its lock.

## Changes

`format` changes when a field above is removed or renamed, or changes its
meaning. New keys do not change it, so ignore keys you do not know. Refuse a
`format` you do not know.
