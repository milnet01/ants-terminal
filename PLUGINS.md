# Ants Terminal — Plugin Authoring Standards

> **Audience**: plugin authors writing against `ants-terminal` **v0.7+** (last
> reviewed for 0.7.92). The plugin surface hasn't grown
> since 0.6.9 — per-event "0.6.9" markers below remain accurate. For
> internal plugin-system architecture notes aimed at Ants-Terminal
> contributors, see the `luaengine` / `pluginmanager` module-map entries
> in [`CLAUDE.md`](CLAUDE.md).

Plugins extend the terminal through a sandboxed Lua runtime, 5.4 or 5.5
([which one](#lua-version)). They can
react to terminal events (line of output, keypress, tab created, OSC 133
prompt marker), inject text into the PTY, show notifications, update the
status bar, and read recent scrollback — strictly through the `ants.*` API.
Direct access to Qt, the filesystem, the network, or other processes is
deliberately unavailable.

This document is the **source of truth** for plugin authors. The runtime
implementation is at `src/luaengine.cpp` + `src/pluginmanager.cpp`; when
those drift from this doc, the doc wins and an issue should be filed.

## Table of Contents

1. [Directory Layout](#directory-layout)
2. [Manifest (`manifest.json`)](#manifest-manifestjson)
3. [Entry Point (`init.lua`)](#entry-point-initlua)
4. [The `ants.*` API — Current (v0.7+, reviewed for 0.7.92)](#the-ants-api--current-v07-reviewed-for-0792)
5. [Events](#events)
6. [Sandbox Boundaries](#sandbox-boundaries)
7. [Resource Limits](#resource-limits)
8. [Versioning & Compatibility](#versioning--compatibility)
9. [Error Handling](#error-handling)
10. [Distribution](#distribution)
11. [Examples](#examples)
12. [Roadmap (planned APIs — not yet available)](#roadmap-planned-apis--not-yet-available)
13. [Contributing to this Document](#contributing-to-this-document)

---

## Directory Layout

Every plugin lives in a directory under `~/.config/ants-terminal/plugins/`:

```
~/.config/ants-terminal/plugins/
├── hello-world/
│   ├── init.lua          # required — entry point
│   ├── manifest.json     # optional (recommended)
│   ├── README.md         # optional — shown in (planned) plugin browser
│   ├── LICENSE           # optional
│   └── assets/           # any additional Lua modules, data files, icons
└── git-aware-prompt/
    ├── init.lua
    └── manifest.json
```

**Rules:**

- The directory name is the plugin id when `manifest.json` is absent. Use
  lowercase-kebab-case: `git-branch-badge`, `k8s-context`, not `MyPlugin`.
- `init.lua` is the only file the loader executes directly. Any additional
  Lua you want to split into modules must be inlined via copy-paste (the
  sandbox blocks `require`) — plan your code shape accordingly.
- Non-Lua files (markdown, JSON, assets) are ignored by the loader and
  have no effect on behavior.

## Manifest (`manifest.json`)

Optional but strongly recommended. **Manifest v2** (shipped in 0.6.0) adds
`permissions`, `keybindings`, and `settings_schema` on top of the v1 metadata:

```json
{
  "name":        "Git Branch Badge",
  "version":     "1.2.0",
  "description": "Show git branch + dirty marker in the status bar.",
  "author":      "Your Name <you@example.com>",
  "permissions": ["clipboard.write", "settings"],
  "keybindings": {
    "open-palette": "Ctrl+Alt+G"
  },
  "settings_schema": {
    "poll_ms": { "type": "integer", "default": 2000, "min": 500, "max": 60000 }
  }
}
```

**Field contracts:**

| Field             | Type    | Required | Default    | Notes                                                       |
|-------------------|---------|----------|------------|-------------------------------------------------------------|
| `name`            | string  | no       | directory  | Human-readable display name. **Display only** — the on-disk directory name is the plugin id used for permission grants, `ants.settings` storage keys, and engine bookkeeping. |
| `version`         | string  | no       | `"0.1.0"`  | **[SemVer](https://semver.org)** encouraged                 |
| `description`     | string  | no       | `""`       | One sentence; ~80 char soft limit                           |
| `author`          | string  | no       | `""`       | Name + email or URL                                         |
| `permissions`     | array   | no       | `[]`       | Capability strings (see below). Prompts user on first load. |
| `keybindings`     | object  | no       | `{}`       | `{"action-id": "Ctrl+Shift+X"}` — fires `keybinding` event. |
| `settings_schema` | object  | no       | `{}`       | JSON-Schema subset. UI auto-render is 0.7 follow-up.        |

**Permission strings (0.6):**

| Permission        | Grants                                                    |
|-------------------|-----------------------------------------------------------|
| `clipboard.write` | `ants.clipboard.write(text)` — write system clipboard     |
| `settings`        | `ants.settings.get(key)` / `ants.settings.set(key, v)` — per-plugin k/v store |
| `terminal.read`   | the `"output"` and `"line"` events and `ants.get_output(n)` — what the terminal prints |
| `input.keys`      | the `"keypress"` event — the keys you type, never during a password |

Unknown permission strings (anything outside the table above) are
**silently dropped** by the manifest parser. A plugin that declares
`["network"]` will see no permission prompt and no error — only the
values above are recognised. Adding a new permission string
requires a row in `src/pluginpermissions.h`.

Un-granted permissions result in the corresponding `ants.*` table being
**absent** (not `nil`), so plugins can feature-detect with
`if ants.clipboard then ... end`. An event whose permission is not
granted still registers without error; its handler simply never runs. Grants persist in `config.json`
(`plugin_grants: {"<name>": [...]}`); subsequent loads don't re-prompt unless
the manifest requests a permission the user has not been asked about. A
refused or revoked permission is remembered (`plugin_asked`), shows unticked
in any later prompt, and can be granted in Settings.

## Entry Point (`init.lua`)

Plugin load is a single execution of `init.lua` at the top level. The
Lua environment contains `ants.*` plus a curated set of safe standard
libraries (see [Sandbox Boundaries](#sandbox-boundaries)). Register
event handlers during this execution; they persist for the session.

Minimal valid plugin:

```lua
-- init.lua
ants.notify("Hello", "Hello from a plugin!")
```

A more typical shape:

```lua
-- init.lua
local config = {
    message = "[tip] Use Ctrl+Shift+P for the command palette",
}

ants.on("tab_created", function(tab_info)
    ants.notify("New tab", config.message)
end)

-- "line" runs only with "terminal.read" in manifest.json's permissions
ants.on("line", function(line)
    if line:match("error: ") then
        ants.set_status("⚠ error in recent output")
    end
end)
```

**Lifecycle (0.6+):**

- `init.lua` runs **once**, synchronously, when the plugin's VM is created
  (at terminal startup for already-enabled plugins, or when the user toggles
  it on in Settings → Plugins, or when hot-reload fires with
  `ANTS_PLUGIN_DEV` set to any non-`0` value, conventionally `1`).
  Plugin files: `manifest.json` is capped at 1 MiB
  (`kMaxManifestBytes`) and `init.lua` must be a regular file —
  symlinks at `init.lua` are rejected before load
  (`pluginmanager.cpp::scanAndLoad`).
- A `load` event fires **once** immediately after `init.lua` returns — use
  `ants.on("load", fn)` for deferred setup that needs the full ants API
  ready.
- An `unload` event fires right before `lua_close()` on shutdown, plugin
  disable, or hot-reload. Use it to save state (`ants.settings.set(...)`)
  or cancel any external work. The VM closes immediately after, so no
  further ants calls will run.
- Plugins run in **isolated VMs** — shared `lua_State` globals from other
  plugins are not visible. Each plugin gets its own 10 MiB heap and a
  1.5 s per-pcall wall-clock budget (see § Resource Limits).
- Plugins should still be **idempotent on re-init**: hot reload tears the
  whole VM down and re-creates it, so re-registered handlers simply
  replace the old ones.

## The `ants.*` API — Current (v0.7+, reviewed for 0.7.92)

This is the complete surface as of **0.7.92** (no plugin-API additions
have shipped between 0.6.9 and 0.7.92 — the per-event 0.6.9 markers in the
table below remain historically accurate). Functions not listed here
do not exist and will raise `attempt to call a nil value`. Permissioned
functions (marked 🔒) are only present when the corresponding permission
is granted.

### `ants.send(text)`

Write `text` to the terminal PTY verbatim. No trailing newline is added.
Text over 64 KiB raises an error. Past 256 KiB in one second, further calls
are dropped, and the plugin log says how many.

```lua
ants.send("date\n")                 -- runs `date`
ants.send("\x03")                   -- sends Ctrl+C
```

**Security:** does **not** check whether the PTY child is at a prompt
(OSC 133 not yet consulted). Writing during a long-running command
injects into that command's stdin. Use responsibly.

### `ants.notify(title, message)`

Shows a desktop notification (via the host's native notification service)
or falls back to the status bar.

```lua
ants.notify("Build finished", "Exit 0 · 1m 14s")
```

At most 5 notifications per second reach the terminal from one plugin.
The rest are dropped, and the terminal logs how many. A title or message
over 8 KiB is cut.

### `ants.get_output(n)`

Returns the last `n` lines of visible scrollback as a single newline-joined
string. Default `n = 50`.

**🔒 Needs `terminal.read`.** Without it `ants.get_output` is absent, so
check with `if ants.get_output then ... end`.

> **⚠ Not yet wired (as of 0.7.95):** the host does not currently push a
> buffer — `PluginManager::setRecentOutput()` has no call site — so
> `ants.get_output()` returns an **empty string** in this build. The API is
> stable and reserved for a future wiring commit (ANTS-2001 / ANTS-1736).

```lua
local recent = ants.get_output(200)
if recent:find("FAIL") then ... end
```

### `ants.get_cwd()`

Returns the terminal's **reported** current working directory (via OSC 7
if the shell emits it, falling back to the process's CWD). May be empty.

> **⚠ Not yet wired (as of 0.7.95):** the host does not currently push the
> cwd — `PluginManager::setCwd()` has no call site — so `ants.get_cwd()`
> returns an **empty string** in this build. Reserved for a future wiring
> commit (ANTS-2001).

```lua
local cwd = ants.get_cwd()
```

### `ants.set_status(text)`

Displays `text` in the status bar as a **5-second timed message**
(routed via `PluginManager::statusMessage` → `showStatusMessage(text,
5000)`). After the 5 s window the status bar returns to its normal
content — this is not a persistent override. Calling `ants.set_status("")`
shows a blank message for 5 seconds, not an immediate restore.
If a plugin sets the status faster than the terminal shows it, only the
latest text is shown.

```lua
ants.set_status("indexing…")
```

### `ants.log(message)`

Displays as a **3-second timed status-bar message** prepended with
`"Plugin: "` (i.e. `showStatusMessage("Plugin: " + message, 3000)`).
Use for debugging; not a substitute for `ants.set_status()` for
user-facing messages. Note: `print()` inside a plugin is also
redirected here.
At most 100 messages per second from one plugin reach the log,
counting `print()` and `warn()`. The rest are dropped, and the terminal
logs how many. A message over 8 KiB is cut.

```lua
ants.log("plugin foo: loaded config from " .. cfg_path)
```

### `ants.on(event_name, handler)`

Registers a callback for a named event. Handler receives event data as a
string; its return value is ignored.
Multiple handlers per event are allowed; invocation order is
registration order. **Maximum 64 handlers per event** — exceeding the
cap raises a Lua error (`kMaxHandlersPerEvent` in `luaengine.cpp`).

```lua
ants.on("command_finished", function(payload)
    local code = payload:match("exit_code=(%d+)")   -- nil when the shell sent none
    if code and code ~= "0" then ants.notify("Command failed", payload) end
end)
```

### `ants._version` / `ants._plugin_name`

Read-only strings. `ants._version` is the terminal version (e.g. `"0.6.0"`);
`ants._plugin_name` is the plugin's on-disk directory name (the ID used for
permission grants and settings keys; distinct from the human-readable
manifest `"name"` field). Use these for
feature detection without string-hardcoding:

```lua
if ants._version and ants._version >= "0.6" then
    -- 0.6+ API available
end
```

> **⚠ Warning:** `ants._version` is a plain string. Lua's `>=` comparison
> is lexicographic, so `"0.10" >= "0.6"` evaluates to `false` (because
> `"1"` < `"6"` as a character). For version checks spanning minor ≥ 10,
> use a numeric split: `tonumber(ants._version:match("^(%d+)%.(%d+)")) >= 0
> and …` or compare major/minor/patch parts individually. See
> ROADMAP.md ANTS-1536 (doc-fix — warnings added in 0.7.92).

### 🔒 `ants.clipboard.write(text)`

Requires manifest permission `"clipboard.write"`. Writes to the system
clipboard. No return value. Only available if the user granted the
permission at load time. Text over 1 MiB raises an error. Past 4 MiB or
100 calls in one second, further calls are dropped, and the plugin log says how
many. An empty text clears the clipboard.

```lua
if ants.clipboard then
    ants.clipboard.write("copied from plugin")
end
```

### `ants.palette.register({title, action, hotkey})`

**Available in 0.6.9+.** Adds an entry to the Ctrl+Shift+P command
palette. No permission required — the entry is opt-in (the user has to
open the palette and pick it). When a `hotkey` is provided, it is also
registered as a global QShortcut so the entry can be triggered without
opening the palette. Registering the same `title` and `action` again
replaces the entry; if that happens faster than the terminal applies it,
only the latest is applied. A plugin may hold 64 entries; registering a
new `title` and `action` past that raises an error, while replacing one it
holds still works. A `title` or `action` over 200 bytes, or a `hotkey` over 64
bytes, raises an error and stores nothing.

```lua
ants.palette.register({
    title  = "Reload dotfiles",
    action = "reload-dotfiles",     -- payload echoed back via palette_action
    hotkey = "Ctrl+Alt+R",          -- optional
})

ants.on("palette_action", function(payload)
    -- For palette-entry triggers, payload is the action id you registered.
    -- For run_script trigger actions, payload is "<action_id>\t<matched>".
    if payload == "reload-dotfiles" then
        ants.send("source ~/.zshrc\n")
    end
end)
```

| Field    | Type   | Required | Notes                                                          |
|----------|--------|----------|----------------------------------------------------------------|
| `title`  | string | yes      | Displayed in palette as `"<plugin_name>: <title>"`             |
| `action` | string | yes      | Payload echoed back to your `palette_action` handler           |
| `hotkey` | string | no       | Qt key-sequence string (e.g. `"Ctrl+Shift+G"`); optional       |

**Lifecycle:** entries are torn down on plugin reload; re-register in
`init.lua` (which re-runs on hot-reload) to persist them across reloads.
Re-registering the same `(title, action)` tuple replaces the prior entry
rather than stacking duplicates.

### 🔒 `ants.settings.get(key)` / `ants.settings.set(key, value)`

Requires manifest permission `"settings"`. Per-plugin key/value store,
persisted in the main `config.json`. Values are strings; encode structured
data with `string.format` / manual JSON. Returns `nil` for unset keys.

Limits, in UTF-8 bytes: a key is at most 256, a value at most 64 KiB,
and all of one plugin's keys and values together at most 1 MiB. Over a
limit, `set` raises an error and stores nothing; wrap it in `pcall` to
handle the refusal.

```lua
-- ANTS-1143 — example uses a sandbox-safe value to write. Earlier
-- drafts called `os.date()`, which crashes in the sandbox (the
-- `os` library is stripped — see "Sandbox Boundaries" below).
if ants.settings then
    local last_run = ants.settings.get("last_run") or "never"
    ants.log("plugin: last_run was " .. last_run)
    ants.settings.set("last_run", ants._version)  -- any sandbox-safe string
end
```

## Events

| Event name                | Handler signature             | Cancellable | When it fires                                        |
|---------------------------|-------------------------------|-------------|------------------------------------------------------|
| `"output"` 🔒             | `function(text)`              | no          | PTY output, gathered over up to 100 ms               |
| `"line"` 🔒               | `function(line)`              | no          | A complete logical line arrives (newline-terminated) |
| `"prompt"`                | `function(marker_data)`       | no          | OSC 133 A/B/C/D marker parsed — `"marker=A"`, or `"marker=D&exit=N"` (`"marker=D"` when the shell sent no exit code) |
| `"keypress"` 🔒           | `function(key)`               | no          | A key was sent to the shell — e.g. `"Ctrl+C"`        |
| `"title_changed"`         | `function(new_title)`         | no          | A pane's shell title changed (OSC 0/1/2)            |
| `"tab_created"`           | `function(payload)`           | no          | New tab or split pane — payload `"index=N&split=S"`  |
| `"tab_closed"`            | `function(payload)`           | no          | Tab or split pane closed — payload as `tab_created`  |
| `"keybinding"`            | `function(action_id)`         | no          | Manifest `"keybindings"` shortcut fired              |
| `"load"`                  | `function(plugin_name)`       | no          | Once after `init.lua` returns — deferred init hook   |
| `"unload"`                | `function(plugin_name)`       | no          | Just before VM shutdown — save state here            |
| `"command_finished"` 0.6.9| `function(payload)`           | no          | OSC 133 D — payload `"exit_code=N&duration_ms=N"`, or `"duration_ms=N"` when the shell sent no exit code |
| `"pane_focused"` 0.6.9    | `function(tab_title)`         | no          | Tab/pane focus changed                               |
| `"theme_changed"` 0.6.9   | `function(theme_name)`        | no          | Theme switched (manual or auto dark/light)           |
| `"window_config_reloaded"` 0.6.9 | `function(_)`          | no          | Settings → Apply, or `config.json` watcher fired     |
| `"user_var_changed"` 0.6.9 | `function(payload)`          | no          | OSC 1337 SetUserVar — payload `"NAME=value"`         |
| `"palette_action"` 0.6.9  | `function(payload)`           | no          | Registered palette entry / `run_script` trigger fired |

**🔒 Needs a permission:** `"output"` and `"line"` need `terminal.read`;
`"keypress"` needs `input.keys`. Ask for them in `manifest.json`.

**Output and line payloads:** `"output"` is the decoded text, escape
sequences included, at most 16384 characters; a burst longer than that
keeps its newest text. `"line"` is the text alone, one event per line
however many screen rows it wrapped across.

**Keys:** `"keypress"` names the key in Qt's portable form, such as
`"Ctrl+C"` or `"Shift+A"`. Pasted text and input-method text are not
keys and fire nothing. While a program reads a password (echo off, line
input on), no key is sent to any plugin. A full-screen program that asks
for a password reads keys one at a time and is not recognised; its keys
do reach a plugin holding `input.keys`.

**Tab payload:** `index` is the tab's 0-based position; `split` is `1`
when a split pane opened or closed, `0` for a whole tab. A restored tab
counts as created.

**Rate limits:** terminal output drives `"command_finished"` and the
`run_script` form of `"palette_action"`, so each terminal caps them.
Each terminal also sends at most 10 `"output"`, 200 `"line"`,
30 `"prompt"` and 100 `"keypress"` events a second. Past
the cap within one second, further events are dropped, not queued.
`command_finished` has its own budget; `run_script` shares one with every
other trigger action. Do not rely on seeing every marker from a program
that floods them. A plugin whose handlers fall behind holds at most 1,024
events waiting to run; later ones are dropped, and the terminal logs how
many.

**Return-value contract:** no event acts on the return value. A
`"keypress"` handler runs after the key has been sent, so it can watch
keys but cannot swallow one.

**Performance:** each plugin runs on its own background thread, and events
are delivered to it asynchronously — so a slow handler **no longer stalls
the terminal**. Events for *your* plugin are processed one at a time in
order, so a slow handler delays only your plugin's later events, not the
UI and not other plugins. Keeping handler bodies quick (well under a few
ms) is still good manners, but it is no longer a hard UI rule. A plugin
that wedges a handler for too long (e.g. a single pathological
`string.gsub`) is automatically demoted to observe-only and stops
receiving events, while the terminal stays responsive. If it is still
stuck when the plugins reload, it is not loaded again until you edit one
of its files.

`ants.get_output()` / `ants.get_cwd()` are *designed* to return a best-effort
recent snapshot pushed across from the UI thread. **Note (0.7.95):** the host
does not currently push that state, so both return an empty string today —
see the per-function notes above (ANTS-2001).

## Sandbox Boundaries

The plugin Lua environment has the following libraries **removed** before
`init.lua` runs:

- `os`, `io` — no shell, no file I/O, no `getenv`
- `loadfile`, `dofile`, `load` — no dynamic code
- `string.dump` — no Lua bytecode emission (Lua has no
  bytecode verifier; bytecode-load attacks are the
  CVE-2014-5461 class). The runtime nils this in
  `LuaEngine::sandboxEnvironment` even though `load` is already
  gone — defence in depth. (Lua 5.2 removed `loadstring`
  entirely; it's not present on the runtime to remove.)
- `require`, `package` — no module imports
- `debug` — no stack/frame introspection
- `coroutine` — no coroutines (a prior sandbox-escape vector)
- `rawget`, `rawset`, `rawequal`, `rawlen` — no metatable bypass
- `setmetatable`, `getmetatable` — no metatable modification
- `collectgarbage` — no GC manipulation

**C-call timeout caveat (ANTS-1143 + ANTS-1172).** The watchdog
is wired as `lua_sethook(LUA_MASKCOUNT | LUA_MASKLINE, 100000)` —
a 100 000-instruction slice combined with a per-Lua-source-line
hook — and is checked against a 1500 ms wall-clock budget started
at each `loadScript` / `fireEvent`. The line-hook closes the
historical 10 M instruction-only gap by firing at every Lua
source line. **However**, neither the count nor the line hook
fires inside pure-C Lua calls (e.g. `string.find` regex
backtracking on a pathological pattern, `table.sort` with a
comparator chain that recurses through user-controlled data,
`string.gsub` on attacker-controlled input). A plugin that
funnels untrusted user input into one of these C calls can spin
in C land beyond the budget. Plugin authors: don't feed
unsanitised user input directly into `string.find` /
`string.match` / `string.gsub` regex; bound the input size first.

Available: `string`, `table`, `math`, `utf8`, plus the stripped-down
`_G`. `print()` is redirected to `ants.log`; don't rely on
stdout behaving as in a standalone Lua REPL.

**Bytecode rejection:** if `init.lua` begins with the Lua bytecode
signature byte (`0x1B`), the loader refuses to execute it. Ship Lua
**source**, not compiled `.luac`.

**The `project.*` query API is NOT this surface (ANTS-2093).** Ants has a
separate read-only Lua surface — `project.read` / `project.list` /
`project.root` — reachable **only** through the `project_query` MCP verb
(used by Claude Code), never from plugin `init.lua`. It runs in its own
fresh sandbox VM with **none** of the `ants.*` callbacks, is confined to the
querying project's directory, and is read-only by construction. Plugins
neither see nor can call `project.*`; conversely a `project_query` snippet
sees neither `ants.*` nor your plugin's state. Two distinct surfaces — don't
conflate them.

**What a plugin cannot do** (and a misbehaving plugin therefore cannot
abuse):

| Attack surface | Status | Notes |
|----------------|--------|-------|
| Read/write user files outside `~/.config/ants-terminal/plugins/<me>/` | blocked — no `io` | Per-plugin k/v store available via `ants.settings` (requires `settings` permission — see § 🔒 `ants.settings`) |
| Spawn processes | blocked — no `os.execute` | `ants.send` can run shell commands *in your terminal* — user-visible, not covert |
| Open network sockets | blocked — no `io`, no `socket` lib | Planned: capability-gated `ants.net` |
| Read other plugins' state | blocked — each plugin runs in its own `lua_State` (0.6+) | Hit `ants.settings` to persist your own state |
| Read arbitrary env vars | blocked — no `os.getenv` | Planned: curated `ants.env.get(name)` for whitelisted vars |
| Write to clipboard | available with `clipboard.write` permission | See § 🔒 `ants.clipboard.write(text)` |
| Read clipboard | not exposed and not planned | OSC 52 read is disabled system-wide for security |

## Resource Limits

The runtime enforces two hard limits per plugin VM:

- **Wall-clock pcall budget:** `loadScript`, and each event handler
  a `fireEvent` calls, starts a 1500 ms (`m_pcallBudgetMs` in `luaengine.h`) deadline. The watchdog hook
  (`lua_sethook(LUA_MASKCOUNT | LUA_MASKLINE, 100000)` — i.e.
  every 100 000 VM instructions AND every Lua source line) checks
  the wall clock on each fire and calls `luaL_error("Script
  wall-clock budget exceeded")` past the deadline, unwinding the
  current pcall. The line-hook closes the historical
  instruction-count-only gap so a plugin executing few-but-slow
  Lua source lines still gets pre-empted. Design budget: a single
  handler that runs longer than 1.5 s aborts, and the event's
  remaining handlers are skipped; the next handler call starts a
  fresh budget. Pure-C calls don't trigger either hook
  variant (see the caveat above).
- **Heap budget:** 10 MiB total Lua heap, enforced by a custom
  allocator (`MAX_LUA_MEMORY` in `luaengine.h`). On exceed,
  allocations return `NULL`; Lua treats this as out-of-memory and
  typically propagates the error up the call stack. The plugin
  is not unloaded, but the allocation fails.

**Author implications:**

- Don't accumulate unbounded state (e.g. appending every output
  line to a table). Use ring buffers or bounded caches.
- Don't loop over `ants.get_output(very_large_N)` — each call
  copies.
- Design handlers to return in well under 1.5 s. If you need
  longer work, break it across events or pre-compute outside the
  handler. A handler that hits the wall-clock budget unwinds the
  current pcall; subsequent events still fire (new VM-wide
  budget) but the user sees a `luaL_error` trace.

## Versioning & Compatibility

The `ants.*` API is versioned with the terminal. Backward-compatible
additions happen in **minor** releases (`0.5 → 0.6`). Breaking changes
happen only in **major** releases (`0.x → 1.0`).

Plugin authors are encouraged to declare their minimum supported
terminal version in `manifest.json` (field name **reserved** for a
future `"api_version"` / `"requires"` block — see Roadmap). Until that
lands, check `ants._version` (available since 0.6.0):

```lua
-- forward-compat idiom (won't break on older terminals, just skips)
if ants._version and ants._version >= "0.6" then
    -- use 0.6-only API
end
```

> **⚠ Lexicographic caveat:** same as the warning in
> [§ `ants._version`](#ants_version--ants_plugin_name) above — string
> comparison breaks for minor ≥ 10. Prefer a numeric split.

### Lua version

The Flatpak bundles Lua 5.5. Other packages use the Lua their system
provides, 5.4 or 5.5, and `_VERSION` says which. The differences a plugin is
likely to meet:

- **`for` loops.** Never assign to the loop's control variable: 5.5
  refuses it when the script loads. Copy it to a local first.
- **`global`** is a reserved word in 5.5. Some builds still accept it as a
  name.
- **Decimals as text.** 5.5 writes more digits: `tostring(0.1 + 0.2)` is `0.3`
  on 5.4 and `0.30000000000000004` on 5.5. Use `string.format` for a fixed
  number of digits.
- **`utf8.offset`** also returns the character's last byte position on 5.5.
- **`table.create`** exists only on 5.5.

## Error Handling

- Uncaught Lua errors in a handler are logged via `ants.log` and do not
  crash the terminal.
- Syntax errors in `init.lua` abort plugin load and surface in the log
  with file:line info.
- Bytecode-rejection errors fire at load and log a warning.
- Timeouts and OOM errors are logged per occurrence.

**The terminal will never crash because of your plugin.** If it does,
file a bug against the runtime — that's our invariant, not yours to
worry about.

## Distribution

Claude Code plugins are separate from these Lua plugins: this repository's
Claude Code marketplace (`.claude-plugin/marketplace.json`) serves them.
For Ants Lua plugins there is **no plugin marketplace**. Distribute them as:

- Git repositories with `init.lua` + `manifest.json` at root. Users
  clone into `~/.config/ants-terminal/plugins/<name>/`.
- Tarballs. Users extract into the plugins dir.
- Copy-paste. Users create the dir and paste `init.lua`.

A signed marketplace is planned (see Roadmap). Until then, include a
clear `README.md` in your repo describing what the plugin reads (output?
keypresses?) and what it writes (PTY injection?) so users can do their
own threat assessment.

## Examples

### Example 1 — hello world

```lua
-- ~/.config/ants-terminal/plugins/hello/init.lua
ants.notify("Hello", "Ants Terminal plugin system is alive.")
```

### Example 2 — per-host banner

```lua
-- init.lua — show a banner tag on the status bar based on hostname
-- Uses ants.get_output() to sniff a prompt for hostname — imperfect but
-- illustrative. Needs "terminal.read" in manifest.json's permissions.
ants.on("prompt", function(_)
    local recent = ants.get_output(5)
    if recent:find("@prod") then
        ants.set_status("⚠ PRODUCTION")
    elseif recent:find("@staging") then
        ants.set_status("staging")
    else
        ants.set_status("")
    end
end)
```

### Example 3 — fail-fast test runner

```lua
-- init.lua — notify on a non-zero exit from any command
-- Uses the "command_finished" event (OSC 133 D marker), which carries
-- the exit code and duration of the last command.
ants.on("command_finished", function(payload)
    local code = payload:match("exit_code=(%d+)") or "0"
    if tonumber(code) ~= 0 then
        local dur = payload:match("duration_ms=(%d+)") or "?"
        ants.log("command failed: exit " .. code .. " (" .. dur .. " ms)")
    end
end)
```

### Example 4 — keybinding

```json
{ "permissions": ["terminal.read"],
  "keybindings": { "insert-branch": "Ctrl+Alt+B" } }
```

```lua
-- init.lua — Ctrl+Alt+B inserts the last known git branch name
local last_branch = "main"

ants.on("line", function(line)
    local b = line:match("On branch (%S+)")
    if b then last_branch = b end
end)

ants.on("keybinding", function(action_id)
    if action_id == "insert-branch" then ants.send(last_branch) end
end)
```

## Roadmap (planned APIs — not yet available)

The following are targeted for upcoming minor releases. See
`ROADMAP.md` for the full schedule. **Do not ship plugins that rely
on these today** — they'll fail with `attempt to call a nil value`.

### 0.6 — capability manifest + clipboard + settings schema ✅ (shipped 2026-04-14)

**All of the below are live in 0.6.0.** See the
[manifest contract](#manifest-manifestjson) and the
[`ants.*` API](#the-ants-api--current-v07-reviewed-for-0792) section for concrete docs.

- ✅ **`manifest.json` v2** with declarative `permissions`, `keybindings`,
  and `settings_schema` fields. First-load prompt + persisted grants in
  `config.json`.
- ✅ **`ants.clipboard.write(text)`** — gated by `clipboard.write`.
- ✅ **`ants.settings.get/set`** — gated by `settings`; backed by
  `config.json` (`plugin_settings: {"<name>": {"<key>": "…"}}`). **Note:** the 0.6 store
  is a flat string k/v — the JSON-Schema-driven Settings UI auto-render
  is deferred to 0.7.
- ✅ **Per-plugin Lua VMs** — each plugin gets its own `lua_State` with
  independent 10 MiB heap + 1.5 s per-pcall wall-clock budget.
- ✅ **`ants._version`** and **`ants._plugin_name`** exposed.
- ✅ **Hot reload** via `QFileSystemWatcher` — enabled when
  `ANTS_PLUGIN_DEV=1`. Fires `load` / `unload` lifecycle events.
- ✅ **Plugin keybindings** — `manifest.json` `"keybindings"` block.
  Firing sends a `keybinding` event with the action id.

### 0.6.9 — trigger system + richer events ✅ (shipped 2026-04-14)

**All of the below are live in 0.6.9.**

- ✅ **`ants.palette.register({title, action, hotkey})`** — see the
  [palette section](#antspaletteregistertitle-action-hotkey) above.
- ✅ Events: `"command_finished"`, `"pane_focused"`, `"theme_changed"`,
  `"window_config_reloaded"`, `"user_var_changed"`, `"palette_action"` —
  see the [events table](#events) above.
- ✅ **User-vars channel**: OSC 1337 SetUserVar parsing →
  `"user_var_changed"` event. NAME ≤ 128 chars; decoded value ≤ 4 KiB.
- ✅ **Trigger system extensions**: `instant` flag and new action types
  (`bell`, `inject`, `run_script`) on top of the existing `notify` /
  `sound` / `command`. `run_script` broadcasts to plugins as a
  `palette_action` event with payload `"<action_id>\t<matched>"`.

### 0.7 — output_line + ants.trigger.register *(deferred — not yet shipped as of 0.7.92)*

- **`"output_line"`** event — fires post-OSC-133-grouped (one event per
  command's output, batched, instead of one per chunk).
- **`ants.trigger.register(rule)`** — programmatic equivalent of the
  config-file trigger rules. Same rule schema; lets plugins install /
  remove triggers without user editing of `config.json`.

### 0.6.13 — trigger grid-mutation actions ✅ (shipped)

- ✅ **Config-file trigger actions**: `highlight_line`, `highlight_text`,
  `make_hyperlink` — available as rule `action` types in the config-file
  trigger system. These are **config-level** actions (declared in
  `config.json`), not Lua API. The `ants.trigger.register()` programmatic
  Lua API (§ 0.7 below) remains deferred.

### 0.8 — plugin marketplace

- **Signed manifest packaging** (Ed25519), public index served from a
  static site, inline install from Settings → Plugins → Browse.

### 0.9+ — WebAssembly plugins (opt-in)

- Language-agnostic plugins via `wasmtime` embed. Same `ants.*` API
  exposed as WASI imports. Lua plugins continue to work — WASM is
  additive, for authors who want Rust/Go/AssemblyScript.

---

## Contributing to this Document

The runtime lives in `src/luaengine.cpp` / `src/pluginmanager.cpp`.
When you change what the plugin API exposes, update this file in the
same commit. CI doesn't check doc drift today; we're on the honor
system. If you find a gap between this doc and the runtime, file a
GitHub issue — the doc is the contract.
