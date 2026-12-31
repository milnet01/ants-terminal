// ANTS-5185 — how the add-on gives Claude the user's notes, run through
// register.js. Contract: spec.md beside this file.
import assert from 'node:assert/strict'
import { cpSync, mkdtempSync, rmSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { after, test } from 'node:test'
import { fileURLToPath, pathToFileURL } from 'node:url'

const MOD = fileURLToPath(new URL('../../../packaging/claude-mod', import.meta.url))
const NOTES = '/data/claude-mod/../notes'
const scratch = mkdtempSync(join(tmpdir(), 'ants-claude-notes-'))
after(() => rmSync(scratch, { recursive: true, force: true }))

let copies = 0

// A session with the add-on loaded fresh. says() gives what Claude reads beside
// the message. `files`: what is there already, for a chat that is resumed.
async function session({ repo = { root: '/home/u/app' }, cwd = '/home/u/app/src', files = {} } = {}) {
  const state = { files, cwd, chat: 'one', broken: false, tries: 0 }
  const $ = {
    env: { get: async () => '/home/u' },
    plugin: { root: '/data/claude-mod' },
    session: {
      cwd: async () => state.cwd,
      id: async () => state.chat,
      repo: async () => { if (state.broken) throw new Error('gone'); return repo },
      usage: async () => { throw new Error('no reply yet') },
      compact: async () => { state.tries++; throw new Error('a turn is running') },
    },
    process: { spawn: async function* () { yield { stream: 'stdout', text: 'compact one\n' }; await new Promise(() => {}) } },
    ui: { log: () => {} },
    fs: {
      read: async path => { if (path in state.files) return state.files[path]; throw new Error('ENOENT') },
      write: async (path, text) => { state.files[path] = text },
    },
  }
  const dir = join(scratch, String(++copies))
  cpSync(MOD, dir, { recursive: true })
  const { register } = await import(pathToFileURL(join(dir, 'hooks/register.js')).href)
  const hooks = {}
  register((event, ...rest) => { hooks[event] = rest.at(-1); return { catch: () => {} } })
  return {
    state,
    note: (text, project = '/home/u/app') => {
      state.files[NOTES + project + '/notes.md'] = text
    },
    says: async (more = {}, next = async sent => sent) => {
      const e = await hooks['prompt.submit']($, { text: 'hello', origin: { kind: 'composer' }, ...more }, next)
      return e.context
    },
    compacted: e => hooks['session.compact']($, e, async sent => sent),
    hook: (name, e) => hooks[name]($, e, async sent => sent),
  }
}

test('INV-6 the notes stay those of the folder Claude started in', async () => {
  const s = await session({ repo: null, cwd: '/home/u/loose' })
  assert.equal(await s.says(), undefined)
  s.state.cwd = '/home/u/loose/inner'
  s.note('Mind the gap.', '/home/u/loose')
  assert.match((await s.says())[0], /Mind the gap\.$/)
})

test('INV-4 the notes are given once, and again when they change', async () => {
  const s = await session()
  assert.equal(await s.says(), undefined)
  s.note('Run the tests.\n')
  const [given] = await s.says()
  assert.match(given, /^The user's notes for this project[^]*\n\nRun the tests\.$/)
  assert.doesNotMatch(given, /replace/)
  assert.equal(await s.says(), undefined)
  s.note('Run no tests.')
  const [kept, changed] = await s.says({ context: ['before'] })
  assert.equal(kept, 'before')
  assert.match(changed, /They replace any earlier ones:\n\nRun no tests\.$/)
  s.note('  \n')
  assert.match((await s.says())[0], /emptied their notes/)
  assert.equal(await s.says(), undefined)
})

test('INV-4 a new chat and a compacted one get them again', async () => {
  const s = await session()
  s.note('Run the tests.')
  await s.says()
  s.state.chat = 'two'
  assert.doesNotMatch((await s.says())[0], /replace/)
  await s.compacted({ trigger: 'precompute' })
  await s.compacted({ trigger: 'auto', agentId: 'a' })
  assert.equal(await s.says(), undefined)
  await s.compacted({ trigger: 'auto' })
  assert.match((await s.says())[0], /Run the tests/)
  assert.equal(await s.says(), undefined)
  await s.compacted({ trigger: 'auto' })
  s.note('')
  assert.match((await s.says())[0], /emptied their notes/)
})

test('INV-4 a chat that is resumed hears only of a change', async () => {
  const s = await session()
  s.note('Run the tests.')
  await s.says()
  assert.ok(!Object.entries(s.state.files).some(([path, text]) => path.includes('contexts') && text.includes('Run')))
  const resumed = await session({ files: s.state.files })
  assert.equal(await resumed.says(), undefined)
  resumed.note('')
  assert.match((await (await session({ files: s.state.files })).says())[0], /emptied their notes/)
  const last = await session({ files: s.state.files })
  last.note('Run no tests.')
  assert.match((await last.says())[0], /Run no tests/)
})

test('INV-4 a message that did not get through is not counted', async () => {
  const s = await session()
  s.note('Run the tests.')
  await s.says({}, async () => ({ drop: 'stopped' }))
  await s.says({}, async e => ({ text: e.text }))   // a command that asks Claude nothing
  assert.match((await s.says())[0], /Run the tests/)
})

test('INV-4 a chat cleared after the notes were emptied hears nothing', async () => {
  const s = await session()
  s.note('Run the tests.')
  await s.says()
  s.note('')
  s.state.chat = 'two'
  assert.equal(await s.says(), undefined)
  await s.compacted({ trigger: 'auto' })
  assert.equal(await s.says(), undefined)
})

test('INV-4 long notes are cut', async () => {
  const s = await session()
  s.note('a'.repeat(7999) + 'bc')
  assert.match((await s.says())[0], /[^a]a{7999}b$/)
})

// register.js puts two features on the hook; this is the other one's half.
test('a compaction still meets a request to compact', async () => {
  const s = await session()
  const settle = () => new Promise(done => setTimeout(done, 5))
  await s.hook('session.start', {})
  await settle()
  assert.equal(s.state.tries, 1)
  await s.compacted({ trigger: 'auto' })
  await s.hook('session.state', { status: 'busy' })
  await s.hook('session.state', { status: 'idle' })
  await settle()
  assert.equal(s.state.tries, 1)
})

test('INV-5 a message goes through when the notes cannot be read', async () => {
  const s = await session()
  s.note('Run the tests.')
  s.state.broken = true
  assert.equal(await s.says(), undefined)
  s.state.broken = false
  assert.match((await s.says())[0], /Run the tests/)
  s.state.broken = true
  assert.equal(await s.says(), undefined)
})

test('INV-6 the file is the project\'s, or the folder\'s outside git', async () => {
  const app = await session()
  app.state.files['/data/claude-mod/../notes/home/u/app/notes.md'] = 'Run the tests.'
  assert.match((await app.says())[0], /Run the tests/)
  const s = await session({ repo: null, cwd: '/tmp/x' })
  s.note('Run the tests.', '/tmp/x')
  assert.match((await s.says())[0], /Run the tests/)
})
