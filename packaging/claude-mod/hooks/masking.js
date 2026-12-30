// ANTS-7225 — hides secret values from Claude, and puts them back when a
// command needs them. Finding and swapping is secrets.js's; this file reads
// the project's .env files and the switch, and answers the hooks register.js
// puts it on. No value may reach a log line, a reason or a context.
// Contract: docs/specs/ANTS-7225-secret-masking-mod.md § 2.4 to § 2.6.

import { BINARY_TYPE, FILE_TOOLS, PUBLISHES, SHELL_SAFE } from './rules.js'
import { createVault, labelsIn, standIn } from './secrets.js'

const SWITCH = 'Settings → General in Ants Terminal turns hiding off, as "claude.mask_secrets": false in its config.json does.'
const UNCHECKED = '[Ants could not check this text for secrets, so it is not shown. ' + SWITCH + ']'

const vault = createVault()
const envFiles = new Map()      // path -> the mtime and size last read
const folders = new Map()       // folder -> { mtimeMs, names of its .env files }
const repoRoots = new Map()     // folder -> the top folder of its working tree
const announced = new Set()     // labels the user was told of
const unreadable = new Set()    // files and folders the user was told cannot be read
const told = new Set()          // loops told what a stand-in is
let config = { checkedAt: 0, stamp: '', on: true }

const stampOf = s => s.mtimeMs + ':' + s.size
const parentOf = path => path.slice(0, Math.max(path.lastIndexOf('/'), 1))

// is_secret() in hooks/ants-env-guard.sh, for a file that exists.
const isEnvName = name => /^\.env(?:\..*)?$/s.test(name) && !/\.(?:example|sample|template|dist)$/.test(name)

async function readSwitch($) {
  if (Math.abs(Date.now() - config.checkedAt) < 1000) return   // the clock can be set back
  const home = (await $.env.get('XDG_CONFIG_HOME')) || (await $.env.get('HOME')) + '/.config'
  const path = home + '/ants-terminal/config.json'
  const found = await $.fs.stat(path).catch(() => undefined)
  const stamp = found ? stampOf(found) : 'none'
  if (stamp !== config.stamp) {
    let on = true
    // A file caught half-written keeps the last answer and is read again.
    try { if (found) on = JSON.parse(await $.fs.read(path))['claude.mask_secrets'] !== false }
    catch { config.checkedAt = Date.now(); return }
    config = { ...config, stamp, on }
  }
  config.checkedAt = Date.now()
}

// The nearest folder up from here that holds .git. $.session.repo() gives a
// linked worktree's main tree instead.
async function topOf($, cwd) {
  for (let at = cwd; ; at = parentOf(at)) {
    if (await $.fs.stat((at === '/' ? '' : at) + '/.git').catch(() => undefined)) return at
    if (at === '/') return cwd
  }
}

// The folders whose .env files count: the working folder, the top folder of
// its repository, and those between.
async function envFolders($) {
  const cwd = await $.session.cwd()
  if (!repoRoots.has(cwd)) repoRoots.set(cwd, await topOf($, cwd))
  const top = repoRoots.get(cwd)
  const out = [cwd]
  if (cwd.startsWith(top + '/')) while (out.at(-1) !== top) out.push(parentOf(out.at(-1)))
  return out
}

function tellUnreadable($, path) {
  if (unreadable.has(path)) return
  unreadable.add(path)
  $.ui.log('Ants could not read ' + path + ', so .env values there are not hidden from Claude.')
}

async function learnEnvFiles($) {
  for (const folder of await envFolders($)) {
    const at = await $.fs.stat(folder).catch(() => undefined)
    if (!at) continue
    if (folders.get(folder)?.mtimeMs !== at.mtimeMs) {
      const entries = await $.fs.list(folder).catch(() => (tellUnreadable($, folder), []))
      folders.set(folder, { mtimeMs: at.mtimeMs, names: entries.map(entry => entry.name).filter(isEnvName) })
    }
    for (const name of folders.get(folder).names) {
      const path = folder + '/' + name
      const found = await $.fs.stat(path).catch(() => undefined)
      if (found?.kind !== 'file' || envFiles.get(path) === stampOf(found)) continue
      try {
        vault.learnEnv(await $.fs.read(path), path)
        envFiles.set(path, stampOf(found))
      } catch { tellUnreadable($, path) }
    }
  }
}

