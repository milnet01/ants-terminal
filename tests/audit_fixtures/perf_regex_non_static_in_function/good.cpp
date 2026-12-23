// Fixture: perf_regex_non_static_in_function (audit_rules.json). Lines the rule leaves alone.

static void parse(const QString &s) {
    static const QRegularExpression rx(QStringLiteral("a+"));
    const QRegularExpressionMatch m = rx.match(s);
    QRegularExpression once(s);                   // perf-compile-ok
}
