# Feature: Claude Code never sees the secret values Ants recognises

ANTS-7225. The contract, its invariants and their tests are in
[`docs/specs/ANTS-7225-secret-masking-mod.md`](../../../docs/specs/ANTS-7225-secret-masking-mod.md)
§ 3 and § 4.

`test_secret_masking.sh` runs both files under Node.js 18 or later, and fails
where `node` is missing:

- `test_secrets.mjs` — INV-3 to INV-5, on `packaging/claude-mod/hooks/secrets.js`.
- `test_mod.mjs` — INV-1, INV-2 and INV-6 to INV-10, on `register.js` with a
  stand-in for Claude Code.

INV-11 is in `tests/features/claude_update_wrapper/`.
