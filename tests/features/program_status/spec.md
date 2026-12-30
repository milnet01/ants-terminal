# Feature: any program says on its tab what it is doing

ANTS-8107. A program reports with OSC 7501, the
[Program Status Protocol](https://www.superlogical.com/rex/docs/build/program-status)
(revision 0.4): `ESC ] 7501 ; state=blocked:kind=permission:app=terraform:msg=… ST`.
The protocol page owns the format. This file says what Ants does with a report.
`src/programstatus.h` reads and keeps the reports, one book per terminal.

- **INV-1 — a report replaces its record.** What the newest report under an id
  leaves out is gone. A report without a state Ants knows, with a malformed id,
  or past one of the protocol's limits changes nothing. A pair that is
  malformed, or has a key Ants does not know, is left out alone.
- **INV-2 — its text is untrusted.** A control character or base64 that does not
  decode refuses the whole report. Characters that hide or reorder text are left
  out. No window reads the text as markup, and none of it is ever sent back to
  the terminal.
- **INV-3 — a record ends** when its program clears it or anything above it, and
  at a full reset. `working`, `blocked` and `idle` also end with the program: at
  the next prompt mark (OSC 133 A), when the shell exits, and when a program
  ends and leaves the shell in front. `done` and `error` stay
  until the user presses a key in that terminal. A modifier key alone does not
  count.
- **INV-4 — a terminal keeps 256 records**; the one updated longest ago makes
  room.
- **INV-5 — `OSC 7501 ; ? ST` is answered** with the states and kinds Ants
  knows, within the limit on replies.
- **INV-6 — one record is shown**: a blocked one first, then a failed, a working,
  a finished and an idle one. It takes `app` from the nearest record above it
  that has one.
- **INV-7 — the tab.** The dot has the colour of the Claude state that asks the
  same of the user: red where it is blocked or failed, blue at work, green when
  done, grey at rest. The hover text and the tab list say it in words. Claude's
  own state wins while Claude runs in the tab, and the setting that hides
  Claude's dots hides these. A split tab speaks for the pane that has the focus,
  or had it last while another tab or window has it, as it does for Claude.
- **INV-8 — waiting.** A blocked program is a card on the Claude panel's Waiting
  page (`../claude_waiting/spec.md`) and counts in the window's title. The
  notices for Claude (`../claude_wait_alerts/spec.md`) tell of it too, under the
  same setting and spacing. They call it "The program “brew”", so that none can
  pass for Claude. A failure is told where a finished turn is, and a program
  whose first report is `done` has finished.
- **INV-9 — progress.** A percentage is drawn on the terminal's progress strip.
  While the record shown says `working` or `blocked`, OSC 9;4 is not read. The
  tab's progress icon stays away where the dot shows the same program.

Not covered, both in a shell that marks no prompts: a program killed right after
a report, whose last report is read more than 100 ms after its end; and one that
another program follows at once. The dot stays until the next program ends
there.

**Reaches a running terminal:** no. The terminal's own process reads the
sequence, so it needs the new build. Nothing of it runs between reports.

## Method

`test_program_status.cpp` feeds bytes through `VtParser` into a `TerminalGrid`.
`test_program_status_window.cpp` runs programs in a real window's shell.
