# Feature: eager-load high-frequency MCP verbs (ANTS-2158)

Test contract for the deferred-schema-tax mitigation. Claude Code defers
MCP tool schemas (tool-search): a deferred verb needs a ToolSearch
round-trip before its first call, while Bash grep / Read / Edit are
always loaded — a friction gradient that nudges a long session back to
raw grep (Vestige Obs #18, confirmed cross-session).

The fix is server-side: Claude Code (v2.1.121+) honours
`"anthropic/alwaysLoad": true` in a tool's `_meta` object in the
`tools/list` response, exempting that tool from deferral. Older clients
ignore the field (graceful). Verified against
code.claude.com/docs/en/mcp.md (2026-06-24).

A small, curated set is marked — each always-loaded tool costs context
in every session, so only the verbs that most directly replace the
always-loaded grep / Read: `workspace_search`, `find_definition`,
`file_outline`, `read_region`. `roadmap_log` and `changelog_log` are
deferred: most sessions call them rarely.

## Invariant

- The `tools/list` builder (`src/claudeintegration.cpp`) marks each verb
  in the curated `kEagerVerbs` set with `"anthropic/alwaysLoad": true`
  under its `_meta`. The set holds the four verbs above and neither
  `roadmap_log` nor `changelog_log`. *Test:* source-grep for the field
  and the set name, then membership read from the set's initializer.

- **ANTS-5628** — on the wire, every argument description of an
  always-loaded verb is at most 140 characters, and `tool_info {name}`
  still returns the full text. Breaks if the wire copy carries the long
  per-argument prose, or if the shortening reaches the saved list
  `tool_info` reads. *Test:* `Ants5628WireArgumentsAreShort` runs
  `tools/list` and `tool_info` in-process.

- **ANTS-5694** — on the wire, each always-loaded verb's own description
  is at most 400 bytes and keeps its `tool_info {name:"…"}` pointer.
  `file_outline` and `read_region` keep an `Etag tip:` line; the other two
  carry none. `tool_info {name}` still returns the full description.
  *Test:* `Ants5694EagerDescriptionsAreShort`.

- **ANTS-5714** — on every verb, the wire descriptions of `fields`,
  `compact`, `encoding` and `etag_match` are at most 140 characters, and no
  `caller_cwd` carries the generic "Required by the dispatcher" text. A
  verb-specific `caller_cwd` wording is kept. `tool_info {name}` still
  returns the full text. *Test:* `Ants5714SharedArgumentsAreShortOnEveryVerb`.

- **ANTS-5271** — the same holds for the deferred verbs with the longest
  argument prose: `roadmap_log`, `roadmap_query`, `feedback_log`,
  `changelog_log` and `roadmap_migrate`, and since ANTS-4931 `audit_run`,
  `apply_edits`, `doc_citations`, `doc_lint`, `spec_log` and
  `invariant_check`. Every argument description on the wire, nested item
  fields included, is at most 140 characters, and `tool_info {name}` still
  returns the full text. Breaks if one of them carries long argument prose
  on the wire, or if the shortening reaches `tool_info`. *Test:*
  `Ants5271LeanVerbArgumentsAreShort`.

- **ANTS-7342** — on every verb, every argument description on the wire,
  nested item fields included, is at most 140 characters. A verb whose own
  arguments are shorter on the wire than in `tool_info` names
  `tool_info {name:"…"}` in its description, and `tool_info {name}` still
  returns the full text. `tool_info {name, arg}` returns one argument's full
  schema; an unknown argument refuses `unknown_arg` with `args[]`, and
  `arg` with `op` refuses `bad_op_combo`. *Test:*
  `Ants7342EveryArgumentIsShortOnTheWire`.

- **ANTS-6325** — Claude Code sends an argument the wire schema leaves out as
  text. The dispatcher converts each string to the type the verb's full schema
  declares (integer, number, boolean, array, object), and leaves text that does
  not parse for the verb to judge. Breaks if `timeout_sec:20` reaches the verb
  as `"20"`. *Test:* `Ants6325HiddenArgumentSentAsTextIsHonoured`.

- **ANTS-5725** — on the wire, `workspace_search`, `file_outline` and
  `read_region` list each argument used in under 5% of their calls by name
  and type only (measured with `tools/mcp-arg-usage-survey.py` on
  2026-10-22; ANTS-7213, decision 2026-12-02). Since ANTS-6760,
  `roadmap_log` and `roadmap_query` do the same (measured 2026-11-30), and
  their descriptions say rarer arguments are in `tool_info`. Every argument
  at 5% or more keeps its text. A hidden argument's full entry is still in
  `tool_info {name}` and in the accepted set the dispatcher reads. Breaks if
  a hidden argument leaves the wire (Claude Code's script mode then refuses
  it), if the stripping reaches the saved list, or if a kept argument is
  dropped. *Test:* `Ants7213RareArgumentsListedByNameOnly`.

- **ANTS-6626** — on the wire, the `caller_cwd` of `get_text`,
  `recent_errors` and `last_selection` names `tab` as the alternative and
  does not call itself required. *Test:*
  `Ants6626TabVerbsCallerCwdNamesTheTab`.

- **ANTS-6626** — the full schemas `tool_info {name}` serves say what each
  verb accepts. `workspace_search` does not require `pattern` and
  `find_sources` does not require `topic`, since each has a declared alias.
  `find_sources` and `cold_eyes_brief` require `caller_cwd`.
  `roadmap_query`'s `filter` takes the same shapes as `status`. Every
  argument of `test_audit_partition` and `test_audit_brief` has a
  description. `changelog_log` and `indie_review_corroborate` carry a real
  em dash, not the six-character escape `\u2014`. *Test:* `Ants6626SchemasMatchWhatTheVerbAccepts`.

## Pre-fix check

Against pre-fix code the `anthropic/alwaysLoad` field and `kEagerVerbs`
set are absent → the assertions fail. Verified before wiring.

Label: `features;fast`.

## Note on what is NOT server-controllable

A server-wide "eager-load this whole server" directive does not exist;
the only server lever is the per-tool `_meta` hint (and the client-side
`alwaysLoad` per-server key in `.mcp.json`, which a heavy user can set
themselves). The deferral mechanism itself is a Claude Code architectural
choice.

- **ANTS-5904** — on the wire, `find_definition` and `find_caller` name the
  `generic` brace-family lane in their descriptions.
  *Test:* `Ants5904SymbolVerbsNameTheGenericLane`.
