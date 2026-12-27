# The Claude panel's Waiting page

ANTS-7220. The Waiting page lists every tab of the window whose Claude is
waiting on the user: the tab's name, how long ago the chat last moved, and what
it waits for. A click on a card goes to that tab.

The other pages of the Claude panel are about the current tab; this one is about
all of them. A message in the `session_message` inbox waits for a session, not
for the user, so it is not listed.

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
