// Ants Terminal's add-on for Claude Code. Claude Code loads it in every session
// started in an Ants tab, and loads it again when a file here changes. This
// file only puts each feature's functions on their hooks.

import {
  aroundCall, attachmentFailed, callFailed, hideAttachment, hideRow, rowFailed,
} from './masking.js'
import { noteLimits } from './limits.js'

export function register(on) {
  // ANTS-7225 — hide secret values from Claude. Each hook carries a .catch:
  // Claude Code skips a hook that fails without one.
  on('session.append', hideRow).catch(rowFailed)
  on('prompt.attachment', hideAttachment).catch(attachmentFailed)
  on('tool.call', aroundCall).catch(callFailed)

  // ANTS-5182 — how much of the plan is used, for the status bar.
  on('session.measure', noteLimits)
}
