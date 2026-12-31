# Claude Code session manager (ANTS-5719)

[Accepted contract](../../../docs/specs/ANTS-5719-session-manager.md)

- INV-1 Each shell counts itself and every descendant once, even for overlapping trees.
- INV-2 A walk stops at 256 processes and reports the cap.
- INV-3 The first failing parking check wins. Recent input blocks for five minutes during the same idle period. Drafts never expire.
- INV-4 Recheck before sending only TERM to the same Claude process. Never escalate.
- INV-5 Resume quotes the folder, conversation id and allowed arguments and refuses bad ids.
- INV-6 Memory levels clear only above the 512 MB recovery band.
- INV-7 Only critical memory can trigger one automatic park per ten seconds, longest eligible idle first.
- INV-8 All six settings round-trip and both reload paths apply them.
- INV-9 Both resume buttons use the same command built from the parked record.
- INV-10 Disabling destroys the window and monitor. Enabling starts fresh.
- INV-11 Any pending background task blocks both modes. A child of Claude that is not a helper, including a shell, blocks automatic parking.
- INV-12 A failed session yields to the next eligible session until its state or identity changes.
- INV-13 After approval, re-read Claude’s own idle status and conversation id before TERM.
- INV-14 Resume types only at a confirmed empty primary prompt in the foreground. Copy otherwise and retain the record until Claude runs.
- INV-15 Each broadcast receiver tracks its own draft.
- INV-16 A matching idle session record is required even when the command line looks like Claude.
- INV-17 Keys that send nothing leave the input timestamp unchanged.
- INV-18 Refresh preserves controls and holds row order while the pointer or keyboard focus is inside.
- INV-19 Manual parking needs two samples and automatic parking needs a full minute of intervals.
- INV-20 Backslash then Enter keeps a draft.
- INV-21 Resume accepts separate and equals-form option values.
- INV-22 Quitting cancels pending approval and process exit waits.
- INV-23 Both the regular walk and the final walk check direct children and CPU before automatic parking.
- INV-24 A restarted helper must match the early executable and full command under the same Claude PID and start tick.
- INV-25 Watch a slow exit for ten minutes. Enable Resume only on exit. Cancel the watch on input or activity.
- INV-26 Pending wake-ups, cron jobs and background workflows block both modes without adding visible tasks.
- INV-27 Pastes, submit and direct input from Ants stamp the last input time. A submitted continuation stays a draft.
- INV-28 Busy Enter and Ctrl+C preserve drafts. A queued message is no draft once Claude is idle.
