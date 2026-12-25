# Flatpak host tools — feature spec (ANTS-5527)

## Contract

Inside a Flatpak, ants-mcpd runs `rg`, `git`, `ctest`, `bash` and a
`mutation_probe` test command on the **host**, through
`flatpak-spawn --host`. The KDE runtime carries none of them. Outside a
Flatpak nothing changes. `src/hostexec.h` holds the one rewrite every
such call site uses.

## Invariants

**INV-1 — Outside a sandbox the launch is unchanged.**
`HostExec::wrap(program, args, dir, env, false)` returns `program` and
`args` exactly.

**INV-2 — Inside a sandbox the launch goes through `flatpak-spawn --host`.**
The program is `flatpak-spawn`. Its arguments start with `--host` and
`--watch-bus`, carry `--directory=<dir>` when `dir` is non-empty, then
`--`, then the original program and arguments in order. `--watch-bus`
stops the host process when ants-mcpd exits or is killed.

**INV-3 — A variable the caller set crosses as `--env=`.**
`flatpak-spawn --host` does not pass the caller's environment. Each
variable in `env` that is absent from, or differs from, `base` appears as
`--env=KEY=VALUE` before `--`. A variable equal to `base` does not. An
empty `env` (the caller set none) adds no `--env=` token.

**INV-4 — The MCP subprocess sites use the helper.**
None of the files listed in the test calls `QProcess::start` with a bare
`"rg"`, `"git"`, `"ctest"` or `"bash"` program name; each goes through
`HostExec::start`.

**INV-5 — The terminal's own windows run git and gh on the host too**
(ANTS-5598). The diff viewer, roadmap dialog, audit dialog and main
window start no bare `"git"` or `"gh"`. A process built with
`setProgram("git")` or `setProgram("gh")` is started with
`HostExec::start(*p)`.

**INV-6 — A host that cannot start the tool reads as a missing tool**
(ANTS-7028). `HostExec::hostStartFailed(sandboxed, exitCode, stderr)` is
true only inside a sandbox, for exit 1 with stderr starting
`Portal call failed: ` and holding `Failed to start command`, or for exit 127
with stderr starting `env: ` and naming `git` (INV-7's `env`). Any other
exit code or stderr is the tool's own result. `GitWrap::runWithin` then
reports `started = false`, which `git_state` refuses as `git_missing`.
`focused_test`'s runner does the same, so it refuses `ctest_missing` or
`runner_missing` (ANTS-7139), and `mutation_probe`'s answers
`command_not_found` (ANTS-8097).

**INV-7 — A git variable the caller removed is unset on the host**
(ANTS-6043). The host's environment is not the sandbox's, so inside a sandbox,
with a non-empty `env`, `git` and its guard script run under `env -u` for each
of `GitSafety::repositoryEnvVars()` that `env` lacks.

## Reload

ants-mcpd is a separate binary: a rebuild plus `/mcp` reaches a running
session. No terminal relaunch.
