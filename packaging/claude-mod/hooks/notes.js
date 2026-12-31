// ANTS-5185 — gives Claude the notes the user keeps for the project on Ants's
// Notes page (src/claudenotespage.cpp), with the user's next message.
// Contract: tests/features/claude_notes/spec.md.

import { chatFile } from './context.js'
import { sumOf } from './repeats.js'

const MOST = 8000   // characters. The page says so when there are more

let shrunk = ''   // a chat whose summary may have left the notes out

// The project Claude was started in, as on the Notes page. Asked once: Claude's own
// cd moves the session's folder, and not the tab's.
let project

// What to tell Claude, if anything. A record beside the chat's other files says
// which notes it was given, so that a resumed chat hears of a change.
async function newsOf($) {
  const chat = await $.session.id()
  const record = chatFile($, chat + '.notes')
  const given = await $.fs.read(record).catch(() => '')
  project ??= (await $.session.repo())?.root ?? await $.session.cwd()
  const notes = (await $.fs.read($.plugin.root + '/../notes' + project + '/notes.md')).trim()
  const sum = notes && sumOf(notes)
  if (sum === given && !(notes && shrunk === chat)) return
  const line = !notes ? "The user has emptied their notes for this project. What the earlier notes said no longer holds."
    : "The user's notes for this project, kept on Ants Terminal's Notes page"
      + (given ? '. They replace any earlier ones' : '') + ':\n\n' + notes.slice(0, MOST)
  return { line, record, sum }
}

export async function giveNotes($, e, next) {
  // No notes file is the usual case, and says nothing.
  const news = await newsOf($).catch(() => undefined)
  if (!news) return next(e)
  const sent = await next({ ...e, context: [...(e.context ?? []), news.line] })
  // A message can be stopped on its way. Then the next one carries the notes.
  if (sent.context?.includes(news.line)) {
    shrunk = ''
    await $.fs.write(news.record, news.sum).catch(() => {})
  }
  return sent
}

export async function noteShrunk($, e, next) {
  if (!e.agentId && e.trigger !== 'precompute') shrunk = await $.session.id().catch(() => '')
  return next(e)
}
