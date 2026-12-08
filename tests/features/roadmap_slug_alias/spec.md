# roadmap_slug_alias — feature contract

Design contract:
[`docs/specs/ANTS-7888-slug-alias.md`](../../../docs/specs/ANTS-7888-slug-alias.md).
That document owns the surface and the reasoning; this file records what the
test binary asserts.

Every case drives `RoadmapStore` against a store inside a `QTemporaryDir`,
with projects A (slug `a`) and B (slug `b`). The handler case points
`XDG_DATA_HOME` into the temporary dir before it calls
`RemoteControl::cmdSessionMessage`.

| # | Test | Asserts |
|---|------|---------|
| INV-1 | `Inv1MailToAnAliasReachesTheRenamedProject` | After A is renamed to `a2`, `sendMessage` and `sendToMany` to `a` deliver to A and report `a2` as `aliasOf`. |
| INV-1 | `Inv1HandlerRepliesCarryAliasOf` | `session_message`'s send, dry-run and list replies carry `alias_of`; `to` echoes what was sent; the dry run writes nothing. |
| INV-2 | `Inv2ARenameKeepsEveryEarlierName` | After a → a2 → a3, both `a` and `a2` resolve to A with `exportSlug` `a3` and `viaAlias`. |
| INV-3 | `Inv3TakingBackAnOldNameDropsItsAlias` | a → a2 → a leaves only `a2` as an alias, by `setProjectIdentity` and by `roadmap_migrate op:"rename"`. |
| INV-4 | `Inv4AnAliasIsHeldAgainstEveryWriter` | `registerProject`, `setProjectIdentity` and `rebuildProject` refuse another project's alias and write nothing; `roadmap_migrate` register and rename refuse `slug_collision` with `alias_of`. |
| INV-5 | `Inv5ExactLookupsDoNotSeeAliases` | `projectIdForSlug` and `readProjectBySlug` return nothing for an alias that `resolveSlugOrAlias` finds. |
| INV-6 | `Inv6AnAliasIsAtomicWithItsRename` | When the alias insert fails, the rename rolls back. |
| INV-7 | `Inv7ADeregisteredProjectKeepsItsAliases` | Mail to an alias of a deregistered project still arrives. |

INV-8 (the climb from version 5) is in
[`roadmap_store_upgrade`](../roadmap_store_upgrade/spec.md).
