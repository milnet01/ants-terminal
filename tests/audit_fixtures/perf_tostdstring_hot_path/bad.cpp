// Fixture: perf_tostdstring_hot_path (audit_rules.json). Lines the rule reports.

static void feed(const QString &s) {
    std::string a = s.toStdString();              // @expect perf_tostdstring_hot_path
}
