#pragma once

// ANTS-7404 — the one list of Lua plugin permissions. A manifest may claim
// only these (PluginManager drops the rest); LuaEngine and
// PluginManager::permissionFor gate on them; the Settings dialog and the
// first-load prompt show their descriptions. A new gate adds its row here.

#include <QString>

namespace PluginPermission {

inline constexpr char kClipboardWrite[] = "clipboard.write";
inline constexpr char kSettings[]       = "settings";
inline constexpr char kTerminalRead[]   = "terminal.read";   // ANTS-4272
inline constexpr char kInputKeys[]      = "input.keys";      // ANTS-4272

struct Entry {
    const char *name;
    const char *description;
};

inline constexpr Entry kAll[] = {
    {kClipboardWrite, "Write to the system clipboard."},
    {kSettings,       "Store key/value settings under the plugin's name."},
    {kTerminalRead,   "Read what the terminal prints."},
    {kInputKeys,      "See the keys you type, never while you type a password."},
};

// The permission in plain words, or empty for one not in kAll.
inline QString describe(const QString &name) {
    for (const Entry &e : kAll) {
        if (name == QLatin1String(e.name)) return QString::fromLatin1(e.description);
    }
    return {};
}

inline bool isKnown(const QString &name) { return !describe(name).isEmpty(); }

}  // namespace PluginPermission
