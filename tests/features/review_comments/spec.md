# Feature: comment on Review Changes

ANTS-8110. Right-click a diff line to write a comment. Give the collected
comments to Claude as one draft. Press Enter in the chat to send it.

## Invariants

**INV-1 — each hunk line has a file and a line number.** Removed lines use the
old number. Context, added and new-file lines use the new number, including in
truncated new files. In a renamed file, a removed line names the old file.
*Tests:* `FindsBothSidesAndNewFiles`, `AnUnchangedLineOfATrackedFileHasItsPlace`,
`ANewFileHasNoLineAfterItsLastLineBreak`.

**INV-2 — code that looks like a diff header is still code.** Lines outside
hunks and no-newline markers have no location. *Test:* `UsesHunkCounts`.

**INV-3 — the draft gives each comment its own block, in order.** Each block
names the file and line and quotes up to 120 characters of code.
*Test:* `FormatsTheDraft`.

**INV-4 — refreshing keeps saved comments and text still being written.** The
location and quote come from the line as it looked when selected. Text being
written stays with its line when another line is chosen.
*Test:* `RefreshKeepsCommentsAndDraft`.

**INV-5 — the opening pane gets one unsent draft.** Secrets are hidden using
the Claude redaction setting, in each comment and each whole line of code on its
own, before a long quote is cut. Control characters cannot end the paste early.
*Tests:* `GivesOneRedactedDraftWithoutEnter`, `CleansEachPartBeforeCuttingIt`,
`HidesASecretInALongQuotedLine`.

**INV-6 — while Claude asks a question, the review keeps its comments and
pastes nothing.** The reason shows until the next step.
*Test:* `KeepsCommentsWhileClaudeAsks`.

**INV-7 — where a line break would send the message, nothing is given**, and
the comments stay. *Test:* `KeepsCommentsWhereALineBreakWouldSend`.

**INV-8 — closing the window asks before it discards comments not yet given.**
*Test:* `AsksBeforeDiscardingComments`.
Ants can close while the review is open. *Test:* `AntsClosesWhileTheReviewIsOpen`.
