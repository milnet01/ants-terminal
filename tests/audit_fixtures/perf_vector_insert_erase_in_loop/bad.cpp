// Fixture: perf_vector_insert_erase_in_loop (audit_rules.json). Lines the rule reports.

static void scroll(std::vector<int> &rows, int i) {
    rows.erase(rows.begin() + i);                 // @expect perf_vector_insert_erase_in_loop
    rows.insert(rows.begin() +i, 0);              // @expect perf_vector_insert_erase_in_loop
}
