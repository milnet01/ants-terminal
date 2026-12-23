# Ants Terminal — OSC 133 HMAC shell integration

This directory ships the shell-side hook scripts needed to authenticate
[OSC 133](https://gitlab.freedesktop.org/Per_Bothner/specifications/blob/master/proposals/semantic-prompts.md)
shell-integration markers against the Ants Terminal HMAC verifier added in
0.7.0.

## Threat model

OSC 133 is the de-facto cross-terminal protocol for shell integration:
the shell wraps each prompt in `OSC 133 ; A` (prompt start), `B` (command
start), `C` (output start), `D ; <exit-code>` (command end). Ants's
command-block UI uses these markers to group output, render per-block
status stripes, fold output, jump prompt-to-prompt, and fire the
`command_finished` plugin event.

Because the markers are byte sequences in the terminal stream, **any
process running inside the terminal can emit them** — including untrusted
content (`cat malicious.txt`, a malicious TUI, a curl-to-shell pipeline
that ignores its supposed output format). A rogue process can spoof prompt
regions, exit codes, and the command-finished plugin event, polluting the
UI and potentially tricking the user about which command actually ran.

The HMAC verifier (in `src/terminalgrid.cpp`) closes that gap: when the
terminal has a key, every OSC 133 marker must carry a matching `ahmac=<hex>` parameter computed as
`HMAC-SHA256(key, "<marker>|<promptId>[|<exitCode>]")`. Markers without a
matching HMAC are dropped (no UI side-effects) and a forgery counter
increments, surfaced as a status-bar warning the first time per 5-second
cooldown window.

The key lives in `~/.config/ants-terminal/osc133.key` (under
`$XDG_CONFIG_HOME` when that is set), readable only by you. The terminal
reads it for each new tab; these hooks read it when the shell starts. If
there is no key file, both fall back to an exported `$ANTS_OSC133_KEY`, and
the hooks un-export it, so programs the shell runs do not inherit the key.

What this stops: forged markers in printed output — `cat` of a hostile
file, output from a remote machine. What it does not stop: a program you
run as yourself, which can read the key file and sign markers.

## Setup (bash)

The welcome dialog's shell-integration button does both steps for you.
By hand:

```bash
# 1. Generate a per-machine secret. Run ONCE; keep it secret.
mkdir -p ~/.config/ants-terminal
(umask 077; openssl rand -hex 32 > ~/.config/ants-terminal/osc133.key)

# 2. Source the hook in ~/.bashrc (typically the last line):
echo '[ -f /usr/share/ants-terminal/shell-integration/ants-osc133.bash ] && \
    source /usr/share/ants-terminal/shell-integration/ants-osc133.bash' \
    >> ~/.bashrc
```

## Setup (zsh)

```zsh
# 1. The same key file as bash: skip this if you already made it.
mkdir -p ~/.config/ants-terminal
(umask 077; openssl rand -hex 32 > ~/.config/ants-terminal/osc133.key)

# 2. Source the hook in ~/.zshrc:
echo '[ -f /usr/share/ants-terminal/shell-integration/ants-osc133.zsh ] && \
    source /usr/share/ants-terminal/shell-integration/ants-osc133.zsh' \
    >> ~/.zshrc
```

## Verifying it works

Open a new tab in Ants:

```bash
# This should print nothing visibly — the OSC sequences are consumed by
# the terminal — but the command-block UI should still show grouped output
# and a per-block status stripe.
ls /etc

# Now try to forge a marker. The terminal should drop it AND show a
# warning at the bottom of the window:
printf '\033]133;A\007'
```

If you see `⚠ OSC 133 forgery detected (count: N)` in the status bar, the
verifier is working. If you don't see the warning AND the spoofed marker
silently created a new (empty) prompt block, the verifier isn't active —
likely the key file is missing or empty. Check with
`ls -l ~/.config/ants-terminal/osc133.key`.

## Caveats

- **No backward compatibility risk**: the hook is a strict no-op when
  there is no key. Without one, OSC 133 behaves as before (unverified,
  permissive — the legacy mode).

- **Per-machine key**: one key file per user. If you ssh to a remote box
  and want shell integration there too, copy the key file to the remote —
  the local terminal verifies, but the remote shell needs the key to sign.
  Forward `TERM_PROGRAM` as well, or the hook no-ops there (see the gate
  below): `SendEnv TERM_PROGRAM` in your ssh config and
  `AcceptEnv TERM_PROGRAM` in the server's `sshd_config`.

- **Recorded sessions**: a saved recording of a terminal, printed again,
  carries valid markers, and they draw command blocks. "Re-run" types a
  command without asking only when this tab's shell sent its text in C: the
  markers carry the tab's own id (`$ANTS_OSC133_TAB`, which Ants gives each
  tab's shell) and a prompt id not seen before. Otherwise it shows the
  command and asks. So it always asks for a shell on a remote machine or one
  started from another shell, which have no tab id.

- **Signing helper**: the hook signs through `ants-osc133-sign`, installed
  beside `ants-terminal`. It reads the key from a pipe, so the key never
  appears on a command line. Where the helper is not on PATH (the Flatpak
  and the AppImage), the hook falls back to `python3`, which also reads
  the key from a pipe. With neither on PATH the hook silently does
  nothing.

- **TERM_PROGRAM gate**: the hook only activates when `TERM_PROGRAM` is
  `AntsTerminal`, which Ants sets in each tab. Inside tmux / screen / a different terminal, the hook
  no-ops so it never emits OSC 133 markers a non-Ants terminal might
  not understand.

## Protocol details

Canonical message form (HMAC input, before hex-encoding):

| Marker | Message            |
|--------|--------------------|
| A      | `A\|<promptId>`    |
| B      | `B\|<promptId>`    |
| C      | `C\|<promptId>`    |
| D      | `D\|<promptId>\|<exitCode>` |

`<promptId>` is `<tab id>.<random id>`, or the random id alone where
`$ANTS_OSC133_TAB` is not set.

Wire form (what the shell emits):

```
ESC ] 133 ; <marker> [ ; <exitCode> ] ; aid=<promptId> ; ahmac=<hex-sha256>  BEL
```

The `<exitCode>` field is positional and only appears for D, matching the
legacy OSC 133 D form (`OSC 133 ; D ; <exit> ST`). `aid=` and `ahmac=`
are appended as key=value params. Order of key=value params is not
significant; unknown keys are ignored for forward compatibility.

C may also carry `cmd=<text>`: the typed command, percent-encoded, at most
4096 bytes. "Re-run Command" and "Copy Command" use it. Both scripts send
it. The bash script reads it from the history, so it sends none for a repeat
of the last command or one the history leaves out, such as one that starts
with a space where `HISTCONTROL` ignores those. Then the terminal reads the
command off the screen when C arrives, and "Re-run" asks. The message C signs
does not include it.

Hex case is not significant — the verifier accepts both `abcd...` and
`ABCD...` so shells using `printf %X` work alongside openssl's `-hex`.
