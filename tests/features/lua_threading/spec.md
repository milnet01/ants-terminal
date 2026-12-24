# Feature: Lua plugins run off the GUI thread (ANTS-1750)

Parent spec: `docs/specs/ANTS-1750-run-each-lua-plugin-vm.md`. This is the feature-conformance
contract for that design; it locks the observable behaviour + the
structural invariants a future change could silently break.

## Motivation

Plugin event handlers used to run synchronously on the GUI thread, and
the Lua watchdog can only interrupt the VM between bytecode instructions
— so a single long-running pure-C call (or just a long busy handler)
froze the entire terminal UI. ANTS-1750 moves each plugin VM onto its
own worker `QThread` and delivers events asynchronously, so the UI stays
responsive no matter what a plugin does.

## Behavioural invariants (runtime)

- **R1 (INV-2) — the GUI thread is not blocked by a busy handler.** With
  a plugin whose event handler runs a long (~hundreds of ms) busy loop,
  `PluginManager::fireEvent` must return to the caller (and the GUI event
  loop must regain control) within a small fraction of the handler's
  runtime. Measured: a main-thread `singleShot(0)` callback posted *before*
  `fireEvent` runs within ~100 ms of the pre-fire timestamp, even though
  the handler busies a worker for far longer. Pre-fix (synchronous on the
  GUI thread) this callback is delayed by the full handler runtime.
- **R2–R5 (INV-4, ANTS-5107) — teardown ends within one deadline and
  detaches only stuck workers.** Each is its own test, so it runs in its
  own process. Each parks the GUI thread without pumping its loop, then
  times `~PluginManager`.
  - `Ants5107TeardownAnswersAPendingSettingsGet`: a worker already blocked
    in `ants.settings.get` is answered. Under 1 s, nothing detached.
  - `Ants5107UnloadSettingsSetIsSaved`: an Unload handler's
    `ants.settings.set` reaches `settingsSetRequested` once. Under 1 s,
    nothing detached.
  - `Ants6024UnloadSettingsGetIsAnswered`: an Unload handler's
    `ants.settings.get` returns the stored value, not nil. Under 1 s,
    nothing detached.
  - `Ants5107BacklogDoesNotZombifyAHealthyPlugin`: three queued runaway
    handlers do not hold Unload back. Under 1 s, nothing detached.
  - `Ants5107WedgedWorkersShareOneDeadline`: two workers stuck in one
    uninterruptible `string.find` are both detached under one shared
    deadline, not one each. The test sets it to 600 ms
    (`setTeardownMsForTest`) and requires under 1050 ms.
- **R6 (ANTS-6846) — a load announces itself before any plugin runs.**
  `Ants6846EntryDeliveredDuringAPromptSurvivesTheLoad`: a permission
  prompt that pumps the event loop delivers an earlier plugin's palette
  entry inside `scanAndLoad()`. The receiver sees `pluginsAboutToLoad`,
  then the entry, then `pluginsReloaded`.
- **R7 (INV-9, ANTS-6645) — the worker stack holds twice the deepest
  recursion.** `Ants6645WorkerStackHoldsTwiceTheDeepestRecursion`: on a
  thread sized `LuaEngine::kWorkerStackBytes`, `string.gsub` callbacks
  nest until Lua raises "C stack overflow". The stack they used, read
  from frame addresses, is at most half the thread's stack. About
  400 KiB is used, so the old 512 KiB stack fails.
- **R8 (ANTS-7291) — text after a zero byte is kept.**
  `Ants7291TextAfterAZeroByteIsKept`: a plugin passes `'a\0b'` to
  `ants.send`, `log`, `notify` (both arguments), `set_status` and
  `clipboard.write`; each signal carries all three characters.

## Structural invariants (source)

These lock the design contract from `docs/specs/ANTS-1750-run-each-lua-plugin-vm.md` § 2. Each
fails on pre-fix source (none of the symbols exist yet).

- **S1 (INV-1) — worker affinity.** `PluginManager` moves each engine to
  a worker thread: `pluginmanager.cpp` contains `moveToThread(` and
  `LuaEngine` exposes a worker-side `dispatchEvent` slot.
- **S2 (INV-11) — parentless engine.** `loadPlugin` constructs the engine
  with `new LuaEngine(nullptr)` (a parented `QObject` cannot
  `moveToThread`).
- **S3 (INV-5) — GUI-set abort flag.** `LuaEngine` declares
  `std::atomic<bool> m_abortRequested` and `instructionHook` reads it.