function announce($, labels) {
  for (const label of labels) {
    if (announced.has(label)) continue
    announced.add(label)
    $.ui.log('Ants hid ' + label + ' from Claude.')
  }
}

// The value with every string in it passed through change(). What needed no
// change comes back as the very object it was. An image's bytes are left alone.
function mapText(value, change) {
  if (typeof value === 'string') return change(value)
  if (!value || typeof value !== 'object') return value
  let copy
  for (const [key, was] of Object.entries(value)) {
    if (key === 'base64' || (key === 'data' && BINARY_TYPE.test(value.media_type ?? value.mimeType))) continue
    const now = mapText(was, change)
    if (now === was) continue
    copy ??= Array.isArray(value) ? [...value] : { ...value }
    copy[key] = now
  }
  return copy ?? value
}

// Hides in all of a value's text. over(change) gives the value with change()
// put over its text. Every part is learned from first: the last one can name a
// secret the first one holds.
function hideOver(over, labels) {
  over(text => (vault.learnFrom(text), text))
  const hidden = over(text => {
    const out = vault.swap(text)
    for (const label of out.labels) labels.add(label)
    return out.text
  })
  vault.trim()
  return hidden
}

// The row with change() applied to the parts a hook may rewrite.
function rewriteRow(message, change) {
  const inBlock = block =>
    block.type === 'text' ? { ...block, text: change(block.text) }
      : block.type === 'tool_result' && block.content !== undefined
        ? { ...block, content: typeof block.content === 'string' ? change(block.content) : block.content.map(inBlock) }
        : block
  const out = { ...message, content: message.content.map(inBlock) }
  if (message.data !== undefined) out.data = change(message.data)
  return out
}

export async function hideRow($, e, next) {
  if (e.door === 'response') return next(e)
  await readSwitch($)
  if (!config.on) return next(e)
  await learnEnvFiles($)
  const labels = new Set()
  const message = hideOver(change => rewriteRow(e.message, part => mapText(part, change)), labels)
  if (!labels.size) return next(e)
  announce($, labels)
  return next({ ...e, message })
}

// The user's own words go through unchecked rather than be lost.
export async function rowFailed($, e, next) {
  if (next.called) return next(e)
  if ((e.door === 'prompt' || e.door === 'queue') && ['composer', 'bridge'].includes(e.origin?.kind)) {
    $.ui.log('Ants could not check your message for secrets; Claude got it as you wrote it.')
    return next(e)
  }
  return next({ ...e, message: rewriteRow(e.message, part => (typeof part === 'string' ? UNCHECKED : null)) })
}

export async function hideAttachment($, e, next) {
  const answer = await next(e)
  await readSwitch($)
  if (!config.on || !answer.text) return answer
  await learnEnvFiles($)
  const { text, labels } = vault.hide(answer.text)
  if (!labels.length) return answer
  announce($, labels)
  return { ...answer, text }
}

export async function attachmentFailed() {
  return { text: UNCHECKED }
}

const absolute = async ($, path) => {
  const parts = []
  for (const part of (path.startsWith('/') ? path : (await $.session.cwd()) + '/' + path).split('/')) {
    if (part === '..') parts.pop()
    else if (part && part !== '.') parts.push(part)
  }
  return '/' + parts.join('/')
}

const publishes = command => PUBLISHES.some(({ program, word }) => {
  const at = command.search(program)
  return at >= 0 && word.test(command.slice(at))
})

// How a command can get a value the shell would read as its own: no value and
// nothing a file's name could run may be in the text.
function howToLoad(tool, v) {
  if (v.source !== 'env') return 'Have the command read it from the file or program that holds it.'
  if (/[\x00-\x1f\x7f]/.test(v.file)) return 'Have the program read ' + v.name + ' from its .env file itself.'
  if (tool === 'PowerShell' || v.quote === undefined || v.label !== v.base)
    return 'Have the program read ' + v.name + ' from ' + v.file + ' itself. Loading that file in the shell can change the value.'
  const quoted = text => "'" + text.replaceAll("'", "'\\''") + "'"
  const start = '^[[:space:]]*\\(export[[:space:]]\\{1,\\}\\)\\{0,1\\}' + v.name.replaceAll('.', '\\.') + '[[:space:]]*=[[:space:]]*'
  const clean = v.quote
    ? 's/^.\\([^' + v.quote + ']*\\)' + v.quote + '.*$/\\1/;'
    : 's/[[:space:]]\\{1,\\}#.*$//;s/[[:space:]]*$//;'
  return 'Put this in front of the command, and write "$V", in double quotes, where the stand-in was: V="$(sed -n ' +
    quoted('/' + start + '/{s///;' + clean + 'p;}') + ' ' + quoted(v.file) + ')"'
}

