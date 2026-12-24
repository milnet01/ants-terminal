# ANTS-5570 — the workflow-pack switch

The contract is the ANTS-5570 roadmap item: Ants carries a copy of
claude-config's `ants-workflow` Claude Code plugin
(`share/ants-terminal/claude-workflow/`), and a Settings switch installs it
after a token-cost warning. The switch is `WorkflowPackSwitch`
(`src/workflowpack.h`); the warning is a dialog this test does not drive.

## How it runs

A throwaway `HOME`, `XDG_DATA_HOME` and `XDG_CONFIG_HOME`, and a fake pack
holding a hidden file and an executable script. A fake `claude` first on
`PATH` logs its arguments, prints the listings the test sets, and fails on
demand.

## Invariants

- **INV-1** — On, from nothing: the pack is copied to the user's data folder
  (hidden files and the executable bit kept), that copy is added as the
  `ants-workflow` marketplace, and the plugin is installed for the user, in
  that order. `claude.workflow_pack_enabled` is set. *Test:*
  `Inv1OnCopiesAddsAndInstalls`.
- **INV-7** — Only a user-scope install counts as installed. With the plugin
  listed for a project only, on still installs it for the user; a disabled
  user install is enabled at user scope (ANTS-8023). *Test:*
  `Inv7OnCountsOnlyAUserInstall`.
- **INV-8** — A copy of the pack that fails part-way leaves the earlier copy
  whole.
- **INV-2** — An install of Ants without the pack runs no `claude` command and
  stays off. *Test:* `Inv2NoPackRunsNothing`.
- **INV-3** — A failing marketplace listing, marketplace add or install
  leaves the switch off and runs nothing after it; a failed add leaves no
  copy behind.
  *Test:* `Inv3AFailingStepStopsThere`.
- **INV-4** — Off uninstalls the plugin. The `ants-workflow` marketplace is
  Ants' own when Claude Code lists its `installLocation` as the copy: only
  then does off remove it, the plugin cache and the copy, and on re-copy the
  pack. One the user added elsewhere is refreshed on, never copied over, and
  kept off. *Test:* `Inv4OffRemovesOnlyAntsOwnMarketplace`.
- **INV-5** — The pack in the source tree has a marketplace naming
  `ants-workflow`, and no file names this machine's folders (`/home/<user>`,
  `/mnt/<Drive>`). *Test:* `Inv5ShippedPackNamesNoMachineFolder`.
- **INV-6** — Off uninstalls the plugin at every scope Claude Code lists it
  (`user`, `project`, `local`), a project's from that project's folder,
  which is the only place `claude` accepts it (ANTS-7971). A listed project
  whose folder is gone is passed over. A failing uninstall leaves the switch
  on and runs nothing after it.
  *Test:* `Inv6OffUninstallsAtEachListedScope`.

ANTS-8073: on also updates a plugin Claude Code already lists. *Test:*
`Ants8073OnUpdatesAListedPlugin`.
