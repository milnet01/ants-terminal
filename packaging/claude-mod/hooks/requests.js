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
const compacting = new Set()

// Claude Code refuses to compact while a turn runs. The request then waits, and
// noteState() tries again. By then /clear may have started another chat.
async function compactIfAsked($) {
  const id = toCompact
  if (!id || compacting.has(id)) return
  const current = await $.session.id()
  if (toCompact !== id || compacting.has(id)) return
  if (current !== id) {
    toCompact = ''
    return
  }

  compacting.add(id)
  let failure
  try {
    const result = await $.session.compact()
    if (result && 'skip' in result) {
      failure = typeof result.skip === 'string' && result.skip.trim() ? result.skip : 'compaction was skipped'
    }
  } catch (error) {
    failure = String(error?.message ?? error)
    if (/turn is running/i.test(failure)) return
  } finally {
    compacting.delete(id)
  }

  if (toCompact === id) toCompact = ''
  if (failure !== undefined) {
    const reason = failure.replace(/[\s\u0085]+/g, ' ').trim().slice(0, 200)
    try {
      await $.ui?.toast?.('Ants could not compact this chat: ' + (reason || 'no reason given'))
    } catch {
      // Some sessions cannot show toasts.
    }
  }
}

async function act($, line) {
  if (line.startsWith('compact ') && compacting.has(line.slice('compact '.length))) return
  const id = await $.session.id()
  if (line === 'compact ' + id && !compacting.has(id)) {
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
