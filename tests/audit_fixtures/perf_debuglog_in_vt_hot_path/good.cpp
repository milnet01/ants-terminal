// Fixture: perf_debuglog_in_vt_hot_path (audit_rules.json). Lines the rule leaves alone.

static void parse(char c) {
    if (DebugLog::enabled(DebugLog::VT)) emitByte(c);
    DBGLOG(DebugLog::VT, "rare %d", c);           // perf-log-ok
}
