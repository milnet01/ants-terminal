# Claude Code session manager (ANTS-5719)

[Accepted contract](../../../docs/specs/ANTS-5719-session-manager.md)

- INV-1 Each shell counts itself and every descendant once, even for overlapping trees.
- INV-2 A walk stops at 256 processes and reports the cap.
- INV-3 The first failing parking check wins. Only automatic parking checks age and focus.
- INV-4 Recheck before sending only TERM to the same Claude process. Never escalate.
- INV-5 Resume quotes the folder, conversation id and allowed arguments and refuses bad ids.
- INV-6 Memory levels clear only above the 512 MB recovery band.
- INV-7 Only critical memory can trigger one automatic park per ten seconds, longest idle first.
- INV-8 All six settings round-trip and both reload paths apply them.
- INV-9 Both resume buttons use the same command built from the parked record.
- INV-10 Disabling destroys the window and monitor. Enabling starts fresh.
