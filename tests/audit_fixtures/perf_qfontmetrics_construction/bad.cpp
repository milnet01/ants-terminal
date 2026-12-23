// Fixture: perf_qfontmetrics_construction (audit_rules.json). Lines the rule reports.

static void draw(const QFont &font) {
    QFontMetrics fm(font);                        // @expect perf_qfontmetrics_construction
    QFontMetrics again (font);                    // @expect perf_qfontmetrics_construction
}
