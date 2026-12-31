// ANTS-8109 — lets the user answer a permission question from Ants's desktop
// notice. The question goes to Ants with a token made for it. Ants's answer
// names that token, so it can reach no other question. The question stays on
// the screen meanwhile, and whoever answers first decides.
// Ants's half: src/permissionask.cpp, src/permissionnotices.cpp.
// Contract: tests/features/claude_permission_notice/spec.md.

import { hideIn } from './masking.js'
import { configHome } from './settings.js'

const MOST = 1000   // characters of one value. A notice shows far less, and Ants offers no Allow for a cut command
const NOT_YES_OR_NO = ['AskUserQuestion', 'ExitPlanMode']

const asked = new Map()   // token -> what was asked, while Ants has the question

const whatIsAsked = e => JSON.stringify([e.agent_id, e.tool_name, e.tool_input])

function shorten(value) {
  if (typeof value === 'string') return value.slice(0, MOST)
  return JSON.stringify(value ?? null).length > MOST ? null : value
}

// Over Ants's own socket, so no other program reads the token before it is used.
// False where no Ants heard it.
async function tellAnts($, message) {
  const forwarder = await configHome($) + '/ants-terminal/hooks/claude-forward.sh'
  const { exitCode } = await $.process.run([forwarder, '--must-arrive'], { stdin: JSON.stringify(message) })
  return exitCode === 0
}

async function askAnts($, e, token) {
  // A secret that masking.js put back into a command is in tool_input too.
  const input = await hideIn($, e.tool_input ?? {})
  const tool_input = Object.fromEntries(Object.entries(input).map(([key, value]) => [key, shorten(value)]))
  return tellAnts($, { ants_permission: token, session_id: e.session_id, cwd: e.cwd, tool_name: e.tool_name, tool_input })
}

// Ants also ends the wait, with "none", when the question is answered elsewhere:
// Claude Code does not tell a hook that.
async function hearAnswer($, token) {
  // The -q is last so that Ants does not take this for a session's listener
  // (listens() in src/claudeaddon.cpp).
  const pieces = $.process.spawn({ argv: ['tail', '-n', '20', '-F', $.plugin.root + '/../session-requests', '-q'] })
  let rest = ''
  for await (const { stream, text } of pieces) {
    if (stream === 'stderr') continue
    const lines = (rest + text).split('\n')
    rest = lines.pop()
    for (const line of lines) {
      const [word, name, answer] = line.split(' ')
      if (word === 'answer' && name === token) return answer
    }
  }
}

export async function offerPermission($, e, next) {
  // First the hooks in the user's settings. One may decide, and Ants's own marks
  // the tab as waiting, without which Ants drops the question.
  const settled = await next(e)
  if (settled?.decision || settled?.block || settled?.preventContinuation || NOT_YES_OR_NO.includes(e.tool_name)) return settled
  const token = crypto.randomUUID()
  asked.set(token, whatIsAsked(e))
  try {
    if (!await askAnts($, e, token)) return settled
    const answer = await hearAnswer($, token)
    if (answer === 'allow') return { decision: { behavior: 'allow' } }
    // As "No" on the screen does: Claude stops, and waits for the user.
    if (answer === 'deny') return { decision: { behavior: 'deny', message: "The user refused this from Ants Terminal's notice.", interrupt: true } }
    return settled
  } finally {
    asked.delete(token)
  }
}

// A tool that has run was allowed on the screen, so its question is over. The
// next question can already keep the tab waiting, so Ants would not notice.
export async function noteRan($, e, next) {
  if (asked.size) {
    const ran = whatIsAsked(e)
    const token = [...asked.keys()].find(key => asked.get(key) === ran)
    if (token && asked.delete(token)) tellAnts($, { ants_permission: token, answered: true }).catch(() => {})
  }
  return next(e)
}
