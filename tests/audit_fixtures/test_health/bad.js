// Fixture for the test_health rule: Jasmine / Mocha focus and skip markers.
fit('runs alone', () => {});                 // @expect test_health
xit('is skipped', () => {});                 // @expect test_health
xdescribe('skipped suite', () => {});        // @expect test_health
  it.only('runs alone too', () => {});       // @expect test_health
// ANTS-7163 — a call at a line's start, and Jest's focus and skip calls.
it.only('first in the file', () => {});      // @expect test_health
describe.only('focused suite', () => {});    // @expect test_health
test.only('jest focus', () => {});           // @expect test_health
test.skip('jest skip', () => {});            // @expect test_health
