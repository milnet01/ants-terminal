// Fixture for the test_health rule: Jasmine / Mocha focus and skip markers.
fit('runs alone', () => {});                 // @expect test_health
xit('is skipped', () => {});                 // @expect test_health
xdescribe('skipped suite', () => {});        // @expect test_health
  it.only('runs alone too', () => {});       // @expect test_health
