# Feature test — OSC 133 signing without the key on a command line (ANTS-5428)

The shell integration used to sign each prompt marker with
`openssl dgst -sha256 -hmac "$ANTS_OSC133_KEY"`. That puts the key in
openssl's argv, which `ps` shows to every local user while it runs.

`ants-osc133-sign` reads the key from standard input instead. The
scripts feed it with `printf`, a shell builtin, so the key reaches no
process's argv.

## Invariants

- **INV-1** — `printf '%s' KEY | ants-osc133-sign MESSAGE` prints the hex
  HMAC-SHA256 of MESSAGE under KEY's raw bytes, the value
  `terminalgrid.cpp`'s verifier computes, and exits 0. Whitespace at
  either end of the key is dropped, as the grid drops it, so `echo KEY |`
  signs the same (ANTS-7036).
- **INV-2** — The helper refuses with a non-zero exit and prints nothing
  on stdout when it gets no MESSAGE argument, an empty key, or a key over
  4 KiB.
- **INV-3** — `ants-osc133.bash` and `ants-osc133.zsh` sign through the
  helper when it is on `PATH`, and never call openssl then. Their
  signature equals openssl's for the same key and message.
- **INV-4** — Where the helper is not on `PATH` (the Flatpak and the
  AppImage), the scripts fall back to `python3 -I`, which reads the key
  from standard input, and still sign, trimming the key the same way. The
  key is in no argument, openssl is never called, and a `hmac.py` in the
  current folder is not imported (ANTS-6445). `packaging/shell-integration/README.md` names the helper.
- **INV-5** — `cmake --install` installs the helper beside
  `ants-terminal`, and the openSUSE spec lists it.
- **INV-6** — Given several MESSAGE arguments, the helper prints one HMAC
  per line, in order, and the python3 fallback does the same. Each script's
  precmd signs D (the old prompt id) and A, B and C (the new one) in one
  signer run; the B and C it emits later use those signatures, and all four
  verify (ANTS-7325).
- **INV-7** — With `ANTS_OSC133_TAB` set, every prompt id is
  `<its value>.<random id>`; unset or empty, the random id alone. The hook
  un-exports it, so no program the shell runs can record a shell signing with
  it (ANTS-8037).

- **INV-8** — Under zsh's `ksharrays` the markers still carry their own
  signatures.

INV-1 to INV-4 and INV-6 to INV-8 are checked by `test_osc133_sign.sh`; zsh is checked
where it is installed. INV-5 is a packaging line, read in review.