- **S4 (INV-3 health) — execution-time health bracketing.** `LuaEngine`
  declares `eventStarted` and `eventCompleted` signals; `PluginManager`
  declares `dispatchTo`, `healthyEngines`, and a `healthTick` slot, plus
  an `m_zombies` detach list.
- **S5 (INV-7) — synchronous settings.get blocks the worker, not the
  GUI.** `PluginManager::wireEngine` uses `Qt::BlockingQueuedConnection`
  for the `settingsGetRequested` edge.
- **S5b (ANTS-6024) — settings work during Unload.** `teardownEngine` leaves
  the `settingsGetRequested` and `settingsSetRequested` edges connected, and
  `waitServicingCalls` answers a worker blocked on either while it waits, so
  an Unload handler reads its stored values. *Test:* R3's
  `Ants6024UnloadSettingsGetIsAnswered`.
- **S6 (INV-12) — no `lua_close` on the GUI thread.** No GUI-thread code
  path calls `engine->shutdown()` (the `unloadAll` + load-failure
  synchronous `shutdown()` calls are gone); teardown posts `shutdown` to
  the worker, then deletes the engine once the worker has finished.
- **S7 (INV-10) — targeted dispatch off the GUI thread.** The `MainWindow`
  keybinding shortcut routes through `PluginManager::dispatchTo`, not a
  direct `engineFor(...)->fireEvent(...)` on the GUI thread.
- **S8 (ANTS-6535) — plugins unload before the window's members die.**
  `~MainWindow` deletes `m_pluginManager` in its own body, so a plugin's
  unload `settings.set` (R3) reaches a live `Config`.
- **S9 (ANTS-6846) — the window is wired before plugins load.**
  `MainWindow::setupPlugins` calls `scanAndLoad()` after its last
  `connect(m_pluginManager, …)`, and drops its palette entries on
  `pluginsAboutToLoad` (R6).
- **S10 (ANTS-6849) — plugin text sent before the status label exists is
  kept.** Every plugin path in `setupPlugins` calls
  `MainWindow::showPluginStatus`, which holds the latest text while
  `m_statusMessage` is null; `setupStatusWidgets` shows it once the label
  is on the bar. `Ants6849PluginStatusBeforeTheLabelIsHeld`.

- **INV-13 (ANTS-8075) — an empty `ants.send` posts nothing.**
  `Ants8075EmptySendsAreNotPosted`.
- **INV-14 (ANTS-8075) — palette fields are bounded in size.** A title, action
  or hotkey over its byte limit raises a Lua error and stores nothing.
  `Ants8075PaletteFieldsAreBoundedInSize`.
- **INV-15 (ANTS-8075) — the health check does not count time waiting on the
  GUI thread.** `Ants8075HealthIgnoresTimeWaitingOnTheGui`.
- **INV-16 (ANTS-8075) — a reload asked for during a permission prompt runs
  after the scan.** `Ants8075ReloadDuringThePromptRunsAfterTheScan`.
- **INV-17 (ANTS-8075) — a refused or revoked permission is not asked for
  again**; a later prompt for a new one shows it refused.
  `Ants8075ARefusedPermissionIsNotAskedAgain`,
  `Ants8075ARevokedGrantStaysAsked`.
- **INV-18 (ANTS-8081) — `print()` takes any values**, any number of them, and
  logs them on one line with tabs between. `Ants8081PrintTakesAnyValues`.
- **INV-19 (ANTS-8081) — clipboard writes are capped in number as well as
  bytes**, so a loop of empty ones is held back.
  `Ants8081EmptyClipboardWritesAreCapped`.
- **INV-20 (ANTS-8081) — in dev mode a plugin whose `init.lua` was away during a
  reload loads when the file returns.**
  `Ants8081AReturningInitLuaLoadsThePlugin`.

## Out of scope

- Wiring the dormant `keypress`/`output`/`line`/`prompt` events and their
  veto contract (ANTS-1750 § 2.6). The veto is not planned (ANTS-6770).
- Full process isolation (SIGKILL-able plugin host) — ANTS-1795.

## Test

`tests/features/lua_threading/test_lua_threading.cpp`, in the `test_lua`
bundle. Label `features;fast`. Suite `LuaThreading`. Runtime checks drive
a real `PluginManager` + temp plugin dir; source checks grep
`SRC_LUAENGINE_*` / `SRC_PLUGINMANAGER_CPP_PATH` + the MainWindow source.
Verified to fail against pre-fix source before the fix is restored.
