# reroot_config_move — feature contract

Design contract:
[`docs/specs/ANTS-7887-reroot-config-move.md`](../../../docs/specs/ANTS-7887-reroot-config-move.md).
That document owns the surface and the reasoning; this file records what the
test binary asserts.

INV-1 and INV-2 drive `RoadmapMigrateVerb::reroot` on a store inside a
`QTemporaryDir`, with `configMoveDir` pointed into the same directory.
INV-3 to INV-7 and INV-9 drive `ConfigMove` directly. INV-8 scrapes the
`MainWindow` constructor and drives `ClaudeIntegration::moveSessionProject`.

| # | Test | Asserts |
|---|------|---------|
| INV-1 | `Inv1ARealRerootQueuesOneMove` | One `.json` request whose `from` and `to` are the reply's `previous_root` and `project_root`; the reply says `config_move_queued:true`. |
| INV-1 | `Inv1ANestedRerootReportsNotQueued` | A confirmed reroot into a folder under the old root replies `config_move_queued:false` with a `config_move_error` and writes nothing. |
| INV-2 | `Inv2NothingElseQueuesOne` | A `confirm_required` refusal, an `unchanged` reroot and a dry run leave the directory empty and carry no `config_move_queued`. |
| INV-3 | `Inv3ABucketMergesNotReplaces` | The spec's two buckets merge to lifetime 15, 2026-12 = 11, the earlier `since` and the later `updated`; the old key is gone. |
| INV-4 | `Inv4BothMapsMoveByPath` | `/p/a` moves keys at and under it in both maps and leaves `/p/a-old` alone. |
| INV-5 | `Inv5ApplyingTwiceEqualsOnce` | A second `apply` returns false and changes neither map. |
| INV-6 | `Inv6OneTerminalAppliesARequestOnce` | A second claimer gets nothing; `settle(…, false)` keeps `.claimed-<pid>`; a dead pid's claim is adopted and a live one's is not; `settle(…, true)` deletes it. |
| INV-6 | `Inv6AdoptsACrashedClaimWithOurPid` | A claim under this process's pid that it did not make is adopted once. |
| INV-6 | `Inv6ClaimsOldestFirst` | Requests come back ordered by the number in their name, not its text. |
| INV-7 | `Inv7UntrustedRequestsApplyNothing` | A symlink, a 5 KiB file, a wrong `format`, a relative `to`, `from` equal to `to`, `to` under `from` and an extra field are each deleted and none is returned; a symlink's target survives. |
| — | `StaleTempFilesAreCleared` | `claim` deletes a `.json.tmp` older than a minute, left by a writer that died before its rename, and keeps a fresh one. |
| INV-8 | `Inv8MovesApplyAfterTheStartupPeerFold` | In the constructor, the first `applyConfigMoves();` follows the last `foldDeadPeers();`, and a second follows it. |
| INV-8 | `Inv8TheLiveCounterFollows` | 100 bytes under `from` join 7 under `to`, and `from` is gone. |
| INV-9 | `Inv9OnlyTheTwoMapsChange` | `audit_rule_pack_trust` and `claude_project_dirs` are byte-equal after `applyToConfig`. |
