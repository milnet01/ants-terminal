# The OSC 133 shell integration keeps its key out of a shell trace

`packaging/shell-integration/ants-osc133.{bash,zsh}` sign each prompt
marker with a secret key. A user who turns on shell tracing (`set -x` in
bash, `setopt xtrace` in zsh) sees each command the shell runs, with its
arguments expanded. The signing helper pipes the key to the signer, so
every traced prompt printed the key (ANTS-7252). Reading the key at load
time printed it too, when tracing was already on (ANTS-7803).

## Invariants

- **INV-1** — with tracing on, `__ants_osc133_emit A` writes a signed
  `OSC 133 ; A` sequence, prints no trace line holding the key, and
  leaves tracing on, in bash and in zsh.
- **INV-2** — sourcing the file with tracing already on prints no trace
  line holding the key and leaves tracing on, in bash and in zsh.

## How it is tested

`test_osc133_xtrace.sh` sources each file in a fresh non-interactive shell
with `TERM_PROGRAM=ants-terminal` and a test key. It turns tracing on,
sources the file, calls the emit helper, and searches the sequence and the trace together for the
key. The signed sequence proves the signer ran. The zsh half is skipped,
with a message, when zsh is not installed. The whole test is skipped when
neither `ants-osc133-sign` nor `python3` is on PATH.
