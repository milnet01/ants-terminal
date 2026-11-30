// Lines the test_health rule MUST NOT match (ANTS-6896). A member or
// qualified call named fit is not a focused test, a comment naming the
// GTEST_SKIP macro skips nothing, and DISABLED_ outside a TEST name is
// an ordinary identifier.

TEST(Curve, FitsALine) {
    const double slope = CurveFitter::fit(xs, ys);
    const double other = fitter->fit(xs, ys);
    const double third = model.fit(xs, ys);
    const int gain = benefit(slope);
    // see the GTEST_SKIP below in the other file
    EXPECT_NE(state, DISABLED_STATE);
}
