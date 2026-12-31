# Feature: notes for Claude

ANTS-5185. The Claude panel's Notes page holds what the user wants Claude to
keep to in the current tab's project. Claude gets the notes with the user's next
message.

Each project has one file, in Ants's own data folder and not in the project, so
nothing appears in its git status. The project is the top of the git repository,
or a worktree's main checkout, as Claude Code's `session.repo` gives it. Outside
git it is the folder. A chat keeps the project it was started in, also when
Claude changes folder.

## Invariants

**INV-1 — the page keeps what is typed, for each project apart.** It saves
shortly after the last key, when the tab's project changes and when it closes.
Only the user can read the file. *Test:* `EachProjectKeepsItsOwn`.

**INV-2 — text that cannot be saved is not lost.** It stays in view and the page
says so, also when the tab's project changes. *Test:* `UnsavedTextStays`.

**INV-3 — a change made elsewhere shows, unless the user is typing here.**
*Test:* `AChangeElsewhereShows`.

**INV-4 — Claude gets the notes once in a chat, and again when they change.**
That holds for a chat that is resumed too. `/clear` starts a new chat, and a
compacted chat gets them again. Emptied notes are said to hold no longer. A
message that was stopped does not count. Claude gets the first 8,000 characters,
and the page says when there are more. *Test:* `test_notes.mjs`, and `LongNotesAreSaidToBeCut` for the
page.

**INV-5 — a message goes through whatever happens to the notes.**
*Test:* `test_notes.mjs`.

**INV-6 — page and add-on name the same file.** *Test:* `TheFileIsWhereTheAddOnLooks`
and `test_notes.mjs`.

## Limits

A chat without Ants's add-on gets no notes, so a Flatpak has no Notes page. In a worktree of a bare repository
the two sides can name different folders.
