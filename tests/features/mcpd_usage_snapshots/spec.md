# ants-mcpd usage snapshots (ANTS-5311)

The contract is `docs/specs/ANTS-5311-mcpd-usage-snapshots.md`; its § 3
invariants are the ones this directory tests, by the names given there.

- INV-1 `RoundTrip`
- INV-2 `LiveSnapshotNotClaimed`
- INV-3 `DeadSnapshotFoldsOnce`
- INV-4 `FoldPreservesDisplayedTotals`
- INV-5 `LoneLockAge`
- INV-6 `TokenUsageIncludesPeers`
- INV-7 `UntrustedFilesSkipped`
- INV-8 `ForwardedCallNotInSnapshot`
- INV-9 `SingleConfigSave`
- INV-10 `ConcurrentClaimOnce`
- INV-11 `Ants5262ForwardedReplyCarriesCallerSession`,
  `Ants5262OtherRepliesPassUnchanged`
- INV-12 `Ants6850NarrowingKeepsCallerSession`,
  `Ants6850ForwardsTheWholeReport`
- INV-13 `Ants5776RawSideCountsThisSessionOnly`,
  `Ants5776OverlayAddsRawSide`
- INV-14 `Ants6638OrphanedClaimAdopted`
- INV-15 `Ants7015ReturnedClaimIsKept`, `Ants7015ReleaseWaitsForTheSave`
  (and `ConfigParseFailureGuard.Ants7015SaveReportsWhetherItWrote`)

ANTS-8080: a read that claims nothing counts the claims this process gave back
(`Ants7015ReturnedClaimIsKept`); a counter over a petabyte marks its file
corrupt (`Ants8080HugeCountersAreCorrupt`); and a forwarded `token_usage`
resets this session's figures only when the terminal's reply says `ok`
(`Ants8080ARefusedResetIsNoReset`).

ANTS-7331 adds `Ants7331RenameBurstIsThrottled`, outside § 3: the peer
watcher folds and refreshes the chip from a 250 ms throttle timer, so a
burst of snapshot renames folds once.

ANTS-7802 adds `Ants7802SnapshotNamesItsClientAndSavings` and
`Ants7802NoClientTagNoKey`, outside § 3: a real `ants-mcpd` writes the fields
`docs/mcpd-usage-snapshot.md` promises outside readers.

INV-8 and INV-9 hold of the code before ANTS-5311 and are regression
guards, proved red by mutation. Every case works in a temporary directory,
never the real data dir. Built into `test_claude` (INV-6 drives
`RemoteControl::cmdTokenUsage`). Label `features;fast`.
