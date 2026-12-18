# Feature: one list of plugin permissions

## Problem

The permission names a Lua plugin may claim were typed out in four
places: the manifest filter in `pluginmanager.cpp`, the gates in
`luaengine.cpp` and `PluginManager::permissionFor`, and the
descriptions in the Settings dialog. The dialog's list also held a
`net` entry no manifest could reach.

## Contract

**INV-1 — one list.** `src/pluginpermissions.h` holds every
permission with its plain-words description.
`PluginPermission::isKnown` is true for each and false for any
other name, `net` included; `describe` returns a non-empty text for
each.

**INV-2 — no second copy.** Outside comments, `luaengine.cpp`,
`pluginmanager.cpp`, `settingsdialog.cpp` and `mainwindow.cpp` spell
no permission name as a string literal; they use the header's
constants. `settings` is not scraped: the word names a Lua table too.

## Test

`test_plugin_permission_list.cpp`: INV-1 calls the functions; INV-2
scrapes the four files with comments stripped.
