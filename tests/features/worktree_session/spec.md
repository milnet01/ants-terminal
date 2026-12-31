# Claude sessions on separate branches (ANTS-8112)

These tests use temporary Git repositories and local identities. The dialog tests run offscreen.

1. `StartsFromTheFocusedCheckout` checks the unused name, sibling folder, saved base,
   clean main folder and start commit. Uncommitted edits stay in the source folder.
2. `RefusesBadNamesAndTakenFolders` and `RefusesDetachedAndUnborn` check that invalid
   names, options, existing branches and folders, missing projects, detached checkouts
   and projects without a commit cannot start a session.
3. `LeavesOtherWorktreesAlone` checks that only linked checkouts with a local
   `ants-base` setting can be finished.
4. `RechecksChangesAtRemoval`, `RefusesOpenShellsAndLocks` and
   `RefusesInitializedSubmodule` check that edits, new files, shells anywhere in
   the folder, a lock or an initialized submodule prevent removal.
5. `KeepsUnmergedCommits`, `KeepsBranchIfBaseDisappears` and `MergesThenRemoves`
   check that removing the folder preserves the branch and its setting until
   Git can prove the base contains the work. A merge alone leaves the folder.
6. `FindsLinkedBaseAndRefusesMissingCheckout` checks that the merge goes to the
   folder holding the base and stops if no folder holds it.
7. `ChecksBothCheckoutsAgain`, `AbortsConflict` and `PreservesIgnoredFileInBase`
   check that new changes block a merge, a conflict restores the original files
   and commit, and a merge cannot overwrite an ignored file.
8. `ConfirmsIgnoredNamesAgainIfTheyChange` and `RequiresConfirmationForNewIgnoredPaths`
   check the top-level names and a fresh warning when even a nested path changes.
9. `CreatesAndConfirmsInDialogs` checks the suggested name, folder, title, disabled
   buttons during work and second click to lose ignored files. `EscapeKeepsTheFolder`
   checks the safe default and Escape.
