// ANTS-1677 claudeintegration piece 3/9 — tool descriptors in wire order:
// get_scrollback .. last_selection
#include "claudeintegration_internal.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace claudeintegrationdetail {

void appendToolSchemasTerminal(QJsonArray &tools) {
                QJsonObject scrollbackTool;
                scrollbackTool["name"] = "get_scrollback";
                scrollbackTool["description"] = QStringLiteral(
                    "Get the last N lines of terminal scrollback. "
                    "At most 10000 lines, byte-trimmed like get_text; "
                    "a reply cut by the line cap starts with "
                    "`<capped at L of R requested lines>` (ANTS-5219). "
                    "Pass `caller_cwd` (your $PWD) to anchor to your "
                    "tab; without it the call refuses "
                    "`tab_or_cwd_required` (ANTS-1415). "
                    "ANTS-1500: pass `since_cursor` (from a prior "
                    "response) for incremental-fetch mode — server "
                    "returns only the bytes appended since the cursor "
                    "(envelope: {ok, content, cursor, cursor_stale, "
                    "stale_reason?}) instead of the full window. "
                    "Saves 80-95% on rapid-polling loops. Stale "
                    "cursors (ring wrap, terminal restart) flip "
                    "cursor_stale:true and fall back to the full "
                    "window.");
                // ANTS-1453 — selection_hint: one-sentence
                // form-factor cue for the calling assistant.
                scrollbackTool["selection_hint"] = QStringLiteral(
                    "Use when you need your own tab's recent output (e.g. "
                    "the last build error), not data on disk. Another tab: "
                    "get_text. Parsed build errors: recent_errors. Polling "
                    "loops: pass since_cursor for deltas.");
                // ANTS-1395 — scope props/schema inside a block so every
                // subsequent tool's matching declarations (each already
                // wrapped in `{ ... }`) no longer trigger
                // -Wshadow=compatible-local against this outer-scope pair.
                {
                    QJsonObject linesParam;
                    linesParam["type"] = "integer";
                    linesParam["default"] = 50;
                    QJsonObject props;
                    props["lines"] = linesParam;
                    // ANTS-1392 — caller_cwd anchor for the terminal-state
                    // verbs. Absent, the call refuses tab_or_cwd_required.
                    props["caller_cwd"] = makeCallerCwdReadProp();
                    // ANTS-1500 — since_cursor opt-in for incremental
                    // mode. Absent → legacy raw-text return. Present →
                    // JSON envelope with content+cursor+stale flag.
                    QJsonObject sinceProp;
                    sinceProp["type"] = "string";
                    sinceProp["description"] = QStringLiteral(
                        "Optional. Opaque cursor token from a prior "
                        "response. When present, the server returns "
                        "only content appended since the cursor was "
                        "issued; cursor_stale:true falls back to the "
                        "full window (terminal restart, ring wrap). "
                        "Triggers JSON-envelope response shape; absent "
                        "preserves the legacy raw-text return.");
                    props["since_cursor"] = sinceProp;
                    QJsonObject schema;
                    schema["type"] = "object";
                    schema["properties"] = props;
                    scrollbackTool["inputSchema"] = schema;
                }
                tools.append(scrollbackTool);

                // MCP spec requires every tool to declare an inputSchema
                // (even zero-arg tools — empty object schema). Claude
                // Code's Zod validator rejects the whole tools/list
                // response if any entry omits it, silently registering
                // zero tools.
                QJsonObject emptySchema;
                emptySchema["type"] = "object";

                QJsonObject cwdTool;
                cwdTool["name"] = "get_cwd";
                cwdTool["description"] = QStringLiteral(
                    "Echo `caller_cwd` (your $PWD) back canonical "
                    "(ANTS-1391). Without it the call refuses "
                    "`tab_or_cwd_required` (ANTS-1415).");
                cwdTool["selection_hint"] = QStringLiteral(
                    "Use when you need the canonical form of your "
                    "$PWD (multi-tab disambiguation, symlink resolve). "
                    "Cheap (~100 B).");
                {
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    QJsonObject callerProp;
                    callerProp["type"] = "string";
                    callerProp["description"] = QStringLiteral(
                        "Your $PWD, echoed back canonical. Absent, the "
                        "call refuses `tab_or_cwd_required`.");
                    props["caller_cwd"] = callerProp;
                    schema["properties"] = props;
                    cwdTool["inputSchema"] = schema;
                }
                tools.append(cwdTool);

                QJsonObject sessionTool;
                sessionTool["name"] = "get_session_info";
                sessionTool["description"] = "Get terminal session metadata";
                sessionTool["selection_hint"] = QStringLiteral(
                    "Use to read the focused tab's Claude state "
                    "(context_percent, current_tool, changed_files) and the "
                    "server build (~450 B). No caller_cwd anchor, so it may "
                    "not be your tab; the list of tabs is tab_list.");
                sessionTool["inputSchema"] = emptySchema;
                tools.append(sessionTool);

                QJsonObject lastCmdTool;
                lastCmdTool["name"] = "get_last_command";
                lastCmdTool["description"] = QStringLiteral(
                    "Get the last command's exit code and output "
                    "(via shell integration). Optional `mode` — "
                    "\"full\" (default) returns {exit_code, output, "
                    "failed}; \"summary\" (ANTS-1503) returns "
                    "{exit_code, line_count, last_20[], ms, failed} "
                    "— skip the full body when you only need "
                    "exit + tail + duration. exit_code and failed "
                    "are null when the shell reported no exit code. ")
                    + callerCwdSuffix();
                lastCmdTool["selection_hint"] = QStringLiteral(
                    "Use after a shell command to inspect exit code "
                    "+ output without scraping scrollback. Requires "
                    "OSC 133 shell integration. Prefer mode:summary "
                    "for status checks (≤500 bytes vs full mode's "
                    "1-4 KiB).");
                {
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    props["caller_cwd"] = makeCallerCwdReadProp();
                    QJsonObject modeProp;
                    modeProp["type"] = "string";
                    QJsonArray modeEnum;
                    modeEnum.append("full");
                    modeEnum.append("summary");
                    modeProp["enum"] = modeEnum;
                    modeProp["description"] = QStringLiteral(
                        "Response shape. \"full\" (default) — "
                        "{exit_code, output, failed}. \"summary\" — "
                        "{exit_code, line_count, last_20[], ms, "
                        "failed}.");
                    props["mode"] = modeProp;
                    schema["properties"] = props;
                    lastCmdTool["inputSchema"] = schema;
                }
                tools.append(lastCmdTool);

                QJsonObject envTool;
                envTool["name"] = "get_environment";
                envTool["description"] = QStringLiteral(
                    "Get shell environment info (PATH, virtualenv, "
                    "key env vars). ") + callerCwdSuffix();
                envTool["selection_hint"] = QStringLiteral(
                    "Use when env vars matter for the diagnosis "
                    "(PATH resolution, language venv, terminal "
                    "type). Read-only.");
                {
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    props["caller_cwd"] = makeCallerCwdReadProp();
                    props["etag_match"] = makeEtagMatchProp();   // ANTS-1499
                    props["fields"] = makeFieldsProp();          // ANTS-1720
                    props["compact"] = makeCompactProp();        // ANTS-2091
                    schema["properties"] = props;
                    envTool["inputSchema"] = schema;
                }
                tools.append(envTool);

                // ANTS-1244 — surface 3 existing remote-control verbs
                // as MCP tools so a Claude session in an Ants tab can
                // query terminal state via tool-call rather than
                // `Bash`/`Read`. See docs/specs/ANTS-1244-surface-3-existing-remote-control.md.
                QJsonObject tabListTool;
                tabListTool["name"] = "tab_list";
                tabListTool["description"] = QStringLiteral(
                    "List all open terminal tabs in this Ants instance. Each tab: "
                    "{index, title, cwd, shell_pid, claude_running, color}, plus, "
                    "for a tracked Claude session, claude_state "
                    "(not_running|idle|thinking|tool_use|compacting|prompting), "
                    "awaiting_input, and plan_mode / auditing / tool when set. "
                    "Envelope: {ok:true, tabs:[...]}.");
                tabListTool["detail"] = QStringLiteral(
                    "List all open terminal tabs in this Ants instance. "
                    "Each tab: {index, title, cwd, shell_pid, "
                    "claude_running, color}. When a tab runs a tracked "
                    "Claude session it also carries (ANTS-1865) "
                    "`claude_state` (not_running|idle|thinking|tool_use|"
                    "compacting|prompting), `awaiting_input` (bool — true "
                    "with prompting: Claude waits on the user for a "
                    "permission, a question or a plan, as the red tab "
                    "shows), and the lean overlays `plan_mode` / `auditing` "
                    "(emitted only when true) + `tool` (the active tool name "
                    "when tool_use) — so a session can verify the per-tab "
                    "Claude dot/prompt state programmatically instead of "
                    "eyeballing the tab strip. Envelope: {ok:true, tabs:[…]}.");
                tabListTool["selection_hint"] = QStringLiteral(
                    "Use when several Ants tabs may exist and you must pick "
                    "one (cross-tab queries): each tab's index, title, cwd "
                    "and Claude state. Output grows per tab; pass "
                    "fields=[...] to trim. No caller_cwd anchor.");
                // ANTS-1499 — tab_list opts into the etag pattern so
                // a session polling for "did a tab appear?" pays the
                // full envelope only on the change. Schema carries
                // `etag_match` only — no other inputs.
                {
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    props["etag_match"] = makeEtagMatchProp();
                    props["fields"] = makeFieldsProp();          // ANTS-1720
                    props["compact"] = makeCompactProp();        // ANTS-2091
                    schema["properties"] = props;
                    tabListTool["inputSchema"] = schema;
                }
                tools.append(tabListTool);

                QJsonObject getTextTool;
                getTextTool["name"] = "get_text";
                getTextTool["description"] = QStringLiteral(
                    "Read trailing scrollback lines from a tab. Pass "
                    "`tab` (explicit index) or `caller_cwd` (your $PWD — "
                    "ANTS-1392, anchors to your tab when `tab` is "
                    "omitted); with neither it refuses "
                    "tab_or_cwd_required. Optional `lines` (default 100, capped at "
                    "10000). Returns {ok, text, lines, bytes}. Refuses "
                    "`no_window` when no terminal resolves.");
                getTextTool["selection_hint"] = QStringLiteral(
                    "Use when you need a specific tab's trailing "
                    "scrollback (not your own). Prefer get_scrollback "
                    "for your own tab; this one targets `tab` index.");
                {
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    QJsonObject tabProp;   tabProp["type"]   = "integer";
                    QJsonObject linesProp; linesProp["type"] = "integer";
                                           linesProp["default"] = 100;
                    props["tab"]   = tabProp;
                    props["lines"] = linesProp;
                    {
                        QJsonObject p; p["type"] = "integer";
                        p["description"] = QStringLiteral(
                            "Cap on the returned text in UTF-8 bytes, after "
                            "secret redaction (default 1 MiB). Past it the "
                            "head is dropped.");
                        props["max_bytes"] = p;
                    }
                    // ANTS-1392 — caller_cwd anchor for the no-`tab`
                    // path. Absent with no `tab`, the call refuses
                    // tab_or_cwd_required.
                    props["caller_cwd"] = makeCallerCwdReadProp();
                    schema["properties"] = props;
                    getTextTool["inputSchema"] = schema;
                }
                tools.append(getTextTool);

                // ANTS-1301 — recent_errors: scan recent scrollback for
                // structured compile/test/runtime errors.
                {
                    QJsonObject t;
                    t["name"] = "recent_errors";
                    t["description"] = QStringLiteral(
                        "Scan the most recent N lines of a terminal's "
                        "scrollback for structured errors — GCC/clang "
                        "`error:`, ruff/flake8 `file:line:col: CODE`, "
                        "`lua: file:line:`, ctest `(Failed)`/`***Failed`, "
                        "and Python tracebacks. Returns {ok, errors:["
                        "{category, file?, line?, column?, message, "
                        "text}], errors_count, lines_scanned, "
                        "truncated}. `category` is compiler/lint/lua/"
                        "test/python. `seen_before` can suggest past fixes "
                        "for recurring failures. Optional `tab` (explicit index), "
                        "`caller_cwd` (anchors to your tab when `tab` "
                        "is omitted), `lines` (default 500, cap 10000), "
                        "`max_results` (default 50, cap 1000 — keeps the "
                        "newest when capped). Refuses `no_window` when "
                        "no terminal resolves.");
                    t["detail"] = QStringLiteral(
                        "Use this instead of running the command again or reading the whole "
                        "buffer with get_text. With command history on, caller_cwd and no "
                        "explicit tab, we check up to 50 distinct unresolved project failures "
                        "from the last 24 hours, excluding exits 130 and 143. seen_before lists "
                        "the five newest matches to earlier errors followed by a pass of the "
                        "same command in the same folder. "
                        "Each has command, fingerprint, last_seen (UTC) and, when available, "
                        "fixed_by with a short commit ID, subject, up to five files and "
                        "files_total if more changed. fix_lookup is timed_out if the shared "
                        "Git time limit expired. Timing suggests a likely fix but cannot prove it.");
                    t["selection_hint"] = QStringLiteral(
                        "Use right after a build/test/lint command "
                        "fails — far cheaper than get_text + eyeballing. "
                        "For the structured ctest summary of a recorded "
                        "run, prefer test_results.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    {
                        QJsonObject p; p["type"] = "integer";
                        p["description"] = QStringLiteral(
                            "Explicit tab index. Omit to use your own "
                            "tab (via caller_cwd).");
                        props["tab"] = p;
                    }
                    {
                        QJsonObject p; p["type"] = "integer";
                        p["default"] = 500;
                        p["description"] = QStringLiteral(
                            "Trailing scrollback lines to scan "
                            "(default 500, cap 10000).");
                        props["lines"] = p;
                    }
                    {
                        QJsonObject p; p["type"] = "integer";
                        p["description"] = QStringLiteral(
                            "Cap on errors[] (default 50, cap 1000); "
                            "the newest are kept when capped. "
                            "errors_count carries the pre-cap total.");
                        props["max_results"] = p;
                    }
                    props["caller_cwd"] = makeCallerCwdReadProp();
                    schema["properties"] = props;
                    t["inputSchema"] = schema;
                    tools.append(t);
                }

                // ANTS-1312 — last_selection: return the focused (or
                // routed) terminal's current selection text.
                {
                    QJsonObject t;
                    t["name"] = "last_selection";
                    t["description"] = QStringLiteral(
                        "Return your tab's (or `tab`'s) terminal's "
                        "current selection text — the text the user "
                        "highlighted with the mouse. Use this instead "
                        "of walking the scrollback to find the error / "
                        "stack trace / config snippet the user is "
                        "pointing at. Saves the equivalent of a "
                        "`get_text lines=500` round-trip whenever the "
                        "context Claude needs is the same text the "
                        "user just selected. Returns {ok, "
                        "has_selection, text, length, bytes, truncated}. When the "
                        "user has no active selection, `has_selection` "
                        "is false and `text` is the empty string. "
                        "Optional `tab` (explicit index), `caller_cwd` "
                        "(anchors to your tab when `tab` is omitted). "
                        "Refuses `no_window` when no terminal "
                        "resolves.");
                    t["selection_hint"] = QStringLiteral(
                        "Use when the user says \"this\" / \"that "
                        "error\" / \"the line I selected\" — far "
                        "cheaper than scanning scrollback. For a "
                        "structured error block from a recent build, "
                        "prefer recent_errors.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    {
                        QJsonObject p; p["type"] = "integer";
                        p["description"] = QStringLiteral(
                            "Explicit tab index. Omit to use your own "
                            "tab (via caller_cwd).");
                        props["tab"] = p;
                    }
                    {
                        // ANTS-5098 — the same cap and trim as get_text.
                        QJsonObject p; p["type"] = "integer";
                        p["description"] = QStringLiteral(
                            "Cap on the returned text in UTF-8 bytes, applied "
                            "after secret redaction, as get_text's max_bytes. "
                            "Past it the head is dropped behind a truncation "
                            "sentinel and truncated is true.");
                        props["max_bytes"] = p;
                    }
                    props["caller_cwd"] = makeCallerCwdReadProp();
                    schema["properties"] = props;
                    t["inputSchema"] = schema;
                    tools.append(t);
                }
}

}  // namespace claudeintegrationdetail
