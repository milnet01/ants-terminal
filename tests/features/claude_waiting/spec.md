# The Claude panel's Waiting page

ANTS-7220, ANTS-7222. The Waiting page lists every tab of the window whose Claude is
waiting on the user: the tab's name, how long ago the chat last moved, and what
it waits for. A click on a card goes to that tab. Where the question has plain
answers, the card has a button for each, and a click sends that answer to Claude.

The other pages of the Claude panel are about the current tab; this one is about
all of them. A program that says it is blocked is listed too
(`../program_status/spec.md` INV-8). A message in the `session_message` inbox waits for a session, not
for the user, so it is not listed.

The answers offered follow how Claude's questions read in real chats: nearly all
take a yes or a no, or come with Claude's own recommendation. Few list options.

## Invariants

- **INV-1** — a reply leaves the user with the last question in its last three
  paragraphs, since it can go on after the question. Code blocks and link
  addresses hold none. A list item, a heading and a table cell are each read by
  themselves, and the question is shown without its markup.
- **INV-2** — a chat that shows a prompt always waits. Its card names the
  question or plan Claude put up that has no answer yet, else the permission
  rule the prompt would add, else just that it waits.
- **INV-3** — a chat whose turn is over waits only when its last reply leaves
  the user with a question that they have not answered. A local command such as
  `/mcp`, a `!` shell command and a compact summary answer nothing.
- **INV-4** — a chat is first read from near its end, then on from where the last
  read stopped.
- **INV-5** — the page lists the tabs that wait, the longest first, and a click
  on a card, or Enter on it, chooses its terminal. One that closed since is not
  chosen.
- **INV-6** — the window offers each terminal whose Claude shows a prompt or is
  idle, and shows the chosen one, with the keyboard in it.
- **INV-7** — "As you recommend" is offered where the reply's end recommends
  something. Where the reply's end holds one question, it also gets "Yes" and
  "No" if it opens as a yes-or-no question and has no "or"; else two to six
  options from the list under it, or the letters of an "A, B or C". Options are
  not offered where Claude Code would take one for a command (`/`, `!`, `#`,
  `exit`, `quit`).
- **INV-8** — a prompt gets no buttons: it takes keys, not text. A click reads
  the chat again, and the answer goes on only if the same question is still what
  the chat ends on. Once it is sent, that question has no buttons. A button is
  not replaced while its question stands, and never passes to another tab's.
- **INV-9** — the window sends the answer only when Claude Code records itself as
  idle and the terminal holds no draft
  (`tests/features/terminal_draft/spec.md`). Else it says that it was not sent,
  and why.
