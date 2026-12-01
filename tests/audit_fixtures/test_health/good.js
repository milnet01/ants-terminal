// Lines the test_health rule MUST NOT match (ANTS-7163): a name that only
// ends in "it" or "test" is not a test call.
const rows = audit.skip(1);
const recent = latest.only(rows);
