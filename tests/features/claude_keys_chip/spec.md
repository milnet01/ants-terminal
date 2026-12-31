# Warning where nothing hides keys from Claude (ANTS-8139)

Ants's add-on hides passwords and keys from Claude
([ANTS-7225](../../../docs/specs/ANTS-7225-secret-masking-mod.md)). A chat whose Claude
Code runs without it looks the same, so the status bar says "Keys not hidden".

INV-1. `ClaudeAddon::isMissing` is true only for a process that does not listen to Ants
although a request is newer than the process and than every file of the add-on. The
add-on listens anew at each change of Claude's state, so an older silence proves nothing. A
linked data folder counts as the folder it points to.

INV-2. The pill shows once the add-on has been missing for ten seconds, for that process.
It goes when the add-on is heard, and its tooltip then empties, which closes its window.

INV-3. Its tooltip says what is wrong, gives the command that starts this very chat again,
and names the setting. A click shows the same text in a window.

INV-4. Each tick asks about the focused pane's own chat: the one Claude Code records for its
process. With no record it is the one the tab tracker is bound to, never just the folder's newest.
A switch to another tab hides the pill until the next answer.

The pill never shows with `claude.mask_secrets` off, or under Flatpak, where the add-on is
not installed.
