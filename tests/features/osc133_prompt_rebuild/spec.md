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
- **INV-3** (ANTS-6107) — in an interactive zsh each prompt ends in exactly
  one B, printed before the command is typed. With a B after Enter the
  terminal took a command's output for the command, and re-running it ran the
  output. Where a theme registered after the Ants hook rebuilds `PROMPT` on
  every prompt, this holds from the second prompt on.

## How it is tested

`test_osc133_prompt_rebuild.sh` runs each shell interactively on piped
input, with `TERM_PROGRAM=AntsTerminal`, a test key and an empty config
dir, then counts the markers in what it printed. The zsh half is skipped,
with a message, when zsh is not installed. INV-3 gives zsh a terminal of its
own through `python3`, and is skipped without it. The whole test is skipped when
neither `ants-osc133-sign` nor `python3` is on PATH.
