// Fixture for the test_health rule: C++ markers that reduce coverage.
// Each flagged line carries an expect marker naming the rule.

TEST(Curve, NeedsData) {
    GTEST_SKIP() << "no data";              // @expect test_health
}

TEST(Curve, DISABLED_Slow) {}              // @expect test_health
TEST_F(DISABLED_Suite, Case) {}            // @expect test_health

void Probe::run() {
    QSKIP("needs a display");               // @expect test_health
}
