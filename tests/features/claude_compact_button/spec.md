# Feature: a big chat is easy to shrink (ANTS-7212, ANTS-7207)

Every message sends the whole chat again, so a big chat costs a lot. The status
bar offers a **Compact** button, which asks Claude to put a summary in the
chat's place, and says so when a big chat's cache has gone cold.

Nothing is typed into the terminal. Ants adds the line `compact <session id>` to
`<data>/ants-terminal/session-requests`. Its add-on listens to that file in every
session and calls Claude Code's own `$.session.compact()`.

## Invariants

- **INV-1** — A session compacts when its own id arrives, and at no other id.
- **INV-2** — A running compaction meets further requests for the same chat.
  A request refused because a turn is running waits for idle, unless another
  compaction meets it first. Any other failure or skip drops the request and
  shows one toast when available, with a one-line reason of at most 200
  characters. A request never reaches the chat that `/clear` or `/resume`
  put in its place.
- **INV-3** — The add-on hooks each event once. Claude Code refuses a whole
  add-on that hooks one twice, or that calls `$` in any way but
  `$.noun.event(...)`, and secret masking would go with it. Where `claude` is
  installed, its own `plugin validate` accepts the add-on.
- **INV-4** — The button shows for a chat of `claude.compact_offer_tokens` tokens
  (100000 unless set; 0 for never) whose Claude process has the add-on's
  listener as a child. It shows only where the bar keeps room to spare, and the plan
  pill gives way to it.
- **INV-5** — A press writes that one line. The button then reads
  "Compacting…" and cannot be pressed until that session has compacted. Where
  Claude has sat idle for five minutes instead, a message says so and the button
  can be pressed again. Another tab's chat keeps its own button.
- **INV-6** — Once the cache of such a chat is cold, the cache pill reads "Cold"
  and the chat's size, and its hover text says what to do. A smaller chat keeps
  "Cache cold".

## Limits

- `claude -p` cannot be compacted this way, and a Claude started outside Ants, or
  by a Flatpak Ants, has no add-on. Neither gets the button.
- A session open in two tabs compacts in both.

`test_claude_compact_button.cpp` covers INV-4 to INV-6, `test_requests.mjs` INV-1
to INV-3 under Node.
