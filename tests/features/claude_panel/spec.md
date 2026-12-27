# The Claude panel and its Agents page

ANTS-7218. View → Claude Panel opens a panel at the right of the tabs, off
until switched on. It holds pages about the current tab's Claude, and one about
all the window's tabs. The Drawings and Waiting pages have their own contracts,
`tests/features/claude_drawings/spec.md` and
`tests/features/claude_waiting/spec.md`.

The Agents page shows one card for each helper agent that Claude is running in
the background: what the agent was started to do, its type and model, how long
it has run, and what it is doing now.

Which agents run comes from `ClaudeBgTaskTracker`, as the Background Tasks
button's count does. An agent Claude runs in the foreground is not tracked
there, so it has no card. What each is doing comes from its own transcript,
read by a worker, so a long one does not hold up the window.

## Invariants

- **INV-1** — a card names the agent's newest tool call still running. Where
  every call has its result, it says the agent is thinking, after the newest
  one. A call left open by an earlier reply was cut off and is not running.
  While the agent waits in `Poll`, the call it waits for counts as running.
  Paths inside the agent's folder are shown without the folder. An agent with
  no call yet is starting.
- **INV-2** — an agent that ended has no card, and shells and monitors never
  do. Cards run oldest first.
- **INV-3** — a transcript is read on from where the last read stopped, also
  after another tab was looked at. New records with no call leave the last
  answer standing.
- **INV-4** — up to six agents get a card each, a long call cut short. With
  more, each gets one line. The hover text has what was cut. A card is as tall
  as its wrapped text. When the page is asked to refresh while a worker reads,
  it reads again and shows only that answer.
- **INV-5** — the panel refreshes only the page in front, and only while it is
  shown. A click in the panel leaves the keyboard with the terminal.
- **INV-6** — each side panel keeps its own width whatever the other does, and
  only the tabs stretch. With both on the right, the Claude panel is outermost.
- **INV-7** — `claude_panel` (default false) and `claude_panel_width` (default
  320) round-trip through `Config`. `reapplyConfig` applies them, so a change
  needs no relaunch.
