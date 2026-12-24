# The OSC 133 markers survive a prompt theme

`packaging/shell-integration/ants-osc133.{bash,zsh}` mark each prompt with
OSC 133 A, B, C and D. B ends the prompt; the terminal reads the command's
start time and its text from where B lands. D carries the command's exit
code.

A bash prompt theme that rebuilds `PS1` from `PROMPT_COMMAND` on every
prompt (starship does) dropped the B the hook appends to `PS1` when it is
sourced (ANTS-7310).

## Invariants

- **INV-1** — in an interactive bash whose `PROMPT_COMMAND` replaces
  `PS1` on every prompt and ends in `;`, each prompt carries a B marker,
  `PROMPT_COMMAND` raises no syntax error, and a `$?` in that `PS1`
  still shows the last command's exit code.
- **INV-2** — in an interactive zsh where a precmd hook registered before
  the Ants one runs a command that succeeds, D after `false` carries exit
  code 1.
- **INV-3** (ANTS-6107, ANTS-8037) — C carries the typed command as
  `cmd=<text>` with `%`, `;` and line breaks percent-encoded, also where a
  right prompt stands beside it on the screen. A command over 4096 encoded
  bytes, or with another control character in it, is left out. Bash takes the
  text from its newest history entry, so it is also left out where Enter
  added none of its own (a repeat, a leading space, history off) and where
  `cmdhist` is off, when each line is an entry. The terminal side is
  `tests/features/osc133_rerun_safety/spec.md` INV-11 and INV-12.
- **INV-4** (ANTS-8061) — in an interactive bash, `$!` still names the user's
  own background job after the next prompt.

- **INV-5** — in bash 5.1 or later, where `PROMPT_COMMAND` is an array and a
  later element replaces `PS1`, the prompt still carries B.

## How it is tested

`test_osc133_prompt_rebuild.sh` runs each shell interactively on piped
input, with `TERM_PROGRAM=AntsTerminal`, a test key and an empty config
dir, then counts the markers in what it printed. The zsh half is skipped,
with a message, when zsh is not installed. The whole test is skipped when
neither `ants-osc133-sign` nor `python3` is on PATH.