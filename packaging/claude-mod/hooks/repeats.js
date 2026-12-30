// ANTS-5164 — notices that Claude goes round in circles: the same call with the
// same answer, over and over. Claude reads a line about it, and Ants tells the
// user (src/claudeaddon.cpp).
// Contract: tests/features/claude_repeats/spec.md.

import { chatFile } from './context.js'
import { readSettings, settings } from './settings.js'

const ALIKE = 3            // so many calls alike are a circle
const RECENT = 10          // among so many calls. A call that works may be made again later
const RECENT_FAILED = 50   // and one that fails, among these: the edits between changed nothing
const MOST_LOOPS = 40      // the main loop and its subagents
// Asking again is how these wait.
const WAITS = new Set(['Monitor', 'TaskOutput', 'BashOutput', 'ScheduleWakeup'])

// 'main' or a subagent's id -> { calls, script }: its last calls, oldest first,
// and how many scripts it ran, where Claude calls its tools from scripts (Code Mode).
const loops = new Map()

function loopOf(agentId) {
  const id = agentId ?? 'main'
  const loop = loops.get(id) ?? { calls: [], script: 0 }
  loops.delete(id)   // set again as the newest, so the oldest goes first
  loops.set(id, loop)
  if (loops.size > MOST_LOOPS) loops.delete(loops.keys().next().value)
  return loop
}

// Two sums and the length stand for a text: an answer can be long.
export function sumOf(text) {
  let a = 1, b = 2
  for (let i = 0; i < text.length; i++) {
    const c = text.charCodeAt(i)
    a = Math.imul(a ^ c, 2654435761)
    b = Math.imul(b ^ c, 1597334677)
  }
  return [text.length, a, b].join(':')
}

// An error's text without what differs at every run: how long it took, the time
// of day, an address in memory.
function steady(text) {
  return text.replace(/(?<![\w.])(?:\d+(?:\.\d+)?\s?(?:ms|s|secs?|seconds?|m|mins?|minutes?|h|hours?))+\b|(?<!\d)\d\d:\d\d:\d\d(?:\.\d+)?|\b0x[0-9a-f]+\b/gi, '~')
}

// The pictures in a result, which its text leaves out.
function picturesIn(result) {
  let found = ''
  JSON.stringify(result, (key, value) => {
    if ((key === 'base64' || key === 'data') && typeof value === 'string') found += value
    return value
  })
  return found
}

// The same for two calls that ask the same and are answered the same. The
// description is Claude's own words for the user, and it words them anew.
function sumOfCall({ tool_use_id, agentId, requestMeta, description, ...call }, { deny, text, result }, failed) {
  const said = deny ?? text ?? JSON.stringify(result) ?? ''
  return [JSON.stringify(call), failed ? steady(said) : said, picturesIn(result)].map(sumOf).join(' ')
}

async function tellAnts($, tool) {
  await $.fs.write(chatFile($, await $.session.id() + '.repeat'), tool)
}

// The answer, with a line for Claude where this call closes a circle.
export async function noticeRepeat($, e, answer) {
  await readSettings($)
  if (!settings.warnRepeats || WAITS.has(e.tool)) return answer
  const failed = answer.isError === true || answer.deny !== undefined
  const sum = sumOfCall(e, answer, failed)
  const loop = loopOf(e.agentId)
  const { script } = loop
  const isSame = call => call.sum === sum

  // A script may ask again and again to wait for something: that is once.
  if (script && loop.calls.some(call => isSame(call) && call.script === script)) return answer
  // What works and may have changed something is a reason to look again.
  if (!failed && !answer.isReadOnly) loop.calls = loop.calls.filter(call => call.failed || isSame(call))
  loop.calls = [...loop.calls, { sum, failed, script }].slice(-RECENT_FAILED)
  if (loop.calls.slice(failed ? -RECENT_FAILED : -RECENT).filter(isSame).length < ALIKE) return answer
  loop.calls = loop.calls.filter(call => !isSame(call))

  void tellAnts($, e.tool).catch(() => {})
  const line = 'Ants, the terminal this session runs in, noticed: you keep making this same call, and the answer stays the same. ' +
    'Do not make it again until something it depends on has changed. If you are waiting for something, wait longer in one go. ' +
    'Otherwise try another way, or tell the user what stops you.'
  return answer.deny === undefined
    ? { ...answer, context: [...(answer.context ?? []), line] }
    : { deny: answer.deny + '\n' + line }
}

// The user spoke, or a check they set up is due: doing something once more may
// be what they asked for.
export function noteUserSpoke($, e, next) {
  if (['composer', 'bridge', 'sdk', 'scheduled-trigger'].includes(e.origin?.kind)) loopOf().calls = []
  return next(e)
}

export function noteScript($, e, next) {
  loopOf(e.agentId).script++
  return next(e)
}
