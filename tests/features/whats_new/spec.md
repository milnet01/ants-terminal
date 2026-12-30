# ANTS-2171 — What's New after an update

The contract is the ANTS-2171 roadmap item: after an update, Ants shows once
what is new, in plain words. `src/whatsnew.h` does it, from
`assets/whats-new.md`, built into the app. `packaging/release.sh` keeps that
file's headings (`release_pipeline` INV-27).

**Reload.** Terminal code, so it arrives with a relaunch, and an update needs
one anyway. The text is built in because it describes the build it is in. There
is no running state to stop or start.

## Invariants

- **INV-1** — `parse` returns each `## X.Y.Z` heading with the text under it. A
  heading that is no version, such as `Unreleased`, and a release with nothing
  under it are left out. *Test:* `Inv1ReadsTheReleases`.
- **INV-2** — The first start of a version newer than the recorded one shows
  every release after the recorded one up to the running one, newest first, and
  records the running one. The next start shows nothing. A version with no
  notes yet shows nothing and is not recorded. *Test:*
  `Inv2ShownOnceAfterAnUpdate`.
- **INV-3** — A first start (the welcome window has not been shown) shows
  nothing and records the version. A settings file from before versions were
  recorded shows the newest release only. *Test:* `Inv3FirstStartAndOldSettings`.
- **INV-4** — An older version started for a while shows nothing and leaves the
  record alone. *Test:* `Inv4OlderVersionChangesNothing`.
- **INV-5** — Help has `What's New…`, which shows every release up to the
  running one, whatever is recorded. The start-up check runs before the
  welcome's. *Test:* `Inv5MenuAndStartUpOrder`.
- **INV-6** — The window shows each release under its version, and a link
  to every release. Its close button closes it. *Test:* `Inv6WindowShowsTheText`.
- **INV-7** — The built-in text is `assets/whats-new.md`. Every entry in it,
  released or not, is a `- ` line that opens with a
  bold summary, and no roadmap id is in it. *Test:* `Inv7BuiltInTextIsPlain`.
