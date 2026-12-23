// Fixture: perf_qfontmetrics_construction (audit_rules.json). Lines the rule leaves alone.

static void draw(const QFont &font, const QFontMetrics &shared) {
    int h = shared.height();
    int w = QFontMetrics(font).height();          // a temporary, not a local
    QFontMetrics once(font);                      // perf-hoist-ok
}
