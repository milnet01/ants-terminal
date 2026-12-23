// Fixture: perf_vector_insert_erase_in_loop (audit_rules.json). Lines the rule leaves alone.

static void scroll(std::vector<int> &rows, int i) {
    std::rotate(rows.begin(), rows.begin() + i, rows.end());
    rows.erase(rows.begin());
    rows.erase(rows.begin() + i);                 // perf-rotate-ok
}
