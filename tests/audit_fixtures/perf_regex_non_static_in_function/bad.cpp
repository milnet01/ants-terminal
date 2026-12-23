// Fixture: perf_regex_non_static_in_function (audit_rules.json). Lines the rule reports.

static void parse(const QString &s) {
    // The rule drops any line holding "static", its own id included, so the
    // marker sits above the line it expects.
    // @expect perf_regex_non_static_in_function
    QRegularExpression rx(QStringLiteral("a+"));
}
