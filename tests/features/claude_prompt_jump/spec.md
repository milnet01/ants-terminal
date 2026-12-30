# Feature: jump between the prompts you typed to Claude (ANTS-1331)

**Previous Prompt** and **Next Prompt** (View menu, Ctrl+Shift+Up and Down) also
work in a Claude Code tab. They find what you asked earlier, above a long answer.

Claude Code draws in one of two ways, and each keeps the earlier prompts elsewhere:

- **Full-screen**: the terminal has no scrollback, so Claude Code's own transcript
  view does the jumping. Its keys are Ctrl+O to open, `{` and `}` to jump, Esc to
  leave.
- **Classic**: the prompts are in the scrollback, each a `❯` on a coloured band.

## Invariants

- **INV-1** — In the full-screen view, Previous Prompt opens the transcript and
  jumps once it shows. Pressing again while it opens sends nothing.
- **INV-2** — Next Prompt does not open it: it opens at the last prompt.
- **INV-3** — `{` and `}` are sent only while the transcript's bottom row is on
  screen, so they are never typed into a message. Another full-screen program
  gets no keys.
- **INV-4** — While the transcript shows, so do the two arrow buttons and the one
  back to the bottom, which leaves the transcript.
- **INV-5** — In the classic view the view moves to the nearest prompt, typed to
  Claude Code or to the shell. A `❯` without the band is not a prompt. With no
  prompt at all, or a full-screen program in front, the view stays.

## Limits

- The full-screen view needs Claude Code to run as `claude` in this tab's shell,
  not over SSH or in tmux. Its transcript can still be opened by hand; the
  arrows work from there.
- In the classic view the arrow buttons need shell integration, as they do for
  shell prompts. The keys and the menu do not.
- INV-1 waits three seconds for the transcript, then forgets the press.

The keys were tried against Claude Code 2.1.358 on 2026-12-30.

## Reload

A relaunch: this is the terminal's own key handling. It has no running state to
stop.
