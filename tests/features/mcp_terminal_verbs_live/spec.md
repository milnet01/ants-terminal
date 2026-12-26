# The terminal-reading MCP verbs on a live window

ANTS-1604.

## Contract

A call on the window's own MCP socket, routed by `caller_cwd`:

1. **`get_cwd`** returns the matching tab's folder, and refuses with
   `no_terminal` when no tab is in `caller_cwd`.
2. **`get_last_command`** returns the last command's output and exit code, and
   its last lines with `mode: "summary"`. No line ends in padding spaces.
3. **`get_environment`** returns the shell's listed variables and no other
   variable.
4. **`get_text`** returns the screen text of the tab.

## Test

`test_mcp_terminal_verbs_live.cpp` (`test_claude`) opens a real offscreen
`MainWindow` with its folders under a temporary directory, and a tab running
`/bin/sh`. Its commands print the OSC 133 markers themselves.
