// Fixture: perf_debuglog_in_vt_hot_path (audit_rules.json). Lines the rule reports.

static void parse(char c) {
    DBGLOG(DebugLog::VT, "byte %d", c);           // @expect perf_debuglog_in_vt_hot_path
}
