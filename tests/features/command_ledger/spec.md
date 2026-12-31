# ANTS-5163 — Command history

INV-1. Only tabs with shell integration report finished commands. Claude's own Bash tool runs outside the tab and is invisible. Skip empty commands and those starting with a space. Keep unknown exit codes null.
INV-2. Keep up to 1,000 characters of command. Only a known failure, including 130, keeps output, the last 20 lines up to 2,000 characters from the main screen.
INV-3. Strip URL credentials, controls and recognised secrets before SQLite sees either text. The database and both side files are private to the owner.
INV-4. A failure's fingerprint is the first 16 hex digits of SHA-256 of its normalised tail, ignoring paths, numbers, hex IDs, times, quoted text and spacing.
INV-5. One worker writes in order and prunes oldest first in batches at 20,000 rows or 32 MiB. On shutdown, allow 700 ms to drain, interrupt remaining work and join the worker. Keep individual lock waits short so normal shutdown takes under a second.
INV-6. Settings applies commands.remember (default on) to open tabs. A failed config load disables recording. Turning it off preserves history.
INV-7. command_history requires caller_cwd. It reads only that folder and its descendants, newest first, even without a window. A missing store is empty with a hint.
INV-8. Filter by failure, folder, time or literal case-insensitive text. Count before limiting (default 20, maximum 100). Support fields and etag_match.
INV-9. B marks typing. The first C starts execution. D reports elapsed time from C to the window, plugins and ledger.
INV-10. Require the tab shell's signed, fresh prompt and command at C and the same trusted region and ID at D. Read its folder at C. Skip nested shells, replays and missing folders. Under Flatpak the child is flatpak-spawn and its folder cannot be trusted. Save nothing there and explain why in the hint.
INV-11. Read up to 200 logical lines and 32,768 characters. Drop incomplete wrapped lines. Scrub on the writer before keeping the last whole lines that fit. Remove runs of three or more bare base64 lines of 60–76 characters even without key markers.
INV-12. Hide password, token, secret and API key arguments, curl credentials, database client and sshpass passwords, and assignments whose names contain PASS, SECRET, TOKEN or KEY. Quietly skip rows whose folder or tab would change during scrubbing.
INV-13. Recovery replaces the previous damaged copy. Confirmed Forget Them All removes backups, clears and vacuums history, and replaces an unusable store under the same lock. Retry contention for up to three seconds on the worker and show success or failure in Settings.
INV-14. Forget clears pending commands in every local tab. Save the cutoff in the same transaction as deletion. All writers skip commands started at or before that millisecond.
INV-15. With caller_cwd and no explicit tab, recent_errors considers the newest 50 distinct unresolved fingerprints in 24 hours, excluding empty tails and exits 130 and 143. Report the five newest matches to an earlier project failure followed by a pass before recurrence. A pass applies only to the same trimmed command in the same folder. Use the latest qualifying failure and its first pass.
INV-16. Prefer the first commit within an hour from that pass and before recurrence, otherwise the last between failure and pass. Show up to five files. Omit fixed_by without a commit. Mark unfinished lookups with fix_lookup "timed_out" when the shared Git budget expires.
INV-17. Scrub reply text and merge injection warnings from commands, commit subjects and filenames. Disabled, missing or unreadable history leaves the original reply intact.
