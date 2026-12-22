# mcpd_verify_trust_wiring — ants-mcpd carries a VerifyTrust client

Canonical trust design: `docs/specs/ANTS-1337-first-run-trust-gate-ants.md`. Standalone-server design:
`docs/specs/ANTS-4932-standalone-mcp-server.md`. This directory's case
continues the MC-numbering `tests/features/verify_trust_gate/spec.md`
reserves for "Phase 2 (MCP envelope)" tests — MC-1..MC-4 there are
source-grep checks that `RemoteControl::cmdVerifyChangesImpl` *reads* a
trust client and threads the autotrust env var; **MC-5** here is the
first behavioural check that a served `RemoteControl` instance actually
*has* one.

## Invariants

- **MC-5** — Every `RemoteControl` instance that serves a real
  `verify_changes` call carries a real `VerifyTrust::Client`, so an
  untrusted `.ants/verify.json` falls back to auto-detect rather than
  running its bespoke commands. This must hold for `ants-mcpd`
  (`src/mcpdmain.cpp`), not only for the GUI host
  (`src/mainwindow.cpp`). Concretely: a project whose
  `.ants/verify.json` names a bespoke `build` command, with an empty
  (never-trusted) trust store and no `ANTS_VERIFY_TRUST_AUTOTRUST`
  bypass, must not have that command executed by a `verify_changes` call
  routed through `ants-mcpd`; the response must report
  `verify_untrusted:true` and `config_source` must not be
  `".ants/verify.json"`.

## Rationale

`VerifyEngine::loadGateConfig` honours a found `.ants/verify.json`
unconditionally when its trust client is **null**. A `RemoteControl` with no
trust client would therefore run an untrusted repo's bespoke commands with no
prompt and no auto-detect fallback. The source-grep cases in
`verify_trust_gate` (MC-1..MC-4) check that the code *reads*
`m_verifyTrustClient`, not that an instance *has* one, so MC-5 checks the
served `ants-mcpd` binary.

## Scope

In scope: whether a `verify_changes` call served by the real `ants-mcpd`
binary honours or refuses an untrusted bespoke `.ants/verify.json`. Out of
scope: the trust modal UI (`verify_trust_modal_gui_thread` owns that), the
trust file's on-disk format and persistence (`verify_trust_gate`'s TF-*
invariants own that), and the GUI host's own wiring (already exercised by
`src/mainwindow.cpp`'s construction, which this test does not touch —
`ants-mcpd` is a separate binary with a separate `RemoteControl`
instance).

## Cases

| Case | Invariant | How |
|---|---|---|
| `UntrustedBespokeConfigDoesNotRun` | MC-5 | A fixture project (no `CMakeLists.txt` / `package.json` / etc, so auto-detect finds nothing) whose `.ants/verify.json` names a `build` gate that touches a marker file. `HOME` / `XDG_CONFIG_HOME` point at a fresh temp directory (empty trust store; the real `~/.config/ants-terminal/verify-trust.json` is never read or written) and `ANTS_VERIFY_TRUST_AUTOTRUST` is unset. Drives `verify_changes` through a real `ants-mcpd` child process (`McpdSession`, reused from `tests/features/standalone_mcp_server/`). Asserts the marker file does not exist afterward, and that the response reports `verify_untrusted:true` with `config_source` not `".ants/verify.json"`. |
