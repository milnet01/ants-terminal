// ANTS-7212 — the status bar's Compact button. Ants adds a line to one file,
// the id of the session to shrink; every session hears every line and acts on
// its own. Nothing is typed into the terminal. Ants writes the file in
// src/claudecompact.cpp. Contract: tests/features/claude_compact_button/spec.md.

let isListening = false
let askedFor = ''   // the session id a request still waits for

// Claude Code refuses to compact while a turn runs. The request then waits, and
// noteState() tries again. By then /clear may have started another chat.
async function compactIfAsked($) {
  const id = askedFor
  if (!id || id !== await $.session.id()) return
  askedFor = ''
  await $.session.compact().catch(error => {
    if (/turn is running/i.test(String(error?.message ?? error))) askedFor = id
  })
}

async function hearRequests($) {
  // -n 0: only what is asked from now on. -F: the file may not exist yet.
  const lines = $.process.spawn({ argv: ['tail', '-q', '-n', '0', '-F', $.plugin.root + '/../compact-requests'] })
  let rest = ''
  for await (const { stream, text } of lines) {
    if (stream === 'stderr') continue   // tail says so when the file is not there yet
    const ids = (rest + text).split('\n')
    rest = ids.pop()
    const id = await $.session.id()
    if (!ids.includes(id)) continue
    askedFor = id
    void compactIfAsked($)
  }
}

function startListening($) {
  if (isListening) return
  isListening = true
  void hearRequests($).catch(() => {}).finally(() => { isListening = false })
}

export function listen($, e, next) {
  startListening($)
  return next(e)
}

export function noteState($, e, next) {
  startListening($)   // again, where tail has ended
  if (e.status === 'idle') void compactIfAsked($)
  return next(e)
}

// The chat shrank some other way, so the request is met.
export function noteCompact($, e, next) {
  if (!e.agentId && e.trigger !== 'precompute') askedFor = ''
  return next(e)
}
