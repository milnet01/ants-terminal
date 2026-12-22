# plugin_io_events — feature conformance

Contract: [`docs/specs/ANTS-4272-plugin-io-events.md`](../../../docs/specs/ANTS-4272-plugin-io-events.md)
§ 3, INV-1 to INV-10. This test holds no invariant of its own; each `TEST`
names the INV it checks.

Plugins can now see terminal output, finished lines, shell prompts and keys.
Output and keys need a permission the user grants once per plugin, and keys
are never passed on while a password is being typed.

One case is about the grid, not about plugins (ANTS-7083):
`PluginIoEvents.Ants7083BareDIsUnknown` checks that an OSC 133 D with no
exit code, or one that does not parse, still closes the command and leaves
its prompt region's exit status unknown.
