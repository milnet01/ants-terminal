// ANTS-5182 — tells Ants how much of the Claude plan is used, for its status
// bar. Every session writes the same file and the newest reading stands: the
// limits belong to the account, not the session. Ants reads it in src/planusage.cpp.
// Contract: tests/features/plan_usage/spec.md.

export async function noteLimits($, e, next) {
  // Without a subscription there are no limits; another session's stay.
  if (e.changed.includes('rateLimits') && e.rateLimits.length)
    // Beside this folder, not in it: a change inside reloads the add-on. A
    // failed write only leaves the status bar on the reading before.
    await $.fs.write($.plugin.root + '/../plan-usage.json', JSON.stringify({ rateLimits: e.rateLimits })).catch(() => {})
  return next(e)
}
