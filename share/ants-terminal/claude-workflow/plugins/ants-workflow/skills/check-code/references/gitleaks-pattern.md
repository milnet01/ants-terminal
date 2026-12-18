# Gitleaks iteration pattern

Gitleaks has no `--skip-dirs` / `--exclude` flag.

**This file is the one home for the gitleaks invocation.** `SKILL.md` steps 3
and 4 point here and do not restate it.

**Scope, and it is the decidable form: `gitleaks` never scans a project
directory. It scans a copy of step 3's resolved file list, always.** Step 3 owns
that rule and retired the trigger this file used to carry — *"when a repo has
large media trees"* — because nothing decides whether a given directory is one.
The 36 GB ROM tree that produced the measurement below sits in none of the three
directories the old prohibition named.

## The invocation

**The old pipe-a-file-list form is WITHDRAWN: `gitleaks detect` IGNORES positional
file arguments and walks `--source` instead, which defaults to the tree root.**
Measured 2026-09-26 on gitleaks 8.30.1: passing one 1,200-byte file in a directory
also holding an 82-byte file reported *scanned ~1282 bytes* — both of them. So that
form did exactly what § Never do this forbids, silently, and its report read as
coverage of a tree nobody chose. Reported independently by two sessions, one of
which measured a 33 GB walk including untracked build trees.

**Copy step 3's resolved list out, then scan the copy.** `gitleaks dir` accepts a
path and honours it — the same probe over one subdirectory reported *scanned ~82
bytes*.

```bash
# SID: the one session id parallel-runs.md mints.
# Scratch is outside the project tree, and never /tmp (RAM here, CLAUDE.md 17a).
scratch="<scratch>/<repo folder name>/check-code/${SID}"
list="$scratch/gitleaks-files"   # step 3's resolved list, NUL-separated
copy="$scratch/gitleaks-copy"
mkdir -p "$copy"
tar --null -cf - -T "$list" | tar -xf - -C "$copy"
gitleaks dir "$copy" --no-banner --redact --exit-code 0 \
  --report-format json --report-path "$scratch/audit-gitleaks.json"
rm -rf "$copy" "$list"
```

**The list is step 3's, so the copy holds that scope and nothing else** — the
exclusion set, the binary-extension rule, and under `--changed` the diff's files
as well as the tracked list. Untracked build trees and ignored paths enter only
where step 3 put them in. **Paths in the report are relative to the copy**, so
strip the prefix before reporting a finding's location.

**The copy sits outside the project tree** so no other tool in the same run
scans it, and an interrupted run leaves nothing in the project. Check the
scratch is on a real disk with `findmnt -no FSTYPE -T <dir>`; where it reports
`tmpfs`, set `XDG_CACHE_HOME` to a real disk, or name the tmpfs use on the
tool line.

**Adopt the project's own config.** gitleaks reads `.gitleaks.toml` from
the scanned root, which is the copy, and a `--changed` copy lacks it. Where
the repository root has one, add `--config .gitleaks.toml`. `.gitleaksignore`
is read from the working directory by default, so it already applies.

**Run the block from the repository root.** Write step 3's resolved list to
`$list` first, NUL-separated. **Leave deleted files out** — under `--changed`
use `git diff -z --name-only --diff-filter=d`. A deleted path makes `tar` fail
with *Cannot stat*, so check its exit: a partial copy must not read as
covered.

**`--report-path` and `--report-format` stay.** Without them only a summary line
prints and every individual finding is lost — step 4's floor.

**The chunked form and the temporary-allowlist form are withdrawn with the old
form.** Both existed because a file list passed on one command line could
overflow it. This form passes no list on a command line: `tar -T` reads it from
a file. The chunked form also ran the withdrawn `detect` invocation.

## Never do this

`gitleaks detect --source <dir>`, or `gitleaks dir` on a project directory, the
tree root included. One observed run on `--source .` ate 710% CPU and hadn't
finished after 4 minutes before being killed — **but the cost is not the
reason.** A directory root pulls in files step 3 excluded and files git does not
track, and the report then reads as coverage of a tree nobody chose. The CPU
figure is what made it visible.