// The input with its stand-ins swapped back where § 2.5 allows: { input,
// notes } or { deny }. notes say which stand-ins stayed as written, and why.
async function restore($, e) {
  const notes = []
  const stay = (labels, why) => {
    if (labels.length) notes.push([...new Set(labels)].map(standIn).join(', ') + ' stayed as written: ' + why)
  }
  const unknown = labels => labels.filter(label => !vault.get(label))
  const known = labels => labels.filter(label => vault.get(label))
  const NOT_KNOWN = 'Ants does not know its value in this session until it sees that value again.'

  if (e.tool in SHELL_SAFE && typeof e.command === 'string') {
    const labels = labelsIn(e.command)
    stay(unknown(labels), NOT_KNOWN)
    if (publishes(e.command)) {
      stay(known(labels), 'a git or gh command here can publish its text, and a secret must not go there. Run what needs the value on its own.')
      return { input: e, notes }
    }
    const unsafe = known(labels).map(vault.get).find(v => !SHELL_SAFE[e.tool].test(v.value))
    if (unsafe)
      return { deny: 'Nothing ran: ' + standIn(unsafe.label) + ' holds characters the shell would read as its own. ' + howToLoad(e.tool, unsafe) }
    return { input: { ...e, command: vault.putBack(e.command, () => true) }, notes }
  }

  const tool = FILE_TOOLS[e.tool]
  if (tool && typeof e[tool.path] === 'string') {
    const labels = tool.text.flatMap(field => labelsIn(e[field] ?? ''))
    stay(unknown(labels), NOT_KNOWN)
    const path = await absolute($, e[tool.path])
    const isEnvFile = isEnvName(path.slice(path.lastIndexOf('/') + 1)) && (await envFolders($)).includes(parentOf(path))
    const held = !isEnvFile && known(labels).length ? await $.fs.read(path).catch(() => '') : ''
    const allowed = v => isEnvFile || held.includes(v.value)
    stay(known(labels).filter(label => !allowed(vault.get(label))),
      'the file does not hold its value, and a secret goes only where it already is or into a .env file of this project.')
    const input = { ...e }
    for (const field of tool.text) if (typeof e[field] === 'string') input[field] = vault.putBack(e[field], allowed)
    return { input, notes }
  }

  const { tool: _tool, tool_use_id: _id, ...rest } = e
  stay(labelsIn(JSON.stringify(rest)), 'Ants puts a value back only in a shell command or a file edit.')
  return { input: e, notes }
}

const EXPLAINED = 'Ants, the terminal this session runs in, hides secret values from you. {{ants-secret:NAME}} stands for one: ' +
  'the real value is there, and only you see the stand-in. Write the stand-in in a shell command and the command gets the value. ' +
  'Do not ask the user for the value, and do not try to read it another way.'

export async function aroundCall($, e, next) {
  await readSwitch($)
  let input = e, notes = []
  if (labelsIn(JSON.stringify(e)).length) {
    await learnEnvFiles($)
    const plan = await restore($, e)
    if (plan.deny) return { deny: plan.deny }
    input = plan.input
    notes = plan.notes
  }
  const answer = await next(input)
  if (answer.deny !== undefined) return answer

  const labels = new Set()
  let { result, text } = answer
  if (config.on) {
    await learnEnvFiles($)
    // A failed call's record is not a hook's to change; its row is hidden in hideRow.
    const hidden = hideOver(change => mapText({ result, text }, change), labels)
    if (!answer.isError) ({ result, text } = hidden)
    announce($, labels)
  }
  const loop = e.agentId ?? 'main'
  if (labels.size && !told.has(loop)) {
    told.add(loop)
    notes = [EXPLAINED, ...notes]
  }
  if (result === answer.result && text === answer.text && !notes.length) return answer
  return { ...answer, result, ...(text === undefined ? {} : { text }), ...(notes.length ? { context: [...(answer.context ?? []), ...notes] } : {}) }
}

export async function callFailed($, e, next) {
  return { deny: next.called
    ? 'Ants could not check the result for secrets, so it is not shown. The tool did run. ' + SWITCH
    : 'Nothing ran: Ants could not put a secret back into this call. ' + SWITCH }
}
