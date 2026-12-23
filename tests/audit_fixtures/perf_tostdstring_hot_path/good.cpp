// Fixture: perf_tostdstring_hot_path (audit_rules.json). Lines the rule leaves alone.

static void feed(const QString &s) {
    const QByteArray a = s.toUtf8();
    const QString b = QString::fromStdString(a.toStdString());  // perf-utf8-ok
}
