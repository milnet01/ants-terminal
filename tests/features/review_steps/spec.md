# Review Changes by Claude's steps (ANTS-5170)

INV-1. Each Git file belongs to its newest successful step. Count distinct earlier steps, show newest first and leave unclaimed files last.
INV-2. Commands and helpers match a file's time within a second of the call: when it was last written, moved or given other permissions. A link counts as itself. A later edit wins.
INV-3. Read only real prompts and completed calls in the bounded main transcript. Scrub headings and resolve paths at the call, inside the repository.
INV-4. Switching and live refresh keep each patch, its actions and an open draft. Reopening restores the grouping.
INV-5. Explain why grouping is unavailable without a chat or repository.
INV-6. Git state renders the same HTML as before. A key-shaped string and a tab in a diff remain unchanged, and a new folder stays one row.
INV-7. An explicit edit wins over a command or helper in the same step in either order. Count every apply_edits path except dry runs. Shell and other MCP calls use file times.
INV-8. Background calls run until their matching notification or the end of the chat. Command files appear under the launching prompt with “by a command”.
INV-9. Slash commands, image-only prompts and queued messages start steps. Task notifications do not.
INV-10. A burst of chat changes starts one round after two quiet seconds. Remember a change during a round. Refresh runs immediately and follows the current chat.
INV-11. If the beginning of the chat was skipped, show “Earlier steps are not shown”.
