// What Ants asks its Claude Code sessions to do (ANTS-7212, ANTS-6727, ANTS-5174). Ants adds
// a line to one file, and every session hears every line:
//   compact <session id>   shrink that session's chat
//   reconnect              start the Ants MCP server again, in every session
//   context <session id> <ask>   write down what fills that session's context
// Nothing is typed into the terminal. Ants writes the file in src/claudeaddon.cpp.
// Contracts: tests/features/claude_compact_button/spec.md,
// tests/features/claude_mcp_reconnect/spec.md and
// tests/features/claude_context_report/spec.md.

import { tellWhatFillsIt, tellWindow } from './context.js'

let isListening = false
let toCompact = ''   // the session id a request still waits for

// Claude Code refuses to compact while a turn runs. The request then waits, and
// noteState() tries again. By then /clear may have started another chat.
async function compactIfAsked($) {
  const id = toCompact
  if (!id || id !== await $.session.id()) return
  toCompact = ''
  await $.session.compact().catch(error => {
    if (/turn is running/i.test(String(error?.message ?? error))) toCompact = id
  })
}

async function act($, line) {
  const id = await $.session.id()
  if (line === 'compact ' + id) {
    toCompact = id
    await compactIfAsked($)
  }
  const question = 'context ' + id + ' '
  if (line.startsWith(question)) await tellWhatFillsIt($, line.slice(question.length))
  // Claude Code itself holds the command until the turn ends. 'ants' is the name
  // Ants registers its server under (src/claudesetup.cpp).
  if (line === 'reconnect') await $.command.run({ command: 'mcp', args: 'reconnect ants' })
}

async function hearRequests($) {
  // -n 0: only what is asked from now on. -F: the file may not exist yet.
  const pieces = $.process.spawn({ argv: ['tail', '-q', '-n', '0', '-F', $.plugin.root + '/../session-requests'] })
  let rest = ''
  for await (const { stream, text } of pieces) {
    if (stream === 'stderr') continue   // tail says so when the file is not there yet
    const lines = (rest + text).split('\n')
    rest = lines.pop()
    for (const line of new Set(lines)) void act($, line).catch(() => {})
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
  if (e.status === 'idle') {
    tellWindow($)
    void compactIfAsked($)
  }
  return next(e)
}

// The chat shrank some other way, so the request is met.
export function noteCompact($, e, next) {
  if (!e.agentId && e.trigger !== 'precompute') toCompact = ''
  return next(e)
}
