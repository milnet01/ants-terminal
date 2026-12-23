# Feature spec: a saved tab loads when it is first needed (ANTS-5225)

The contract is
[`docs/specs/ANTS-5225-lazy-tab-restore.md`](../../../docs/specs/ANTS-5225-lazy-tab-restore.md)
§ 5. This test checks each invariant there, as its § 7 assigns:

- **INV-1** and **INV-2** — behavioural: `SessionManager::peek` and
  `SessionManager::restore` run over the same corpus, one case per refusal
  in `restore`, plus V1, V2, V3 and V4 streams it accepts. `peekSession` and
  `loadSession` are compared once on a saved file.
- **INV-6** — behavioural: two session files 40 days old, one named in
  `tab_order.txt`, under a temporary `XDG_DATA_HOME`.
- **INV-3**, **INV-4**, **INV-5** and **INV-7** — source scrapes, with
  comments stripped, over the `MainWindow` and `RemoteControl` sources.
- **INV-8** — a scrape that tab switches and startup wake through
  `beginTabWake`, then `readSessionAsync` and `commit` compared with
  `loadSession` on one saved file.
- **INV-9** — a saved grid is restored and its screen moved to scrollback,
  then a new prompt printed after a wrapped last line; plus a scrape of
  `wakeRestoredTab`.
- **INV-10**, **INV-11** and **INV-13** — a grid is saved, restored and its
  screen moved to scrollback: with the alternate screen active, with a wrapped
  row, and under another theme (a hand-built V3 row included).
- **INV-12** — a grid saved without its screen; keys, a sent command, a query
  reply, a focus report and a mouse report on a `TerminalWidget` without a
  shell (`test_tab_input_sent.cpp`); plus scrapes of `saveAllSessions` and
  `performPaste`.

Not covered: the 100 MiB file-size refusal, which needs a file that large.
