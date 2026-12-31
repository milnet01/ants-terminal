// Ants Terminal's add-on for Claude Code. Claude Code loads it in every session
// started in an Ants tab, and loads it again when a file here changes. This
// file only puts each feature's functions on their hooks.
//
// A function that takes $ is written `function name($) {}`: for one written
// `name = $ =>` and reached through an import, Claude Code refuses the whole
// add-on, secret masking included.

import {
  aroundCall, attachmentFailed, callFailed, hideAttachment, hideRow, rowFailed,
} from './masking.js'
import { noteLimits } from './limits.js'
import { giveNotes, noteShrunk } from './notes.js'
import { noteRan, offerPermission } from './permission.js'
import { noteScript, noticeRepeat, noteUserSpoke } from './repeats.js'
import { listen, noteCompact, noteState } from './requests.js'

// The repeats come after the masking. A failure there must not reach callFailed,
// which withholds the answer.
async function onCall($, e, next) {
  const answer = await aroundCall($, e, next)
  return noticeRepeat($, e, answer).catch(() => answer)
}

function onPrompt($, e, next) {
  return noteUserSpoke($, e, asked => giveNotes($, asked, next))
}

function onCompact($, e, next) {
  return noteCompact($, e, passed => noteShrunk($, passed, next))
}

export function register(on) {
  // ANTS-7225 — hide secret values from Claude. Each hook carries a .catch:
  // Claude Code skips a hook that fails without one.
  on('session.append', hideRow).catch(rowFailed)
  on('prompt.attachment', hideAttachment).catch(attachmentFailed)
  on('tool.call', onCall).catch(callFailed)

  // ANTS-5185 — give Claude the user's notes for the project. ANTS-5164 — say so
  // when Claude goes round in circles; onCall has the rest.
  on('prompt.submit', onPrompt)
  on('tool.call', { tool: 'REPL' }, noteScript)

  // ANTS-5182 — how much of the plan is used, for the status bar.
  on('session.measure', noteLimits)

  // ANTS-7212, ANTS-6727, ANTS-5174 — what Ants asks: compact the chat,
  // reconnect Ants MCP, say what fills the chat.
  on('session.start', listen)
  on('session.state', noteState)
  on('session.compact', onCompact)

  // ANTS-8109 — answer a permission question from Ants's desktop notice.
  on('classic.PermissionRequest', offerPermission)
  on('classic.PostToolUse', noteRan)
  on('classic.PostToolUseFailure', noteRan)
}
